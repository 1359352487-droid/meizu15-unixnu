/* SPDX-License-Identifier: MIT */
#include "emmc_pio.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum failure { SUCCESS, CMD_TIMEOUT, CMD_CRC, BUFFER_TIMEOUT,
               MID_DATA_CRC, TRANSFER_TIMEOUT, TRANSFER_CRC };
struct model {
    uint64_t time;
    uint32_t response[4], present, stale, argument;
    unsigned reads, writes, issued, command_ack, fifo_words, response_reads;
    uint16_t expected_command;
    enum failure failure;
    int data, frozen;
};

static uint32_t read32(void *context, uint16_t offset)
{
    struct model *m = context;
    ++m->reads;
    assert(m->reads < 2000);
    if (offset == 0x24) return m->present;
    if (offset >= 0x10 && offset <= 0x1c && !(offset & 3)) {
        assert(m->command_ack);
        ++m->response_reads;
        return m->response[(offset-0x10)/4];
    }
    if (offset == 0x20) {
        unsigned first = 0x3dU + 4U*m->fifo_words++;
        assert(m->data && m->command_ack && m->fifo_words <= 128);
        return (first & 255U) | (((first+1U)&255U)<<8) |
               (((first+2U)&255U)<<16) | (((first+3U)&255U)<<24);
    }
    assert(offset == 0x30);
    if (!m->issued) return m->stale | 0x40U;
    if (!m->command_ack) {
        if (m->failure == CMD_TIMEOUT) return 0x40U;
        if (m->failure == CMD_CRC) return 0x40U | 1U | (1U<<17);
        return 0x40U | 1U | (m->data ? 0x20U : 0U);
    }
    assert(m->data);
    if (m->failure == BUFFER_TIMEOUT) return 0x40U;
    if ((m->failure == MID_DATA_CRC && m->fifo_words >= 64) ||
        (m->failure == TRANSFER_CRC && m->fifo_words == 128))
        return 0x40U | (1U<<21);
    if (m->fifo_words < 128) return 0x40U | 0x20U;
    return 0x40U | (m->failure == TRANSFER_TIMEOUT ? 0U : 2U);
}

static void write16(void *context, uint16_t offset, uint16_t value)
{
    struct model *m = context;
    ++m->writes;
    /* No writes to data, clocks, power, bus width, partition or reset state. */
    assert(offset == 0x04 || offset == 0x06 || offset == 0x0c || offset == 0x0e);
    if (offset == 0x04) assert(m->data && value == 512);
    if (offset == 0x06) assert(m->data && value == 1);
    if (offset == 0x0c) assert(value == (m->data ? 0x10 : 0));
    if (offset == 0x0e) {
        assert(!m->issued && !m->stale);
        assert(value == m->expected_command);
        m->issued = 1;
    }
}

static void write32(void *context, uint16_t offset, uint32_t value)
{
    struct model *m = context;
    ++m->writes;
    assert(offset == 0x08 || offset == 0x30);
    if (offset == 0x08) m->argument = value;
    else {
        assert(!(value & 0x40U)); /* Preserve an independent card event. */
        m->stale &= ~value;
        if (m->issued && (value & 1U)) m->command_ack = 1;
    }
}

static uint64_t now_us(void *context)
{
    struct model *m = context;
    return m->frozen ? 0 : m->time;
}

static void delay_us(void *context, uint32_t duration)
{
    ((struct model *)context)->time += duration;
}

static const struct emmc_pio_ops ops = {read32,write16,write32,now_us,delay_us};
static struct emmc_pio_host host(struct model *m)
{
    struct emmc_pio_host h;
    memset(&h,0,sizeof(h));
    h.ops = &ops;
    h.context = m;
    h.command_timeout_us = 30;
    h.data_timeout_us = 30;
    h.poll_interval_us = 5;
    return h; /* Capacity is intentionally unknown during enumeration. */
}

static void commands(void)
{
    static const struct { uint8_t index; uint32_t argument; uint16_t encoding; }
    cases[] = {{0,0,0x0000}, {1,0x40ff8080,0x0102}, {1,0,0x0102},
               {2,0,0x0209}, {3,0x12340000,0x031a},
               {7,0x12340000,0x071a}, {7,0,0x0700},
               {9,0x12340000,0x0909}, {13,0x12340000,0x0d1a},
               {16,512,0x101a}};
    unsigned i;
    for (i=0;i<sizeof(cases)/sizeof(cases[0]);++i) {
        struct model m = {0};
        struct emmc_pio_host h = host(&m);
        uint32_t response[4] = {99,99,99,99};
        m.stale = 0x20U | (1U<<17);
        m.expected_command = cases[i].encoding;
        m.response[0] = cases[i].index == 1 ? 0xc0ff8080U : 0x900U;
        m.response[1] = 0x88776655U;
        m.response[2] = 0xccbbaa99U;
        m.response[3] = 0x00ffeeddU;
        if (cases[i].index == 2 || cases[i].index == 9)
            m.response[0] = 0x44332211U;
        assert(emmc_pio_command(&h,cases[i].index,cases[i].argument,response)==EMMC_PIO_OK);
        assert(m.issued && m.argument == cases[i].argument && !m.fifo_words);
        assert(h.phase == EMMC_PIO_IDLE && !m.stale);
        if (cases[i].index == 2 || cases[i].index == 9) {
            /* Golden normalized R2, independent of the register-read loop. */
            assert(response[0]==0xffeeddccU && response[1]==0xbbaa9988U);
            assert(response[2]==0x77665544U && response[3]==0x33221100U);
            assert(m.response_reads == 4);
        } else if (!(cases[i].encoding & 0xff)) {
            assert(!response[0] && !response[1] && !response[2] && !response[3]);
            assert(!m.response_reads);
        } else {
            assert(response[0] == m.response[0]);
            assert(!response[1] && !response[2] && !response[3]);
            assert(m.response_reads == 1);
        }
    }
}

