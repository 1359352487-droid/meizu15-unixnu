/* 校验CMD0与CMD1的SDHCI轮询、错误边界和零电源/时钟写入。 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "emmc_sdcc1_cmd.h"

static uint8_t regs[0x300], scenario;
static uint32_t writes[8200], written_values[8200], write_count;
static unsigned cmd1_count;
static uint64_t now;

static int read8(void *context,uint32_t offset,uint8_t *value)
{
    assert(context==(void*)1 && value && offset<sizeof(regs));
    *value=regs[offset];return 0;
}

static int read16(void *context,uint32_t offset,uint16_t *value)
{
    assert(context==(void*)1 && value && offset+2<=sizeof(regs));
    *value=(uint16_t)(regs[offset]|(uint16_t)regs[offset+1]<<8);return 0;
}

static int read32(void *context,uint32_t offset,uint32_t *value)
{
    assert(context==(void*)1 && value && offset+4<=sizeof(regs));
    *value=(uint32_t)regs[offset]|(uint32_t)regs[offset+1]<<8|
        (uint32_t)regs[offset+2]<<16|(uint32_t)regs[offset+3]<<24;return 0;
}

static void put32(uint32_t offset,uint32_t value)
{
    regs[offset]=value;regs[offset+1]=value>>8;
    regs[offset+2]=value>>16;regs[offset+3]=value>>24;
}

static int write16(void *context,uint32_t offset,uint16_t value)
{
    assert(context==(void*)1 && write_count<8200 && offset+2<=sizeof(regs));
    writes[write_count]=offset;written_values[write_count++]=value;
    regs[offset]=value;regs[offset+1]=value>>8;
    if(offset==0x0e) {
        put32(0x30, scenario==3 ? 0x8001 :
            (scenario==4 ? 0x00010000 : 1));
        if(((value>>8)&0xff)==1) {
            ++cmd1_count;
            put32(0x10,scenario==5?0x00ff8080:
                (cmd1_count==1 ? 0x40ff8080 : 0xc0ff8080));
        }
    }
    return 0;
}

static int write32(void *context,uint32_t offset,uint32_t value)
{
    assert(context==(void*)1 && write_count<8200 && offset+4<=sizeof(regs));
    writes[write_count]=offset;written_values[write_count++]=value;
    put32(offset,value);return 0;
}

static int barrier(void *context){assert(context==(void*)1);return 0;}
static uint64_t now_us(void *context){assert(context==(void*)1);return now;}
static void delay_us(void *context,uint32_t duration)
{
    assert(context==(void*)1 &&
        (duration==10 || duration==1000 || duration==10000));
    now+=duration;
}

static const struct emmc_sdcc1_cmd_ops ops={
    read8,read16,read32,write16,write32,barrier,now_us,delay_us
};

static void reset(uint8_t selected)
{
    memset(regs,0,sizeof(regs));memset(writes,0,sizeof(writes));
    memset(written_values,0,sizeof(written_values));
    scenario=selected;write_count=0;cmd1_count=0;now=1;
    regs[0x24]=0xf0;regs[0x29]=0x0b;
    regs[0x2c]=7;regs[0x2d]=0;
    put32(0x20c,0x240a0e);
}

int main(void)
{
    struct emmc_sdcc1_cmd_report report;
    reset(0);
    assert(!emmc_sdcc1_cmd0_cmd1((void*)1,&ops,&report));
    assert(report.ready && report.cmd0_ready && report.cmd1_ready);
    assert(report.cmd1_attempts==2);
    assert(report.clock_before==7 && report.power_before==0x0b);
    assert(report.ocr==0xc0ff8080U);
    assert(report.vendor_spec_before==0x240a0eU);
    assert(report.vendor_spec_after==0x240a0eU);
    assert(report.cmd1_first_argument==0x40ff8000U);
    assert(report.cmd1_first_ocr==0x40ff8080U);
    assert(report.cmd1_final_argument==0x40ff8000U);
    assert(write_count==11);
    assert(writes[0]==0x20c && writes[1]==0x20c);
    assert(written_values[0]==0x240a0cU);
    assert(written_values[1]==0x240a0eU);
    assert(writes[2]==0x30 && writes[3]==0x00 && writes[4]==0x0e &&
        writes[5]==0x30 && writes[6]==0x00 && writes[7]==0x0e &&
        writes[8]==0x30 && writes[9]==0x00 && writes[10]==0x0e);
    assert(written_values[3]==0);
    assert(written_values[6]==0x40ff8000U);
    assert(written_values[9]==0x40ff8000U);
    assert(written_values[4]==0x0000);
    assert(written_values[7]==0x0102 && written_values[10]==0x0102);
    for(uint32_t i=0;i<write_count;++i)
        assert(writes[i]!=0x29 && writes[i]!=0x2c);

    reset(1);regs[0x24]=1;
    assert(emmc_sdcc1_cmd0_cmd1((void*)1,&ops,&report)==
        EMMC_SDCC1_CMD_CLOCK && write_count==0);
    reset(2);regs[0x2c]=5;
    assert(emmc_sdcc1_cmd0_cmd1((void*)1,&ops,&report)==
        EMMC_SDCC1_CMD_CLOCK && write_count==0);
    reset(3);
    assert(emmc_sdcc1_cmd0_cmd1((void*)1,&ops,&report)==
        EMMC_SDCC1_CMD_ERROR && !report.cmd0_ready);
    reset(4);
    assert(emmc_sdcc1_cmd0_cmd1((void*)1,&ops,&report)==
        EMMC_SDCC1_CMD_ERROR && !report.cmd0_ready);
    reset(5);put32(0x10,0x00ff8080);
    assert(emmc_sdcc1_cmd0_cmd1((void*)1,&ops,&report)==
        EMMC_SDCC1_CMD_NOT_READY && report.cmd0_ready && !report.ready);
    assert(report.cmd1_attempts==2001);
    assert(report.cmd1_first_argument==0x40ff8000U);
    assert(report.cmd1_first_ocr==0x00ff8080U);
    assert(report.cmd1_final_argument==0x40ff8000U);
    reset(6);
    assert(!emmc_sdcc1_cmd0_cmd1((void*)1,&ops,&report));
    assert(report.ready && report.cmd1_attempts==2 &&
        report.ocr==0xc0ff8080U);
    assert(report.cmd1_first_argument==0x40ff8000U);
    assert(report.cmd1_first_ocr==0x40ff8080U);
    assert(report.cmd1_final_argument==0x40ff8000U);
    reset(0);
    assert(emmc_sdcc1_cmd0_cmd1((void*)1,NULL,&report)==
        EMMC_SDCC1_CMD_INVALID && write_count==0);
    printf("PASS SDCC1 CMD0/CMD1: factory OCR mask, clock-powersave pulse, zero power/clock writes\n");
    return 0;
}
