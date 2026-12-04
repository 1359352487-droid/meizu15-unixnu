/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_EMMC_GPT_H
#define MEIZU_EMMC_GPT_H
#include "emmc_pio.h"
#ifdef __cplusplus
extern "C" {
#endif
enum emmc_gpt_result {
    EMMC_GPT_FORMAT = -8,
    EMMC_GPT_UNSUPPORTED = -9,
    EMMC_GPT_NOT_FOUND = -10
};
struct emmc_gpt_partition {
    uint8_t disk_guid[16];
    uint8_t type_guid[16];
    uint8_t unique_guid[16];
    uint64_t first_lba;
    uint64_t last_lba;
    uint64_t attributes;
    uint32_t index;
    uint16_t name[36];
};
/*
 * 在已枚举、独占的512字节用户区总线上读取1起始分区编号。
 * 通过真实PIO的CMD17读取，严格要求保护MBR、主备GPT头与两份数组均有效。
 * 支持GPT 1.0、128*2^n字节条目（最大4096）、最多4096条和最大1MiB数组。
 * 验证头和数组CRC、介质/元数据边界、主备元数据一致及目标与其他条目的
 * 范围/唯一GUID冲突。不是所有非目标条目之间的全盘冲突检查器。
 * 不回退到单份表、不修复表、不选择根卷、不挂载文件系统或注册XNU设备。
 * GUID保持GPT盘上字节顺序，名称为未做Unicode正规化的UTF-16代码单元。
 * 只有完整成功才提交output；空槽返回NOT_FOUND，传输错误原样返回。
 * 调用方负责串行化、介质/容量有效性、供电时钟及PIO错误后的恢复。
 */
int emmc_gpt_read_verified_partition(struct emmc_pio_host *host,
                                      uint32_t index,
                                      struct emmc_gpt_partition *output);
#ifdef __cplusplus
}
#endif
#endif
