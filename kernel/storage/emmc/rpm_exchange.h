/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_RPM_EXCHANGE_H
#define MEIZU_RPM_EXCHANGE_H
#include "rpm_message_codec.h"
#ifdef __cplusplus
extern "C" {
#endif
enum rpm_exchange_result {
    RPM_EXCHANGE_INVALID=-10, RPM_EXCHANGE_ID_EXHAUSTED=-11,
    RPM_EXCHANGE_TRANSPORT=-12, RPM_EXCHANGE_TIMEOUT=-13,
    RPM_EXCHANGE_RECONNECTED=-14, RPM_EXCHANGE_REMOTE_ERROR=-15,
    RPM_EXCHANGE_BAD_REPLY=-16
};
/* 单通道单请求；只在新生命周期初始化一次，重连不重置next_message_id。 */
struct rpm_exchange_session { uint64_t next_message_id; };
#define RPM_EXCHANGE_SESSION_INIT { UINT64_C(2) }
struct rpm_exchange_ops {
    /* 通道代次非零且单调唯一；任何掉线/重连/远端重启均改变值。 */
    uint64_t (*generation)(void *context);
    /* 0=完整提交，其他=失败；失败可能已提交，库不重发也不回收ID。 */
    int (*send)(void *context,const uint8_t *frame,size_t bytes);
    /* 1=一条完整RPM帧，0=暂时无数据，其他=失败；禁止超出capacity写入。 */
    int (*receive)(void *context,uint8_t *frame,size_t capacity,size_t *bytes);
    uint64_t (*now_us)(void *context);
    void (*delay_us)(void *context,uint32_t duration);
};
struct rpm_exchange_report {
    uint64_t generation;
    uint32_t message_id;
    uint32_t resource_type,resource_id,set;
    uint32_t receive_calls,unmatched_frames;
    uint8_t send_attempted;
    uint8_t matching_reply_received;
};
/*
 * 通过已建立的RPM消息通道等待单个真实应答；没有GLINK或硬件回调实现。
 * 调用方全程独占session/通道，保证所有回调有界且generation/时钟可用。
 * format须事先实际确认，generation是提供者本地可靠代次，不在RPM线上传输。
 * 超时1至5000000us，poll非零且<=timeout；计时包含generation、send和receive耗时，
 * 单调计数器允许uint64回绕，冻结时额外次数上限保证结束。不能修复阻塞回调。
 * 每次提交前消耗一个ID，直到UINT32_MAX为止，终身不回收/回绕；耗尽拒绝。
 * 重连/超时/写失败不能重新初始化session后复用ID；新对象必须有全新无旧帧通道。
 * 接收合法但其他ID的帧只计入unmatched，不作为本次成功；本API专用单请求通道，
 * 不用于会丢弃其他并发调用者应答的共享接收队列。畸形帧直接失败而不继续猜测。
 * reply只在收到结构有效、代次一致且未超时的匹配应答后提交；NACK也提交reply，
 * 但返回REMOTE_ERROR而非0。其他错误保持reply，report有效后记录已尝试副作用。
 * 无效请求/回调/时限/编码输入保持session、reply、report且不调用提供者。
 * 返回0只表示收到匹配ACK，不证明PMIC电气状态、时钟或存储就绪。
 * 所有对象须互不重叠；传输提供者负责设备顺序、缓存、GLINK组帧和通道身份。
 */
int rpm_exchange_u32(struct rpm_exchange_session *session,void *context,
    const struct rpm_exchange_ops *ops,enum rpm_message_format format,
    uint32_t set,uint32_t resource_type,uint32_t resource_id,
    const struct rpm_u32_kvp *pairs,size_t pair_count,
    uint32_t timeout_us,uint32_t poll_us,
    struct rpm_message_reply *reply,struct rpm_exchange_report *report);
#ifdef __cplusplus
}
#endif
#endif
