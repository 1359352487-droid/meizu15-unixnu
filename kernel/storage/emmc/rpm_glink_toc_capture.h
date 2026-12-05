/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_RPM_GLINK_TOC_CAPTURE_H
#define MEIZU_RPM_GLINK_TOC_CAPTURE_H
#include "rpm_glink_layout.h"
#ifdef __cplusplus
extern "C" {
#endif
enum rpm_toc_capture_result {
    RPM_TOC_INVALID=-50,RPM_TOC_CHANGED=-51,RPM_TOC_IO=-52,
    RPM_TOC_STALE=-53,RPM_TOC_LAYOUT=-54
};
struct rpm_glink_toc_read_ops {
    uint64_t (*generation)(void *context);
    int (*read32)(void *context,uint32_t offset,uint32_t *value);
    int (*barrier)(void *context);
};
struct rpm_glink_toc_snapshot {
    uint64_t generation;
    uint8_t raw[256];
    struct rpm_glink_layout layout;
};
/*
 * 从提供者已建立的MSGRAM映射末256字节只读捕获目录；不建立映射、不读写FIFO索引。
 * 映射实际长度由调用方明确传入，至少256且8字节对齐；read32恰好32位相对偏移访问。
 * 连续两次各64次read32，前后执行提供者屏障及代次检查，逐字节一致后调用真实目录解析器。
 * 仅完全成功时发布snapshot；错误不改输出，不轮询或重试，不写硬件、不发通知。
 * 两次不同返回CHANGED，目录格式/布局错误返回LAYOUT；IO和代次变化单独报告。
 * generation必须非零、不复用，表示提供者可靠维护的生命周期，不是线上目录字段。
 * 提供者全程独占与生命周期管理、隔离远端重启/目录重写、保证真实Device映射、
 * 屏障/缓存和回调有界。双读一致不能排除ABA或并发写后的混合快照，不能替代互斥。
 * 返回0仅表示捕获字节一致且参考布局解析通过，不证明本机协议/固件兼容或FIFO可用。
 * 不捕获当前head/tail、不确认索引所有权；不得直接将本结果当传输session初始化完成。
 * 所有对象互不重叠；板级必须按实际绑定确认MSGRAM基址/长度，不由库猜测物理地址。
 */
int rpm_glink_capture_toc(void *context,const struct rpm_glink_toc_read_ops *ops,
    uint64_t generation,uint32_t msgram_bytes,struct rpm_glink_toc_snapshot *snapshot);
#ifdef __cplusplus
}
#endif
#endif
