/* 校验SDCC1 AHB门控和两轮只读快照。 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "emmc_sdcc1_snapshot.h"

static unsigned scenario, writes, delays, polls, samples_seen;
static uint32_t gcc, host[EMMC_SDCC1_SNAPSHOT_WORDS];
static uint64_t clock_us;

static int read32(void *context, enum emmc_sdcc1_region region,
    uint32_t offset, uint32_t *value)
{
    assert(context == (void *)1 && value);
    if (scenario == 3) return -1;
    if (region == EMMC_SDCC1_GCC) {
        assert(offset == 0x16008);
        *value = gcc;
        return 0;
    }
    assert(region == EMMC_SDCC1_HOST);
    if (offset == 0xfc) ++samples_seen;
    for (unsigned i = 0; i < EMMC_SDCC1_SNAPSHOT_WORDS; ++i) {
        const uint32_t offsets[EMMC_SDCC1_SNAPSHOT_WORDS] = {
            0xfc,0x40,0x44,0x24,0x28,0x2c,0x30,0x34,0x38,0x3c,
            0x20c,0x210,0x21c,0x250,0x254,0x240,0x244,0x24c,0x200,0x208
        };
        if (offset == offsets[i]) {
            if (scenario == 5 && i == 4) return -1;
            *value = host[i];
            if (scenario == 4 && samples_seen == 2 && i == 4) *value ^= 1;
            return 0;
        }
    }
    assert(0);
    return -1;
}

static int write32(void *context, enum emmc_sdcc1_region region,
    uint32_t offset, uint32_t value)
{
    assert(context == (void *)1 && region == EMMC_SDCC1_GCC);
    assert(offset == 0x16008);
    ++writes;
    gcc = value;
    return 0;
}

static int barrier(void *context){assert(context==(void*)1);return 0;}
static uint64_t now_us(void *context){assert(context==(void*)1);return clock_us;}
static void delay_us(void *context,uint32_t us)
{
    assert(context==(void*)1 && us==10);
    ++delays;
    clock_us+=us;
    if (scenario==1 && writes && (gcc & 0x80000000U) && ++polls>=3)
        gcc &= ~0x80000000U;
}

static const struct emmc_sdcc1_snapshot_ops ops = {
    read32,write32,barrier,now_us,delay_us
};

static void reset(unsigned selected)
{
    scenario=selected;writes=delays=polls=samples_seen=0;clock_us=1;
    gcc=0x80000000U;
    for(unsigned i=0;i<EMMC_SDCC1_SNAPSHOT_WORDS;++i)
        host[i]=0x1000U+i;
    if(selected>=1 && selected<=3) gcc=0x80000000U;
    if(selected==4 || selected==5) gcc=1;
    if(selected==3) gcc=UINT32_MAX;
}

int main(void)
{
    struct emmc_sdcc1_snapshot_report report;
    unsigned cases=0;

    reset(0);
    gcc=1;
    assert(!emmc_sdcc1_snapshot((void*)1,&ops,&report));
    assert(report.ahb_was_enabled && !writes && report.stable);
    assert(report.samples==2 && report.gcc_ahb_after==1);
    ++cases;

    reset(1);
    assert(!emmc_sdcc1_snapshot((void*)1,&ops,&report));
    assert(!report.ahb_was_enabled && writes==1 && report.stable);
    assert(report.gcc_ahb_after==1 && report.gate_poll_attempts>=3);
    ++cases;

    reset(2);
    assert(emmc_sdcc1_snapshot((void*)1,&ops,&report)==
        EMMC_SDCC1_SNAPSHOT_GATE_TIMEOUT);
    assert(writes==1 && !report.stable);
    ++cases;

    reset(3);
    assert(emmc_sdcc1_snapshot((void*)1,&ops,&report)==
        EMMC_SDCC1_SNAPSHOT_IO);
    assert(!writes && !report.stable);
    ++cases;

    reset(4);
    gcc=1;
    assert(emmc_sdcc1_snapshot((void*)1,&ops,&report)==
        EMMC_SDCC1_SNAPSHOT_UNSTABLE);
    assert(!writes && report.samples==2 && !report.stable);
    ++cases;

    reset(5);
    gcc=1;
    assert(emmc_sdcc1_snapshot((void*)1,&ops,&report)==
        EMMC_SDCC1_SNAPSHOT_IO);
    assert(!writes && !report.stable);
    ++cases;

    reset(6);
    assert(emmc_sdcc1_snapshot(NULL,&ops,&report)==
        EMMC_SDCC1_SNAPSHOT_INVALID);
    assert(!writes && !delays);
    ++cases;

    reset(7);
    assert(emmc_sdcc1_snapshot((void*)1,NULL,&report)==
        EMMC_SDCC1_SNAPSHOT_INVALID);
    assert(!writes && !delays);
    ++cases;

    printf("PASS SDCC1 snapshot: %u cases, AHB-only gate write, stable two-pass host reads\n",cases);
    return 0;
}
