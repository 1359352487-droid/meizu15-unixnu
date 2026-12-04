#include "emmc_gpt.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <zlib.h>

static uint8_t disk[256*512], golden[256*512];
struct model {
    uint32_t argument, words, commands, reads, error_lba;
    uint64_t time;
    int active, late_error;
};
static uint32_t read32(void *context, uint16_t offset)
{
    struct model *m=context;
    if (offset==0x24) return 0;
    if (offset==0x30) {
        assert(m->active);
        if (m->argument==m->error_lba && (!m->late_error || m->words==128)) return 0x8000;
        return 0x23;
    }
    if (offset==0x10) return 0;
    assert(offset==0x20 && m->active && m->words<128 && m->argument<256);
    const uint8_t *p=disk+m->argument*512+m->words++*4;
    return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
}
static void write16(void *context, uint16_t offset, uint16_t value)
{
    struct model *m=context;
    if (offset==0x04) { assert(value==512); return; }
    if (offset==0x06) { assert(value==1); return; }
    if (offset==0x0c) { assert(value==0x10); return; }
    assert(offset==0x0e && value==0x113a && m->argument<256);
    m->active=1; m->words=0; ++m->commands;
}
static void write32(void *context, uint16_t offset, uint32_t value)
{
    struct model *m=context;
    if (offset==0x08) { m->argument=value; return; }
    assert(offset==0x30 && (value==0xffff8023 || value==1 || value==0x20 || value==2));
    if (value==2) { assert(m->words==128); m->active=0; ++m->reads; }
}
static uint64_t now(void *context) { return ((struct model *)context)->time++; }
static void delay(void *context, uint32_t duration) { ((struct model *)context)->time+=duration; }
static const struct emmc_pio_ops ops={read32,write16,write32,now,delay};
static struct emmc_pio_host host(struct model *m)
{
    struct emmc_pio_host h={0}; memset(m,0,sizeof(*m)); m->error_lba=UINT32_MAX;
    h.ops=&ops; h.context=m; h.sectors=256; h.block_addressed=1;
    h.command_timeout_us=100; h.data_timeout_us=100; h.poll_interval_us=1;
    return h;
}
static void put32(uint8_t *p,uint32_t value)
{ for(unsigned i=0;i<4;++i) p[i]=(uint8_t)(value>>(8*i)); }
static void put64(uint8_t *p,uint64_t value)
{ for(unsigned i=0;i<8;++i) p[i]=(uint8_t)(value>>(8*i)); }
static void header_crc(uint8_t *h)
{ put32(h+16,0);put32(h+16,(uint32_t)crc32(0,h,92)); }
static void reset_disk(void) { memcpy(disk,golden,sizeof(disk)); }
static void arrays_crc(uint32_t count,uint32_t size)
{
    uint32_t crc=(uint32_t)crc32(0,disk+2*512,count*size);
    memcpy(disk+223*512,disk+2*512,count*size);
    for(unsigned i=0;i<2;++i) {
        uint8_t *h=disk+(i?255:1)*512;
        put32(h+80,count);put32(h+84,size);put32(h+88,crc);header_crc(h);
    }
}
static void attempt(uint32_t index,int expected)
{
    struct model m;struct emmc_pio_host h=host(&m);
    struct emmc_gpt_partition out,saved;
    memset(&out,0xa5,sizeof(out));memcpy(&saved,&out,sizeof(out));
    assert(emmc_gpt_read_verified_partition(&h,index,&out)==expected);
    assert(m.commands<=72 && m.commands==m.reads);
    if(expected) assert(!memcmp(&out,&saved,sizeof(out)));
    else { assert(out.index==index);assert(out.first_lba<=out.last_lba); }
}
int main(void)
{
    FILE *f=fopen("tests/emmc/gpt-fixture.bin","rb");assert(f);
    assert(fread(golden,1,sizeof(golden),f)==sizeof(golden));assert(fclose(f)==0);
    reset_disk();
    struct model m;struct emmc_pio_host h=host(&m);
    struct emmc_gpt_partition out,saved;
    assert(emmc_gpt_read_verified_partition(&h,4,&out)==0);
    const uint8_t apfs[]={0xef,0x57,0x34,0x7c,0,0,0xaa,0x11,0xaa,0x11,0,0x30,0x65,0x43,0xec,0xac};
    assert(out.first_lba==40 && out.last_lba==60 && out.index==4);
    assert(out.attributes==UINT64_C(0x1000000000000000));
    assert(!memcmp(out.type_guid,apfs,16) && out.name[0]==0x7cfb && out.name[1]==0x7edf);
    attempt(1,0);attempt(128,0);attempt(5,EMMC_GPT_NOT_FOUND);attempt(129,EMMC_PIO_INVALID);
    /* 输入错误在任何控制器访问前返回，且输出原样保留。 */
    memset(&out,0xa5,sizeof(out));memcpy(&saved,&out,sizeof(out));h=host(&m);
    assert(emmc_gpt_read_verified_partition(NULL,4,&out)==EMMC_PIO_INVALID);
    assert(emmc_gpt_read_verified_partition(&h,0,&out)==EMMC_PIO_INVALID);
    assert(emmc_gpt_read_verified_partition(&h,4,NULL)==EMMC_PIO_INVALID);
    h.sectors=0;assert(emmc_gpt_read_verified_partition(&h,4,&out)==EMMC_PIO_INVALID);
    h.sectors=(uint64_t)UINT32_MAX+2;assert(emmc_gpt_read_verified_partition(&h,4,&out)==EMMC_GPT_UNSUPPORTED);
    assert(!m.commands && !memcmp(&out,&saved,sizeof(out)));
    /* 保护MBR的签名、范围及混合布局。 */
    for(unsigned variant=0;variant<5;++variant) {
        reset_disk();int expected=EMMC_GPT_FORMAT;
        if(variant==0) disk[510]=0;
        if(variant==1) {disk[450]=0x83;expected=EMMC_GPT_UNSUPPORTED;}
        if(variant==2) put32(disk+454,2);
        if(variant==3) put32(disk+458,254);
        if(variant==4) {disk[466]=0x83;expected=EMMC_GPT_UNSUPPORTED;}
        attempt(4,expected);
    }
    /* 对主、备头分别进行CRC或结构破坏；结构用独立zlib重新签CRC。 */
    for(unsigned side=0;side<2;++side) for(unsigned variant=0;variant<18;++variant) {
        reset_disk();uint8_t *p=disk+(side?255:1)*512;int expected=EMMC_GPT_FORMAT;
        switch(variant) {
        case 0:p[0]^=1;break;case 1:put32(p+8,0x20000);expected=EMMC_GPT_UNSUPPORTED;break;
        case 2:put32(p+12,91);break;case 3:p[16]^=1;break;
        case 4:put32(p+20,1);break;case 5:put64(p+24,4);break;
        case 6:put64(p+32,4);break;case 7:put64(p+40,0);break;
        case 8:put64(p+48,255);break;case 9:memset(p+56,0,16);break;
        case 10:put64(p+72,UINT64_MAX);break;case 11:put64(p+72,40);break;
        case 12:put32(p+80,0);break;case 13:put32(p+84,192);break;
        case 14:put32(p+80,4097);expected=EMMC_GPT_UNSUPPORTED;break;
        case 15:put32(p+84,8192);expected=EMMC_GPT_UNSUPPORTED;break;
        case 16:put32(p+80,4096);put32(p+84,4096);expected=EMMC_GPT_UNSUPPORTED;break;
        default:p[56]^=1;break;
        }
        if(variant!=3) header_crc(p);
        attempt(4,expected);
    }
    for(unsigned side=0;side<2;++side) {
        reset_disk();disk[(side?223:2)*512+1200]^=1;attempt(4,EMMC_GPT_FORMAT);
    }
    /* 有效CRC也不能放过超界、目标重叠、重复GUID或坏的非目标条目。 */
    for(unsigned variant=0;variant<6;++variant) {
        reset_disk();uint8_t *p=disk+2*512+3*128;
        if(variant==0) put64(p+32,33);
        if(variant==1) put64(p+40,223);
        if(variant==2) put64(p+40,39);
        if(variant==3) {put64(p+32,85);put64(p+40,95);}
        if(variant==4) memcpy(p+16,disk+2*512+16,16);
        if(variant==5) put64(disk+2*512+40,255);
        arrays_crc(128,128);attempt(4,EMMC_GPT_FORMAT);
    }
    /* 多种合法条目长度，以及最后一个扇区的非数组填充。 */
    const unsigned sizes[]={256,512,4096};
    for(unsigned n=0;n<3;++n) {
        reset_disk();uint8_t target[128];memcpy(target,disk+2*512+384,128);
        memset(disk+2*512,0,16384);memcpy(disk+2*512+sizes[n],target,128);
        arrays_crc(2,sizes[n]);attempt(2,0);
    }
    reset_disk();arrays_crc(5,128);
    memset(disk+2*512+640,0x17,384);memset(disk+223*512+640,0x29,384);attempt(4,0);
    /* 读失败涵盖两头、目标预读、两数组中途和数据已读后的错误。 */
    const unsigned failures[]={0,1,255,2,15,223,240};
    for(unsigned i=0;i<sizeof(failures)/sizeof(failures[0]);++i) for(unsigned late=0;late<2;++late) {
        reset_disk();h=host(&m);m.error_lba=failures[i];m.late_error=(int)late;
        memset(&out,0xa5,sizeof(out));memcpy(&saved,&out,sizeof(out));
        assert(emmc_gpt_read_verified_partition(&h,4,&out)==EMMC_PIO_HOST_ERROR);
        assert(!memcmp(&out,&saved,sizeof(out)));
    }
    /* 有界畸形介质回归：失败必须原子，成功仍需得到原目标。 */
    uint32_t random=0x93875;
    for(unsigned i=0;i<512;++i) {
        reset_disk();random=random*1664525U+1013904223U;
        unsigned at=random%sizeof(disk);disk[at]^=(uint8_t)(1U<<(i%8));h=host(&m);
        memset(&out,0xa5,sizeof(out));memcpy(&saved,&out,sizeof(out));
        int error=emmc_gpt_read_verified_partition(&h,4,&out);
        if(error) assert(!memcmp(&out,&saved,sizeof(out)));
        else assert(out.first_lba==40 && out.last_lba==60 && !memcmp(out.type_guid,apfs,16));
        assert(m.commands<=72);
    }
    puts("PASS actual GPT-to-PIO: independent CRC fixture, primary/backup headers and arrays, GUID/name/ranges, target overlap/duplicate rejection, extended entries, partial final sector, transport errors, atomic outputs, bounded malformed media, CMD17 only");
}
