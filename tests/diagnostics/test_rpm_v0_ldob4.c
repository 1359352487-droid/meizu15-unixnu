/* 校验单次V0 LDOB4请求，以及576的LDOB4关闭/恢复双请求。 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "rpm_glink_frame.h"
#include "rpm_v0_ldob4.h"

static uint8_t memory[0x7000];
static unsigned scenario, notifies, delays;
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

static uint32_t get32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
        (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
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

static void local_acks(void)
{
    wr32(0x904, 80);
    wr32(0x948, 0x000b0004);
    wr32(0x94c, 0);
    wr32(0x950, 0x000c0004);
    wr32(0x954, 0);
}

static void response_at(uint32_t logical, uint32_t next,
    uint32_t magic, uint32_t message_id)
{
    uint8_t payload[20];
    uint32_t offset = 0x908 + logical;
    wr32(offset, 0);
    wr32(offset + 4, 0);
    wr32(offset + 8, 0);
    wr32(offset + 12, 0);
    wr32(offset + 16, 9 | 2u << 16);
    wr32(offset + 20, 0);
    wr32(offset + 24, sizeof(payload));
    wr32(offset + 28, 0);
    wr32(offset + 32, magic);
    wr32(offset + 36, 12);
    wr32(offset + 40, 0x2367736d);
    wr32(offset + 44, 4);
    wr32(offset + 48, message_id);
    wr32(0x904, next);
}

static void response(uint32_t magic)
{
    response_at(64, 120, magic, 2);
}

static int read32(void *context, uint32_t offset, uint32_t *value)
{
    assert(context == memory && value && !(offset & 3) &&
        offset < sizeof(memory));
    *value = rd32(offset);
    return 0;
}

static int write32(void *context, uint32_t offset, uint32_t value)
{
    assert(context == memory && !(offset & 3) &&
        offset < sizeof(memory));
    if (scenario == 7 && offset == 0x900 && value == 120) return -1;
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
    else if (notifies == 3) {
        wr32(0x200, 72);
        local_acks();
    } else if (notifies == 4) {
        if (scenario == 6) return -1;
        if (scenario != 5) wr32(0x200, 168);
        if (scenario == 1) response(0x00716572);
        if (scenario == 4) response(4);
        if (scenario == 7) response(0x00716572);
        if (scenario == 9) response_at(64, 120, 0x00716572, 2);
    } else if (scenario == 9 && notifies == 5) {
        wr32(0x200, 264);
        response_at(104, 160, 0x00716572, 3);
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
    assert(context == memory &&
        (microseconds == 1000 || microseconds == 20000 ||
         microseconds == 30000));
    ++delays;
    clock_value += microseconds;
    if (scenario == 2 && notifies == 4 && delays == 1)
        response(0x00716572);
}

static const struct rpm_version_once_ops ops = {
    read32, write32, barrier, notify, now_us, delay_us
};

static void reset(unsigned selected)
{
    memset(memory, 0, sizeof(memory));
    scenario = selected;
    notifies = delays = 0;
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

static void assert_request_payload(void)
{
    struct rpm_glink_decoded_frame frame;
    size_t consumed;
    assert(!rpm_glink_decode_frame(memory + 0x208 + 72, 96,
        &frame, &consumed));
    assert(consumed == 96 && frame.command == RPM_GLINK_TX_DATA);
    assert(frame.channel == 11 && frame.payload_bytes == 76);
    assert(get32(frame.payload) == 0x00716572);
    assert(get32(frame.payload + 4) == 68);
    assert(get32(frame.payload + 8) == 2);
    assert(get32(frame.payload + 12) == 0);
    assert(get32(frame.payload + 16) == 0x626f646c);
    assert(get32(frame.payload + 20) == 4);
    assert(get32(frame.payload + 24) == 48);
    const uint32_t expected[4][2] = {
        {0x6e657773, 1}, {0x00007675, 2950000},
        {0x0000616d, 570}, {0x646d736c, 0}
    };
    for (unsigned i = 0; i < 4; ++i) {
        assert(get32(frame.payload + 28 + i * 12) == expected[i][0]);
        assert(get32(frame.payload + 32 + i * 12) == 4);
        assert(get32(frame.payload + 36 + i * 12) == expected[i][1]);
    }
}

int main(void)
{
    struct rpm_v0_ldob4_report report;
    struct rpm_v0_ldob4_report off, on;
    struct rpm_glink_ring_plan debug_plan;
    unsigned cases = 0;

    reset(1);
    assert(!rpm_v0_ldob4_probe(memory, &ops, 5000, 5000, 5000,
        5000, 11, 12, 1024, 1000, &report));
    assert(report.local_open_result == 0 && report.local_open.ready);
    assert(report.request_bytes == 76 && report.frame_bytes == 96);
    assert(report.tx_write_before == 72 && report.tx_write_after == 168);
    assert(report.tx_read_after == 168 && report.tx_delivery_observed);
    assert(report.response_seen && report.response_magic == 0x00716572);
    assert(report.ack_message_id == 2 && report.rx_read_after == 120);
    assert(report.ready && rd32(0x204) == 168 && rd32(0x900) == 120);
    assert_request_payload();
    ++cases;

    reset(9);
    {
        int result = rpm_v0_ldob4_power_cycle(memory, &ops, 5000, 5000,
            5000, 5000, 11, 12, 1024, 1000, 20000, 30000, &off, &on);
        if (result)
            fprintf(stderr, "cycle failed result=%d off_stage=%u on_stage=%u "
                "notifies=%u delays=%u tx=%u/%u rx=%u/%u "
                "after=%u/%u hdr=%08x/%08x/%08x/%08x "
                "h80=%08x/%08x/%08x/%08x "
                "on_ack=%08x/%08x/%08x/%08x/%08x seen=%u cons=%u "
                "rxafter=%u ready=%u ch=%u payload=%u msg=%u "
                "on_before=%u/%u plan=%d\n",
                result, off.stage, on.stage,
                notifies, delays, off.tx_read_before, off.tx_write_before,
                off.rx_read_before, off.rx_write_before, rd32(0x900),
                rd32(0x904), rd32(0x948), rd32(0x94c), rd32(0x950),
                rd32(0x954), rd32(0x958), rd32(0x95c), rd32(0x960),
                rd32(0x964), on.ack_words[0], on.ack_words[1],
                on.ack_words[2], on.ack_words[3], on.ack_words[4],
                on.response_seen, on.rx_consumed, on.rx_read_after,
                on.ready, on.response_channel, on.response_payload_bytes,
                on.ack_message_id, on.rx_read_before, on.rx_write_before,
                rpm_glink_plan_rx(0x6f8, 120, on.rx_write_before, 40,
                    &debug_plan));
        assert(!result);
    }
    assert(off.local_open_result == 0 && off.local_open.ready);
    assert(off.ready && off.request_message_id == 2);
    assert(off.tx_read_before == 72 && off.tx_write_before == 72);
    assert(off.tx_read_after == 168 && off.tx_write_after == 168);
    assert(off.rx_read_before == 80 && off.rx_read_after == 120);
    assert(off.ack_message_id == 2 && off.response_magic == 0x00716572);
    assert(on.ready && on.request_message_id == 3);
    assert(on.tx_read_before == 168 && on.tx_write_before == 168);
    assert(on.tx_read_after == 264 && on.tx_write_after == 264);
    assert(on.rx_read_before == 120 && on.rx_read_after == 160);
    assert(on.ack_message_id == 3 && on.response_magic == 0x00716572);
    assert(notifies == 5 && rd32(0x204) == 264 && rd32(0x900) == 160);
    {
        struct rpm_glink_decoded_frame frame;
        size_t consumed;
        assert(!rpm_glink_decode_frame(memory + 0x208 + 72, 96,
            &frame, &consumed));
        assert(consumed == 96 && get32(frame.payload + 8) == 2);
        assert(get32(frame.payload + 36) == 0);
        assert(!rpm_glink_decode_frame(memory + 0x208 + 168, 96,
            &frame, &consumed));
        assert(consumed == 96 && get32(frame.payload + 8) == 3);
        assert(get32(frame.payload + 36) == 1);
    }
    ++cases;

    reset(2);
    assert(!rpm_v0_ldob4_probe(memory, &ops, 5000, 5000, 5000,
        5000, 11, 12, 1024, 1000, &report));
    assert(report.ready && report.poll_attempts >= 2 && delays);
    ++cases;

    reset(3);
    assert(rpm_v0_ldob4_probe(memory, &ops, 5000, 5000, 5000,
        3000, 11, 12, 1024, 1000, &report) ==
        RPM_V0_LDOB4_ACK_TIMEOUT);
    assert(report.tx_delivery_observed && !report.response_seen);
    assert(!report.ready && rd32(0x900) == 80);
    ++cases;

    reset(4);
    assert(rpm_v0_ldob4_probe(memory, &ops, 5000, 5000, 5000,
        5000, 11, 12, 1024, 1000, &report) ==
        RPM_V0_LDOB4_REMOTE_ERROR);
    assert(report.response_seen && report.response_magic == 4);
    assert(report.rx_consumed && !report.ready && rd32(0x900) == 120);
    ++cases;

    reset(5);
    assert(rpm_v0_ldob4_probe(memory, &ops, 5000, 3000, 5000,
        5000, 11, 12, 1024, 1000, &report) ==
        RPM_V0_LDOB4_DELIVERY_TIMEOUT);
    assert(report.tx_committed && !report.tx_delivery_observed);
    ++cases;

    reset(6);
    assert(rpm_v0_ldob4_probe(memory, &ops, 5000, 5000, 5000,
        5000, 11, 12, 1024, 1000, &report) ==
        RPM_V0_LDOB4_TX_UNCERTAIN);
    assert(report.tx_committed && !report.ready);
    ++cases;

    reset(7);
    assert(rpm_v0_ldob4_probe(memory, &ops, 5000, 5000, 5000,
        5000, 11, 12, 1024, 1000, &report) ==
        RPM_V0_LDOB4_RX_UNCERTAIN);
    assert(report.response_seen && !report.rx_consumed && !report.ready);
    ++cases;

    reset(8);
    assert(rpm_v0_ldob4_probe(memory, &ops, 5000, 5000, 5000,
        5000, 11, 11, 1024, 1000, &report) ==
        RPM_V0_LDOB4_INVALID);
    assert(!notifies && !delays);
    ++cases;

    printf("PASS V0 LDOB4: %u cases, single request and ID2-off/ID3-on "
        "power cycle with 20-byte ACK consumption\n", cases);
    return 0;
}
