/* SPDX-License-Identifier: MIT */
#include "rpm_glink_channel.h"
static int negotiated(const struct rpm_glink_channel *s)
{return s->version_sent && s->remote_version_seen && s->version_ack_sent && s->version_ack_received;}
int rpm_glink_channel_ready(const struct rpm_glink_channel *s)
{
    return s && s->generation && !s->failed && !s->remote_closed && negotiated(s) &&
        s->open_sent && s->remote_open_seen && s->open_ack_sent && s->open_ack_received;
}
static int live(struct rpm_glink_channel *s,uint64_t generation,uint64_t now_us)
{
    if(!s || !s->generation)return RPM_CHANNEL_INVALID;
    if(!generation || generation!=s->generation)return RPM_CHANNEL_STALE;
    if(s->failed)return RPM_CHANNEL_FAILED;
    if(!rpm_glink_channel_ready(s) && now_us-s->started_us>=s->timeout_us) {
        s->failed=1;return RPM_CHANNEL_TIMEOUT;
    }
    return 0;
}
int rpm_glink_channel_init(struct rpm_glink_channel *s,uint64_t generation,
    uint16_t local_cid,uint64_t now_us,uint32_t timeout_us)
{
    if(!s || !generation || !local_cid || !timeout_us || timeout_us>5000000)return RPM_CHANNEL_INVALID;
    struct rpm_glink_channel result={0};
    result.generation=generation;result.local_cid=local_cid;result.started_us=now_us;
    result.timeout_us=timeout_us;result.next_token=1;*s=result;return 0;
}
int rpm_glink_channel_prepare(struct rpm_glink_channel *s,uint64_t generation,
    uint64_t now_us,uint8_t *buffer,size_t capacity,size_t *bytes,uint64_t *token)
{
    if(!buffer || !bytes || !token)return RPM_CHANNEL_INVALID;
    int error=live(s,generation,now_us);if(error)return error;
    if(s->pending_token)return RPM_CHANNEL_BUSY;
    if(s->next_token==UINT64_MAX){s->failed=1;return RPM_CHANNEL_FAILED;}
    uint8_t frame[40];size_t length;uint16_t command;
    if(s->remote_closed) {
        if(s->close_ack_sent)return RPM_CHANNEL_BUSY;
        command=RPM_GLINK_CLOSE_ACK;
        error=rpm_glink_encode_control(RPM_GLINK_CLOSE_ACK,s->remote_cid,0,frame,sizeof(frame),&length);
    } else if(!s->version_sent) {
        command=RPM_GLINK_VERSION;error=rpm_glink_encode_version(0,0,frame,sizeof(frame),&length);
    } else if(s->remote_version_seen && !s->version_ack_sent) {
        command=RPM_GLINK_VERSION_ACK;error=rpm_glink_encode_version(1,0,frame,sizeof(frame),&length);
    } else if(!negotiated(s))return RPM_CHANNEL_BUSY;
    else if(s->remote_open_seen && !s->open_ack_sent) {
        command=RPM_GLINK_OPEN_ACK;
        error=rpm_glink_encode_control(RPM_GLINK_OPEN_ACK,s->remote_cid,0,frame,sizeof(frame),&length);
    } else if(!s->open_sent) {
        command=RPM_GLINK_OPEN;error=rpm_glink_encode_open(s->local_cid,"rpm_requests",12,frame,sizeof(frame),&length);
    } else return RPM_CHANNEL_BUSY;
    if(error)return RPM_CHANNEL_PROTOCOL;
    if(capacity<length)return RPM_CHANNEL_INVALID;
    for(size_t i=0;i<length;++i)buffer[i]=frame[i];
    *bytes=length;*token=s->next_token++;
    s->pending_token=*token;s->pending_command=command;
    return 0;
}
int rpm_glink_channel_commit(struct rpm_glink_channel *s,uint64_t generation,
    uint64_t now_us,uint64_t token,enum rpm_channel_commit outcome)
{
    if(outcome!=RPM_CHANNEL_SENT && outcome!=RPM_CHANNEL_NOT_SENT && outcome!=RPM_CHANNEL_UNCERTAIN)return RPM_CHANNEL_INVALID;
    int error=live(s,generation,now_us);if(error)return error;
    if(!token || s->pending_token!=token)return RPM_CHANNEL_STALE;
    uint16_t command=s->pending_command;s->pending_token=0;s->pending_command=0;
    if(outcome==RPM_CHANNEL_NOT_SENT)return 0;
    if(outcome==RPM_CHANNEL_UNCERTAIN){s->failed=1;return RPM_CHANNEL_FAILED;}
    switch(command) {
    case RPM_GLINK_VERSION:s->version_sent=1;break;
    case RPM_GLINK_VERSION_ACK:s->version_ack_sent=1;break;
    case RPM_GLINK_OPEN:s->open_sent=1;break;
    case RPM_GLINK_OPEN_ACK:s->open_ack_sent=1;break;
    case RPM_GLINK_CLOSE_ACK:s->close_ack_sent=1;break;
    default:s->failed=1;return RPM_CHANNEL_PROTOCOL;
    }
    return 0;
}
int rpm_glink_channel_receive(struct rpm_glink_channel *s,uint64_t generation,
    uint64_t now_us,const uint8_t *frame,size_t available,
    struct rpm_glink_decoded_frame *output,size_t *consumed)
{
    if(!frame || !output || !consumed)return RPM_CHANNEL_INVALID;
    int error=live(s,generation,now_us);if(error)return error;
    struct rpm_glink_decoded_frame message;size_t bytes;
    error=rpm_glink_decode_frame(frame,available,&message,&bytes);
    if(error==RPM_FRAME_MORE)return error;
    if(error){s->failed=1;return RPM_CHANNEL_PROTOCOL;}
    int valid=1;
    switch(message.command) {
    case RPM_GLINK_VERSION:
        /* 本地零特性应答是对端feature提议的交集，不回显未实现的特性。 */
        s->remote_version_seen=1;break;
    case RPM_GLINK_VERSION_ACK:
        valid=s->version_sent && message.features_or_signals==0;
        if(valid)s->version_ack_received=1;
        break;
    case RPM_GLINK_OPEN:
        valid=!s->remote_closed && negotiated(s);
        for(unsigned i=0;i<13;++i)if(message.channel_name[i]!="rpm_requests"[i])valid=0;
        if(s->remote_open_seen && s->remote_cid!=message.channel)valid=0;
        if(valid){s->remote_cid=message.channel;s->remote_open_seen=1;}
        break;
    case RPM_GLINK_OPEN_ACK:
        valid=!s->remote_closed && s->open_sent && message.channel==s->local_cid;
        if(valid)s->open_ack_received=1;
        break;
    case RPM_GLINK_TX_DATA:case RPM_GLINK_SIGNALS:
        valid=rpm_glink_channel_ready(s) && message.channel==s->remote_cid;
        break;
    case RPM_GLINK_READ_NOTIF:valid=s->version_sent;break;
    case RPM_GLINK_CLOSE:
        valid=s->remote_open_seen && message.channel==s->remote_cid;
        if(valid){s->remote_closed=1;s->pending_token=0;s->pending_command=0;s->started_us=now_us;}
        break;
    default:valid=0;break;
    }
    if(!valid){s->failed=1;return RPM_CHANNEL_PROTOCOL;}
    *output=message;*consumed=bytes;return 0;
}
