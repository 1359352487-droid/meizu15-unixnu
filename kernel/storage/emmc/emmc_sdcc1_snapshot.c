/* SPDX-License-Identifier: MIT */
#include "emmc_sdcc1_snapshot.h"

#define GCC_SDCC1_AHB_ENABLE UINT32_C(0x16008)
#define AHB_ENABLE_BIT UINT32_C(1)
#define AHB_HALT_BIT UINT32_C(0x80000000)
#define GATE_TIMEOUT_US UINT32_C(100000)
#define GATE_POLL_US UINT32_C(10)

/* 快照阶段只观察已有时钟门控，不借机启动核心或ICE时钟。 */
static const uint32_t host_offsets[EMMC_SDCC1_SNAPSHOT_WORDS] = {
    0x00FC, /* 版本与槽中断 */
    0x0040, /* capabilities */
    0x0044, /* capabilities_1 */
    0x0024, /* present_state */
    0x0028, /* host_control/power_control */
    0x002C, /* clock_control/timeout_control */
    0x0030, /* interrupt_status */
    0x0034, /* interrupt_enable */
    0x0038, /* error_interrupt_status_enable */
    0x003C, /* normal_interrupt_signal_enable */
    0x020C, /* CORE_VENDOR_SPEC */
    0x0210, /* CORE_VENDOR_SPEC_FUNC2 */
    0x021C, /* CORE_VENDOR_SPEC_CAPABILITIES0 */
    0x0250, /* CORE_VENDOR_SPEC3 */
    0x0254, /* CORE_DLL_CONFIG_2 */
    0x0240, /* CORE_PWRCTL_STATUS */
    0x0244, /* CORE_PWRCTL_MASK */
    0x024C, /* CORE_PWRCTL_CTL */
    0x0200, /* CORE_DLL_CONFIG */
    0x0208  /* CORE_DLL_STATUS */
};

static int read_word(void *context,
    const struct emmc_sdcc1_snapshot_ops *ops,
    enum emmc_sdcc1_region region, uint32_t offset, uint32_t *value)
{
    return ops->read32(context, region, offset, value) ?
        EMMC_SDCC1_SNAPSHOT_IO : 0;
}

static int wait_gate(void *context,
    const struct emmc_sdcc1_snapshot_ops *ops,
    struct emmc_sdcc1_snapshot_report *report)
{
    uint64_t started = ops->now_us(context);
    for (;;) {
        ++report->gate_poll_attempts;
        if (read_word(context, ops, EMMC_SDCC1_GCC,
                GCC_SDCC1_AHB_ENABLE, &report->gcc_ahb_after))
            return EMMC_SDCC1_SNAPSHOT_IO;
        if (!(report->gcc_ahb_after & AHB_HALT_BIT)) return 0;
        if ((uint32_t)(ops->now_us(context) - started) >= GATE_TIMEOUT_US)
            return EMMC_SDCC1_SNAPSHOT_GATE_TIMEOUT;
        ops->delay_us(context, GATE_POLL_US);
    }
}

static int sample_host(void *context,
    const struct emmc_sdcc1_snapshot_ops *ops, uint32_t values[])
{
    if (ops->barrier(context)) return EMMC_SDCC1_SNAPSHOT_IO;
    for (unsigned i = 0; i < EMMC_SDCC1_SNAPSHOT_WORDS; ++i)
        if (read_word(context, ops, EMMC_SDCC1_HOST,
                host_offsets[i], &values[i]))
            return EMMC_SDCC1_SNAPSHOT_IO;
    return ops->barrier(context) ? EMMC_SDCC1_SNAPSHOT_IO : 0;
}

int emmc_sdcc1_snapshot(void *context,
    const struct emmc_sdcc1_snapshot_ops *ops,
    struct emmc_sdcc1_snapshot_report *report)
{
    uint32_t first[EMMC_SDCC1_SNAPSHOT_WORDS];
    uint32_t second[EMMC_SDCC1_SNAPSHOT_WORDS];
    if (!context || !ops || !ops->read32 || !ops->write32 || !ops->barrier ||
        !ops->now_us || !ops->delay_us || !report)
        return EMMC_SDCC1_SNAPSHOT_INVALID;

    struct emmc_sdcc1_snapshot_report result = {0};
    *report = result;
    for (unsigned i = 0; i < EMMC_SDCC1_SNAPSHOT_WORDS; ++i)
        report->host_offsets[i] = host_offsets[i];
    report->stage = 1;
    if (read_word(context, ops, EMMC_SDCC1_GCC,
            GCC_SDCC1_AHB_ENABLE, &report->gcc_ahb_before))
        return EMMC_SDCC1_SNAPSHOT_IO;
    if (report->gcc_ahb_before == UINT32_MAX)
        return EMMC_SDCC1_SNAPSHOT_IO;
    report->gcc_ahb_after = report->gcc_ahb_before;
    report->ahb_was_enabled =
        !!(report->gcc_ahb_before & AHB_ENABLE_BIT);
    if (!report->ahb_was_enabled) {
        report->gate_write_possible = 1;
        ++report->gate_write_attempts;
        if (ops->write32(context, EMMC_SDCC1_GCC,
                GCC_SDCC1_AHB_ENABLE,
                report->gcc_ahb_before | AHB_ENABLE_BIT) ||
            ops->barrier(context))
            return EMMC_SDCC1_SNAPSHOT_IO;
        int error = wait_gate(context, ops, report);
        if (error) return error;
    } else {
        if (wait_gate(context, ops, report))
            return EMMC_SDCC1_SNAPSHOT_GATE_TIMEOUT;
    }

    report->stage = 2;
    int error = sample_host(context, ops, first);
    if (error) return error;
    ++report->samples;
    ops->delay_us(context, 10);
    error = sample_host(context, ops, second);
    if (error) return error;
    ++report->samples;
    for (unsigned i = 0; i < EMMC_SDCC1_SNAPSHOT_WORDS; ++i) {
        if (first[i] != second[i] || first[i] == UINT32_MAX)
            return EMMC_SDCC1_SNAPSHOT_UNSTABLE;
        report->host_values[i] = first[i];
    }
    report->stable = 1;
    report->stage = 3;
    return 0;
}