static void invalid_and_errors(void)
{
    unsigned command;
    for (command=0;command<256;++command) {
        struct model m = {0};
        struct emmc_pio_host h = host(&m);
        uint32_t response[4] = {1,2,3,4};
        if (command==0 || command==1 || command==2 || command==3 ||
            command==7 || command==9 || command==13 || command==16) continue;
        assert(emmc_pio_command(&h,(uint8_t)command,0,response)==EMMC_PIO_INVALID);
        assert(!m.reads && !m.writes && response[0]==1);
    }
    {
        static const struct {uint8_t index; uint32_t argument;} bad[] =
          {{0,1},{1,0x80000000U},{1,0x100U},{2,1},{3,0},{3,0x10001},
           {7,1},{9,0},{9,0x10001},{13,0},{16,4096}};
        unsigned i;
        for (i=0;i<sizeof(bad)/sizeof(bad[0]);++i) {
            struct model m={0};struct emmc_pio_host h=host(&m);uint32_t r[4]={7,7,7,7};
            assert(emmc_pio_command(&h,bad[i].index,bad[i].argument,r)==EMMC_PIO_INVALID);
            assert(!m.reads && !m.writes && r[0]==7);
        }
    }
    for (command=0;command<6;++command) {
        struct model m={0};struct emmc_pio_host h=host(&m);
        uint32_t r[4]={11,22,33,44};int expected=EMMC_PIO_TIMEOUT;
        m.expected_command=0x0d1a;
        if (command==0) {m.present=1;expected=EMMC_PIO_BUSY;}
        else if (command==1) {m.present=2;expected=EMMC_PIO_BUSY;}
        else if (command==2) {m.failure=CMD_CRC;expected=EMMC_PIO_HOST_ERROR;}
        else if (command==3) {m.response[0]=1U<<22;expected=EMMC_PIO_CARD_ERROR;}
        else {m.failure=CMD_TIMEOUT;m.frozen=command==4;m.time=UINT64_MAX-8U;}
        assert(emmc_pio_command(&h,13,0x10000,r)==expected);
        assert(r[0]==11 && r[1]==22 && r[2]==33 && r[3]==44);
        assert(!m.fifo_words && m.reads<30);
        if (command<2) assert(!m.writes);
    }
}

static void extended_csd(void)
{
    unsigned scenario;
    for (scenario=0;scenario<8;++scenario) {
        struct model m={0};struct emmc_pio_host h=host(&m);
        unsigned char output[514];int expected=EMMC_PIO_OK;unsigned i;
        memset(output,0xa5,sizeof(output));
        m.data=1;m.expected_command=0x083a;m.response[0]=0x900;
        if (scenario==1) {m.failure=CMD_TIMEOUT;expected=EMMC_PIO_TIMEOUT;}
        if (scenario==2) {m.failure=BUFFER_TIMEOUT;expected=EMMC_PIO_TIMEOUT;}
        if (scenario==3) {m.failure=MID_DATA_CRC;expected=EMMC_PIO_HOST_ERROR;}
        if (scenario==4) {m.failure=TRANSFER_TIMEOUT;expected=EMMC_PIO_TIMEOUT;}
        if (scenario==5) {m.failure=TRANSFER_CRC;expected=EMMC_PIO_HOST_ERROR;}
        if (scenario==6) {m.response[0]=1U<<22;expected=EMMC_PIO_CARD_ERROR;}
        if (scenario==7) {m.failure=CMD_CRC;expected=EMMC_PIO_HOST_ERROR;}
        assert(!h.sectors);
        assert(emmc_pio_read_ext_csd(&h,output+1,512)==expected);
        assert(output[0]==0xa5 && output[513]==0xa5 && m.argument==0);
        if (!scenario) {
            for (i=0;i<512;++i) assert(output[i+1]==(unsigned char)(0x3dU+i));
            assert(m.fifo_words==128 && h.phase==EMMC_PIO_IDLE);
        }
        if (scenario==3) assert(m.fifo_words==64);
        if (scenario==6 || scenario==7) assert(!m.fifo_words);
    }
    {
        struct model m={0};struct emmc_pio_host h=host(&m);unsigned char out[512];
        assert(emmc_pio_read_ext_csd(&h,out,511)==EMMC_PIO_INVALID);
        assert(emmc_pio_read_ext_csd(&h,NULL,512)==EMMC_PIO_INVALID);
        assert(emmc_pio_command(&h,0,0,NULL)==EMMC_PIO_INVALID);
        h.poll_interval_us=0;
        assert(emmc_pio_read_ext_csd(&h,out,512)==EMMC_PIO_INVALID);
        assert(!m.reads && !m.writes);
    }
}

int main(void)
{
    commands();
    invalid_and_errors();
    extended_csd();
    puts("PASS MMC initialization command responses, validation, bounded failures and EXT_CSD read");
    return 0;
}
