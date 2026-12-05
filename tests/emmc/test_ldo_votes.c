#include "rpm_ldo_votes.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "stock_ldo_vectors.h"
static const struct rpm_ldo_limits limits={1700000,2950000,0};
static void values(const struct rpm_ldo_set_vote *value,const uint32_t *expected)
{
    assert(value->enable==expected[0] && value->microvolts==expected[1]);
    assert(value->milliamps==expected[2] && value->mode==expected[3]);
}
static void error_unchanged(const struct rpm_ldo_vote *votes,size_t count,
    const struct rpm_ldo_limits *policy,int error)
{
    struct rpm_ldo_aggregate output,saved;memset(&output,0xa7,sizeof(output));saved=output;
    assert(rpm_ldo_aggregate_votes(policy,votes,count,&output)==error);
    assert(!memcmp(&output,&saved,sizeof(output)));
}
int main(void)
{
    for(size_t index=0;index<sizeof(golden_cases)/sizeof(golden_cases[0]);++index) {
        const struct golden_vote_case *test=&golden_cases[index];struct rpm_ldo_aggregate result;
        assert(rpm_ldo_aggregate_votes(&limits,test->votes,test->count,&result)==0);
        values(&result.active,test->active);values(&result.sleep,test->sleep);
        assert(result.active_present==test->active_present && result.sleep_present==test->sleep_present);
        values(&result.effective_sleep,test->sleep_present?test->sleep:test->active);
        /* 实际聚合值接入真实消息编码，独立检查V0资源、set和每个KVP字节。 */
        for(unsigned set=0;set<2;++set) {
            struct rpm_u32_kvp pairs[4];const struct rpm_ldo_set_vote *vote=set?&result.sleep:&result.active;
            assert(rpm_ldo_make_kvps(vote,pairs,4)==0);
            uint8_t frame[100];size_t count=999;
            assert(rpm_message_encode_u32(RPM_MESSAGE_V0,22,set,0x626f646c,4,pairs,4,frame,sizeof(frame),&count)==0);
            assert(count==76 && !memcmp(frame,"req\0",4) && frame[4]==68 && frame[8]==22);
            assert(frame[12]==set && !memcmp(frame+16,"ldob",4) && frame[20]==4 && frame[24]==48);
            const char *keys[]={"swen","uv\0\0","ma\0\0","lsmd"};
            const uint32_t *expected=set?test->sleep:test->active;
            for(unsigned i=0;i<4;++i) {
                const uint8_t *kvp=frame+28+i*12;
                assert(!memcmp(kvp,keys[i],4) && kvp[4]==4 && !kvp[5] && !kvp[6] && !kvp[7]);
                for(unsigned j=0;j<4;++j)assert(kvp[8+j]==(uint8_t)(expected[i]>>(8*j)));
            }
        }
    }
    struct rpm_ldo_vote votes[2]={{1,1,1,1800000,570,1},{1,2,1,1800000,0,0}};
    struct rpm_ldo_aggregate result;struct rpm_ldo_limits io={1750000,1900000,1};
    /* 同owner两集合不同投票合法；sleep不继承已明确给出的0mA/0模式。 */
    assert(rpm_ldo_aggregate_votes(&io,votes,2,&result)==0 && result.sleep_present);
    assert(result.active.milliamps==570 && result.effective_sleep.milliamps==0 && result.effective_sleep.mode==0);
    assert(rpm_ldo_aggregate_votes(&io,votes,1,&result)==0 && !result.sleep_present);
    assert(result.effective_sleep.enable && result.effective_sleep.milliamps==570);
    votes[1].enable=0;error_unchanged(votes,2,&io,RPM_LDO_POLICY);votes[1].enable=1;
    votes[0].enable=0;error_unchanged(votes,2,&io,RPM_LDO_POLICY);votes[0].enable=1;
    votes[1].sets=1;error_unchanged(votes,2,&limits,RPM_LDO_INVALID);votes[1].sets=2;
    votes[1].owner=0;error_unchanged(votes,2,&limits,RPM_LDO_INVALID);votes[1].owner=2;
    votes[0].milliamps=8191;votes[1].sets=3;votes[1].milliamps=1;
    error_unchanged(votes,2,&limits,RPM_LDO_RANGE);
    votes[1].milliamps=0;assert(rpm_ldo_aggregate_votes(&limits,votes,2,&result)==0 && result.active.milliamps==8191);
    votes[0].milliamps=UINT32_MAX;error_unchanged(votes,2,&limits,RPM_LDO_RANGE);votes[0].milliamps=1;
    votes[0].mode=4;error_unchanged(votes,2,&limits,RPM_LDO_RANGE);votes[0].mode=1;
    votes[0].microvolts=3000000;error_unchanged(votes,2,&limits,RPM_LDO_RANGE);
    votes[0].microvolts=1699999;error_unchanged(votes,2,&limits,RPM_LDO_RANGE);
    votes[0].microvolts=0;assert(rpm_ldo_aggregate_votes(&limits,votes,2,&result)==0);
    votes[0].sets=0;error_unchanged(votes,2,&limits,RPM_LDO_INVALID);votes[0].sets=4;
    error_unchanged(votes,2,&limits,RPM_LDO_INVALID);votes[0].sets=1;
    error_unchanged(votes,0,&limits,RPM_LDO_INVALID);
    error_unchanged(votes,17,&limits,RPM_LDO_INVALID);
    struct rpm_ldo_limits bad=limits;bad.min_microvolts=bad.max_microvolts+1;
    error_unchanged(votes,2,&bad,RPM_LDO_INVALID);
    /* 不在此层猜测disabled投票的缓存；有效线上电压和电流仍参与原厂聚合。 */
    votes[0].enable=0;votes[0].microvolts=2950000;votes[0].milliamps=570;
    assert(rpm_ldo_aggregate_votes(&limits,votes,2,&result)==0);
    assert(result.active.microvolts==2950000 && result.active.milliamps==570);
    struct rpm_u32_kvp pairs[4],saved[4];memset(pairs,0xa7,sizeof(pairs));memcpy(saved,pairs,sizeof(pairs));
    assert(rpm_ldo_make_kvps(&result.active,pairs,3)==RPM_LDO_INVALID && !memcmp(pairs,saved,sizeof(pairs)));
    result.active.mode=7;assert(rpm_ldo_make_kvps(&result.active,pairs,4)==RPM_LDO_RANGE && !memcmp(pairs,saved,sizeof(pairs)));
    puts("PASS LDO wire votes: 320 actual stock-machine-code golden cases, real V0 KVP integration, sets/always-on/overflow/atomic errors");
    return 0;
}
