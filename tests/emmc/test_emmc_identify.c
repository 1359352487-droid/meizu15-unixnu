/* SPDX-License-Identifier: MIT */
#include "emmc_identify.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

_Static_assert(sizeof(struct emmc_card_info) == 48, "card-info layout");

struct model {
    struct emmc_pio_host *host;
    uint64_t time, reset_at, power_ready_at;
    uint32_t argument, raw_response[4], sectors, voltages, access_mode, csd_word;
    uint32_t command_latency, crc_delay;
    uint16_t rca;
    unsigned stage, last_command, issued, ack, fifo, reads, writes, power_count;
    unsigned power_ready_after, status_count, status_transient, status_busy;
    unsigned count, commands[4096];
    unsigned error_command;
    int frozen, initial_busy, never_power, never_status, bad_state;
    int host_error, card_error, data_error, transfer_timeout, final_error;
    uint8_t revision, structure, sector_size, partition;
};

static struct model normal_model(void)
{
    struct model m;
    memset(&m,0,sizeof(m));
    m.rca=0xfffe;
    m.voltages=0x00ff8000;
    m.access_mode=0x40000000;
    m.sectors=0x08000000; /* 64 GiB in 512-byte sectors. */
    m.csd_word=0xd0000000; /* CSD structure3 and SPEC_VERS4. */
    m.revision=8;m.structure=2;m.power_ready_after=3;m.crc_delay=8;
    return m;
}

static void issue(struct model *m,uint16_t command)
{
    unsigned index=command>>8;
    assert(m->count<4096);
    m->commands[m->count++]=index;m->last_command=index;m->issued=1;m->ack=0;m->fifo=0;
    memset(m->raw_response,0,sizeof(m->raw_response));
    assert(index==17 || m->host->sectors==0);
    if (index==0) {
        assert(command==0 && !m->argument && m->stage==0);
        m->reset_at=m->time;m->stage=1;
    } else if (index==1) {
        assert(command==0x0102 && m->stage==1 && m->argument==(0x00ff8000U|0x40000000U));
        assert(m->time-m->reset_at>=2000);
        ++m->power_count;m->time+=m->command_latency;
        m->raw_response[0]=m->voltages|m->access_mode;
        if (!m->never_power && m->power_count>=m->power_ready_after) {
            m->raw_response[0]|=0x80000000U;m->power_ready_at=m->time;m->stage=2;
        }
    } else if (index==2) {
        assert(command==0x0209 && !m->argument && m->stage==2);
        assert(m->time-m->power_ready_at>=m->crc_delay);
        /* SDHCI registers carrying golden CID 15123456 789abcde 01234567 89abcd00. */
        m->raw_response[0]=0x6789abcd;m->raw_response[1]=0xde012345;
        m->raw_response[2]=0x56789abc;m->raw_response[3]=0x00151234;m->stage=3;
    } else if (index==3) {
        assert(command==0x031a && m->argument==((uint32_t)m->rca<<16) && m->stage==3);
        m->raw_response[0]=0x500;m->stage=4;
    } else if (index==9) {
        assert(command==0x0909 && m->argument==((uint32_t)m->rca<<16) && m->stage==4);
        m->raw_response[3]=m->csd_word>>8;m->stage=5;
    } else if (index==7) {
        assert(command==0x071a && m->argument==((uint32_t)m->rca<<16) && m->stage==5);
        m->raw_response[0]=0x700;m->stage=6;
    } else if (index==13) {
        assert(command==0x0d1a && m->argument==((uint32_t)m->rca<<16));
        assert(m->stage==6 || m->stage==8);
        ++m->status_count;
        if (m->bad_state) m->raw_response[0]=0x100;
        else if (m->never_status) m->raw_response[0]=0x800;
        else if (m->status_transient) {--m->status_transient;m->raw_response[0]=0x800;}
        else {m->raw_response[0]=0x900;if(m->stage==8)m->stage=9;}
        if (m->final_error && m->stage>=8)m->raw_response[0]=1U<<22;
    } else if (index==8) {
        assert(command==0x083a && !m->argument && m->stage==6);
        assert(m->raw_response[0]==0);m->raw_response[0]=0x900;m->stage=7;
    } else {
        assert(index==17 && command==0x113a && m->stage==9);
        assert(m->host->sectors==m->sectors && m->host->block_addressed==1);
        assert(m->argument==m->sectors-1U);m->raw_response[0]=0x900;m->stage=10;
    }
    if (m->card_error && index==m->error_command)m->raw_response[0]=1U<<22;
}

static uint8_t ext_byte(const struct model *m,unsigned at)
{
    if (at==61)return m->sector_size;
    if (at==179)return m->partition;
    if (at==192)return m->revision;
    if (at==194)return m->structure;
    if (at>=212 && at<=215)return (uint8_t)(m->sectors>>(8U*(at-212U)));
    return 0;
}

