#ifndef XR_BOOT_H
#define XR_BOOT_H
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
/* Call on a newly opened log, before the first stdio operation. */
bool xr_boot_log_start(FILE *log);
void xr_boot_checkpoint(void);
void xr_boot_event(const char *tag,const void *address,size_t bytes);
static inline void xr_boot_stage(const char *stage){xr_boot_event(stage,NULL,0);}
static inline void *xr_boot_calloc(const char *tag,size_t count,size_t size){
    void *p=calloc(count,size);
    xr_boot_event(tag,p,count*size);
    return p;
}
#endif
