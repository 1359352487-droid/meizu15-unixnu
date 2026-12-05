/* SPDX-License-Identifier: MIT */
#include "rpm_message_codec.h"
#define RPM_REQ UINT32_C(0x00716572)
#define RPM_MSG_ID UINT32_C(0x2367736d)
#define RPM_ERR UINT32_C(0x00727265)

static uint32_t read32(const uint8_t *p)
{
    return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
}
static void write32(uint8_t *p,uint32_t value)
{
    for(unsigned i=0;i<4;++i)p[i]=(uint8_t)(value>>(8*i));
}
int rpm_message_encode_u32(enum rpm_message_format format,uint32_t message_id,
    uint32_t set,uint32_t resource_type,uint32_t resource_id,
    const struct rpm_u32_kvp *pairs,size_t pair_count,
    uint8_t *buffer,size_t capacity,size_t *output_bytes)
{
    uint8_t result[220];
    size_t header,total;
    if(!buffer || !output_bytes || !pairs || !pair_count || pair_count>16 ||
       message_id<2 || set>1 || !resource_type) return RPM_CODEC_INVALID;
    if(format!=RPM_MESSAGE_V0 && format!=RPM_MESSAGE_V1) return RPM_CODEC_UNSUPPORTED;
    if(format==RPM_MESSAGE_V1 && resource_id>4095) return RPM_CODEC_UNSUPPORTED;
    header=format==RPM_MESSAGE_V0?28:16;
    total=header+pair_count*12;
    if(capacity<total)return RPM_CODEC_INVALID;
    for(size_t i=0;i<pair_count;++i) {
        if(!pairs[i].key)return RPM_CODEC_INVALID;
        for(size_t j=0;j<i;++j)if(pairs[j].key==pairs[i].key)return RPM_CODEC_INVALID;
    }
    if(format==RPM_MESSAGE_V0) {
        write32(result,RPM_REQ);write32(result+4,(uint32_t)total-8);
        write32(result+8,message_id);write32(result+12,set);
        write32(result+16,resource_type);write32(result+20,resource_id);
        write32(result+24,(uint32_t)pair_count*12);
    } else {
        write32(result,UINT32_C(0x01000000)|((uint32_t)total-4));
        write32(result+4,message_id);write32(result+8,resource_type);
        write32(result+12,set<<28|resource_id<<16|(uint32_t)pair_count*12);
    }
    for(size_t i=0;i<pair_count;++i) {
        uint8_t *at=result+header+i*12;
        write32(at,pairs[i].key);write32(at+4,4);write32(at+8,pairs[i].value);
    }
    for(size_t i=0;i<total;++i)buffer[i]=result[i];
    *output_bytes=total;
    return RPM_CODEC_OK;
}
int rpm_message_decode_reply(enum rpm_message_format format,uint32_t expected_message_id,
    const uint8_t *frame,size_t frame_bytes,struct rpm_message_reply *reply)
{
    struct rpm_message_reply result={0};
    if(!frame || !reply || expected_message_id<2)return RPM_CODEC_INVALID;
    if(format!=RPM_MESSAGE_V0 && format!=RPM_MESSAGE_V1)return RPM_CODEC_UNSUPPORTED;
    if(frame_bytes>256 || frame_bytes<8)return RPM_CODEC_FORMAT;
    if(format==RPM_MESSAGE_V0) {
        if(frame_bytes<20 || read32(frame)!=RPM_REQ ||
           read32(frame+4)!=frame_bytes-8 || read32(frame+8)!=RPM_MSG_ID ||
           read32(frame+12)!=4)return RPM_CODEC_FORMAT;
        result.message_id=read32(frame+16);
        if(frame_bytes==20)result.kind=RPM_REPLY_ACK;
        else {
            uint32_t bytes;
            if(frame_bytes<28 || read32(frame+20)!=RPM_ERR)return RPM_CODEC_FORMAT;
            bytes=read32(frame+24);
            if(!bytes || bytes>sizeof(result.error_text) ||
               ((size_t)bytes+3U)/4U*4U!=frame_bytes-28)return RPM_CODEC_FORMAT;
            result.kind=RPM_REPLY_REMOTE_ERROR;result.error_bytes=bytes;
            for(uint32_t i=0;i<bytes;++i)result.error_text[i]=frame[28+i];
        }
    } else {
        uint32_t header=read32(frame),length=header&0xffff,type=(header>>16)&0xff;
        if((header>>24)!=1)return RPM_CODEC_UNSUPPORTED;
        if(length!=frame_bytes-4)return RPM_CODEC_FORMAT;
        result.message_id=read32(frame+4);
        if(type==3 && frame_bytes==8)result.kind=RPM_REPLY_ACK;
        else if(type==4 && frame_bytes==12) {
            result.kind=RPM_REPLY_REMOTE_ERROR;result.remote_error_code=read32(frame+8);
        } else return RPM_CODEC_FORMAT;
    }
    if(result.message_id<2)return RPM_CODEC_FORMAT;
    if(result.message_id!=expected_message_id)return RPM_CODEC_ID_MISMATCH;
    *reply=result;
    return RPM_CODEC_OK;
}
