/* SPDX-License-Identifier: MIT */
#include "rpm_open_ack2.h"

static uint32_t get32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
        (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static int read32(void *context, const struct rpm_version_once_ops *ops,
    uint32_t offset, uint32_t *value)
{
    return ops->read32(context, offset, value) ? RPM_OPEN_ACK2_IO : 0;
}

static int read_indices(void *context, const struct rpm_version_once_ops *ops,
    uint32_t *tx_read, uint32_t *tx_write,
    uint32_t *rx_read, uint32_t *rx_write)
{
    if (read32(context, ops, 0x200, tx_read) ||
        read32(context, ops, 0x204, tx_write) ||
        read32(context, ops, 0x900, rx_read) ||
        read32(context, ops, 0x904, rx_write))
        return RPM_OPEN_ACK2_IO;
    return ops->barrier(context) ? RPM_OPEN_ACK2_IO : 0;
}

static int capture_layout(void *context, const struct rpm_version_once_ops *ops,
    struct rpm_glink_layout *layout, struct rpm_open_ack2_report *report)
{
    uint32_t first[64], second[64];
    for (unsigned sample = 0; sample < 2; ++sample) {
        uint32_t *words = sample ? second : first;
        if (ops->barrier(context)) return RPM_OPEN_ACK2_IO;
        for (uint32_t i = 0; i < 64; ++i)
            if (read32(context, ops, 0x6f00 + i * 4, &words[i]))
                return RPM_OPEN_ACK2_IO;
        if (ops->barrier(context)) return RPM_OPEN_ACK2_IO;
    }
    for (uint32_t i = 0; i < 64; ++i)
        if (first[i] != second[i]) return RPM_OPEN_ACK2_TOC;
    if (rpm_glink_parse_toc((const uint8_t *)first, sizeof(first), 0x7000,
            layout) ||
        layout->tx.descriptor_offset != 0x200 ||
        layout->rx.descriptor_offset != 0x900)
        return RPM_OPEN_ACK2_TOC;
    report->tx_read_before = report->tx_write_before = 0;
    return 0;
}

static int valid_names(const struct rpm_rx_scan_report *scan)
{
    return scan->frames == 4 &&
        scan->frame[0].command == RPM_GLINK_VERSION &&
        scan->frame[0].parameter1 == 1 &&
        scan->frame[1].command == RPM_GLINK_VERSION_ACK &&
        scan->frame[1].parameter1 == 1 &&
        scan->frame[2].command == RPM_GLINK_OPEN &&
        scan->frame[2].parameter1 == 2 &&
        scan->frame[2].channel_name_bytes == 13 &&
        scan->frame[3].command == RPM_GLINK_OPEN &&
        scan->frame[3].parameter1 == 3 &&
        scan->frame[3].channel_name_bytes == 10;
}

static int same_name(const char *name, const char *expected, size_t bytes)
{
    for (size_t i = 0; i < bytes; ++i)
        if (name[i] != expected[i]) return 0;
    return 1;
}

static int plan_contains(const struct rpm_glink_ring_plan *plan,
    uint32_t coverage, uint32_t offset)
{
    (void)coverage;
    if (offset < plan->first_bytes) return plan->first_offset + offset;
    return plan->second_offset + offset - plan->first_bytes;
}

static int write_ring_bytes(void *context, const struct rpm_version_once_ops *ops,
    uint32_t data_offset, const struct rpm_glink_ring_plan *plan,
    uint32_t coverage, const uint8_t *frame, struct rpm_open_ack2_report *report)
{
    for (uint32_t offset = 0; offset < coverage; offset += 4) {
        uint32_t relative = plan_contains(plan, coverage, offset);
        report->side_effects_possible = 1;
        ++report->data_write_attempts;
        if (ops->write32(context, data_offset + relative,
                get32(frame + offset)))
            return RPM_OPEN_ACK2_TX_UNCERTAIN;
    }
    return 0;
}

static int publish_index(void *context, const struct rpm_version_once_ops *ops,
    uint32_t descriptor, uint32_t next,
    struct rpm_open_ack2_report *report)
{
    uint32_t observed;
    report->side_effects_possible = 1;
    ++report->index_write_attempts;
    if (ops->write32(context, descriptor, next)) return -1;
    if (ops->barrier(context) ||
        read32(context, ops, descriptor, &observed) ||
        observed != next) return -1;
    return 0;
}

static int delivery_elapsed(uint64_t start, uint64_t now, uint32_t budget)
{
    return (uint32_t)(now - start) >= budget;
}

int rpm_open_ack2(void *context, const struct rpm_version_once_ops *ops,
    uint32_t version_budget_us, uint32_t delivery_budget_us,
    uint32_t max_scan_bytes, struct rpm_open_ack2_report *report)
{
    if (!context || !ops || !ops->read32 || !ops->write32 || !ops->barrier ||
        !ops->notify || !ops->now_us || !ops->delay_us || !report ||
        !version_budget_us || version_budget_us > 2000000 ||
        !delivery_budget_us || delivery_budget_us > 2000000 ||
        max_scan_bytes < 64 || max_scan_bytes > 1024 ||
        (max_scan_bytes & 7))
        return RPM_OPEN_ACK2_INVALID;

    struct rpm_open_ack2_report result = {0};
    *report = result;
    report->stage = 1;
    report->version_result = rpm_version_rx_scan(context, ops,
        version_budget_us, max_scan_bytes, &report->scan_bundle);
    report->scan_result = report->scan_bundle.scan_result;
    if (report->version_result != 0 || !report->scan_bundle.scan_attempted ||
        report->scan_result != 0 || !report->scan_bundle.scan.stable)
        return report->version_result ? report->version_result :
            (report->scan_result ? report->scan_result : RPM_OPEN_ACK2_STATE);
    if (!valid_names(&report->scan_bundle.scan) ||
        !same_name(report->scan_bundle.scan.frame[2].channel_name,
            "rpm_requests\0", 13) ||
        !same_name(report->scan_bundle.scan.frame[3].channel_name,
            "glink_ssr\0", 10))
        return RPM_OPEN_ACK2_PROTOCOL;

    report->stage = 2;
    size_t unused_bytes;
    uint8_t first_ack[8], second_ack[8];
    if (rpm_glink_encode_control(RPM_GLINK_OPEN_ACK,
            report->scan_bundle.scan.frame[2].parameter1, 0,
            first_ack, sizeof(first_ack), &unused_bytes) ||
        unused_bytes != sizeof(first_ack) ||
        rpm_glink_encode_control(RPM_GLINK_OPEN_ACK,
            report->scan_bundle.scan.frame[3].parameter1, 0,
            second_ack, sizeof(second_ack), &unused_bytes) ||
        unused_bytes != sizeof(second_ack))
        return RPM_OPEN_ACK2_PROTOCOL;
    uint8_t acknowledgement[16];
    for (unsigned i = 0; i < 8; ++i) {
        acknowledgement[i] = first_ack[i];
        acknowledgement[i + 8] = second_ack[i];
    }
    report->ack_channel[0] =
        report->scan_bundle.scan.frame[2].parameter1;
    report->ack_channel[1] =
        report->scan_bundle.scan.frame[3].parameter1;

    struct rpm_glink_layout layout;
    int error = capture_layout(context, ops, &layout, report);
    if (error) return error;
    report->stage = 3;
    error = read_indices(context, ops, &report->tx_read_before,
        &report->tx_write_before, &report->rx_read_before,
        &report->rx_write_before);
    if (error) return error;
    if (report->tx_read_before != 8 || report->tx_write_before != 8 ||
        report->rx_read_before != 0 || report->rx_write_before != 64)
        return RPM_OPEN_ACK2_STATE;

    struct rpm_glink_ring_plan tx_plan;
    if (rpm_glink_plan_tx(layout.tx.data_bytes,
            report->tx_read_before, report->tx_write_before, 16,
            &tx_plan) == RPM_GLINK_BUSY)
        return RPM_OPEN_ACK2_BUSY;
    if (rpm_glink_plan_tx(layout.tx.data_bytes,
            report->tx_read_before, report->tx_write_before, 16,
            &tx_plan))
        return RPM_OPEN_ACK2_TOC;
    report->next_tx_write = tx_plan.next_index;

    uint32_t tx_read, tx_write, rx_read, rx_write;
    error = read_indices(context, ops, &tx_read, &tx_write, &rx_read, &rx_write);
    if (error) return error;
    if (tx_read != report->tx_read_before ||
        tx_write != report->tx_write_before ||
        rx_read != report->rx_read_before ||
        rx_write != report->rx_write_before)
        return RPM_OPEN_ACK2_STATE;

    report->stage = 4;
    error = write_ring_bytes(context, ops, layout.tx.data_offset,
        &tx_plan, 16, acknowledgement, report);
    if (error) return error;
    if (ops->barrier(context)) return RPM_OPEN_ACK2_TX_UNCERTAIN;
    if (publish_index(context, ops, layout.tx.descriptor_offset + 4,
            report->next_tx_write, report))
        return RPM_OPEN_ACK2_TX_UNCERTAIN;
    report->tx_committed = 1;

    report->stage = 5;
    report->side_effects_possible = 1;
    ++report->notify_attempts;
    if (ops->notify(context)) return RPM_OPEN_ACK2_TX_UNCERTAIN;

    uint64_t delivery_start = ops->now_us(context);
    while (!delivery_elapsed(delivery_start, ops->now_us(context),
            delivery_budget_us)) {
        if (read32(context, ops, layout.tx.descriptor_offset,
                &report->tx_read_after))
            return RPM_OPEN_ACK2_TX_UNCERTAIN;
        if (report->tx_read_after == report->next_tx_write) {
            report->tx_delivery_observed = 1;
            break;
        }
        if (report->tx_read_after != report->tx_read_before)
            return RPM_OPEN_ACK2_TX_UNCERTAIN;
        uint64_t now = ops->now_us(context);
        if (delivery_elapsed(delivery_start, now,
                delivery_budget_us))
            break;
        ops->delay_us(context, 1000);
    }
    if (!report->tx_delivery_observed)
        return RPM_OPEN_ACK2_DELIVERY_TIMEOUT;

    report->stage = 6;
    error = read_indices(context, ops, &tx_read, &tx_write,
        &report->rx_read_before, &report->rx_write_before);
    if (error) return RPM_OPEN_ACK2_RX_UNCERTAIN;
    if (report->rx_read_before != 0 || report->rx_write_before < 64)
        return RPM_OPEN_ACK2_RX_UNCERTAIN;
    struct rpm_glink_ring_plan rx_plan;
    if (rpm_glink_plan_rx(layout.rx.data_bytes, report->rx_read_before,
            report->rx_write_before, 64, &rx_plan))
        return RPM_OPEN_ACK2_RX_UNCERTAIN;

    error = read_indices(context, ops, &tx_read, &tx_write, &rx_read, &rx_write);
    if (error || rx_read != report->rx_read_before ||
        rx_write != report->rx_write_before)
        return RPM_OPEN_ACK2_RX_UNCERTAIN;
    report->side_effects_possible = 1;
    ++report->index_write_attempts;
    if (ops->write32(context, layout.rx.descriptor_offset, rx_plan.next_index))
        return RPM_OPEN_ACK2_RX_UNCERTAIN;
    if (ops->barrier(context) ||
        read32(context, ops, layout.rx.descriptor_offset,
            &report->rx_read_after) ||
        report->rx_read_after != rx_plan.next_index)
        return RPM_OPEN_ACK2_RX_UNCERTAIN;

    report->rx_consumed = 1;
    report->complete = 1;
    report->stage = 7;
    return 0;
}
