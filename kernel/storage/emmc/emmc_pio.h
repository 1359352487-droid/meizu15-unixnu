/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_EMMC_PIO_H
#define MEIZU_EMMC_PIO_H

#include <stddef.h>
#include <stdint.h>

enum emmc_pio_result {
    EMMC_PIO_OK = 0,
    EMMC_PIO_INVALID = -1,
    EMMC_PIO_BUSY = -2,
    EMMC_PIO_TIMEOUT = -3,
    EMMC_PIO_HOST_ERROR = -4,
    EMMC_PIO_CARD_ERROR = -5
};

enum emmc_pio_phase {
    EMMC_PIO_IDLE,
    EMMC_PIO_COMMAND,
    EMMC_PIO_BUFFER,
    EMMC_PIO_TRANSFER
};

struct emmc_pio_ops {
    uint32_t (*read32)(void *context, uint16_t offset);
    void (*write16)(void *context, uint16_t offset, uint16_t value);
    void (*write32)(void *context, uint16_t offset, uint32_t value);
    uint64_t (*now_us)(void *context);
    void (*delay_us)(void *context, uint32_t duration);
};

struct emmc_pio_host {
    const struct emmc_pio_ops *ops;
    void *context;
    uint64_t sectors;
    uint32_t command_timeout_us;
    uint32_t data_timeout_us;
    uint32_t poll_interval_us;
    uint32_t last_interrupt_status;
    uint32_t last_card_status;
    enum emmc_pio_phase phase;
    int block_addressed;
};

/*
 * Read exactly one 512-byte block with CMD17 and PIO. This does not initialize
 * the controller or card. The caller must serialize access, set clocks/power,
 * select the card into transfer state, configure 512-byte blocks, enable the
 * required status bits and gate interrupt delivery for polling. MMIO callbacks
 * must supply correct access widths and ordering for the target architecture.
 * No DMA or write command is issued. After any error, discard the entire output
 * and let the provider perform controller/card recovery before another request.
 * The output may be partially modified on an error.
 */
int emmc_pio_read512(struct emmc_pio_host *host, uint64_t lba,
                     void *output, size_t output_size);

#endif
