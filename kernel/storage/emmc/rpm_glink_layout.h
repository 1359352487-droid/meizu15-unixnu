/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_RPM_GLINK_LAYOUT_H
#define MEIZU_RPM_GLINK_LAYOUT_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum rpm_glink_result { RPM_GLINK_OK=0, RPM_GLINK_INVALID=-1,
    RPM_GLINK_LAYOUT=-2, RPM_GLINK_BUSY=-3 };
struct rpm_glink_fifo_layout {
    uint32_t descriptor_offset;
    uint32_t data_offset;
    uint32_t data_bytes;
};
struct rpm_glink_layout {
    struct rpm_glink_fifo_layout tx,rx;
    uint32_t message_ram_bytes;
    uint32_t toc_offset;
};
struct rpm_glink_ring_plan {
    uint32_t first_offset,first_bytes;
    uint32_t second_offset,second_bytes;
    uint32_t next_index;
};
/*
 * 解析调用方稳定复制出的MSGRAM末尾256字节grt0目录，无MMIO/索引写入。
 * 采用旧绑定参考的TOC语义：条目offset指向8字节read/write索引，size仅指后续FIFO数据。
 * 仅接受2至20条目录且ap2r/r2ap各一份；已知FIFO需8字节对齐、至少32字节，
 * descriptor+data必须完整位于TOC之前，两个已知区间不可重叠。不猜测其他条目用途。
 * 输出仅完整成功时发布，所有地址均为MSGRAM内偏移，不接受绝对物理指针。
 * 参考布局不等于本机固件已确认，提供者须只读捕获真实TOC并核对后才能连接通道。
 */
int rpm_glink_parse_toc(const uint8_t *toc,size_t toc_bytes,
    uint32_t message_ram_bytes,struct rpm_glink_layout *output);
/*
 * 使用调用方已按正确内存顺序读取的read/write索引，纯计算环形空间和最多两段访问计划。
 * 数据与索引按8字节对齐，length>=32且为8的倍数，禁止索引越界。
 * TX为普通GLINK命令保留16字节（8字节满空区分+8字节READ_NOTIF保留）；
 * 此API不用于READ_NOTIF保留命令，不能将任意RPM负载直接当GLINK帧写入。
 * count必须非零且8字节对齐，空间不足返回BUSY，拒绝时输出保持。
 * 计划不拷贝数据、不更新head/tail、不发中断，也不证明快照仍然有效；
 * 提供者负责独占、本地索引所有权、远端并发、屏障/缓存、提交和通道握手。
 */
int rpm_glink_plan_tx(uint32_t length,uint32_t read_index,uint32_t write_index,
    uint32_t count,struct rpm_glink_ring_plan *output);
int rpm_glink_plan_rx(uint32_t length,uint32_t read_index,uint32_t write_index,
    uint32_t count,struct rpm_glink_ring_plan *output);
#ifdef __cplusplus
}
#endif
#endif
