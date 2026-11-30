/* SPDX-License-Identifier: MIT */
#include "emmc_identify.h"

#define OCR_VOLTAGES UINT32_C(0x00ff8080)
#define OCR_SECTOR_MODE UINT32_C(0x40000000)
#define OCR_ACCESS_MODE UINT32_C(0x60000000)
#define OCR_POWER_READY UINT32_C(0x80000000)
#define POWER_POLL_US UINT32_C(10000)
#define READY_POLL_US UINT32_C(1000)

static int valid_request(const struct emmc_pio_host *host,
                          const struct emmc_identify_options *options,
                          const struct emmc_card_info *info)
{
    return host && options && info && host->ops && host->ops->read32 &&
           host->ops->write16 && host->ops->write32 && host->ops->now_us &&
           host->ops->delay_us && host->poll_interval_us &&
           host->command_timeout_us >= host->poll_interval_us &&
           host->data_timeout_us >= host->poll_interval_us && options->rca &&
           options->ocr_voltages && !(options->ocr_voltages & ~OCR_VOLTAGES) &&
           options->identification_clock_hz >= 100000 &&
           options->identification_clock_hz <= 400000 &&
           options->power_up_timeout_us >= 1000000 &&
           options->power_up_timeout_us <= 2000000 &&
           options->ready_timeout_us >= 1000 && options->ready_timeout_us <= 2000000 &&
           options->ready_timeout_us >= host->poll_interval_us &&
           options->power_up_timeout_us >= host->poll_interval_us;
}

static uint32_t remaining(struct emmc_pio_host *host, uint64_t started,
                           uint32_t budget)
{
    uint64_t elapsed = host->ops->now_us(host->context) - started;
    return elapsed >= budget ? 0 : budget - (uint32_t)elapsed;
}

/* Bound an individual command by the remaining stage budget, without changing
 * the caller's configured timeouts. Diagnostic fields still describe the last
 * actual request. The provider contract requires serialized access. */
static int stage_command(struct emmc_pio_host *host, uint8_t command,
                           uint32_t argument, uint32_t response[4], uint32_t left)
{
    struct emmc_pio_host request;
    int result;
    if (left < host->poll_interval_us) return EMMC_PIO_TIMEOUT;
    request = *host;
    if (request.command_timeout_us > left) request.command_timeout_us = left;
    result = emmc_pio_command(&request, command, argument, response);
    host->phase = request.phase;
    host->last_interrupt_status = request.last_interrupt_status;
    host->last_card_status = request.last_card_status;
    return result;
}

static void poll_delay(struct emmc_pio_host *host, uint32_t interval,
                         uint32_t left)
{
    if (left) host->ops->delay_us(host->context, left < interval ? left : interval);
}

static int power_up(struct emmc_pio_host *host,
                      const struct emmc_identify_options *options, uint32_t *ocr)
{
    uint64_t started = host->ops->now_us(host->context);
    uint32_t limit = options->power_up_timeout_us / POWER_POLL_US + 2;
    uint32_t attempt;
    for (attempt = 0; attempt < limit; ++attempt) {
        uint32_t response[4];
        int result = stage_command(host, 1, options->ocr_voltages | OCR_SECTOR_MODE,
                                   response, remaining(host, started, options->power_up_timeout_us));
        if (result && result != EMMC_PIO_BUSY) return result;
        if (!result && (response[0] & OCR_POWER_READY)) {
            if (host->ops->now_us(host->context) - started > options->power_up_timeout_us)
                return EMMC_PIO_TIMEOUT;
            if (!(response[0] & options->ocr_voltages)) return EMMC_IDENTIFY_PROTOCOL;
            if ((response[0] & OCR_ACCESS_MODE) != OCR_SECTOR_MODE)
                return EMMC_IDENTIFY_UNSUPPORTED;
            *ocr = response[0];
            return EMMC_PIO_OK;
        }
        {
            uint32_t left = remaining(host, started, options->power_up_timeout_us);
            if (!left) return EMMC_PIO_TIMEOUT;
            poll_delay(host, POWER_POLL_US, left);
        }
    }
    return EMMC_PIO_TIMEOUT;
}

