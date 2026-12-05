#include "rpm_glink_fifo_tx.h"
#include "rpm_glink_channel.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
struct model {
    uint8_t ram[1024];uint64_t generation;
    unsigned calls,reads,writes,barriers,notifications,data_writes;
    unsigned fail_call,change_call,drop_head;
    uint32_t original_head,expected_next;
    uint8_t last_operation;
};
static const struct rpm_glink_fifo_layout fifo={0x80,0x88,512};
static uint32_t get32(const uint8_t *p){return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static void put32(uint8_t *p,uint32_t v){for(unsigned i=0;i<4;++i)p[i]=(uint8_t)(v>>(8*i));}
static int fault(struct model *m)
{++m->calls;if(m->calls==m->change_call)++m->generation;return m->calls==m->fail_call;}
static uint64_t generation(void *context)
{struct model *m=context;(void)fault(m);return m->generation;}
static int read32(void *context,uint32_t offset,uint32_t *value)
{
    struct model *m=context;assert(offset==0x80 || offset==0x84);++m->reads;
    int error=fault(m);*value=get32(m->ram+offset);m->last_operation='R';return error?-1:0;
}
static int write32(void *context,uint32_t offset,uint32_t value)
{
    struct model *m=context;assert(!(offset&3));++m->writes;
    if(offset==0x84){assert(m->data_writes && m->last_operation=='B');if(!m->drop_head)put32(m->ram+offset,value);}
    else {assert(offset>=0x88 && offset+4<=0x288);assert(get32(m->ram+0x84)==m->original_head);++m->data_writes;put32(m->ram+offset,value);}
    int error=fault(m);m->last_operation='W';return error?-1:0;
}
static int barrier(void *context)
{struct model *m=context;++m->barriers;int error=fault(m);m->last_operation='B';return error?-1:0;}
static int notify(void *context)
{
    struct model *m=context;assert(m->last_operation=='R' && get32(m->ram+0x84)==m->expected_next);
    ++m->notifications;return fault(m)?-1:0;
}
static const struct rpm_glink_fifo_ops ops={generation,read32,write32,barrier,notify};
static void setup(struct model *m,uint32_t read,uint32_t write,uint32_t next)
{
    memset(m,0,sizeof(*m));memset(m->ram,0xa7,sizeof(m->ram));m->generation=7;
    put32(m->ram+0x80,read);put32(m->ram+0x84,write);m->original_head=write;m->expected_next=next;
}
int main(void)
{
    uint8_t payload[256],frame[272];for(unsigned i=0;i<256;++i)payload[i]=(uint8_t)i;
    size_t bytes;assert(rpm_glink_encode_data(11,payload,256,frame,sizeof(frame),&bytes)==0 && bytes==272);
    struct model success;setup(&success,300/8*8,480,240);
    struct rpm_glink_tx_session session={7,480,0};struct rpm_glink_tx_report report;
    assert(rpm_glink_fifo_send(&session,&success,&ops,&fifo,1024,frame,bytes,&report)==0);
    assert(report.complete && report.data_write_attempts==68 && report.index_write_attempted && report.index_readback_verified && report.notification_attempted);
    assert(session.committed_write_index==240 && !session.poisoned && success.notifications==1 && success.barriers==3);
    uint8_t gathered[272];memcpy(gathered,success.ram+0x88+480,32);memcpy(gathered+32,success.ram+0x88,240);
    assert(!memcmp(gathered,frame,bytes));
    assert(get32(success.ram+0x80)==296);
    for(unsigned i=0;i<1024;++i)if(!(i>=0x80 && i<0x178) && !(i>=0x268 && i<0x288))assert(success.ram[i]==0xa7);
    /* 每个回调边界注入IO失败/重连，部分执行后必须封锁重发。 */
    for(unsigned kind=0;kind<2;++kind)for(unsigned call=1;call<=success.calls;++call){
        struct model m;setup(&m,296,480,240);if(kind)m.change_call=call;else m.fail_call=call;
        struct rpm_glink_tx_session s={7,480,0};struct rpm_glink_tx_report r;
        int error=rpm_glink_fifo_send(&s,&m,&ops,&fifo,1024,frame,bytes,&r);
        if(kind){assert(error==RPM_FIFO_STALE && s.poisoned);}
        else if(error){assert(error==RPM_FIFO_IO);assert(s.poisoned==(r.side_effects_possible!=0));}
        else assert(r.complete); /* generation回调没有IO错误通道。 */
        if(s.poisoned){unsigned previous=m.calls;assert(rpm_glink_fifo_send(&s,&m,&ops,&fifo,1024,frame,bytes,&r)==RPM_FIFO_POISONED && m.calls==previous);}
    }
    {
        struct model m;setup(&m,0,0,272);struct rpm_glink_tx_session s={7,0,0};
        assert(rpm_glink_fifo_send(&s,&m,&ops,&fifo,1024,frame,bytes,&report)==0);
    }
    /* 独立逐字节期望：全部负载长度、所有起点，检查帧外内存及远端tail保持。 */
    for(unsigned length=1;length<=256;++length)for(unsigned start=0;start<512;start+=8){
        assert(rpm_glink_encode_data(11,payload,length,frame,sizeof(frame),&bytes)==0);
        struct model m;setup(&m,start,start,(start+(uint32_t)bytes)%512);
        uint8_t expected[1024];memcpy(expected,m.ram,sizeof(expected));
        for(unsigned i=0;i<bytes;++i)expected[0x88+(start+i)%512]=frame[i];
        put32(expected+0x84,m.expected_next);
        struct rpm_glink_tx_session s={7,start,0};
        assert(rpm_glink_fifo_send(&s,&m,&ops,&fifo,1024,frame,bytes,&report)==0);
        assert(!memcmp(expected,m.ram,sizeof(expected)) && report.complete && !s.poisoned);
    }
    assert(rpm_glink_encode_data(11,payload,256,frame,sizeof(frame),&bytes)==0);
    /* 容量紧界限：16字节保留不能占用，BUSY无任何写入。 */
    for(unsigned read=0;read<512;read+=8){
        struct model m;setup(&m,read,0,272);uint8_t before[1024];memcpy(before,m.ram,sizeof(before));
        struct rpm_glink_tx_session s={7,0,0};unsigned available=read?read-16:496;
        int error=rpm_glink_fifo_send(&s,&m,&ops,&fifo,1024,frame,bytes,&report);
        if(read==8 || available<bytes){assert(error==RPM_GLINK_BUSY && !m.writes && !m.notifications && !s.poisoned && !report.side_effects_possible);assert(!memcmp(before,m.ram,sizeof(before)));}
        else assert(!error && report.complete);
    }
    for(unsigned variant=0;variant<4;++variant){
        struct model m;setup(&m,variant==0?512:variant==1?1:0,variant==2?8:0,272);
        if(variant==3)m.drop_head=1;
        struct rpm_glink_tx_session s={7,0,0};
        assert(rpm_glink_fifo_send(&s,&m,&ops,&fifo,1024,frame,bytes,&report)==RPM_FIFO_CORRUPT);
        assert(s.poisoned && !m.notifications && !report.complete);
        if(variant!=3)assert(!m.writes);
    }
    /* 参数或帧拒绝保持对象且不调用提供者。 */
    for(unsigned variant=0;variant<12;++variant){
        struct model m;setup(&m,0,0,272);struct rpm_glink_tx_session s={7,0,0},saved;
        struct rpm_glink_fifo_layout bad=fifo;uint32_t ram=1024;size_t count=bytes;
        struct rpm_glink_fifo_ops bad_ops=ops;uint8_t bad_frame[280];memcpy(bad_frame,frame,bytes);
        switch(variant){case 0:bad.descriptor_offset=768;break;case 1:bad.data_offset++;break;
        case 2:bad.data_bytes=UINT32_MAX;break;case 3:bad.data_bytes=24;break;
        case 4:ram=255;break;case 5:s.committed_write_index=512;break;
        case 6:bad_ops.notify=NULL;break;case 7:count--;break;case 8:count=280;break;
        case 9:bad_frame[0]=13;count=8;memset(bad_frame+2,0,6);break;
        case 10:bad_frame[0]=255;break;default:s.generation=0;break;}
        memcpy(&saved,&s,sizeof(saved));memset(&report,0xa7,sizeof(report));struct rpm_glink_tx_report previous;memcpy(&previous,&report,sizeof(previous));
        assert(rpm_glink_fifo_send(&s,&m,&bad_ops,&bad,ram,bad_frame,count,&report)==RPM_FIFO_INVALID);
        assert(!m.calls && !memcmp(&s,&saved,sizeof(s)) && !memcmp(&report,&previous,sizeof(report)));
    }
    /* 实际通道prepare -> FIFO发送 -> commit；通知失败必须传UNCERTAIN。 */
    for(unsigned failure=0;failure<2;++failure){
        struct rpm_glink_channel channel;assert(!rpm_glink_channel_init(&channel,7,11,10,100));
        uint64_t token;assert(!rpm_glink_channel_prepare(&channel,7,10,frame,sizeof(frame),&bytes,&token));
        struct model baseline;setup(&baseline,0,0,8);struct rpm_glink_tx_session a={7,0,0};
        assert(!rpm_glink_fifo_send(&a,&baseline,&ops,&fifo,1024,frame,bytes,&report));
        struct model m;setup(&m,0,0,8);if(failure)m.fail_call=baseline.calls-1;
        struct rpm_glink_tx_session s={7,0,0};int error=rpm_glink_fifo_send(&s,&m,&ops,&fifo,1024,frame,bytes,&report);
        if(failure){assert(error==RPM_FIFO_IO && report.notification_attempted && report.side_effects_possible && s.poisoned);assert(rpm_glink_channel_commit(&channel,7,10,token,RPM_CHANNEL_UNCERTAIN)==RPM_CHANNEL_FAILED);assert(channel.failed && !channel.version_sent);}
        else {assert(!error && report.complete);assert(!rpm_glink_channel_commit(&channel,7,10,token,RPM_CHANNEL_SENT));assert(channel.version_sent && !rpm_glink_channel_ready(&channel));}
    }
    puts("PASS GLINK FIFO TX: all payload lengths and ring starts, independent byte model, ordered data/barrier/index/readback/notify, per-callback failure and epoch injection, capacity reserve, corruption, atomic invalid outputs, real channel commit, no hardware access");
    return 0;
}
