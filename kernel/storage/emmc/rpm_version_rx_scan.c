/* SPDX-License-Identifier: MIT */
#include "rpm_version_rx_scan.h"

struct scan_adapter {
    void *context;
    const struct rpm_version_once_ops *ops;
};

static int scan_read(void *context, uint32_t offset, uint32_t *value)
{
    const struct scan_adapter *adapter = context;
    return adapter->ops->read32(adapter->context, offset, value);
}

static int scan_barrier(void *context)
{
    const struct scan_adapter *adapter = context;
    return adapter->ops->barrier(adapter->context);
}

int rpm_version_rx_scan(void *context, const struct rpm_version_once_ops *ops,
    uint32_t version_budget_us, uint32_t max_scan_bytes,
    struct rpm_version_rx_scan_report *report)
{
    if (!context || !ops || !ops->read32 || !ops->write32 ||
        !ops->barrier || !ops->notify || !ops->now_us || !ops->delay_us ||
        !report || !version_budget_us || version_budget_us > 2000000 ||
        max_scan_bytes < 8 || max_scan_bytes > 1024 || (max_scan_bytes & 7))
        return RPM_VERSION_RX_SCAN_INVALID;

    struct rpm_version_rx_scan_report result = {0};
    *report = result;
    report->stage = 1;
    report->version_result = rpm_version_once(context, ops,
        version_budget_us, &report->version);
    report->stage = 2;

    if (report->version.stage >= 2 &&
        report->version_result != RPM_VONCE_IO &&
        report->version_result != RPM_VONCE_TOC) {
        struct scan_adapter adapter = {context, ops};
        const struct rpm_rx_scan_ops scan_ops = {scan_read, scan_barrier};
        report->scan_attempted = 1;
        report->scan_result = rpm_rx_scan(&adapter, &scan_ops,
            0x7000, max_scan_bytes, &report->scan);
    }
    report->stage = 3;
    if (report->scan_attempted && report->scan_result)
        return report->scan_result;
    if (report->version_result)
        return report->version_result;
    return 0;
}
