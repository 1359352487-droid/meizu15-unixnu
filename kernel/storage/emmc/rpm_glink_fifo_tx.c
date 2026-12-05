/* SPDX-License-Identifier: MIT */
#include "rpm_glink_fifo_tx.h"
static int epoch(struct rpm_glink_tx_session *s,void *context,
    const struct rpm_glink_fifo_ops *ops)
{
    if(ops->generation(context)!=s->generation){s->poisoned=1;return RPM_FIFO_STALE;}
    return 0;
}
static int io_error(struct rpm_glink_tx_session *s,const struct rpm_glink_tx_report *r)
{
    if(r->side_effects_possible)s->poisoned=1;
    return RPM_FIFO_IO;
}
int rpm_glink_fifo_send(struct rpm_glink_tx_session *s,void *context,
    const struct rpm_glink_fifo_ops *ops,const struct rpm_glink_fifo_layout *fifo,
    uint32_t msgram_bytes,const uint8_t *frame,size_t frame_bytes,
    struct rpm_glink_tx_report *report)
{
    struct rpm_glink_decoded_frame decoded;size_t consumed;
    if(!s || !s->generation || !ops || !ops->generation || !ops->read32 ||
       !ops->write32 || !ops->barrier || !ops->notify || !fifo || !frame || !report ||
       msgram_bytes<256 || (msgram_bytes&7) || (fifo->descriptor_offset&7) ||
       fifo->descriptor_offset>msgram_bytes-256 ||
       msgram_bytes-256-fifo->descriptor_offset<8 ||
       fifo->data_offset!=fifo->descriptor_offset+8 ||
       fifo->data_bytes<32 || (fifo->data_bytes&7) ||
       fifo->data_bytes>msgram_bytes-256-fifo->data_offset ||
       s->committed_write_index>=fifo->data_bytes || (s->committed_write_index&7) ||
       frame_bytes>272 || !frame_bytes || (frame_bytes&7))return RPM_FIFO_INVALID;
    if(rpm_glink_decode_frame(frame,frame_bytes,&decoded,&consumed) ||
       consumed!=frame_bytes || decoded.command==RPM_GLINK_READ_NOTIF)return RPM_FIFO_INVALID;
    if(s->poisoned)return RPM_FIFO_POISONED;
    struct rpm_glink_tx_report result={0};*report=result;
    int error=epoch(s,context,ops);if(error)return error;
    uint32_t read_index,write_index;
    if(ops->read32(context,fifo->descriptor_offset,&read_index) ||
       ops->read32(context,fifo->descriptor_offset+4,&write_index))return RPM_FIFO_IO;
    if(ops->barrier(context))return RPM_FIFO_IO;
    error=epoch(s,context,ops);if(error)return error;
    if(write_index!=s->committed_write_index){s->poisoned=1;return RPM_FIFO_CORRUPT;}
    struct rpm_glink_ring_plan plan;
    error=rpm_glink_plan_tx(fifo->data_bytes,read_index,write_index,(uint32_t)frame_bytes,&plan);
    if(error==RPM_GLINK_BUSY)return error;
    if(error){s->poisoned=1;return RPM_FIFO_CORRUPT;}
    report->previous_index=write_index;report->next_index=plan.next_index;
    for(uint32_t offset=0;offset<frame_bytes;offset+=4) {
        error=epoch(s,context,ops);if(error)return error;
        uint32_t relative=offset<plan.first_bytes?plan.first_offset+offset:offset-plan.first_bytes;
        uint32_t value=(uint32_t)frame[offset]|(uint32_t)frame[offset+1]<<8|
            (uint32_t)frame[offset+2]<<16|(uint32_t)frame[offset+3]<<24;
        report->side_effects_possible=1;++report->data_write_attempts;
        if(ops->write32(context,fifo->data_offset+relative,value))return io_error(s,report);
    }
    if(ops->barrier(context))return io_error(s,report);
    error=epoch(s,context,ops);if(error)return error;
    report->index_write_attempted=1;
    if(ops->write32(context,fifo->descriptor_offset+4,plan.next_index))return io_error(s,report);
    if(ops->barrier(context))return io_error(s,report);
    uint32_t observed;
    if(ops->read32(context,fifo->descriptor_offset+4,&observed))return io_error(s,report);
    error=epoch(s,context,ops);if(error)return error;
    if(observed!=plan.next_index){s->poisoned=1;return RPM_FIFO_CORRUPT;}
    report->index_readback_verified=1;
    /* 回读已证明本地索引发布，即便通知失败也不得重发原帧。 */
    s->committed_write_index=plan.next_index;report->notification_attempted=1;
    if(ops->notify(context))return io_error(s,report);
    error=epoch(s,context,ops);if(error)return error;
    report->complete=1;return 0;
}
