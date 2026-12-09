/* SPDX-License-Identifier: MIT */
#include "emmc_sdm660_pins.h"

#define SDCC1_CTL_OFFSET UINT32_C(0x99a000)
#define SDCC1_FIELDS UINT32_C(0x1ffff)
/* 固定FDT的编码；字段位置与(mA/2)-1取自固定SDM660/TLMM参考。 */
#define SDCC1_ACTIVE_FIELDS UINT32_C(0x9fe4)
#define SDCC1_SLEEP_FIELDS UINT32_C(0x9e00)

static int update(struct emmc_pio_host *host, void *context,
    const struct emmc_sdm660_pin_ops *ops, uint32_t fields,
    struct emmc_sdm660_pin_snapshot *snapshot)
{
    struct emmc_sdm660_pin_snapshot result;
    uint32_t before, after;
    if (!host || !ops || !ops->read32 || !ops->write32 || !ops->barrier ||
        !snapshot || (fields & ~SDCC1_FIELDS)) return EMMC_PIO_INVALID;
    if (ops->read32(context, SDCC1_CTL_OFFSET, &before) || before == UINT32_MAX)
        return EMMC_PIO_HOST_ERROR;
    result.previous_fields = before & SDCC1_FIELDS;
    result.written_fields = fields;
    /* 引脚切换会破坏先前卡/控制器状态契约，不允许复用旧容量继续CMD17。 */
    host->sectors = 0;
    host->block_addressed = 0;
    if (ops->write32(context, SDCC1_CTL_OFFSET, (before & ~SDCC1_FIELDS) | fields))
        return EMMC_PIO_HOST_ERROR;
    ops->barrier(context);
    if (ops->read32(context, SDCC1_CTL_OFFSET, &after) || after == UINT32_MAX)
        return EMMC_PIO_HOST_ERROR;
    if ((after & SDCC1_FIELDS) != fields) return EMMC_PINS_VERIFY;
    *snapshot = result;
    return EMMC_PIO_OK;
}
int emmc_sdm660_sdcc1_pins_apply(struct emmc_pio_host *host, void *context,
    const struct emmc_sdm660_pin_ops *ops, enum emmc_sdm660_pin_state state,
    struct emmc_sdm660_pin_snapshot *snapshot)
{
    if (state != EMMC_SDCC1_ACTIVE && state != EMMC_SDCC1_SLEEP)
        return EMMC_PIO_INVALID;
    return update(host, context, ops, state == EMMC_SDCC1_ACTIVE ?
        SDCC1_ACTIVE_FIELDS : SDCC1_SLEEP_FIELDS, snapshot);
}
int emmc_sdm660_sdcc1_pins_restore(struct emmc_pio_host *host, void *context,
    const struct emmc_sdm660_pin_ops *ops, uint32_t previous_fields,
    struct emmc_sdm660_pin_snapshot *snapshot)
{
    return update(host, context, ops, previous_fields, snapshot);
}
