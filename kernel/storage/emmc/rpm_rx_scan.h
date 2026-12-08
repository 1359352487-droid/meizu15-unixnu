/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_RPM_RX_SCAN_H
#define MEIZU_RPM_RX_SCAN_H
#include "rpm_glink_layout.h"
#ifdef __cplusplus
extern "C" {
#endif

#define RPM_RX_SCAN_MAX_FRAMES 16

enum rpm_rx_scan_result {
    RPM_RX_SCAN_INVALID = -70,
    RPM_RX_SCAN_IO = -71,
    RPM_RX_SCAN_TOC = -72,
    RPM_RX_SCAN_STATE = -73,
    RPM_RX_SCAN_PROTOCOL = -74,
    RPM_RX_SCAN_UNSTABLE = -75
};

struct rpm_rx_scan_frame {
    uint32_t offset;
    uint32_t length;
    uint16_t command;
    uint16_t parameter1;
    uint32_t parameter2;
    uint8_t channel_name_bytes;
    char channel_name[32];
};

struct rpm_rx_scan_report {
    uint32_t stage;
    uint32_t reads;
    uint32_t samples;
    uint32_t tx_read;
    uint32_t tx_write;
    uint32_t rx_read;
    uint32_t rx_write;
    uint32_t used_bytes;
    uint32_t captured_bytes;
    uint32_t frames;
    uint32_t bad_offset;
    uint16_t bad_command;
    uint16_t bad_parameter1;
    uint32_t bad_parameter2;
    uint32_t raw_words[4];
    uint8_t stable;
    struct rpm_rx_scan_frame frame[RPM_RX_SCAN_MAX_FRAMES];
};

struct rpm_rx_scan_ops {
    int (*read32)(void *, uint32_t, uint32_t *);
    int (*barrier)(void *);
};

/*
 * 只读快照RPM的RX环形队列，不写入任何索引或队列字节。
 * 调用方必须独占诊断入口并只读映射本板MSGRAM。函数先双读TOC并运行现有解析器，
 * 再至多尝试三次采样四个索引和最多max_bytes字节。只有采样前后索引一致才标记stable。
 * 扫描支持RPM无intent传输的VERSION/ACK、OPEN、CLOSE、OPEN_ACK、DATA、
 * CLOSE_ACK、READ_NOTIF和SIGNALS，按GLINK消息长度推进；未知、截断或非法消息停止。
 * OPEN名称必须为1至31个可打印ASCII字符并以NUL结尾，报告会复制名称供诊断显示。
 * 成功只表示完整快照可分段解释，不表示消费、握手、通道状态或驱动所有权已验证。
 */
int rpm_rx_scan(void *context, const struct rpm_rx_scan_ops *ops,
    uint32_t message_ram_bytes, uint32_t max_bytes,
    struct rpm_rx_scan_report *report);

#ifdef __cplusplus
}
#endif
#endif
