/* 校验564本地OPEN批次、TX交付、OPEN_ACK等待和RX前缀消费。 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "rpm_local_open2.h"

static uint8_t memory[0x7000];
static unsigned scenario, notifies, delays, local_notify_seen;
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

static void initial_messages(void)
{
    wr32(0x200, 8);
    wr32(0x904, 64);
    wr32(0x908, 0x00010000);
    wr32(0x90c, 0);
    wr32(0x910, 0x00010001);
    wr32(0x914, 0);
    put_open(16, 2, "rpm_requests", 13);
    put_open(40, 3, "glink_ssr", 10);
}

static void local_acks(unsigned both)
{
    if (scenario == 4) {
        wr32(0x904, 72);
        wr32(0x948, 0x000b0005);
        wr32(0x94c, 0);
        return;
    }
    wr32(0x904, both ? 80 : 72);
    wr32(0x948, 0x000b0004);
    wr32(0x94c, 0);
    if (both) {
        wr32(0x950, 0x000c0004);
        wr32(0x954, 0);
    }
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
    if (scenario == 7 && offset == 0x900 && value == 80) return -1;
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
    if (notifies == 1) initial_messages();
    else if (notifies == 2) wr32(0x200, 24);
    else {
        ++local_notify_seen;
        if (scenario == 6) return -1;
        if (scenario != 5) wr32(0x200, 72);
        if (scenario == 1) local_acks(1);
        if (scenario == 2) local_acks(0);
        if (scenario == 4) local_acks(0);
        if (scenario == 7) local_acks(0);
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
    if ((scenario == 2 || scenario == 7) && notifies == 3 &&
        rd32(0x900) == 72 &&
        rd32(0x904) == 72) {
        wr32(0x904, 80);
        wr32(0x950, 0x000c0004);
        wr32(0x954, 0);
    }
}

static const struct rpm_version_once_ops ops = {
    read32, write32, barrier, notify, now_us, delay_us
};

static void reset(unsigned selected)
{
    memset(memory, 0, sizeof(memory));
    scenario = selected;
    notifies = delays = local_notify_seen = 0;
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
    struct rpm_local_open2_report report;
    unsigned cases = 0;

    reset(1);
    assert(rpm_local_open2(memory, &ops, 5000, 5000, 5000, 11, 12,
        1024, &report) == 0);
    assert(report.remote_ack_result == 0 && report.tx_delivery_observed);
    assert(report.local_open_frames == 2 && report.local_ack_frames == 2);
    assert(report.local_open_keys[0] && report.local_open_keys[1]);
    assert(report.ready == 1 && report.rx_read_after == 80);
    assert(rd32(0x204) == 72 && rd32(0x900) == 80);
    ++cases;

    reset(2);
    assert(rpm_local_open2(memory, &ops, 5000, 5000, 5000, 11, 12,
        1024, &report) == 0);
    assert(report.ready && report.local_ack_frames == 2);
    assert(report.local_open_keys[0] && report.local_open_keys[1]);
    assert(report.scan_attempts >= 2 && rd32(0x900) == 80);
    ++cases;

    reset(3);
    assert(rpm_local_open2(memory, &ops, 5000, 5000, 5000, 11, 12,
        1024, &report) == RPM_LOCAL_OPEN2_ACK_TIMEOUT);
    assert(report.tx_delivery_observed && !report.ready);
    assert(report.local_ack_frames == 0 && rd32(0x900) == 64);
    ++cases;

    reset(4);
    assert(rpm_local_open2(memory, &ops, 5000, 5000, 5000, 11, 12,
        1024, &report) == RPM_LOCAL_OPEN2_PROTOCOL);
    assert(!report.local_ack_frames && rd32(0x900) == 64);
    ++cases;

    reset(5);
    assert(rpm_local_open2(memory, &ops, 5000, 5000, 3000, 11, 12,
        1024, &report) == RPM_LOCAL_OPEN2_DELIVERY_TIMEOUT);
    assert(report.tx_committed && !report.tx_delivery_observed);
    ++cases;

    reset(6);
    assert(rpm_local_open2(memory, &ops, 5000, 5000, 5000, 11, 12,
        1024, &report) == RPM_LOCAL_OPEN2_TX_UNCERTAIN);
    assert(report.tx_committed && !report.ready);
    ++cases;

    reset(7);
    assert(rpm_local_open2(memory, &ops, 5000, 5000, 5000, 11, 12,
        1024, &report) == RPM_LOCAL_OPEN2_RX_UNCERTAIN);
    assert(!report.ready && rd32(0x900) == 72);
    ++cases;

    reset(8);
    assert(rpm_local_open2(memory, &ops, 5000, 5000, 5000, 11, 11,
        1024, &report) == RPM_LOCAL_OPEN2_INVALID);
    assert(!notifies && !delays);
    ++cases;

    printf("PASS local OPEN pair: %u cases, one 48-byte TX batch, "
        "split/combined ACK consume, protocol, timeout and uncertain gates\n",
        cases);
    return 0;
}
