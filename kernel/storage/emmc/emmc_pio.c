/* SPDX-License-Identifier: MIT */
#include "emmc_pio.h"

/* SDHCI register/bit values; see the pinned reference files in README.md. */
enum {
    BLOCK_SIZE = 0x04, BLOCK_COUNT = 0x06, ARGUMENT = 0x08,
    TRANSFER_MODE = 0x0c, COMMAND = 0x0e, RESPONSE = 0x10,
    BUFFER = 0x20, PRESENT_STATE = 0x24, POWER_WORD = 0x28,
    CLOCK_WORD = 0x2c, INT_STATUS = 0x30, INT_ENABLE = 0x34,
    SIGNAL_ENABLE = 0x38
};
#define CMD_INHIBIT UINT32_C(1)
#define DATA_INHIBIT UINT32_C(2)
#define CMD_COMPLETE UINT32_C(1)
#define TRANSFER_COMPLETE UINT32_C(2)
#define BUFFER_READY UINT32_C(0x20)
#define HOST_ERRORS UINT32_C(0xffff8000)
#define REQUEST_STATUS (CMD_COMPLETE | TRANSFER_COMPLETE | BUFFER_READY | HOST_ERRORS)
#define R1_ERRORS (UINT32_C(0xfff80000) | UINT32_C(0x00018008))
#define POWER_BUS_ON UINT32_C(0x0100)
#define CLOCK_READY UINT32_C(0x0007)

static int wait_status(struct emmc_pio_host *host, uint32_t wanted,
                       uint32_t timeout)
{
    const struct emmc_pio_ops *ops = host->ops;
    const uint64_t started = ops->now_us(host->context);
    /* A second bound prevents a broken/non-advancing timer from spinning forever. */
    const uint64_t poll_limit = (uint64_t)timeout / host->poll_interval_us + 2;
    uint64_t count;

    for (count = 0; count < poll_limit; ++count) {
        uint32_t status = ops->read32(host->context, INT_STATUS);
        host->last_interrupt_status = status;
        if (status & HOST_ERRORS) {
            return EMMC_PIO_HOST_ERROR;
        }
        if (status & wanted) {
            return EMMC_PIO_OK;
        }
        if (ops->now_us(host->context) - started >= timeout) {
            break;
        }
        ops->delay_us(host->context, host->poll_interval_us);
    }
    return EMMC_PIO_TIMEOUT;
}

static int valid_host(const struct emmc_pio_host *host)
{
    return host && host->ops && host->ops->read32 && host->ops->write16 &&
           host->ops->write32 && host->ops->now_us && host->ops->delay_us &&
           host->poll_interval_us &&
           host->command_timeout_us >= host->poll_interval_us &&
           host->data_timeout_us >= host->poll_interval_us;
}

static void begin_request(struct emmc_pio_host *host)
{
    host->phase = EMMC_PIO_IDLE;
    host->last_interrupt_status = 0;
    host->last_card_status = 0;
}

uint32_t emmc_pio_sector_crc32(const uint8_t sector[512])
{
    uint32_t crc = UINT32_MAX;
    for (unsigned int i = 0; i < 512; ++i) {
        crc ^= sector[i];
        for (unsigned int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1U) ? UINT32_C(0xedb88320) : 0);
    }
    return crc ^ UINT32_MAX;
}

