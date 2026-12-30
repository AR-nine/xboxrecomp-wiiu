#include "xr_boot.h"
#include "xr_io.h"
#include <stdlib.h>
#include <string.h>
#include <limits.h>

/* Independent bounded manager: only packets allocated here may be dispatched.
 * Guest fields follow the published Xbox prefix and 0x18 stack layout; host
 * state prevents fabricated guest pointers from becoming kernel ownership. */
enum { MAX_IRPS=64,MAX_STACK=8 };
typedef struct {uint32_t device,routine,context;uint8_t control;} Layer;
typedef struct {
    XrImports *r;uint32_t va,owner,event,iosb,buffer,length,queue_device,key,sequence;
    unsigned count,depth,dispatching;bool queued,active,complete,completing,must;
    Layer layer[MAX_STACK];
} Packet;
struct XrIoState {OSMutex lock;uint32_t serial;Packet packets[MAX_IRPS];};
static bool span(XrMemory *m,uint32_t a,unsigned n){return a&&xr_ram_span(m,a,n);}
static bool read32(XrMemory *m,uint32_t a,uint32_t *v){uint64_t t;if(!span(m,a,4)||!xr_guest_load(m,a,4,&t))return false;*v=(uint32_t)t;return true;}
static uint32_t word(XrMemory *m,uint32_t a){uint32_t v=0;read32(m,a,&v);return v;}
static uint32_t byte(XrMemory *m,uint32_t a){uint64_t v=0;if(span(m,a,1))xr_guest_load(m,a,1,&v);return (uint32_t)v;}
static void put(XrMemory *m,uint32_t a,uint32_t v){xr_guest_store(m,a,4,v);}
static uint32_t stack_at(Packet *p,unsigned index){return p->va+XR_IRP_HEADER+(p->count-1-index)*XR_IO_STACK;}
static void update_location(Packet *p){
    XrMemory *m=p->r->memory;xr_guest_store(m,p->va+0x19,1,p->count+1-p->depth);
    put(m,p->va+XR_IRP_CURRENT,p->depth?stack_at(p,p->depth-1):p->va+XR_IRP_HEADER+p->count*XR_IO_STACK);
}
static Packet *find(XrIoState *io,XrImports *r,uint32_t va){
    if(!va)return NULL;
    for(unsigned i=0;i<MAX_IRPS;i++)if(io->packets[i].va==va&&io->packets[i].r==r)return &io->packets[i];
    return NULL;
}
static void drop(Packet *p){
    XrImports *r=p->r;
    for(unsigned i=0;i<p->count;i++)if(p->layer[i].device)xr_nt_dereference_object(r->nt,r->memory,p->layer[i].device);
    xr_nt_dereference_object(r->nt,r->memory,p->owner);
    xr_pages_free_device(r->pages,p->va);memset(p,0,sizeof *p);
}
static void recycle(Packet *p){if(p->complete&&!p->dispatching&&!p->active&&!p->queued&&!p->completing)drop(p);}
XrIoState *xr_io_create(void){XrIoState *io=xr_boot_calloc("io",1,sizeof *io);if(io)OSInitMutex(&io->lock);return io;}
void xr_io_destroy(XrIoState *io){if(io){for(unsigned i=0;i<MAX_IRPS;i++)if(io->packets[i].va){Packet *p=&io->packets[i];if(p->must&&!p->complete){put(p->r->memory,p->iosb,0xc0000120u);put(p->r->memory,p->iosb+4,0);xr_ke_event_guest(p->r->nt,p->r->memory,p->event,XR_EVENT_SET,NULL);}drop(p);}free(io);}}
static uint32_t build(XrIoState *io,XrImports *r,uint32_t major,uint32_t device,uint32_t buffer,uint32_t length,uint64_t offset,uint32_t event,uint32_t iosb){
    XrMemory *m=r->memory;uint32_t driver,count,va=0;
    if(major>13||!span(m,iosb,8)||xr_ke_event_guest(r->nt,m,event,XR_EVENT_READ,NULL)!=XR_NT_OK||
       (length&&(!span(m,buffer,length)||length>16u*1024u*1024u)))return 0;
    if(xr_nt_device_acquire(r->nt,m,device,&driver,&count))return 0;
    (void)driver;Packet *p=NULL;
    for(unsigned i=0;i<MAX_IRPS;i++)if(!io->packets[i].va){p=&io->packets[i];break;}
    uint32_t size=XR_IRP_HEADER+count*XR_IO_STACK;
    if(!p||!xr_pages_alloc_device(r->pages,size,&va)){xr_nt_dereference_object(r->nt,m,device);return 0;}
    *p=(Packet){.r=r,.va=va,.owner=device,.event=event,.iosb=iosb,.buffer=buffer,.length=length,.count=count};
    xr_guest_store(m,va,2,6);xr_guest_store(m,va+2,2,size);
    put(m,va+8,va+8);put(m,va+12,va+8);put(m,va+XR_IRP_STATUS,XR_IO_PENDING);
    xr_guest_store(m,va+0x18,1,count);put(m,va+0x1c,iosb);put(m,va+0x20,event);put(m,va+0x30,buffer);put(m,va+0x38,length);
    uint32_t s=stack_at(p,0);xr_guest_store(m,s,1,major);put(m,s+4,length);xr_guest_store(m,s+12,8,offset);
    update_location(p);put(m,iosb,XR_IO_PENDING);put(m,iosb+4,0);xr_ke_event_guest(r->nt,m,event,XR_EVENT_RESET,NULL);return va;
}
XrNtStatus xr_io_set_completion(XrImports *r,uint32_t irp,uint32_t routine,uint32_t context,uint8_t control){
    if(!r||!routine||!span(r->memory,routine,1)||!(control&0xe0)||(control&~0xe0))return XR_NT_INVALID_PARAMETER;
    XrIoState *io=xr_nt_io(r->nt);OSLockMutex(&io->lock);Packet *p=find(io,r,irp);
    XrNtStatus st=XR_NT_INVALID_PARAMETER;
    if(p&&!p->complete&&!p->completing&&p->depth<p->count){Layer *l=&p->layer[p->depth];l->routine=routine;l->context=context;l->control=control;st=XR_NT_OK;}
    OSUnlockMutex(&io->lock);return st;
}
static uint32_t complete(Packet *p){
    if(!p||p->complete||p->completing||p->queued)return XR_NT_INVALID_PARAMETER;
    XrImports *r=p->r;XrMemory *m=r->memory;p->completing=true;
    while(p->depth){
        Layer *l=&p->layer[p->depth-1];uint32_t st=word(m,p->va+XR_IRP_STATUS);
        uint32_t condition=byte(m,p->va+0x1b)?0x20:((st&0x80000000u)?0x80:0x40);
        p->depth--;update_location(p);
        if(l->routine&&(l->control&condition)){
            uint32_t args[]={l->device,p->va,l->context},ret;
            if(!xr_recomp_io_callback(r,l->routine,args,3,&ret)){p->completing=false;return XR_NT_INVALID_PARAMETER;}
            if(ret==XR_IO_MORE_PROCESSING){p->completing=false;return ret;}
        }
    }
    uint32_t st=word(m,p->va+XR_IRP_STATUS),done=word(m,p->va+XR_IRP_STATUS+4);
    if(st==XR_IO_PENDING||done>p->length){st=XR_NT_INVALID_PARAMETER;done=0;put(m,p->va+XR_IRP_STATUS,st);put(m,p->va+XR_IRP_STATUS+4,done);}
    if(!span(m,p->iosb,8)){p->completing=false;return XR_NT_INVALID_PARAMETER;}
    put(m,p->iosb,st);put(m,p->iosb+4,done);
    XrNtStatus signal=xr_ke_event_guest(r->nt,m,p->event,XR_EVENT_SET,NULL);
    p->complete=true;p->completing=false;recycle(p);return signal;
}
static uint32_t reject(Packet *p,uint32_t st){
    if(!p||p->complete)return XR_NT_INVALID_PARAMETER;
    put(p->r->memory,p->va+XR_IRP_STATUS,st);put(p->r->memory,p->va+XR_IRP_STATUS+4,0);
    uint32_t res=complete(p);return res?res:st;
}
static uint32_t call_driver(XrIoState *io,XrImports *r,uint32_t device,uint32_t va){
    Packet *p=find(io,r,va);if(!p||p->complete||p->queued||p->completing||p->depth==p->count)return XR_NT_INVALID_PARAMETER;
    if(!p->depth&&device!=p->owner)return XR_NT_INVALID_PARAMETER;
    uint32_t driver,slots;XrNtStatus st=xr_nt_device_acquire(r->nt,r->memory,device,&driver,&slots);if(st)return st;
    (void)slots;Layer *l=&p->layer[p->depth];if(l->device){xr_nt_dereference_object(r->nt,r->memory,device);return XR_NT_INVALID_PARAMETER;}
    l->device=device;uint32_t s=stack_at(p,p->depth++),major=byte(r->memory,s);update_location(p);p->dispatching++;
    if(major>13)st=reject(p,XR_IO_INVALID_REQUEST);
    else if(driver){
        uint32_t routine=word(r->memory,driver+12+major*4),args[]={device,va};
        if(!routine||!xr_recomp_io_callback(r,routine,args,2,&st)){if(!p->complete)st=reject(p,XR_IO_INVALID_REQUEST);else st=XR_NT_INVALID_PARAMETER;}
    }else{
        uint64_t offset=0;uint32_t done=0;
        xr_guest_load(r->memory,s+12,8,&offset);
        if(word(r->memory,s+4)>p->length||((major==10||major==11)&&word(r->memory,s+8)))st=XR_NT_INVALID_PARAMETER;else st=xr_nt_device_io(r->nt,r->memory,device,major,p->buffer,word(r->memory,s+4),(int64_t)offset,word(r->memory,s+12),&done);
        put(r->memory,va+XR_IRP_STATUS,st);put(r->memory,va+XR_IRP_STATUS+4,done);
        uint32_t res=complete(p);if(res)st=res;
    }
    p->dispatching--;recycle(p);return st;
}
/* KDEVICE_QUEUE has a 4-byte header and LIST_ENTRY at device+0x2c.
 * IRP.Tail.DeviceQueueEntry begins at +0x3c. Stable key/sequence ordering. */
