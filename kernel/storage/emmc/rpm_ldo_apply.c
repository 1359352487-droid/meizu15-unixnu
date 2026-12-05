/* SPDX-License-Identifier: MIT */
#include "rpm_ldo_apply.h"
static int same(const struct rpm_ldo_set_vote *a,const struct rpm_ldo_set_vote *b)
{
    return a->enable==b->enable && a->microvolts==b->microvolts &&
        a->milliamps==b->milliamps && a->mode==b->mode;
}
int rpm_ldo_ack_init(struct rpm_ldo_ack_state *s,uint64_t generation,
    uint32_t resource_type,uint32_t resource_id,const struct rpm_ldo_limits *limits,
    const struct rpm_ldo_aggregate *baseline)
{
    if(!s || !generation || !limits || !baseline || !baseline->active_present ||
       baseline->active_present>1 || baseline->sleep_present>1 ||
       (resource_type!=UINT32_C(0x616f646c) && resource_type!=UINT32_C(0x626f646c)) ||
       !resource_id || resource_id>4095)return RPM_LDO_APPLY_INVALID;
    struct rpm_ldo_vote inputs[2]={
        {1,1,baseline->active.enable,baseline->active.microvolts,baseline->active.milliamps,baseline->active.mode},
        {1,2,baseline->sleep.enable,baseline->sleep.microvolts,baseline->sleep.milliamps,baseline->sleep.mode}
    };
    struct rpm_ldo_aggregate canonical;
    if(rpm_ldo_aggregate_votes(limits,inputs,baseline->sleep_present?2:1,&canonical) ||
       !same(&canonical.active,&baseline->active) || !same(&canonical.sleep,&baseline->sleep) ||
       !same(&canonical.effective_sleep,&baseline->effective_sleep))return RPM_LDO_APPLY_INVALID;
    struct rpm_ldo_ack_state result={0};result.generation=generation;
    result.resource_type=resource_type;result.resource_id=resource_id;result.limits=*limits;
    result.active=baseline->active;result.sleep=baseline->sleep;
    result.sleep_sent=baseline->sleep_present;result.active_confirmed=1;
    result.sleep_confirmed=baseline->sleep_present;*s=result;return 0;
}
static int finish_error(struct rpm_ldo_ack_state *s,struct rpm_ldo_apply_report *r,int error)
{s->stopped=1;r->error=error;return error;}
static int live(struct rpm_ldo_ack_state *s,void *context,const struct rpm_exchange_ops *ops)
{
    if(ops->generation(context)!=s->generation){s->active_confirmed=0;s->sleep_confirmed=0;return RPM_LDO_APPLY_STALE;}
    return 0;
}
int rpm_ldo_apply_votes(struct rpm_ldo_ack_state *s,struct rpm_exchange_session *session,
    void *context,const struct rpm_exchange_ops *ops,const struct rpm_ldo_vote *votes,size_t count,
    uint32_t timeout_us,uint32_t poll_us,struct rpm_ldo_apply_report *report)
{
    if(!s || !s->generation || !session || session->next_message_id<2 || !ops ||
       !ops->generation || !ops->send || !ops->receive || !ops->now_us || !ops->delay_us ||
       !report || !timeout_us || timeout_us>5000000 || !poll_us || poll_us>timeout_us)
        return RPM_LDO_APPLY_INVALID;
    struct rpm_ldo_aggregate target;
    if(rpm_ldo_aggregate_votes(&s->limits,votes,count,&target) || !target.active_present)
        return RPM_LDO_APPLY_INVALID;
    if(s->stopped)return RPM_LDO_APPLY_STOPPED;
    struct rpm_ldo_apply_report initial={0};*report=initial;
    uint64_t started=ops->now_us(context);
    int error=live(s,context,ops);if(error)return finish_error(s,report,error);
    for(unsigned set=0;set<2;++set) {
        if(set && !s->sleep_sent && !target.sleep_present)continue;
        struct rpm_ldo_set_vote desired=set?target.effective_sleep:target.active;
        struct rpm_ldo_set_vote *current=set?&s->sleep:&s->active;
        uint8_t *confirmed=set?&s->sleep_confirmed:&s->active_confirmed;
        if(*confirmed && same(current,&desired))continue;
        uint64_t elapsed=ops->now_us(context)-started;
        if(elapsed>=timeout_us)return finish_error(s,report,RPM_EXCHANGE_TIMEOUT);
        uint32_t remaining=timeout_us-(uint32_t)elapsed;
        error=live(s,context,ops);if(error)return finish_error(s,report,error);
        struct rpm_u32_kvp pairs[4];
        if(rpm_ldo_make_kvps(&desired,pairs,4))return finish_error(s,report,RPM_LDO_APPLY_INVALID);
        struct rpm_message_reply reply;struct rpm_exchange_report exchanged={0};
        error=rpm_exchange_u32(session,context,ops,RPM_MESSAGE_V0,set,s->resource_type,s->resource_id,
            pairs,4,remaining,poll_us<remaining?poll_us:remaining,&reply,&exchanged);
        report->last_exchange=exchanged;
        if(exchanged.send_attempted)report->attempted_sets|=(uint8_t)(1u<<set);
        if(error && exchanged.send_attempted){*confirmed=0;report->uncertain_sets|=(uint8_t)(1u<<set);}
        int generation_error=live(s,context,ops);
        if(generation_error)return finish_error(s,report,generation_error);
        if(error)return finish_error(s,report,error);
        if(ops->now_us(context)-started>=timeout_us) {
            *confirmed=0;report->uncertain_sets|=(uint8_t)(1u<<set);
            return finish_error(s,report,RPM_EXCHANGE_TIMEOUT);
        }
        *current=desired;*confirmed=1;if(set)s->sleep_sent=1;
        report->acknowledged_sets|=(uint8_t)(1u<<set);
    }
    error=live(s,context,ops);if(error)return finish_error(s,report,error);
    if(ops->now_us(context)-started>=timeout_us)return finish_error(s,report,RPM_EXCHANGE_TIMEOUT);
    report->complete=1;return 0;
}
