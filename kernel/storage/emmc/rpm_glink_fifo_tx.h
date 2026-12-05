/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_RPM_GLINK_FIFO_TX_H
#define MEIZU_RPM_GLINK_FIFO_TX_H
#include "rpm_glink_layout.h"
#include "rpm_glink_frame.h"
#ifdef __cplusplus
extern "C" {
#endif
enum rpm_fifo_result {
    RPM_FIFO_INVALID=-20, RPM_FIFO_STALE=-21, RPM_FIFO_IO=-22,
    RPM_FIFO_CORRUPT=-23, RPM_FIFO_POISONED=-24
};
struct rpm_glink_fifo_ops {
    uint64_t (*generation)(void *context);
    int (*read32)(void *context,uint32_t offset,uint32_t *value);
    int (*write32)(void *context,uint32_t offset,uint32_t value);
    int (*barrier)(void *context);
    /* 仅在完整数据/索引已发布并回读后通知，错误可能已发中断。 */
    int (*notify)(void *context);
};
struct rpm_glink_tx_session {
    uint64_t generation;
    uint32_t committed_write_index;
    uint8_t poisoned;
};
struct rpm_glink_tx_report {
    uint32_t previous_index,next_index,data_write_attempts;
    uint8_t side_effects_possible,index_write_attempted,index_readback_verified;
    uint8_t notification_attempted,complete;
};
/*
 * 对已确认TOC的TX FIFO提交一条完整普通GLINK帧；不建立映射、不实现实际MMIO回调。
 * session初始索引须由提供者在独占、全新已隔离的通道中有序捕获，不重置远端FIFO。
 * msgram_bytes是实际映射长度，fifo来自已确认目录；再次核验desc+8/data边界及TOC保留。
 * 提供者保证全程唯一TX写者、read32/write32恰好32位Device访问并报告异常，所有回调有界；
 * 所有参数对象互不重叠，frame在调用期间保持不变；生命周期切换须与整个调用互斥，
 * generation检查用于发现失效，不能代替重启隔离或保证两次回调间不会发生远端重启。
 * barrier完成平台所需缓存/屏障，generation在任何掉线/重连/远端重启时改变且不可复用。
 * 本地head必须等于session.committed_write_index，发现外部写者即poison，不覆盖索引。
 * 数据按小端32位逐字写、允许环绕；全部数据后barrier，再发布head、barrier、回读head，
 * 最后notify。只在通知及末次代次检查成功后complete=1，提交索引不是收到远端ACK。
 * 容量不足返回RPM_GLINK_BUSY且零写，保留16字节普通TX保留区；不支持READ_NOTIF特殊发送。
 * 任意可能的写入之后错误/代次变化均poison，禁止重发；notify失败也不可当NOT_SENT。
 * 初读/屏障错误无写时可返回IO，但不保证通道健康；提供者决定恢复，库不自动重试。
 * report仅有效参数和帧完整后发布，保存尝试次数/提交进度；无效输入保持所有对象且零回调。
 * 正确使用通道状态机时：仅本函数返回0才commit SENT，side_effects_possible=1的失败
 * 必须commit UNCERTAIN；无副作用的BUSY只能暂缓，不能把错误误报成功。
 * 不用于零拷贝/续传/READ_NOTIF保留命令；不能代替握手、RX、请求等待或电源状态验证。
 */
int rpm_glink_fifo_send(struct rpm_glink_tx_session *session,void *context,
    const struct rpm_glink_fifo_ops *ops,const struct rpm_glink_fifo_layout *fifo,
    uint32_t msgram_bytes,const uint8_t *frame,size_t frame_bytes,
    struct rpm_glink_tx_report *report);
#ifdef __cplusplus
}
#endif
#endif
