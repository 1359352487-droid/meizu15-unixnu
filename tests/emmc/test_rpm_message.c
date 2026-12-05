#include "rpm_message_codec.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
static size_t fixture(const char *name,uint8_t *out,size_t capacity)
{
    char path[128];assert(snprintf(path,sizeof(path),"tests/emmc/rpm-fixtures/%s.bin",name)>0);
    FILE *f=fopen(path,"rb");assert(f);size_t bytes=fread(out,1,capacity,f);assert(!ferror(f));assert(fgetc(f)==EOF);assert(fclose(f)==0);return bytes;
}
static void put32(uint8_t *p,uint32_t v)
{for(unsigned i=0;i<4;++i)p[i]=(uint8_t)(v>>(8*i));}
static void decode_error(enum rpm_message_format format,uint32_t id,const uint8_t *data,size_t bytes,int expected)
{
    struct rpm_message_reply out,saved;memset(&out,0xa7,sizeof(out));memcpy(&saved,&out,sizeof(out));
    assert(rpm_message_decode_reply(format,id,data,bytes,&out)==expected);
    assert(!memcmp(&out,&saved,sizeof(out)));
}
int main(void)
{
    const uint32_t mid=0x12345678,rsc=0x626f646c;
    const struct rpm_u32_kvp pairs[]={{0x6e657773,1},{0x7675,2950000},{0x646d736c,7}};
    for(unsigned format=0;format<2;++format) {
        uint8_t out[258],gold[256],saved[258];size_t bytes=999;
        memset(out,0xa7,sizeof(out));memcpy(saved,out,sizeof(out));
        size_t length=fixture(format?"request-v1":"request-v0",gold,sizeof(gold));
        assert(rpm_message_encode_u32((enum rpm_message_format)format,mid,0,rsc,4,pairs,3,out+1,256,&bytes)==0);
        assert(bytes==length && !memcmp(out+1,gold,length) && out[0]==0xa7 && out[length+1]==0xa7);
        for(size_t cap=0;cap<length;++cap) {
            memcpy(out,saved,sizeof(out));bytes=999;
            assert(rpm_message_encode_u32((enum rpm_message_format)format,mid,0,rsc,4,pairs,3,out+1,cap,&bytes)==RPM_CODEC_INVALID);
            assert(!memcmp(out,saved,sizeof(out)) && bytes==999);
        }
        /* 两种协议的sleep set、最大ID和16条KVP均不截断。 */
        struct rpm_u32_kvp many[16];for(unsigned i=0;i<16;++i){many[i].key=i+1;many[i].value=UINT32_MAX-i;}
        assert(rpm_message_encode_u32((enum rpm_message_format)format,UINT32_MAX,1,rsc,format?4095:UINT32_MAX,many,16,out,256,&bytes)==0);
        assert(bytes==(format?208:220));
        many[15].key=1;memcpy(out,saved,sizeof(out));bytes=999;
        assert(rpm_message_encode_u32((enum rpm_message_format)format,mid,0,rsc,4,many,16,out,256,&bytes)==RPM_CODEC_INVALID);
        assert(!memcmp(out,saved,sizeof(out)) && bytes==999);
        for(unsigned nack=0;nack<2;++nack) {
            char name[32];assert(snprintf(name,sizeof(name),"%s-v%u",nack?"nack":"ack",format)>0);
            length=fixture(name,gold,sizeof(gold));
            struct rpm_message_reply reply;
            assert(rpm_message_decode_reply((enum rpm_message_format)format,mid,gold,length,&reply)==0);
            assert(reply.message_id==mid && reply.kind==(nack?RPM_REPLY_REMOTE_ERROR:RPM_REPLY_ACK));
            if(nack && format)assert(reply.remote_error_code==UINT32_MAX && !reply.error_bytes);
            if(nack && !format)assert(reply.error_bytes==24 && !memcmp(reply.error_text,"resource does not exist",23));
            decode_error((enum rpm_message_format)format,mid+1,gold,length,RPM_CODEC_ID_MISMATCH);
            decode_error((enum rpm_message_format)format,1,gold,length,RPM_CODEC_INVALID);
            /* 每个截断长度都用精确大小分配，ASan能捕获隐含越界。 */
            for(size_t n=0;n<length;++n) {
                uint8_t *shorter=malloc(n?n:1);assert(shorter);memcpy(shorter,gold,n);
                decode_error((enum rpm_message_format)format,mid,shorter,n,RPM_CODEC_FORMAT);free(shorter);
            }
            uint8_t unaligned[257];memcpy(unaligned+1,gold,length);
            assert(rpm_message_decode_reply((enum rpm_message_format)format,mid,unaligned+1,length,&reply)==0);
            memcpy(out,gold,length);out[length]=0;
            decode_error((enum rpm_message_format)format,mid,out,length+1,RPM_CODEC_FORMAT);
        }
    }
    {
        uint8_t data[256],saved[256];size_t bytes=999;memset(data,0xa7,sizeof(data));memcpy(saved,data,sizeof(data));
        for(unsigned bad=0;bad<8;++bad) {
            const struct rpm_u32_kvp *p=pairs;struct rpm_u32_kvp zero={0,0};size_t count=3;uint32_t id=mid,set=0,type=rsc;enum rpm_message_format format=RPM_MESSAGE_V0;
            switch(bad){case 0:p=NULL;break;case 1:count=0;break;case 2:count=(size_t)-1;break;case 3:id=0;break;case 4:id=1;break;case 5:set=3;break;case 6:type=0;break;default:p=&zero;count=1;break;}
            assert(rpm_message_encode_u32(format,id,set,type,4,p,count,data,sizeof(data),&bytes)==RPM_CODEC_INVALID);
            assert(bytes==999 && !memcmp(data,saved,sizeof(data)));
        }
        assert(rpm_message_encode_u32((enum rpm_message_format)2,mid,0,rsc,4,pairs,3,data,sizeof(data),&bytes)==RPM_CODEC_UNSUPPORTED);
        assert(rpm_message_encode_u32(RPM_MESSAGE_V1,mid,0,rsc,4096,pairs,3,data,sizeof(data),&bytes)==RPM_CODEC_UNSUPPORTED);
        assert(bytes==999 && !memcmp(data,saved,sizeof(data)));
        assert(rpm_message_encode_u32(RPM_MESSAGE_V0,mid,0,rsc,4,pairs,3,NULL,256,&bytes)==RPM_CODEC_INVALID);
        assert(rpm_message_encode_u32(RPM_MESSAGE_V0,mid,0,rsc,4,pairs,3,data,256,NULL)==RPM_CODEC_INVALID);
    }
    {
        uint8_t frame[256];struct rpm_message_reply reply;
        size_t bytes=fixture("ack-v1",frame,sizeof(frame));
        assert(rpm_message_decode_reply(RPM_MESSAGE_V1,mid,NULL,bytes,&reply)==RPM_CODEC_INVALID);
        assert(rpm_message_decode_reply(RPM_MESSAGE_V1,mid,frame,bytes,NULL)==RPM_CODEC_INVALID);
        decode_error(RPM_MESSAGE_V1,mid,frame,257,RPM_CODEC_FORMAT);
        decode_error((enum rpm_message_format)-1,mid,frame,bytes,RPM_CODEC_UNSUPPORTED);
        frame[3]=0;decode_error(RPM_MESSAGE_V1,mid,frame,bytes,RPM_CODEC_UNSUPPORTED);
        bytes=fixture("ack-v1",frame,sizeof(frame));frame[2]=9;decode_error(RPM_MESSAGE_V1,mid,frame,bytes,RPM_CODEC_FORMAT);
        bytes=fixture("nack-v1",frame,sizeof(frame));put32(frame+8,0);
        assert(rpm_message_decode_reply(RPM_MESSAGE_V1,mid,frame,bytes,&reply)==0 && reply.kind==RPM_REPLY_REMOTE_ERROR);
        put32(frame+4,1);decode_error(RPM_MESSAGE_V1,mid,frame,bytes,RPM_CODEC_FORMAT);
        bytes=fixture("nack-v0",frame,sizeof(frame));put32(frame+24,UINT32_MAX);decode_error(RPM_MESSAGE_V0,mid,frame,bytes,RPM_CODEC_FORMAT);
        bytes=fixture("ack-v0",frame,sizeof(frame));put32(frame+12,8);decode_error(RPM_MESSAGE_V0,mid,frame,bytes,RPM_CODEC_FORMAT);
    }
    /* 有界畸形应答回归，任何拒绝保持完整输出，绝不只检查ID就放行。 */
    uint32_t random=0x152444;
    for(unsigned n=0;n<2048;++n) {
        uint8_t frame[256];random=random*1664525U+1013904223U;size_t bytes=random%257;
        for(size_t i=0;i<bytes;++i){random=random*1664525U+1013904223U;frame[i]=(uint8_t)(random>>24);}
        struct rpm_message_reply reply,saved;memset(&reply,0xa7,sizeof(reply));memcpy(&saved,&reply,sizeof(reply));
        int result=rpm_message_decode_reply((enum rpm_message_format)(n%2),mid,frame,bytes,&reply);
        assert(result!=0 && !memcmp(&reply,&saved,sizeof(reply)));
    }
    puts("PASS RPM message codec: independent v0/v1 golden requests and ACK/NACK, explicit version/set/ID bounds, complete-frame matching, truncated/unaligned/malformed input, atomic outputs, remote rejection never success, no transport or power operation");
}
