/* 一次性VERSION探针联合真实目录/帧实现，覆盖有副作用错误及禁止重置/ACK/电源写。 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "rpm_version_once.h"
static uint8_t memory[0x7000],original[0x7000];
static unsigned callbacks,fail_at,writes,notifies,delays,scenario,post_checks;
static uint32_t addresses[4],contents[4];static uint64_t clock_value;
static unsigned callback_total,success_cases;
static uint32_t rd32(uint32_t off){uint32_t v;memcpy(&v,memory+off,4);return v;}
static void wr32(uint32_t off,uint32_t v){memcpy(memory+off,&v,4);}
static int fail(void){++callbacks;return fail_at && callbacks==fail_at;}
static int read32(void *ctx,uint32_t off,uint32_t *v)
{
    assert(ctx==memory && !(off&3));
    assert((off>=0x6f00 && off<=0x6ffc) || off==0x200 || off==0x204 || off==0x900 || off==0x904 ||
        off==0x208 || off==0x20c || off==0x908 || off==0x90c);
    if(fail())return -1;
    *v=rd32(off);
    if(off==0x6f00){
        ++post_checks;
        if(scenario==2 && post_checks==2)*v^=1;
        if(scenario==3 && post_checks==3)*v^=1;
        if(scenario==4 && post_checks==4)*v^=1;
    }
    if(scenario==5 && off==0x208 && writes==2)*v^=1;
    if(scenario==6 && off==0x204 && writes==3)*v=16;
    /* 在已取完应答后改变四索引，必须在末尾复核中拒绝。 */
    if(notifies && off==0x90c) {
        if(scenario==26)wr32(0x204,16);
        if(scenario==27)wr32(0x200,16);
        if(scenario==28)wr32(0x900,8);
        if(scenario==29)wr32(0x904,0);
        if(scenario==30)clock_value+=5000;
    }
    return 0;
}
static int write32(void *ctx,uint32_t off,uint32_t value)
{
    assert(ctx==memory && writes<3);
    const uint32_t expected_addresses[]={0x208,0x20c,0x204};
    const uint32_t expected_contents[]={0x00010000,0,8};
    assert(off==expected_addresses[writes] && value==expected_contents[writes]);
    addresses[writes]=off;contents[writes++]=value;
    wr32(off,value);return fail()?-1:0; /* 故障可在写发生后报告，不能按零副作用处理。 */
}
static int barrier(void *ctx){assert(ctx==memory);return fail()?-1:0;}
static int notify(void *ctx)
{
    assert(ctx==memory && writes==3 && notifies==0 && rd32(0x204)==8);
    ++notifies;
    if(scenario!=1 && scenario!=7) {
        wr32(0x200,8);wr32(0x904,8);
        wr32(0x908,scenario==8?0x00010009:scenario==9?0x00020001:scenario==10?0x00010000:0x00010001);
        wr32(0x90c,scenario==10?4:scenario==11?4:0);
    }
    if(scenario==12)wr32(0x900,8);
    if(scenario==13)wr32(0x904,1784);
    if(scenario==14)wr32(0x904,1);
    if(scenario==15)wr32(0x204,16);
    if(scenario==16)wr32(0x200,16);
    return fail()?-1:0;
}
static uint64_t now_us(void *ctx){assert(ctx==memory);return clock_value;}
static void delay_us(void *ctx,uint32_t n)
{assert(ctx==memory && n>0 && n<=1000 && delays<2001);++delays;if(scenario!=7)clock_value+=n;}
static const struct rpm_version_once_ops ops={read32,write32,barrier,notify,now_us,delay_us};
static void reset(void)
{
    memset(memory,0,sizeof(memory));callbacks=writes=notifies=delays=post_checks=0;clock_value=100;
    memset(addresses,0,sizeof(addresses));memset(contents,0,sizeof(contents));
    wr32(0x6f00,0x67727430);wr32(0x6f04,2);
    wr32(0x6f08,0x61703272);wr32(0x6f0c,0x200);wr32(0x6f10,0x6f8);
    wr32(0x6f14,0x72326170);wr32(0x6f18,0x900);wr32(0x6f1c,0x6f8);
    if(scenario==17)wr32(0x6f00,0);
    if(scenario==18)wr32(0x6f04,21);
    if(scenario==19)wr32(0x6f0c,0x1200);
    if(scenario==20)wr32(0x6f18,0x200);
    if(scenario==21)wr32(0x200,8);
    if(scenario==22)wr32(0x204,8);
    if(scenario==23)wr32(0x900,8);
    if(scenario==24)wr32(0x904,8);
    if(scenario==25)wr32(0x200,1784);
    memcpy(original,memory,sizeof(memory));
}
static void verify_writes(const struct rpm_version_once_report *r)
{
    assert(writes==r->data_write_attempts+r->head_write_attempts && notifies==r->notify_attempts);
    assert(r->data_write_attempts<=2 && r->head_write_attempts<=1 && r->notify_attempts<=1);
    assert(r->side_effects_possible==(writes!=0));
    for(unsigned off=0;off<sizeof(memory);off++) {
        unsigned allowed=0;
        for(unsigned i=0;i<writes;i++)if(off>=addresses[i] && off<addresses[i]+4)allowed=1;
        if(notifies && ((off>=0x200&&off<0x204)||(off>=0x204&&off<0x208)||
            (off>=0x900&&off<0x90c+4)))allowed=1; /* 这些改变由模拟对端注入，非模块写入。 */
        if(!allowed)assert(memory[off]==original[off]);
    }
    assert(delays<=2001);
}
int main(void)
{
    unsigned cases=0;scenario=0;fail_at=0;reset();
    struct rpm_version_once_report r;
    assert(rpm_version_once(memory,&ops,5000,&r)==0);
    callback_total=callbacks;assert(r.stage==7 && r.peer_control_observed && r.peer_command==1 && r.peer_features==0);
    assert(writes==3 && notifies==1 && rd32(0x900)==0 && r.head_readback_ok);verify_writes(&r);++cases;
    for(unsigned fault=1;fault<=callback_total;fault++){
        scenario=0;fail_at=fault;reset();int error=rpm_version_once(memory,&ops,5000,&r);
        assert(error==RPM_VONCE_IO && callbacks==fault && !r.peer_control_observed);
        verify_writes(&r);++cases;
    }
    for(scenario=1;scenario<=30;scenario++) {
        fail_at=0;reset();int error=rpm_version_once(memory,&ops,5000,&r);
        if(scenario==10){assert(!error && r.peer_control_observed && r.peer_command==0 && r.peer_features==4);++success_cases;}
        else if(scenario==1 || scenario==7 || scenario==30)assert(error==RPM_VONCE_TIMEOUT);
        else if(scenario==2 || scenario==3 || scenario==4 || (scenario>=17 && scenario<=20))assert(error==RPM_VONCE_TOC);
        else if(scenario==8 || scenario==9 || scenario==11)assert(error==RPM_VONCE_PROTOCOL);
        else assert(error==RPM_VONCE_STATE);
        if((scenario>=17 && scenario<=25) || scenario==2)assert(writes==0 && notifies==0);
        verify_writes(&r);++cases;
    }
    scenario=0;fail_at=0;reset();struct rpm_version_once_report saved;memset(&r,0xa5,sizeof(r));saved=r;
    assert(rpm_version_once(memory,&ops,0,&r)==RPM_VONCE_INVALID && !memcmp(&r,&saved,sizeof(r)) && !callbacks);
    assert(rpm_version_once(memory,&ops,2000001,&r)==RPM_VONCE_INVALID && !callbacks);
    assert(rpm_version_once(memory,NULL,5000,&r)==RPM_VONCE_INVALID && !callbacks);
    for(unsigned n=0;n<6;n++) {
        struct rpm_version_once_ops bad=ops;
        switch(n){case 0:bad.read32=NULL;break;case 1:bad.write32=NULL;break;case 2:bad.barrier=NULL;break;
            case 3:bad.notify=NULL;break;case 4:bad.now_us=NULL;break;case 5:bad.delay_us=NULL;break;}
        assert(rpm_version_once(memory,&bad,5000,&r)==RPM_VONCE_INVALID && !callbacks);
    }
    assert(success_cases==1);
    printf("PASS VERSION once: %u execution cases including each callback failure; exact 8-byte VERSION, at most 3 local MMIO writes/one notify, no RX consume/ACK/power, TOC/index/time bounds\n",cases);
    return 0;
}
