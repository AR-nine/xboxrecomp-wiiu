#ifndef XR_NV2A_WALK_INTERNAL_H
#define XR_NV2A_WALK_INTERNAL_H
#include "xr_nv2a_port.h"

/* The executor owns its DMA aperture until return. A batch handles only
 * interior words of one non-incrementing packet. Declining a batch must
 * leave the executor untouched so the scalar path can resume in order. */
typedef bool (*XrNv2aStreamSink)(uint32_t method,const uint8_t *src,uint32_t count);
/* An incrementing state packet can commit only as a whole. If declined,
 * the scalar path retains the exact failure offset and register history. */
typedef bool (*XrNv2aStateSink)(uint32_t sub,uint32_t method,const uint8_t *src,
                                uint32_t count,uint32_t *shadow);
XrPbResult xr_nv2a_walk_streams(NV2AState *d,XrMemory *mem,uint32_t lo,uint32_t hi,
    uint32_t get,uint32_t put,uint32_t budget,uint32_t *words,bool relative,
    XrNv2aMethodSink owner,XrNv2aStreamSink stream,XrNv2aStateSink state);
#endif
