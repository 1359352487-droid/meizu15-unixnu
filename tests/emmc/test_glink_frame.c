#include "rpm_glink_frame.h"
#include "rpm_message_codec.h"
#include "rpm_glink_layout.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void put32(uint8_t *p,uint32_t v){for(unsigned i=0;i<4;++i)p[i]=(uint8_t)(v>>(8*i));}
static void reject(const uint8_t *input,size_t bytes,int expected)
{
    struct rpm_glink_decoded_frame out,saved;size_t consumed=999;
    memset(&out,0xa7,sizeof(out));memcpy(&saved,&out,sizeof(out));
    assert(rpm_glink_decode_frame(input,bytes,&out,&consumed)==expected);
    assert(!memcmp(&out,&saved,sizeof(out)) && consumed==999);
}
static void truncation(const uint8_t *input,size_t bytes)
{
    for(size_t i=0;i<bytes;++i){uint8_t *small=malloc(i?i:1);assert(small);memcpy(small,input,i);reject(small,i,RPM_FRAME_MORE);free(small);}
}
int main(void)
{
    uint8_t frame[600],golden[600],payload[256];size_t bytes,consumed;
    struct rpm_glink_decoded_frame decoded;
    for(unsigned ack=0;ack<2;++ack){
        assert(rpm_glink_encode_version((int)ack,0x87654321,frame,8,&bytes)==0 && bytes==8);
        const uint8_t expected[]={0,0,1,0,0x21,0x43,0x65,0x87};memcpy(golden,expected,8);golden[0]=(uint8_t)ack;
        assert(!memcmp(frame,golden,8));truncation(frame,bytes);
        assert(rpm_glink_decode_frame(frame,bytes,&decoded,&consumed)==0 && consumed==8 && !decoded.channel && decoded.features_or_signals==0x87654321);
    }
    assert(rpm_glink_encode_open(0x1234,"rpm_requests",12,frame,sizeof(frame),&bytes)==0 && bytes==24);
    const uint8_t open_header[]={2,0,0x34,0x12,13,0,0,0};assert(!memcmp(frame,open_header,8));
    assert(!memcmp(frame+8,"rpm_requests\0",13));truncation(frame,bytes);
    /* 接收端不要求远端填充清零，名字仍只按线长度解析。 */
    memset(frame+21,0xa7,3);assert(rpm_glink_decode_frame(frame,bytes,&decoded,&consumed)==0 && !strcmp(decoded.channel_name,"rpm_requests"));
    for(unsigned length=1;length<=31;++length){char name[31];memset(name,'A',sizeof(name));
        assert(rpm_glink_encode_open(1,name,length,frame,sizeof(frame),&bytes)==0);
        assert(rpm_glink_decode_frame(frame,bytes,&decoded,&consumed)==0 && strlen(decoded.channel_name)==length);
    }
    const enum rpm_glink_command controls[]={RPM_GLINK_CLOSE,RPM_GLINK_OPEN_ACK,RPM_GLINK_CLOSE_ACK,RPM_GLINK_READ_NOTIF,RPM_GLINK_SIGNALS};
    for(unsigned i=0;i<5;++i){uint16_t channel=controls[i]==RPM_GLINK_READ_NOTIF?0:65535;uint32_t signals=controls[i]==RPM_GLINK_SIGNALS?UINT32_MAX:0;
        assert(rpm_glink_encode_control(controls[i],channel,signals,frame,sizeof(frame),&bytes)==0 && bytes==8);
        assert(rpm_glink_decode_frame(frame,bytes,&decoded,&consumed)==0 && decoded.command==controls[i] && decoded.channel==channel && decoded.features_or_signals==signals);
    }
    for(unsigned length=1;length<=256;++length){
        for(unsigned n=0;n<length;++n)payload[n]=(uint8_t)n;
        memset(frame,0xa7,sizeof(frame));assert(rpm_glink_encode_data(7,payload,length,frame+1,272,&bytes)==0);
        assert(frame[0]==0xa7 && frame[bytes+1]==0xa7);
        assert(bytes==16+(length+7)/8*8);
        const uint8_t head[]={9,0,7,0,0,0,0,0};assert(!memcmp(frame+1,head,8));
        assert(rpm_glink_decode_frame(frame+1,bytes,&decoded,&consumed)==0 && consumed==bytes && decoded.channel==7 && decoded.payload_bytes==length && !memcmp(decoded.payload,payload,length));
        for(size_t pad=16+length;pad<bytes;++pad)assert(frame[1+pad]==0);
        if(length==1 || length==256)truncation(frame+1,bytes);
    }
    /* 真RPM消息→GLINK DATA→环绕计划→拷回稳定流→解封→真RPM应答匹配。 */
    const struct rpm_u32_kvp pair={0x6e657773,1};size_t rpm_bytes;
    assert(rpm_message_encode_u32(RPM_MESSAGE_V0,22,0,0x626f646c,4,&pair,1,payload,sizeof(payload),&rpm_bytes)==0);
    assert(rpm_glink_encode_data(9,payload,rpm_bytes,frame,sizeof(frame),&bytes)==0);
    struct rpm_glink_ring_plan plan;assert(rpm_glink_plan_tx(512,200,480,(uint32_t)bytes,&plan)==0);
    uint8_t ring[512]={0};memcpy(ring+plan.first_offset,frame,plan.first_bytes);memcpy(ring,frame+plan.first_bytes,plan.second_bytes);
    memcpy(golden,ring+plan.first_offset,plan.first_bytes);memcpy(golden+plan.first_bytes,ring,plan.second_bytes);
    assert(rpm_glink_decode_frame(golden,bytes,&decoded,&consumed)==0 && decoded.payload_bytes==rpm_bytes && !memcmp(decoded.payload,payload,rpm_bytes));
    put32(payload,0x01030004);put32(payload+4,22);
    assert(rpm_glink_encode_data(99,payload,8,frame,sizeof(frame),&bytes)==0);
    assert(rpm_glink_decode_frame(frame,bytes,&decoded,&consumed)==0 && decoded.channel==99);
    struct rpm_message_reply reply;assert(rpm_message_decode_reply(RPM_MESSAGE_V1,22,decoded.payload,decoded.payload_bytes,&reply)==0 && reply.kind==RPM_REPLY_ACK);
    /* 一次只消费完整帧，允许同一捕获缓冲区里的后续命令。 */
    size_t first=bytes;assert(rpm_glink_encode_version(0,0,frame+first,sizeof(frame)-first,&bytes)==0);
    assert(rpm_glink_decode_frame(frame,first+bytes,&decoded,&consumed)==0 && consumed==first);
    assert(rpm_glink_decode_frame(frame+consumed,bytes,&decoded,&consumed)==0 && decoded.command==RPM_GLINK_VERSION);
    for(unsigned variant=0;variant<9;++variant){
        assert(rpm_glink_encode_data(1,payload,8,frame,sizeof(frame),&bytes)==0);int expected=RPM_FRAME_BAD;
        switch(variant){case 0:frame[0]=12;expected=RPM_FRAME_UNSUPPORTED;break;case 1:frame[2]=0;break;
        case 2:put32(frame+4,1);expected=RPM_FRAME_UNSUPPORTED;break;case 3:put32(frame+8,0);break;
        case 4:put32(frame+8,257);break;case 5:put32(frame+8,UINT32_MAX);break;
        case 6:put32(frame+12,1);expected=RPM_FRAME_UNSUPPORTED;break;case 7:frame[0]=255;expected=RPM_FRAME_UNSUPPORTED;break;
        default:frame[0]=0;frame[2]=2;expected=RPM_FRAME_UNSUPPORTED;break;}
        reject(frame,bytes,expected);
    }
    for(unsigned variant=0;variant<5;++variant){
        assert(rpm_glink_encode_open(1,"rpm_requests",12,frame,sizeof(frame),&bytes)==0);
        if(variant==0)put32(frame+4,0);
        if(variant==1)put32(frame+4,33);
        if(variant==2)frame[20]='X';
        if(variant==3)frame[8]=0;
        if(variant==4)frame[8]=128;
        reject(frame,bytes,RPM_FRAME_BAD);
    }
    /* 编码错误与不足容量的输出保持，含恰好界限与溢出长度输入。 */
    memset(frame,0xa7,sizeof(frame));memcpy(golden,frame,sizeof(frame));bytes=999;
    assert(rpm_glink_encode_open(0,"X",1,frame,sizeof(frame),&bytes)==RPM_FRAME_INVALID);
    assert(rpm_glink_encode_open(1,"X",(size_t)-1,frame,sizeof(frame),&bytes)==RPM_FRAME_INVALID);
    assert(rpm_glink_encode_data(1,payload,257,frame,sizeof(frame),&bytes)==RPM_FRAME_INVALID);
    assert(rpm_glink_encode_data(1,payload,0,frame,sizeof(frame),&bytes)==RPM_FRAME_INVALID);
    assert(rpm_glink_encode_version(2,0,frame,sizeof(frame),&bytes)==RPM_FRAME_INVALID);
    assert(rpm_glink_encode_control(RPM_GLINK_TX_DATA,1,0,frame,sizeof(frame),&bytes)==RPM_FRAME_UNSUPPORTED);
    assert(rpm_glink_encode_control(RPM_GLINK_READ_NOTIF,1,0,frame,sizeof(frame),&bytes)==RPM_FRAME_INVALID);
    assert(rpm_glink_encode_control(RPM_GLINK_OPEN_ACK,1,1,frame,sizeof(frame),&bytes)==RPM_FRAME_INVALID);
    for(size_t capacity=0;capacity<24;++capacity)assert(rpm_glink_encode_open(1,"rpm_requests",12,frame,capacity,&bytes)==RPM_FRAME_INVALID);
    assert(!memcmp(frame,golden,sizeof(frame)) && bytes==999);
    assert(rpm_glink_encode_data(1,NULL,8,frame,sizeof(frame),&bytes)==RPM_FRAME_INVALID);
    assert(rpm_glink_encode_version(0,0,NULL,8,&bytes)==RPM_FRAME_INVALID);
    assert(rpm_glink_encode_version(0,0,frame,8,NULL)==RPM_FRAME_INVALID);
    reject(NULL,8,RPM_FRAME_INVALID);
    assert(rpm_glink_decode_frame(frame,8,NULL,&bytes)==RPM_FRAME_INVALID);
    assert(rpm_glink_decode_frame(frame,8,&decoded,NULL)==RPM_FRAME_INVALID);
    puts("PASS GLINK frame codec: independent wire headers, version1/open/control, intentless complete data only, every payload length1-256, bounded stream/truncation, real RPM and ring integration, atomic outputs, no hardware transport");
}
