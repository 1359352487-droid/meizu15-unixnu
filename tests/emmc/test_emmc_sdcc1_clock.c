/* 校验SDCC1到400kHz的RCG与分支序列。 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "emmc_sdcc1_clock.h"

static uint32_t regs[0x16100], scenario;
static unsigned writes, polls;
static uint64_t now;

static int read32(void *context, uint32_t offset, uint32_t *value)
{
    assert(context == (void *)1 && value && offset < sizeof(regs));
    if (scenario == 3 && offset == 0x1602c) return -1;
    *value = regs[offset / 4];
    return 0;
}

static int write32(void *context, uint32_t offset, uint32_t value)
{
    assert(context == (void *)1 && offset < sizeof(regs));
    uint32_t previous = regs[offset / 4];
    ++writes;
    regs[offset / 4] = value;
    if (offset == 0x16004 && (value & 1) && scenario != 4)
        value &= ~0x80000000U;
    if (offset == 0x16004 && !(value & 1) && scenario == 5)
        value = previous;
    if (offset == 0x1602c) {
        if (!(value & 1) && scenario != 6) value &= ~0x80000000U;
        if ((value & 1) && scenario != 6) value &= ~1U;
    }
    regs[offset / 4] = value;
    return 0;
}

static int barrier(void *context){assert(context==(void*)1);return 0;}
static uint64_t now_us(void *context){assert(context==(void*)1);return now;}
static void delay_us(void *context,uint32_t us)
{
    assert(context==(void*)1 && us==10);
    ++polls;now+=us;
}

static const struct emmc_sdcc1_clock_ops ops={read32,write32,barrier,now_us,delay_us};

static void reset(unsigned selected)
{
    memset(regs,0,sizeof(regs));
    scenario=selected;writes=polls=0;now=1;
    regs[0x16004/4]=0x80000001U;
    regs[0x16008/4]=1;
    regs[0x1602c/4]=0x80000000U;
    regs[0x16030/4]=0x12345678U;
    regs[0x16034/4]=0x11223344U;
    regs[0x16038/4]=0x55667788U;
    regs[0x1603c/4]=0x99aabbccU;
    if (selected == 5) regs[0x16004/4] = 1;
}

int main(void)
{
    struct emmc_sdcc1_clock_report report;
    unsigned cases=0;
    reset(0);
    assert(!emmc_sdcc1_clock_400k((void*)1,&ops,&report));
    assert(report.target_400khz && report.ahb_after==1);
    assert(report.apps_after==1);
    assert((report.cfg_after & 0x17301fU)==0x2017U);
    assert(report.m_after==0x11223301U);
    assert(report.n_after==0x556677fcU);
    assert(report.d_after==0x99aabbfbU);
    assert(writes==8);
    ++cases;

    reset(1);
    regs[0x16008/4]=0;
    assert(!emmc_sdcc1_clock_400k((void*)1,&ops,&report));
    assert(report.ahb_after==1 && report.target_400khz);
    ++cases;

    reset(2);
    regs[0x16004/4]=1;
    regs[0x1602c/4]=0;
    assert(!emmc_sdcc1_clock_400k((void*)1,&ops,&report));
    assert(report.apps_before==1 && report.apps_after==1);
    ++cases;

    reset(3);
    assert(emmc_sdcc1_clock_400k((void*)1,&ops,&report)==
        EMMC_SDCC1_CLOCK_IO);
    assert(!writes);
    ++cases;

    reset(4);
    assert(emmc_sdcc1_clock_400k((void*)1,&ops,&report)==
        EMMC_SDCC1_CLOCK_TIMEOUT);
    assert(!report.target_400khz);
    ++cases;

    reset(5);
    assert(emmc_sdcc1_clock_400k((void*)1,&ops,&report)==
        EMMC_SDCC1_CLOCK_TIMEOUT);
    assert(!report.target_400khz);
    ++cases;

    reset(6);
    assert(emmc_sdcc1_clock_400k((void*)1,&ops,&report)==
        EMMC_SDCC1_CLOCK_TIMEOUT);
    assert(!report.target_400khz);
    ++cases;

    reset(7);
    assert(emmc_sdcc1_clock_400k((void*)1,NULL,&report)==
        EMMC_SDCC1_CLOCK_INVALID);
    assert(!writes && !polls);
    ++cases;

    printf("PASS SDCC1 400kHz: %u cases, XO 19.2MHz M/N/D, root and branch gating\n",cases);
    return 0;
}