static bool earlier(const Packet *a,const Packet *b){return a->key<b->key||(a->key==b->key&&a->sequence<b->sequence);}
static Packet *next_packet(XrIoState *io,uint32_t device){
    Packet *best=NULL;for(unsigned i=0;i<MAX_IRPS;i++){Packet *p=&io->packets[i];if(p->queued&&p->queue_device==device&&(!best||earlier(p,best)))best=p;}return best;
}
static Packet *active_packet(XrIoState *io,uint32_t device){
    for(unsigned i=0;i<MAX_IRPS;i++)if(io->packets[i].active&&io->packets[i].queue_device==device)return &io->packets[i];
    return NULL;
}
static void queue_links(XrIoState *io,XrImports *r,uint32_t device){
    XrMemory *m=r->memory;uint32_t head=device+0x2c,prev=head;Packet *active=active_packet(io,device),*last=NULL;
    for(;;){Packet *best=NULL;
        for(unsigned i=0;i<MAX_IRPS;i++){Packet *p=&io->packets[i];if(p->queued&&p->queue_device==device&&(!last||earlier(last,p))&&(!best||earlier(p,best)))best=p;}
        if(!best)break;
        uint32_t entry=best->va+0x3c;put(m,prev,entry);put(m,entry+4,prev);prev=entry;last=best;
    }
    put(m,prev,head);put(m,head+4,prev);put(m,device+0x10,active?active->va:0);xr_guest_store(m,device+0x2b,1,active!=NULL);
}
static uint32_t start_current(XrIoState *io,Packet *p,uint32_t driver){
    XrImports *r=p->r;uint32_t device=p->queue_device,va=p->va,routine=word(r->memory,driver),args[]={device,va},result=0;
    p->queued=false;p->active=true;xr_guest_store(r->memory,va+0x48,1,0);queue_links(io,r,device);p->dispatching++;
    bool ok=routine&&xr_recomp_io_callback(r,routine,args,2,&result);
    if(!ok){p->active=false;queue_links(io,r,device);if(!p->complete)result=reject(p,XR_IO_INVALID_REQUEST);}
    p->dispatching--;recycle(p);return ok?XR_NT_OK:result;
}
static uint32_t start_packet(XrIoState *io,XrImports *r,const uint32_t *a){
    Packet *p=find(io,r,a[1]);uint32_t key=0,driver,slots;
    if(!p||p->complete||p->queued||p->active||!p->depth||p->layer[p->depth-1].device!=a[0]||a[3]||(a[2]&&!read32(r->memory,a[2],&key)))return XR_NT_INVALID_PARAMETER;
    if(xr_nt_device_acquire(r->nt,r->memory,a[0],&driver,&slots))return XR_NT_INVALID_HANDLE;
    xr_nt_dereference_object(r->nt,r->memory,a[0]);if(!driver||!word(r->memory,driver))return XR_IO_INVALID_REQUEST;
    if(io->serial==UINT32_MAX)return XR_NT_NO_MEMORY;
    p->queue_device=a[0];p->key=key;p->sequence=++io->serial;
    put(r->memory,p->va+0x44,key);
    if(active_packet(io,a[0])){p->queued=true;xr_guest_store(r->memory,p->va+0x48,1,1);queue_links(io,r,a[0]);return XR_NT_OK;}
    return start_current(io,p,driver);
}
static uint32_t start_next(XrIoState *io,XrImports *r,const uint32_t *a){
    if(a[1]>1)return XR_NT_INVALID_PARAMETER;
    uint32_t driver,slots;XrNtStatus st=xr_nt_device_acquire(r->nt,r->memory,a[0],&driver,&slots);if(st)return st;
    Packet *old=active_packet(io,a[0]);if(old){old->active=false;recycle(old);}
    Packet *p=next_packet(io,a[0]);queue_links(io,r,a[0]);
    uint32_t result=p?start_current(io,p,driver):XR_NT_OK;xr_nt_dereference_object(r->nt,r->memory,a[0]);return result;
}
/* Synchronous wrappers own a guest event and IOSB, and wait outside the
 * manager lock. A driver which returns pending must eventually complete. */
