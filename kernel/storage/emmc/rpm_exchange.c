/* SPDX-License-Identifier: MIT */
#include "rpm_exchange.h"
static int live(void *context,const struct rpm_exchange_ops *ops,
    uint64_t generation,uint64_t started,uint32_t timeout_us)
{
    uint64_t observed=ops->generation(context);
    if(!observed || observed!=generation)return RPM_EXCHANGE_RECONNECTED;
    if(ops->now_us(context)-started>=timeout_us)return RPM_EXCHANGE_TIMEOUT;
    return 0;
}
int rpm_exchange_u32(struct rpm_exchange_session *session,void *context,
    const struct rpm_exchange_ops *ops,enum rpm_message_format format,
    uint32_t set,uint32_t resource_type,uint32_t resource_id,
    const struct rpm_u32_kvp *pairs,size_t pair_count,
    uint32_t timeout_us,uint32_t poll_us,
    struct rpm_message_reply *reply,struct rpm_exchange_report *report)
{
    uint8_t request[220],response[256];size_t request_bytes;
    struct rpm_exchange_report result={0};
    if(!session || !ops || !ops->generation || !ops->send || !ops->receive ||
       !ops->now_us || !ops->delay_us || !reply || !report || !timeout_us ||
       timeout_us>5000000 || !poll_us || poll_us>timeout_us ||
       session->next_message_id<2)return RPM_EXCHANGE_INVALID;
    if(session->next_message_id>UINT32_MAX)return RPM_EXCHANGE_ID_EXHAUSTED;
    uint32_t message_id=(uint32_t)session->next_message_id;
    int error=rpm_message_encode_u32(format,message_id,set,resource_type,resource_id,
        pairs,pair_count,request,sizeof(request),&request_bytes);
    if(error)return RPM_EXCHANGE_INVALID;
    result.message_id=message_id;result.resource_type=resource_type;
    result.resource_id=resource_id;result.set=set;
    uint64_t started=ops->now_us(context);
    result.generation=ops->generation(context);*report=result;
    if(!result.generation)return RPM_EXCHANGE_TRANSPORT;
    error=live(context,ops,result.generation,started,timeout_us);if(error)return error;
    ++session->next_message_id;report->send_attempted=1;
    if(ops->send(context,request,request_bytes))return RPM_EXCHANGE_TRANSPORT;
    uint64_t limit=(uint64_t)timeout_us/poll_us+2;
    for(uint64_t attempt=0;attempt<limit;++attempt) {
        size_t bytes=0;struct rpm_message_reply received;
        error=live(context,ops,result.generation,started,timeout_us);if(error)return error;
        ++report->receive_calls;
        int status=ops->receive(context,response,sizeof(response),&bytes);
        error=live(context,ops,result.generation,started,timeout_us);if(error)return error;
        if(status!=0 && status!=1)return RPM_EXCHANGE_TRANSPORT;
        if((status==0 && bytes) || bytes>sizeof(response))return RPM_EXCHANGE_BAD_REPLY;
        if(status==1) {
            error=rpm_message_decode_reply(format,message_id,response,bytes,&received);
            if(error==RPM_CODEC_ID_MISMATCH)++report->unmatched_frames;
            else if(error)return RPM_EXCHANGE_BAD_REPLY;
            else {
                *reply=received;report->matching_reply_received=1;
                return received.kind==RPM_REPLY_ACK?0:RPM_EXCHANGE_REMOTE_ERROR;
            }
        }
        uint64_t elapsed=ops->now_us(context)-started;
        if(elapsed>=timeout_us)return RPM_EXCHANGE_TIMEOUT;
        uint32_t remaining=timeout_us-(uint32_t)elapsed;
        ops->delay_us(context,poll_us<remaining?poll_us:remaining);
    }
    return RPM_EXCHANGE_TIMEOUT;
}
