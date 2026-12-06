/* SPDX-License-Identifier: MIT */
#include "rpm_glink_layout.h"
#define TOC_BYTES UINT32_C(256)
#define TOC_MAGIC UINT32_C(0x67727430)
#define FIFO_TX UINT32_C(0x61703272)
#define FIFO_RX UINT32_C(0x72326170)
static uint32_t read32(const uint8_t *p)
{ return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24; }
int rpm_glink_parse_toc(const uint8_t *toc,size_t toc_bytes,
    uint32_t message_ram_bytes,struct rpm_glink_layout *output)
{
    struct rpm_glink_layout result={0};
    unsigned have_tx=0,have_rx=0;
    if(!toc || !output || toc_bytes!=256 || message_ram_bytes<256 ||
       (message_ram_bytes&7))return RPM_GLINK_INVALID;
    if(read32(toc)!=TOC_MAGIC)return RPM_GLINK_LAYOUT;
    uint32_t count=read32(toc+4),limit=message_ram_bytes-TOC_BYTES;
    if(count<2 || count>20)return RPM_GLINK_LAYOUT;
    for(uint32_t i=0;i<count;++i) {
        const uint8_t *entry=toc+8+i*12;
        uint32_t id=read32(entry),offset=read32(entry+4),bytes=read32(entry+8);
        struct rpm_glink_fifo_layout *fifo;
        if(id==FIFO_TX) {
            if(have_tx++)return RPM_GLINK_LAYOUT;
            fifo=&result.tx;
        } else if(id==FIFO_RX) {
            if(have_rx++)return RPM_GLINK_LAYOUT;
            fifo=&result.rx;
        } else continue;
        if((offset&7) || (bytes&7) || bytes<32 || offset>limit ||
           limit-offset<8 || bytes>limit-offset-8)return RPM_GLINK_LAYOUT;
        fifo->descriptor_offset=offset;fifo->data_offset=offset+8;fifo->data_bytes=bytes;
    }
    if(!have_tx || !have_rx)return RPM_GLINK_LAYOUT;
    uint32_t tx_end=result.tx.data_offset+result.tx.data_bytes;
    uint32_t rx_end=result.rx.data_offset+result.rx.data_bytes;
    if(result.tx.descriptor_offset<rx_end && result.rx.descriptor_offset<tx_end)
        return RPM_GLINK_LAYOUT;
    result.message_ram_bytes=message_ram_bytes;result.toc_offset=limit;
    *output=result;
    return RPM_GLINK_OK;
}
static int plan(uint32_t length,uint32_t read_index,uint32_t write_index,
    uint32_t count,int tx,struct rpm_glink_ring_plan *output)
{
    struct rpm_glink_ring_plan result={0};
    if(!output || length<32 || (length&7) || read_index>=length || write_index>=length ||
       (read_index&7) || (write_index&7) || !count || (count&7))return RPM_GLINK_INVALID;
    uint32_t used=write_index>=read_index?write_index-read_index:length-(read_index-write_index);
    uint32_t available;
    if(tx) {
        uint32_t free_bytes=length-used;
        available=free_bytes<16?0:free_bytes-16;
    } else available=used;
    if(count>available)return RPM_GLINK_BUSY;
    uint32_t start=tx?write_index:read_index;
    uint32_t first=count<length-start?count:length-start;
    result.first_offset=start;result.first_bytes=first;
    result.second_offset=0;result.second_bytes=count-first;
    result.next_index=count>=length-start?count-(length-start):start+count;
    *output=result;
    return RPM_GLINK_OK;
}
int rpm_glink_plan_tx(uint32_t length,uint32_t read_index,uint32_t write_index,
    uint32_t count,struct rpm_glink_ring_plan *output)
{return plan(length,read_index,write_index,count,1,output);}
int rpm_glink_plan_rx(uint32_t length,uint32_t read_index,uint32_t write_index,
    uint32_t count,struct rpm_glink_ring_plan *output)
{return plan(length,read_index,write_index,count,0,output);}
