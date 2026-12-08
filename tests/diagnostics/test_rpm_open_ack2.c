/* 561确认两条OPEN后，校验562只读快照、批量ACK、交付与RX消费边界。 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "rpm_open_ack2.h"

static uint8_t memory[0x7000];
static unsigned scenario, callbacks, notifies, delays;
static unsigned ack_writes, fail_ack_write, fail_notify, fail_rx_tail;
static unsigned corrupt_tx_readback, no_delivery;
static uint64_t clock_value;
static uint32_t writes[64], write_values[64], write_count;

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

static void fill_messages(unsigned malformed_name)
{
    wr32(0x908, 0x00010000);
    wr32(0x90c, 0);
    wr32(0x910, 0x00010001);
    wr32(0x914, 0);
    put_open(16, 2, "rpm_requests", 13);
    put_open(40, 3, malformed_name ? "glink_ssx" : "glink_ssr",
        malformed_name ? 10 : 10);
}

static int read32(void *context, uint32_t offset, uint32_t *value)
{
    assert(context == memory && value && !(offset & 3) && offset < sizeof(memory));
    ++callbacks;
    *value = rd32(offset);
    if (corrupt_tx_readback && offset == 0x204 &&
        rd32(0x204) == 24 && scenario == 8) {
        corrupt_tx_readback = 0;
        *value = 25;
    }
    return 0;
}

static int write32(void *context, uint32_t offset, uint32_t value)
{
    assert(context == memory && !(offset & 3) && offset < sizeof(memory));
    assert(write_count < sizeof(writes) / sizeof(writes[0]));
    if (offset == 0x210 || offset == 0x214 || offset == 0x218 ||
        offset == 0x21c) {
        ++ack_writes;
        if (fail_ack_write && ack_writes == fail_ack_write) return -1;
    }
    if (fail_rx_tail && offset == 0x900 && value == 64) return -1;
    writes[write_count] = offset;
    write_values[write_count++] = value;
    wr32(offset, value);
    return 0;
}

static int barrier(void *context)
{
    assert(context == memory);
    ++callbacks;
    return 0;
}

static int notify(void *context)
{
    assert(context == memory);
    ++notifies;
    if (notifies == 1) {
        wr32(0x200, 8);
        wr32(0x904, 64);
        fill_messages(scenario == 2);
    } else {
        if (fail_notify) return -1;
        if (!no_delivery) wr32(0x200, 24);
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
    assert(context == memory && microseconds > 0 && microseconds <= 1000);
    ++delays;
    clock_value += microseconds;
}

static const struct rpm_version_once_ops ops = {
    read32, write32, barrier, notify, now_us, delay_us
};

static void reset(unsigned selected)
{
    memset(memory, 0, sizeof(memory));
    memset(writes, 0, sizeof(writes));
    memset(write_values, 0, sizeof(write_values));
    scenario = selected;
    callbacks = notifies = delays = ack_writes = write_count = 0;
    fail_ack_write = fail_notify = fail_rx_tail = corrupt_tx_readback =
        no_delivery = 0;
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

static void assert_no_ack_write(void)
{
    assert(write_count == 3);
    assert(writes[0] == 0x208 && write_values[0] == 0x00010000);
    assert(writes[1] == 0x20c && write_values[1] == 0);
    assert(writes[2] == 0x204 && write_values[2] == 8);
    assert(rd32(0x900) == 0);
    assert(rd32(0x204) == 8);
}

int main(void)
{
    struct rpm_open_ack2_report report;
    unsigned cases = 0;

    reset(1);
    assert(rpm_open_ack2(memory, &ops, 5000, 5000, 1024, &report) == 0);
    assert(report.complete && report.tx_committed && report.tx_delivery_observed);
    assert(report.rx_consumed && report.ack_channel[0] == 2 &&
        report.ack_channel[1] == 3);
    assert(report.tx_read_before == 8 && report.tx_write_before == 8);
    assert(report.next_tx_write == 24 && report.tx_read_after == 24);
    assert(report.rx_read_before == 0 && report.rx_write_before == 64);
    assert(report.rx_read_after == 64);
    assert(notifies == 2 && report.notify_attempts == 1);
    const uint8_t expected[16] = {
        4,0,2,0,0,0,0,0,
        4,0,3,0,0,0,0,0
    };
    assert(memcmp(memory + 0x210, expected, sizeof(expected)) == 0);
    assert(rd32(0x204) == 24 && rd32(0x900) == 64);
    ++cases;

    reset(2);
    assert(rpm_open_ack2(memory, &ops, 5000, 5000, 1024, &report) ==
        RPM_OPEN_ACK2_PROTOCOL);
    assert_no_ack_write();
    ++cases;

    reset(3);
    fail_ack_write = 2;
    assert(rpm_open_ack2(memory, &ops, 5000, 5000, 1024, &report) ==
        RPM_OPEN_ACK2_TX_UNCERTAIN);
    assert(report.side_effects_possible && !report.tx_committed);
    assert(rd32(0x204) == 8 && rd32(0x900) == 0);
    ++cases;

    reset(4);
    fail_notify = 1;
    assert(rpm_open_ack2(memory, &ops, 5000, 5000, 1024, &report) ==
        RPM_OPEN_ACK2_TX_UNCERTAIN);
    assert(report.tx_committed && !report.tx_delivery_observed);
    assert(rd32(0x204) == 24 && rd32(0x900) == 0);
    ++cases;

    reset(5);
    no_delivery = 1;
    assert(rpm_open_ack2(memory, &ops, 5000, 3000, 1024, &report) ==
        RPM_OPEN_ACK2_DELIVERY_TIMEOUT);
    assert(report.tx_committed && !report.tx_delivery_observed);
    assert(rd32(0x204) == 24 && rd32(0x900) == 0);
    assert(delays == 3);
    ++cases;

    reset(6);
    fail_rx_tail = 1;
    assert(rpm_open_ack2(memory, &ops, 5000, 5000, 1024, &report) ==
        RPM_OPEN_ACK2_RX_UNCERTAIN);
    assert(report.tx_delivery_observed && !report.rx_consumed);
    assert(rd32(0x204) == 24 && rd32(0x900) == 0);
    ++cases;

    reset(8);
    corrupt_tx_readback = 1;
    assert(rpm_open_ack2(memory, &ops, 5000, 5000, 1024, &report) ==
        RPM_OPEN_ACK2_TX_UNCERTAIN);
    assert(report.side_effects_possible && !report.tx_committed);
    assert(rd32(0x900) == 0);
    ++cases;

    reset(9);
    assert(rpm_open_ack2(memory, &ops, 0, 5000, 1024, &report) ==
        RPM_OPEN_ACK2_INVALID);
    assert(rpm_open_ack2(memory, &ops, 5000, 0, 1024, &report) ==
        RPM_OPEN_ACK2_INVALID);
    assert(rpm_open_ack2(memory, &ops, 5000, 5000, 56, &report) ==
        RPM_OPEN_ACK2_INVALID);
    assert(rpm_open_ack2(memory, NULL, 5000, 5000, 1024, &report) ==
        RPM_OPEN_ACK2_INVALID);
    assert(!write_count && !notifies);
    ++cases;

    printf("PASS RPM OPEN_ACK pair: %u cases, exact two ACK frames, "
        "single TX publish/notify, delivery gate, RX consume gate, "
        "malformed and uncertain failures\n", cases);
    return 0;
}