static uint32_t read32(void *context,uint16_t offset)
{
    struct model *m=context;++m->reads;assert(m->reads<1000000);
    if (offset==0x24) {
        if (m->initial_busy)return 1;
        if (m->stage==6 && m->status_busy) {--m->status_busy;return 2;}
        return 0;
    }
    if (offset>=0x10 && offset<=0x1c && !(offset&3)) {
        assert(m->ack);return m->raw_response[(offset-0x10)/4];
    }
    if (offset==0x20) {
        uint32_t word=0;unsigned i,first=4U*m->fifo++;
        assert(m->ack && m->fifo<=128 && (m->last_command==8 || m->last_command==17));
        for(i=0;i<4;++i) {
            uint8_t b=m->last_command==8 ? ext_byte(m,first+i) : (uint8_t)(0x71U+first+i);
            word|=(uint32_t)b<<(8U*i);
        }
        return word;
    }
    assert(offset==0x30);
    if (!m->issued)return 0x40;
    if (!m->ack) {
        if (m->host_error && m->last_command==m->error_command)return 0x40U|1U|(1U<<17);
        return 0x40U|1U;
    }
    assert(m->last_command==8 || m->last_command==17);
    if (m->data_error && m->last_command==8 && m->fifo>=64)return 0x40U|(1U<<21);
    if (m->fifo<128)return 0x40U|0x20U;
    if (m->transfer_timeout)return 0x40U;
    if (m->last_command==8)m->stage=8;
    return 0x40U|2U;
}

static void write16(void *context,uint16_t offset,uint16_t value)
{
    struct model *m=context;++m->writes;
    assert(offset==0x04 || offset==0x06 || offset==0x0c || offset==0x0e);
    if (offset==0x04)assert(value==512);
    if (offset==0x06)assert(value==1);
    if (offset==0x0c)assert(value==0 || value==0x10);
    if (offset==0x0e)issue(m,value);
}

static void write32(void *context,uint16_t offset,uint32_t value)
{
    struct model *m=context;++m->writes;
    assert(offset==0x08 || offset==0x30);
    if (offset==0x08)m->argument=value;
    else {
        assert(!(value&0x40U));
        if (value==1 && m->issued)m->ack=1;
        else if (value!=2 && value!=0x20)m->issued=0;
    }
}
static uint64_t now_us(void *context)
{struct model *m=context;return m->frozen?0:m->time;}
static void delay_us(void *context,uint32_t duration)
{((struct model *)context)->time+=duration;}
static const struct emmc_pio_ops ops={read32,write16,write32,now_us,delay_us};
static struct emmc_pio_host make_host(struct model *m)
{
    struct emmc_pio_host h;
    memset(&h,0,sizeof(h));h.ops=&ops;h.context=m;h.sectors=123;h.block_addressed=1;
    h.command_timeout_us=50;h.data_timeout_us=50;h.poll_interval_us=5;
    return h;
}
static struct emmc_identify_options options(void)
{
    struct emmc_identify_options o={0x00ff8000,400000,1000000,5000,0xfffe};return o;
}

static void success_cases(void)
{
    unsigned variant;
    for(variant=0;variant<8;++variant) {
        struct model m=normal_model();struct emmc_pio_host h=make_host(&m);
        struct emmc_identify_options o=options();struct emmc_card_info info;
        uint8_t data[512];unsigned i,commands_before;
        m.host=&h;
        if(variant==1)m.time=UINT64_MAX-5000;
        if(variant==2)m.revision=9; /* Forward-compatible EXT_CSD revision. */
        if(variant==3)m.partition=0x48; /* Boot configuration with user area selected. */
        if(variant==4){m.status_busy=2;m.status_transient=1;}
        if(variant==5){o.identification_clock_hz=100000;m.crc_delay=30;}
        if(variant==6)m.sectors=UINT32_MAX;
        if(variant==7){m.revision=5;m.sector_size=1;} /* Field61 is not defined before rev6. */
        assert(emmc_identify_card(&h,&o,&info)==EMMC_PIO_OK);
        assert(m.stage==9 && info.sectors==m.sectors && h.sectors==m.sectors);
        assert(info.rca==0xfffe && info.ext_csd_revision==m.revision && info.csd_structure==3);
        assert(info.cid[0]==0x15123456 && info.cid[1]==0x789abcde);
        assert(info.cid[2]==0x01234567 && info.cid[3]==0x89abcd00 && info.csd[0]==0xd0000000);
        assert(info.ocr==(0x80000000U|m.access_mode|m.voltages));
        assert(h.command_timeout_us==50 && h.data_timeout_us==50);
        assert(emmc_pio_read512(&h,info.sectors-1,data,sizeof(data))==EMMC_PIO_OK);
        for(i=0;i<512;++i)assert(data[i]==(uint8_t)(0x71U+i));
        commands_before=m.count;
        assert(emmc_pio_read512(&h,info.sectors,data,sizeof(data))==EMMC_PIO_INVALID);
        assert(m.count==commands_before);
    }
}

