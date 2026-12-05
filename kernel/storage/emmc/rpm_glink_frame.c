/* SPDX-License-Identifier: MIT */
#include "rpm_glink_frame.h"
static uint16_t get16(const uint8_t *p){return (uint16_t)p[0]|(uint16_t)p[1]<<8;}
static uint32_t get32(const uint8_t *p)
{return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static void put16(uint8_t *p,uint16_t value)
{p[0]=(uint8_t)value;p[1]=(uint8_t)(value>>8);}
static void put32(uint8_t *p,uint32_t value)
{for(unsigned i=0;i<4;++i)p[i]=(uint8_t)(value>>(8*i));}
static size_t aligned(size_t n){return (n+7)&~(size_t)7;}
static void copy(uint8_t *to,const uint8_t *from,size_t n)
{for(size_t i=0;i<n;++i)to[i]=from[i];}
static int publish(const uint8_t *frame,size_t bytes,uint8_t *out,size_t capacity,size_t *written)
{
    if(!out || !written || capacity<bytes)return RPM_FRAME_INVALID;
    copy(out,frame,bytes);*written=bytes;return 0;
}
int rpm_glink_encode_version(int acknowledgement,uint32_t features,
    uint8_t *output,size_t capacity,size_t *frame_bytes)
{
    uint8_t frame[8]={0};
    if(acknowledgement!=0 && acknowledgement!=1)return RPM_FRAME_INVALID;
    put16(frame,(uint16_t)acknowledgement);put16(frame+2,1);put32(frame+4,features);
    return publish(frame,sizeof(frame),output,capacity,frame_bytes);
}
int rpm_glink_encode_open(uint16_t channel,const char *name,size_t name_bytes,
    uint8_t *output,size_t capacity,size_t *frame_bytes)
{
    uint8_t frame[40]={0};
    if(!channel || !name || !name_bytes || name_bytes>31)return RPM_FRAME_INVALID;
    for(size_t i=0;i<name_bytes;++i)if((unsigned char)name[i]<32 || (unsigned char)name[i]>126)return RPM_FRAME_INVALID;
    put16(frame,RPM_GLINK_OPEN);put16(frame+2,channel);put32(frame+4,(uint32_t)name_bytes+1);
    copy(frame+8,(const uint8_t *)name,name_bytes);
    return publish(frame,aligned(8+name_bytes+1),output,capacity,frame_bytes);
}
int rpm_glink_encode_control(enum rpm_glink_command command,uint16_t channel,
    uint32_t signals,uint8_t *output,size_t capacity,size_t *frame_bytes)
{
    uint8_t frame[8]={0};
    if(command==RPM_GLINK_READ_NOTIF) {
        if(channel || signals)return RPM_FRAME_INVALID;
    } else if(command==RPM_GLINK_CLOSE || command==RPM_GLINK_OPEN_ACK ||
              command==RPM_GLINK_CLOSE_ACK || command==RPM_GLINK_SIGNALS) {
        if(!channel || (command!=RPM_GLINK_SIGNALS && signals))return RPM_FRAME_INVALID;
    } else return RPM_FRAME_UNSUPPORTED;
    put16(frame,(uint16_t)command);put16(frame+2,channel);put32(frame+4,signals);
    return publish(frame,sizeof(frame),output,capacity,frame_bytes);
}
int rpm_glink_encode_data(uint16_t channel,const uint8_t *payload,size_t bytes,
    uint8_t *output,size_t capacity,size_t *frame_bytes)
{
    uint8_t frame[272]={0};
    if(!channel || !payload || !bytes || bytes>256)return RPM_FRAME_INVALID;
    put16(frame,RPM_GLINK_TX_DATA);put16(frame+2,channel);put32(frame+8,(uint32_t)bytes);
    copy(frame+16,payload,bytes);
    return publish(frame,aligned(16+bytes),output,capacity,frame_bytes);
}
int rpm_glink_decode_frame(const uint8_t *input,size_t available,
    struct rpm_glink_decoded_frame *output,size_t *consumed)
{
    struct rpm_glink_decoded_frame frame={0};size_t bytes=8;
    if(!input || !output || !consumed)return RPM_FRAME_INVALID;
    if(available<8)return RPM_FRAME_MORE;
    frame.command=get16(input);frame.channel=get16(input+2);
    uint32_t parameter=get32(input+4);
    switch(frame.command) {
    case RPM_GLINK_VERSION:case RPM_GLINK_VERSION_ACK:
        if(frame.channel!=1)return RPM_FRAME_UNSUPPORTED;
        frame.channel=0;frame.features_or_signals=parameter;break;
    case RPM_GLINK_OPEN:
        if(!frame.channel || parameter<2 || parameter>32)return RPM_FRAME_BAD;
        bytes=aligned(8+parameter);
        if(available<bytes)return RPM_FRAME_MORE;
        if(input[8+parameter-1]!=0)return RPM_FRAME_BAD;
        for(uint32_t i=0;i<parameter-1;++i) {
            if(input[8+i]<32 || input[8+i]>126)return RPM_FRAME_BAD;
            frame.channel_name[i]=(char)input[8+i];
        }
        break;
    case RPM_GLINK_TX_DATA:
        if(!frame.channel)return RPM_FRAME_BAD;
        if(parameter)return RPM_FRAME_UNSUPPORTED;
        if(available<16)return RPM_FRAME_MORE;
        frame.payload_bytes=get32(input+8);
        if(!frame.payload_bytes || frame.payload_bytes>256)return RPM_FRAME_BAD;
        if(get32(input+12))return RPM_FRAME_UNSUPPORTED;
        bytes=aligned(16+frame.payload_bytes);
        if(available<bytes)return RPM_FRAME_MORE;
        copy(frame.payload,input+16,frame.payload_bytes);break;
    case RPM_GLINK_READ_NOTIF:
        if(frame.channel || parameter)return RPM_FRAME_BAD;
        break;
    case RPM_GLINK_CLOSE:case RPM_GLINK_OPEN_ACK:case RPM_GLINK_CLOSE_ACK:
        if(!frame.channel || parameter)return RPM_FRAME_BAD;
        break;
    case RPM_GLINK_SIGNALS:
        if(!frame.channel)return RPM_FRAME_BAD;
        frame.features_or_signals=parameter;break;
    default:return RPM_FRAME_UNSUPPORTED;
    }
    *output=frame;*consumed=bytes;return RPM_FRAME_OK;
}
