#include "rpm_glink_toc_capture.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
struct model {
    uint8_t first[256],second[256];uint64_t generation;
    uint32_t mapped_bytes;unsigned calls,reads,barriers,fail_call,change_call;
};
static uint32_t get32(const uint8_t *p)
{return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static void put32(uint8_t *p,uint32_t value)
{for(unsigned i=0;i<4;++i)p[i]=(uint8_t)(value>>(i*8));}
static int fault(struct model *m)
{++m->calls;if(m->calls==m->change_call)++m->generation;return m->calls==m->fail_call;}
static uint64_t generation(void *context)
{struct model *m=context;(void)fault(m);return m->generation;}
static int read32(void *context,uint32_t offset,uint32_t *value)
{
    struct model *m=context;unsigned word=m->reads%64,pass=m->reads/64;
    assert(pass<2 && offset==m->mapped_bytes-256+word*4 && !(offset&3));
    assert(m->barriers==(pass?3:1));
    *value=get32((pass?m->second:m->first)+word*4);++m->reads;return fault(m)?-1:0;
}
static int barrier(void *context)
{struct model *m=context;++m->barriers;return fault(m)?-1:0;}
static const struct rpm_glink_toc_read_ops ops={generation,read32,barrier};
static void setup(struct model *m,uint32_t bytes)
{
    memset(m,0,sizeof(*m));m->generation=17;m->mapped_bytes=bytes;
    put32(m->first,0x67727430);put32(m->first+4,2);
    put32(m->first+8,0x61703272);put32(m->first+12,0);put32(m->first+16,64);
    put32(m->first+20,0x72326170);put32(m->first+24,72);put32(m->first+28,64);
    memcpy(m->second,m->first,256);
}
static int capture(struct model *m,struct rpm_glink_toc_snapshot *snapshot)
{return rpm_glink_capture_toc(m,&ops,17,m->mapped_bytes,snapshot);}
int main(void)
{
    const uint32_t sizes[]={400,512,1024,0x7000,UINT32_MAX-7};unsigned total=0;
    for(unsigned i=0;i<sizeof(sizes)/sizeof(sizes[0]);++i) {
        struct model m;setup(&m,sizes[i]);struct rpm_glink_toc_snapshot snapshot;
        assert(capture(&m,&snapshot)==0 && m.reads==128 && m.barriers==4);
        assert(snapshot.generation==17 && !memcmp(snapshot.raw,m.first,256));
        assert(snapshot.layout.tx.descriptor_offset==0 && snapshot.layout.tx.data_offset==8 && snapshot.layout.tx.data_bytes==64);
        assert(snapshot.layout.rx.descriptor_offset==72 && snapshot.layout.rx.data_offset==80 && snapshot.layout.rx.data_bytes==64);
        assert(snapshot.layout.toc_offset==sizes[i]-256);total=m.calls;
    }
    /* 每个字节不同均拒绝，不只检查魔数和目录中使用的字段。 */
    for(unsigned i=0;i<256;++i) {
        struct model m;setup(&m,0x7000);m.second[i]^=1;
        struct rpm_glink_toc_snapshot result,saved;memset(&result,0xa7,sizeof(result));saved=result;
        assert(capture(&m,&result)==RPM_TOC_CHANGED && m.reads==128);
        assert(!memcmp(&result,&saved,sizeof(result)));
    }
    for(unsigned kind=0;kind<2;++kind)for(unsigned call=1;call<=total;++call) {
        struct model m;setup(&m,0x7000);
        if(kind)m.change_call=call;else m.fail_call=call;
        struct rpm_glink_toc_snapshot result,saved;memset(&result,0xa7,sizeof(result));saved=result;
        int error=capture(&m,&result);
        if(kind)assert(error==RPM_TOC_STALE);
        else assert(error==0 || error==RPM_TOC_IO);
        if(error)assert(!memcmp(&result,&saved,sizeof(result)));
    }
    for(unsigned variant=0;variant<5;++variant) {
        struct model m;setup(&m,0x7000);
        if(variant==0)put32(m.first,0);
        if(variant==1)put32(m.first+4,21);
        if(variant==2)put32(m.first+24,64); /* 重叠。 */
        if(variant==3)put32(m.first+16,0x7000); /* 侵入目录。 */
        if(variant==4)put32(m.first+20,0x61703272); /* 重复TX。 */
        memcpy(m.second,m.first,256);
        struct rpm_glink_toc_snapshot result,saved;memset(&result,0xa7,sizeof(result));saved=result;
        assert(capture(&m,&result)==RPM_TOC_LAYOUT && !memcmp(&result,&saved,sizeof(result)));
    }
    {
        struct model m;setup(&m,256);struct rpm_glink_toc_snapshot result,saved;
        memset(&result,0xa7,sizeof(result));saved=result;
        assert(rpm_glink_capture_toc(&m,&ops,0,0x7000,&result)==RPM_TOC_INVALID && !m.calls);
        assert(rpm_glink_capture_toc(&m,&ops,17,255,&result)==RPM_TOC_INVALID && !m.calls);
        assert(rpm_glink_capture_toc(&m,&ops,17,0x7001,&result)==RPM_TOC_INVALID && !m.calls);
        struct rpm_glink_toc_read_ops invalid=ops;invalid.read32=NULL;
        assert(rpm_glink_capture_toc(&m,&invalid,17,0x7000,&result)==RPM_TOC_INVALID && !m.calls);
        assert(!memcmp(&result,&saved,sizeof(result)));
        assert(capture(&m,&result)==RPM_TOC_LAYOUT); /* 只有目录，无法容纳FIFO。 */
    }
    puts("PASS GLINK TOC capture: real parser, 128 exact32 reads, all256 mutations, callback faults, generation, atomic output, zero writes");
    return 0;
}
