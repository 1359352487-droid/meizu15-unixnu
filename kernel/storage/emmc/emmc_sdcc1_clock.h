/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_EMMC_SDCC1_CLOCK_H
#define MEIZU_EMMC_SDCC1_CLOCK_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum emmc_sdcc1_clock_result {
    EMMC_SDCC1_CLOCK_INVALID = -170,
    EMMC_SDCC1_CLOCK_IO = -171,
    EMMC_SDCC1_CLOCK_TIMEOUT = -172,
    EMMC_SDCC1_CLOCK_VERIFY = -173
};

struct emmc_sdcc1_clock_ops {
    int (*read32)(void *context, uint32_t offset, uint32_t *value);
    int (*write32)(void *context, uint32_t offset, uint32_t value);
    int (*barrier)(void *context);
    uint64_t (*now_us)(void *context);
    void (*delay_us)(void *context, uint32_t duration);
};

struct emmc_sdcc1_clock_report {
    uint32_t stage;
    uint32_t ahb_before;
    uint32_t ahb_after;
    uint32_t apps_before;
    uint32_t apps_after;
    uint32_t cmd_before;
    uint32_t cmd_after;
    uint32_t cfg_before;
    uint32_t cfg_after;
    uint32_t m_before;
    uint32_t m_after;
    uint32_t n_before;
    uint32_t n_after;
    uint32_t d_before;
    uint32_t d_after;
    uint32_t poll_attempts;
    uint32_t write_attempts;
    uint32_t apps_write_attempts;
    uint8_t target_400khz;
};

/*
 * 为SDM660 SDCC1设置400kHz识别源：
 * XO=19.2MHz，CFG_RCGR=0x2017，M=0x01，N=0xfc，D=0xfb，
 * 对应固定参考ftbl_sdcc1_apps_clk_src的400000Hz条目。
 * 仅读取已知已启用的AHB/APPS分支，写0x16030起的RCG M/N/D与CFG寄存器，
 * 最后提交CMD_UPDATE。APPS分支保持运行，不写0x16004。
 * 所有等待有10ms上限。
 * 不访问SDHCI/regulator、不设置电源/引脚、不复位控制器、不发卡命令。
 * 写后失败禁止自动回滚或重试；成功只表示GCC字段与目标编码一致。
 */
int emmc_sdcc1_clock_400k(void *context,
    const struct emmc_sdcc1_clock_ops *ops,
    struct emmc_sdcc1_clock_report *report);

#ifdef __cplusplus
}
#endif
#endif
