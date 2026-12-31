#pragma once
#ifndef XR_PROFILE_TOP10
#define XR_PROFILE_TOP10 0
#endif
#include <stdint.h>
#include <coreinit/time.h>
#include <stddef.h>
/* One permanently allocated counter per generated function. Only sites
 * actually reached by a guest thread join the reporter's list. */
typedef struct XrHotSite {
    const char *name;
    struct XrHotSite *next;
    uint32_t linked,calls,ticks;
} XrHotSite;
typedef struct {XrHotSite *site;uint32_t *accounted,start,prior;} XrHotCall;
static inline uint32_t xr_hot_clock(void){
    return (uint32_t)OSGetSystemTime();
}
static inline XrHotCall xr_hot_begin(XrHotSite *site,uint32_t *counter){
    return (XrHotCall){site,counter,xr_hot_clock(),*counter};
}
void xr_hot_finish(XrHotCall *call,uint32_t now);
static inline void xr_hot_leave(XrHotCall *call){xr_hot_finish(call,xr_hot_clock());}
void xr_hot_report(char *text,size_t capacity);
uint32_t *xr_hot_thread_counter(void);
