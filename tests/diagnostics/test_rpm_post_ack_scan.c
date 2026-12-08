/* 校验563在双ACK完成后只读等待新RX帧，不推进新读索引。 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "rpm_post_ack_scan.h"

static uint8_t memory[0x7000];
static unsigned scenario, notifies, delays, writes_after_ack;
static uint64_t clock_value;

static uint32_t rd32(uint32_t offset)
{
    uint32_t value;
    memcpy(&value, memory + offset, 4);
    return value;
}

static void wr32(uint32_t offset, uint32_t value)
{
    memcpy(memory + offset, &value, 4);
}

static void put_open(uint32_t offset, uint16_t channel,
    const char *name, uint32_t bytes)
{
    wr32(0x908 + offset, (uint32_t)channel << 16 | 2);
    wr32(0x90c + offset, bytes);
    memcpy(memory + 0x908 + offset + 8, name, bytes);
}

static int read32(void *context, uint32_t offset, uint32_t *value)
{
    assert(context == memory && value && !(offset & 3) && offset < sizeof(memory));
    *value = rd32(offset);
    return 0;
}

static int write32(void *context, uint32_t offset, uint32_t value)
{
    assert(context == memory && !(offset & 3) && offset < sizeof(memory));
    if (rd32(0x900) == 64)
        ++writes_after_ack;
    wr32(offset, value);
    return 0;
}

static int barrier(void *context)
{
    assert(context == memory);
    return 0;
}

static int notify(void *context)
{
    assert(context == memory);
    ++notifies;
    if (notifies == 1) {
        wr32(0x200, 8);
        wr32(0x904, 64);
        wr32(0x908, 0x00010000);
        wr32(0x90c, 0);
        wr32(0x910, 0x00010001);
        wr32(0x914, 0);
        put_open(16, 2, "rpm_requests", 13);
        put_open(40, 3, "glink_ssr", 10);
    } else {
        wr32(0x200, 24);
    }
    return 0;
}

static uint64_t now_us(void *context)
{
    assert(context == memory);
    return clock_value;
}

static void delay_us(void *context, uint32_t microseconds)
{
    assert(context == memory && microseconds == 1000);
    ++delays;
    clock_value += microseconds;
    if (scenario == 2 && delays == 1) {
        wr32(0x904, 72);
        wr32(0x948, 13);
        wr32(0x94c, 0);
        wr32(0x950, 0);
    }
}

static const struct rpm_version_once_ops ops = {
    read32, write32, barrier, notify, now_us, delay_us
};

static void reset(unsigned selected)
{
    memset(memory, 0, sizeof(memory));
    scenario = selected;
    notifies = delays = writes_after_ack = 0;
    clock_value = 100;
    wr32(0x6f00, 0x67727430);
    wr32(0x6f04, 2);
    wr32(0x6f08, 0x61703272);
    wr32(0x6f0c, 0x200);
    wr32(0x6f10, 0x6f8);
    wr32(0x6f14, 0x72326170);
    wr32(0x6f18, 0x900);
    wr32(0x6f1c, 0x6f8);
}

int main(void)
{
    struct rpm_post_ack_scan_report report;
    unsigned cases = 0;

    reset(1);
    assert(rpm_post_ack_scan(memory, &ops, 5000, 5000, 2000, 1024,
        &report) == 0);
    assert(report.open_ack_result == 0 && report.open_ack.complete);
    assert(report.observed == 0 && report.used_bytes == 0);
    assert(report.attempts == 3 && report.last_rx_read == 64);
    assert(writes_after_ack == 0 && rd32(0x900) == 64);
    ++cases;

    reset(2);
    assert(rpm_post_ack_scan(memory, &ops, 5000, 5000, 3000, 1024,
        &report) == 0);
    assert(report.open_ack.complete && report.observed == 1);
    assert(report.used_bytes == 8 && report.frames == 1);
    assert(report.scan.frame[0].command == 13);
    assert(report.attempts == 2 && writes_after_ack == 0);
    assert(rd32(0x900) == 64 && rd32(0x904) == 72);
    ++cases;

    reset(3);
    assert(rpm_post_ack_scan(memory, &ops, 0, 5000, 3000, 1024,
        &report) == RPM_OPEN_ACK2_INVALID);
    assert(rpm_post_ack_scan(memory, &ops, 5000, 0, 3000, 1024,
        &report) == RPM_OPEN_ACK2_INVALID);
    assert(rpm_post_ack_scan(memory, &ops, 5000, 5000, 0, 1024,
        &report) == RPM_OPEN_ACK2_INVALID);
    assert(!notifies && !delays);
    ++cases;

    printf("PASS post-ACK scan: %u cases, bounded empty wait, observed "
        "READ_NOTIF, no post-ACK writes\n", cases);
    return 0;
}
