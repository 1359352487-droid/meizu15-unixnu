/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_RPM_GLINK_FIFO_RX_H
#define MEIZU_RPM_GLINK_FIFO_RX_H
#include "rpm_glink_fifo_tx.h"
#ifdef __cplusplus
extern "C" {
#endif
enum rpm_glink_rx_result { RPM_RX_PROTOCOL=-30 };
#define RPM_GLINK_RX_FRAME_CAPACITY 272
struct rpm_glink_rx_session {
    uint64_t generation;
    uint32_t committed_read_index;
    uint8_t poisoned;
};
struct rpm_glink_rx_report {
    uint32_t previous_index,snapshot_write_index,next_index,copied_bytes;
    int decoder_status;
    uint16_t command;
    uint8_t side_effects_possible,index_write_attempted,index_readback_verified;
    uint8_t notification_attempted,complete;
};
/*
 * 从已确认TOC的RX FIFO取得一条完整GLINK帧，完成消费确认后才发布frame和frame_bytes。
 * frame_capacity至少272；无效参数或已poison时零回调且保持全部输出。
 * 参数对象互不重叠；session初始索引须在全新且已隔离的生命周期中有序捕获。
 * 仅使用ops的MSGRAM相对偏移32位访问，不建立真实映射或中断提供者。
 * 提供者保证全程唯一RX读者、远端遵守FIFO所有权且不覆盖未消费数据，
 * 正确Device映射/缓存/屏障、回调有界、映射生命周期和远端重启隔离。
 * generation非零且在任何掉线/重连/远端重启时改变且不复用；检查不能代替互斥。
 * 先捕获head并执行获取屏障，只读取该快照内的字节；按8字节增量调用真实帧解析器，
 * 最多复制272字节，不读取下一完整帧。空FIFO或不足完整帧返回RPM_GLINK_BUSY，
 * 不推进tail、不发通知；调用方必须以实际请求预算限制等待，库本身不轮询。
 * 完整解析后再次核对本地tail所有权，屏障后发布tail、屏障、回读验证。
 * 只有READ_NOTIF才在消费确认后调用notify；普通接收不发送额外中断。
 * 格式不支持/畸形返回RPM_RX_PROTOCOL，report.decoder_status保留解析器错误，
 * 不跳过未知帧且封锁session。索引损坏/外部读者、代次变化也封锁session。
 * 所有tail写尝试之前即标记可能副作用；其后任何失败均封锁且保持frame/frame_bytes，
 * 包括回读或READ_NOTIF通知失败。不得因未取得输出而重试原消费或重新初始化旧通道。
 * session.committed_read_index仅在tail回读成功后更新，不代表远端已观察到消费。
 * 调用方只在返回0后将帧交给通道状态机；协议/CID拒绝时停止整个通道，不能继续丢帧。
 * 本函数只处理帧和消费顺序，不维护握手、CID、RPM消息ID或电源状态。
 */
int rpm_glink_fifo_receive(struct rpm_glink_rx_session *session,void *context,
    const struct rpm_glink_fifo_ops *ops,const struct rpm_glink_fifo_layout *fifo,
    uint32_t msgram_bytes,uint8_t *frame,size_t frame_capacity,size_t *frame_bytes,
    struct rpm_glink_rx_report *report);
#ifdef __cplusplus
}
#endif
#endif