static int wait_transfer(struct emmc_pio_host *host, uint32_t rca_argument,
                           uint32_t timeout)
{
    uint64_t started = host->ops->now_us(host->context);
    uint32_t limit = timeout / READY_POLL_US + 2;
    uint32_t attempt;
    for (attempt = 0; attempt < limit; ++attempt) {
        uint32_t response[4];
        int result = stage_command(host, 13, rca_argument, response,
                                   remaining(host, started, timeout));
        if (result && result != EMMC_PIO_BUSY) return result;
        if (!result) {
            uint32_t state = (response[0] >> 9) & 15U;
            if (host->ops->now_us(host->context) - started > timeout)
                return EMMC_PIO_TIMEOUT;
            if (state == 4 && (response[0] & UINT32_C(0x100))) return EMMC_PIO_OK;
            if (state != 3 && state != 4 && state != 5 && state != 7)
                return EMMC_IDENTIFY_PROTOCOL;
        }
        {
            uint32_t left = remaining(host, started, timeout);
            if (!left) return EMMC_PIO_TIMEOUT;
            poll_delay(host, READY_POLL_US, left);
        }
    }
    return EMMC_PIO_TIMEOUT;
}

int emmc_identify_card(struct emmc_pio_host *host,
                       const struct emmc_identify_options *options,
                       struct emmc_card_info *info)
{
    struct emmc_card_info card;
    uint8_t ext[512];
    uint32_t response[4], rca_argument, crc_delay;
    int result;

    if (!valid_request(host, options, info)) return EMMC_PIO_INVALID;
    host->sectors = 0;
    host->block_addressed = 0;
    rca_argument = (uint32_t)options->rca << 16;
    host->ops->delay_us(host->context, 1000);
    result = emmc_pio_command(host, 0, 0, response);
    if (result) return result;
    host->ops->delay_us(host->context, 2000);
    result = power_up(host, options, &card.ocr);
    if (result) return result;
    /* The reference host needs three identification-clock cycles after CMD1
     * before enabling CRC checks on the next command. Round up to whole us. */
    crc_delay = (3000000U + options->identification_clock_hz - 1U) /
                options->identification_clock_hz;
    host->ops->delay_us(host->context, crc_delay);
    result = emmc_pio_command(host, 2, 0, card.cid);
    if (result) return result;
    result = emmc_pio_command(host, 3, rca_argument, response);
    if (result) return result;
    result = emmc_pio_command(host, 9, rca_argument, card.csd);
    if (result) return result;
    card.csd_structure = (uint8_t)(card.csd[0] >> 30);
    if (!card.csd_structure || ((card.csd[0] >> 26) & 15U) != 4)
        return EMMC_IDENTIFY_UNSUPPORTED;
    result = emmc_pio_command(host, 7, rca_argument, response);
    if (result) return result;
    result = wait_transfer(host, rca_argument, options->ready_timeout_us);
    if (result) return result;
    result = emmc_pio_read_ext_csd(host, ext, sizeof(ext));
    if (result) return result;
    card.ext_csd_revision = ext[192];
    if ((card.csd_structure == 3 && ext[194] > 2) || card.ext_csd_revision < 3 ||
        (card.ext_csd_revision >= 6 && ext[61] != 0) || (ext[179] & 7U))
        return EMMC_IDENTIFY_UNSUPPORTED;
    card.sectors = (uint32_t)ext[212] | ((uint32_t)ext[213] << 8) |
                   ((uint32_t)ext[214] << 16) | ((uint32_t)ext[215] << 24);
    if (!card.sectors) return EMMC_IDENTIFY_PROTOCOL;
    result = wait_transfer(host, rca_argument, options->ready_timeout_us);
    if (result) return result;
    card.rca = options->rca;
    *info = card;
    host->block_addressed = 1;
    host->sectors = card.sectors;
    return EMMC_PIO_OK;
}
