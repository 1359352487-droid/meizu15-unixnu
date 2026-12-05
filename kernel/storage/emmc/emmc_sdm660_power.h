/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_EMMC_SDM660_POWER_H
#define MEIZU_EMMC_SDM660_POWER_H
#include "emmc_pio.h"
#ifdef __cplusplus
extern "C" {
#endif
enum emmc_sdm660_power_request {
    EMMC_PWR_BUS_OFF=1, EMMC_PWR_BUS_ON=2,
    EMMC_PWR_IO_LOW=4, EMMC_PWR_IO_HIGH=8
};
struct emmc_sdm660_power_ops {
    int (*read8)(void *context,uint16_t offset,uint8_t *value);
    int (*write8)(void *context,uint16_t offset,uint8_t value);
    void (*barrier)(void *context);
    void (*delay_us)(void *context,uint32_t duration);
};
struct emmc_sdm660_power_clear_report {
    uint8_t initial_status;
    uint8_t last_status;
    uint8_t writes_issued;
    uint8_t captured_bits_cleared;
};
/*
 * SDCC1 v5请求清除原语；context指向提供者映射的hc_mem(0x0c0c4000)。
 * captured_mask必须是调用方已经捕获的非零低4位请求；本函数不执行供电。
 * 仅8位读STATUS(0x240)、写CLEAR(0x248)，最多10次清除，每次屏障和10us延迟后回读。
 * 新到达的其他位不写入CLEAR，只在report.last_status中报告。
 * 初读失败或全1、无效参数不写硬件/改变host/report。
 * 初读有效后立即发布report；错误也保留已发出的写次数和最后有效状态，供恢复诊断。
 * 写之前废弃旧容量和寻址状态，写失败或超时不恢复。已清除则零写且不改host。
 * 成功只代表已捕获请求位消失，不能确认供电/引脚/电压已完成，不写CTRL或MASK。
 * 提供者负责设备映射、可用接口时钟、访问异常、全程独占及每次回调有界。
 * 失败后检查报告并恢复，不能自动重新捕获/确认成功；介质仍需重新枚举。
 */
int emmc_sdm660_power_clear_captured(struct emmc_pio_host *host,void *context,
    const struct emmc_sdm660_power_ops *ops,uint8_t captured_mask,
    struct emmc_sdm660_power_clear_report *report);
#ifdef __cplusplus
}
#endif
#endif
