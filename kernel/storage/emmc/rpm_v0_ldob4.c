/* SPDX-License-Identifier: MIT */
#include "rpm_v0_ldob4.h"
#include "rpm_glink_frame.h"

#define RPM_V0_REQ_SERVICE UINT32_C(0x00716572)
#define RPM_V0_ACK_MAGIC UINT32_C(0x00716572)
#define RPM_V0_MSG_ID_MAGIC UINT32_C(0x2367736d)
#define RPM_KEY_SWEN UINT32_C(0x6e657773)
#define RPM_KEY_UV UINT32_C(0x00007675)
#define RPM_KEY_MA UINT32_C(0x0000616d)
#define RPM_KEY_LSMD UINT32_C(0x646d736c)

static uint32_t get32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
        (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static void put32(uint8_t *bytes, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i)
        bytes[i] = (uint8_t)(value >> (8 * i));
}

static size_t aligned(size_t bytes)
{
    return (bytes + 7) & ~(size_t)7;
}

static int read32(void *context, const struct rpm_version_once_ops *ops,
    uint32_t offset, uint32_t *value)
{
    return ops->read32(context, offset, value) ? RPM_V0_LDOB4_IO : 0;
}

static int read_indices(void *context,
    const struct rpm_version_once_ops *ops, uint32_t *tx_read,
    uint32_t *tx_write, uint32_t *rx_read, uint32_t *rx_write)
{
    if (read32(context, ops, 0x200, tx_read) ||
        read32(context, ops, 0x204, tx_write) ||
        read32(context, ops, 0x900, rx_read) ||
        read32(context, ops, 0x904, rx_write))
        return RPM_V0_LDOB4_IO;
    return ops->barrier(context) ? RPM_V0_LDOB4_IO : 0;
}

static int capture_layout(void *context,
    const struct rpm_version_once_ops *ops, struct rpm_glink_layout *layout)
{
    uint32_t first[64], second[64];
    for (unsigned sample = 0; sample < 2; ++sample) {
        uint32_t *words = sample ? second : first;
        if (ops->barrier(context)) return RPM_V0_LDOB4_IO;
        for (uint32_t i = 0; i < 64; ++i)
            if (read32(context, ops, 0x6f00 + i * 4, &words[i]))
                return RPM_V0_LDOB4_IO;
        if (ops->barrier(context)) return RPM_V0_LDOB4_IO;
    }
    for (uint32_t i = 0; i < 64; ++i)
        if (first[i] != second[i]) return RPM_V0_LDOB4_TOC;
    if (rpm_glink_parse_toc((const uint8_t *)first, sizeof(first), 0x7000,
            layout) ||
        layout->tx.descriptor_offset != 0x200 ||
        layout->rx.descriptor_offset != 0x900)
        return RPM_V0_LDOB4_TOC;
    return 0;
}

static uint32_t plan_offset(const struct rpm_glink_ring_plan *plan,
    uint32_t offset)
{
    if (offset < plan->first_bytes) return plan->first_offset + offset;
    return plan->second_offset + offset - plan->first_bytes;
}

static int write_ring(void *context,
    const struct rpm_version_once_ops *ops, uint32_t data_offset,
    const struct rpm_glink_ring_plan *plan, const uint8_t *bytes,
    uint32_t count, struct rpm_v0_ldob4_report *report)
{
    for (uint32_t offset = 0; offset < count; offset += 4) {
        uint32_t relative = plan_offset(plan, offset);
        report->side_effects_possible = 1;
        ++report->data_write_attempts;
        if (ops->write32(context, data_offset + relative,
                get32(bytes + offset)))
            return RPM_V0_LDOB4_TX_UNCERTAIN;
    }
    return 0;
}

static int read_ring(void *context,
    const struct rpm_version_once_ops *ops, uint32_t data_offset,
    const struct rpm_glink_ring_plan *plan, uint8_t *bytes,
    uint32_t count)
{
    for (uint32_t offset = 0; offset < count; offset += 4) {
        uint32_t value;
        uint32_t relative = plan_offset(plan, offset);
        if (ops->read32(context, data_offset + relative, &value))
            return RPM_V0_LDOB4_IO;
        put32(bytes + offset, value);
    }
    return 0;
}

