#include "rpm_glink_layout.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void put32(uint8_t *p,uint32_t value)
{for(unsigned i=0;i<4;++i)p[i]=(uint8_t)(value>>(i*8));}
static void fixture(uint8_t *p)
{
    memset(p,0,256);memcpy(p,"0trg",4);put32(p+4,2);
    memcpy(p+8,"r2pa",4);put32(p+12,0x100);put32(p+16,0x1000);
    memcpy(p+20,"pa2r",4);put32(p+24,0x2000);put32(p+28,0x1000);
}
/* ID按little-endian四字符值：TX=0x61703272，RX=0x72326170。 */
static void decode_error(const uint8_t *p,size_t bytes,uint32_t span,int expected)
{
    struct rpm_glink_layout result,saved;memset(&result,0xa7,sizeof(result));memcpy(&saved,&result,sizeof(result));
    assert(rpm_glink_parse_toc(p,bytes,span,&result)==expected);
    assert(!memcmp(&result,&saved,sizeof(result)));
}
int main(void)
{
    uint8_t toc[257];fixture(toc+1);
    struct rpm_glink_layout result;
    assert(rpm_glink_parse_toc(toc+1,256,0x7000,&result)==0);
    assert(result.tx.descriptor_offset==0x100 && result.tx.data_offset==0x108 && result.tx.data_bytes==0x1000);
    assert(result.rx.descriptor_offset==0x2000 && result.rx.data_offset==0x2008 && result.rx.data_bytes==0x1000);
    assert(result.toc_offset==0x6f00 && result.message_ram_bytes==0x7000);
    decode_error(NULL,256,0x7000,RPM_GLINK_INVALID);
    assert(rpm_glink_parse_toc(toc+1,256,0x7000,NULL)==RPM_GLINK_INVALID);
    for(size_t n=0;n<256;++n){uint8_t *shorter=malloc(n?n:1);assert(shorter);memcpy(shorter,toc+1,n);decode_error(shorter,n,0x7000,RPM_GLINK_INVALID);free(shorter);}
    for(unsigned variant=0;variant<15;++variant) {
        uint8_t bytes[256];fixture(bytes);
        switch(variant) {
        case 0:bytes[0]=0;break;case 1:put32(bytes+4,0);break;case 2:put32(bytes+4,21);break;
        case 3:memcpy(bytes+20,bytes+8,4);break;case 4:memset(bytes+20,0,4);break;
        case 5:put32(bytes+12,UINT32_MAX);break;case 6:put32(bytes+12,0x6f00);break;
        case 7:put32(bytes+16,UINT32_MAX);break;case 8:put32(bytes+16,24);break;
        case 9:put32(bytes+12,0x104);break;case 10:put32(bytes+16,0x1004);break;
        case 11:put32(bytes+24,0x108);break;case 12:put32(bytes+24,0x1100);break;
        case 13:put32(bytes+24,0x6ef8);break;default:put32(bytes+24,0x100);break;
        }
        decode_error(bytes,256,0x7000,RPM_GLINK_LAYOUT);
    }
    fixture(toc);put32(toc+4,20);
    assert(rpm_glink_parse_toc(toc,256,0x7000,&result)==0);
    decode_error(toc,256,255,RPM_GLINK_INVALID);decode_error(toc,256,0x7001,RPM_GLINK_INVALID);
    /* 完整枚举小环：用独立数组表示占用单元，核对读/写访问和保留空间。 */
    for(unsigned units=4;units<=24;++units)for(unsigned read=0;read<units;++read)
    for(unsigned write=0;write<units;++write)for(unsigned count=1;count<=units+2;++count) {
        uint8_t occupied[24]={0};unsigned cursor=read,used=0;
        while(cursor!=write){occupied[cursor]=1;++used;cursor=(cursor+1)%units;}
        for(unsigned tx=0;tx<2;++tx) {
            struct rpm_glink_ring_plan output,saved;memset(&output,0xa7,sizeof(output));memcpy(&saved,&output,sizeof(output));
            unsigned free=units-used,available=tx?(free>2?free-2:0):used;
            int expected=count<=available?RPM_GLINK_OK:RPM_GLINK_BUSY;
            int error=tx?rpm_glink_plan_tx(units*8,read*8,write*8,count*8,&output):rpm_glink_plan_rx(units*8,read*8,write*8,count*8,&output);
            assert(error==expected);
            if(error){assert(!memcmp(&output,&saved,sizeof(output)));continue;}
            assert(output.first_offset==(tx?write:read)*8 && output.first_bytes+output.second_bytes==count*8);
            assert(output.first_offset+output.first_bytes<=units*8 && output.second_offset==0);
            assert(output.next_index==(((tx?write:read)+count)%units)*8);
            cursor=tx?write:read;
            for(unsigned n=0;n<count;++n){assert(occupied[cursor]==(tx?0:1));cursor=(cursor+1)%units;}
        }
    }
    for(unsigned variant=0;variant<9;++variant) {
        uint32_t length=64,read=0,write=8,count=8;
        switch(variant){case 0:length=0;break;case 1:length=24;break;case 2:length=65;break;
        case 3:read=64;break;case 4:write=64;break;case 5:read=1;break;case 6:write=1;break;case 7:count=0;break;default:count=1;break;}
        struct rpm_glink_ring_plan out,saved;memset(&out,0xa7,sizeof(out));saved=out;
        assert(rpm_glink_plan_tx(length,read,write,count,&out)==RPM_GLINK_INVALID);
        assert(!memcmp(&out,&saved,sizeof(out)));
        assert(rpm_glink_plan_rx(length,read,write,count,&out)==RPM_GLINK_INVALID);
    }
    struct rpm_glink_ring_plan output;
    assert(rpm_glink_plan_tx(64,0,0,8,NULL)==RPM_GLINK_INVALID);
    assert(rpm_glink_plan_rx(64,0,8,8,NULL)==RPM_GLINK_INVALID);
    assert(rpm_glink_plan_tx(0xfffffff8U,0xfffffff0U,0xffffffe8U,8,&output)==RPM_GLINK_BUSY);
    assert(rpm_glink_plan_rx(0xfffffff8U,0xfffffff0U,8,16,&output)==0 && output.next_index==8);
    puts("PASS RPM GLINK layout: bounded TOC, descriptor-plus-payload bounds, duplicates/overlap rejected, exhaustive independent ring model, alignment/overflow/wrap, reserve16, atomic output, no shared-memory writes");
}
