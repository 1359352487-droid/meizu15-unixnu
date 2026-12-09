/* SPDX-License-Identifier: MIT */
#include "emmc_sdcc1_cmd.h"

#define ARGUMENT UINT32_C(0x00)
#define RESPONSE0 UINT32_C(0x10)
#define COMMAND UINT32_C(0x0e)
#define PRESENT_STATE UINT32_C(0x24)
#define POWER_CONTROL UINT32_C(0x29)
#define CLOCK_CONTROL UINT32_C(0x2c)
#define INTERRUPT_STATUS UINT32_C(0x30)
#define CORE_VENDOR_SPEC UINT32_C(0x20c)

#define CLOCK_INTERNAL_ENABLE UINT16_C(0x0001)
#define CLOCK_INTERNAL_STABLE UINT16_C(0x0002)
#define CLOCK_CARD_ENABLE UINT16_C(0x0004)
#define CLOCK_READY_MASK (CLOCK_INTERNAL_ENABLE | \
    CLOCK_INTERNAL_STABLE | CLOCK_CARD_ENABLE)
#define POWER_BUS_ON UINT8_C(0x01)
#define STATE_INHIBIT_MASK UINT32_C(0x0003)
#define COMMAND_COMPLETE UINT32_C(0x00000001)
#define INTERRUPT_ERROR UINT32_C(0x00008000)
#define COMMAND_ERROR_MASK UINT32_C(0x001f0000)
#define COMMAND_RESPONSE_SHORT UINT16_C(0x0002)
#define OCR_POWER_UP UINT32_C(0x80000000)
#define OCR_HOST_ARGUMENT UINT32_C(0x40ff8000)
#define CORE_CLK_PWRSAVE UINT32_C(0x00000002)
#define WAIT_COMMAND_US UINT32_C(500000)
#define READY_TIMEOUT_US UINT32_C(2000000)
#define READY_LOOP_LIMIT UINT32_C(2001)
#define WAIT_POLL_US UINT32_C(10)
#define READY_POLL_US UINT32_C(1000)
#define POWERSAVE_PULSE_US UINT32_C(1000)
#define INITIAL_CLOCK_DELAY_US UINT32_C(10000)
#define CMD0_SETTLE_US UINT32_C(1000)

static int read8(void *context, const struct emmc_sdcc1_cmd_ops *ops,
    uint32_t offset, uint8_t *value)
{
    return ops->read8(context, offset, value) ?
        EMMC_SDCC1_CMD_IO : 0;
}

static int read16(void *context, const struct emmc_sdcc1_cmd_ops *ops,
    uint32_t offset, uint16_t *value)
{
    return ops->read16(context, offset, value) ?
        EMMC_SDCC1_CMD_IO : 0;
}

static int read32(void *context, const struct emmc_sdcc1_cmd_ops *ops,
    uint32_t offset, uint32_t *value)
{
    return ops->read32(context, offset, value) ?
        EMMC_SDCC1_CMD_IO : 0;
}

static int write16(void *context, const struct emmc_sdcc1_cmd_ops *ops,
    uint32_t offset, uint16_t value, struct emmc_sdcc1_cmd_report *report)
{
    ++report->write_attempts;
    return ops->write16(context, offset, value) ||
        ops->barrier(context) ? EMMC_SDCC1_CMD_IO : 0;
}

static int write32(void *context, const struct emmc_sdcc1_cmd_ops *ops,
    uint32_t offset, uint32_t value, struct emmc_sdcc1_cmd_report *report)
{
    ++report->write_attempts;
    return ops->write32(context, offset, value) ||
        ops->barrier(context) ? EMMC_SDCC1_CMD_IO : 0;
}

static int wait_command(void *context,
    const struct emmc_sdcc1_cmd_ops *ops,
    struct emmc_sdcc1_cmd_report *report, uint32_t *status)
{
    uint64_t started = ops->now_us(context);
    for (;;) {
        ++report->poll_attempts;
        if (read32(context, ops, INTERRUPT_STATUS, status))
            return EMMC_SDCC1_CMD_IO;
        if (*status & (INTERRUPT_ERROR | COMMAND_ERROR_MASK))
            return EMMC_SDCC1_CMD_ERROR;
        if (*status & COMMAND_COMPLETE)
            return 0;
        if ((uint32_t)(ops->now_us(context) - started) >= WAIT_COMMAND_US)
            return EMMC_SDCC1_CMD_TIMEOUT;
        ops->delay_us(context, WAIT_POLL_US);
    }
}

static int clear_status(void *context,
    const struct emmc_sdcc1_cmd_ops *ops,
    uint32_t value, struct emmc_sdcc1_cmd_report *report)
{
    return write32(context, ops, INTERRUPT_STATUS, value, report);
}

int emmc_sdcc1_cmd0_cmd1(void *context,
    const struct emmc_sdcc1_cmd_ops *ops,
    struct emmc_sdcc1_cmd_report *report)
{
    if (!context || !ops || !ops->read8 || !ops->read16 || !ops->read32 ||
        !ops->write16 || !ops->write32 || !ops->barrier ||
        !ops->now_us || !ops->delay_us || !report)
        return EMMC_SDCC1_CMD_INVALID;

