/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_RPM_MESSAGE_CODEC_H
#define MEIZU_RPM_MESSAGE_CODEC_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum rpm_message_format { RPM_MESSAGE_V0, RPM_MESSAGE_V1 };
enum rpm_codec_result {
    RPM_CODEC_OK=0, RPM_CODEC_INVALID=-1, RPM_CODEC_FORMAT=-2,
    RPM_CODEC_UNSUPPORTED=-3, RPM_CODEC_ID_MISMATCH=-4
};
struct rpm_u32_kvp { uint32_t key,value; };
enum rpm_reply_kind { RPM_REPLY_ACK, RPM_REPLY_REMOTE_ERROR };
struct rpm_message_reply {
    uint32_t message_id;
    enum rpm_reply_kind kind;
    uint32_t remote_error_code;
    uint32_t error_bytes;
    uint8_t error_text[128]; /* 有长度的原始错误字节，不保证NUL结尾。 */
};
/*
 * 根据固定msm_rpm协议生成完整请求帧，显式小端、无内存分配，不发送消息。
 * 只编码32位KVP，1至16项，key非零且不重复；保留原值，不判断调压器语义。
 * message_id>=2，调用方负责分配唯一ID、超时及迟到应答隔离；0/1被原驱动保留。
 * set为实际线协议active=0或sleep=1，不能把FDT qcom,set位掩码3直接传入。
 * V1资源编号最大4095，禁止截断；V0保持完整32位编号。格式必须由真实提供者确认。
 * resource_type使用RPM四字符小端键值，不根据资源名推断电源或硬件身份。
 * 错误保持buffer与output_bytes原值；成功只覆盖帧长度范围。
 * buffer和output_bytes必须有效且不重叠。未定义输入指针指向不足大小对象的行为。
 */
int rpm_message_encode_u32(enum rpm_message_format format,uint32_t message_id,
    uint32_t set,uint32_t resource_type,uint32_t resource_id,
    const struct rpm_u32_kvp *pairs,size_t pair_count,
    uint8_t *buffer,size_t capacity,size_t *output_bytes);
/*
 * 严格解析一条完整帧，不复用内核原版无边界指针算法。
 * V0支持req头+msg#四字节ID，及可选一个err变长KVP；V1支持ACK/NACK完整帧。
 * 传输层必须先完成组帧；不接受拼接、截断、未知消息或猜测另一协议版本。
 * 校验完全部结构后才核对expected_message_id，输出只在完整匹配时提交。
 * 返回OK仅表示解析成功，须检查reply.kind；REMOTE_ERROR即使错误码为0仍非成功ACK。
 * 应答不含资源身份，调用方必须维护ID到请求/通道/代次的唯一关联，不能单靠此函数
 * 证明电压已稳定或供电已完成。此模块没有MMIO、GLINK、RPM投票聚合或调压器操作。
 */
int rpm_message_decode_reply(enum rpm_message_format format,uint32_t expected_message_id,
    const uint8_t *frame,size_t frame_bytes,struct rpm_message_reply *reply);
#ifdef __cplusplus
}
#endif
#endif
