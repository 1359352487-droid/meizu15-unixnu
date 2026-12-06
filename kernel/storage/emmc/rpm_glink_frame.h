/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_RPM_GLINK_FRAME_H
#define MEIZU_RPM_GLINK_FRAME_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum rpm_glink_frame_result {
    RPM_FRAME_OK=0, RPM_FRAME_INVALID=-1, RPM_FRAME_BAD=-2,
    RPM_FRAME_UNSUPPORTED=-3, RPM_FRAME_MORE=-4
};
enum rpm_glink_command {
    RPM_GLINK_VERSION=0, RPM_GLINK_VERSION_ACK=1, RPM_GLINK_OPEN=2,
    RPM_GLINK_CLOSE=3, RPM_GLINK_OPEN_ACK=4, RPM_GLINK_TX_DATA=9,
    RPM_GLINK_CLOSE_ACK=11, RPM_GLINK_READ_NOTIF=13, RPM_GLINK_SIGNALS=15
};
struct rpm_glink_decoded_frame {
    uint16_t command,channel;
    uint32_t features_or_signals;
    uint32_t payload_bytes;
    uint8_t payload[256];
    char channel_name[32];
};
/*
 * 纯消息层，按旧RPM intentless格式，所有帧8字节对齐、小端，无MMIO或索引提交。
 * 仅版本1，features原样传递，不自动协商/认可特性。
 * OPEN名称长度1至31个可打印ASCII字节，不含NUL，库追加NUL/零填充；不支持迁移高位。
 * 本地发送channel必须1至65535。必须经真实版本/OPEN双向握手后才能发TX_DATA，
 * 本库不创建通道、不维护本地/远端CID映射。DATA采用riid=0、size_left=0整包提交，
 * 最大256字节RPM帧，空数据不支持；FIFO提交前仍须完整容量检查和独占/顺序契约。
 * 编码失败保持输出缓冲区及frame_bytes；对象须互不重叠且满足实际大小。
 */
int rpm_glink_encode_version(int acknowledgement,uint32_t features,
    uint8_t *output,size_t capacity,size_t *frame_bytes);
int rpm_glink_encode_open(uint16_t channel,const char *name,size_t name_bytes,
    uint8_t *output,size_t capacity,size_t *frame_bytes);
int rpm_glink_encode_control(enum rpm_glink_command command,uint16_t channel,
    uint32_t signals,uint8_t *output,size_t capacity,size_t *frame_bytes);
int rpm_glink_encode_data(uint16_t channel,const uint8_t *payload,size_t bytes,
    uint8_t *output,size_t capacity,size_t *frame_bytes);
/*
 * 从调用方稳定复制的连续FIFO字节流解析一帧，成功返回其8字节对齐长度consumed。
 * 后续帧可紧跟其后。不足完整帧返回MORE，不改output/consumed；畸形或未支持命令
 * 不能凭该结果推进FIFO索引，提供者必须执行明确恢复。输出复制数据，不保留输入指针。
 * VERSION/ACK仅版本1；DATA仅intentless riid0且无续传，CONT/其他协议明确拒绝。
 * 接收填充不参与负载，允许任意值；按线内size/OPEN长度严格限定读取。
 * 输出channel为对端线上CID，不能直接当本地CID使用。解析不等于握手或供电成功。
 */
int rpm_glink_decode_frame(const uint8_t *input,size_t available,
    struct rpm_glink_decoded_frame *output,size_t *consumed);
#ifdef __cplusplus
}
#endif
#endif
