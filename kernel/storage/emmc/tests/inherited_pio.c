/* SPDX-License-Identifier: MIT */
#include "../emmc_pio.h"

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

enum {
    SIZE = 0x04, COUNT = 0x06, ARG = 0x08, MODE = 0x0c, CMD = 0x0e,
    RESP = 0x10, BUFFER = 0x20, STATE = 0x24, POWER = 0x28,
    CLOCK = 0x2c, STATUS = 0x30, ENABLE = 0x34, SIGNAL = 0x38
};

struct model {
    uint32_t state, clock, status, enable, signal, r1, argument;
    uint16_t size, count, mode;
    unsigned commands, reads, writes;
    bool early, busy, silent, data_error, missing_complete, ext_csd;
    uint64_t now;
};

static uint32_t
model_read(void *context, uint16_t offset)
{
    struct model *m = context;
    switch (offset) {
    case STATE: return m->busy ? 3 : m->state;
    case POWER: return 0x0100;
    case CLOCK: return m->clock;
    case ENABLE: return m->enable;
    case SIGNAL: return m->signal;
    case STATUS: return m->status;
    case RESP:
        assert(m->commands == 1 && !m->silent);
        return m->r1;
    case BUFFER:
        assert(!!(m->status & 0x20) == !m->early);
        assert(m->reads < 128);
        if (++m->reads == 128 && !m->missing_complete)
            m->status |= 2;
        return 0xaa551234;
    default: assert(false); return 0;
    }
}

static void
model_write16(void *context, uint16_t offset, uint16_t value)
{
    struct model *m = context;
    ++m->writes;
    switch (offset) {
    case SIZE: m->size = value; break;
    case COUNT: m->count = value; break;
    case MODE: m->mode = value; break;
    case CMD:
        assert(value == (m->ext_csd ? 0x083a : 0x113a));
        assert(m->size == 512 && m->count == 1 && m->mode == 0x10);
        assert(m->argument == (m->ext_csd ? 0U : 1U));
        assert((m->enable & 0x23) == 0x23 && (m->signal & 0x23) == 0);
        ++m->commands;
        if (!m->silent)
            m->status = m->data_error ? 0x208001 : 0x21;
        break;
    default: assert(false);
    }
}

static void
model_write32(void *context, uint16_t offset, uint32_t value)
{
    struct model *m = context;
    ++m->writes;
    switch (offset) {
    case ARG: m->argument = value; break;
    case STATUS: m->status &= ~value; break;
    case ENABLE: m->enable = value; break;
    case SIGNAL: m->signal = value; break;
    default: assert(false);
    }
}

static uint64_t
model_now(void *context)
{
    return ((struct model *)context)->now;
}

static void
model_delay(void *context, uint32_t us)
{
    ((struct model *)context)->now += us;
}

static void
check(struct model m, int expected, enum emmc_pio_phase phase)
{
    static const struct emmc_pio_ops ops = {
        model_read, model_write16, model_write32, model_now, model_delay
    };
    struct emmc_pio_host host = {
        .ops = &ops, .context = &m, .sectors = 2,
        .command_timeout_us = 50, .data_timeout_us = 100,
        .poll_interval_us = 10, .block_addressed = 1, .ack_ready_before_read = m.early,
    };
    uint8_t sector[512];
    memset(sector, 0, sizeof(sector));
    if (m.ext_csd) {
        host.sectors = 0;
        host.block_addressed = 0;
        assert(emmc_pio_read_inherited_ext_csd(&host, sector, sizeof(sector)) == expected);
    } else {
        assert(emmc_pio_read_inherited(&host, 1, sector, sizeof(sector)) == expected);
    }
    assert(host.phase == phase);
    assert(m.signal == 0x121 && m.enable == 0x100);
    if (expected == EMMC_PIO_INACTIVE || expected == EMMC_PIO_BUSY)
        assert(m.writes == 0 && m.commands == 0);
    else
        assert(m.commands == 1);
    if (expected == EMMC_PIO_OK || phase == EMMC_PIO_TRANSFER) {
        assert(m.reads == 128 && m.status == 0);
        assert(sector[0] == 0x34 && sector[1] == 0x12);
        assert(sector[510] == 0x55 && sector[511] == 0xaa);
    } else {
        assert(m.reads == 0);
    }
}

int
main(void)
{
    const uint8_t zeros[512] = {0};
    assert(emmc_pio_sector_crc32(zeros) == 0xb2aa7578);
    struct model m = {.clock = 7, .signal = 0x121, .enable = 0x100};
    struct model ext = m;
    ext.ext_csd = true;
    ext.early = true;
    check(ext, EMMC_PIO_OK, EMMC_PIO_IDLE);
    ext.missing_complete = true;
    check(ext, EMMC_PIO_TIMEOUT, EMMC_PIO_TRANSFER);
    ext.r1 = 0x40000000;
    check(ext, EMMC_PIO_CARD_ERROR, EMMC_PIO_COMMAND);
    check(m, EMMC_PIO_OK, EMMC_PIO_IDLE);
    m.missing_complete = true;
    check(m, EMMC_PIO_TIMEOUT, EMMC_PIO_TRANSFER);
    m.early = true;
    check(m, EMMC_PIO_TIMEOUT, EMMC_PIO_TRANSFER);
    m.missing_complete = false;
    check(m, EMMC_PIO_OK, EMMC_PIO_IDLE);
    m.silent = true;
    check(m, EMMC_PIO_TIMEOUT, EMMC_PIO_COMMAND);
    m.silent = false;
    m.data_error = true;
    check(m, EMMC_PIO_HOST_ERROR, EMMC_PIO_COMMAND);
    m.data_error = false;
    m.r1 = 0x40000000;
    check(m, EMMC_PIO_CARD_ERROR, EMMC_PIO_COMMAND);
    m.r1 = 0;
    m.busy = true;
    check(m, EMMC_PIO_BUSY, EMMC_PIO_IDLE);
    m.busy = false;
    m.clock = 0;
    check(m, EMMC_PIO_INACTIVE, EMMC_PIO_IDLE);
    puts("Inherited SDHCI PIO tests passed");
    return 0;
}