static void rejection_cases(void)
{
    unsigned variant;
    for(variant=0;variant<17;++variant) {
        struct model m=normal_model();struct emmc_pio_host h=make_host(&m);
        struct emmc_identify_options o=options();struct emmc_card_info info,before;
        int expected=EMMC_IDENTIFY_UNSUPPORTED;m.host=&h;
        memset(&info,0xa5,sizeof(info));before=info;
        switch(variant) {
        case 0:m.never_power=1;expected=EMMC_PIO_TIMEOUT;break;
        case 1:m.never_power=1;m.frozen=1;expected=EMMC_PIO_TIMEOUT;break;
        case 2:m.voltages=0x80;expected=EMMC_IDENTIFY_PROTOCOL;break;
        case 3:m.access_mode=0;break;
        case 4:m.csd_word=0;break;
        case 5:m.csd_word=0xc8000000;break;
        case 6:m.revision=2;break;
        case 7:m.structure=3;break;
        case 8:m.sector_size=1;break;
        case 9:m.sector_size=2;break;
        case 10:m.partition=3;break;
        case 11:m.sectors=0;expected=EMMC_IDENTIFY_PROTOCOL;break;
        case 12:m.never_status=1;expected=EMMC_PIO_TIMEOUT;break;
        case 13:m.never_status=1;m.frozen=1;expected=EMMC_PIO_TIMEOUT;break;
        case 14:m.bad_state=1;expected=EMMC_IDENTIFY_PROTOCOL;break;
        case 15:m.final_error=1;expected=EMMC_PIO_CARD_ERROR;break;
        default:m.command_latency=600000;m.power_ready_after=2;expected=EMMC_PIO_TIMEOUT;break;
        }
        assert(emmc_identify_card(&h,&o,&info)==expected);
        assert(!h.sectors && !h.block_addressed && memcmp(&info,&before,sizeof(info))==0);
        assert(m.count<110 && h.command_timeout_us==50 && h.data_timeout_us==50);
    }
}

static void transport_failures(void)
{
    static const unsigned commands[]={0,1,2,3,9,7,13,8};
    unsigned i;
    for(i=0;i<sizeof(commands)/sizeof(commands[0]);++i) {
        struct model m=normal_model();struct emmc_pio_host h=make_host(&m);
        struct emmc_identify_options o=options();struct emmc_card_info info,before;
        m.host=&h;m.error_command=commands[i];m.host_error=1;
        memset(&info,0x5a,sizeof(info));before=info;
        assert(emmc_identify_card(&h,&o,&info)==EMMC_PIO_HOST_ERROR);
        assert(m.last_command==commands[i] && !h.sectors && memcmp(&info,&before,sizeof(info))==0);
    }
    for(i=0;i<4;++i) {
        struct model m=normal_model();struct emmc_pio_host h=make_host(&m);
        struct emmc_identify_options o=options();struct emmc_card_info info;
        m.host=&h;
        if(i==0)m.initial_busy=1;
        if(i==1){m.error_command=3;m.card_error=1;}
        if(i==2)m.data_error=1;
        if(i==3)m.transfer_timeout=1;
        assert(emmc_identify_card(&h,&o,&info)==(i==0?EMMC_PIO_BUSY:i==1?EMMC_PIO_CARD_ERROR:i==2?EMMC_PIO_HOST_ERROR:EMMC_PIO_TIMEOUT));
        assert(!h.sectors);
        if(i==0)assert(!m.count);
        if(i==2)assert(m.fifo==64 && m.last_command==8);
    }
}

static void invalid_arguments(void)
{
    unsigned variant;
    for(variant=0;variant<10;++variant) {
        struct model m=normal_model();struct emmc_pio_host h=make_host(&m);
        struct emmc_identify_options o=options();struct emmc_card_info info;
        m.host=&h;
        switch(variant){case 0:o.rca=0;break;case 1:o.ocr_voltages=0;break;
        case 2:o.ocr_voltages=0x80000000U;break;case 3:o.identification_clock_hz=500000;break;
        case 4:o.identification_clock_hz=99999;break;case 5:o.power_up_timeout_us=999999;break;
        case 6:o.ready_timeout_us=999;break;case 7:o.ready_timeout_us=2000001;break;
        case 8:h.poll_interval_us=0;break;default:o.power_up_timeout_us=2000001;break;}
        assert(emmc_identify_card(&h,&o,&info)==EMMC_PIO_INVALID);
        assert(!m.reads && !m.writes && m.time==0 && h.sectors==123 && h.block_addressed==1);
    }
}

int main(void)
{
    success_cases();rejection_cases();transport_failures();invalid_arguments();
    puts("PASS native MMC enumeration through real PIO: sequence, capacity publication, last-sector read, budgets and failures");
    return 0;
}
