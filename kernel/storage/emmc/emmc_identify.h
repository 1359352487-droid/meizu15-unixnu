/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_EMMC_IDENTIFY_H
#define MEIZU_EMMC_IDENTIFY_H

#include "emmc_pio.h"

#ifdef __cplusplus
extern "C" {
#endif

enum emmc_identify_result {
    EMMC_IDENTIFY_UNSUPPORTED = -6,
    EMMC_IDENTIFY_PROTOCOL = -7
};

struct emmc_identify_options {
    uint32_t ocr_voltages;
    uint32_t identification_clock_hz;
    uint32_t power_up_timeout_us;
    uint32_t ready_timeout_us;
    uint16_t rca;
};

struct emmc_card_info {
    uint64_t sectors;
    uint32_t cid[4];
    uint32_t csd[4];
    uint32_t ocr;
    uint16_t rca;
    uint8_t ext_csd_revision;
    uint8_t csd_structure;
};

/*
 * Identify one native MMC card on an already prepared bus. The provider must
 * supply stable power, native-mode pins (including DAT3/nCS pulled high), a
 * 100-400 kHz clock, a quiescent standard-SDHCI controller and the same polling
 * serialization/status/MMIO contract as emmc_pio.h. This does not bring up or
 * reset the controller, switch voltage/timing/bus width or access partitions.
 *
 * The sequence resets the card, negotiates sector addressing with bounded CMD1
 * polling, reads CID/CSD, assigns/selects an RCA, waits for transfer state,
 * reads EXT_CSD and confirms ready/transfer state again. It currently accepts
 * SPEC_VERS=4, EXT_CSD revision>=3, known EXT_CSD structure, the user partition
 * and active 512-byte data sectors. A future EXT_CSD revision remains accepted
 * when its known layout/sector fields are compatible. Unsupported formats are
 * rejected without guessing a capacity or switching a partition.
 *
 * power_up_timeout_us must be 1-2 seconds; ready_timeout_us must be 1 ms-2 s.
 * These bound their respective polling stages, including command time. A
 * second iteration bound handles frozen/wrapping clocks; it cannot repair a
 * provider that fails to implement hardware delays correctly.
 *
 * Invalid arguments perform no MMIO and leave host/info untouched. Once an
 * attempt starts, host capacity/addressing are invalidated until full success;
 * info is committed only on success. On failure, the provider must recover
 * before another operation. Only BUSY before a command was issued is retried
 * inside CMD1/CMD13 polling. No user-data write/erase/switch command is sent.
 * Returns EMMC_PIO_* transport results or EMMC_IDENTIFY_* rejection results.
 */
int emmc_identify_card(struct emmc_pio_host *host,
                       const struct emmc_identify_options *options,
                       struct emmc_card_info *info);

#ifdef __cplusplus
}
#endif
#endif
