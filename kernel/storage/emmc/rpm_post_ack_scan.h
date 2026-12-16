/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_RPM_POST_ACK_SCAN_H
#define MEIZU_RPM_POST_ACK_SCAN_H
#include "rpm_open_ack2.h"
#ifdef __cplusplus
extern "C" {
#endif

struct rpm_post_ack_scan_report {
    uint32_t stage;
    int open_ack_result;
    int scan_result;
    uint32_t attempts;
    uint32_t last_rx_read;
    uint32_t last_rx_write;
    uint32_t used_bytes;
    uint32_t frames;
    uint8_t observed;
    struct rpm_open_ack2_report open_ack;
    struct rpm_rx_scan_report scan;
};

/*
 * 先完成562双OPEN_ACK及64字节RX消费，再在独立时间预算内重复只读扫描RX，
 * 观察RPM是否在ACK后继续发布新帧。函数不推进新RX读索引、不发送本地OPEN，
 * 也不供电或访问eMMC；超时且队列为空是正常结果，由observed=0表示。
 */
int rpm_post_ack_scan(void *context, const struct rpm_version_once_ops *ops,
    uint32_t version_budget_us, uint32_t delivery_budget_us,
    uint32_t wait_budget_us, uint32_t max_scan_bytes,
    struct rpm_post_ack_scan_report *report);

#ifdef __cplusplus
}
#endif
#endif
