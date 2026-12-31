#pragma once
#include <stdatomic.h>
#include <stdint.h>
#include <stddef.h>
void xr_lan_start(const char *path,const _Atomic uint32_t *guest);
void xr_lan_frame(unsigned presented,const char *phase);
void xr_lan_record(const char *line,size_t bytes);
void xr_lan_loop(void);
void xr_lan_audio(void);
void xr_lan_io(const char *phase);
void xr_lan_stop(void);

/* The heartbeat follows wall time even when presentation stalls. */
static inline int xr_lan_due(uint64_t now, uint64_t *next){
    if(now < *next)return 0;
    *next=now+1000000000ull;
    return 1;
}
