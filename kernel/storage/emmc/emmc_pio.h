/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_EMMC_PIO_H
#define MEIZU_EMMC_PIO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum emmc_pio_result {
    EMMC_PIO_OK = 0,
    EMMC_PIO_INVALID = -1,
    EMMC_PIO_BUSY = -2,
    EMMC_PIO_TIMEOUT = -3,
    EMMC_PIO_HOST_ERROR = -4,
    EMMC_PIO_CARD_ERROR = -5,
    EMMC_PIO_INACTIVE = -6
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
    int ack_ready_before_read; /* opt-in SDCC1 diagnostic */
};

/*
 * Read exactly one 512-byte block with CMD17 and PIO. This does not initialize
 * the controller or card. The caller must serialize access, set clocks/power,
 * select the card into transfer state, configure 512-byte blocks, enable the
 * required status bits and gate interrupt delivery for polling. MMIO callbacks
 * must supply correct access widths and ordering for the target architecture.
 * No DMA or write command is issued. After a command/data failure, discard the
 * entire output and recover the controller/card before another request. BUSY
 * and INVALID return before issuing a request; the serialized provider may
 * retry after correcting the inhibit/argument condition.
 * The output may be partially modified on an error.
 */
int emmc_pio_read512(struct emmc_pio_host *host, uint64_t lba,
                     void *output, size_t output_size);

/*
 * Probe a quiescent host inherited from firmware. Preserve the interrupt
 * masks and clock/power settings. No reset or initialization is performed.
 * The caller must own the controller, including exclusive interrupt access.
 */
int emmc_pio_read_inherited(struct emmc_pio_host *host, uint64_t lba,
                            void *output, size_t output_size);

/* CRC-32/ISO-HDLC of a sector, equivalent to UEFI CalculateCrc32. */
uint32_t emmc_pio_sector_crc32(const uint8_t sector[512]);

/*
 * Initialization/status commands only: CMD0, CMD1, CMD2, CMD3, CMD7, CMD9,
 * CMD13 and CMD16 (512 bytes). Response format is selected from the command,
 * not from caller-supplied controller flags. CMD7 follows the pinned native
 * MMC reference's R1 selection / no-response deselection convention.
 * response[0] contains R1/R3. R2 is normalized most-significant word first,
 * with the low CRC/end byte zeroed as SDHCI does not supply it. On an error,
 * response is unchanged. Even CMD0 requires a four-word output array.
 * This API configures neither clocks/power nor XNU devices, and does not
 * establish that a selected card is ready: use CMD13 and check its R1 state.
 * No programming, erase, partition switch, bus-width or timing command exists
 * in this interface. The same provider/recovery requirements apply as above.
 */
int emmc_pio_command(struct emmc_pio_host *host, uint8_t command,
                     uint32_t argument, uint32_t response[4]);

/* CMD8 SEND_EXT_CSD: read the selected MMC card's 512-byte EXT_CSD register.
 * This is not the SD-card CMD8 protocol. No card capacity is needed yet.
 * The provider must establish native MMC transfer state first. The register
 * transfer is fixed at 512 bytes, independently of the user-area sector size.
 * Partial output on error must be discarded, as for CMD17.
 */
int emmc_pio_read_ext_csd(struct emmc_pio_host *host,
                         void *output, size_t output_size);
/* Same CMD8 with inherited controller checks and mask restoration. */
int emmc_pio_read_inherited_ext_csd(struct emmc_pio_host *host,
                                    void *output, size_t output_size);

#ifdef __cplusplus
}
#endif

#endif
