#include "rpm_exchange.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
struct model {
    uint64_t time,generation;
    unsigned sends,receives,delays,generations;
    uint32_t message_id;
    unsigned format,empty,stale,nack,malformed,freeze,send_error,read_error;
    unsigned change_at_receive,change_after_send,slow_send,slow_read,bad_length;
    uint64_t receive_generation;
};
static void put32(uint8_t *p,uint32_t v){for(unsigned i=0;i<4;++i)p[i]=(uint8_t)(v>>(8*i));}
static uint32_t get32(const uint8_t *p){return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static uint64_t generation(void *context)
{struct model *m=context;++m->generations;return m->generation;}
static int send_frame(void *context,const uint8_t *frame,size_t bytes)
{
    struct model *m=context;++m->sends;
    assert(bytes==(m->format?28:40));m->message_id=get32(frame+(m->format?4:8));assert(m->message_id>=2);
    /* 独立读取真实编码请求的资源和KVP，不能只模拟返回成功。 */
    unsigned offset=m->format?16:28;
    assert(get32(frame+(m->format?8:16))==0x626f646c);
    if(m->format)assert(get32(frame+12)==0x4000c);
    else assert(get32(frame+20)==4 && get32(frame+24)==12);
    assert(!memcmp(frame+offset,"swen",4) && get32(frame+offset+4)==4 && get32(frame+offset+8)==1);
    m->time+=m->slow_send;
    if(m->change_after_send)++m->generation;
    return m->send_error?-1:0;
}
static int receive_frame(void *context,uint8_t *frame,size_t capacity,size_t *bytes)
{
    struct model *m=context;++m->receives;assert(capacity==256 && *bytes==0);
    if(m->change_at_receive) m->generation=m->receive_generation;
    m->time+=m->slow_read;
    if(m->read_error)return -1;
    if(m->bad_length){*bytes=257;return 1;}
    if(m->empty)return 0;
    uint32_t id=m->stale?m->message_id-1:m->message_id;
    if(m->stale)--m->stale;
    if(m->format){
        put32(frame,m->nack?0x01040008:0x01030004);put32(frame+4,id);
        if(m->nack)put32(frame+8,0);
        *bytes=m->nack?12:8;
    }else{
        memcpy(frame,"req\0",4);put32(frame+4,m->nack?24:12);
        memcpy(frame+8,"msg#",4);put32(frame+12,4);put32(frame+16,id);*bytes=20;
        if(m->nack){memcpy(frame+20,"err\0",4);put32(frame+24,1);frame[28]='E';memset(frame+29,0,3);*bytes=32;}
    }
    if(m->malformed)frame[0]^=0xff;
    return 1;
}
static uint64_t now(void *context){return ((struct model *)context)->time;}
static void delay(void *context,uint32_t duration)
{struct model *m=context;assert(duration && duration<=10);++m->delays;if(!m->freeze)m->time+=duration;}
static const struct rpm_exchange_ops ops={generation,send_frame,receive_frame,now,delay};
static const struct rpm_u32_kvp pair={0x6e657773,1};
static int exchange(struct rpm_exchange_session *session,struct model *m,struct rpm_message_reply *reply,struct rpm_exchange_report *report)
{return rpm_exchange_u32(session,m,&ops,(enum rpm_message_format)m->format,0,0x626f646c,4,&pair,1,100,10,reply,report);}
static void reset(struct model *m,unsigned format)
{memset(m,0,sizeof(*m));m->generation=7;m->format=format;}
int main(void)
{
    for(unsigned format=0;format<2;++format){
        struct rpm_exchange_session session=RPM_EXCHANGE_SESSION_INIT;
        struct model m;struct rpm_message_reply reply,saved;struct rpm_exchange_report report;
        reset(&m,format);assert(exchange(&session,&m,&reply,&report)==0);
        assert(reply.kind==RPM_REPLY_ACK && report.message_id==2 && session.next_message_id==3 && m.sends==1);
        reset(&m,format);m.stale=3;
        assert(exchange(&session,&m,&reply,&report)==0 && report.unmatched_frames==3 && report.receive_calls==4);
        reset(&m,format);m.nack=1;
        assert(exchange(&session,&m,&reply,&report)==RPM_EXCHANGE_REMOTE_ERROR && reply.kind==RPM_REPLY_REMOTE_ERROR && report.matching_reply_received);
        assert(session.next_message_id==5);
        /* 超时、发送不确定、晚到应答、代次变化、畸形帧都不覆盖reply。 */
        for(unsigned variant=0;variant<12;++variant){
            reset(&m,format);memset(&reply,0xa7,sizeof(reply));memcpy(&saved,&reply,sizeof(reply));
            uint64_t previous=session.next_message_id;int expected=RPM_EXCHANGE_TIMEOUT;
            switch(variant){
            case 0:m.empty=1;break;case 1:m.empty=1;m.freeze=1;break;
            case 2:m.send_error=1;expected=RPM_EXCHANGE_TRANSPORT;break;
            case 3:m.read_error=1;expected=RPM_EXCHANGE_TRANSPORT;break;
            case 4:m.slow_send=100;break;case 5:m.slow_read=100;break;
            case 6:m.change_after_send=1;expected=RPM_EXCHANGE_RECONNECTED;break;
            case 7:m.change_at_receive=1;m.receive_generation=8;expected=RPM_EXCHANGE_RECONNECTED;break;
            case 8:m.change_at_receive=1;m.receive_generation=0;expected=RPM_EXCHANGE_RECONNECTED;break;
            case 9:m.malformed=1;expected=RPM_EXCHANGE_BAD_REPLY;break;
            case 10:m.bad_length=1;expected=RPM_EXCHANGE_BAD_REPLY;break;
            default:m.stale=1000;break;
            }
            assert(exchange(&session,&m,&reply,&report)==expected);
            assert(!memcmp(&reply,&saved,sizeof(reply)) && !report.matching_reply_received);
            assert(report.send_attempted && session.next_message_id==previous+1 && report.message_id==previous);
            assert(m.sends==1 && m.receives<=12 && m.delays<=12);
        }
        /* 回绕不造成永久等待；重连后同session继续新ID，不回收超时ID。 */
        reset(&m,format);m.time=UINT64_MAX-50;m.empty=1;
        assert(exchange(&session,&m,&reply,&report)==RPM_EXCHANGE_TIMEOUT);
        uint32_t timed_out=report.message_id;reset(&m,format);m.generation=99;m.stale=1;
        assert(exchange(&session,&m,&reply,&report)==0);
        assert(report.message_id==timed_out+1 && report.generation==99 && report.unmatched_frames==1);
        reset(&m,format);session.next_message_id=UINT32_MAX;
        assert(exchange(&session,&m,&reply,&report)==0 && reply.message_id==UINT32_MAX);
        reset(&m,format);assert(exchange(&session,&m,&reply,&report)==RPM_EXCHANGE_ID_EXHAUSTED && !m.generations && !m.sends);
        /* 没有可用代次时不发送、不消耗ID。 */
        session.next_message_id=2;reset(&m,format);m.generation=0;
        assert(exchange(&session,&m,&reply,&report)==RPM_EXCHANGE_TRANSPORT && session.next_message_id==2 && !m.sends);
    }
    for(unsigned variant=0;variant<13;++variant){
        struct rpm_exchange_session session=RPM_EXCHANGE_SESSION_INIT,before=session,*pointer=&session;
        struct model m;reset(&m,1);struct rpm_exchange_ops broken=ops;const struct rpm_exchange_ops *callbacks=&broken;
        struct rpm_message_reply reply,saved;struct rpm_exchange_report report,saved_report;
        memset(&reply,0xa7,sizeof(reply));memcpy(&saved,&reply,sizeof(reply));memset(&report,0xb9,sizeof(report));memcpy(&saved_report,&report,sizeof(report));
        uint32_t timeout=100,poll=10,set=0;const struct rpm_u32_kvp *pairs=&pair;
        switch(variant){case 0:pointer=NULL;break;case 1:callbacks=NULL;break;case 2:broken.generation=NULL;break;
        case 3:broken.send=NULL;break;case 4:broken.receive=NULL;break;case 5:broken.now_us=NULL;break;case 6:broken.delay_us=NULL;break;
        case 7:timeout=0;break;case 8:timeout=5000001;break;case 9:poll=0;break;case 10:poll=101;break;case 11:set=3;break;default:pairs=NULL;break;}
        assert(rpm_exchange_u32(pointer,&m,callbacks,RPM_MESSAGE_V1,set,0x626f646c,4,pairs,1,timeout,poll,&reply,&report)==RPM_EXCHANGE_INVALID);
        assert(!memcmp(&session,&before,sizeof(session)) && !memcmp(&reply,&saved,sizeof(reply)) && !memcmp(&report,&saved_report,sizeof(report)));
        assert(!m.generations && !m.sends && !m.receives);
    }
    puts("PASS RPM exchange: real codec request/reply, unique IDs consumed on uncertain send, stale replies isolated, NACK never success, bounded timeout/frozen/wrap, late ACK and reconnection rejected, reply atomic, no hardware transport");
}
