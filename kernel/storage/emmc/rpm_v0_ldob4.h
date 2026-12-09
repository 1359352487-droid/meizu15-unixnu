/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_RPM_V0_LDOB4_H
#define MEIZU_RPM_V0_LDOB4_H
#include "rpm_local_open2.h"
#ifdef __cplusplus
extern "C" {
#endif

#define RPM_V0_LDOB4_MESSAGE_ID UINT32_C(2)
#define RPM_V0_LDOB4_RESOURCE_TYPE UINT32_C(0x626f646c) /* "ldob" */
#define RPM_V0_LDOB4_RESOURCE_ID UINT32_C(4)
#define RPM_V0_LDOB4_REMOTE_CID UINT16_C(2)

enum rpm_v0_ldob4_result {
    RPM_V0_LDOB4_INVALID = -130,
    RPM_V0_LDOB4_IO = -131,
    RPM_V0_LDOB4_TOC = -132,
    RPM_V0_LDOB4_STATE = -133,
    RPM_V0_LDOB4_PROTOCOL = -134,
    RPM_V0_LDOB4_TX_UNCERTAIN = -135,
    RPM_V0_LDOB4_DELIVERY_TIMEOUT = -136,
    RPM_V0_LDOB4_ACK_TIMEOUT = -137,
    RPM_V0_LDOB4_REMOTE_ERROR = -138,
    RPM_V0_LDOB4_RX_UNCERTAIN = -139
};

struct rpm_v0_ldob4_report {
    uint32_t stage;
    int local_open_result;
    struct rpm_local_open2_report local_open;
    uint32_t tx_read_before;
    uint32_t tx_write_before;
    uint32_t tx_read_after;
    uint32_t tx_write_after;
    uint32_t request_bytes;
    uint32_t frame_bytes;
    uint32_t request_message_id;
    uint32_t resource_type;
    uint32_t resource_id;
    uint32_t kvp_count;
    uint32_t data_write_attempts;
    uint32_t index_write_attempts;
    uint32_t notify_attempts;
    uint32_t poll_attempts;
    uint32_t rx_read_before;
    uint32_t rx_write_before;
    uint32_t rx_read_after;
    uint32_t response_frame_bytes;
    uint32_t response_payload_bytes;
    uint32_t response_channel;
    uint32_t response_magic;
    uint32_t ack_message_id;
    uint32_t ack_words[5];
    uint8_t side_effects_possible;
    uint8_t tx_committed;
    uint8_t tx_delivery_observed;
    uint8_t response_seen;
    uint8_t rx_consumed;
    uint8_t ready;
};

/*
 * 在564完成的两个本地OPEN/ACK之后，向rpm_requests发送一条V0 ldob/4
 * active-set请求。四个KVP复述Flyme当前已启用的PM660L_L4状态：
 * swen=1、uv=2950000、ma=570、lsmd=0。
 *
 * 请求使用固定message ID 2，并只在完整请求独占写入后发布一次TX索引和通知。
 * 出站DATA使用本地channel 11；RPM读取请求后返回的DATA使用远端channel 2
 * 和20字节V0 ACK。回包必须为
 * 0x00716572、12、0x2367736d、4、2；响应只有在完整匹配并
 * 成功推进RX读索引后才标记ready。
 *
 * 本入口不枚举eMMC、不操作SDHCI，也不修改LDOB4约束。任何TX/RX写入后失败
 * 都可能已有外部副作用，调用方禁止自动重发或复用同一会话/消息ID。
 */
int rpm_v0_ldob4_probe(void *context,
    const struct rpm_version_once_ops *ops,
    uint32_t version_budget_us, uint32_t delivery_budget_us,
    uint32_t local_ack_budget_us, uint32_t response_budget_us,
    uint16_t request_cid, uint16_t ssr_cid, uint32_t max_scan_bytes,
    uint32_t poll_us, struct rpm_v0_ldob4_report *report);

/*
 * 在一个已建立的本地GLINK会话中，先以message ID 2关闭LDOB4，
 * 等待off_delay_us，再以message ID 3恢复2950000uV、570mA和LDO low
 * sleep mode 0，并等待on_settle_us。
 *
 * 两个回包都必须逐字匹配20字节V0 ACK；RX消费后索引必须回读一致。
 * 任一请求提交后失败均不自动重试，调用方必须结束本次启动。
 */
int rpm_v0_ldob4_power_cycle(void *context,
    const struct rpm_version_once_ops *ops,
    uint32_t version_budget_us, uint32_t delivery_budget_us,
    uint32_t local_ack_budget_us, uint32_t response_budget_us,
    uint16_t request_cid, uint16_t ssr_cid, uint32_t max_scan_bytes,
    uint32_t poll_us, uint32_t off_delay_us, uint32_t on_settle_us,
    struct rpm_v0_ldob4_report *off, struct rpm_v0_ldob4_report *on);

#ifdef __cplusplus
}
#endif
#endif
