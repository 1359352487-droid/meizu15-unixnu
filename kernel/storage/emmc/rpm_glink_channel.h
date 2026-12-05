/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_RPM_GLINK_CHANNEL_H
#define MEIZU_RPM_GLINK_CHANNEL_H
#include "rpm_glink_frame.h"
#ifdef __cplusplus
extern "C" {
#endif
enum rpm_channel_result {
    RPM_CHANNEL_INVALID=-10, RPM_CHANNEL_BUSY=-11, RPM_CHANNEL_PROTOCOL=-12,
    RPM_CHANNEL_STALE=-13, RPM_CHANNEL_TIMEOUT=-14, RPM_CHANNEL_FAILED=-15
};
enum rpm_channel_commit { RPM_CHANNEL_SENT, RPM_CHANNEL_NOT_SENT, RPM_CHANNEL_UNCERTAIN };
struct rpm_glink_channel {
    uint64_t generation,started_us,next_token,pending_token;
    uint32_t timeout_us;
    uint16_t local_cid,remote_cid,pending_command;
    uint8_t version_sent,remote_version_seen,version_ack_sent,version_ack_received;
    uint8_t open_sent,remote_open_seen,open_ack_sent,open_ack_received;
    uint8_t remote_closed,close_ack_sent,failed;
};
/*
 * 单个rpm_requests通道，版本1、支持features=0的保守子集，intentless由板级提供者确认。
 * init只可在全新、无旧帧的通道生命周期调用；generation必须非零且单调唯一，CID非零。
 * 本模块不分配CID或generation，不实现FIFO/MMIO/通知/中断；调用方全程独占状态。
 * timeout为握手总预算1至5000000us，需调用方定期提供真实now_us，支持uint64回绕。
 * 重连、远端重启或generation变化必须停止旧通道；不能以重新init掩盖未隔离的旧帧。
 */
int rpm_glink_channel_init(struct rpm_glink_channel *channel,uint64_t generation,
    uint16_t local_cid,uint64_t now_us,uint32_t timeout_us);
/*
 * prepare仅编码下一条控制帧并登记pending token，不宣称已发送。
 * FIFO容量不足时在prepare之前等待，或用NOT_SENT明确取消未产生副作用的计划。
 * SENT仅能在完整帧和索引已正确提交后调用；通知失败/部分写入/提交不确定用UNCERTAIN，
 * 后者使通道失败且禁止继续发送。不能在部分提交后按NOT_SENT重发。
 * pending token不复用；状态/参数错误保持buffer、bytes和token。
 */
int rpm_glink_channel_prepare(struct rpm_glink_channel *channel,uint64_t generation,
    uint64_t now_us,uint8_t *buffer,size_t capacity,size_t *bytes,uint64_t *token);
int rpm_glink_channel_commit(struct rpm_glink_channel *channel,uint64_t generation,
    uint64_t now_us,uint64_t token,enum rpm_channel_commit outcome);
/*
 * 接收前调用方稳定组帧，成功才推进consumed字节；MORE/错误不推进且输出保持。
 * 需要版本双方确认、local OPEN被对端确认、remote OPEN已由本地实际ACK提交，才ready。
 * incoming OPEN_ACK使用local CID，remote OPEN/DATA/SIGNALS/CLOSE使用remote CID。
 * DATA只在ready接收。关闭立即禁用DATA，再prepare/commit CLOSE_ACK。
 * 格式/顺序错误使通道failed，旧generation事件返回STALE且不污染当前状态。
 * 此ready是协议状态，不证明GLINK物理链路、本机固件、RPM ACK或供电稳定。
 */
int rpm_glink_channel_receive(struct rpm_glink_channel *channel,uint64_t generation,
    uint64_t now_us,const uint8_t *frame,size_t available,
    struct rpm_glink_decoded_frame *output,size_t *consumed);
int rpm_glink_channel_ready(const struct rpm_glink_channel *channel);
#ifdef __cplusplus
}
#endif
#endif
