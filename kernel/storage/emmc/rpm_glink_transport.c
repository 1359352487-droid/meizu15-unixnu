/* SPDX-License-Identifier: MIT */
#include "rpm_glink_transport.h"
static int fifo_valid(const struct rpm_glink_fifo_layout *fifo,uint32_t limit)
{
    return !(fifo->descriptor_offset&7) && fifo->descriptor_offset<=limit &&
        limit-fifo->descriptor_offset>=8 && fifo->data_offset==fifo->descriptor_offset+8 &&
        fifo->data_bytes>=32 && !(fifo->data_bytes&7) && fifo->data_bytes<=limit-fifo->data_offset;
}
static int stop(struct rpm_glink_transport *s,int error)
{
    s->last_error=error;s->failed=1;s->channel.failed=1;return error;
}
static int live(struct rpm_glink_transport *s)
{
    if(!s || !s->channel.generation)return RPM_LINK_INVALID;
    if(s->failed)return RPM_LINK_FAILED;
    if(s->fifo_ops.generation(s->context)!=s->channel.generation)return stop(s,RPM_LINK_STALE);
    if(s->channel.close_ack_sent)return RPM_LINK_CLOSED;
    return 0;
}
int rpm_glink_transport_init(struct rpm_glink_transport *s,void *context,
    const struct rpm_glink_fifo_ops *ops,const struct rpm_glink_layout *layout,
    uint64_t generation,uint16_t local_cid,uint32_t tx_head,uint32_t rx_tail,
    uint64_t now_us,uint32_t timeout_us,
    uint64_t (*clock_us)(void *),void (*delay_us)(void *,uint32_t))
{
    if(!s || !ops || !ops->generation || !ops->read32 || !ops->write32 ||
       !ops->barrier || !ops->notify || !layout || !clock_us || !delay_us ||
       layout->message_ram_bytes<256 || (layout->message_ram_bytes&7) ||
       layout->toc_offset!=layout->message_ram_bytes-256 ||
       !fifo_valid(&layout->tx,layout->toc_offset) || !fifo_valid(&layout->rx,layout->toc_offset) ||
       (layout->tx.descriptor_offset<layout->rx.data_offset+layout->rx.data_bytes &&
        layout->rx.descriptor_offset<layout->tx.data_offset+layout->tx.data_bytes) ||
       tx_head>=layout->tx.data_bytes || (tx_head&7) || rx_tail>=layout->rx.data_bytes || (rx_tail&7))
        return RPM_LINK_INVALID;
    struct rpm_glink_transport result={0};
    if(rpm_glink_channel_init(&result.channel,generation,local_cid,now_us,timeout_us))return RPM_LINK_INVALID;
    result.tx.generation=result.rx.generation=generation;
    result.tx.committed_write_index=tx_head;result.rx.committed_read_index=rx_tail;
    result.layout=*layout;result.fifo_ops=*ops;result.context=context;
    result.now_us=clock_us;result.delay_us=delay_us;
    *s=result;return 0;
}
int rpm_glink_transport_ready(const struct rpm_glink_transport *s)
{return s && !s->failed && rpm_glink_channel_ready(&s->channel);}
int rpm_glink_transport_step(struct rpm_glink_transport *s,
    uint8_t *payload,size_t capacity,size_t *bytes)
{
    if(!payload || capacity<256 || !bytes)return RPM_LINK_INVALID;
    int error=live(s);if(error)return error;
    uint8_t frame[272];size_t count=0,consumed=0;
    error=rpm_glink_fifo_receive(&s->rx,s->context,&s->fifo_ops,&s->layout.rx,
        s->layout.message_ram_bytes,frame,sizeof(frame),&count,&s->last_rx);
    if(error!=0 && error!=RPM_GLINK_BUSY)return stop(s,error);
    if(!error) {
        struct rpm_glink_decoded_frame message;
        error=rpm_glink_channel_receive(&s->channel,s->fifo_ops.generation(s->context),
            s->now_us(s->context),frame,count,&message,&consumed);
        if(error)return stop(s,error);
        if(consumed!=count)return stop(s,RPM_LINK_PROTOCOL);
        if(message.command==RPM_GLINK_TX_DATA) {
            error=live(s);if(error)return error;
            for(size_t i=0;i<message.payload_bytes;++i)payload[i]=message.payload[i];
            *bytes=message.payload_bytes;s->last_error=0;return 1;
        }
    }
    uint64_t token=0;
    error=live(s);if(error)return error;
    error=rpm_glink_channel_prepare(&s->channel,s->channel.generation,
        s->now_us(s->context),frame,sizeof(frame),&count,&token);
    if(error==RPM_CHANNEL_BUSY){s->last_error=0;return 0;}
    if(error)return stop(s,error);
    error=rpm_glink_fifo_send(&s->tx,s->context,&s->fifo_ops,&s->layout.tx,
        s->layout.message_ram_bytes,frame,count,&s->last_tx);
    int send_error=error;
    enum rpm_channel_commit outcome=error?(s->last_tx.side_effects_possible?
        RPM_CHANNEL_UNCERTAIN:RPM_CHANNEL_NOT_SENT):RPM_CHANNEL_SENT;
    error=rpm_glink_channel_commit(&s->channel,s->fifo_ops.generation(s->context),
        s->now_us(s->context),token,outcome);
    if(error)return stop(s,error);
    if(send_error && send_error!=RPM_GLINK_BUSY)return stop(s,send_error);
    error=live(s);if(error)return error;
    s->last_error=send_error;return 0;
}
int rpm_glink_transport_send(struct rpm_glink_transport *s,const uint8_t *payload,size_t bytes)
{
    if(!payload || !bytes || bytes>256)return RPM_LINK_INVALID;
    int error=live(s);if(error)return error;
    if(!rpm_glink_transport_ready(s))return s->channel.remote_closed?RPM_LINK_CLOSED:RPM_GLINK_BUSY;
    uint8_t frame[272];size_t count;
    error=rpm_glink_encode_data(s->channel.local_cid,payload,bytes,frame,sizeof(frame),&count);
    if(error)return RPM_LINK_INVALID;
    error=rpm_glink_fifo_send(&s->tx,s->context,&s->fifo_ops,&s->layout.tx,
        s->layout.message_ram_bytes,frame,count,&s->last_tx);
    if(error==RPM_GLINK_BUSY){s->last_error=error;return error;}
    if(error)return stop(s,error);
    error=live(s);if(error)return error;
    s->last_error=0;return 0;
}
static uint64_t exchange_generation(void *context)
{
    struct rpm_glink_transport *s=context;
    if(!s || s->failed || !rpm_glink_transport_ready(s))return 0;
    uint64_t generation=s->fifo_ops.generation(s->context);
    if(generation!=s->channel.generation){(void)stop(s,RPM_LINK_STALE);return 0;}
    return generation;
}
static int exchange_send(void *context,const uint8_t *frame,size_t bytes)
{return rpm_glink_transport_send(context,frame,bytes);}
static int exchange_receive(void *context,uint8_t *frame,size_t capacity,size_t *bytes)
{
    size_t received=0;int result=rpm_glink_transport_step(context,frame,capacity,&received);
    if(result==0){*bytes=0;return 0;}
    if(result==1){*bytes=received;return 1;}
    return -1;
}
static uint64_t exchange_now(void *context)
{struct rpm_glink_transport *s=context;return s->now_us(s->context);}
static void exchange_delay(void *context,uint32_t duration)
{struct rpm_glink_transport *s=context;s->delay_us(s->context,duration);}
const struct rpm_exchange_ops rpm_glink_transport_exchange_ops={
    exchange_generation,exchange_send,exchange_receive,exchange_now,exchange_delay
};
