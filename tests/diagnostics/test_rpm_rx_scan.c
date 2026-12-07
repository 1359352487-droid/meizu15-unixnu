#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "rpm_rx_scan.h"

static uint8_t memory[0x7000];
static uint8_t before[0x7000];
static unsigned scenario;
static unsigned reads;
static unsigned fail_at;
static unsigned mutating_reads;

static uint32_t read32_at(uint32_t offset)
{
    uint32_t value;
    memcpy(&value, memory + offset, 4);
    return value;
}

static void write32_at(uint32_t offset, uint32_t value)
{
    memcpy(memory + offset, &value, 4);
}

static void write16_at(uint32_t offset, uint16_t value)
{
    memcpy(memory + offset, &value, 2);
}

static void put_frame(uint32_t ring_offset, uint16_t command,
    uint16_t parameter1, uint32_t parameter2)
{
    uint32_t at = 0x908 + ring_offset;
    write16_at(at, command);
    write16_at(at + 2, parameter1);
    write32_at(at + 4, parameter2);
}

static int read32(void *context, uint32_t offset, uint32_t *value)
{
    assert(context == memory && !(offset & 3) && offset < sizeof(memory));
    if (++reads == fail_at) return -1;
    *value = read32_at(offset);
    if (scenario == 3 && offset == 0x904) {
        uint32_t next = *value + 8;
        if (next >= 0x6f8) next = 0;
        write32_at(0x904, next);
        ++mutating_reads;
    }
    return 0;
}

static int barrier(void *context)
{
    assert(context == memory);
    return 0;
}

static const struct rpm_rx_scan_ops ops = { read32, barrier };

static void set_layout(void)
{
    write32_at(0x6f00, 0x67727430);
    write32_at(0x6f04, 2);
    write32_at(0x6f08, 0x61703272);
    write32_at(0x6f0c, 0x200);
    write32_at(0x6f10, 0x6f8);
    write32_at(0x6f14, 0x72326170);
    write32_at(0x6f18, 0x900);
    write32_at(0x6f1c, 0x6f8);
}

static void add_open(uint32_t ring_offset, uint16_t channel, const char *name)
{
    uint32_t bytes = (uint32_t)strlen(name) + 1;
    put_frame(ring_offset, 2, channel, bytes);
    memcpy(memory + 0x910 + ring_offset, name, bytes);
}

static void reset(void)
{
    memset(memory, 0, sizeof(memory));
    set_layout();
    write32_at(0x204, 8);
    write32_at(0x904, 24);
    put_frame(0, 0, 1, 0);
    add_open(8, 7, "abc");

    if (scenario == 1) {
        write32_at(0x904, 0);
    } else if (scenario == 2) {
        write32_at(0x900, 0x6f0);
        write32_at(0x904, 0x20);
        put_frame(0x6f0, 0, 1, 0);
        put_frame(0x6f8 - 0x6f8, 13, 0, 0);
        put_frame(8, 13, 0, 0);
        put_frame(16, 0, 1, 0);
        put_frame(24, 13, 0, 0);
    } else if (scenario == 4) {
        put_frame(0, 5, 1, 0);
    } else if (scenario == 5) {
        write32_at(0x904, 16);
    } else if (scenario == 6) {
        write32_at(0x6f00, 0);
    } else if (scenario == 7) {
        write32_at(0x904, 0x6f9);
    } else if (scenario == 8) {
        write32_at(0x904, 48);
        put_frame(24, 9, 3, 9);
        write32_at(0x928, 8);
        write32_at(0x92c, 0);
        memcpy(memory + 0x930, "12345678", 8);
    }
    memcpy(before, memory, sizeof(memory));
}

