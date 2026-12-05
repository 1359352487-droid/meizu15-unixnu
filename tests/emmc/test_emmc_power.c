#include "emmc_sdm660_power.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
struct model {
    struct emmc_pio_host *host;
    uint8_t status,captured,new_bits;
    unsigned reads,writes,barriers,delays,clear_after,fail_read,fail_write,sentinel_read;
    uint32_t elapsed;
};
static int read8(void *context,uint16_t offset,uint8_t *value)
{
    struct model *m=context;assert(offset==0x240);
    ++m->reads;
    if(m->reads>1)assert(m->barriers==m->writes && m->delays==m->writes);
    if(m->fail_read==m->reads){*value=0;return -1;}
    if(m->sentinel_read==m->reads){*value=0xff;return 0;}
    *value=m->status;return 0;
}
static int write8(void *context,uint16_t offset,uint8_t value)
{
    struct model *m=context;assert(offset==0x248 && value==m->captured && value && !(value&0xf0));
    assert(!m->host->sectors && !m->host->block_addressed);
    assert(m->reads==m->writes+1 && m->barriers==m->writes && m->delays==m->writes);
    ++m->writes;
    m->status|=m->new_bits;
    if(m->writes>=m->clear_after)m->status&=(uint8_t)~value;
    return m->fail_write==m->writes?-1:0;
}
static void barrier(void *context)
{struct model *m=context;assert(m->barriers+1==m->writes);++m->barriers;}
static void delay(void *context,uint32_t duration)
{struct model *m=context;assert(duration==10 && m->barriers==m->writes && m->delays+1==m->writes);++m->delays;m->elapsed+=duration;}
static const struct emmc_sdm660_power_ops ops={read8,write8,barrier,delay};
static struct emmc_pio_host host(struct model *m,uint8_t captured)
{
    struct emmc_pio_host h={0};memset(m,0,sizeof(*m));m->status=captured;m->captured=captured;m->clear_after=1;
    h.sectors=4096;h.block_addressed=1;h.phase=EMMC_PIO_TRANSFER;h.last_card_status=0x13572468;
    return h;
}
static void invalidated(const struct emmc_pio_host *h,struct emmc_pio_host before)
{before.sectors=0;before.block_addressed=0;assert(!memcmp(h,&before,sizeof(*h)));}
int main(void)
{
    /* 所有捕获组合、首脉冲丢失、成功边界和迟到的新请求。 */
    for(unsigned mask=1;mask<16;++mask)for(unsigned completes=1;completes<=10;++completes) {
        struct model m;struct emmc_pio_host h=host(&m,(uint8_t)mask),before=h;m.host=&h;
        struct emmc_sdm660_power_clear_report report;
        m.clear_after=completes;m.new_bits=(uint8_t)(~mask&15);
        assert(emmc_sdm660_power_clear_captured(&h,&m,&ops,(uint8_t)mask,&report)==0);
        assert(m.writes==completes && m.reads==completes+1 && m.elapsed==completes*10);
        assert(report.initial_status==mask && report.last_status==m.new_bits && report.writes_issued==completes && report.captured_bits_cleared==1);
        invalidated(&h,before);
    }
    for(unsigned variant=0;variant<7;++variant) {
        struct model m;struct emmc_pio_host h=host(&m,2),before=h;m.host=&h;
        struct emmc_sdm660_power_clear_report report,saved;memset(&report,0xa7,sizeof(report));saved=report;
        int expected=EMMC_PIO_HOST_ERROR;
        if(variant==0)m.fail_read=1;
        if(variant==1)m.sentinel_read=1;
        if(variant==2)m.fail_write=1;
        if(variant==3)m.fail_read=2;
        if(variant==4)m.sentinel_read=2;
        if(variant==5){m.clear_after=11;expected=EMMC_PIO_TIMEOUT;}
        if(variant==6){m.status=4;expected=0;}
        assert(emmc_sdm660_power_clear_captured(&h,&m,&ops,2,&report)==expected);
        if(variant<2)assert(!m.writes && !memcmp(&report,&saved,sizeof(report)) && !memcmp(&h,&before,sizeof(h)));
        else if(variant==6)assert(!m.writes && report.captured_bits_cleared && report.last_status==4 && !memcmp(&h,&before,sizeof(h)));
        else {
            invalidated(&h,before);assert(report.initial_status==2 && report.last_status==2 && !report.captured_bits_cleared);
            assert(report.writes_issued==m.writes);
        }
        if(variant==5)assert(m.writes==10 && m.reads==11 && m.elapsed==100);
    }
    /* 每次捕获之后都可能失败，报告保留已尝试的写次数。 */
    for(unsigned fails=1;fails<=10;++fails) {
        struct model m;struct emmc_pio_host h=host(&m,1);m.host=&h;m.clear_after=11;m.fail_write=fails;
        struct emmc_sdm660_power_clear_report report;
        assert(emmc_sdm660_power_clear_captured(&h,&m,&ops,1,&report)==EMMC_PIO_HOST_ERROR);
        assert(report.writes_issued==fails && m.writes==fails && !report.captured_bits_cleared);
    }
    for(unsigned variant=0;variant<7;++variant) {
        struct model m;struct emmc_pio_host h=host(&m,2),before=h;m.host=&h;
        struct emmc_sdm660_power_ops broken=ops;const struct emmc_sdm660_power_ops *callbacks=&broken;
        struct emmc_pio_host *pointer=&h;
        struct emmc_sdm660_power_clear_report report,saved,*output=&report;memset(&report,0xa7,sizeof(report));saved=report;
        switch(variant){case 0:pointer=NULL;break;case 1:callbacks=NULL;break;case 2:broken.read8=NULL;break;case 3:broken.write8=NULL;break;case 4:broken.barrier=NULL;break;case 5:broken.delay_us=NULL;break;default:output=NULL;break;}
        assert(emmc_sdm660_power_clear_captured(pointer,&m,callbacks,2,output)==EMMC_PIO_INVALID);
        assert(!m.reads && !m.writes && !memcmp(&h,&before,sizeof(h)) && !memcmp(&report,&saved,sizeof(report)));
    }
    for(unsigned mask=0;mask<=255;++mask)if(!mask || (mask&0xf0)) {
        struct model m;struct emmc_pio_host h=host(&m,2);m.host=&h;struct emmc_sdm660_power_clear_report report;
        assert(emmc_sdm660_power_clear_captured(&h,&m,&ops,(uint8_t)mask,&report)==EMMC_PIO_INVALID);
        assert(!m.reads && !m.writes);
    }
    puts("PASS actual v5 power clear: 8-bit STATUS/CLEAR only, captured mask preserved, new requests retained, 10-attempt bound, barriers and 10us delays, pre-write capacity invalidation, partial failure reports, no power success ACK");
}
