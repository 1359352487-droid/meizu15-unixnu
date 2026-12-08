/* 联合真实VERSION与RX扫描模块，覆盖同启动发送、预存队列和失败边界。 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "rpm_version_rx_scan.h"

static uint8_t memory[0x7000], before[0x7000];
static unsigned scenario, callbacks, writes, notifies, delays;
static unsigned fail_at, arm_scan_failure;
static uint32_t write_offsets[3];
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

static void put_version(uint32_t ring_offset)
{
    wr32(0x908 + ring_offset, 0x00010000);
    wr32(0x90c + ring_offset, 0);
}

static void put_version_ack(uint32_t ring_offset)
{
    wr32(0x908 + ring_offset, 0x00010001);
    wr32(0x90c + ring_offset, 0);
}

static void put_open(uint32_t ring_offset, uint16_t channel,
    const char *name, uint32_t name_bytes)
{
    uint32_t header = (uint32_t)channel << 16 | 2;
    wr32(0x908 + ring_offset, header);
    wr32(0x90c + ring_offset, name_bytes);
    memcpy(memory + 0x908 + ring_offset + 8, name, name_bytes);
    for (uint32_t i = 8 + name_bytes;
         i < ((8 + name_bytes + 7) & ~UINT32_C(7)); ++i)
        memory[0x908 + ring_offset + i] = 0xa5;
}

static void fill_versions(uint32_t count, uint32_t ring_offset)
{
    for (uint32_t i = 0; i < count; ++i)
        put_version(ring_offset + i * 8);
}

static int fail(void)
{
    ++callbacks;
    if (fail_at && callbacks == fail_at) return 1;
    return 0;
}

static int read32(void *context, uint32_t offset, uint32_t *value)
{
    assert(context == memory && value && !(offset & 3) && offset < sizeof(memory));
    if (fail()) return -1;
    *value = rd32(offset);
    if (scenario == 1 && offset == 0x6f00 && callbacks == 68)
        *value ^= 1;
    return 0;
}

static int write32(void *context, uint32_t offset, uint32_t value)
{
    assert(context == memory && writes < 3);
    const uint32_t expected_offset[] = {0x208, 0x20c, 0x204};
    const uint32_t expected_value[] = {0x00010000, 0, 8};
    assert(offset == expected_offset[writes] && value == expected_value[writes]);
    write_offsets[writes++] = offset;
    wr32(offset, value);
    return 0;
}

static int barrier(void *context)
{
    assert(context == memory);
    return fail() ? -1 : 0;
}

static int notify(void *context)
{
    assert(context == memory && writes == 3 && notifies == 0);
    ++notifies;
    wr32(0x200, 8);
    if (scenario == 6) {
        wr32(0x904, 64);
        put_version(0);
        put_version_ack(8);
        put_open(16, 2, "rpm_requests", 13);
        put_open(40, 3, "secondary", 10);
    } else if (scenario == 7) {
        wr32(0x904, 40);
        put_version(0);
        put_version_ack(8);
        put_open(16, 2, "bad_name!", 10);
        memory[0x908 + 16 + 8 + 9] = 'x';
    } else {
        wr32(0x904, scenario == 3 ? 16 : 640);
        fill_versions(scenario == 3 ? 2 : 80, 0);
    }
    if (arm_scan_failure) fail_at = callbacks + 100;
    if (scenario == 3) {
        wr32(0x910, 5);
        wr32(0x914, 0);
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

static void reset(void)
{
    memset(memory, 0, sizeof(memory));
    callbacks = writes = notifies = delays = fail_at = arm_scan_failure = 0;
    clock_value = 100;
    memset(write_offsets, 0, sizeof(write_offsets));
    wr32(0x6f00, 0x67727430);
    wr32(0x6f04, 2);
    wr32(0x6f08, 0x61703272);
    wr32(0x6f0c, 0x200);
    wr32(0x6f10, 0x6f8);
    wr32(0x6f14, 0x72326170);
    wr32(0x6f18, 0x900);
    wr32(0x6f1c, 0x6f8);
    if (scenario == 2 || scenario == 4) {
        fill_versions(10, 0);
        wr32(0x904, 80);
        if (scenario == 4) {
            wr32(0x200, 8);
            wr32(0x204, 8);
        }
    }
    if (scenario == 5) wr32(0x6f00, 0);
    memcpy(before, memory, sizeof(memory));
}

int main(void)
{
    unsigned cases = 0;
    struct rpm_version_rx_scan_report report;

    scenario = 0;
    reset();
    assert(rpm_version_rx_scan(memory, &ops, 5000, 1024, &report) == 0);
    assert(report.version_result == 0 && report.version.stage == 7);
    assert(report.scan_attempted && report.scan_result == 0);
    assert(report.scan.stable && report.scan.used_bytes == 640);
    assert(report.scan.captured_bytes == 640 && report.scan.frames == 80);
    assert(report.scan.raw_words[0] == 0x00010000);
    assert(writes == 3 && notifies == 1);
    assert(write_offsets[0] == 0x208 && write_offsets[1] == 0x20c &&
           write_offsets[2] == 0x204);
    assert(rd32(0x900) == 0);
    ++cases;

    scenario = 2;
    reset();
    assert(rpm_version_rx_scan(memory, &ops, 5000, 1024, &report) == RPM_VONCE_STATE);
    assert(report.version_result == RPM_VONCE_STATE);
    assert(report.scan_attempted && report.scan_result == 0);
    assert(report.scan.used_bytes == 80 && report.scan.frames == 10);
    assert(writes == 0 && notifies == 0);
    ++cases;

    scenario = 3;
    reset();
    assert(rpm_version_rx_scan(memory, &ops, 5000, 1024, &report) == RPM_RX_SCAN_PROTOCOL);
    assert(report.version_result == 0 && report.version.peer_control_observed);
    assert(report.scan_attempted && report.scan_result == RPM_RX_SCAN_PROTOCOL);
    assert(report.scan.bad_offset == 8 && report.scan.bad_command == 5);
    ++cases;

    scenario = 4;
    reset();
    assert(rpm_version_rx_scan(memory, &ops, 5000, 1024, &report) == RPM_VONCE_STATE);
    assert(report.scan_attempted && report.scan_result == 0);
    assert(report.scan.frames == 10 && writes == 0 && notifies == 0);
    ++cases;

    scenario = 5;
    reset();
    assert(rpm_version_rx_scan(memory, &ops, 5000, 1024, &report) == RPM_VONCE_TOC);
    assert(report.version_result == RPM_VONCE_TOC && !report.scan_attempted);
    assert(writes == 0 && notifies == 0);
    ++cases;

    scenario = 6;
    reset();
    assert(rpm_version_rx_scan(memory, &ops, 5000, 1024, &report) == 0);
    assert(report.scan_result == 0 && report.scan.frames == 4);
    assert(report.scan.used_bytes == 64 && report.scan.captured_bytes == 64);
    assert(report.scan.frame[0].command == 0);
    assert(report.scan.frame[1].command == 1);
    assert(report.scan.frame[2].command == 2);
    assert(report.scan.frame[2].parameter1 == 2);
    assert(report.scan.frame[2].channel_name_bytes == 13);
    assert(strcmp(report.scan.frame[2].channel_name, "rpm_requests") == 0);
    assert(report.scan.frame[3].command == 2);
    assert(report.scan.frame[3].parameter1 == 3);
    assert(report.scan.frame[3].channel_name_bytes == 10);
    assert(strcmp(report.scan.frame[3].channel_name, "secondary") == 0);
    ++cases;

    scenario = 7;
    reset();
    assert(rpm_version_rx_scan(memory, &ops, 5000, 1024, &report) == RPM_RX_SCAN_PROTOCOL);
    assert(report.scan_result == RPM_RX_SCAN_PROTOCOL);
    assert(report.scan.bad_offset == 16 && report.scan.bad_command == 2);
    assert(report.scan.frame[2].channel_name_bytes == 0);
    ++cases;

    scenario = 1;
    reset();
    assert(rpm_version_rx_scan(memory, &ops, 5000, 1024, &report) == RPM_VONCE_TOC);
    assert(report.version_result == RPM_VONCE_TOC && !report.scan_attempted);
    assert(writes == 0 && notifies == 0);
    ++cases;

    scenario = 0;
    reset();
    fail_at = 1;
    assert(rpm_version_rx_scan(memory, &ops, 5000, 1024, &report) == RPM_VONCE_IO);
    assert(report.version_result == RPM_VONCE_IO && !report.scan_attempted);
    assert(writes == 0 && notifies == 0);
    ++cases;

    scenario = 0;
    reset();
    arm_scan_failure = 1;
    assert(rpm_version_rx_scan(memory, &ops, 5000, 1024, &report) == RPM_RX_SCAN_IO);
    assert(report.version_result == 0 && report.scan_attempted);
    assert(report.scan_result == RPM_RX_SCAN_IO);
    assert(writes == 3 && notifies == 1);
    ++cases;

    scenario = 0;
    reset();
    assert(rpm_version_rx_scan(memory, &ops, 0, 1024, &report) == RPM_VERSION_RX_SCAN_INVALID);
    assert(rpm_version_rx_scan(memory, &ops, 2000001, 1024, &report) == RPM_VERSION_RX_SCAN_INVALID);
    assert(rpm_version_rx_scan(memory, &ops, 5000, 0, &report) == RPM_VERSION_RX_SCAN_INVALID);
    assert(rpm_version_rx_scan(memory, &ops, 5000, 1032, &report) == RPM_VERSION_RX_SCAN_INVALID);
    assert(rpm_version_rx_scan(memory, NULL, 5000, 1024, &report) == RPM_VERSION_RX_SCAN_INVALID);
    ++cases;

    printf("PASS VERSION+RX scan: %u cases, one bounded VERSION, stable read-only snapshot, OPEN names, preexisting queue, malformed/TOC/IO boundaries\n", cases);
    return 0;
}
