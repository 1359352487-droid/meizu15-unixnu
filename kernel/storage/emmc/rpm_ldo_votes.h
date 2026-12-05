/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_RPM_LDO_VOTES_H
#define MEIZU_RPM_LDO_VOTES_H
#include "rpm_message_codec.h"
#ifdef __cplusplus
extern "C" {
#endif
enum rpm_ldo_result { RPM_LDO_INVALID=-60,RPM_LDO_RANGE=-61,RPM_LDO_POLICY=-62 };
enum rpm_ldo_set_mask { RPM_LDO_ACTIVE=1,RPM_LDO_SLEEP=2 };
struct rpm_ldo_limits { uint32_t min_microvolts,max_microvolts;uint8_t always_on; };
/* 已由提供者按实际生命周期转换完成的有效线上投票，不是原始set_voltage或load调用。 */
struct rpm_ldo_vote {
    uint64_t owner;
    uint32_t sets,enable,microvolts,milliamps,mode;
};
struct rpm_ldo_set_vote { uint32_t enable,microvolts,milliamps,mode; };
struct rpm_ldo_aggregate {
    struct rpm_ldo_set_vote active,sleep,effective_sleep;
    uint8_t active_present,sleep_present;
};
/*
 * 聚合同一LDO资源的1至16个独立owner有效投票，按原厂聚合函数：
 * enable/uv/lsmd取最大，ma求和。输入ma单位明确为毫安，mode为本机旧式0/1。
 * 不把原始uA载荷直接当ma，不替提供者处理system_load、禁用缓存、模式阈值或共享master。
 * 每个owner非零，sets是1/2/3位掩码；同owner在同一个set只能出现一次。
 * 同owner可用两条不相交的sets输入表达active/sleep差异，不能重复计入同一集合。
 * uv=0表示该有效投票不请求电压，非零必须位于limits内；原投票enable=0时仍聚合其
 * 其他有效字段，是否清零由真实提供者政策决定，不猜测禁用后的缓存语义。
 * 总电流超过原厂参数上限8191mA明确拒绝，不环绕或静默截断。
 * active/sleep分别计算；没有显式sleep投票时effective_sleep继承active，
 * sleep_present仍为0，不能据effective_sleep自动向RPM发送sleep请求。
 * always_on要求active及有效sleep均enable1，拒绝去电计划；它是调用方静态板级政策，
 * 不证明电压实际存在或其他master投票已知。limits必须来自实际板型且全程稳定。
 * 错误保持输出；所有对象互不重叠。不分配消息ID、不发送任何请求或访问寄存器。
 */
int rpm_ldo_aggregate_votes(const struct rpm_ldo_limits *limits,
    const struct rpm_ldo_vote *votes,size_t count,struct rpm_ldo_aggregate *output);
/*
 * 将一组已确认有效线上值转换为swen/uv/ma/lsmd四个32位KVP。
 * set仍由调用方按active0或sleep1分别处理，不能传位掩码3到RPM消息层。
 * 本接口不做改变检测，不决定发送时机、ACK、sleep继承或失败恢复。
 */
int rpm_ldo_make_kvps(const struct rpm_ldo_set_vote *vote,struct rpm_u32_kvp *pairs,size_t capacity);
#ifdef __cplusplus
}
#endif
#endif
