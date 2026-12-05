/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_RPM_LDO_APPLY_H
#define MEIZU_RPM_LDO_APPLY_H
#include "rpm_ldo_votes.h"
#include "rpm_exchange.h"
#ifdef __cplusplus
extern "C" {
#endif
enum rpm_ldo_apply_result {
    RPM_LDO_APPLY_INVALID=-70,RPM_LDO_APPLY_STOPPED=-71,RPM_LDO_APPLY_STALE=-72
};
struct rpm_ldo_ack_state {
    uint64_t generation;
    uint32_t resource_type,resource_id;
    struct rpm_ldo_limits limits;
    struct rpm_ldo_set_vote active,sleep;
    uint8_t sleep_sent,active_confirmed,sleep_confirmed,stopped;
};
struct rpm_ldo_apply_report {
    uint8_t attempted_sets,acknowledged_sets,uncertain_sets,complete;
    int error;
    struct rpm_exchange_report last_exchange;
};
/*
 * initial必须是调用方已取得实际确认的本地master完整投票基线，不从零值猜测硬件状态。
 * 必须已独占资源/通道、确认本机V0协议、获取可靠代次并隔离旧生命周期。
 * baseline.sleep_present说明是否已建立显式sleep投票；没有时sleep继承active。
 * active必须存在，baseline字段必须与limits和继承关系一致。
 * 仅为ldoa/ldob旧式LDO资源，id1至4095。init不访问硬件，不能用于清除不确定状态；
 * 重新init前须由提供者独立恢复/确认实际投票，RPM消息ID会话绝不能重置复用。
 */
int rpm_ldo_ack_init(struct rpm_ldo_ack_state *state,uint64_t generation,
    uint32_t resource_type,uint32_t resource_id,const struct rpm_ldo_limits *limits,
    const struct rpm_ldo_aggregate *baseline);
/*
 * 聚合调用方提供的完整有效投票快照，按active后sleep顺序使用真实V0等待器逐组发送。
 * 本API执行期间调用方独占state/session/通道/投票；所有对象互不重叠，回调有界。
 * 提供者决定该顺序和完整KVP写入适合当前板级时序；接口不完成跨电源轨上电/掉电排序。
 * 只在本组匹配ACK后更新本组确认值。active成功、sleep失败时保留active成功证据，
 * 整体complete仍为0。不回滚、不自动重发，不把编码或发送成功当ACK。
 * 匹配NACK也可能有部分作用，超时/IO/错误应答同样不确定：有send_attempted时
 * 仅使本组失去确认并记录uncertain；任意有效调用失败均停止状态，禁止盲目再次apply。
 * generation变化使两组确认失效；快照保留仅供历史审计，不能继续当当前值。
 * 已有显式sleep后不能靠省略投票恢复继承；此时明确发送目标active值到sleep。
 * 完全相同且已确认的组跳过发送；从未有sleep且目标无sleep时不制造显式sleep。
 * timeout是两组共用的墙钟预算1至5000000us，支持计数器回绕，poll<=timeout；
 * 不保证单个提供者回调可被中断。所有参数先核验，无效输入保持state/session/report零回调。
 * complete=1只表示本地投票ACK及所需组一致，不证明实际电压稳定、其他master或介质可读。
 * 不维护原始消费者注册/删除、system_load、模式阈值或XNU锁，不用于共享并发请求。
 */
int rpm_ldo_apply_votes(struct rpm_ldo_ack_state *state,struct rpm_exchange_session *session,
    void *context,const struct rpm_exchange_ops *ops,const struct rpm_ldo_vote *votes,size_t count,
    uint32_t timeout_us,uint32_t poll_us,struct rpm_ldo_apply_report *report);
#ifdef __cplusplus
}
#endif
#endif
