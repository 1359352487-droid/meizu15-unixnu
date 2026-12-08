/* SPDX-License-Identifier: MIT */
#include "rpm_local_open2.h"

static uint32_t get32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
        (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static int read32(void *context, const struct rpm_version_once_ops *ops,
    uint32_t offset, uint32_t *value)
{
    return ops->read32(context, offset, value) ? RPM_LOCAL_OPEN2_IO : 0;
}

static int read_indices(void *context, const struct rpm_version_once_ops *ops,
    uint32_t *tx_read, uint32_t *tx_write,
    uint32_t *rx_read, uint32_t *rx_write)
{
    if (read32(context, ops, 0x200, tx_read) ||
        read32(context, ops, 0x204, tx_write) ||
        read32(context, ops, 0x900, rx_read) ||
        read32(context, ops, 0x904, rx_write))
        return RPM_LOCAL_OPEN2_IO;
    return ops->barrier(context) ? RPM_LOCAL_OPEN2_IO : 0;
}

static int capture_layout(void *context, const struct rpm_version_once_ops *ops,
    struct rpm_glink_layout *layout)
{
    uint32_t first[64], second[64];
    for (unsigned sample = 0; sample < 2; ++sample) {
        uint32_t *words = sample ? second : first;
        if (ops->barrier(context)) return RPM_LOCAL_OPEN2_IO;
        for (uint32_t i = 0; i < 64; ++i)
            if (read32(context, ops, 0x6f00 + i * 4, &words[i]))
                return RPM_LOCAL_OPEN2_IO;
        if (ops->barrier(context)) return RPM_LOCAL_OPEN2_IO;
    }
    for (uint32_t i = 0; i < 64; ++i)
        if (first[i] != second[i]) return RPM_LOCAL_OPEN2_TOC;
    if (rpm_glink_parse_toc((const uint8_t *)first, sizeof(first), 0x7000,
            layout) ||
        layout->tx.descriptor_offset != 0x200 ||
        layout->rx.descriptor_offset != 0x900)
        return RPM_LOCAL_OPEN2_TOC;
    return 0;
}

static uint32_t plan_offset(const struct rpm_glink_ring_plan *plan,
    uint32_t offset)
{
    if (offset < plan->first_bytes) return plan->first_offset + offset;
    return plan->second_offset + offset - plan->first_bytes;
}

static int write_batch(void *context, const struct rpm_version_once_ops *ops,
    uint32_t data_offset, const struct rpm_glink_ring_plan *plan,
    uint32_t bytes, const uint8_t *batch, struct rpm_local_open2_report *report)
{
    for (uint32_t offset = 0; offset < bytes; offset += 4) {
        uint32_t relative = plan_offset(plan, offset);
        report->side_effects_possible = 1;
        ++report->data_write_attempts;
        if (ops->write32(context, data_offset + relative,
                get32(batch + offset)))
            return RPM_LOCAL_OPEN2_TX_UNCERTAIN;
    }
    return 0;
}

static int publish_tx(void *context, const struct rpm_version_once_ops *ops,
    uint32_t offset, uint32_t next, struct rpm_local_open2_report *report)
{
    uint32_t observed;
    report->side_effects_possible = 1;
    ++report->index_write_attempts;
    if (ops->write32(context, offset, next) || ops->barrier(context) ||
        read32(context, ops, offset, &observed) || observed != next)
        return -1;
    return 0;
}

static int wait_index(void *context, const struct rpm_version_once_ops *ops,
    uint32_t offset, uint32_t expected, uint32_t budget,
    uint32_t *observed)
{
    uint64_t start = ops->now_us(context);
    for (;;) {
        if (ops->read32(context, offset, observed))
            return RPM_LOCAL_OPEN2_IO;
        if (*observed == expected) return 0;
        if ((uint32_t)(ops->now_us(context) - start) >= budget)
            return RPM_LOCAL_OPEN2_DELIVERY_TIMEOUT;
        ops->delay_us(context, 1000);
    }
}

struct local_open_scan_adapter {
    void *context;
    const struct rpm_version_once_ops *ops;
};

static int scan_adapter_read(void *context, uint32_t offset, uint32_t *value)
{
    struct local_open_scan_adapter *adapter = context;
    return adapter->ops->read32(adapter->context, offset, value);
}

static int scan_adapter_barrier(void *context)
{
    struct local_open_scan_adapter *adapter = context;
    return adapter->ops->barrier(adapter->context);
}

static int valid_ack_prefix(const struct rpm_rx_scan_report *scan,
    uint16_t first, uint16_t second, uint8_t keys[2], uint32_t *count)
{
    uint32_t lower = scan->frames < 2 ? scan->frames : 2;
    if (!lower) {
        *count = 0;
        return 0;
    }
    uint8_t found_first = keys[0], found_second = keys[1];
    for (uint32_t i = 0; i < lower; ++i) {
        const struct rpm_rx_scan_frame *frame = &scan->frame[i];
        if (frame->command != RPM_GLINK_OPEN_ACK || frame->length != 8 ||
            frame->parameter2)
            return RPM_LOCAL_OPEN2_PROTOCOL;
        if (frame->parameter1 == first && !found_first) found_first = 1;
        else if (frame->parameter1 == second && !found_second) found_second = 1;
        else return RPM_LOCAL_OPEN2_PROTOCOL;
    }
    keys[0] = found_first;
    keys[1] = found_second;
    *count = lower;
    return 0;
}

int rpm_local_open2(void *context, const struct rpm_version_once_ops *ops,
    uint32_t version_budget_us, uint32_t delivery_budget_us,
    uint32_t ack_wait_budget_us, uint16_t first_local_cid,
    uint16_t second_local_cid, uint32_t max_scan_bytes,
    struct rpm_local_open2_report *report)
{
    if (!context || !ops || !ops->read32 || !ops->write32 || !ops->barrier ||
        !ops->notify || !ops->now_us || !ops->delay_us || !report ||
        !version_budget_us || version_budget_us > 2000000 ||
        !delivery_budget_us || delivery_budget_us > 2000000 ||
        !ack_wait_budget_us || ack_wait_budget_us > 2000000 ||
        !first_local_cid || !second_local_cid ||
        first_local_cid == second_local_cid ||
        max_scan_bytes < 16 || max_scan_bytes > 1024 ||
        (max_scan_bytes & 7))
        return RPM_LOCAL_OPEN2_INVALID;

    struct rpm_local_open2_report result = {0};
    *report = result;
    report->local_channel[0] = first_local_cid;
    report->local_channel[1] = second_local_cid;
    report->stage = 1;
    report->remote_ack_result = rpm_open_ack2(context, ops, version_budget_us,
        delivery_budget_us, max_scan_bytes, &report->remote_open_ack);
    if (report->remote_ack_result)
        return report->remote_ack_result;
    if (!report->remote_open_ack.complete)
        return RPM_LOCAL_OPEN2_STATE;

    struct rpm_glink_layout layout;
    int error = capture_layout(context, ops, &layout);
    if (error) return error;
    report->stage = 2;
    error = read_indices(context, ops, &report->tx_read_before,
        &report->tx_write_before, &report->rx_read_before,
        &report->rx_read_after);
    if (error) return error;
    if (report->tx_read_before != 24 || report->tx_write_before != 24 ||
        report->rx_read_before != 64 || report->rx_read_after != 64)
        return RPM_LOCAL_OPEN2_STATE;

    uint8_t opens[48];
    size_t first_bytes, second_bytes;
    if (rpm_glink_encode_open(first_local_cid, "rpm_requests", 12,
            opens, 24, &first_bytes) || first_bytes != 24 ||
        rpm_glink_encode_open(second_local_cid, "glink_ssr", 9,
            opens + 24, 24, &second_bytes) || second_bytes != 24)
        return RPM_LOCAL_OPEN2_PROTOCOL;
    struct rpm_glink_ring_plan tx_plan;
    if (rpm_glink_plan_tx(layout.tx.data_bytes, report->tx_read_before,
            report->tx_write_before, sizeof(opens), &tx_plan))
        return RPM_LOCAL_OPEN2_STATE;
    report->next_tx_write = tx_plan.next_index;

    uint32_t tx_read, tx_write, rx_read, rx_write;
    error = read_indices(context, ops, &tx_read, &tx_write, &rx_read, &rx_write);
    if (error || tx_read != report->tx_read_before ||
        tx_write != report->tx_write_before || rx_read != 64 || rx_write != 64)
        return error ? error : RPM_LOCAL_OPEN2_STATE;

    report->stage = 3;
    error = write_batch(context, ops, layout.tx.data_offset, &tx_plan,
        sizeof(opens), opens, report);
    if (error) return error;
    if (ops->barrier(context) ||
        publish_tx(context, ops, layout.tx.descriptor_offset + 4,
            report->next_tx_write, report))
        return RPM_LOCAL_OPEN2_TX_UNCERTAIN;
    report->tx_committed = 1;
    report->local_open_frames = 2;
    report->side_effects_possible = 1;
    ++report->notify_attempts;
    if (ops->notify(context)) return RPM_LOCAL_OPEN2_TX_UNCERTAIN;
    error = wait_index(context, ops, layout.tx.descriptor_offset,
        report->next_tx_write, delivery_budget_us, &report->tx_read_after);
    if (error) return error;
    report->tx_delivery_observed = 1;

    report->stage = 4;
    struct local_open_scan_adapter adapter = {context, ops};
    const struct rpm_rx_scan_ops scan_ops = {
        scan_adapter_read, scan_adapter_barrier
    };
    uint64_t started = ops->now_us(context);
    for (;;) {
        ++report->scan_attempts;
        struct rpm_rx_scan_report scan;
        error = rpm_rx_scan(&adapter, &scan_ops, 0x7000, max_scan_bytes, &scan);
        if (error)
            return error == RPM_RX_SCAN_PROTOCOL ? RPM_LOCAL_OPEN2_PROTOCOL :
                error;
        uint32_t count;
        error = valid_ack_prefix(&scan, first_local_cid, second_local_cid,
            report->local_open_keys, &count);
        if (error) return error;
        if (count) {
            if (scan.rx_read != report->rx_read_after ||
                scan.rx_write < report->rx_read_after + count * 8)
                return RPM_LOCAL_OPEN2_STATE;
            struct rpm_glink_ring_plan rx_plan;
            if (rpm_glink_plan_rx(layout.rx.data_bytes, scan.rx_read,
                    scan.rx_write, count * 8, &rx_plan))
                return RPM_LOCAL_OPEN2_STATE;
            report->side_effects_possible = 1;
            ++report->index_write_attempts;
            uint32_t observed;
            if (ops->write32(context, layout.rx.descriptor_offset,
                    rx_plan.next_index) || ops->barrier(context) ||
                read32(context, ops, layout.rx.descriptor_offset,
                    &observed) || observed != rx_plan.next_index)
                return RPM_LOCAL_OPEN2_RX_UNCERTAIN;
            report->rx_read_after = rx_plan.next_index;
            report->local_ack_frames += count;
            if (report->local_open_keys[0] && report->local_open_keys[1]) {
                report->ready = 1;
                report->stage = 5;
                return 0;
            }
        }
        if ((uint32_t)(ops->now_us(context) - started) >= ack_wait_budget_us)
            return RPM_LOCAL_OPEN2_ACK_TIMEOUT;
        ops->delay_us(context, 1000);
    }
}
