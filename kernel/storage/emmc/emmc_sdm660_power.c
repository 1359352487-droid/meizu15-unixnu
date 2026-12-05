/* SPDX-License-Identifier: MIT */
#include "emmc_sdm660_power.h"
#define PWR_STATUS UINT16_C(0x240)
#define PWR_CLEAR UINT16_C(0x248)

int emmc_sdm660_power_clear_captured(struct emmc_pio_host *host,void *context,
    const struct emmc_sdm660_power_ops *ops,uint8_t captured_mask,
    struct emmc_sdm660_power_clear_report *report)
{
    struct emmc_sdm660_power_clear_report result={0};
    uint8_t status;
    if(!host || !ops || !ops->read8 || !ops->write8 || !ops->barrier ||
       !ops->delay_us || !report || !captured_mask || (captured_mask & 0xf0U))
        return EMMC_PIO_INVALID;
    if(ops->read8(context,PWR_STATUS,&status) || status==UINT8_MAX)
        return EMMC_PIO_HOST_ERROR;
    result.initial_status=status;result.last_status=status;
    *report=result;
    if(!(status & captured_mask)) {
        report->captured_bits_cleared=1;
        return EMMC_PIO_OK;
    }
    /* 进入电源切换恢复后，不允许旧枚举容量继续作为CMD17的依据。 */
    host->sectors=0;host->block_addressed=0;
    for(unsigned attempt=0;attempt<10;++attempt) {
        /* 记录尝试，写失败可能已经部分作用于硬件。 */
        ++report->writes_issued;
        if(ops->write8(context,PWR_CLEAR,captured_mask)) return EMMC_PIO_HOST_ERROR;
        ops->barrier(context);
        ops->delay_us(context,10);
        if(ops->read8(context,PWR_STATUS,&status) || status==UINT8_MAX)
            return EMMC_PIO_HOST_ERROR;
        report->last_status=status;
        if(!(status & captured_mask)) {
            report->captured_bits_cleared=1;
            return EMMC_PIO_OK;
        }
    }
    return EMMC_PIO_TIMEOUT;
}