static int publish_tx(void *context,
    const struct rpm_version_once_ops *ops, uint32_t offset,
    uint32_t next, struct rpm_v0_ldob4_report *report)
{
    uint32_t observed;
    report->side_effects_possible = 1;
    ++report->index_write_attempts;
    if (ops->write32(context, offset, next) || ops->barrier(context) ||
        read32(context, ops, offset, &observed) || observed != next)
        return RPM_V0_LDOB4_TX_UNCERTAIN;
    return 0;
}

static int wait_delivery(void *context,
    const struct rpm_version_once_ops *ops, uint32_t offset,
    uint32_t expected, uint32_t budget, uint32_t *observed)
{
    uint64_t started = ops->now_us(context);
    for (;;) {
        if (ops->read32(context, offset, observed))
            return RPM_V0_LDOB4_IO;
        if (*observed == expected) return 0;
        if ((uint32_t)(ops->now_us(context) - started) >= budget)
            return RPM_V0_LDOB4_DELIVERY_TIMEOUT;
        ops->delay_us(context, 1000);
    }
}

static void put_kvp(uint8_t *request, size_t offset, uint32_t key,
    uint32_t value)
{
    put32(request + offset, key);
    put32(request + offset + 4, 4);
    put32(request + offset + 8, value);
}

static int encode_request_values(uint8_t *request, uint32_t *bytes,
    uint32_t message_id, uint32_t enabled)
{
    const uint32_t kvps = 4;
    const uint32_t total = 28 + kvps * 12;
    if (!request || !bytes) return RPM_V0_LDOB4_INVALID;
    for (uint32_t i = 0; i < total; ++i) request[i] = 0;
    put32(request, RPM_V0_REQ_SERVICE);
    put32(request + 4, total - 8);
    put32(request + 8, message_id);
    put32(request + 12, 0); /* active set */
    put32(request + 16, RPM_V0_LDOB4_RESOURCE_TYPE);
    put32(request + 20, RPM_V0_LDOB4_RESOURCE_ID);
    put32(request + 24, kvps * 12);
    put_kvp(request, 28, RPM_KEY_SWEN, enabled);
    put_kvp(request, 40, RPM_KEY_UV, UINT32_C(2950000));
    put_kvp(request, 52, RPM_KEY_MA, UINT32_C(570));
    put_kvp(request, 64, RPM_KEY_LSMD, 0);
    *bytes = total;
    return 0;
}

static int encode_request(uint8_t *request, uint32_t *bytes)
{
    return encode_request_values(request, bytes, RPM_V0_LDOB4_MESSAGE_ID, 1);
}

static uint32_t ring_used(uint32_t length, uint32_t read, uint32_t write)
{
    return write >= read ? write - read : length - (read - write);
}

