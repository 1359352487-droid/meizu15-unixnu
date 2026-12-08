/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_RPM_LOCAL_OPEN2_H
#define MEIZU_RPM_LOCAL_OPEN2_H
#include "rpm_open_ack2.h"
#ifdef __cplusplus
extern "C" {
#endif

enum rpm_local_open2_result {
    RPM_LOCAL_OPEN2_INVALID = -110,
    RPM_LOCAL_OPEN2_IO = -111,
    RPM_LOCAL_OPEN2_TOC = -112,
    RPM_LOCAL_OPEN2_STATE = -113,
    RPM_LOCAL_OPEN2_PROTOCOL = -114,
    RPM_LOCAL_OPEN2_TX_UNCERTAIN = -115,
    RPM_LOCAL_OPEN2_DELIVERY_TIMEOUT = -116,
    RPM_LOCAL_OPEN2_ACK_TIMEOUT = -117,
    RPM_LOCAL_OPEN2_RX_UNCERTAIN = -118
};

struct rpm_local_open2_report {
    uint32_t stage;
    int remote_ack_result;
    uint16_t local_channel[2];
    struct rpm_open_ack2_report remote_open_ack;
    uint32_t tx_read_before;
    uint32_t tx_write_before;
    uint32_t next_tx_write;
    uint32_t tx_read_after;
    uint32_t local_open_frames;
    uint32_t local_ack_frames;
    uint32_t rx_read_before;
    uint32_t rx_read_after;
    uint32_t scan_attempts;
    uint32_t data_write_attempts;
    uint32_t index_write_attempts;
    uint32_t notify_attempts;
    uint8_t side_effects_possible;
    uint8_t tx_committed;
    uint8_t tx_delivery_observed;
    uint8_t local_open_keys[2];
    uint8_t ready;
};

/*
 * 在562远端OPEN确认后，为rpm_requests和glink_ssr分别发送本地OPEN，
 * 两个不同local CID由调用方提供。两条OPEN作为48字节批次只发布一次TX索引；
 * RPM读取后，等待并只消费最多两条匹配本local CID的OPEN_ACK。
 * 成功ready表示两个方向的OPEN/ACK均已完成，不表示RPM请求、供电或eMMC可用。
 * TX/RX潜在写后失败均不确定，禁止重发；不改用远端CID作为本地CID。
 */
int rpm_local_open2(void *context, const struct rpm_version_once_ops *ops,
    uint32_t version_budget_us, uint32_t delivery_budget_us,
    uint32_t ack_wait_budget_us, uint16_t first_local_cid,
    uint16_t second_local_cid, uint32_t max_scan_bytes,
    struct rpm_local_open2_report *report);

#ifdef __cplusplus
}
#endif
#endif
