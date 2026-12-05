/* SPDX-License-Identifier: MIT */
#include "rpm_glink_toc_capture.h"
int rpm_glink_capture_toc(void *context,const struct rpm_glink_toc_read_ops *ops,
    uint64_t generation,uint32_t msgram_bytes,struct rpm_glink_toc_snapshot *snapshot)
{
    if(!ops || !ops->generation || !ops->read32 || !ops->barrier || !generation ||
       !snapshot || msgram_bytes<256 || (msgram_bytes&7))return RPM_TOC_INVALID;
    struct rpm_glink_toc_snapshot result={0};
    uint8_t second[256];result.generation=generation;
    uint32_t toc_offset=msgram_bytes-256;
    for(unsigned pass=0;pass<2;++pass) {
        if(ops->generation(context)!=generation)return RPM_TOC_STALE;
        if(ops->barrier(context))return RPM_TOC_IO;
        if(ops->generation(context)!=generation)return RPM_TOC_STALE;
        uint8_t *buffer=pass?second:result.raw;
        for(unsigned word=0;word<64;++word) {
            uint32_t value;
            if(ops->read32(context,toc_offset+word*4,&value))return RPM_TOC_IO;
            for(unsigned byte=0;byte<4;++byte)buffer[word*4+byte]=(uint8_t)(value>>(byte*8));
            if(ops->generation(context)!=generation)return RPM_TOC_STALE;
        }
        if(ops->barrier(context))return RPM_TOC_IO;
        if(ops->generation(context)!=generation)return RPM_TOC_STALE;
    }
    for(unsigned i=0;i<256;++i)if(result.raw[i]!=second[i])return RPM_TOC_CHANGED;
    if(rpm_glink_parse_toc(result.raw,sizeof(result.raw),msgram_bytes,&result.layout))return RPM_TOC_LAYOUT;
    *snapshot=result;return 0;
}
