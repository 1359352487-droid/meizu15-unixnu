/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_EMMC_SDCC1_SNAPSHOT_H
#define MEIZU_EMMC_SDCC1_SNAPSHOT_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum emmc_sdcc1_snapshot_result {
    EMMC_SDCC1_SNAPSHOT_INVALID = -150,
    EMMC_SDCC1_SNAPSHOT_IO = -151,
    EMMC_SDCC1_SNAPSHOT_GATE_TIMEOUT = -152,
    EMMC_SDCC1_SNAPSHOT_UNSTABLE = -153
};

enum emmc_sdcc1_region {
    EMMC_SDCC1_GCC,
    EMMC_SDCC1_HOST
};

struct emmc_sdcc1_snapshot_ops {
    int (*read32)(void *context, enum emmc_sdcc1_region region,
        uint32_t offset, uint32_t *value);
    int (*write32)(void *context, enum emmc_sdcc1_region region,
        uint32_t offset, uint32_t value);
    int (*barrier)(void *context);
    uint64_t (*now_us)(void *context);
    void (*delay_us)(void *context, uint32_t duration);
};

#define EMMC_SDCC1_SNAPSHOT_WORDS 20

struct emmc_sdcc1_snapshot_report {
    uint32_t stage;
    uint32_t gcc_ahb_before;
    uint32_t gcc_ahb_after;
    uint32_t gate_write_attempts;
    uint32_t gate_poll_attempts;
    uint32_t samples;
    uint32_t host_offsets[EMMC_SDCC1_SNAPSHOT_WORDS];
    uint32_t host_values[EMMC_SDCC1_SNAPSHOT_WORDS];
    uint8_t ahb_was_enabled;
    uint8_t gate_write_possible;
    uint8_t stable;
};

/*
 * 仅为魅族15 SDM660 SDCC1：
 * - GCC AHB时钟使能寄存器为0x100000+0x16008，bit0请求，bit31停钟；
 * - SDHCI hc_mem为0xc0c4000，只执行32位只读快照。
 * 若AHB已使能则不写；否则只把捕获值的bit0置1，并在100ms内等待bit31清零。
 * 随后以两轮完整读取核对20个标准/厂商寄存器，拒绝全1和不稳定快照。
 * 本函数不启用apps/ICE时钟、不复位控制器、不配置电源/引脚、不发送卡命令。
 * 任何写后失败禁止自动重试；成功只证明寄存器可见且快照稳定。
 */
int emmc_sdcc1_snapshot(void *context,
    const struct emmc_sdcc1_snapshot_ops *ops,
    struct emmc_sdcc1_snapshot_report *report);

#ifdef __cplusplus
}
#endif
#endif