static int consume_response(void *context,
    const struct rpm_version_once_ops *ops,
    const struct rpm_glink_layout *layout,
    uint32_t expected_message_id, uint32_t budget, uint32_t poll_us,
    struct rpm_v0_ldob4_report *report)
{
    uint64_t started = ops->now_us(context);
    for (;;) {
        uint32_t tx_read, tx_write, rx_read, rx_write;
        ++report->poll_attempts;
        if (read_indices(context, ops, &tx_read, &tx_write,
                &rx_read, &rx_write))
            return RPM_V0_LDOB4_IO;
        if (rx_read != report->rx_read_before)
            return RPM_V0_LDOB4_STATE;
        uint32_t used = ring_used(layout->rx.data_bytes, rx_read, rx_write);
        if (used >= 16) {
            uint8_t header[16];
            struct rpm_glink_ring_plan header_plan;
            if (rpm_glink_plan_rx(layout->rx.data_bytes, rx_read,
                    rx_write, 16, &header_plan) ||
                read_ring(context, ops, layout->rx.data_offset,
                    &header_plan, header, sizeof(header)))
                return RPM_V0_LDOB4_IO;
            uint32_t payload_bytes = get32(header + 8);
            if (payload_bytes && payload_bytes <= 256) {
                uint32_t frame_bytes = (uint32_t)aligned(16 + payload_bytes);
                if (used >= frame_bytes) {
                    uint8_t frame[272];
                    struct rpm_glink_ring_plan frame_plan;
                    struct rpm_glink_decoded_frame decoded;
                    size_t consumed;
                    if (rpm_glink_plan_rx(layout->rx.data_bytes, rx_read,
                            rx_write, frame_bytes, &frame_plan) ||
                        read_ring(context, ops, layout->rx.data_offset,
                            &frame_plan, frame, frame_bytes))
                        return RPM_V0_LDOB4_IO;
                    if (rpm_glink_decode_frame(frame, frame_bytes, &decoded,
                            &consumed) || consumed > frame_bytes)
                        return RPM_V0_LDOB4_PROTOCOL;
                    if (decoded.command != RPM_GLINK_TX_DATA ||
                        decoded.channel != RPM_V0_LDOB4_REMOTE_CID ||
                        decoded.payload_bytes != 20)
                        return RPM_V0_LDOB4_PROTOCOL;
                    for (unsigned i = 0; i < 5; ++i)
                        report->ack_words[i] =
                            get32(decoded.payload + i * 4);
                    report->response_seen = 1;
                    report->response_frame_bytes = (uint32_t)consumed;
                    report->response_payload_bytes = decoded.payload_bytes;
                    report->response_channel = decoded.channel;
                    report->response_magic = report->ack_words[0];
                    report->ack_message_id = report->ack_words[4];
                    if (report->ack_message_id != expected_message_id)
                        return RPM_V0_LDOB4_PROTOCOL;

                    struct rpm_glink_ring_plan rx_plan;
                    uint32_t observed;
                    if (rpm_glink_plan_rx(layout->rx.data_bytes, rx_read,
                            rx_write, (uint32_t)consumed, &rx_plan))
                        return RPM_V0_LDOB4_STATE;
                    report->side_effects_possible = 1;
                    ++report->index_write_attempts;
                    if (ops->write32(context, layout->rx.descriptor_offset,
                            rx_plan.next_index) ||
                        ops->barrier(context) ||
                        read32(context, ops,
                            layout->rx.descriptor_offset, &observed) ||
                        observed != rx_plan.next_index)
                        return RPM_V0_LDOB4_RX_UNCERTAIN;
                    report->rx_read_after = rx_plan.next_index;
                    report->rx_consumed = 1;
                    if (report->response_magic != RPM_V0_ACK_MAGIC ||
                        report->ack_words[2] != RPM_V0_MSG_ID_MAGIC ||
                        report->ack_words[3] != 4)
                        return RPM_V0_LDOB4_REMOTE_ERROR;
                    report->ready = 1;
                    return 0;
                }
            }
        }
        if ((uint32_t)(ops->now_us(context) - started) >= budget)
            return RPM_V0_LDOB4_ACK_TIMEOUT;
        ops->delay_us(context, poll_us);
    }
}

