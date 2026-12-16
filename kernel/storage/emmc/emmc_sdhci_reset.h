/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_EMMC_SDHCI_RESET_H
#define MEIZU_EMMC_SDHCI_RESET_H

#include "emmc_pio.h"

#ifdef __cplusplus
extern "C" {
#endif

enum emmc_sdhci_reset_mask {
    EMMC_SDHCI_RESET_COMMAND = 2,
    EMMC_SDHCI_RESET_DATA = 4,
    EMMC_SDHCI_RESET_COMMAND_DATA = 6
};

struct emmc_sdhci_reset_ops {
    uint8_t (*read8)(void *context, uint16_t offset);
    void (*write8)(void *context, uint16_t offset, uint8_t value);
    uint64_t (*now_us)(void *context);
    void (*delay_us)(void *context, uint32_t duration);
};

/*
 * 对已供电、有接口时钟且由调用方独占的标准SDHCI控制器复位命令/数据线。
 * 只允许掩码2、4、6；不支持RESET_ALL，也不操作电源、时钟、DMA或卡分区。
 * 回调必须提供真实8位访问、正确的设备内存属性及访问顺序；context使用host->context。
 * timeout_us为1至100000微秒，poll_interval_us为1至timeout_us。
 *
 * 参数错误不访问控制器；已在复位返回BUSY；初读0xff返回HOST_ERROR。
 * 上述情况保持host状态。真正发出复位前，容量及块寻址状态立即失效，
 * 即使随后超时/错误也不恢复旧值；成功仅将phase设为IDLE，不声明卡已就绪。
 * 调用方仍须处理卡状态、原中断状态、板级复位要求并重新枚举，再允许读块。
 * 此接口不是完整控制器初始化，也不能修复MMIO访问自身阻塞。
 */
int emmc_sdhci_reset_lines(struct emmc_pio_host *host,
                           const struct emmc_sdhci_reset_ops *ops,
                           uint8_t mask, uint32_t timeout_us,
                           uint32_t poll_interval_us);

#ifdef __cplusplus
}
#endif
#endif
