#ifndef NV2A_WIIU_VERTEX_H
#define NV2A_WIIU_VERTEX_H
#include <stdint.h>
/* Match nv2a_backend_common.c CMP11/CMP10, including the negative endpoints.
 * The caller has already converted guest byte order to a native word. */
static inline void nv2a_cmp_decode(uint32_t w,float out[4]){
    out[0]=((int)((w&2047u)^1024u)-1024)/1023.f;
    out[1]=((int)(((w>>11)&2047u)^1024u)-1024)/1023.f;
    out[2]=((int)((w>>22)^512u)-512)/511.f;
    out[3]=1.f;
}
#endif