int rpm_v0_ldob4_probe(void *context,
    const struct rpm_version_once_ops *ops,
    uint32_t version_budget_us, uint32_t delivery_budget_us,
    uint32_t local_ack_budget_us, uint32_t response_budget_us,
    uint16_t request_cid, uint16_t ssr_cid, uint32_t max_scan_bytes,
    uint32_t poll_us, struct rpm_v0_ldob4_report *report)
{
    if (!context || !ops || !ops->read32 || !ops->write32 ||
        !ops->barrier || !ops->notify || !ops->now_us || !ops->delay_us ||
        !report || !version_budget_us || version_budget_us > 2000000 ||
        !delivery_budget_us || delivery_budget_us > 2000000 ||
        !local_ack_budget_us || local_ack_budget_us > 2000000 ||
        !response_budget_us || response_budget_us > 2000000 ||
        !poll_us || poll_us > response_budget_us ||
        !request_cid || !ssr_cid || request_cid == ssr_cid ||
        max_scan_bytes < 16 || max_scan_bytes > 1024 ||
        (max_scan_bytes & 7))
        return RPM_V0_LDOB4_INVALID;

    struct rpm_v0_ldob4_report result;
    for (size_t i = 0; i < sizeof(result); ++i)
        ((uint8_t *)&result)[i] = 0;
    *report = result;
    report->stage = 1;
    report->request_message_id = RPM_V0_LDOB4_MESSAGE_ID;
    report->resource_type = RPM_V0_LDOB4_RESOURCE_TYPE;
    report->resource_id = RPM_V0_LDOB4_RESOURCE_ID;
    report->kvp_count = 4;

    report->local_open_result = rpm_local_open2(context, ops,
        version_budget_us, delivery_budget_us, local_ack_budget_us,
        request_cid, ssr_cid, max_scan_bytes, &report->local_open);
    if (report->local_open_result) return report->local_open_result;
    if (!report->local_open.ready) return RPM_V0_LDOB4_STATE;

    struct rpm_glink_layout layout;
    int error = capture_layout(context, ops, &layout);
    if (error) return error;
    uint32_t tx_read, tx_write, rx_read, rx_write;
    error = read_indices(context, ops, &tx_read, &tx_write,
        &rx_read, &rx_write);
    if (error) return error;
    report->tx_read_before = tx_read;
    report->tx_write_before = tx_write;
    report->rx_read_before = rx_read;
    report->rx_read_after = rx_read;
    report->rx_write_before = rx_write;
    if (tx_read != 72 || tx_write != 72 ||
        rx_read != 80 || rx_write != 80)
        return RPM_V0_LDOB4_STATE;

    uint8_t request[80], frame[96];
    size_t frame_bytes;
    error = encode_request(request, &report->request_bytes);
    if (error || report->request_bytes != 76 ||
        rpm_glink_encode_data(request_cid, request, report->request_bytes,
            frame, sizeof(frame), &frame_bytes) ||
        frame_bytes != sizeof(frame))
        return RPM_V0_LDOB4_PROTOCOL;
    report->frame_bytes = (uint32_t)frame_bytes;

    struct rpm_glink_ring_plan tx_plan;
    if (rpm_glink_plan_tx(layout.tx.data_bytes, tx_read, tx_write,
            report->frame_bytes, &tx_plan))
        return RPM_V0_LDOB4_STATE;
    report->tx_write_after = tx_plan.next_index;
    report->stage = 2;
    error = write_ring(context, ops, layout.tx.data_offset, &tx_plan,
        frame, report->frame_bytes, report);
    if (error) return error;
    if (ops->barrier(context) ||
        publish_tx(context, ops, layout.tx.descriptor_offset + 4,
            report->tx_write_after, report))
        return RPM_V0_LDOB4_TX_UNCERTAIN;
    report->tx_committed = 1;
    report->side_effects_possible = 1;
    ++report->notify_attempts;
    if (ops->notify(context)) return RPM_V0_LDOB4_TX_UNCERTAIN;
    error = wait_delivery(context, ops, layout.tx.descriptor_offset,
        report->tx_write_after, delivery_budget_us,
        &report->tx_read_after);
    if (error) return error;
    report->tx_delivery_observed = 1;

    report->stage = 3;
    return consume_response(context, ops, &layout,
        RPM_V0_LDOB4_MESSAGE_ID, response_budget_us, poll_us, report);
}

static int send_request(void *context,
    const struct rpm_version_once_ops *ops,
    const struct rpm_glink_layout *layout, uint32_t message_id,
    uint32_t enabled, uint32_t delivery_budget_us,
    uint32_t response_budget_us, uint16_t request_cid, uint32_t poll_us,
    struct rpm_v0_ldob4_report *report)
{
    struct rpm_v0_ldob4_report result = {0};
    *report = result;
    report->stage = 1;
    report->request_message_id = message_id;
    report->resource_type = RPM_V0_LDOB4_RESOURCE_TYPE;
    report->resource_id = RPM_V0_LDOB4_RESOURCE_ID;
    report->kvp_count = 4;

    uint32_t tx_read, tx_write, rx_read, rx_write;
    int error = read_indices(context, ops, &tx_read, &tx_write,
        &rx_read, &rx_write);
    if (error) return error;
    report->tx_read_before = tx_read;
    report->tx_write_before = tx_write;
    report->rx_read_before = rx_read;
    report->rx_read_after = rx_read;
    report->rx_write_before = rx_write;
    if (tx_read != tx_write || rx_read != rx_write)
        return RPM_V0_LDOB4_STATE;

    uint8_t request[80], frame[96];
    size_t frame_bytes;
    error = encode_request_values(request, &report->request_bytes,
        message_id, enabled);
    if (error || report->request_bytes != 76 ||
        rpm_glink_encode_data(request_cid, request, report->request_bytes,
            frame, sizeof(frame), &frame_bytes) ||
        frame_bytes != sizeof(frame))
        return RPM_V0_LDOB4_PROTOCOL;
    report->frame_bytes = (uint32_t)frame_bytes;

