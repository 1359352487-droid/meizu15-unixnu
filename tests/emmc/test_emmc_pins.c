#include "emmc_sdm660_pins.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
struct model {
    struct emmc_pio_host *host;
    uint32_t reg, written;
    unsigned reads,writes,barriers,events;
    unsigned fail_read,fail_write,stuck;
    char trace[8];
};
static int read32(void *context,uint32_t offset,uint32_t *value)
{
    struct model *m=context;assert(offset==0x99a000);
    assert(m->events<sizeof(m->trace));m->trace[m->events++]='R';
    ++m->reads;
    if(m->reads==2) assert(m->writes==1 && m->barriers==1);
    if(m->fail_read==m->reads) {*value=0;return -1;}
    *value=m->reg;return 0;
}
static int write32(void *context,uint32_t offset,uint32_t value)
{
    struct model *m=context;assert(offset==0x99a000);
    assert(m->reads==1 && !m->writes && !m->barriers);
    assert(!m->host->sectors && !m->host->block_addressed);
    m->trace[m->events++]='W';++m->writes;m->written=value;
    if(!m->stuck)m->reg=value;
    return m->fail_write?-1:0;
}
static void barrier(void *context)
{
    struct model *m=context;assert(m->writes==1 && !m->barriers);
    m->trace[m->events++]='B';++m->barriers;
}
static const struct emmc_sdm660_pin_ops ops={read32,write32,barrier};
static struct emmc_pio_host host(struct model *m,uint32_t value)
{
    struct emmc_pio_host h={0};memset(m,0,sizeof(*m));m->reg=value;
    h.sectors=1024;h.block_addressed=1;h.phase=EMMC_PIO_TRANSFER;
    h.last_card_status=0x12345678;h.last_interrupt_status=0x98765432;
    return h;
}
static uint32_t golden(int active)
{
    /* 按各引脚要求独立编码，避免直接复用生产整字常量。 */
    uint32_t clk_drive=active?(16U/2-1):0;
    uint32_t cmd_drive=active?(10U/2-1):0;
    uint32_t data_drive=active?(10U/2-1):0;
    return (0U<<13)|(3U<<11)|(3U<<9)|(1U<<15)|
        (clk_drive<<6)|(cmd_drive<<3)|data_drive;
}
static void unchanged_except_capacity(const struct emmc_pio_host *h,struct emmc_pio_host before)
{ before.sectors=0;before.block_addressed=0;assert(!memcmp(h,&before,sizeof(*h))); }
int main(void)
{
    uint32_t random=0x56781234;
    for(unsigned i=0;i<512;++i) for(unsigned active=0;active<2;++active) {
        random=random*1664525U+1013904223U;
        struct model m;struct emmc_pio_host h=host(&m,random),before=h;
        struct emmc_sdm660_pin_snapshot out;m.host=&h;
        assert(emmc_sdm660_sdcc1_pins_apply(&h,&m,&ops,active?EMMC_SDCC1_ACTIVE:EMMC_SDCC1_SLEEP,&out)==0);
        assert(m.written==((random&~0x1ffffU)|golden((int)active)));
        assert(m.reg==m.written && out.previous_fields==(random&0x1ffffU));
        assert(out.written_fields==golden((int)active) && m.events==4 && !memcmp(m.trace,"RWBR",4));
        unchanged_except_capacity(&h,before);
        /* 恢复只恢复保存字段；其他位取当前值而非旧快照。 */
        uint32_t saved=out.previous_fields,current=(m.reg&0x1ffffU)|((~random)&~0x1ffffU);
        h=host(&m,current);m.host=&h;
        assert(emmc_sdm660_sdcc1_pins_restore(&h,&m,&ops,saved,&out)==0);
        assert(m.reg==((current&~0x1ffffU)|saved));
    }
    for(unsigned variant=0;variant<6;++variant) {
        struct model m;struct emmc_pio_host h=host(&m,0x81234567),before=h;m.host=&h;
        struct emmc_sdm660_pin_snapshot out,saved;memset(&out,0xa7,sizeof(out));saved=out;
        int expected=EMMC_PIO_HOST_ERROR;
        if(variant==0)m.fail_read=1;
        if(variant==1)m.reg=UINT32_MAX;
        if(variant==2)m.fail_write=1;
        if(variant==3)m.fail_read=2;
        if(variant==4){m.stuck=1;expected=EMMC_PINS_VERIFY;}
        if(variant==5){m.reg=golden(1);m.stuck=1;expected=0;}
        assert(emmc_sdm660_sdcc1_pins_apply(&h,&m,&ops,EMMC_SDCC1_ACTIVE,&out)==expected);
        if(expected)assert(!memcmp(&out,&saved,sizeof(out)));
        if(variant<2)assert(!m.writes && !m.barriers && !memcmp(&h,&before,sizeof(h)));
        else unchanged_except_capacity(&h,before);
        assert(m.writes<=1 && m.reads<=2 && m.barriers<=1);
    }
    for(unsigned variant=0;variant<8;++variant) {
        struct model m;struct emmc_pio_host h=host(&m,0),before=h;m.host=&h;
        struct emmc_sdm660_pin_ops broken=ops;
        const struct emmc_sdm660_pin_ops *callbacks=&broken;
        struct emmc_pio_host *pointer=&h;
        struct emmc_sdm660_pin_snapshot out,saved,*output=&out;
        memset(&out,0xa7,sizeof(out));saved=out;
        enum emmc_sdm660_pin_state state=EMMC_SDCC1_ACTIVE;
        switch(variant){case 0:pointer=NULL;break;case 1:callbacks=NULL;break;
        case 2:broken.read32=NULL;break;case 3:broken.write32=NULL;break;
        case 4:broken.barrier=NULL;break;case 5:output=NULL;break;
        case 6:state=(enum emmc_sdm660_pin_state)-1;break;default:state=(enum emmc_sdm660_pin_state)2;break;}
        assert(emmc_sdm660_sdcc1_pins_apply(pointer,&m,callbacks,state,output)==EMMC_PIO_INVALID);
        assert(!m.events && !memcmp(&h,&before,sizeof(h)) && !memcmp(&out,&saved,sizeof(out)));
    }
    {
        struct model m;struct emmc_pio_host h=host(&m,0),before=h;m.host=&h;
        struct emmc_sdm660_pin_snapshot out;
        assert(emmc_sdm660_sdcc1_pins_restore(&h,&m,&ops,0x20000,&out)==EMMC_PIO_INVALID);
        assert(!m.events && !memcmp(&h,&before,sizeof(h)));
    }
    puts("PASS actual SDCC1 pins: independent per-pin encoding, masked shared-register apply/restore, capacity invalidated before write, ordered readback, snapshot output atomic on error, no clock/power/card command");
}
