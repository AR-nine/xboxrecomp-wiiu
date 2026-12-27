#include "xr_device_sync.h"
#include <coreinit/event.h>
#include <coreinit/time.h>
typedef struct XrCondWaiter {struct XrCondWaiter *next;OSEvent wake;bool granted;} XrCondWaiter;
void xr_device_cond_init(XrDeviceCond *c){OSInitMutex(&c->lock);c->first=c->last=NULL;}
bool xr_device_cond_wait(XrDeviceCond *c,OSMutex *external,const uint32_t *ms){
    if(!c||!external)return false;
    XrCondWaiter w={0};OSInitEvent(&w.wake,false,OS_EVENT_MODE_MANUAL);
    OSLockMutex(&c->lock);if(c->last)c->last->next=&w;else c->first=&w;c->last=&w;
    OSUnlockMutex(external);OSUnlockMutex(&c->lock);
    if(!ms)OSWaitEvent(&w.wake);
    else{uint64_t ticks=((uint64_t)*ms*OSTimerClockSpeed+999)/1000;OSTime start=OSGetSystemTime();
        for(;;){uint64_t elapsed=(uint64_t)(OSGetSystemTime()-start);if(elapsed>=ticks)break;
            if(OSWaitEventWithTimeout(&w.wake,(OSTime)(ticks-elapsed)))break;
            if((uint64_t)(OSGetSystemTime()-start)<ticks)OSSleepTicks(1);
        }
    }
    OSLockMutex(&c->lock);XrCondWaiter *prev=NULL;for(XrCondWaiter *p=c->first;p!=&w;p=p->next)prev=p;
    if(prev)prev->next=w.next;else c->first=w.next;if(c->last==&w)c->last=prev;
    bool ok=w.granted;OSUnlockMutex(&c->lock);OSLockMutex(external);return ok;
}
void xr_device_cond_signal(XrDeviceCond *c,bool all){
    if(!c)return;
    OSLockMutex(&c->lock);for(XrCondWaiter *w=c->first;w;w=w->next)if(!w->granted){w->granted=true;OSSignalEvent(&w->wake);if(!all)break;}OSUnlockMutex(&c->lock);
}
