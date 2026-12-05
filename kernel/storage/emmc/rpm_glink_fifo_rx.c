/* SPDX-License-Identifier: MIT */
#include "rpm_glink_fifo_rx.h"

static int epoch(struct rpm_glink_rx_session *s,void *context,
    const struct rpm_glink_fifo_ops *ops)
{
    if(ops->generation(context)!=s->generation){s->poisoned=1;return RPM_FIFO_STALE;}
    return 0;
}
static int io_error(struct rpm_glink_rx_session *s,const struct rpm_glink_rx_report *r)
{
    if(r->side_effects_possible)s->poisoned=1;
    return RPM_FIFO_IO;
}
int rpm_glink_fifo_receive(struct rpm_glink_rx_session *s,void *context,
    const struct rpm_glink_fifo_ops *ops,const struct rpm_glink_fifo_layout *fifo,
    uint32_t msgram_bytes,uint8_t *frame,size_t frame_capacity,size_t *frame_bytes,
    struct rpm_glink_rx_report *report)
{
    if(!s || !s->generation || !ops || !ops->generation || !ops->read32 ||
       !ops->write32 || !ops->barrier || !ops->notify || !fifo || !frame ||
       !frame_bytes || !report || frame_capacity<RPM_GLINK_RX_FRAME_CAPACITY ||
       msgram_bytes<256 || (msgram_bytes&7) || (fifo->descriptor_offset&7) ||
       fifo->descriptor_offset>msgram_bytes-256 ||
       msgram_bytes-256-fifo->descriptor_offset<8 ||
       fifo->data_offset!=fifo->descriptor_offset+8 ||
       fifo->data_bytes<32 || (fifo->data_bytes&7) ||
       fifo->data_bytes>msgram_bytes-256-fifo->data_offset ||
       s->committed_read_index>=fifo->data_bytes || (s->committed_read_index&7))
        return RPM_FIFO_INVALID;
    if(s->poisoned)return RPM_FIFO_POISONED;
    struct rpm_glink_rx_report initial={0};*report=initial;
    int error=epoch(s,context,ops);if(error)return error;
    uint32_t read_index,write_index;
    if(ops->read32(context,fifo->descriptor_offset,&read_index) ||
       ops->read32(context,fifo->descriptor_offset+4,&write_index))return RPM_FIFO_IO;
    if(ops->barrier(context))return RPM_FIFO_IO;
    error=epoch(s,context,ops);if(error)return error;
    if(read_index!=s->committed_read_index){s->poisoned=1;return RPM_FIFO_CORRUPT;}
    struct rpm_glink_ring_plan plan;
    error=rpm_glink_plan_rx(fifo->data_bytes,read_index,write_index,8,&plan);
    if(error==RPM_GLINK_BUSY)return error;
    if(error){s->poisoned=1;return RPM_FIFO_CORRUPT;}
    report->previous_index=read_index;report->snapshot_write_index=write_index;
    uint32_t available=write_index>=read_index?write_index-read_index:
        fifo->data_bytes-(read_index-write_index);
    uint8_t snapshot[RPM_GLINK_RX_FRAME_CAPACITY];
    struct rpm_glink_decoded_frame decoded;size_t consumed=0;
    size_t copied=0;
    report->decoder_status=RPM_FRAME_MORE;
    while(copied<available && copied<sizeof(snapshot)) {
        error=epoch(s,context,ops);if(error)return error;
        for(unsigned word=0;word<2;++word) {
            uint32_t offset=(uint32_t)copied+word*4;
            uint32_t to_end=fifo->data_bytes-read_index;
            uint32_t relative=offset<to_end?read_index+offset:offset-to_end;
            uint32_t value;
            if(ops->read32(context,fifo->data_offset+relative,&value))return RPM_FIFO_IO;
            for(unsigned byte=0;byte<4;++byte)
                snapshot[copied+word*4+byte]=(uint8_t)(value>>(8*byte));
        }
        copied+=8;report->copied_bytes=(uint32_t)copied;
        error=epoch(s,context,ops);if(error)return error;
        error=rpm_glink_decode_frame(snapshot,copied,&decoded,&consumed);
        report->decoder_status=error;
        if(error==RPM_FRAME_OK)break;
        if(error!=RPM_FRAME_MORE){s->poisoned=1;return RPM_RX_PROTOCOL;}
    }
    if(report->decoder_status==RPM_FRAME_MORE)return RPM_GLINK_BUSY;
    if(consumed!=copied){s->poisoned=1;return RPM_FIFO_CORRUPT;}
    error=rpm_glink_plan_rx(fifo->data_bytes,read_index,write_index,(uint32_t)consumed,&plan);
    if(error){s->poisoned=1;return RPM_FIFO_CORRUPT;}
    report->next_index=plan.next_index;report->command=decoded.command;
    uint32_t observed;
    if(ops->read32(context,fifo->descriptor_offset,&observed))return RPM_FIFO_IO;
    /* 复制完成后才允许释放空间；本地tail若被其他读者改动则停止。 */
    if(ops->barrier(context))return RPM_FIFO_IO;
    error=epoch(s,context,ops);if(error)return error;
    if(observed!=read_index){s->poisoned=1;return RPM_FIFO_CORRUPT;}
    report->side_effects_possible=1;report->index_write_attempted=1;
    if(ops->write32(context,fifo->descriptor_offset,plan.next_index))return io_error(s,report);
    if(ops->barrier(context))return io_error(s,report);
    if(ops->read32(context,fifo->descriptor_offset,&observed))return io_error(s,report);
    error=epoch(s,context,ops);if(error)return error;
    if(observed!=plan.next_index){s->poisoned=1;return RPM_FIFO_CORRUPT;}
    report->index_readback_verified=1;s->committed_read_index=plan.next_index;
    if(decoded.command==RPM_GLINK_READ_NOTIF) {
        report->notification_attempted=1;
        if(ops->notify(context))return io_error(s,report);
    }
    error=epoch(s,context,ops);if(error)return error;
    for(size_t i=0;i<consumed;++i)frame[i]=snapshot[i];
    *frame_bytes=consumed;report->complete=1;
    return 0;
}