    struct emmc_sdcc1_cmd_report result = {0};
    *report = result;
    report->stage = 1;
    if (read32(context, ops, PRESENT_STATE, &report->state_before) ||
        read8(context, ops, POWER_CONTROL, &report->power_before) ||
        read16(context, ops, CLOCK_CONTROL, &report->clock_before) ||
        read32(context, ops, INTERRUPT_STATUS, &report->status_before))
        return EMMC_SDCC1_CMD_IO;

    /*
     * 569已把父时钟直接设为400kHz。因此控制器分频字段应为0，且稳定位与
     * 卡时钟使能位必须由启动链保持；本阶段不重建这些电源/时钟设置。
     */
    if ((report->clock_before & UINT16_C(0xffff)) != CLOCK_READY_MASK ||
        !(report->power_before & POWER_BUS_ON) ||
        (report->state_before & STATE_INHIBIT_MASK))
        return EMMC_SDCC1_CMD_CLOCK;
    /*
     * 原厂SdccDxe在卡初始化前先清除CORE_CLK_PWRSAVE、等待1ms再
     * 置位。567快照显示AVB启动链留下了该位；复现这一有来源的时序，
     * 不重建电源、SD时钟、DLL或复位。
     */
    if (read32(context, ops, CORE_VENDOR_SPEC, &report->vendor_spec_before))
        return EMMC_SDCC1_CMD_IO;
    uint32_t vendor_paused =
        report->vendor_spec_before & ~CORE_CLK_PWRSAVE;
    uint32_t vendor_resumed = vendor_paused | CORE_CLK_PWRSAVE;
    if (write32(context, ops, CORE_VENDOR_SPEC, vendor_paused, report))
        return EMMC_SDCC1_CMD_IO;
    ops->delay_us(context, POWERSAVE_PULSE_US);
    if (write32(context, ops, CORE_VENDOR_SPEC, vendor_resumed, report))
        return EMMC_SDCC1_CMD_IO;
    if (read32(context, ops, CORE_VENDOR_SPEC, &report->vendor_spec_after))
        return EMMC_SDCC1_CMD_IO;
    if (report->vendor_spec_after != vendor_resumed)
        return EMMC_SDCC1_CMD_VERIFY;
    /*
     * 400kHz源更新后继续保持至少10ms，超过eMMC要求的74个初始化时钟。
     * 该等待放在CMD0之前，让刚切换的时钟源和卡总线稳定下来。
     */
    ops->delay_us(context, INITIAL_CLOCK_DELAY_US);

    if (clear_status(context, ops, report->status_before, report))
        return EMMC_SDCC1_CMD_IO;
    if (write32(context, ops, ARGUMENT, 0, report) ||
        write16(context, ops, COMMAND, 0, report))
        return EMMC_SDCC1_CMD_IO;
    if (wait_command(context, ops, report, &report->cmd0_status))
        return report->cmd0_status &
            (INTERRUPT_ERROR | COMMAND_ERROR_MASK) ?
            EMMC_SDCC1_CMD_ERROR : EMMC_SDCC1_CMD_TIMEOUT;
    report->cmd0_ready = 1;
    report->stage = 2;
    ops->delay_us(context, CMD0_SETTLE_US);

    uint64_t ready_started = ops->now_us(context);
    /*
     * 原厂SdccDxe的91c0初始化路径固定发送0x40ff8000：bit30声明
     * 高容量访问，bit15-23声明完整OCR电压窗口。这里逐次保持同一参数，
     * 由响应bit31表示卡上电完成。
     */
    uint32_t cmd1_argument = OCR_HOST_ARGUMENT;
    for (;;) {
        if (++report->cmd1_attempts > READY_LOOP_LIMIT)
            return EMMC_SDCC1_CMD_NOT_READY;
        if (clear_status(context, ops, report->cmd1_status, report))
            return EMMC_SDCC1_CMD_IO;
        report->cmd1_final_argument = cmd1_argument;
        if (write32(context, ops, ARGUMENT, cmd1_argument, report) ||
            write16(context, ops, COMMAND,
                (UINT16_C(1) << 8) | COMMAND_RESPONSE_SHORT, report))
            return EMMC_SDCC1_CMD_IO;
        int error = wait_command(context, ops, report, &report->cmd1_status);
        if (error)
            return error;
        if (read32(context, ops, RESPONSE0, &report->ocr))
            return EMMC_SDCC1_CMD_IO;
        if (report->cmd1_attempts == 1) {
            report->cmd1_first_argument = cmd1_argument;
            report->cmd1_first_ocr = report->ocr;
        }
        if (report->ocr & OCR_POWER_UP)
            break;
        if ((uint32_t)(ops->now_us(context) - ready_started) >=
            READY_TIMEOUT_US)
            return EMMC_SDCC1_CMD_NOT_READY;
        ops->delay_us(context, READY_POLL_US);
    }
    report->cmd1_ready = 1;

    uint32_t after;
    if (read8(context, ops, POWER_CONTROL, &report->power_before) ||
        read16(context, ops, CLOCK_CONTROL, &report->clock_before) ||
        read32(context, ops, INTERRUPT_STATUS, &after))
        return EMMC_SDCC1_CMD_IO;
    if ((report->clock_before & UINT16_C(0xffff)) != CLOCK_READY_MASK ||
        !(report->power_before & POWER_BUS_ON) ||
        !(after & COMMAND_COMPLETE))
        return EMMC_SDCC1_CMD_VERIFY;
    report->ready = 1;
    report->stage = 3;
    return 0;
}
