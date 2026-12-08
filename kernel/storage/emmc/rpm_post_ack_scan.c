/* SPDX-License-Identifier: MIT */
#include "rpm_post_ack_scan.h"

struct post_scan_adapter {
    void *context;
    const struct rpm_version_once_ops *ops;
};

static int scan_read(void *context, uint32_t offset, uint32_t *value)
{
    const struct post_scan_adapter *adapter = context;
    return adapter->ops->read32(adapter->context, offset, value);
}

static int scan_barrier(void *context)
{
    const struct post_scan_adapter *adapter = context;
    return adapter->ops->barrier(adapter->context);
}

static int elapsed(uint64_t start, uint64_t now, uint32_t budget)
{
    return (uint32_t)(now - start) >= budget;
}

int rpm_post_ack_scan(void *context, const struct rpm_version_once_ops *ops,
    uint32_t version_budget_us, uint32_t delivery_budget_us,
    uint32_t wait_budget_us, uint32_t max_scan_bytes,
    struct rpm_post_ack_scan_report *report)
{
    if (!context || !ops || !ops->read32 || !ops->write32 || !ops->barrier ||
        !ops->notify || !ops->now_us || !ops->delay_us || !report ||
        !version_budget_us || version_budget_us > 2000000 ||
        !delivery_budget_us || delivery_budget_us > 2000000 ||
        !wait_budget_us || wait_budget_us > 2000000 ||
        max_scan_bytes < 8 || max_scan_bytes > 1024 ||
        (max_scan_bytes & 7))
        return RPM_OPEN_ACK2_INVALID;

    struct rpm_post_ack_scan_report result = {0};
    *report = result;
    report->stage = 1;
    report->open_ack_result = rpm_open_ack2(context, ops, version_budget_us,
        delivery_budget_us, max_scan_bytes, &report->open_ack);
    if (report->open_ack_result)
        return report->open_ack_result;
    if (!report->open_ack.complete || !report->open_ack.rx_consumed)
        return RPM_OPEN_ACK2_STATE;

    struct post_scan_adapter adapter = {context, ops};
    const struct rpm_rx_scan_ops scan_ops = {scan_read, scan_barrier};
    uint64_t started = ops->now_us(context);
    report->stage = 2;
    for (;;) {
        ++report->attempts;
        report->scan_result = rpm_rx_scan(&adapter, &scan_ops, 0x7000,
            max_scan_bytes, &report->scan);
        if (report->scan_result)
            return report->scan_result;
        report->last_rx_read = report->scan.rx_read;
        report->last_rx_write = report->scan.rx_write;
        report->used_bytes = report->scan.used_bytes;
        report->frames = report->scan.frames;
        if (report->used_bytes || report->frames) {
            report->observed = 1;
            report->stage = 3;
            return 0;
        }
        if (elapsed(started, ops->now_us(context), wait_budget_us)) {
            report->stage = 4;
            return 0;
        }
        ops->delay_us(context, 1000);
    }
}
