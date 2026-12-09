/* SPDX-License-Identifier: MIT */
#include "emmc_sdcc1_clock.h"

#define APPS_ENABLE UINT32_C(0x16004)
#define AHB_ENABLE UINT32_C(0x16008)
#define RCG_CMD UINT32_C(0x1602c)
#define RCG_CFG UINT32_C(0x16030)
#define RCG_M UINT32_C(0x16034)
#define RCG_N UINT32_C(0x16038)
#define RCG_D UINT32_C(0x1603c)

#define BRANCH_ENABLE UINT32_C(1)
#define BRANCH_CLK_OFF UINT32_C(0x80000000)
#define BRANCH_NOC_MASK UINT32_C(0x70000000)
#define BRANCH_NOC_ON UINT32_C(0x20000000)
#define CMD_UPDATE UINT32_C(1)
#define CMD_ROOT_EN UINT32_C(2)
#define CMD_ROOT_OFF UINT32_C(0x80000000)
#define FIELD8 UINT32_C(0xff)
#define RCG_CFG_TARGET UINT32_C(0x2017)
#define RCG_CFG_MASK UINT32_C(0x0017301f)
#define WAIT_TIMEOUT_US UINT32_C(10000)
#define WAIT_POLL_US UINT32_C(10)

/* 400kHz配置只在AHB可见且APPS分支停稳后更新。 */
static int read32(void *context,
    const struct emmc_sdcc1_clock_ops *ops,
    uint32_t offset, uint32_t *value)
{
    return ops->read32(context, offset, value) ?
        EMMC_SDCC1_CLOCK_IO : 0;
}

static int wait_branch(void *context,
    const struct emmc_sdcc1_clock_ops *ops, uint32_t offset,
    int enabling, struct emmc_sdcc1_clock_report *report)
{
    uint64_t started = ops->now_us(context);
    for (;;) {
        uint32_t value;
        ++report->poll_attempts;
        if (read32(context, ops, offset, &value))
            return EMMC_SDCC1_CLOCK_IO;
        int halted = !!(value & BRANCH_CLK_OFF);
        int running = !halted ||
            (value & BRANCH_NOC_MASK) == BRANCH_NOC_ON;
        /*
         * SDCC1 APPS在实际启动链上并不总能回读halt位；
         * 使能位本身在写1/写0后会按预期变化，作为该分支的完成门。
         */
        if (enabling ? ((value & BRANCH_ENABLE) && running) :
            !(value & BRANCH_ENABLE))
            return 0;
        if ((uint32_t)(ops->now_us(context) - started) >= WAIT_TIMEOUT_US)
            return EMMC_SDCC1_CLOCK_TIMEOUT;
        ops->delay_us(context, WAIT_POLL_US);
    }
}

static int wait_root(void *context,
    const struct emmc_sdcc1_clock_ops *ops,
    uint32_t mask, int set, struct emmc_sdcc1_clock_report *report)
{
    uint64_t started = ops->now_us(context);
    for (;;) {
        uint32_t value;
        ++report->poll_attempts;
        if (read32(context, ops, RCG_CMD, &value))
            return EMMC_SDCC1_CLOCK_IO;
        if ((set && (value & mask)) || (!set && !(value & mask)))
            return 0;
        if ((uint32_t)(ops->now_us(context) - started) >= WAIT_TIMEOUT_US)
            return EMMC_SDCC1_CLOCK_TIMEOUT;
        ops->delay_us(context, WAIT_POLL_US);
    }
}

static int write32(void *context,
    const struct emmc_sdcc1_clock_ops *ops,
    uint32_t offset, uint32_t value,
    struct emmc_sdcc1_clock_report *report)
{
    ++report->write_attempts;
    return ops->write32(context, offset, value) ||
        ops->barrier(context) ? EMMC_SDCC1_CLOCK_IO : 0;
}

int emmc_sdcc1_clock_400k(void *context,
    const struct emmc_sdcc1_clock_ops *ops,
    struct emmc_sdcc1_clock_report *report)
{
    if (!context || !ops || !ops->read32 || !ops->write32 ||
        !ops->barrier || !ops->now_us || !ops->delay_us || !report)
        return EMMC_SDCC1_CLOCK_INVALID;
    struct emmc_sdcc1_clock_report result = {0};
    *report = result;
    report->stage = 1;
    if (read32(context, ops, AHB_ENABLE, &report->ahb_before) ||
        read32(context, ops, APPS_ENABLE, &report->apps_before) ||
        read32(context, ops, RCG_CMD, &report->cmd_before))
        return EMMC_SDCC1_CLOCK_IO;
    report->ahb_after = report->ahb_before;
    report->apps_after = report->apps_before;
    report->cmd_after = report->cmd_before;

