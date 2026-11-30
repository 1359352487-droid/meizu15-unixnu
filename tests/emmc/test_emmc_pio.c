/* SPDX-License-Identifier: MIT */
#include "emmc_pio.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum scenario { NORMAL, CMD_TIMEOUT, BUFFER_TIMEOUT, TRANSFER_TIMEOUT,
                CMD_CRC, DATA_CRC, MID_DATA_CRC, CARD_ERROR, SIMULTANEOUS };
struct write_record { uint16_t offset; unsigned width; uint32_t value; };
struct model {
    enum scenario scenario;
    uint64_t time;
    unsigned delays, fifo_words, reads, issued, command_ack;
    uint32_t present, stale, card_event;
    int frozen_timer;
    struct write_record writes[32];
    unsigned write_count;
};

static uint32_t model_read(void *context, uint16_t offset)
{
    struct model *m = context;
    ++m->reads;
    assert(m->reads < 10000);
    if (offset == 0x24) return m->present;
    if (offset == 0x10) return m->scenario == CARD_ERROR ? (1U << 22) : 0x900;
    if (offset == 0x20) {
        unsigned i = m->fifo_words++;
        assert(m->issued && m->command_ack && i < 128);
        return ((i*4U) & 255U) | (((i*4U+1U) & 255U) << 8) |
               (((i*4U+2U) & 255U) << 16) | (((i*4U+3U) & 255U) << 24);
    }
    assert(offset == 0x30);
    if (!m->issued) return m->stale | m->card_event;
    if (!m->command_ack) {
        if (m->scenario == CMD_TIMEOUT) return m->card_event;
        if (m->scenario == CMD_CRC) return m->card_event | 1U | (1U << 17);
        return m->card_event | 1U | (m->scenario == SIMULTANEOUS ? 0x20U : 0U);
    }
    if (m->scenario == BUFFER_TIMEOUT) return m->card_event;
    if (m->scenario == DATA_CRC ||
        (m->scenario == MID_DATA_CRC && m->fifo_words >= 64))
        return m->card_event | (1U << 21);
    if (m->fifo_words < 128) return m->card_event | 0x20U;
    return m->card_event | (m->scenario == TRANSFER_TIMEOUT ? 0U : 2U);
}

static void record(struct model *m, uint16_t offset, unsigned width, uint32_t value)
{
    assert(m->write_count < 32);
    m->writes[m->write_count++] = (struct write_record){offset, width, value};
    /* The transport must never write payload data or change clock/power state. */
    assert(offset == 0x04 || offset == 0x06 || offset == 0x08 ||
           offset == 0x0c || offset == 0x0e || offset == 0x30);
}

static void model_write16(void *context, uint16_t offset, uint16_t value)
{
    struct model *m = context;
    record(m, offset, 16, value);
    if (offset == 0x0e) {
        assert(value == ((17U << 8) | 0x3aU));
        assert(!m->issued && !m->stale);
        ++m->issued;
    }
    if (offset == 0x0c) assert(value == 0x10);
    if (offset == 0x04) assert(value == 512);
    if (offset == 0x06) assert(value == 1);
}

static void model_write32(void *context, uint16_t offset, uint32_t value)
{
    struct model *m = context;
    record(m, offset, 32, value);
    if (offset == 0x30) {
        assert(!(value & 0x40U));
        m->stale &= ~value;
        if (m->issued && (value & 1U)) m->command_ack = 1;
    }
}

static uint64_t model_time(void *context)
{
    struct model *m = context;
    return m->frozen_timer ? 0 : m->time;
}

static void model_delay(void *context, uint32_t duration)
{
    struct model *m = context;
    m->time += duration;
    ++m->delays;
}

static const struct emmc_pio_ops operations = {
    model_read, model_write16, model_write32, model_time, model_delay
};

static struct emmc_pio_host host(struct model *m)
{
    struct emmc_pio_host h;
    memset(m, 0, sizeof(*m));
    memset(&h, 0, sizeof(h));
    h.ops = &operations;
    h.context = m;
    h.sectors = 244277248;
    h.command_timeout_us = 100;
    h.data_timeout_us = 200;
    h.poll_interval_us = 10;
    h.block_addressed = 1;
    return h;
}

static uint32_t argument(const struct model *m)
{
    unsigned i;
    for (i = 0; i < m->write_count; ++i)
        if (m->writes[i].offset == 0x08) return m->writes[i].value;
    assert(0);
    return 0;
}

