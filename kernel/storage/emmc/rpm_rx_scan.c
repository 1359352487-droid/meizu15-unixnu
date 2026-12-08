/* SPDX-License-Identifier: MIT */
#include "rpm_rx_scan.h"

static uint16_t get16(const uint8_t *bytes)
{
    return (uint16_t)bytes[0] | (uint16_t)bytes[1] << 8;
}

static uint32_t get32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
        (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static int read_word(void *context, const struct rpm_rx_scan_ops *ops,
    struct rpm_rx_scan_report *report, uint32_t offset, uint32_t *value)
{
    ++report->reads;
    return ops->read32(context, offset, value) ? RPM_RX_SCAN_IO : 0;
}

static int capture_toc(void *context, const struct rpm_rx_scan_ops *ops,
    struct rpm_rx_scan_report *report, uint32_t *words)
{
    if (ops->barrier(context)) return RPM_RX_SCAN_IO;
    for (uint32_t i = 0; i < 64; ++i) {
        int error = read_word(context, ops, report, 0x6f00 + i * 4, &words[i]);
        if (error) return error;
    }
    return ops->barrier(context) ? RPM_RX_SCAN_IO : 0;
}

static int read_indices(void *context, const struct rpm_rx_scan_ops *ops,
    struct rpm_rx_scan_report *report, uint32_t *tx_read, uint32_t *tx_write,
    uint32_t *rx_read, uint32_t *rx_write)
{
    if (read_word(context, ops, report, 0x200, tx_read) ||
        read_word(context, ops, report, 0x204, tx_write) ||
        read_word(context, ops, report, 0x900, rx_read) ||
        read_word(context, ops, report, 0x904, rx_write))
        return RPM_RX_SCAN_IO;
    return ops->barrier(context) ? RPM_RX_SCAN_IO : 0;
}

static uint32_t used_bytes(uint32_t read, uint32_t write, uint32_t bytes)
{
    return write >= read ? write - read : bytes - read + write;
}

static int capture_open_name(const uint8_t *input, uint32_t bytes,
    struct rpm_rx_scan_frame *frame)
{
    if (bytes < 2 || input[bytes - 1] != 0) return RPM_RX_SCAN_PROTOCOL;
    for (uint32_t i = 0; i + 1 < bytes; ++i)
        if (input[i] < 32 || input[i] > 126) return RPM_RX_SCAN_PROTOCOL;
    frame->channel_name_bytes = (uint8_t)bytes;
    for (uint32_t i = 0; i < bytes; ++i)
        frame->channel_name[i] = (char)input[i];
    return 0;
}

static int scan_frames(struct rpm_rx_scan_report *report,
    const uint8_t *snapshot, uint32_t bytes)
{
    uint32_t offset = 0;
    while (offset < bytes) {
        if (bytes - offset < 8) {
            report->bad_offset = offset;
            return RPM_RX_SCAN_PROTOCOL;
        }
        const uint8_t *header = snapshot + offset;
        uint16_t command = get16(header);
        uint16_t parameter1 = get16(header + 2);
        uint32_t parameter2 = get32(header + 4);
        uint32_t length = 8;

        switch (command) {
        case 0:
        case 1:
            if (parameter1 != 1) {
                report->bad_offset = offset;
                report->bad_command = command;
                report->bad_parameter1 = parameter1;
                report->bad_parameter2 = parameter2;
                return RPM_RX_SCAN_PROTOCOL;
            }
            break;
        case 2:
            if (parameter1 == 0 || parameter2 < 2 || parameter2 > 32) {
                report->bad_offset = offset;
                report->bad_command = command;
                report->bad_parameter1 = parameter1;
                report->bad_parameter2 = parameter2;
                return RPM_RX_SCAN_PROTOCOL;
            }
            length = (8 + parameter2 + 7) & ~UINT32_C(7);
            break;
        case 3:
        case 4:
        case 11:
        case 15:
            if (parameter1 == 0) {
                report->bad_offset = offset;
                report->bad_command = command;
                report->bad_parameter1 = parameter1;
                report->bad_parameter2 = parameter2;
                return RPM_RX_SCAN_PROTOCOL;
            }
            break;
        case 9:
            if (parameter1 == 0 || bytes - offset < 16) {
                report->bad_offset = offset;
                report->bad_command = command;
                report->bad_parameter1 = parameter1;
                report->bad_parameter2 = parameter2;
                return RPM_RX_SCAN_PROTOCOL;
            }
            uint32_t payload = get32(header + 8);
            uint32_t remaining = get32(header + 12);
            if (!payload || payload > 256 || remaining) {
                report->bad_offset = offset;
                report->bad_command = command;
                report->bad_parameter1 = parameter1;
                report->bad_parameter2 = parameter2;
                return RPM_RX_SCAN_PROTOCOL;
            }
            length = (16 + payload + 7) & ~UINT32_C(7);
            break;
        case 13:
            if (parameter1 || parameter2) {
                report->bad_offset = offset;
                report->bad_command = command;
                report->bad_parameter1 = parameter1;
                report->bad_parameter2 = parameter2;
                return RPM_RX_SCAN_PROTOCOL;
            }
            break;
        default:
            report->bad_offset = offset;
            report->bad_command = command;
            report->bad_parameter1 = parameter1;
            report->bad_parameter2 = parameter2;
            return RPM_RX_SCAN_PROTOCOL;
        }

        if (length > bytes - offset) {
            report->bad_offset = offset;
            report->bad_command = command;
            report->bad_parameter1 = parameter1;
            report->bad_parameter2 = parameter2;
            return RPM_RX_SCAN_PROTOCOL;
        }
        if (report->frames < RPM_RX_SCAN_MAX_FRAMES) {
            struct rpm_rx_scan_frame *frame = &report->frame[report->frames];
            frame->offset = offset;
            frame->length = length;
            frame->command = command;
            frame->parameter1 = parameter1;
            frame->parameter2 = parameter2;
            if (command == 2 &&
                capture_open_name(header + 8, parameter2, frame)) {
                report->bad_offset = offset;
                report->bad_command = command;
                report->bad_parameter1 = parameter1;
                report->bad_parameter2 = parameter2;
                return RPM_RX_SCAN_PROTOCOL;
            }
        }
        if (command == 2 && report->frames >= RPM_RX_SCAN_MAX_FRAMES) {
            struct rpm_rx_scan_frame ignored = {0};
            if (capture_open_name(header + 8, parameter2, &ignored)) {
                report->bad_offset = offset;
                report->bad_command = command;
                report->bad_parameter1 = parameter1;
                report->bad_parameter2 = parameter2;
                return RPM_RX_SCAN_PROTOCOL;
            }
        }
        ++report->frames;
        offset += length;
    }
    return 0;
}

int rpm_rx_scan(void *context, const struct rpm_rx_scan_ops *ops,
    uint32_t message_ram_bytes, uint32_t max_bytes,
    struct rpm_rx_scan_report *report)
{
    if (!ops || !ops->read32 || !ops->barrier || !report ||
        message_ram_bytes != 0x7000 || max_bytes < 8 ||
        max_bytes > 0x6f8 || (max_bytes & 7))
        return RPM_RX_SCAN_INVALID;

    struct rpm_rx_scan_report result = {0};
    *report = result;
    uint32_t first_toc[64], second_toc[64];
    struct rpm_glink_layout layout;
    report->stage = 1;
    int error = capture_toc(context, ops, report, first_toc);
    if (error) return error;
    error = capture_toc(context, ops, report, second_toc);
    if (error) return error;
    for (uint32_t i = 0; i < 64; ++i)
        if (first_toc[i] != second_toc[i]) return RPM_RX_SCAN_TOC;
    if (rpm_glink_parse_toc((const uint8_t *)first_toc,
            sizeof(first_toc), message_ram_bytes, &layout) ||
        layout.tx.descriptor_offset != 0x200 ||
        layout.rx.descriptor_offset != 0x900 ||
        layout.tx.data_bytes != 0x6f8 ||
        layout.rx.data_bytes != 0x6f8)
        return RPM_RX_SCAN_TOC;

    report->stage = 2;
    uint8_t snapshot[0x6f8];
    for (uint32_t sample = 0; sample < 3; ++sample) {
        uint32_t tx_read, tx_write, rx_read, rx_write;
        report->samples = sample + 1;
        error = read_indices(context, ops, report,
            &tx_read, &tx_write, &rx_read, &rx_write);
        if (error) return error;
        report->tx_read = tx_read;
        report->tx_write = tx_write;
        report->rx_read = rx_read;
        report->rx_write = rx_write;
        if (tx_read >= layout.tx.data_bytes || tx_write >= layout.tx.data_bytes ||
            rx_read >= layout.rx.data_bytes || rx_write >= layout.rx.data_bytes ||
            (tx_read | tx_write | rx_read | rx_write) & 7)
            return RPM_RX_SCAN_STATE;

        uint32_t used = used_bytes(rx_read, rx_write, layout.rx.data_bytes);
        uint32_t count = used < max_bytes ? used : max_bytes;
        report->used_bytes = used;
        report->captured_bytes = count;
        ++report->stage;
        if (ops->barrier(context)) return RPM_RX_SCAN_IO;
        for (uint32_t i = 0; i < count; i += 4) {
            uint32_t logical = rx_read + i;
            if (logical >= layout.rx.data_bytes)
                logical -= layout.rx.data_bytes;
            uint32_t word;
            error = read_word(context, ops, report,
                layout.rx.data_offset + logical, &word);
            if (error) return error;
            snapshot[i] = (uint8_t)word;
            snapshot[i + 1] = (uint8_t)(word >> 8);
            snapshot[i + 2] = (uint8_t)(word >> 16);
            snapshot[i + 3] = (uint8_t)(word >> 24);
        }
        if (ops->barrier(context)) return RPM_RX_SCAN_IO;
        uint32_t after_tx_read, after_tx_write, after_rx_read, after_rx_write;
        error = read_indices(context, ops, report,
            &after_tx_read, &after_tx_write, &after_rx_read, &after_rx_write);
        if (error) return error;
        if (tx_read == after_tx_read && tx_write == after_tx_write &&
            rx_read == after_rx_read && rx_write == after_rx_write) {
            report->stable = 1;
            break;
        }
    }
    if (!report->stable) return RPM_RX_SCAN_UNSTABLE;
    for (uint32_t i = 0; i < 4 && i * 4 < report->captured_bytes; ++i)
        report->raw_words[i] = get32(snapshot + i * 4);
    report->stage = 5;
    error = scan_frames(report, snapshot, report->captured_bytes);
    if (error) return error;
    report->stage = 6;
    return 0;
}
