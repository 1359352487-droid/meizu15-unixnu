/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_RPM_OPEN_ACK2_H
#define MEIZU_RPM_OPEN_ACK2_H
#include "rpm_version_rx_scan.h"
#ifdef __cplusplus
extern "C" {
#endif

enum rpm_open_ack2_result {
    RPM_OPEN_ACK2_INVALID = -90,
    RPM_OPEN_ACK2_IO = -91,
    RPM_OPEN_ACK2_TOC = -92,
    RPM_OPEN_ACK2_STATE = -93,
    RPM_OPEN_ACK2_PROTOCOL = -94,
    RPM_OPEN_ACK2_BUSY = -95,
    RPM_OPEN_ACK2_TX_UNCERTAIN = -96,
    RPM_OPEN_ACK2_DELIVERY_TIMEOUT = -97,
    RPM_OPEN_ACK2_RX_UNCERTAIN = -98
};

struct rpm_open_ack2_report {
    uint32_t stage;
    int version_result;
    int scan_result;
    int ack_result;
    struct rpm_version_rx_scan_report scan_bundle;
    uint32_t tx_read_before;
    uint32_t tx_write_before;
    uint32_t next_tx_write;
    uint32_t tx_read_after;
    uint32_t rx_read_before;
    uint32_t rx_write_before;
    uint32_t rx_read_after;
    uint32_t data_write_attempts;
    uint32_t index_write_attempts;
    uint32_t notify_attempts;
    uint16_t ack_channel[2];
    uint8_t side_effects_possible;
    uint8_t tx_committed;
    uint8_t tx_delivery_observed;
    uint8_t rx_consumed;
    uint8_t complete;
};

/*
 * 在同一启动内发送一条VERSION、取得稳定RX快照，并且只对快照中已完整解码的
 * rpm_requests(channel 2)与glink_ssr(channel 3)各发一条OPEN_ACK。
 * 两条ACK先在TX FIFO中完整写入，再一次性发布写索引和一个通知；确认RPM已推进
 * TX读索引到两条ACK之后，才把对应64字节RX快照的读索引一次推进。
 * 输入状态、名称或索引不符时零ACK写入。任何可能写TX/RX之后的失败均返回不确定，
 * 调用方不得重发或重新初始化旧会话。成功只证明两条远端OPEN已确认、原64字节
 * 快照已消费，不证明本地OPEN、完整通道ready、供电或eMMC可用。
 */
int rpm_open_ack2(void *context, const struct rpm_version_once_ops *ops,
    uint32_t version_budget_us, uint32_t delivery_budget_us,
    uint32_t max_scan_bytes, struct rpm_open_ack2_report *report);

#ifdef __cplusplus
}
#endif
#endif
