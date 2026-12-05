#include "rpm_glink_transport.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const struct rpm_glink_layout layout={{0x80,0x88,1024},{0x500,0x508,1024},4096,3840};
static const struct rpm_u32_kvp pair={0x6e657773,1};
struct peer {
    uint8_t ram[4096];uint64_t generation,time;
    unsigned calls,fail_call,change_call,writes,notifications,data_requests;
    unsigned format,nack,wrong_cid,no_reply,stale_reply,extra_controls,close_reply;
    unsigned ack_first,freeze,version_seen,version_ack_seen,open_seen,open_ack_seen;
    uint16_t local_cid;
    uint32_t last_message_id;
};
static uint32_t get32(const uint8_t *p)
{return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static void put32(uint8_t *p,uint32_t value)
{for(unsigned i=0;i<4;++i)p[i]=(uint8_t)(value>>(8*i));}
static int fault(struct peer *p)
{++p->calls;if(p->change_call==p->calls)++p->generation;return p->fail_call==p->calls;}
static uint64_t generation(void *context)
{struct peer *p=context;(void)fault(p);return p->generation;}
static int read32(void *context,uint32_t offset,uint32_t *value)
{
    struct peer *p=context;assert(!(offset&3) && offset+4<=3840);
    *value=get32(p->ram+offset);return fault(p)?-1:0;
}
static int write32(void *context,uint32_t offset,uint32_t value)
{
    struct peer *p=context;
    assert(offset==0x84 || offset==0x500 || (offset>=0x88 && offset<0x488));
    ++p->writes;put32(p->ram+offset,value);return fault(p)?-1:0;
}
static int barrier(void *context){return fault(context)?-1:0;}
static void queue(struct peer *p,const uint8_t *frame,size_t bytes)
{
    uint32_t tail=get32(p->ram+0x500),head=get32(p->ram+0x504);
    uint32_t used=(head+1024-tail)%1024;assert(bytes && !(bytes&7) && used+bytes<1024);
    for(size_t i=0;i<bytes;++i)p->ram[0x508+(head+i)%1024]=frame[i];
    put32(p->ram+0x504,(head+(uint32_t)bytes)%1024);
}
static void control(struct peer *p,enum rpm_glink_command command,uint16_t cid)
{
    uint8_t frame[40];size_t bytes;
    assert(rpm_glink_encode_control(command,cid,0,frame,sizeof(frame),&bytes)==0);queue(p,frame,bytes);
}
static void version(struct peer *p,int ack)
{
    uint8_t frame[8];size_t bytes;
    assert(rpm_glink_encode_version(ack,0,frame,sizeof(frame),&bytes)==0);queue(p,frame,bytes);
}
static void reply(struct peer *p,uint32_t id)
{
    uint8_t rpm[32]={0},frame[48];size_t bytes,count;
    /* 独立构造RPM黄金应答，检查真实请求内容，不由被测等待器生成。 */
    if(p->format) {
        put32(rpm,p->nack?0x01040008:0x01030004);put32(rpm+4,id);
        if(p->nack)put32(rpm+8,0x1234);
        bytes=p->nack?12:8;
    } else {
        memcpy(rpm,"req\0",4);put32(rpm+4,p->nack?24:12);
        memcpy(rpm+8,"msg#",4);put32(rpm+12,4);put32(rpm+16,id);bytes=20;
        if(p->nack){memcpy(rpm+20,"err\0",4);put32(rpm+24,1);rpm[28]='E';bytes=32;}
    }
    assert(rpm_glink_encode_data(p->wrong_cid?11:29,rpm,bytes,frame,sizeof(frame),&count)==0);
    queue(p,frame,count);
}
static void peer_receive(struct peer *p,const struct rpm_glink_decoded_frame *message)
{
    if(message->command==RPM_GLINK_VERSION) {
        assert(!p->version_seen);p->version_seen=1;version(p,0);version(p,1);
    } else if(message->command==RPM_GLINK_VERSION_ACK) {
        assert(p->version_seen && !p->version_ack_seen);p->version_ack_seen=1;
    } else if(message->command==RPM_GLINK_OPEN) {
        assert(p->version_ack_seen && !p->open_seen && !strcmp(message->channel_name,"rpm_requests"));
        p->local_cid=message->channel;p->open_seen=1;
        uint8_t frame[40];size_t bytes;
        if(p->ack_first)control(p,RPM_GLINK_OPEN_ACK,p->local_cid);
        assert(rpm_glink_encode_open(29,"rpm_requests",12,frame,sizeof(frame),&bytes)==0);queue(p,frame,bytes);
        if(!p->ack_first)control(p,RPM_GLINK_OPEN_ACK,p->local_cid);
    } else if(message->command==RPM_GLINK_OPEN_ACK) {
        assert(p->open_seen && message->channel==29);p->open_ack_seen=1;
    } else if(message->command==RPM_GLINK_CLOSE_ACK) {
        assert(p->close_reply && message->channel==29);
    } else {
        assert(message->command==RPM_GLINK_TX_DATA && p->open_ack_seen);
        assert(message->channel==p->local_cid);++p->data_requests;
        const uint8_t *rpm=message->payload;unsigned header=p->format?16:28;
        assert(message->payload_bytes==header+12);
        assert(get32(rpm+(p->format?8:16))==0x626f646c);
        assert(get32(rpm+(p->format?12:20))==(p->format?0x4000c:4));
        assert(get32(rpm+header)==pair.key && get32(rpm+header+4)==4 && get32(rpm+header+8)==1);
        uint32_t id=get32(rpm+(p->format?4:8));assert(id>p->last_message_id);p->last_message_id=id;
        if(p->close_reply){control(p,RPM_GLINK_CLOSE,29);return;}
        if(p->no_reply)return;
        if(p->extra_controls){control(p,RPM_GLINK_READ_NOTIF,0);control(p,RPM_GLINK_SIGNALS,29);}
        if(p->stale_reply)reply(p,id+1);
        reply(p,id);
    }
}
static int notify(void *context)
{
    struct peer *p=context;++p->notifications;
    uint32_t tail=get32(p->ram+0x80),head=get32(p->ram+0x84);
    if(tail!=head) {
        uint32_t bytes=(head+1024-tail)%1024;assert(bytes<=272);
        uint8_t frame[272];for(uint32_t i=0;i<bytes;++i)frame[i]=p->ram[0x88+(tail+i)%1024];
        struct rpm_glink_decoded_frame message;size_t consumed;
        assert(rpm_glink_decode_frame(frame,bytes,&message,&consumed)==0 && consumed==bytes);
        put32(p->ram+0x80,head);peer_receive(p,&message);
    }
    return fault(p)?-1:0;
}
static uint64_t now(void *context){return ((struct peer *)context)->time;}
static void delay(void *context,uint32_t duration)
{struct peer *p=context;if(!p->freeze)p->time+=duration;}
static const struct rpm_glink_fifo_ops ops={generation,read32,write32,barrier,notify};
static void init(struct rpm_glink_transport *link,struct peer *p,unsigned format,unsigned start)
{
    memset(p,0,sizeof(*p));p->generation=7;p->format=format;
    put32(p->ram+0x80,start);put32(p->ram+0x84,start);
    put32(p->ram+0x500,start);put32(p->ram+0x504,start);
    assert(rpm_glink_transport_init(link,p,&ops,&layout,7,11,start,start,p->time,2000,now,delay)==0);
}
static int handshake(struct rpm_glink_transport *link,struct peer *p)
{
    uint8_t output[256];size_t bytes=999;
    for(unsigned i=0;i<32;++i) {
        memset(output,0xa7,sizeof(output));
        int error=rpm_glink_transport_step(link,output,sizeof(output),&bytes);
        assert(bytes==999);for(size_t n=0;n<sizeof(output);++n)assert(output[n]==0xa7);
        if(error)return error;
        if(rpm_glink_transport_ready(link))return 0;
        p->time+=100;
    }
    assert(0);return -1;
}
static int exchange(struct rpm_glink_transport *link,struct peer *p,
    struct rpm_exchange_session *session,struct rpm_message_reply *reply_out,struct rpm_exchange_report *report)
{
    return rpm_exchange_u32(session,link,&rpm_glink_transport_exchange_ops,
        (enum rpm_message_format)p->format,0,0x626f646c,4,&pair,1,100,10,reply_out,report);
}
int main(void)
{
    unsigned handshake_calls=0,exchange_calls=0;
    for(unsigned format=0;format<2;++format)for(unsigned ack_first=0;ack_first<2;++ack_first)
    for(unsigned start=0;start<1024;start+=8) {
        struct rpm_glink_transport link;struct peer p;init(&link,&p,format,start);p.ack_first=ack_first;
        assert(handshake(&link,&p)==0);assert(link.channel.local_cid==11 && link.channel.remote_cid==29);
        assert(p.open_seen && p.open_ack_seen && !p.data_requests);
        handshake_calls=p.calls;p.calls=0;
        p.extra_controls=1;p.stale_reply=1;
        struct rpm_exchange_session session=RPM_EXCHANGE_SESSION_INIT;
        struct rpm_message_reply received;struct rpm_exchange_report report;
        assert(exchange(&link,&p,&session,&received,&report)==0);
        assert(received.kind==RPM_REPLY_ACK && report.unmatched_frames==1 && report.receive_calls==4);
        assert(p.data_requests==1 && p.last_message_id==2 && session.next_message_id==3);
        exchange_calls=p.calls;
        p.stale_reply=0;p.extra_controls=0;p.nack=1;
        assert(exchange(&link,&p,&session,&received,&report)==RPM_EXCHANGE_REMOTE_ERROR);
        assert(received.kind==RPM_REPLY_REMOTE_ERROR && p.last_message_id==3 && session.next_message_id==4);
    }
    /* 握手期间每个FIFO回调的IO失败和代次变化都停止，不提前报告ready。 */
    for(unsigned kind=0;kind<2;++kind)for(unsigned call=1;call<=handshake_calls;++call) {
        struct rpm_glink_transport link;struct peer p;init(&link,&p,1,1016);p.ack_first=1;
        if(kind)p.change_call=call;else p.fail_call=call;
        int error=handshake(&link,&p);
        if(error){assert(link.failed && !rpm_glink_transport_ready(&link));}
        /* generation回调没有IO失败返回；未命中的故障点可能正常完成。 */
        else assert(!kind && rpm_glink_transport_ready(&link));
    }
    for(unsigned kind=0;kind<2;++kind)for(unsigned call=1;call<=exchange_calls;++call) {
        struct rpm_glink_transport link;struct peer p;init(&link,&p,1,1016);p.ack_first=1;
        assert(handshake(&link,&p)==0);p.calls=0;p.extra_controls=1;p.stale_reply=1;
        if(kind)p.change_call=call;else p.fail_call=call;
        struct rpm_exchange_session session=RPM_EXCHANGE_SESSION_INIT;
        struct rpm_message_reply received,saved;memset(&received,0xa7,sizeof(received));saved=received;
        struct rpm_exchange_report report;int error=exchange(&link,&p,&session,&received,&report);
        if(error)assert(!memcmp(&received,&saved,sizeof(saved)) && !report.matching_reply_received);
        else assert(!kind && report.matching_reply_received);
        assert(p.data_requests<=1 && session.next_message_id<=3);
    }
    /* 容量不足的控制帧prepare被取消且零写，释放空间后只发送一次VERSION。 */
    {
        struct rpm_glink_transport link;struct peer p;init(&link,&p,1,0);
        put32(p.ram+0x80,8);uint8_t out[256];size_t bytes=999;
        assert(rpm_glink_transport_step(&link,out,sizeof(out),&bytes)==0);
        assert(!p.writes && !link.failed && !link.channel.pending_token && !link.channel.version_sent);
        assert(link.last_error==RPM_GLINK_BUSY && bytes==999);
        put32(p.ram+0x80,0);assert(handshake(&link,&p)==0 && p.version_seen);
    }
    for(unsigned variant=0;variant<5;++variant) {
        struct rpm_glink_transport link;struct peer p;init(&link,&p,1,0);assert(handshake(&link,&p)==0);
        p.wrong_cid=variant==0;p.no_reply=variant==1 || variant==2;p.freeze=variant==2;
        p.close_reply=variant==3;
        if(variant==4)put32(p.ram+0x80,(get32(p.ram+0x84)+8)%1024);
        struct rpm_exchange_session session=RPM_EXCHANGE_SESSION_INIT;
        struct rpm_message_reply received,saved;memset(&received,0xa7,sizeof(received));saved=received;
        struct rpm_exchange_report report;int error=exchange(&link,&p,&session,&received,&report);
        assert(error && !memcmp(&received,&saved,sizeof(saved)) && !report.matching_reply_received);
        assert(session.next_message_id==3);
        if(variant==0)assert(link.failed);
        if(variant==1 || variant==2)assert(error==RPM_EXCHANGE_TIMEOUT && !link.failed);
        if(variant==3)assert(link.channel.remote_closed && link.channel.close_ack_sent && !rpm_glink_transport_ready(&link));
        if(variant==4)assert(!p.data_requests && !link.failed && link.last_error==RPM_GLINK_BUSY);
    }
    /* 无效配置零回调且对象保持；未ready时不允许发送RPM数据。 */
    {
        struct rpm_glink_transport link,saved;struct peer p;init(&link,&p,1,0);saved=link;
        struct rpm_glink_layout bad=layout;bad.rx=bad.tx;
        assert(rpm_glink_transport_init(&link,&p,&ops,&bad,7,11,0,0,0,100,now,delay)==RPM_LINK_INVALID);
        assert(!memcmp(&link,&saved,sizeof(link)) && !p.calls);
        uint8_t data[8]={0};assert(rpm_glink_transport_send(&link,data,8)==RPM_GLINK_BUSY && !p.writes);
        p.time=2000;uint8_t out[256];size_t bytes=999;
        assert(rpm_glink_transport_step(&link,out,sizeof(out),&bytes)==RPM_CHANNEL_TIMEOUT && link.failed && bytes==999);
    }
    puts("PASS GLINK RPM transport: real bidirectional handshake/FIFO/exchange, 512 wrapped V0/V1 paths, ACK/NACK, CID, callback faults, no uncertain replay");
    return 0;
}