    struct rpm_glink_ring_plan tx_plan;
    if (rpm_glink_plan_tx(layout->tx.data_bytes, tx_read, tx_write,
            report->frame_bytes, &tx_plan))
        return RPM_V0_LDOB4_STATE;
    report->tx_write_after = tx_plan.next_index;
    report->stage = 2;
    error = write_ring(context, ops, layout->tx.data_offset, &tx_plan,
        frame, report->frame_bytes, report);
    if (error) return error;
    if (ops->barrier(context) ||
        publish_tx(context, ops, layout->tx.descriptor_offset + 4,
            report->tx_write_after, report))
        return RPM_V0_LDOB4_TX_UNCERTAIN;
    report->tx_committed = 1;
    report->side_effects_possible = 1;
    ++report->notify_attempts;
    if (ops->notify(context)) return RPM_V0_LDOB4_TX_UNCERTAIN;
    error = wait_delivery(context, ops, layout->tx.descriptor_offset,
        report->tx_write_after, delivery_budget_us,
        &report->tx_read_after);
    if (error) return error;
    report->tx_delivery_observed = 1;

    report->stage = 3;
    error = consume_response(context, ops, layout,
        message_id, response_budget_us, poll_us, report);
    if (error) return error;
    if (!report->response_seen ||
        report->ack_message_id != message_id)
        return RPM_V0_LDOB4_PROTOCOL;
    report->ready = 1;
    return 0;
}

int rpm_v0_ldob4_power_cycle(void *context,
    const struct rpm_version_once_ops *ops,
    uint32_t version_budget_us, uint32_t delivery_budget_us,
    uint32_t local_ack_budget_us, uint32_t response_budget_us,
    uint16_t request_cid, uint16_t ssr_cid, uint32_t max_scan_bytes,
    uint32_t poll_us, uint32_t off_delay_us, uint32_t on_settle_us,
    struct rpm_v0_ldob4_report *off, struct rpm_v0_ldob4_report *on)
{
    if (!context || !ops || !ops->read32 || !ops->write32 ||
        !ops->barrier || !ops->notify || !ops->now_us || !ops->delay_us ||
        !off || !on || !version_budget_us || version_budget_us > 2000000 ||
        !delivery_budget_us || delivery_budget_us > 2000000 ||
        !local_ack_budget_us || local_ack_budget_us > 2000000 ||
        !response_budget_us || response_budget_us > 2000000 ||
        !poll_us || poll_us > response_budget_us ||
        !off_delay_us || off_delay_us > 100000 ||
        !on_settle_us || on_settle_us > 100000 ||
        !request_cid || !ssr_cid || request_cid == ssr_cid ||
        max_scan_bytes < 16 || max_scan_bytes > 1024 ||
        (max_scan_bytes & 7))
        return RPM_V0_LDOB4_INVALID;

    struct rpm_v0_ldob4_report off_result = {0};
    struct rpm_v0_ldob4_report on_result = {0};
    struct rpm_local_open2_report local_open = {0};
    *off = off_result;
    *on = on_result;
    int local_open_result = rpm_local_open2(context, ops,
        version_budget_us, delivery_budget_us, local_ack_budget_us,
        request_cid, ssr_cid, max_scan_bytes, &local_open);
    if (local_open_result) return local_open_result;
    if (!local_open.ready) return RPM_V0_LDOB4_STATE;

    struct rpm_glink_layout layout;
    int error = capture_layout(context, ops, &layout);
    if (error) return error;

    error = send_request(context, ops, &layout, 2, 0,
        delivery_budget_us, response_budget_us, request_cid, poll_us, off);
    if (error || !off->ready) return error ? error : RPM_V0_LDOB4_STATE;
    off->local_open_result = local_open_result;
    off->local_open = local_open;
    ops->delay_us(context, off_delay_us);

    error = send_request(context, ops, &layout, 3, 1,
        delivery_budget_us, response_budget_us, request_cid, poll_us, on);
    if (error || !on->ready) return error ? error : RPM_V0_LDOB4_STATE;
    ops->delay_us(context, on_settle_us);
    on->stage = 4;
    return 0;
}
