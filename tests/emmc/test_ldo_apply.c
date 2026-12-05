#include "rpm_ldo_apply.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
struct peer {
    uint64_t generation,time;unsigned sends,receives,callbacks,fail_send,nack_set;
    unsigned empty_set,change_after_set,spend_us;
    uint32_t id,set,voltage[2];
};
static uint32_t get32(const uint8_t *p)
{return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static void put32(uint8_t *p,uint32_t value)
{for(unsigned i=0;i<4;++i)p[i]=(uint8_t)(value>>(i*8));}
static uint64_t generation(void *context)
{struct peer *p=context;++p->callbacks;return p->generation;}
static uint64_t now(void *context)
{struct peer *p=context;++p->callbacks;return p->time;}
static void delay(void *context,uint32_t duration)
{struct peer *p=context;++p->callbacks;p->time+=duration;}
static int send(void *context,const uint8_t *frame,size_t bytes)
{
    struct peer *p=context;++p->callbacks;++p->sends;
    assert(bytes==76 && !memcmp(frame,"req\0",4) && get32(frame+4)==68);
    p->id=get32(frame+8);p->set=get32(frame+12);assert(p->set<2);
    assert(!memcmp(frame+16,"ldob",4) && get32(frame+20)==4 && get32(frame+24)==48);
    const char *keys[]={"swen","uv\0\0","ma\0\0","lsmd"};
    for(unsigned i=0;i<4;++i)assert(!memcmp(frame+28+i*12,keys[i],4) && get32(frame+32+i*12)==4);
    assert(get32(frame+36)==1);p->voltage[p->set]=get32(frame+48);
    p->time+=p->spend_us;
    return p->fail_send==p->sends?-1:0;
}
static int receive(void *context,uint8_t *frame,size_t capacity,size_t *bytes)
{
    struct peer *p=context;++p->callbacks;++p->receives;assert(capacity==256);
    if(p->empty_set==p->set+1)return 0;
    memcpy(frame,"req\0",4);put32(frame+4,12);memcpy(frame+8,"msg#",4);
    put32(frame+12,4);put32(frame+16,p->id);*bytes=20;
    if(p->nack_set==p->set+1){put32(frame+4,24);memcpy(frame+20,"err\0",4);put32(frame+24,1);frame[28]='E';memset(frame+29,0,3);*bytes=32;}
    if(p->change_after_set==p->set+1)++p->generation;
    return 1;
}
static const struct rpm_exchange_ops ops={generation,send,receive,now,delay};
static const struct rpm_ldo_limits limits={1700000,2950000,1};
static struct rpm_ldo_ack_state baseline(unsigned explicit_sleep)
{
    struct rpm_ldo_vote v[2]={{1,1,1,1800000,100,1},{1,2,1,1800000,100,1}};
    struct rpm_ldo_aggregate initial;assert(rpm_ldo_aggregate_votes(&limits,v,explicit_sleep?2:1,&initial)==0);
    struct rpm_ldo_ack_state state;
    assert(rpm_ldo_ack_init(&state,7,0x626f646c,4,&limits,&initial)==0);
    return state;
}
static void reset(struct peer *p){memset(p,0,sizeof(*p));p->generation=7;}
int main(void)
{
    const struct rpm_ldo_vote desired[2]={{1,1,1,2950000,570,1},{1,2,1,1800000,1,0}};
    struct rpm_ldo_apply_report report;struct rpm_exchange_session session=RPM_EXCHANGE_SESSION_INIT;
    struct peer p;reset(&p);struct rpm_ldo_ack_state state=baseline(0);
    assert(rpm_ldo_apply_votes(&state,&session,&p,&ops,desired,2,100,10,&report)==0);
    assert(report.complete && report.attempted_sets==3 && report.acknowledged_sets==3 && !report.uncertain_sets);
    assert(p.sends==2 && session.next_message_id==4 && state.sleep_sent && state.active_confirmed && state.sleep_confirmed);
    assert(state.active.microvolts==2950000 && state.sleep.microvolts==1800000);
    unsigned sends=p.sends;
    assert(rpm_ldo_apply_votes(&state,&session,&p,&ops,desired,2,100,10,&report)==0 && report.complete);
    assert(p.sends==sends && !report.attempted_sets && session.next_message_id==4);
    /* 已建立sleep不能因省略而恢复继承：显式更新sleep为目标active。 */
    assert(rpm_ldo_apply_votes(&state,&session,&p,&ops,desired,1,100,10,&report)==0);
    assert(report.attempted_sets==2 && state.sleep.microvolts==2950000 && state.sleep.milliamps==570);
    /* 从未建立sleep则继续继承，不制造多余请求。 */
    reset(&p);state=baseline(0);session=(struct rpm_exchange_session)RPM_EXCHANGE_SESSION_INIT;
    assert(rpm_ldo_apply_votes(&state,&session,&p,&ops,desired,1,100,10,&report)==0);
    assert(report.attempted_sets==1 && p.sends==1 && !state.sleep_sent && !state.sleep_confirmed);
    for(unsigned variant=0;variant<8;++variant) {
        reset(&p);state=baseline(0);session=(struct rpm_exchange_session)RPM_EXCHANGE_SESSION_INIT;
        if(variant==0)p.nack_set=1;
        if(variant==1)p.nack_set=2;
        if(variant==2)p.fail_send=1;
        if(variant==3)p.fail_send=2;
        if(variant==4)p.empty_set=2;
        if(variant==5)p.change_after_set=1;
        if(variant==6)p.change_after_set=2;
        if(variant==7)p.spend_us=60;
        int error=rpm_ldo_apply_votes(&state,&session,&p,&ops,desired,2,100,10,&report);
        assert(error && state.stopped && !report.complete && report.attempted_sets);
        if(variant==0 || variant==2){assert(!report.acknowledged_sets && report.uncertain_sets==1 && !state.active_confirmed && !state.sleep_sent);}
        if(variant==1 || variant==3 || variant==4 || variant==7) {
            assert(report.acknowledged_sets==1 && report.uncertain_sets==2);
            assert(state.active_confirmed && state.active.microvolts==2950000 && !state.sleep_confirmed && !state.sleep_sent);
        }
        if(variant==5 || variant==6){assert(error==RPM_LDO_APPLY_STALE && !state.active_confirmed && !state.sleep_confirmed);}
        unsigned callbacks=p.callbacks;struct rpm_ldo_apply_report saved=report;
        assert(rpm_ldo_apply_votes(&state,&session,&p,&ops,desired,2,100,10,&report)==RPM_LDO_APPLY_STOPPED);
        assert(p.callbacks==callbacks && !memcmp(&report,&saved,sizeof(report)));
        assert(p.sends<=2 && session.next_message_id==2+p.sends);
    }
    /* 代次在任何发送前已失效：所有确认失效但不消耗ID。 */
    reset(&p);state=baseline(1);session=(struct rpm_exchange_session)RPM_EXCHANGE_SESSION_INIT;p.generation=8;
    assert(rpm_ldo_apply_votes(&state,&session,&p,&ops,desired,2,100,10,&report)==RPM_LDO_APPLY_STALE);
    assert(!p.sends && session.next_message_id==2 && !state.active_confirmed && !state.sleep_confirmed);
    /* ID耗尽保留旧确认值，但停止后续apply，不从头复用ID。 */
    reset(&p);state=baseline(1);session.next_message_id=(uint64_t)UINT32_MAX+1;
    assert(rpm_ldo_apply_votes(&state,&session,&p,&ops,desired,2,100,10,&report)==RPM_EXCHANGE_ID_EXHAUSTED);
    assert(state.stopped && state.active_confirmed && state.sleep_confirmed && !p.sends && !report.uncertain_sets);
    /* 无效策略/输入零回调且全部状态保持。 */
    reset(&p);state=baseline(0);struct rpm_ldo_ack_state saved=state;
    session=(struct rpm_exchange_session)RPM_EXCHANGE_SESSION_INIT;
    memset(&report,0xa7,sizeof(report));struct rpm_ldo_apply_report saved_report=report;
    struct rpm_ldo_vote invalid=desired[0];invalid.enable=0;
    assert(rpm_ldo_apply_votes(&state,&session,&p,&ops,&invalid,1,100,10,&report)==RPM_LDO_APPLY_INVALID);
    assert(!p.callbacks && !memcmp(&state,&saved,sizeof(state)) && !memcmp(&report,&saved_report,sizeof(report)));
    assert(rpm_ldo_apply_votes(&state,&session,&p,&ops,desired,2,0,10,&report)==RPM_LDO_APPLY_INVALID && !p.callbacks);
    /* 回绕时钟仍使用共用预算。 */
    reset(&p);p.time=UINT64_MAX-20;state=baseline(0);session=(struct rpm_exchange_session)RPM_EXCHANGE_SESSION_INIT;p.spend_us=15;
    assert(rpm_ldo_apply_votes(&state,&session,&p,&ops,desired,2,100,10,&report)==0 && report.complete && p.sends==2);
    puts("PASS LDO ACK state: actual V0 exchange, per-set ACK commit, partial/NACK/timeout/generation failure, no replay, sleep fallback, shared budget");
    return 0;
}
