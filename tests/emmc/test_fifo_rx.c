#include "rpm_glink_fifo_rx.h"
#include "rpm_glink_channel.h"
#include "rpm_message_codec.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

struct model {
    uint8_t ram[1024];uint64_t generation;
    uint32_t original_tail,expected_next,allowed_bytes,data_reads;
    unsigned calls,reads,writes,barriers,notifications,fail_call,change_call;
    unsigned drop_tail,change_tail,append_head;
    char last_operation;
};
static const struct rpm_glink_fifo_layout fifo={0x80,0x88,512};
static uint32_t get32(const uint8_t *p)
{return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static void put32(uint8_t *p,uint32_t v)
{for(unsigned i=0;i<4;++i)p[i]=(uint8_t)(v>>(8*i));}
static int fault(struct model *m)
{++m->calls;if(m->calls==m->change_call)++m->generation;return m->calls==m->fail_call;}
static uint64_t generation(void *context)
{struct model *m=context;(void)fault(m);return m->generation;}
static int read32(void *context,uint32_t offset,uint32_t *value)
{
    struct model *m=context;++m->reads;assert(!(offset&3));
    if(offset!=0x80 && offset!=0x84) {
        assert(m->barriers>=1 && !m->writes);
        uint32_t relative=offset-0x88;
        assert(relative<512 && relative==(m->original_tail+m->data_reads)%512);
        assert(m->data_reads+4<=m->allowed_bytes);m->data_reads+=4;
    } else if(offset==0x80 && m->change_tail && m->data_reads && !m->writes) {
        put32(m->ram+0x80,(m->original_tail+8)%512);
    }
    *value=get32(m->ram+offset);
    if(offset==0x84 && m->append_head)put32(m->ram+0x84,(*value+8)%512);
    m->last_operation='R';return fault(m)?-1:0;
}
static int write32(void *context,uint32_t offset,uint32_t value)
{
    struct model *m=context;
    assert(offset==0x80 && m->last_operation=='B' && m->data_reads==m->allowed_bytes);
    assert(value==m->expected_next);++m->writes;
    if(!m->drop_tail)put32(m->ram+offset,value);
    m->last_operation='W';return fault(m)?-1:0;
}
static int barrier(void *context)
{struct model *m=context;++m->barriers;m->last_operation='B';return fault(m)?-1:0;}
static int notify(void *context)
{
    struct model *m=context;assert(m->last_operation=='R' && m->writes==1);
    assert(get32(m->ram+0x80)==m->expected_next);++m->notifications;
    return fault(m)?-1:0;
}
static const struct rpm_glink_fifo_ops ops={generation,read32,write32,barrier,notify};
static void setup(struct model *m,uint32_t start,const uint8_t *frame,size_t bytes,size_t published)
{
    memset(m,0,sizeof(*m));memset(m->ram,0xa7,sizeof(m->ram));m->generation=7;
    m->original_tail=start;m->expected_next=(start+(uint32_t)bytes)%512;m->allowed_bytes=(uint32_t)bytes;
    put32(m->ram+0x80,start);put32(m->ram+0x84,(start+(uint32_t)published)%512);
    for(size_t i=0;i<bytes;++i)m->ram[0x88+(start+i)%512]=frame[i];
}
static int receive(struct model *m,struct rpm_glink_rx_session *s,struct rpm_glink_rx_report *r,
    uint8_t *output,size_t *bytes)
{return rpm_glink_fifo_receive(s,m,&ops,&fifo,1024,output,272,bytes,r);}
static void unchanged_failure(struct model *m,struct rpm_glink_rx_session *s,int expected)
{
    uint8_t output[272],saved[272];memset(output,0x55,sizeof(output));memcpy(saved,output,sizeof(output));
    size_t bytes=999;struct rpm_glink_rx_report report;
    assert(receive(m,s,&report,output,&bytes)==expected);
    assert(bytes==999 && !memcmp(output,saved,sizeof(output)) && !report.complete);
}
int main(void)
{
    /* 独立构造线内DATA，不借助被测编解码器生成黄金字节。 */
    for(unsigned payload=1;payload<=256;++payload)for(unsigned start=0;start<512;start+=8) {
        uint8_t frame[272]={9,0,29,0},output[272];size_t bytes=(16+payload+7)&~(size_t)7;
        put32(frame+8,payload);for(unsigned i=0;i<payload;++i)frame[16+i]=(uint8_t)(i*17+payload);
        struct model m;setup(&m,start,frame,bytes,bytes);
        uint8_t before[1024];memcpy(before,m.ram,sizeof(before));
        struct rpm_glink_rx_session s={7,start,0};struct rpm_glink_rx_report report;size_t actual=999;
        memset(output,0x55,sizeof(output));
        assert(receive(&m,&s,&report,output,&actual)==0 && actual==bytes);
        assert(!memcmp(output,frame,bytes));for(size_t i=bytes;i<272;++i)assert(output[i]==0x55);
        assert(report.complete && report.index_readback_verified && !report.notification_attempted);
        assert(m.data_reads==bytes && m.writes==1 && m.barriers==3 && !m.notifications);
        assert(!s.poisoned && s.committed_read_index==m.expected_next);
        for(unsigned i=0;i<1024;++i)if(i<0x80 || i>=0x84)assert(m.ram[i]==before[i]);
    }
    uint8_t frame[272],output[272];size_t bytes;
    assert(rpm_glink_encode_control(RPM_GLINK_READ_NOTIF,0,0,frame,sizeof(frame),&bytes)==0);
    struct model success;setup(&success,504,frame,bytes,bytes);
    struct rpm_glink_rx_session session={7,504,0};struct rpm_glink_rx_report report;size_t actual;
    assert(receive(&success,&session,&report,output,&actual)==0);
    assert(actual==8 && report.notification_attempted && success.notifications==1);
    /* 每个回调边界的失败/代次变化；有副作用后封锁，输出始终保持。 */
    for(unsigned kind=0;kind<2;++kind)for(unsigned call=1;call<=success.calls;++call) {
        struct model m;setup(&m,504,frame,bytes,bytes);
        if(kind)m.change_call=call;else m.fail_call=call;
        struct rpm_glink_rx_session s={7,504,0};size_t count=999;
        memset(output,0x55,sizeof(output));
        int error=receive(&m,&s,&report,output,&count);
        if(kind)assert(error==RPM_FIFO_STALE && s.poisoned);
        else if(error)assert(error==RPM_FIFO_IO && s.poisoned==(report.side_effects_possible!=0));
        if(error){assert(count==999);for(size_t i=0;i<272;++i)assert(output[i]==0x55);}
        if(s.poisoned){unsigned previous=m.calls;assert(receive(&m,&s,&report,output,&count)==RPM_FIFO_POISONED && m.calls==previous);}
    }
    /* 已发布快照只读首帧，后续追加和下一帧不得被提前消费。 */
    {
        struct model m;setup(&m,504,frame,8,16);m.append_head=1;
        struct rpm_glink_rx_session s={7,504,0};
        assert(receive(&m,&s,&report,output,&actual)==0 && actual==8 && m.data_reads==8);
        assert(get32(m.ram+0x84)==16);
    }
    /* 不完整、未知和畸形帧不推进tail；不将坏帧当成空闲并继续。 */
    uint8_t payload[256]={0};assert(rpm_glink_encode_data(29,payload,256,frame,sizeof(frame),&bytes)==0);
    for(unsigned published=0;published<bytes;published+=8) {
        struct model m;setup(&m,480,frame,bytes,published);m.allowed_bytes=published;
        struct rpm_glink_rx_session s={7,480,0};unchanged_failure(&m,&s,RPM_GLINK_BUSY);
        assert(!m.writes && !m.notifications && !s.poisoned && s.committed_read_index==480);
    }
    for(unsigned variant=0;variant<5;++variant) {
        uint8_t bad[16]={9,0,29,0};put32(bad+8,1);
        if(variant==0)bad[0]=255;
        if(variant==1)bad[4]=1;
        if(variant==2)put32(bad+8,257);
        if(variant==3)bad[12]=1;
        if(variant==4)bad[2]=0;
        struct model m;setup(&m,504,bad,16,16);struct rpm_glink_rx_session s={7,504,0};
        unchanged_failure(&m,&s,RPM_RX_PROTOCOL);assert(s.poisoned && !m.writes);
    }
    for(unsigned variant=0;variant<4;++variant) {
        struct model m;setup(&m,504,frame,bytes,bytes);struct rpm_glink_rx_session s={7,504,0};
        if(variant==0)put32(m.ram+0x84,512);
        if(variant==1)put32(m.ram+0x80,0);
        if(variant==2)m.change_tail=1;
        if(variant==3)m.drop_tail=1;
        unchanged_failure(&m,&s,RPM_FIFO_CORRUPT);assert(s.poisoned && m.writes==(variant==3));
    }
    /* 无效缓冲区和布局零回调，report也不得提前发布。 */
    {
        struct model m;setup(&m,0,frame,bytes,bytes);struct rpm_glink_rx_session s={7,0,0};
        memset(&report,0x55,sizeof(report));struct rpm_glink_rx_report saved=report;actual=999;
        assert(rpm_glink_fifo_receive(&s,&m,&ops,&fifo,1024,output,271,&actual,&report)==RPM_FIFO_INVALID);
        assert(!m.calls && actual==999 && !memcmp(&saved,&report,sizeof(report)));
        struct rpm_glink_fifo_layout bad={760,768,32};
        assert(rpm_glink_fifo_receive(&s,&m,&ops,&bad,1024,output,272,&actual,&report)==RPM_FIFO_INVALID && !m.calls);
    }
    /* 真实FIFO接收结果交给通道状态机，只有消费已确认才能推进版本状态。 */
    {
        struct rpm_glink_channel channel;assert(rpm_glink_channel_init(&channel,7,11,0,100)==0);
        assert(rpm_glink_encode_version(0,0,frame,sizeof(frame),&bytes)==0);
        struct model m;setup(&m,504,frame,bytes,bytes);struct rpm_glink_rx_session s={7,504,0};
        assert(receive(&m,&s,&report,output,&actual)==0);
        struct rpm_glink_decoded_frame decoded;size_t consumed;
        assert(rpm_glink_channel_receive(&channel,7,1,output,actual,&decoded,&consumed)==0);
        assert(channel.remote_version_seen && !rpm_glink_channel_ready(&channel));
    }
    puts("PASS GLINK FIFO RX: 16384 golden rings, published snapshot, atomic output, callback faults, READ_NOTIF, actual channel");
    return 0;
}
