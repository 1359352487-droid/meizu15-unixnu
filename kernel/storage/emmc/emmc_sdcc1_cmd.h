/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_EMMC_SDCC1_CMD_H
#define MEIZU_EMMC_SDCC1_CMD_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum emmc_sdcc1_cmd_result {
    EMMC_SDCC1_CMD_INVALID = -180,
    EMMC_SDCC1_CMD_IO = -181,
    EMMC_SDCC1_CMD_CLOCK = -182,
    EMMC_SDCC1_CMD_TIMEOUT = -183,
    EMMC_SDCC1_CMD_ERROR = -184,
    EMMC_SDCC1_CMD_NOT_READY = -185,
    EMMC_SDCC1_CMD_VERIFY = -186
};

struct emmc_sdcc1_cmd_ops {
    int (*read8)(void *context, uint32_t offset, uint8_t *value);
    int (*read16)(void *context, uint32_t offset, uint16_t *value);
    int (*read32)(void *context, uint32_t offset, uint32_t *value);
    int (*write16)(void *context, uint32_t offset, uint16_t value);
    int (*write32)(void *context, uint32_t offset, uint32_t value);
    int (*barrier)(void *context);
    uint64_t (*now_us)(void *context);
    void (*delay_us)(void *context, uint32_t duration);
};

struct emmc_sdcc1_cmd_report {
    uint32_t stage;
    uint32_t state_before;
    uint32_t status_before;
    uint32_t cmd0_status;
    uint32_t cmd1_status;
    uint32_t cmd1_first_argument;
    uint32_t cmd1_first_ocr;
    uint32_t cmd1_final_argument;
    uint32_t ocr;
    uint32_t poll_attempts;
    uint32_t write_attempts;
    uint32_t cmd1_attempts;
    uint8_t power_before;
    uint16_t clock_before;
    uint8_t cmd0_ready;
    uint8_t cmd1_ready;
    uint8_t ready;
};

/*
 * 570只执行两个无数据命令：
 * CMD0把已运行过的eMMC复位到idle；首次CMD1用参数0读取OCR，
 * 后续CMD1用首次OCR并置bit31请求扇区寻址。
 * 调用前569必须已把sdcc1_apps_clk_src更新到400kHz。
 * 不写SDHCI电源或时钟控制，不启动复位，不发送R2/数据/写命令。
 */
int emmc_sdcc1_cmd0_cmd1(void *context,
    const struct emmc_sdcc1_cmd_ops *ops,
    struct emmc_sdcc1_cmd_report *report);

#ifdef __cplusplus
}
#endif
#endif
