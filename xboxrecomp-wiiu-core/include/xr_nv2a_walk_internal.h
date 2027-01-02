#ifndef XR_NV2A_WALK_INTERNAL_H
#define XR_NV2A_WALK_INTERNAL_H
#include "xr_nv2a_port.h"

/* The executor owns its DMA aperture until return. Both packet types
 * commit as a whole or decline without publishing any state. In the latter
 * case scalar dispatch preserves the exact fault offset and register history. */
typedef bool (*XrNv2aPacketSink)(uint32_t sub,uint32_t method,const uint8_t *src,
                                uint32_t count,uint32_t *shadow);
const uint8_t *xr_nv2a_snapshot(NV2AState *,const uint8_t *,uint32_t);
void xr_nv2a_snapshot_ready(NV2AState *,const uint8_t *,uint32_t,uint32_t,bool (*)(const uint8_t *,unsigned));
/* Draw returns zero without side effects when it does not own the
 * packet. A committed draw includes its END, even on submission error. */
typedef unsigned (*XrNv2aDrawSink)(const uint8_t *,unsigned,uint32_t,bool *);
typedef bool (*XrNv2aLinearCheck)(const uint8_t *,unsigned);
XrPbResult xr_nv2a_walk_streams(NV2AState *d,XrMemory *mem,uint32_t lo,uint32_t hi,
    uint32_t get,uint32_t put,uint32_t budget,uint32_t *words,bool relative,
    XrNv2aMethodSink owner,XrNv2aPacketSink stream,XrNv2aPacketSink state,XrNv2aLinearCheck check,XrNv2aDrawSink draw);
#endif