    if (!(report->ahb_before & BRANCH_ENABLE)) {
        uint32_t target = report->ahb_before | BRANCH_ENABLE;
        if (write32(context, ops, AHB_ENABLE, target, report))
            return EMMC_SDCC1_CLOCK_IO;
        report->ahb_after = target;
    }
    if (wait_branch(context, ops, AHB_ENABLE, 1, report))
        return EMMC_SDCC1_CLOCK_TIMEOUT;

    if (report->apps_before & BRANCH_ENABLE) {
        uint32_t target = report->apps_before & ~BRANCH_ENABLE;
        if (write32(context, ops, APPS_ENABLE, target, report))
            return EMMC_SDCC1_CLOCK_IO;
        report->apps_after = target;
    }
    if (wait_branch(context, ops, APPS_ENABLE, 0, report))
        return EMMC_SDCC1_CLOCK_TIMEOUT;

    if (report->cmd_before & CMD_ROOT_OFF) {
        uint32_t target = report->cmd_before | CMD_ROOT_EN;
        if (write32(context, ops, RCG_CMD, target, report))
            return EMMC_SDCC1_CLOCK_IO;
        report->cmd_after = target;
    }
    if (wait_root(context, ops, CMD_ROOT_OFF, 0, report))
        return EMMC_SDCC1_CLOCK_TIMEOUT;

    if (read32(context, ops, RCG_CFG, &report->cfg_before) ||
        read32(context, ops, RCG_M, &report->m_before) ||
        read32(context, ops, RCG_N, &report->n_before) ||
        read32(context, ops, RCG_D, &report->d_before))
        return EMMC_SDCC1_CLOCK_IO;
    report->m_after = (report->m_before & ~FIELD8) | 1;
    report->n_after = (report->n_before & ~FIELD8) | 0xfc;
    report->d_after = (report->d_before & ~FIELD8) | 0xfb;
    report->cfg_after = (report->cfg_before & ~RCG_CFG_MASK) |
        RCG_CFG_TARGET;
    if (write32(context, ops, RCG_M, report->m_after, report) ||
        write32(context, ops, RCG_N, report->n_after, report) ||
        write32(context, ops, RCG_D, report->d_after, report) ||
        write32(context, ops, RCG_CFG, report->cfg_after, report))
        return EMMC_SDCC1_CLOCK_IO;

    if (read32(context, ops, RCG_CMD, &report->cmd_after))
        return EMMC_SDCC1_CLOCK_IO;
    uint32_t cmd = report->cmd_after | CMD_UPDATE;
    if (write32(context, ops, RCG_CMD, cmd, report))
        return EMMC_SDCC1_CLOCK_IO;
    if (wait_root(context, ops, CMD_UPDATE, 0, report))
        return EMMC_SDCC1_CLOCK_TIMEOUT;
    if (read32(context, ops, RCG_CMD, &report->cmd_after))
        return EMMC_SDCC1_CLOCK_IO;

    report->apps_after |= BRANCH_ENABLE;
    if (write32(context, ops, APPS_ENABLE, report->apps_after, report))
        return EMMC_SDCC1_CLOCK_IO;
    if (wait_branch(context, ops, APPS_ENABLE, 1, report))
        return EMMC_SDCC1_CLOCK_TIMEOUT;

    if (read32(context, ops, AHB_ENABLE, &report->ahb_after) ||
        read32(context, ops, APPS_ENABLE, &report->apps_after) ||
        read32(context, ops, RCG_CFG, &report->cfg_after) ||
        read32(context, ops, RCG_M, &report->m_after) ||
        read32(context, ops, RCG_N, &report->n_after) ||
        read32(context, ops, RCG_D, &report->d_after))
        return EMMC_SDCC1_CLOCK_IO;
    if ((report->ahb_after & BRANCH_ENABLE) == 0 ||
        (report->apps_after & BRANCH_ENABLE) == 0 ||
        (report->cmd_after & (CMD_ROOT_OFF | CMD_UPDATE)) ||
        (report->cfg_after & RCG_CFG_MASK) != RCG_CFG_TARGET ||
        (report->m_after & FIELD8) != 1 ||
        (report->n_after & FIELD8) != 0xfc ||
        (report->d_after & FIELD8) != 0xfb)
        return EMMC_SDCC1_CLOCK_VERIFY;
    report->target_400khz = 1;
    report->stage = 2;
    return 0;
}
