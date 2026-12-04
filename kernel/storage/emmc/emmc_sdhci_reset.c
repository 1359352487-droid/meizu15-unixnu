/* SPDX-License-Identifier: MIT */
#include "emmc_sdhci_reset.h"

#define SOFTWARE_RESET UINT16_C(0x2f)
#define RESET_BITS UINT8_C(7)
#define RESET_TIMEOUT_MAX_US UINT32_C(100000)

int emmc_sdhci_reset_lines(struct emmc_pio_host *host,
                           const struct emmc_sdhci_reset_ops *ops,
                           uint8_t mask, uint32_t timeout_us,
                           uint32_t poll_interval_us)
{
    uint64_t started, limit, count;
    uint8_t status;
    if (!host || !ops || !ops->read8 || !ops->write8 || !ops->now_us ||
        !ops->delay_us || (mask != EMMC_SDHCI_RESET_COMMAND &&
        mask != EMMC_SDHCI_RESET_DATA && mask != EMMC_SDHCI_RESET_COMMAND_DATA) ||
        !timeout_us || timeout_us > RESET_TIMEOUT_MAX_US || !poll_interval_us ||
        poll_interval_us > timeout_us)
        return EMMC_PIO_INVALID;

    status = ops->read8(host->context, SOFTWARE_RESET);
    if (status == UINT8_MAX)
        return EMMC_PIO_HOST_ERROR;
    if (status & RESET_BITS)
        return EMMC_PIO_BUSY;

    started = ops->now_us(host->context);
    /* 开始恢复即废弃旧卡容量，不能让后续CMD17误用失败前的枚举状态。 */
    host->sectors = 0;
    host->block_addressed = 0;
    ops->write8(host->context, SOFTWARE_RESET, mask);
    /* 第二个上限使冻结计时器也不能导致永久轮询。 */
    limit = (uint64_t)timeout_us / poll_interval_us + 2;
    for (count = 0; count < limit; ++count) {
        uint64_t elapsed = ops->now_us(host->context) - started;
        uint32_t delay;
        if (elapsed > timeout_us)
            return EMMC_PIO_TIMEOUT;
        status = ops->read8(host->context, SOFTWARE_RESET);
        elapsed = ops->now_us(host->context) - started;
        if (elapsed > timeout_us)
            return EMMC_PIO_TIMEOUT;
        if (status == UINT8_MAX)
            return EMMC_PIO_HOST_ERROR;
        if (!(status & mask)) {
            host->phase = EMMC_PIO_IDLE;
            return EMMC_PIO_OK;
        }
        if (elapsed >= timeout_us)
            return EMMC_PIO_TIMEOUT;
        delay = timeout_us - (uint32_t)elapsed;
        if (delay > poll_interval_us)
            delay = poll_interval_us;
        ops->delay_us(host->context, delay);
    }
    return EMMC_PIO_TIMEOUT;
}
