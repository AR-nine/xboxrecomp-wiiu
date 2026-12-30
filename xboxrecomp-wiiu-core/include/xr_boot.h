#ifndef XR_BOOT_H
#define XR_BOOT_H
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
/* Call on a newly opened log, before the first stdio operation. */
bool xr_boot_log_start(FILE *log);
void xr_boot_checkpoint(void);
/* Only the display owner calls this, after releasing device/queue locks. */
void xr_boot_scanout(const char *phase,unsigned presented,bool ticked);
bool xr_boot_sd_log(void);
static inline bool xr_boot_trace_write(unsigned index,unsigned limit){
    /* Don't serialize a burst of routine register writes on the SD bus. */
    return index<limit&&(index<2||!xr_boot_sd_log());
}
void xr_boot_event(const char *tag,const void *address,size_t bytes);
static inline void xr_boot_stage(const char *stage){xr_boot_event(stage,NULL,0);}
static inline void *xr_boot_calloc(const char *tag,size_t count,size_t size){
    void *p=calloc(count,size);
    xr_boot_event(tag,p,count*size);
    return p;
}
#endif
