/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_RPM_GLINK_TRANSPORT_H
#define MEIZU_RPM_GLINK_TRANSPORT_H
#include "rpm_glink_fifo_rx.h"
#include "rpm_glink_channel.h"
#include "rpm_exchange.h"
#ifdef __cplusplus
extern "C" {
#endif
enum rpm_link_result {
    RPM_LINK_INVALID=-40,RPM_LINK_FAILED=-41,RPM_LINK_STALE=-42,
    RPM_LINK_CLOSED=-43,RPM_LINK_PROTOCOL=-44
};
struct rpm_glink_transport {
    struct rpm_glink_channel channel;
    struct rpm_glink_tx_session tx;
    struct rpm_glink_rx_session rx;
    struct rpm_glink_layout layout;
    struct rpm_glink_fifo_ops fifo_ops;
    void *context;
    uint64_t (*now_us)(void *context);
    void (*delay_us)(void *context,uint32_t duration);
    struct rpm_glink_tx_report last_tx;
    struct rpm_glink_rx_report last_rx;
    int last_error;
    uint8_t failed;
};
/*
 * 连接已验证的目录、FIFO收发、通道状态机和RPM等待器，不提供实际MMIO或中断。
 * 本API仅用于独占的rpm_requests通道，版本1/features0/intentless须由板级实测确认。
 * 初始化前提供者已隔离旧生命周期、稳定捕获tx_head/rx_tail并确认FIFO索引所有权。
 * generation非零且不复用；不重置任何远端FIFO，不分配CID或RPM消息ID。
 * 目录必须来自真实TOC，init只验证边界和相交，不读硬件；now_us为初始化时间。
 * 提供者保证生命周期与整次step/send/exchange互斥、唯一读写者、Device映射、
 * 内存顺序/缓存、所有回调有界、真实单调时钟和掉线检测；generation不能代替互斥。
 * 对象与所有输出互不重叠；初始化不能用来恢复未隔离的错误通道或复用旧消息ID。
 */
int rpm_glink_transport_init(struct rpm_glink_transport *link,void *context,
    const struct rpm_glink_fifo_ops *ops,const struct rpm_glink_layout *layout,
    uint64_t generation,uint16_t local_cid,uint32_t tx_head,uint32_t rx_tail,
    uint64_t now_us,uint32_t handshake_timeout_us,
    uint64_t (*clock_us)(void *),void (*delay_us)(void *,uint32_t));
/*
 * 每步最多消费一帧、提交一个控制帧；不阻塞、不自动循环，无数据返回0，RPM数据返回1。
 * payload容量至少256，仅返回1时发布payload/bytes。信号/控制帧不冒充RPM应答。
 * 收到DATA后按remote CID和ready校验；本地DATA始终用local CID，防止CID混用。
 * 普通TX容量不足只能在确定零副作用时取消prepare token；下步可重新计划，
 * 部分写入、索引或通知失败都使整个链路失效，不将其当NOT_SENT重新发送。
 * RX消费完成后才推进通道；协议拒绝、IO或代次变化停止整个链路，禁止丢帧继续。
 * CLOSE收到后立即禁用数据，尽力提交CLOSE_ACK；空间不足时后续step可继续ACK，
 * 提交完成返回CLOSED。调用方不得在CLOSE发生后发送电源请求。
 * 超时由每步提供的真实时钟和状态机预算判断；调用方须定期调度，不能修复阻塞回调。
 */
int rpm_glink_transport_step(struct rpm_glink_transport *link,
    uint8_t *payload,size_t capacity,size_t *bytes);
int rpm_glink_transport_ready(const struct rpm_glink_transport *link);
/* 完整发送一条RPM负载。BUSY表示零写，调用方可等待；其他错误封锁链路。 */
int rpm_glink_transport_send(struct rpm_glink_transport *link,const uint8_t *payload,size_t bytes);
/*
 * 供真实rpm_exchange_u32使用，context必须是已ready的link。
 * send在BUSY时向等待器返回失败而不重发；消息ID仍按等待器规则消耗。
 * 请求前先确认ready和容量，专用接收通道不服务其他并发请求。
 * last_error/last_rx/last_tx保留底层证据；匹配ACK不等于电源或存储就绪。
 */
extern const struct rpm_exchange_ops rpm_glink_transport_exchange_ops;
#ifdef __cplusplus
}
#endif
#endif
