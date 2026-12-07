/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_RPM_VERSION_RX_SCAN_H
#define MEIZU_RPM_VERSION_RX_SCAN_H
#include "rpm_rx_scan.h"
#include "rpm_version_once.h"
#ifdef __cplusplus
extern "C" {
#endif

enum rpm_version_rx_scan_result {
    RPM_VERSION_RX_SCAN_INVALID = -80,
    RPM_VERSION_RX_SCAN_IO = -81
};

struct rpm_version_rx_scan_report {
    uint32_t stage;
    int version_result;
    int scan_result;
    uint8_t scan_attempted;
    struct rpm_version_once_report version;
    struct rpm_rx_scan_report scan;
};

/*
 * 同一次只读快照诊断中的VERSION发送与RX扫描编排。
 * version_once只在四索引全零时发送一条VERSION；若启动时RX已有数据，
 * 它会返回STATE且零写，本函数随后直接扫描现有数据。
 * 扫描不推进RX索引、不发ACK或供电；总体成功只表示版本阶段有结果且
 * 现有队列形成稳定、可解释的快照，不证明完整握手或通道所有权。
 */
int rpm_version_rx_scan(void *context, const struct rpm_version_once_ops *ops,
    uint32_t version_budget_us, uint32_t max_scan_bytes,
    struct rpm_version_rx_scan_report *report);

#ifdef __cplusplus
}
#endif
#endif
