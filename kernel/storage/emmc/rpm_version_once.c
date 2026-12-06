/* SPDX-License-Identifier: MIT */
#include "rpm_version_once.h"
static int read_word(void *ctx,const struct rpm_version_once_ops *ops,
    struct rpm_version_once_report *r,uint32_t off,uint32_t *v)
{ ++r->reads;return ops->read32(ctx,off,v)?RPM_VONCE_IO:0; }
static int capture(void *ctx,const struct rpm_version_once_ops *ops,
    struct rpm_version_once_report *r,uint32_t *words)
{
    if(ops->barrier(ctx))return RPM_VONCE_IO;
    for(unsigned i=0;i<64;i++)if(read_word(ctx,ops,r,0x6f00+i*4,&words[i]))return RPM_VONCE_IO;
    return ops->barrier(ctx)?RPM_VONCE_IO:0;
}
static int same_toc(void *ctx,const struct rpm_version_once_ops *ops,
    struct rpm_version_once_report *r,const uint32_t *first)
{
    uint32_t second[64];int error=capture(ctx,ops,r,second);if(error)return error;
    for(unsigned i=0;i<64;i++)if(first[i]!=second[i])return RPM_VONCE_TOC;
    return 0;
}
static int indices(void *ctx,const struct rpm_version_once_ops *ops,
    struct rpm_version_once_report *r)
{
    if(read_word(ctx,ops,r,0x200,&r->tx_read) || read_word(ctx,ops,r,0x204,&r->tx_write) ||
       read_word(ctx,ops,r,0x900,&r->rx_read) || read_word(ctx,ops,r,0x904,&r->rx_write))return RPM_VONCE_IO;
    if(ops->barrier(ctx))return RPM_VONCE_IO;
    const uint32_t values[]={r->tx_read,r->tx_write,r->rx_read,r->rx_write};
    for(unsigned i=0;i<4;i++)if(values[i]>=0x6f8 || (values[i]&7))return RPM_VONCE_STATE;
    return 0;
}
int rpm_version_once(void *ctx,const struct rpm_version_once_ops *ops,uint32_t budget_us,
    struct rpm_version_once_report *r)
{
    if(!ops || !ops->read32 || !ops->write32 || !ops->barrier || !ops->notify ||
       !ops->now_us || !ops->delay_us || !r || !budget_us || budget_us>2000000)return RPM_VONCE_INVALID;
    struct rpm_version_once_report zero={0};*r=zero;
    uint32_t first[64];struct rpm_glink_layout layout;
    r->stage=1;int error=capture(ctx,ops,r,first);if(error)return error;
    error=same_toc(ctx,ops,r,first);if(error)return error;
    if(rpm_glink_parse_toc((const uint8_t *)first,sizeof(first),0x7000,&layout))return RPM_VONCE_TOC;
    if(layout.tx.descriptor_offset!=0x200 || layout.rx.descriptor_offset!=0x900 ||
       layout.tx.data_bytes!=0x6f8 || layout.rx.data_bytes!=0x6f8)return RPM_VONCE_TOC;
    r->stage=2;error=indices(ctx,ops,r);if(error)return error;
    if(r->tx_read || r->tx_write || r->rx_read || r->rx_write)return RPM_VONCE_STATE;
    uint8_t frame[8];size_t bytes;
    if(rpm_glink_encode_version(0,0,frame,sizeof(frame),&bytes) || bytes!=8)return RPM_VONCE_PROTOCOL;
    r->stage=3;
    for(unsigned i=0;i<2;i++) {
        uint32_t value=(uint32_t)frame[i*4]|(uint32_t)frame[i*4+1]<<8|
            (uint32_t)frame[i*4+2]<<16|(uint32_t)frame[i*4+3]<<24;
        r->side_effects_possible=1;++r->data_write_attempts;
        if(ops->write32(ctx,0x208+i*4,value))return RPM_VONCE_IO;
    }
    if(ops->barrier(ctx))return RPM_VONCE_IO;
    for(unsigned i=0;i<2;i++) {
        uint32_t value;if(read_word(ctx,ops,r,0x208+i*4,&value))return RPM_VONCE_IO;
        uint32_t expected=(uint32_t)frame[i*4]|(uint32_t)frame[i*4+1]<<8|
            (uint32_t)frame[i*4+2]<<16|(uint32_t)frame[i*4+3]<<24;
        if(value!=expected)return RPM_VONCE_STATE;
    }
    error=same_toc(ctx,ops,r,first);if(error)return error;
    error=indices(ctx,ops,r);if(error)return error;
    if(r->tx_read || r->tx_write || r->rx_read || r->rx_write)return RPM_VONCE_STATE;
    r->stage=4;++r->head_write_attempts;
    if(ops->write32(ctx,0x204,8) || ops->barrier(ctx))return RPM_VONCE_IO;
    uint32_t head;if(read_word(ctx,ops,r,0x204,&head))return RPM_VONCE_IO;
    if(head!=8)return RPM_VONCE_STATE;
    r->head_readback_ok=1;r->stage=5;++r->notify_attempts;
    if(ops->notify(ctx))return RPM_VONCE_IO;
    uint64_t start=ops->now_us(ctx);r->stage=6;
    for(unsigned poll=0;poll<2001;poll++) {
        uint64_t elapsed=ops->now_us(ctx)-start;r->elapsed_us=elapsed;
        if(elapsed>=budget_us)return RPM_VONCE_TIMEOUT;
        error=indices(ctx,ops,r);if(error)return error;
        if(r->tx_write!=8 || r->rx_read || (r->tx_read!=0 && r->tx_read!=8))return RPM_VONCE_STATE;
        if(r->rx_write>=8) {
            if(read_word(ctx,ops,r,0x908,&r->rx_words[0]) ||
               read_word(ctx,ops,r,0x90c,&r->rx_words[1]) || ops->barrier(ctx))return RPM_VONCE_IO;
            /* 同一观察末尾复核本地读者索引和远端发布范围，不修改RX读索引。 */
            uint32_t published=r->rx_write;
            error=indices(ctx,ops,r);if(error)return error;
            if(r->tx_write!=8 || r->rx_read || (r->tx_read!=0 && r->tx_read!=8) ||
               r->rx_write<published)return RPM_VONCE_STATE;
            error=same_toc(ctx,ops,r,first);if(error)return error;
            r->elapsed_us=ops->now_us(ctx)-start;
            if(r->elapsed_us>=budget_us)return RPM_VONCE_TIMEOUT;
            uint8_t input[8];for(unsigned i=0;i<2;i++)for(unsigned j=0;j<4;j++)input[i*4+j]=(uint8_t)(r->rx_words[i]>>(j*8));
            struct rpm_glink_decoded_frame decoded;size_t consumed;
            if(rpm_glink_decode_frame(input,sizeof(input),&decoded,&consumed) || consumed!=8 ||
               (decoded.command!=RPM_GLINK_VERSION && decoded.command!=RPM_GLINK_VERSION_ACK))return RPM_VONCE_PROTOCOL;
            if(decoded.command==RPM_GLINK_VERSION_ACK && decoded.features_or_signals!=0)return RPM_VONCE_PROTOCOL;
            r->peer_command=decoded.command;r->peer_features=decoded.features_or_signals;
            r->peer_control_observed=1;r->stage=7;return 0;
        }
        uint32_t remaining=budget_us-(uint32_t)elapsed;
        ops->delay_us(ctx,remaining<1000?remaining:1000);
    }
    return RPM_VONCE_TIMEOUT;
}