static int read_data512(struct emmc_pio_host *host, uint8_t command,
                         uint32_t argument, void *output)
{
    const struct emmc_pio_ops *ops;
    uint8_t *bytes = output;
    unsigned int index;
    int result;

    ops = host->ops;
    begin_request(host);
    if (ops->read32(host->context, PRESENT_STATE) & (CMD_INHIBIT | DATA_INHIBIT)) {
        return EMMC_PIO_BUSY;
    }
    /* Acknowledge only this request's stale W1C bits; preserve card/other events. */
    ops->write32(host->context, INT_STATUS, REQUEST_STATUS);
    ops->write16(host->context, BLOCK_SIZE, 512);
    ops->write16(host->context, BLOCK_COUNT, 1);
    ops->write32(host->context, ARGUMENT, argument);
    /* Single block, read direction, no DMA, no auto-command. */
    ops->write16(host->context, TRANSFER_MODE, 0x10);
    host->phase = EMMC_PIO_COMMAND;
    /* R1 short response, CRC/index checking, data present. */
    ops->write16(host->context, COMMAND, ((uint16_t)command << 8) | 0x3aU);
    result = wait_status(host, CMD_COMPLETE, host->command_timeout_us);
    if (result) {
        return result;
    }
    ops->write32(host->context, INT_STATUS, CMD_COMPLETE);
    host->last_card_status = ops->read32(host->context, RESPONSE);
    if (host->last_card_status & R1_ERRORS) {
        return EMMC_PIO_CARD_ERROR;
    }

    host->phase = EMMC_PIO_BUFFER;
    result = wait_status(host, BUFFER_READY, host->data_timeout_us);
    if (result) {
        return result;
    }
    if (host->ack_ready_before_read)
        ops->write32(host->context, INT_STATUS, BUFFER_READY);
    for (index = 0; index < 128; ++index) {
        uint32_t word;
        host->last_interrupt_status = ops->read32(host->context, INT_STATUS);
        if (host->last_interrupt_status & HOST_ERRORS) {
            return EMMC_PIO_HOST_ERROR;
        }
        word = ops->read32(host->context, BUFFER);
        bytes[index*4] = (uint8_t)word;
        bytes[index*4+1] = (uint8_t)(word >> 8);
        bytes[index*4+2] = (uint8_t)(word >> 16);
        bytes[index*4+3] = (uint8_t)(word >> 24);
    }
    if (!host->ack_ready_before_read)
        ops->write32(host->context, INT_STATUS, BUFFER_READY);
    host->phase = EMMC_PIO_TRANSFER;
    result = wait_status(host, TRANSFER_COMPLETE, host->data_timeout_us);
    if (result) {
        return result;
    }
    ops->write32(host->context, INT_STATUS, TRANSFER_COMPLETE);
    host->phase = EMMC_PIO_IDLE;
    return EMMC_PIO_OK;
}

int emmc_pio_read512(struct emmc_pio_host *host, uint64_t lba,
                     void *output, size_t output_size)
{
    uint32_t argument;
    if (!valid_host(host) || !output || output_size < 512 || !host->sectors ||
        lba >= host->sectors || lba > UINT32_MAX ||
        (!host->block_addressed && lba > UINT32_MAX / 512U)) {
        return EMMC_PIO_INVALID;
    }
    argument = host->block_addressed ? (uint32_t)lba : (uint32_t)lba * 512U;
    return read_data512(host, 17, argument, output);
}

int emmc_pio_read_ext_csd(struct emmc_pio_host *host,
                         void *output, size_t output_size)
{
    if (!valid_host(host) || !output || output_size < 512) {
        return EMMC_PIO_INVALID;
    }
    return read_data512(host, 8, 0, output);
}

static int read_inherited(struct emmc_pio_host *host, uint64_t lba,
                          void *output, size_t output_size, int ext_csd)
{
    const struct emmc_pio_ops *ops;
    uint32_t enable, signal;
    int result;

    if (!valid_host(host) || !output || output_size < 512 ||
        (!ext_csd && (!host->block_addressed || lba >= host->sectors || lba > UINT32_MAX)))
        return EMMC_PIO_INVALID;
    begin_request(host);
    ops = host->ops;
    if ((ops->read32(host->context, CLOCK_WORD) & CLOCK_READY) != CLOCK_READY ||
        !(ops->read32(host->context, POWER_WORD) & POWER_BUS_ON))
        return EMMC_PIO_INACTIVE;
    if (ops->read32(host->context, PRESENT_STATE) & (CMD_INHIBIT | DATA_INHIBIT))
        return EMMC_PIO_BUSY;
    enable = ops->read32(host->context, INT_ENABLE);
    signal = ops->read32(host->context, SIGNAL_ENABLE);
    ops->write32(host->context, SIGNAL_ENABLE, signal & ~REQUEST_STATUS);
    ops->write32(host->context, INT_ENABLE, enable | (REQUEST_STATUS & ~UINT32_C(0x8000)));
    result = ext_csd ? emmc_pio_read_ext_csd(host, output, output_size) :
        emmc_pio_read512(host, lba, output, output_size);
    ops->write32(host->context, INT_ENABLE, enable);
    ops->write32(host->context, SIGNAL_ENABLE, signal);
    return result;
}

