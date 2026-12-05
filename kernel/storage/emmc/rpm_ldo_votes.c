/* SPDX-License-Identifier: MIT */
#include "rpm_ldo_votes.h"
static int merge(struct rpm_ldo_set_vote *a,const struct rpm_ldo_vote *v)
{
    if(a->milliamps>8191-v->milliamps)return RPM_LDO_RANGE;
    a->milliamps+=v->milliamps;
    if(v->enable>a->enable)a->enable=v->enable;
    if(v->microvolts>a->microvolts)a->microvolts=v->microvolts;
    if(v->mode>a->mode)a->mode=v->mode;
    return 0;
}
int rpm_ldo_aggregate_votes(const struct rpm_ldo_limits *limits,
    const struct rpm_ldo_vote *votes,size_t count,struct rpm_ldo_aggregate *output)
{
    if(!limits || !votes || !output || !count || count>16 || limits->always_on>1 ||
       !limits->min_microvolts || limits->min_microvolts>limits->max_microvolts ||
       limits->max_microvolts>0x7ffffff)return RPM_LDO_INVALID;
    struct rpm_ldo_aggregate result={0};
    for(size_t i=0;i<count;++i) {
        const struct rpm_ldo_vote *v=&votes[i];
        if(!v->owner || !v->sets || v->sets>3)return RPM_LDO_INVALID;
        for(size_t j=0;j<i;++j)
            if(votes[j].owner==v->owner && (votes[j].sets&v->sets))return RPM_LDO_INVALID;
        if(v->enable>1 || v->mode>1 || v->milliamps>8191 ||
           (v->microvolts && (v->microvolts<limits->min_microvolts ||
                             v->microvolts>limits->max_microvolts)))return RPM_LDO_RANGE;
        if(v->sets&RPM_LDO_ACTIVE) {
            if(merge(&result.active,v))return RPM_LDO_RANGE;
            result.active_present=1;
        }
        if(v->sets&RPM_LDO_SLEEP) {
            if(merge(&result.sleep,v))return RPM_LDO_RANGE;
            result.sleep_present=1;
        }
    }
    result.effective_sleep=result.sleep_present?result.sleep:result.active;
    if(limits->always_on && (!result.active_present || !result.active.enable ||
                            !result.effective_sleep.enable))return RPM_LDO_POLICY;
    *output=result;return 0;
}
int rpm_ldo_make_kvps(const struct rpm_ldo_set_vote *vote,struct rpm_u32_kvp *pairs,size_t capacity)
{
    if(!vote || !pairs || capacity<4)return RPM_LDO_INVALID;
    if(vote->enable>1 || vote->mode>1 || vote->milliamps>8191 || vote->microvolts>0x7ffffff)
        return RPM_LDO_RANGE;
    struct rpm_u32_kvp result[4]={
        {UINT32_C(0x6e657773),vote->enable},{UINT32_C(0x00007675),vote->microvolts},
        {UINT32_C(0x0000616d),vote->milliamps},{UINT32_C(0x646d736c),vote->mode}
    };
    for(unsigned i=0;i<4;++i)pairs[i]=result[i];
    return 0;
}
