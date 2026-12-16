/* SPDX-License-Identifier: MIT */
#include "../emmc_sdcc1_cmd.h"

#include <assert.h>
#include <stdio.h>

struct fixture {
    uint32_t argument, status, vendor, commands, argument_writes;
    uint64_t now;
};

static int read8(void *ctx, uint32_t offset, uint8_t *out)
{
    (void)ctx;
    assert(offset == 0x29);
    *out = 0x0b;
    return 0;
}

static int read16(void *ctx, uint32_t offset, uint16_t *out)
{
    (void)ctx;
    assert(offset == 0x2c);
    *out = 7;
    return 0;
}

static int read32(void *ctx, uint32_t offset, uint32_t *out)
{
    struct fixture *m = ctx;
    switch (offset) {
    case 0x10: assert(m->commands == 2); *out = 0xc0ff8000; break;
    case 0x24: *out = 0; break;
    case 0x30: *out = m->status; break;
    case 0x20c: *out = m->vendor; break;
    default: return -1;
    }
    return 0;
}

static int write16(void *ctx, uint32_t offset, uint16_t value)
{
    struct fixture *m = ctx;
    assert(offset == 0x0e);
    if (m->commands == 0) {
        assert(value == 0 && m->argument == 0);
    } else {
        assert(m->commands == 1 && value == 0x102);
        assert(m->argument == 0x40ff8000);
    }
    assert(++m->commands == m->argument_writes);
    m->status = 1;
    return 0;
}

static int write32(void *ctx, uint32_t offset, uint32_t value)
{
    struct fixture *m = ctx;
    switch (offset) {
    case 0x08: m->argument = value; ++m->argument_writes; break;
    case 0x30: m->status &= ~value; break;
    case 0x20c: m->vendor = value; break;
    default: return -1;
    }
    return 0;
}

static int barrier(void *ctx)
{
    (void)ctx;
    return 0;
}

static uint64_t now(void *ctx)
{
    return ((struct fixture *)ctx)->now;
}

static void delay(void *ctx, uint32_t duration)
{
    ((struct fixture *)ctx)->now += duration;
}

int main(void)
{
    struct fixture m = {.vendor = 2};
    struct emmc_sdcc1_cmd_report report;
    static const struct emmc_sdcc1_cmd_ops ops = {
        read8, read16, read32, write16, write32, barrier, now, delay
    };
    assert(emmc_sdcc1_cmd0_cmd1(&m, &ops, &report) == 0);
    assert(m.commands == 2 && m.argument_writes == 2);
    assert(report.ready && report.cmd1_attempts == 1 && report.ocr == 0xc0ff8000);
    puts("CMD0/CMD1 argument register test passed");
    return 0;
}
