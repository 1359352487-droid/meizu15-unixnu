#include "emmc_sdhci_reset.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

struct model {
    uint64_t time;
    unsigned pio_accesses;
    uint32_t read_latency;
    unsigned reads, writes, delays, times, clear_after;
    uint8_t reg[0x40], mask;
    int issued, stuck, frozen, read_error;
};
static uint8_t read8(void *context, uint16_t offset)
{
    struct model *m = context;
    assert(offset == 0x2f);
    ++m->reads;
    if (!m->frozen) m->time += m->read_latency;
    if (m->issued) {
        if (m->read_error) return UINT8_MAX;
        if (!m->stuck && m->reads >= m->clear_after)
            m->reg[offset] &= (uint8_t)~m->mask;
    }
    return m->reg[offset];
}
static void write8(void *context, uint16_t offset, uint8_t value)
{
    struct model *m = context;
    assert(offset == 0x2f && (value == 2 || value == 4 || value == 6));
    assert(!m->issued && m->reg[0x2e] == 0xa5 && m->reg[0x30] == 0x5a);
    ++m->writes; m->issued = 1; m->mask = value; m->reg[offset] = value;
}
static uint64_t now(void *context)
{
    struct model *m = context; ++m->times; return m->time;
}
static void delay(void *context, uint32_t duration)
{
    struct model *m = context;
    assert(duration && duration <= 100000);
    ++m->delays;
    if (!m->frozen) m->time += duration;
}
static const struct emmc_sdhci_reset_ops ops = {read8, write8, now, delay};
/* 有效PIO回调用于证明拒绝源于容量失效，而不是缺失回调。 */
static uint32_t pio_read32(void *context, uint16_t offset)
{
    struct model *m = context;
    assert(offset == 0x24);
    ++m->pio_accesses;
    return 3; /* 控制器忙，允许在复位前验证真实PIO入口。 */
}
static void pio_write16(void *context, uint16_t offset, uint16_t value)
{
    struct model *m = context;
    (void)offset; (void)value; ++m->pio_accesses;
}
static void pio_write32(void *context, uint16_t offset, uint32_t value)
{
    struct model *m = context;
    (void)offset; (void)value; ++m->pio_accesses;
}
static uint64_t pio_now(void *context)
{
    struct model *m = context;
    ++m->pio_accesses; return m->time;
}
static void pio_delay(void *context, uint32_t duration)
{
    struct model *m = context;
    (void)duration; ++m->pio_accesses;
}
static const struct emmc_pio_ops pio_ops = {
    pio_read32, pio_write16, pio_write32, pio_now, pio_delay
};
static struct emmc_pio_host make_host(struct model *m)
{
    struct emmc_pio_host h = {0};
    memset(m, 0, sizeof(*m)); m->clear_after = 4;
    m->reg[0x2e] = 0xa5; m->reg[0x30] = 0x5a;
    h.context = m; h.sectors = 1024; h.block_addressed = 1;
    h.ops = &pio_ops; h.command_timeout_us = 100; h.data_timeout_us = 100;
    h.poll_interval_us = 10;
    h.phase = EMMC_PIO_TRANSFER; h.last_interrupt_status = 0x12345678;
    h.last_card_status = 0xabcdef;
    return h;
}
static void check_scope(struct emmc_pio_host *h, struct model *m)
{
    /* 联合调用真实读块实现，检查不同地址均不访问MMIO或污染输出。 */
    const uint64_t lbas[] = {0, 1023, 1024, UINT64_MAX};
    struct model saved_model = *m;
    struct emmc_pio_host saved_host = *h;
    unsigned char output[512], saved_output[512];
    memset(output, 0xa7, sizeof(output)); memcpy(saved_output, output, sizeof(output));
    for (unsigned i = 0; i < sizeof(lbas) / sizeof(lbas[0]); ++i) {
        assert(emmc_pio_read512(h, lbas[i], output, sizeof(output)) == EMMC_PIO_INVALID);
        assert(!memcmp(output, saved_output, sizeof(output)));
        assert(!memcmp(h, &saved_host, sizeof(*h)));
        assert(!memcmp(m, &saved_model, sizeof(*m)));
    }
    assert(h->sectors == 0 && !h->block_addressed && m->writes == 1);
    assert(h->last_interrupt_status == 0x12345678 && h->last_card_status == 0xabcdef);
    assert(m->reg[0x2e] == 0xa5 && m->reg[0x30] == 0x5a);
    for (unsigned i = 0; i < sizeof(m->reg); ++i)
        if (i != 0x2e && i != 0x2f && i != 0x30) assert(m->reg[i] == 0);
}
int main(void)
{
    /* 反例：复位前参数有效，确实能进入PIO并读取PRESENT_STATE。 */
    {
        struct model m; struct emmc_pio_host h = make_host(&m);
        unsigned char output[512], saved[512];
        memset(output, 0xa7, sizeof(output)); memcpy(saved, output, sizeof(output));
        assert(emmc_pio_read512(&h, 0, output, sizeof(output)) == EMMC_PIO_BUSY);
        assert(m.pio_accesses == 1 && !memcmp(output, saved, sizeof(output)));
    }
    const uint8_t masks[] = {2,4,6};
    for (unsigned i = 0; i < sizeof(masks); ++i) {
        struct model m; struct emmc_pio_host h = make_host(&m);
        assert(emmc_sdhci_reset_lines(&h,&ops,masks[i],100,10) == EMMC_PIO_OK);
        assert(h.phase == EMMC_PIO_IDLE && m.mask == masks[i]); check_scope(&h,&m);
    }
    /* 超时、冻结/回绕计时器、MMIO读失败和迟到完成，均不能发布旧容量。 */
    for (unsigned variant = 0; variant < 7; ++variant) {
        struct model m; struct emmc_pio_host h = make_host(&m); int expected = EMMC_PIO_TIMEOUT;
        if (variant == 0) m.stuck = 1;
        if (variant == 1) { m.stuck = 1; m.frozen = 1; }
        if (variant == 2) { m.time = UINT64_MAX - 15; expected = EMMC_PIO_OK; }
        if (variant == 3) { m.read_error = 1; expected = EMMC_PIO_HOST_ERROR; }
        if (variant == 4) { m.read_latency = 101; m.clear_after = 2; }
        if (variant == 5) { m.stuck = 1; m.time = UINT64_MAX - 15; }
        if (variant == 6) { m.frozen = 1; expected = EMMC_PIO_OK; }
        assert(emmc_sdhci_reset_lines(&h,&ops,6,100,10) == expected);
        assert(m.reads <= 13 && m.delays <= 12);
        assert(h.phase == (expected == EMMC_PIO_OK ? EMMC_PIO_IDLE : EMMC_PIO_TRANSFER));
        check_scope(&h,&m);
    }
    for (unsigned value = 1; value <= 7; ++value) {
        struct model m; struct emmc_pio_host h = make_host(&m), saved;
        m.reg[0x2f] = (uint8_t)value; saved = h;
        assert(emmc_sdhci_reset_lines(&h,&ops,6,100,10) == EMMC_PIO_BUSY);
        assert(!memcmp(&h,&saved,sizeof(h)) && m.reads == 1 && !m.writes && !m.delays);
    }
    {
        struct model m; struct emmc_pio_host h = make_host(&m), saved = h;
        m.reg[0x2f] = 0xff;
        assert(emmc_sdhci_reset_lines(&h,&ops,6,100,10) == EMMC_PIO_HOST_ERROR);
        assert(!memcmp(&h,&saved,sizeof(h)) && !m.writes);
    }
    for (unsigned variant = 0; variant < 11; ++variant) {
        struct model m; struct emmc_pio_host h = make_host(&m), saved = h;
        struct emmc_sdhci_reset_ops broken = ops;
        const struct emmc_sdhci_reset_ops *callbacks = &broken;
        struct emmc_pio_host *host = &h;
        uint8_t mask = 6; uint32_t timeout = 100, interval = 10;
        switch (variant) {
        case 0: host = NULL; break; case 1: callbacks = NULL; break;
        case 2: broken.read8 = NULL; break; case 3: broken.write8 = NULL; break;
        case 4: broken.now_us = NULL; break; case 5: broken.delay_us = NULL; break;
        case 6: mask = 1; break; case 7: mask = 0; break;
        case 8: timeout = 100001; break; case 9: timeout = 0; break;
        default: interval = 101; break;
        }
        assert(emmc_sdhci_reset_lines(host,callbacks,mask,timeout,interval) == EMMC_PIO_INVALID);
        assert(!m.reads && !m.writes && !m.delays && !m.times && !memcmp(&h,&saved,sizeof(h)));
    }
    {
        struct model m; struct emmc_pio_host h = make_host(&m);
        for (unsigned mask = 0; mask < 256; ++mask)
            if (mask != 2 && mask != 4 && mask != 6)
                assert(emmc_sdhci_reset_lines(&h,&ops,(uint8_t)mask,100,10) == EMMC_PIO_INVALID);
        assert(!m.reads && !m.writes);
        assert(emmc_sdhci_reset_lines(&h,&ops,6,100,0) == EMMC_PIO_INVALID);
        assert(!m.reads && !m.writes);
    }
    puts("PASS reset-to-PIO integration: valid pre-reset host enters real PIO; all issued reset outcomes invalidate capacity; real CMD17 reads reject with unchanged output/host/model and zero callbacks");
    puts("PASS SDHCI line reset: 8-bit access, masks2/4/6 only, capacity invalidation, completion/error/timeout/frozen/wrap cases, no card command or neighboring register write");
}
