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
    uint32_t vendor_spec_before;
    uint32_t vendor_spec_after;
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
 * 按原厂SdccDxe的卡初始化顺序，在400kHz总线上把
 * CORE_CLK_PWRSAVE清零1ms后恢复，再保持总线至少10ms并发送CMD0。
 * CMD1固定使用原厂路径参数0x40ff8000，声明完整OCR电压窗口和
 * 高容量访问模式。
 * 每次重试保持同一参数，直到响应bit31表示上电完成。
 * 只切换0x20c的CORE_CLK_PWRSAVE位；不写SDHCI电源、SD时钟、
 * DLL或复位，不发送R2/数据/写命令。
 */
int emmc_sdcc1_cmd0_cmd1(void *context,
    const struct emmc_sdcc1_cmd_ops *ops,
    struct emmc_sdcc1_cmd_report *report);

#ifdef __cplusplus
}
#endif
#endif
