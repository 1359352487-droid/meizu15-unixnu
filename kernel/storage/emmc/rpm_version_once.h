/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_RPM_VERSION_ONCE_H
#define MEIZU_RPM_VERSION_ONCE_H
#include "rpm_glink_layout.h"
#include "rpm_glink_frame.h"
#ifdef __cplusplus
extern "C" {
#endif
enum rpm_version_once_result {
    RPM_VONCE_INVALID=-60,RPM_VONCE_IO=-61,RPM_VONCE_TOC=-62,
    RPM_VONCE_STATE=-63,RPM_VONCE_TIMEOUT=-64,RPM_VONCE_PROTOCOL=-65
};
struct rpm_version_once_ops {
    int (*read32)(void *,uint32_t,uint32_t *);
    int (*write32)(void *,uint32_t,uint32_t);
    int (*barrier)(void *);
    int (*notify)(void *);
    uint64_t (*now_us)(void *);
    void (*delay_us)(void *,uint32_t);
};
struct rpm_version_once_report {
    uint32_t stage,reads,data_write_attempts,head_write_attempts,notify_attempts;
    uint32_t tx_read,tx_write,rx_read,rx_write,rx_words[2];
    uint64_t elapsed_us;
    uint32_t peer_command,peer_features;
    uint8_t side_effects_possible,head_readback_ok,peer_control_observed;
};
/*
 * 本板一次性版本诊断，非可复用transport/session。调用方须在本次内核启动内独占RPM
 * AP写端，只允许执行一次，确认旧本地驱动不运行，回调为有界32位Device访问。
 * 固定本板MSGRAM0x7000/TOC0x6f00，真实目录双读一致且现有解析器接受，AP布局必须
 * 匹配真机已核对的TX0x200/RX0x900、数据各0x6f8，四索引全零才允许写入。
 * 只提交VERSION(v1,features0)8字节；数据回读、全目录复核、索引复核后发布本地TX
 * head8，回读后仅通知一次。任何错误停止，不重置或重试，不发送ACK/OPEN/DATA/电源。
 * 有写尝试前即标记可能副作用；之后失败不可重发。轮询最多2001次、最多2秒预算，
 * 回调delay每次最多1ms；只读远端RX首8字节，保留RX读索引不消费、不推进握手。
 * 接收到VERSION或features0的VERSION_ACK后记录原值；不建立ready、不生成虚假代次。
 * 轮询期间本地TX写索引必须8、RX读索引必须0，TX读索引仅0/8，RX写索引需合法。
 * 样本或目录不变不能检测所有远端重启/ABA，本探针不能用来发送真实RPM负载。
 */
int rpm_version_once(void *,const struct rpm_version_once_ops *,uint32_t,
    struct rpm_version_once_report *);
#ifdef __cplusplus
}
#endif
#endif
