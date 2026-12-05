#include "rpm_glink_channel.h"
#include "rpm_message_codec.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint64_t clock_us=10;
static int receive(struct rpm_glink_channel *s,const uint8_t *frame,size_t bytes)
{
    struct rpm_glink_decoded_frame message,saved;size_t consumed=999;
    memset(&message,0xa7,sizeof(message));memcpy(&saved,&message,sizeof(message));
    int result=rpm_glink_channel_receive(s,7,clock_us,frame,bytes,&message,&consumed);
    if(result)assert(consumed==999 && !memcmp(&message,&saved,sizeof(message)));
    else assert(consumed==bytes);
    return result;
}
static uint64_t prepare(struct rpm_glink_channel *s,unsigned command,uint16_t cid)
{
    uint8_t frame[40];size_t bytes=999;uint64_t token=999;
    assert(rpm_glink_channel_prepare(s,7,clock_us,frame,sizeof(frame),&bytes,&token)==0);
    struct rpm_glink_decoded_frame message;size_t used;
    assert(rpm_glink_decode_frame(frame,bytes,&message,&used)==0 && used==bytes && message.command==command && message.channel==cid);
    if(command==RPM_GLINK_OPEN)assert(!strcmp(message.channel_name,"rpm_requests"));
    if(command==RPM_GLINK_VERSION || command==RPM_GLINK_VERSION_ACK)assert(message.features_or_signals==0);
    assert(token && token!=999 && s->pending_token==token && !rpm_glink_channel_ready(s));
    return token;
}
static void sent(struct rpm_glink_channel *s,unsigned command,uint16_t cid)
{
    uint64_t token=prepare(s,command,cid);
    assert(rpm_glink_channel_commit(s,7,clock_us,token,RPM_CHANNEL_SENT)==0);
}
static void version(struct rpm_glink_channel *s,unsigned remote_first)
{
    uint8_t frame[8];size_t bytes;
    if(remote_first){assert(rpm_glink_encode_version(0,4,frame,sizeof(frame),&bytes)==0);assert(receive(s,frame,bytes)==0);}
    sent(s,RPM_GLINK_VERSION,0);assert(s->version_sent);
    if(!remote_first){assert(rpm_glink_encode_version(1,0,frame,sizeof(frame),&bytes)==0);assert(receive(s,frame,bytes)==0);
        assert(rpm_glink_encode_version(0,4,frame,sizeof(frame),&bytes)==0);assert(receive(s,frame,bytes)==0);}
    sent(s,RPM_GLINK_VERSION_ACK,0);
    if(remote_first){assert(rpm_glink_encode_version(1,0,frame,sizeof(frame),&bytes)==0);assert(receive(s,frame,bytes)==0);}
    assert(s->version_sent && s->remote_version_seen && s->version_ack_sent && s->version_ack_received);
    assert(!rpm_glink_channel_ready(s));
}
static void remote_open(struct rpm_glink_channel *s,uint16_t cid)
{uint8_t frame[40];size_t bytes;assert(rpm_glink_encode_open(cid,"rpm_requests",12,frame,sizeof(frame),&bytes)==0);assert(receive(s,frame,bytes)==0);}
static void remote_ack(struct rpm_glink_channel *s,uint16_t cid)
{uint8_t frame[8];size_t bytes;assert(rpm_glink_encode_control(RPM_GLINK_OPEN_ACK,cid,0,frame,sizeof(frame),&bytes)==0);assert(receive(s,frame,bytes)==0);}
static struct rpm_glink_channel ready(unsigned remote_first,unsigned ack_first)
{
    struct rpm_glink_channel s;assert(rpm_glink_channel_init(&s,7,11,clock_us,100)==0);
    version(&s,remote_first);
    if(remote_first){remote_open(&s,29);sent(&s,RPM_GLINK_OPEN_ACK,29);sent(&s,RPM_GLINK_OPEN,11);remote_ack(&s,11);}
    else {sent(&s,RPM_GLINK_OPEN,11);
        if(ack_first)remote_ack(&s,11);
        remote_open(&s,29);uint64_t token=prepare(&s,RPM_GLINK_OPEN_ACK,29);
        assert(!s.open_ack_sent && !rpm_glink_channel_ready(&s));
        assert(rpm_glink_channel_commit(&s,7,clock_us,token,RPM_CHANNEL_SENT)==0);
        if(!ack_first)remote_ack(&s,11);
    }
    assert(rpm_glink_channel_ready(&s) && s.local_cid==11 && s.remote_cid==29);
    return s;
}
int main(void)
{
    for(unsigned remote=0;remote<2;++remote)for(unsigned ack=0;ack<2;++ack){
        struct rpm_glink_channel s=ready(remote,ack);
        uint8_t rpm[8],frame[32];size_t bytes;
        /* 真实RPM应答经过真实帧解析与CID状态机，线上CID不可混成本地ID。 */
        const uint8_t response[]={4,0,3,1,22,0,0,0};memcpy(rpm,response,sizeof(rpm));
        assert(rpm_glink_encode_data(29,rpm,sizeof(rpm),frame,sizeof(frame),&bytes)==0);
        struct rpm_glink_decoded_frame message;size_t consumed;
        assert(rpm_glink_channel_receive(&s,7,clock_us,frame,bytes,&message,&consumed)==0);
        struct rpm_message_reply reply;assert(rpm_message_decode_reply(RPM_MESSAGE_V1,22,message.payload,message.payload_bytes,&reply)==0 && reply.kind==RPM_REPLY_ACK);
        /* 已建立状态不被原握手预算误杀；远端CLOSE使用新的ACK提交预算。 */
        clock_us+=1000;
        assert(rpm_glink_encode_control(RPM_GLINK_CLOSE,29,0,frame,sizeof(frame),&bytes)==0);
        assert(receive(&s,frame,bytes)==0 && !rpm_glink_channel_ready(&s));
        sent(&s,RPM_GLINK_CLOSE_ACK,29);assert(s.close_ack_sent && !rpm_glink_channel_ready(&s));
    }
    {
        struct rpm_glink_channel s;assert(rpm_glink_channel_init(&s,7,11,clock_us,100)==0);
        uint64_t token=prepare(&s,RPM_GLINK_VERSION,0);assert(!s.version_sent);
        uint8_t frame[40],saved[40];size_t bytes=999;uint64_t other=888;
        memset(frame,0xa7,sizeof(frame));memcpy(saved,frame,sizeof(frame));
        assert(rpm_glink_channel_prepare(&s,7,clock_us,frame,40,&bytes,&other)==RPM_CHANNEL_BUSY);
        assert(bytes==999 && other==888 && !memcmp(frame,saved,40));
        assert(rpm_glink_channel_commit(&s,7,clock_us,token+1,RPM_CHANNEL_SENT)==RPM_CHANNEL_STALE && !s.version_sent);
        assert(rpm_glink_channel_commit(&s,7,clock_us,token,RPM_CHANNEL_NOT_SENT)==0 && !s.version_sent);
        uint64_t next=prepare(&s,RPM_GLINK_VERSION,0);assert(next!=token);
        assert(rpm_glink_channel_commit(&s,7,clock_us,token,RPM_CHANNEL_SENT)==RPM_CHANNEL_STALE);
        assert(rpm_glink_channel_commit(&s,7,clock_us,next,RPM_CHANNEL_UNCERTAIN)==RPM_CHANNEL_FAILED);
        assert(s.failed && !rpm_glink_channel_ready(&s));
        assert(rpm_glink_channel_prepare(&s,7,clock_us,frame,40,&bytes,&other)==RPM_CHANNEL_FAILED);
    }
    for(unsigned variant=0;variant<8;++variant){
        struct rpm_glink_channel s;assert(rpm_glink_channel_init(&s,7,11,clock_us,100)==0);
        uint8_t frame[40];size_t bytes;
        if(variant>=2)version(&s,0);
        switch(variant){
        case 0:assert(rpm_glink_encode_version(1,0,frame,sizeof(frame),&bytes)==0);break; /* 未提交VERSION前ACK */
        case 1:sent(&s,RPM_GLINK_VERSION,0);assert(rpm_glink_encode_version(1,4,frame,sizeof(frame),&bytes)==0);break;
        case 2:assert(rpm_glink_encode_open(29,"other",5,frame,sizeof(frame),&bytes)==0);break;
        case 3:assert(rpm_glink_encode_control(RPM_GLINK_OPEN_ACK,11,0,frame,sizeof(frame),&bytes)==0);break; /* 未提交OPEN */
        case 4:sent(&s,RPM_GLINK_OPEN,11);assert(rpm_glink_encode_control(RPM_GLINK_OPEN_ACK,29,0,frame,sizeof(frame),&bytes)==0);break;
        case 5:assert(rpm_glink_encode_data(29,(const uint8_t *)"X",1,frame,sizeof(frame),&bytes)==0);break;
        case 6:remote_open(&s,29);assert(rpm_glink_encode_open(30,"rpm_requests",12,frame,sizeof(frame),&bytes)==0);break;
        default:memset(frame,0,8);frame[0]=12;bytes=8;break;
        }
        assert(receive(&s,frame,bytes)==RPM_CHANNEL_PROTOCOL && s.failed && !rpm_glink_channel_ready(&s));
    }
    {
        struct rpm_glink_channel s=ready(0,0),before=s;
        uint8_t frame[40];size_t bytes;assert(rpm_glink_encode_data(29,(const uint8_t *)"X",1,frame,sizeof(frame),&bytes)==0);
        struct rpm_glink_decoded_frame output;size_t consumed=999;
        assert(rpm_glink_channel_receive(&s,8,clock_us,frame,bytes,&output,&consumed)==RPM_CHANNEL_STALE);
        assert(!memcmp(&s,&before,sizeof(s)) && consumed==999);
        assert(rpm_glink_channel_receive(&s,7,clock_us,frame,7,&output,&consumed)==RPM_FRAME_MORE);
        assert(!memcmp(&s,&before,sizeof(s)) && consumed==999);
        assert(rpm_glink_encode_data(11,(const uint8_t *)"X",1,frame,sizeof(frame),&bytes)==0);
        assert(receive(&s,frame,bytes)==RPM_CHANNEL_PROTOCOL && s.failed);
    }
    {
        struct rpm_glink_channel s;uint64_t start=UINT64_MAX-50;
        assert(rpm_glink_channel_init(&s,7,11,start,100)==0);
        uint8_t frame[40],saved[40];size_t bytes=999;uint64_t token=888;
        memset(frame,0xa7,sizeof(frame));memcpy(saved,frame,sizeof(frame));
        struct rpm_glink_channel before=s;
        assert(rpm_glink_channel_prepare(&s,7,start,frame,7,&bytes,&token)==RPM_CHANNEL_INVALID);
        assert(!memcmp(&s,&before,sizeof(s)) && !memcmp(frame,saved,sizeof(frame)) && bytes==999 && token==888);
        assert(rpm_glink_channel_prepare(&s,7,start+100,frame,40,&bytes,&token)==RPM_CHANNEL_TIMEOUT && s.failed);
        assert(!memcmp(frame,saved,sizeof(frame)) && bytes==999 && token==888);
        assert(rpm_glink_channel_init(&s,7,11,clock_us,0)==RPM_CHANNEL_INVALID);
        assert(rpm_glink_channel_init(&s,0,11,clock_us,100)==RPM_CHANNEL_INVALID);
        assert(rpm_glink_channel_init(&s,7,0,clock_us,100)==RPM_CHANNEL_INVALID);
        assert(rpm_glink_channel_init(NULL,7,11,clock_us,100)==RPM_CHANNEL_INVALID);
        assert(!rpm_glink_channel_ready(NULL));
    }
    puts("PASS GLINK channel: actual frame/RPM codecs, zero-feature version1, local/remote OPEN orderings, explicit FIFO commit token, no readiness before both ACKs committed, CID mapping, stale epoch/error/timeout/close isolation, no hardware handshake");
}