static uint32_t synchronous(XrImports *r,unsigned ordinal,const uint32_t *a){
    XrIoState *io=xr_nt_io(r->nt);XrMemory *m=r->memory;uint32_t scratch;
    uint32_t major,device,buffer,length,control=0,input=0,input_length=0,output=0;uint64_t offset=0;
    if(ordinal==85){major=a[0];device=a[1];buffer=a[2];length=a[3];if(a[4]&&(!span(m,a[4],8)||!xr_guest_load(m,a[4],8,&offset)))return XR_NT_INVALID_PARAMETER;}
    else{if(a[7]>1||(a[3]&&!span(m,a[2],a[3]))||(a[6]&&!span(m,a[6],4)))return XR_NT_INVALID_PARAMETER;
        major=a[7]?11:10;device=a[1];input=a[2];input_length=a[3];buffer=a[4];length=a[5];output=a[6];control=a[0];}
    if(!xr_pages_alloc_device(r->pages,32,&scratch))return XR_NT_NO_MEMORY;
    uint32_t result=xr_ke_initialize_event(r->nt,scratch,true,false);
    if(result){xr_pages_free_device(r->pages,scratch);return result;}
    OSLockMutex(&io->lock);uint32_t va=build(io,r,major,device,buffer,length,offset,scratch,scratch+16);
    if(!va)result=XR_NT_INVALID_PARAMETER;
    else{
        Packet *p=find(io,r,va);if(ordinal==84){uint32_t s=stack_at(p,0);put(m,s+8,input_length);put(m,s+12,control);put(m,s+16,input);}
        result=call_driver(io,r,device,va);
        p=find(io,r,va);
        /* A synchronous dispatch that omitted completion is an invalid driver
         * contract, not a successful I/O. Pending remains owned by the driver. */
        if(p&&!p->complete&&result!=XR_IO_PENDING&&!p->queued&&!p->active)result=reject(p,result&0x80000000u?result:XR_NT_INVALID_PARAMETER);
    }
    OSUnlockMutex(&io->lock);
    if(va){
        XrNtStatus wait=xr_ke_wait_for_single_object(r->nt,scratch,NULL);
        result=wait?wait:word(m,scratch+16);if(output)put(m,output,word(m,scratch+20));
    }
    xr_ke_remove_event(r->nt,scratch);xr_pages_free_device(r->pages,scratch);return result;
}
uint32_t xr_io_import(XrImports *r,unsigned ordinal,const uint32_t *a){
    XrIoState *io=xr_nt_io(r->nt);if(!io||!r->pages)return XR_NT_INVALID_PARAMETER;
    if(ordinal==84||ordinal==85)return synchronous(r,ordinal,a);
    OSLockMutex(&io->lock);uint32_t result=XR_NT_INVALID_PARAMETER;Packet *p;
    switch(ordinal){
    case 62:{uint64_t offset=0;result=0;if(!a[4]||(span(r->memory,a[4],8)&&xr_guest_load(r->memory,a[4],8,&offset)))result=build(io,r,a[0],a[1],a[2],a[3],offset,a[5],a[6]);break;}
    case 74:p=find(io,r,a[1]);if(p&&(a[0]==p->owner||(p->depth&&p->layer[p->depth-1].device==a[0])))result=reject(p,XR_IO_INVALID_REQUEST);break;
    case 81:result=start_next(io,r,a);break;
    case 83:result=start_packet(io,r,a);break;
    case 86:result=call_driver(io,r,a[0],a[1]);break;
    case 87:p=find(io,r,a[0]);if(p&&a[1]<=31)result=complete(p);break;
    case 359:p=find(io,r,a[0]);if(p&&!p->complete){p->must=true;result=XR_NT_OK;}break;
    }
    OSUnlockMutex(&io->lock);return result;
}
