/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_EMMC_SDM660_PINS_H
#define MEIZU_EMMC_SDM660_PINS_H
#include "emmc_pio.h"
#ifdef __cplusplus
extern "C" {
#endif
enum emmc_sdm660_pin_state { EMMC_SDCC1_ACTIVE, EMMC_SDCC1_SLEEP };
enum { EMMC_PINS_VERIFY = -11 };
struct emmc_sdm660_pin_ops {
    /* 返回0表示总线访问成功；失败可已部分执行，不能自动重试。 */
    int (*read32)(void *context, uint32_t offset, uint32_t *value);
    int (*write32)(void *context, uint32_t offset, uint32_t value);
    void (*barrier)(void *context);
};
struct emmc_sdm660_pin_snapshot {
    uint32_t previous_fields;
    uint32_t written_fields;
};
/*
 * 仅用于已核对的魅族15 SDM660 SDCC1，TLMM基址0x03000000，访问偏移0x99a000。
 * 提供者必须先建立正确Device映射、可用电源/接口时钟与总线访问错误处理，
 * 并在整个调用和PIO/电源切换期间独占总线及此共享寄存器。
 * 回调保证32位访问与平台需要的顺序，barrier使写入先于回读。
 * 仅改变保存FDT定义的低17位：CLK/CMD/DATA驱动与CLK/CMD/DATA/RCLK上下拉。
 * 其余位从当前寄存器保留；RCLK未声明驱动强度，不写其别名驱动字段。
 * 只有写入回读符合目标才发布snapshot，返回成功也不表示卡/控制器已就绪。
 * 尝试写入前立即使host容量和块寻址失效；写失败/回读失败不恢复旧容量。
 * 参数错误、初读失败或初读全1不会发起写入，不改host/snapshot。
 * 失败后不自动回滚；提供者须检查现场并完成真实恢复与重新枚举。
 * 不访问卡数据，不设置时钟/调压器，也不替代板级上电或SDHCI复位。
 */
int emmc_sdm660_sdcc1_pins_apply(struct emmc_pio_host *host, void *context,
    const struct emmc_sdm660_pin_ops *ops, enum emmc_sdm660_pin_state state,
    struct emmc_sdm660_pin_snapshot *snapshot);
/* 只恢复之前保存的低17位；再次读取当前高位，不能覆盖其他所有者的新值。 */
int emmc_sdm660_sdcc1_pins_restore(struct emmc_pio_host *host, void *context,
    const struct emmc_sdm660_pin_ops *ops, uint32_t previous_fields,
    struct emmc_sdm660_pin_snapshot *snapshot);
#ifdef __cplusplus
}
#endif
#endif