static void successful_reads(void)
{
    enum scenario s;
    for (s = NORMAL; s <= SIMULTANEOUS; s = SIMULTANEOUS) {
        struct model m;
        struct emmc_pio_host h = host(&m);
        unsigned char storage[514];
        unsigned i;
        memset(storage, 0xa5, sizeof(storage));
        m.scenario = s;
        m.stale = 0x00018023;
        m.card_event = 0x40;
        assert(emmc_pio_read512(&h, 1234, storage+1, 512) == EMMC_PIO_OK);
        assert(h.phase == EMMC_PIO_IDLE && m.fifo_words == 128 && m.issued == 1);
        assert(argument(&m) == 1234 && m.card_event == 0x40 && !m.stale);
        assert(storage[0] == 0xa5 && storage[513] == 0xa5);
        for (i = 0; i < 512; ++i) assert(storage[i+1] == (unsigned char)i);
        if (s == SIMULTANEOUS) break;
    }
}

static void addressing_and_validation(void)
{
    struct model m;
    struct emmc_pio_host h = host(&m);
    unsigned char bytes[512];
    h.block_addressed = 0;
    assert(emmc_pio_read512(&h, 3, bytes, sizeof(bytes)) == EMMC_PIO_OK);
    assert(argument(&m) == 1536);
    h = host(&m);
    h.sectors = UINT64_C(1) << 34;
    h.block_addressed = 0;
    assert(emmc_pio_read512(&h, UINT32_MAX/512U+1U, bytes, 512) == EMMC_PIO_INVALID);
    h.block_addressed = 1;
    assert(emmc_pio_read512(&h, (uint64_t)UINT32_MAX+1U, bytes, 512) == EMMC_PIO_INVALID);
    assert(emmc_pio_read512(&h, 0, bytes, 511) == EMMC_PIO_INVALID);
    assert(emmc_pio_read512(&h, 0, NULL, 512) == EMMC_PIO_INVALID);
    assert(emmc_pio_read512(NULL, 0, bytes, 512) == EMMC_PIO_INVALID);
    h.sectors = 20;
    assert(emmc_pio_read512(&h, 20, bytes, 512) == EMMC_PIO_INVALID);
    h.poll_interval_us = 0;
    assert(emmc_pio_read512(&h, 0, bytes, 512) == EMMC_PIO_INVALID);
    assert(!m.write_count && !m.reads);
    h = host(&m);
    m.present = 2;
    assert(emmc_pio_read512(&h, 0, bytes, 512) == EMMC_PIO_BUSY);
    assert(!m.write_count);
}

static void failures_are_bounded(void)
{
    enum scenario scenarios[] = {CMD_TIMEOUT, BUFFER_TIMEOUT, TRANSFER_TIMEOUT,
                                CMD_CRC, DATA_CRC, MID_DATA_CRC, CARD_ERROR};
    unsigned i;
    for (i = 0; i < sizeof(scenarios)/sizeof(scenarios[0]); ++i) {
        struct model m;
        struct emmc_pio_host h = host(&m);
        unsigned char bytes[512];
        int expected = i < 3 ? EMMC_PIO_TIMEOUT :
                       scenarios[i] == CARD_ERROR ? EMMC_PIO_CARD_ERROR : EMMC_PIO_HOST_ERROR;
        m.scenario = scenarios[i];
        assert(emmc_pio_read512(&h, 0, bytes, 512) == expected);
        assert(m.delays <= 22 && m.issued == 1);
        if (scenarios[i] == MID_DATA_CRC) assert(m.fifo_words == 64);
        if (scenarios[i] == CMD_CRC || scenarios[i] == DATA_CRC || scenarios[i] == CARD_ERROR)
            assert(!m.fifo_words);
        if (i < 3) {
            struct model frozen;
            struct emmc_pio_host broken_clock = host(&frozen);
            frozen.scenario = scenarios[i];
            frozen.frozen_timer = 1;
            assert(emmc_pio_read512(&broken_clock, 0, bytes, 512) == EMMC_PIO_TIMEOUT);
            assert(frozen.delays <= 22);
        }
    }
    {
        struct model m;
        struct emmc_pio_host h = host(&m);
        unsigned char bytes[512];
        m.time = UINT64_MAX-50;
        m.scenario = CMD_TIMEOUT;
        assert(emmc_pio_read512(&h, 0, bytes, 512) == EMMC_PIO_TIMEOUT);
        assert(m.delays <= 12);
    }
}

int main(void)
{
    successful_reads();
    addressing_and_validation();
    failures_are_bounded();
    puts("PASS emmc PIO CMD17 model: success, addressing, widths, W1C, errors, partial data and bounded timeouts");
    return 0;
}