int emmc_pio_read_inherited(struct emmc_pio_host *host, uint64_t lba,
                            void *output, size_t output_size)
{
    return read_inherited(host, lba, output, output_size, 0);
}

int emmc_pio_read_inherited_ext_csd(struct emmc_pio_host *host,
                                    void *output, size_t output_size)
{
    return read_inherited(host, 0, output, output_size, 1);
}

int emmc_pio_command(struct emmc_pio_host *host, uint8_t command,
                     uint32_t argument, uint32_t response[4])
{
    const struct emmc_pio_ops *ops;
    uint16_t flags;
    uint32_t words[4] = {0, 0, 0, 0};
    unsigned index;
    int result;

    if (!valid_host(host) || !response) {
        return EMMC_PIO_INVALID;
    }
    switch (command) {
    case 0:
        if (argument) return EMMC_PIO_INVALID;
        flags = 0; /* no response */
        break;
    case 1:
        /* Native MMC OCR query/negotiation: known voltage bits and sector mode. */
        if (argument & ~UINT32_C(0x40ff8080)) return EMMC_PIO_INVALID;
        flags = 2; /* R3: neither CRC nor command-index checking */
        break;
    case 2:
        if (argument) return EMMC_PIO_INVALID;
        flags = 9; /* R2: long response, CRC but no command-index check */
        break;
    case 3:
    case 9:
    case 13:
        if (!(argument >> 16) || (argument & UINT32_C(0xffff)))
            return EMMC_PIO_INVALID;
        flags = command == 9 ? 9 : 0x1a;
        break;
    case 7:
        if (argument & UINT32_C(0xffff)) return EMMC_PIO_INVALID;
        flags = argument ? 0x1a : 0;
        break;
    case 16:
        if (argument != 512) return EMMC_PIO_INVALID;
        flags = 0x1a;
        break;
    default:
        return EMMC_PIO_INVALID;
    }
    ops = host->ops;
    begin_request(host);
    if (ops->read32(host->context, PRESENT_STATE) & (CMD_INHIBIT | DATA_INHIBIT)) {
        return EMMC_PIO_BUSY;
    }
    ops->write32(host->context, INT_STATUS, REQUEST_STATUS);
    ops->write32(host->context, ARGUMENT, argument);
    ops->write16(host->context, TRANSFER_MODE, 0);
    host->phase = EMMC_PIO_COMMAND;
    ops->write16(host->context, COMMAND, ((uint16_t)command << 8) | flags);
    result = wait_status(host, CMD_COMPLETE, host->command_timeout_us);
    if (result) return result;
    ops->write32(host->context, INT_STATUS, CMD_COMPLETE);
    if (flags == 9) {
        /* SDHCI strips the last CRC/end byte from a 136-bit R2 response. */
        uint32_t raw[4];
        for (index = 0; index < 4; ++index)
            raw[index] = ops->read32(host->context, RESPONSE + 4U * index);
        words[0] = (raw[3] << 8) | (raw[2] >> 24);
        words[1] = (raw[2] << 8) | (raw[1] >> 24);
        words[2] = (raw[1] << 8) | (raw[0] >> 24);
        words[3] = raw[0] << 8;
    } else if (flags) {
        words[0] = ops->read32(host->context, RESPONSE);
        if (flags == 0x1a) {
            host->last_card_status = words[0];
            if (words[0] & R1_ERRORS) return EMMC_PIO_CARD_ERROR;
        }
    }
    for (index = 0; index < 4; ++index) response[index] = words[index];
    host->phase = EMMC_PIO_IDLE;
    return EMMC_PIO_OK;
}