int main(void)
{
    unsigned cases = 0;
    struct rpm_rx_scan_report report;

    scenario = 0; fail_at = 0; reads = 0; reset();
    int result = rpm_rx_scan(memory, &ops, 0x7000, 1024, &report);
    if (result) {
        printf("scan failure %d stage %u offset %u command %u p1 %u p2 %u stable %u used %u captured %u\n",
            result, report.stage, report.bad_offset, report.bad_command,
            report.bad_parameter1, report.bad_parameter2, report.stable,
            report.used_bytes, report.captured_bytes);
        fflush(stdout);
    }
    assert(result == 0);
    assert(report.stable && report.used_bytes == 24 && report.captured_bytes == 24);
    assert(report.frames == 2 && report.frame[0].command == 0 &&
           report.frame[0].parameter1 == 1 && report.frame[0].length == 8);
    assert(report.frame[1].command == 2 && report.frame[1].parameter1 == 7 &&
           report.frame[1].length == 16);
    assert(!memcmp(before, memory, sizeof(memory))); ++cases;

    scenario = 1; reads = 0; reset();
    assert(rpm_rx_scan(memory, &ops, 0x7000, 1024, &report) == 0);
    assert(report.stable && report.used_bytes == 0 && report.frames == 0);
    assert(!memcmp(before, memory, sizeof(memory))); ++cases;

    scenario = 2; reads = 0; reset();
    assert(rpm_rx_scan(memory, &ops, 0x7000, 1024, &report) == 0);
    assert(report.stable && report.used_bytes == 40 && report.frames == 5);
    assert(report.frame[0].command == 0 && report.frame[1].command == 13 &&
           report.frame[2].command == 13 && report.frame[3].command == 0 &&
           report.frame[4].command == 13);
    assert(!memcmp(before, memory, sizeof(memory))); ++cases;

    scenario = 3; reads = 0; mutating_reads = 0; reset();
    int unstable_result = rpm_rx_scan(memory, &ops, 0x7000, 1024, &report);
    assert(unstable_result == RPM_RX_SCAN_UNSTABLE);
    assert(report.samples == 3 && !report.stable && mutating_reads == 6); ++cases;

    scenario = 4; reads = 0; reset();
    assert(rpm_rx_scan(memory, &ops, 0x7000, 1024, &report) == RPM_RX_SCAN_PROTOCOL);
    assert(report.bad_offset == 0 && report.bad_command == 5);
    assert(!memcmp(before, memory, sizeof(memory))); ++cases;

    scenario = 5; reads = 0; reset();
    int truncated_result = rpm_rx_scan(memory, &ops, 0x7000, 1024, &report);
    assert(truncated_result == RPM_RX_SCAN_PROTOCOL);
    assert(report.bad_offset == 8 && report.bad_command == 2); ++cases;

    scenario = 6; reads = 0; reset();
    assert(rpm_rx_scan(memory, &ops, 0x7000, 1024, &report) == RPM_RX_SCAN_TOC);
    assert(report.stage == 1 && !report.frames); ++cases;

    scenario = 7; reads = 0; reset();
    assert(rpm_rx_scan(memory, &ops, 0x7000, 1024, &report) == RPM_RX_SCAN_STATE);
    assert(report.stage == 2); ++cases;

    scenario = 8; reads = 0; reset();
    assert(rpm_rx_scan(memory, &ops, 0x7000, 1024, &report) == 0);
    assert(report.frames == 3 && report.frame[2].command == 9 &&
           report.frame[2].length == 24);
    assert(!memcmp(before, memory, sizeof(memory))); ++cases;

    scenario = 0; reads = 0; reset();
    assert(rpm_rx_scan(memory, &ops, 0x7000, 0, &report) == RPM_RX_SCAN_INVALID);
    assert(rpm_rx_scan(memory, &ops, 0x7000, 0x6f9, &report) == RPM_RX_SCAN_INVALID);
    assert(rpm_rx_scan(memory, NULL, 0x7000, 1024, &report) == RPM_RX_SCAN_INVALID); ++cases;

    scenario = 0; reads = 0; fail_at = 20; reset();
    assert(rpm_rx_scan(memory, &ops, 0x7000, 1024, &report) == RPM_RX_SCAN_IO);
    assert(reads == 20); ++cases;

    printf("PASS RPM RX scan559: %u cases, stable TOC/index snapshot, wrap, parsing, unsupported/truncated frames, no queue/index writes\n", cases);
    return 0;
}
