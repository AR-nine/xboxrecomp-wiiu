#include "xr_nt_guest.h"
#include "xr_kernel_data.h"
#include <coreinit/event.h>
#include <coreinit/mutex.h>
#include <coreinit/time.h>
#include <coreinit/thread.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#define SLOTS 128u
#define PATH_CAP 1024u
typedef enum { EVENT, SEMAPHORE, TIMER, FILE_OBJECT, LINK_OBJECT, THREAD_OBJECT } Kind;
typedef struct Object {
    Kind kind; unsigned refs; OSMutex lock; XrMemory *shadow_mem;uint32_t shadow_va;
    union { struct { bool manual,signaled; } event;
            struct { uint32_t count,max; } sem;
            struct { bool manual,signaled,active;uint64_t due,period;uint32_t dpc; } timer;
            struct { int fd; unsigned access; char path[PATH_CAP]; } file;char target[PATH_CAP];struct {OSThread *host;uint32_t key;int32_t base,increment;bool done;} thread; } u;
} Object;
typedef struct Waiter { struct Waiter *next; OSEvent wake; bool granted,all; unsigned count; Object *objects[XR_NT_MAX_WAIT]; XrNtStatus result; } Waiter;
typedef struct { Object *obj; uint32_t generation,key; } Slot;
typedef struct {Object *obj;unsigned count;uint32_t address;} Ref;
typedef struct {XrDpcCall call;bool queued,active;} Dpc;
typedef struct Critical {struct Critical *next;uint32_t guest;OSMutex mutex;OSThread *owner;unsigned depth,entrants;} Critical;
struct XrNt { OSMutex lock;uint32_t av_saved;Critical *critical;unsigned critical_count; Slot slot[SLOTS];Object *links[26];Object *running[SLOTS];Ref reference[SLOTS];uint32_t next_reference;XrMemory *reference_memory; char mount[4][PATH_CAP]; Waiter *first,*last; Dpc dpc[SLOTS];uint8_t dpc_queue[SLOTS];unsigned dpc_count;bool dpc_pumping;XrMemory *dpc_memory; };

static Object *make_object(Kind kind){
    Object *o=calloc(1,sizeof *o);if(o){o->kind=kind;o->refs=1;OSInitMutex(&o->lock);}return o;
}
static void drop_locked(Object *o){if(--o->refs==0){if(o->kind==FILE_OBJECT)close(o->u.file.fd);free(o);}}
static void release(XrNt *nt,Object *o){OSLockMutex(&nt->lock);drop_locked(o);OSUnlockMutex(&nt->lock);}
static XrHandle handle_for(unsigned i,const Slot *s){return (s->generation<<8)|(i+1);}
static Slot *find_handle(XrNt *nt,XrHandle h){unsigned i=h&255u;if(!i||i>SLOTS)return NULL;Slot *s=&nt->slot[i-1];return s->obj&&!s->key&&handle_for(i-1,s)==h?s:NULL;}
static Slot *find_key(XrNt *nt,uint32_t key){if(!key)return NULL;for(unsigned i=0;i<SLOTS;i++)if(nt->slot[i].obj&&nt->slot[i].key==key)return &nt->slot[i];return NULL;}
static Ref *find_reference(XrNt *nt,uint32_t va){
    if(!va)return NULL;
    for(unsigned i=0;i<SLOTS;i++)if(nt->reference[i].obj&&nt->reference[i].address==va)return &nt->reference[i];
    return NULL;
}
static Object *resolve_locked(XrNt *nt,uint32_t id,bool keyed){
    Slot *s=keyed?find_key(nt,id):find_handle(nt,id);if(s)return s->obj;
    if(keyed)for(unsigned i=0;i<SLOTS;i++)if(nt->running[i]&&nt->running[i]->u.thread.key==id)return nt->running[i];
    Ref *ref=keyed?find_reference(nt,id):NULL;return ref?ref->obj:NULL;
}
static void update_shadow(Object *o){
    if(o->shadow_mem&&o->kind==EVENT)xr_guest_store(o->shadow_mem,o->shadow_va+4,4,o->u.event.signaled?1:0);
    if(o->shadow_mem&&o->kind==THREAD_OBJECT)xr_guest_store(o->shadow_mem,o->shadow_va+4,4,o->u.thread.done?1:0);
}
static XrNtStatus insert(XrNt *nt,Object *o,uint32_t key,XrHandle *out){
    OSLockMutex(&nt->lock);
    if(key&&((key&(XR_RAM_BYTES-1))>=XR_KERNEL_DATA_BASE||resolve_locked(nt,key,true))){OSUnlockMutex(&nt->lock);return XR_NT_NAME_COLLISION;}
    for(unsigned i=0;i<SLOTS;i++){Slot *s=&nt->slot[i];if(s->obj||s->generation==0xffffffu)continue;
        ++s->generation;s->obj=o;s->key=key;if(out)*out=handle_for(i,s);OSUnlockMutex(&nt->lock);return XR_NT_OK;}
    OSUnlockMutex(&nt->lock);return XR_NT_NO_MEMORY;
}
static Object *acquire(XrNt *nt,uint32_t id,bool keyed,Kind kind){
    if(!nt)return NULL;
    OSLockMutex(&nt->lock);Slot *s=keyed?find_key(nt,id):find_handle(nt,id);
    Object *o=s&&s->obj->kind==kind?s->obj:NULL;if(o)++o->refs;OSUnlockMutex(&nt->lock);return o;
}
static XrNtStatus remove_id(XrNt *nt,uint32_t id,bool keyed){
    if(!nt)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Slot *s=keyed?find_key(nt,id):find_handle(nt,id);
    if(!s){OSUnlockMutex(&nt->lock);return XR_NT_INVALID_HANDLE;}Object *o=s->obj;s->obj=NULL;s->key=0;drop_locked(o);OSUnlockMutex(&nt->lock);return XR_NT_OK;
}
XrNt *xr_nt_create(const XrMounts *m){
    if(!m)return NULL;
    const char *paths[]={m->d,m->t,m->u,m->z};XrNt *nt=calloc(1,sizeof *nt);if(!nt)return NULL;
    for(unsigned i=0;i<4;i++){if(!paths[i]||!*paths[i]||strlen(paths[i])>=PATH_CAP){free(nt);return NULL;}strcpy(nt->mount[i],paths[i]);}
    OSInitMutex(&nt->lock);return nt;
}
XrNt *xr_nt_create_app_mounts(const char *root){
    if(!root||!*root||strlen(root)>PATH_CAP-8)return NULL;
    char d[PATH_CAP],t[PATH_CAP],u[PATH_CAP],z[PATH_CAP];
    const char *slash=root[strlen(root)-1]=='/'?"":"/";
    snprintf(d,sizeof d,"%s%sgame",root,slash);snprintf(t,sizeof t,"%s%sT",root,slash);
    snprintf(u,sizeof u,"%s%sU",root,slash);snprintf(z,sizeof z,"%s%sZ",root,slash);
    XrMounts m={d,t,u,z};return xr_nt_create(&m);
}
void xr_nt_destroy(XrNt *nt){if(!nt)return;for(unsigned i=0;i<SLOTS;i++)if(nt->slot[i].obj)drop_locked(nt->slot[i].obj);for(unsigned i=0;i<26;i++)if(nt->links[i])drop_locked(nt->links[i]);for(unsigned i=0;i<SLOTS;i++)if(nt->running[i])drop_locked(nt->running[i]);for(unsigned i=0;i<SLOTS;i++){Ref *r=&nt->reference[i];if(r->obj){Object *o=r->obj;if(o->shadow_mem)memset(xr_ram_span(o->shadow_mem,o->shadow_va,XR_OBJECT_REGION_STRIDE),0,XR_OBJECT_REGION_STRIDE);o->shadow_mem=NULL;o->shadow_va=0;while(r->count){r->count--;drop_locked(o);}}}while(nt->critical){Critical *next=nt->critical->next;free(nt->critical);nt->critical=next;}free(nt);}
XrNtStatus xr_nt_close(XrNt *nt,XrHandle h){return remove_id(nt,h,false);}
XrNtStatus xr_nt_duplicate(XrNt *nt,XrHandle h,uint32_t options,XrHandle *out){
    if(!nt||!out||(options&~3u))return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Slot *source=find_handle(nt,h);
    if(!source){OSUnlockMutex(&nt->lock);return XR_NT_INVALID_HANDLE;}
    XrNtStatus r=XR_NT_NO_MEMORY;for(unsigned i=0;i<SLOTS;i++){
        Slot *dst=&nt->slot[i];if(dst->obj||dst->generation==0xffffffu)continue;
        ++dst->generation;dst->obj=source->obj;dst->key=0;++dst->obj->refs;*out=handle_for(i,dst);
        if(options&1u){Object *o=source->obj;source->obj=NULL;source->key=0;drop_locked(o);}
        r=XR_NT_OK;break;
    }OSUnlockMutex(&nt->lock);return r;
}

static int drive_letter(char c){if(c>='a'&&c<='z')c=(char)(c-'a'+'A');return c>='A'&&c<='Z'?c-'A':-1;}
static const char *strip_namespace(const char *p){if(!strncasecmp(p,"\\??\\",4))return p+4;if(!strncasecmp(p,"\\DosDevices\\",12))return p+12;return p;}
static int link_index(const char *name){if(!name)return -1;const char *p=strip_namespace(name);if(!p[0]||p[1]!=':'||p[2])return -1;int i=drive_letter(p[0]);return i==3||i==19||i==20||i==25?-1:i;}
static bool base_target(const char *name){if(!name)return false;const char *p=strip_namespace(name);if(!strncasecmp(p,"\\Device\\CdRom0",14))return !p[14]||p[14]=='\\'||p[14]=='/';int i=drive_letter(p[0]);return (i==3||i==19||i==20||i==25)&&p[1]==':'&&(p[2]=='\\'||p[2]=='/');}
static bool sep(char c){return c=='/'||c=='\\';}
XrNtStatus xr_nt_path(XrNt *nt,const char *guest,char *host,size_t cap,bool write){
    if(!nt||!guest||!host||!cap)return XR_NT_INVALID_PARAMETER;
    const char *p=guest;unsigned drive;
    if(!strncasecmp(p,"\\??\\",4))p+=4;else if(!strncasecmp(p,"\\DosDevices\\",12))p+=12;
    if(!strncasecmp(p,"\\Device\\CdRom0",14)&&(p[14]==0||sep(p[14]))){drive=0;p+=14;}
    else {if(!p[0]||p[1]!=':'||!sep(p[2]))return XR_NT_INVALID_PARAMETER;
        switch(p[0]){case 'D':case 'd':drive=0;break;case 'T':case 't':drive=1;break;case 'U':case 'u':drive=2;break;case 'Z':case 'z':drive=3;break;default:{
            int idx=drive_letter(p[0]);if(idx<0)return XR_NT_INVALID_PARAMETER;
            char expanded[PATH_CAP];OSLockMutex(&nt->lock);Object *link=nt->links[idx];
            if(!link){OSUnlockMutex(&nt->lock);return XR_NT_INVALID_PARAMETER;}
            int n=snprintf(expanded,sizeof expanded,"%s%s",link->u.target,p+2);OSUnlockMutex(&nt->lock);
            if(n<0||(size_t)n>=sizeof expanded)return XR_NT_INVALID_PARAMETER;
            return xr_nt_path(nt,expanded,host,cap,write);
        }}p+=2;}
    if(write&&drive==0)return XR_NT_ACCESS_DENIED;
    size_t used=strlen(nt->mount[drive]);if(used>=cap)return XR_NT_INVALID_PARAMETER;memcpy(host,nt->mount[drive],used+1);
    while(*p){while(sep(*p))p++;if(!*p)break;const char *start=p;while(*p&&!sep(*p)){
        unsigned char c=(unsigned char)*p;if(c<32||strchr(":*?\"<>|",c))return XR_NT_INVALID_PARAMETER;p++;}
        size_t len=(size_t)(p-start);if((len==1&&start[0]=='.')||(len==2&&start[0]=='.'&&start[1]=='.')||start[len-1]=='.'||start[len-1]==' ')return XR_NT_ACCESS_DENIED;
        bool slash=used&&host[used-1]!='/';if(len>=cap-used||(slash&&len>=cap-used-1))return XR_NT_INVALID_PARAMETER;
        if(slash)host[used++]='/';
        memcpy(host+used,start,len);used+=len;host[used]=0;
    }return XR_NT_OK;
}

static XrNtStatus create_event(XrNt *nt,uint32_t key,bool manual,bool initial,XrHandle *out){
    if(!nt||(!key&&!out))return XR_NT_INVALID_PARAMETER;
    Object *o=make_object(EVENT);if(!o)return XR_NT_NO_MEMORY;
    o->u.event.manual=manual;o->u.event.signaled=initial;XrNtStatus r=insert(nt,o,key,out);if(r!=XR_NT_OK)free(o);return r;
}
XrNtStatus xr_nt_create_event(XrNt *nt,bool manual,bool initial,XrHandle *out){return create_event(nt,0,manual,initial,out);}
XrNtStatus xr_ke_initialize_event(XrNt *nt,uint32_t key,bool manual,bool initial){if(!key||(key&3))return XR_NT_INVALID_PARAMETER;return create_event(nt,key,manual,initial,NULL);}
static Dpc *find_dpc(XrNt *nt,uint32_t va);
static bool dpc_enqueue_locked(XrNt *nt,Dpc *d,uint32_t a,uint32_t b);
static void timer_refresh(XrNt *nt,Object *o){
    if(o->kind!=TIMER||!o->u.timer.active)return;
    uint64_t now=(uint64_t)OSGetSystemTime();if(now<o->u.timer.due)return;
    o->u.timer.signaled=true;
    if(o->u.timer.dpc)dpc_enqueue_locked(nt,find_dpc(nt,o->u.timer.dpc),0,0);
    uint64_t period=o->u.timer.period;
    if(!period)o->u.timer.active=false;
    else{uint64_t steps=(now-o->u.timer.due)/period+1;
        if(steps>(UINT64_MAX-o->u.timer.due)/period)o->u.timer.active=false;
        else o->u.timer.due+=steps*period;}
}
static bool signaled(XrNt *nt,Object *o){
    if(o->kind==TIMER){timer_refresh(nt,o);return o->u.timer.signaled;}
    return o->kind==THREAD_OBJECT?o->u.thread.done:o->kind==EVENT?o->u.event.signaled:o->u.sem.count!=0;
}
static void consume(Object *o){if(o->kind==THREAD_OBJECT)return;if(o->kind==SEMAPHORE)--o->u.sem.count;else if(o->kind==TIMER){if(!o->u.timer.manual)o->u.timer.signaled=false;}else if(!o->u.event.manual){o->u.event.signaled=false;update_shadow(o);}}
static bool grant(XrNt *nt,Waiter *w){
    if(w->all){for(unsigned i=0;i<w->count;i++)if(!signaled(nt,w->objects[i]))return false;
        for(unsigned i=0;i<w->count;i++)consume(w->objects[i]);
        w->result=XR_NT_OK;}
    else{unsigned i=0;while(i<w->count&&!signaled(nt,w->objects[i]))i++;if(i==w->count)return false;consume(w->objects[i]);w->result=i;}
    return w->granted=true;
}
static void dispatch_locked(XrNt *nt){for(Waiter *w=nt->first;w;w=w->next)if(!w->granted&&grant(nt,w))OSSignalEvent(&w->wake);}
static XrNtStatus set_event(XrNt *nt,uint32_t id,bool keyed,bool set,bool *previous){
    if(!nt)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Object *o=resolve_locked(nt,id,keyed);
    if(!o||o->kind!=EVENT){OSUnlockMutex(&nt->lock);return XR_NT_INVALID_HANDLE;}
    if(previous)*previous=o->u.event.signaled;
    o->u.event.signaled=set;update_shadow(o);
    if(set)dispatch_locked(nt);
    OSUnlockMutex(&nt->lock);return XR_NT_OK;
}
XrNtStatus xr_nt_set_event(XrNt *nt,XrHandle h,bool *p){return set_event(nt,h,false,true,p);}
XrNtStatus xr_nt_reset_event(XrNt *nt,XrHandle h,bool *p){return set_event(nt,h,false,false,p);}
XrNtStatus xr_ke_set_event(XrNt *nt,uint32_t k,bool *p){return set_event(nt,k,true,true,p);}
XrNtStatus xr_ke_reset_event(XrNt *nt,uint32_t k,bool *p){return set_event(nt,k,true,false,p);}
XrNtStatus xr_ke_remove_event(XrNt *nt,uint32_t k){return remove_id(nt,k,true);}
static XrNtStatus create_sem(XrNt *nt,uint32_t key,uint32_t initial,uint32_t maximum,XrHandle *out){
    if(!nt||(!key&&!out)||!maximum||initial>maximum||maximum>INT32_MAX)return XR_NT_INVALID_PARAMETER;
    Object *o=make_object(SEMAPHORE);if(!o)return XR_NT_NO_MEMORY;o->u.sem.count=initial;o->u.sem.max=maximum;
    XrNtStatus r=insert(nt,o,key,out);if(r)free(o);return r;
}
XrNtStatus xr_nt_create_semaphore(XrNt *nt,uint32_t i,uint32_t m,XrHandle *out){return create_sem(nt,0,i,m,out);}
XrNtStatus xr_ke_initialize_semaphore(XrNt *nt,uint32_t key,uint32_t i,uint32_t m){return !key||(key&3)?XR_NT_INVALID_PARAMETER:create_sem(nt,key,i,m,NULL);}
static XrNtStatus release_sem(XrNt *nt,uint32_t id,bool keyed,uint32_t count,uint32_t *previous){
    if(!nt||!count)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Object *o=resolve_locked(nt,id,keyed);
    XrNtStatus r=XR_NT_OK;if(!o||o->kind!=SEMAPHORE)r=XR_NT_INVALID_HANDLE;
    else if(count>o->u.sem.max-o->u.sem.count)r=XR_NT_SEMAPHORE_LIMIT;
    else{if(previous)*previous=o->u.sem.count;o->u.sem.count+=count;dispatch_locked(nt);}
    OSUnlockMutex(&nt->lock);return r;
}
XrNtStatus xr_nt_release_semaphore(XrNt *nt,XrHandle h,uint32_t n,uint32_t *p){return release_sem(nt,h,false,n,p);}
XrNtStatus xr_ke_release_semaphore(XrNt *nt,uint32_t k,uint32_t n,uint32_t *p){return release_sem(nt,k,true,n,p);}
static OSTime relative_ticks(int64_t t){uint64_t units=(uint64_t)(-(t+1))+1,hz=OSTimerClockSpeed;
    uint64_t secs=units/10000000u,rem=units%10000000u;if(secs>(uint64_t)INT64_MAX/hz)return INT64_MAX;
    uint64_t ticks=secs*hz+(rem*hz+9999999)/10000000u;return ticks>(uint64_t)INT64_MAX?INT64_MAX:(OSTime)ticks;
}
XrNtStatus xr_ke_timer_init(XrNt *nt,uint32_t key,bool manual){
    if(!nt||!key||(key&3))return XR_NT_INVALID_PARAMETER;
    Object *o=make_object(TIMER);if(!o)return XR_NT_NO_MEMORY;
    o->u.timer.manual=manual;XrNtStatus r=insert(nt,o,key,NULL);if(r)free(o);return r;
}
XrNtStatus xr_ke_timer_set_dpc(XrNt *nt,uint32_t key,int64_t due,int32_t period,uint32_t dpc,bool *previous){
    if(!nt||due>0||period<0)return XR_NT_NOT_SUPPORTED;
    OSLockMutex(&nt->lock);Slot *s=find_key(nt,key);Object *o=s?s->obj:NULL;
    if(!o||o->kind!=TIMER){OSUnlockMutex(&nt->lock);return XR_NT_INVALID_HANDLE;}
    timer_refresh(nt,o);if(previous)*previous=o->u.timer.active;
    if(dpc&&!find_dpc(nt,dpc)){OSUnlockMutex(&nt->lock);return XR_NT_NOT_SUPPORTED;}
    o->u.timer.dpc=dpc;
    uint64_t ticks=due?(uint64_t)relative_ticks(due):0;
    uint64_t now=(uint64_t)OSGetSystemTime();o->u.timer.due=ticks>UINT64_MAX-now?UINT64_MAX:now+ticks;
    o->u.timer.period=((uint64_t)period*OSTimerClockSpeed+999u)/1000u;
    o->u.timer.active=true;o->u.timer.signaled=false;
    dispatch_locked(nt);OSUnlockMutex(&nt->lock);return XR_NT_OK;
}
XrNtStatus xr_ke_timer_set(XrNt *nt,uint32_t key,int64_t due,int32_t period,bool *previous){return xr_ke_timer_set_dpc(nt,key,due,period,0,previous);}
XrNtStatus xr_ke_timer_cancel(XrNt *nt,uint32_t key,bool *previous){
    if(!nt)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Slot *s=find_key(nt,key);Object *o=s?s->obj:NULL;
    if(!o||o->kind!=TIMER){OSUnlockMutex(&nt->lock);return XR_NT_INVALID_HANDLE;}
    timer_refresh(nt,o);if(previous)*previous=o->u.timer.active;o->u.timer.active=false;
    OSUnlockMutex(&nt->lock);return XR_NT_OK;
}
XrNtStatus xr_nt_wait_many(XrNt *nt,const uint32_t *ids,unsigned count,bool keyed,bool all,const int64_t *timeout){
    if(!nt||!ids||!count||count>XR_NT_MAX_WAIT)return XR_NT_INVALID_PARAMETER;
    if(timeout&&*timeout>0)return XR_NT_NOT_SUPPORTED;
    Waiter w={.count=count,.all=all};bool timer_wait=false;OSLockMutex(&nt->lock);XrNtStatus r=XR_NT_OK;
    for(unsigned i=0;i<count;i++){
        Object *o=resolve_locked(nt,ids[i],keyed);
        if(!o||(o->kind!=EVENT&&o->kind!=SEMAPHORE&&o->kind!=TIMER&&o->kind!=THREAD_OBJECT)){r=XR_NT_INVALID_HANDLE;goto done;}
        for(unsigned j=0;j<i;j++)if(w.objects[j]==o){r=XR_NT_INVALID_PARAMETER;goto done;}
        w.objects[i]=o;++o->refs;if(o->kind==TIMER)timer_wait=true;
    }
    if(grant(nt,&w))r=w.result;
    else if(timeout&&!*timeout)r=XR_NT_TIMEOUT;
    else {OSInitEvent(&w.wake,false,OS_EVENT_MODE_MANUAL);
        if(nt->last)nt->last->next=&w;else nt->first=&w;nt->last=&w;OSUnlockMutex(&nt->lock);
        if(timer_wait){
            const OSTime quantum=(OSTime)((OSTimerClockSpeed+999u)/1000u);
            OSTime start=OSGetSystemTime(),duration=timeout?relative_ticks(*timeout):INT64_MAX;
            for(;;){
                OSTime elapsed=OSGetSystemTime()-start;
                if(timeout&&elapsed>=duration)break;
                OSTime step=timeout&&duration-elapsed<quantum?duration-elapsed:quantum;
                if(OSWaitEventWithTimeout(&w.wake,step))break;
                OSLockMutex(&nt->lock);dispatch_locked(nt);bool granted=w.granted;OSUnlockMutex(&nt->lock);
                if(granted)break;
            }
        }else if(timeout){
            OSTime duration=relative_ticks(*timeout),start=OSGetSystemTime();
            /* Recheck the clock rather than reporting an early NT timeout. */
            for(;;){OSTime elapsed=OSGetSystemTime()-start;if(elapsed>=duration)break;
                if(OSWaitEventWithTimeout(&w.wake,duration-elapsed))break;
                if(OSGetSystemTime()-start<duration)OSSleepTicks(1);
            }
        }else OSWaitEvent(&w.wake);
        OSLockMutex(&nt->lock);Waiter *prev=NULL;for(Waiter *cur=nt->first;cur!=&w;cur=cur->next)prev=cur;
        if(prev)prev->next=w.next;else nt->first=w.next;if(nt->last==&w)nt->last=prev;
        r=w.granted?w.result:XR_NT_TIMEOUT;
    }
done:
    for(unsigned i=0;i<count;i++)if(w.objects[i])drop_locked(w.objects[i]);
    OSUnlockMutex(&nt->lock);return r;
}
XrNtStatus xr_nt_wait(XrNt *nt,XrHandle h,const int64_t *t){return xr_nt_wait_many(nt,&h,1,false,false,t);}
XrNtStatus xr_ke_wait_for_single_object(XrNt *nt,uint32_t k,const int64_t *t){return xr_nt_wait_many(nt,&k,1,true,false,t);}

static XrNtStatus from_errno(int e){switch(e){case ENOENT:return XR_NT_NAME_NOT_FOUND;case EEXIST:return XR_NT_NAME_COLLISION;case EACCES:case EPERM:case EROFS:return XR_NT_ACCESS_DENIED;case ENOMEM:case EMFILE:case ENFILE:return XR_NT_NO_MEMORY;default:return XR_NT_IO_ERROR;}}
XrNtStatus xr_nt_create_file(XrNt *nt,const char *guest,unsigned access,unsigned disp,XrHandle *out){
    if(!out||!access||(access&~3u)||disp<1||disp>5)return XR_NT_INVALID_PARAMETER;
    if(disp!=XR_FILE_OPEN&&!(access&XR_FILE_WRITE))return XR_NT_ACCESS_DENIED;
    char path[PATH_CAP];XrNtStatus r=xr_nt_path(nt,guest,path,sizeof path,(access&XR_FILE_WRITE)!=0);if(r)return r;
    int flags=access==3?O_RDWR:access==XR_FILE_WRITE?O_WRONLY:O_RDONLY;
    if(disp==XR_FILE_CREATE)flags|=O_CREAT|O_EXCL;else if(disp==XR_FILE_OPEN_IF)flags|=O_CREAT;else if(disp==XR_FILE_OVERWRITE)flags|=O_TRUNC;else if(disp==XR_FILE_OVERWRITE_IF)flags|=O_CREAT|O_TRUNC;
    Object *o=make_object(FILE_OBJECT);if(!o)return XR_NT_NO_MEMORY;int fd=open(path,flags,0666);if(fd<0){r=from_errno(errno);free(o);return r;}
    struct stat st;if(fstat(fd,&st)||!S_ISREG(st.st_mode)){close(fd);free(o);return XR_NT_NOT_SUPPORTED;}
    o->u.file.fd=fd;o->u.file.access=access;memcpy(o->u.file.path,path,strlen(path)+1);r=insert(nt,o,0,out);if(r){close(fd);free(o);}return r;
}
static XrNtStatus transfer(XrNt *nt,XrHandle h,void *buf,size_t n,const int64_t *off,size_t *done,bool writing){
    if(done)*done=0;
    if((!buf&&n)||n>INT_MAX||(off&&(*off<0||*off>LONG_MAX)))return XR_NT_INVALID_PARAMETER;
    Object *o=acquire(nt,h,false,FILE_OBJECT);if(!o)return XR_NT_INVALID_HANDLE;
    OSLockMutex(&o->lock);XrNtStatus r=XR_NT_OK;
    if(!(o->u.file.access&(writing?XR_FILE_WRITE:XR_FILE_READ)))r=XR_NT_ACCESS_DENIED;
    else if(off&&lseek(o->u.file.fd,(off_t)*off,SEEK_SET)<0)r=from_errno(errno);
    else if(n){size_t total=0;while(total<n){
        ssize_t got=writing?write(o->u.file.fd,(uint8_t *)buf+total,n-total):read(o->u.file.fd,(uint8_t *)buf+total,n-total);
        if(got<0){if(errno==EINTR)continue;r=from_errno(errno);break;}
        if(!got){if(writing)r=XR_NT_IO_ERROR;else if(!total)r=XR_NT_EOF;break;}total+=(size_t)got;
    }if(done)*done=total;}
    OSUnlockMutex(&o->lock);release(nt,o);return r;
}
XrNtStatus xr_nt_read_file(XrNt *nt,XrHandle h,void *p,size_t n,const int64_t *off,size_t *done){return transfer(nt,h,p,n,off,done,false);}
XrNtStatus xr_nt_write_file(XrNt *nt,XrHandle h,const void *p,size_t n,const int64_t *off,size_t *done){return transfer(nt,h,(void *)p,n,off,done,true);}
XrNtStatus xr_nt_flush_file(XrNt *nt,XrHandle h){Object *o=acquire(nt,h,false,FILE_OBJECT);if(!o)return XR_NT_INVALID_HANDLE;OSLockMutex(&o->lock);XrNtStatus r=fsync(o->u.file.fd)==0?XR_NT_OK:from_errno(errno);OSUnlockMutex(&o->lock);release(nt,o);return r;}

XrNtStatus xr_nt_file_info(XrNt *nt,XrHandle h,XrFileInfo *out){
    if(!out)return XR_NT_INVALID_PARAMETER;
    Object *o=acquire(nt,h,false,FILE_OBJECT);if(!o)return XR_NT_INVALID_HANDLE;
    struct stat st;OSLockMutex(&o->lock);off_t pos=lseek(o->u.file.fd,0,SEEK_CUR);
    XrNtStatus r=XR_NT_OK;
    if(pos<0||fstat(o->u.file.fd,&st))r=from_errno(errno);
    else if(st.st_size<0)r=XR_NT_IO_ERROR;
    else{out->size=(uint64_t)st.st_size;out->position=(uint64_t)pos;
        out->allocation=(out->size+4095u)&~UINT64_C(4095);out->links=(uint32_t)st.st_nlink;}
    OSUnlockMutex(&o->lock);release(nt,o);return r;
}
XrNtStatus xr_nt_file_set_position(XrNt *nt,XrHandle h,uint64_t pos){
    if(pos>LONG_MAX)return XR_NT_INVALID_PARAMETER;
    Object *o=acquire(nt,h,false,FILE_OBJECT);if(!o)return XR_NT_INVALID_HANDLE;
    OSLockMutex(&o->lock);XrNtStatus r=lseek(o->u.file.fd,(off_t)pos,SEEK_SET)<0?from_errno(errno):XR_NT_OK;
    OSUnlockMutex(&o->lock);release(nt,o);return r;
}
XrNtStatus xr_nt_file_set_size(XrNt *nt,XrHandle h,uint64_t size){
    if(size>LONG_MAX)return XR_NT_INVALID_PARAMETER;
    Object *o=acquire(nt,h,false,FILE_OBJECT);if(!o)return XR_NT_INVALID_HANDLE;
    OSLockMutex(&o->lock);XrNtStatus r=!(o->u.file.access&XR_FILE_WRITE)?XR_NT_ACCESS_DENIED:
        (ftruncate(o->u.file.fd,(off_t)size)?from_errno(errno):XR_NT_OK);
    OSUnlockMutex(&o->lock);release(nt,o);return r;
}
XrNtStatus xr_nt_volume_info(XrNt *nt,XrHandle h,XrVolumeInfo *out){
    if(!out)return XR_NT_INVALID_PARAMETER;
    Object *o=acquire(nt,h,false,FILE_OBJECT);if(!o)return XR_NT_INVALID_HANDLE;
    struct statvfs st;OSLockMutex(&o->lock);
    XrNtStatus r=XR_NT_OK;
    if(statvfs(o->u.file.path,&st))r=from_errno(errno);
    else{uint64_t block=st.f_frsize?st.f_frsize:st.f_bsize;if(!block||st.f_blocks>UINT64_MAX/block||st.f_bavail>UINT64_MAX/block)r=XR_NT_IO_ERROR;
        else{out->total=(uint64_t)st.f_blocks*block/16384;out->available=(uint64_t)st.f_bavail*block/16384;}}
    OSUnlockMutex(&o->lock);release(nt,o);return r;
}
/* Guest critical section bodies cannot contain native OSMutex structures or
 * host pointers. Shadows belong to this NT instance and survive until its
 * clients are quiescent. The registry lock is never held while blocking. */
static Critical *critical_find(XrNt *nt,uint32_t guest,bool create){
    for(Critical *c=nt->critical;c;c=c->next)if(c->guest==guest)return c;
    if(!create||nt->critical_count>=1024)return NULL;
    Critical *c=calloc(1,sizeof *c);if(!c)return NULL;
    c->guest=guest;OSInitMutex(&c->mutex);c->next=nt->critical;nt->critical=c;nt->critical_count++;return c;
}
XrNtStatus xr_nt_critical_init(XrNt *nt,uint32_t guest){
    if(!nt||!guest||(guest&3))return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Critical *c=critical_find(nt,guest,true);
    XrNtStatus st=!c?XR_NT_NO_MEMORY:c->entrants?XR_NT_INVALID_PARAMETER:XR_NT_OK;
    OSUnlockMutex(&nt->lock);return st;
}
XrNtStatus xr_nt_critical_enter(XrNt *nt,uint32_t guest){
    if(!nt||!guest||(guest&3))return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Critical *c=critical_find(nt,guest,true);
    if(c)c->entrants++;
    OSUnlockMutex(&nt->lock);if(!c)return XR_NT_NO_MEMORY;
    OSLockMutex(&c->mutex);OSLockMutex(&nt->lock);
    c->owner=OSGetCurrentThread();c->depth++;
    OSUnlockMutex(&nt->lock);return XR_NT_OK;
}
XrNtStatus xr_nt_critical_leave(XrNt *nt,uint32_t guest){
    if(!nt||!guest||(guest&3))return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Critical *c=critical_find(nt,guest,false);
    if(!c||!c->depth||c->owner!=OSGetCurrentThread()){OSUnlockMutex(&nt->lock);return XR_NT_INVALID_PARAMETER;}
    if(!--c->depth)c->owner=NULL;
    c->entrants--;OSUnlockMutex(&nt->lock);OSUnlockMutex(&c->mutex);return XR_NT_OK;
}uint32_t xr_nt_av_saved(XrNt *nt){if(!nt)return 0;OSLockMutex(&nt->lock);uint32_t v=nt->av_saved;OSUnlockMutex(&nt->lock);return v;}
void xr_nt_set_av_saved(XrNt *nt,uint32_t guest){if(nt){OSLockMutex(&nt->lock);nt->av_saved=guest;OSUnlockMutex(&nt->lock);}}
/* POSIX ctime is the closest available creation surrogate on CafeOS SD. */
static uint64_t unix_filetime(time_t t){int64_t s=(int64_t)t;return s < -INT64_C(11644473600)||s > INT64_C(1833029931770)?0:(uint64_t)(s+INT64_C(11644473600))*10000000u;}
XrNtStatus xr_nt_query_attributes(XrNt *nt,const char *guest,XrFileAttributes *out){
    if(!out)return XR_NT_INVALID_PARAMETER;
    char host[PATH_CAP];XrNtStatus r=xr_nt_path(nt,guest,host,sizeof host,false);if(r)return r;
    struct stat st;if(stat(host,&st))return from_errno(errno);
    if(!S_ISREG(st.st_mode)&&!S_ISDIR(st.st_mode))return XR_NT_NOT_SUPPORTED;
    if(st.st_size<0)return XR_NT_IO_ERROR;
    out->creation=unix_filetime(st.st_ctime);out->access=unix_filetime(st.st_atime);out->write=unix_filetime(st.st_mtime);out->change=out->write;
    out->size=S_ISDIR(st.st_mode)?0:(uint64_t)st.st_size;out->allocation=(out->size+4095u)&~UINT64_C(4095);
    out->attributes=S_ISDIR(st.st_mode)?0x10u:0x80u;
    if(!(st.st_mode&S_IWUSR))out->attributes=(out->attributes&~0x80u)|1u;
    return XR_NT_OK;
}
XrNtStatus xr_nt_delete_file(XrNt *nt,const char *guest){
    char host[PATH_CAP];XrNtStatus r=xr_nt_path(nt,guest,host,sizeof host,true);if(r)return r;
    /* Only regular files within the explicit writable drive mounts. No dirs. */
    struct stat st;if(stat(host,&st))return from_errno(errno);
    if(!S_ISREG(st.st_mode))return XR_NT_ACCESS_DENIED;
    return unlink(host)?from_errno(errno):XR_NT_OK;
}
/* Supported bodies are an event dispatcher header or an opaque file token.
 * Never return native pointers. Monotonic cells prevent stale-pointer ABA. */
XrNtStatus xr_nt_reference_object(XrNt *nt,XrMemory *m,XrHandle h,uint32_t type,uint32_t *guest){
    if(!nt||!m||!m->ram||!guest)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);XrNtStatus st=XR_NT_INVALID_HANDLE;Slot *s=find_handle(nt,h);
    if(!s)goto done;
    Object *o=s->obj;unsigned ordinal=o->kind==EVENT?16:o->kind==FILE_OBJECT?71:o->kind==THREAD_OBJECT?259:0;
    if(!ordinal){st=XR_NT_NOT_SUPPORTED;goto done;}
    if(type&&type!=xr_kernel_data_type(m,ordinal)){st=XR_NT_OBJECT_TYPE_MISMATCH;goto done;}
    if(nt->reference_memory&&nt->reference_memory!=m){st=XR_NT_INVALID_PARAMETER;goto done;}
    if(o->refs==UINT_MAX){st=XR_NT_NO_MEMORY;goto done;}
    Ref *free_ref=NULL;
    for(unsigned i=0;i<SLOTS;i++){
        Ref *r=&nt->reference[i];if(!r->obj){if(!free_ref)free_ref=r;continue;}
        if(r->obj==o){r->count++;o->refs++;*guest=r->address;st=XR_NT_OK;goto done;}
    }
    if(!free_ref||nt->next_reference>=XR_OBJECT_REGION_CAPACITY){st=XR_NT_NO_MEMORY;goto done;}
    uint32_t va=XR_KERNEL_DATA_BASE+XR_OBJECT_REGION_OFFSET+nt->next_reference*XR_OBJECT_REGION_STRIDE;
    void *p=xr_ram_span(m,va,XR_OBJECT_REGION_STRIDE);if(!p){st=XR_NT_INVALID_PARAMETER;goto done;}
    memset(p,0,XR_OBJECT_REGION_STRIDE);
    if(o->kind==EVENT){
        xr_guest_store(m,va,1,o->u.event.manual?0:1);xr_guest_store(m,va+2,1,4);
        xr_guest_store(m,va+4,4,o->u.event.signaled?1:0);xr_guest_store(m,va+8,4,va+8);xr_guest_store(m,va+12,4,va+8);
    }
    else if(o->kind==THREAD_OBJECT){xr_guest_store(m,va,1,6);xr_guest_store(m,va+2,1,4);xr_guest_store(m,va+4,4,o->u.thread.done?1:0);xr_guest_store(m,va+8,4,va+8);xr_guest_store(m,va+12,4,va+8);}
    else xr_guest_store(m,va,4,xr_kernel_data_type(m,ordinal));
    nt->reference_memory=m;nt->next_reference++;*free_ref=(Ref){o,1,va};o->refs++;o->shadow_mem=m;o->shadow_va=va;*guest=va;st=XR_NT_OK;
done:OSUnlockMutex(&nt->lock);return st;
}
XrNtStatus xr_nt_dereference_object(XrNt *nt,XrMemory *m,uint32_t va){
    if(!nt||!m)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Ref *r=find_reference(nt,va);XrNtStatus st=XR_NT_INVALID_HANDLE;
    if(r&&nt->reference_memory==m){Object *o=r->obj;if(--r->count==0){
        memset(xr_ram_span(m,va,XR_OBJECT_REGION_STRIDE),0,XR_OBJECT_REGION_STRIDE);o->shadow_mem=NULL;o->shadow_va=0;memset(r,0,sizeof *r);
    }drop_locked(o);st=XR_NT_OK;}
    OSUnlockMutex(&nt->lock);return st;
}
/* Read-only virtual configuration, not console EEPROM decryption. No policy,
 * password, region or arbitrary setting silently returns a fake value. */
XrNtStatus xr_nt_query_setting(XrNt *nt,uint32_t index,uint32_t *value){
    if(!nt||!value)return XR_NT_INVALID_PARAMETER;
    switch(index){case 0:case 8:case 9:case 0x11:*value=0;return XR_NT_OK;case 7:*value=1;return XR_NT_OK;default:return XR_NT_NAME_NOT_FOUND;}
}
XrNtStatus xr_nt_reference_pointer(XrNt *nt,XrMemory *m,uint32_t va){
    if(!nt||!m)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Ref *r=find_reference(nt,va);XrNtStatus st=XR_NT_INVALID_HANDLE;
    if(r&&nt->reference_memory==m){if(r->obj->refs==UINT_MAX)st=XR_NT_NO_MEMORY;else{r->obj->refs++;r->count++;st=XR_NT_OK;}}
    OSUnlockMutex(&nt->lock);return st;
}
/* Named symbolic links only alias non-reserved drive letters onto the fixed
 * guest mount roots. Never create host links, remap D/T/U/Z or follow chains. */
XrNtStatus xr_nt_link_create(XrNt *nt,const char *name,const char *target){
    int i=link_index(name);if(!nt||i<0||!base_target(target)||strlen(target)>=PATH_CAP)return XR_NT_INVALID_PARAMETER;
    char path[PATH_CAP];XrNtStatus st=xr_nt_path(nt,target,path,sizeof path,false);if(st)return st;
    Object *o=make_object(LINK_OBJECT);if(!o)return XR_NT_NO_MEMORY;strcpy(o->u.target,target);
    OSLockMutex(&nt->lock);if(nt->links[i])st=XR_NT_NAME_COLLISION;else{nt->links[i]=o;st=XR_NT_OK;}OSUnlockMutex(&nt->lock);
    if(st)free(o);
    return st;
}
XrNtStatus xr_nt_link_delete(XrNt *nt,const char *name){
    int i=link_index(name);if(!nt||i<0)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Object *o=nt->links[i];bool found=o!=NULL;if(o){nt->links[i]=NULL;drop_locked(o);}OSUnlockMutex(&nt->lock);return found?XR_NT_OK:XR_NT_NAME_NOT_FOUND;
}
XrNtStatus xr_nt_link_open(XrNt *nt,const char *name,XrHandle *out){
    int i=link_index(name);if(!nt||i<0||!out)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Object *o=nt->links[i];if(o)o->refs++;OSUnlockMutex(&nt->lock);
    if(!o)return XR_NT_NAME_NOT_FOUND;
    XrNtStatus st=insert(nt,o,0,out);if(st)release(nt,o);return st;
}
XrNtStatus xr_nt_link_query(XrNt *nt,XrHandle h,char *target,size_t capacity,size_t *length){
    if(!length||(!target&&capacity))return XR_NT_INVALID_PARAMETER;
    Object *o=acquire(nt,h,false,LINK_OBJECT);if(!o)return XR_NT_INVALID_HANDLE;
    size_t n=strlen(o->u.target);*length=n;XrNtStatus st=capacity<n?XR_NT_BUFFER_TOO_SMALL:XR_NT_OK;
    if(!st&&n){memcpy(target,o->u.target,n);if(capacity>n)target[n]=0;}
    release(nt,o);return st;
}
static Object *thread_by_key(XrNt *nt,uint32_t key){
    for(unsigned i=0;i<SLOTS;i++)if(nt->running[i]&&nt->running[i]->u.thread.key==key)return nt->running[i];
    Ref *r=find_reference(nt,key);return r&&r->obj->kind==THREAD_OBJECT?r->obj:NULL;
}
XrNtStatus xr_nt_thread_register(XrNt *nt,uint32_t key){
    if(!nt||!key||(key&3)||(key&(XR_RAM_BYTES-1))>=XR_KERNEL_DATA_BASE)return XR_NT_INVALID_PARAMETER;
    OSThread *host=OSGetCurrentThread();Object *o=make_object(THREAD_OBJECT);if(!o)return XR_NT_NO_MEMORY;
    o->u.thread.host=host;o->u.thread.key=key;o->u.thread.base=OSGetThreadPriority(host);
    OSLockMutex(&nt->lock);XrNtStatus st=XR_NT_NO_MEMORY;
    if(thread_by_key(nt,key)||find_key(nt,key))st=XR_NT_NAME_COLLISION;
    else for(unsigned i=0;i<SLOTS;i++)if(!nt->running[i]){nt->running[i]=o;st=XR_NT_OK;break;}
    OSUnlockMutex(&nt->lock);if(st)free(o);return st;
}
XrNtStatus xr_nt_thread_unregister(XrNt *nt,uint32_t key){
    if(!nt)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);XrNtStatus st=XR_NT_INVALID_HANDLE;
    for(unsigned i=0;i<SLOTS;i++){Object *o=nt->running[i];if(o&&o->u.thread.key==key){
        if(o->u.thread.host!=OSGetCurrentThread()){st=XR_NT_ACCESS_DENIED;break;}
        if(o->u.thread.increment)OSSetThreadPriority(o->u.thread.host,o->u.thread.base);
        o->u.thread.done=true;o->u.thread.host=NULL;nt->running[i]=NULL;update_shadow(o);dispatch_locked(nt);drop_locked(o);st=XR_NT_OK;break;
    }}OSUnlockMutex(&nt->lock);return st;
}
XrNtStatus xr_nt_thread_open(XrNt *nt,uint32_t key,XrHandle *out){
    if(!nt||!out)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Object *o=thread_by_key(nt,key);if(o&&o->refs<UINT_MAX)o->refs++;else o=NULL;OSUnlockMutex(&nt->lock);
    if(!o)return XR_NT_INVALID_HANDLE;
    XrNtStatus st=insert(nt,o,0,out);if(st)release(nt,o);return st;
}
XrNtStatus xr_nt_thread_priority(XrNt *nt,uint32_t key,bool set,int32_t inc,int32_t *previous){
    if(!nt||!previous||(set&&(inc<-15||inc>15)))return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Object *o=thread_by_key(nt,key);XrNtStatus st=XR_NT_INVALID_HANDLE;
    if(o&&!o->u.thread.done&&o->u.thread.host){
        *previous=o->u.thread.increment;st=XR_NT_OK;
        if(set){int32_t value=o->u.thread.base-inc;if(value<0)value=0;if(value>31)value=31;
            if(!OSSetThreadPriority(o->u.thread.host,value))st=XR_NT_NOT_SUPPORTED;else o->u.thread.increment=inc;
        }
    }OSUnlockMutex(&nt->lock);return st;
}

/* Guest KDPC layout: type/inserted, LIST_ENTRY, routine/context/arguments.
 * Host queue is authoritative; guest linked-list pointers are not followed. */
static Dpc *find_dpc(XrNt *nt,uint32_t va){
    for(unsigned i=0;i<SLOTS;i++)if(nt->dpc[i].call.address==va)return va?&nt->dpc[i]:NULL;
    return NULL;
}
XrNtStatus xr_nt_dpc_init(XrNt *nt,XrMemory *m,uint32_t va,uint32_t routine,uint32_t context){
    if(!nt||!m||!va||(va&3)||va>XR_KERNEL_DATA_BASE-28||!routine||routine>=XR_KERNEL_DATA_BASE||!xr_ram_span(m,va,28))return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);XrNtStatus st=XR_NT_NO_MEMORY;
    if(nt->dpc_memory&&nt->dpc_memory!=m){st=XR_NT_INVALID_PARAMETER;goto done;}
    Dpc *d=find_dpc(nt,va);
    if(d&&(d->queued||d->active)){st=XR_NT_INVALID_PARAMETER;goto done;}
    if(!d)for(unsigned i=0;i<SLOTS;i++)if(!nt->dpc[i].call.address){d=&nt->dpc[i];break;}
    if(d){
        nt->dpc_memory=m;*d=(Dpc){.call={va,routine,context,0,0}};
        memset(xr_ram_span(m,va,28),0,28);xr_guest_store(m,va,2,0x13);
        xr_guest_store(m,va+12,4,routine);xr_guest_store(m,va+16,4,context);st=XR_NT_OK;
    }
done:OSUnlockMutex(&nt->lock);return st;
}
static bool dpc_enqueue_locked(XrNt *nt,Dpc *d,uint32_t a,uint32_t b){
    if(!d||d->queued||nt->dpc_count==SLOTS)return false;
    d->queued=true;d->call.arg1=a;d->call.arg2=b;
    nt->dpc_queue[nt->dpc_count++]=(uint8_t)(d-nt->dpc);
    xr_guest_store(nt->dpc_memory,d->call.address+2,1,1);
    xr_guest_store(nt->dpc_memory,d->call.address+20,4,a);xr_guest_store(nt->dpc_memory,d->call.address+24,4,b);
    return true;
}
bool xr_nt_dpc_insert(XrNt *nt,uint32_t va,uint32_t a,uint32_t b){
    if(!nt)return false;
    OSLockMutex(&nt->lock);bool ok=dpc_enqueue_locked(nt,find_dpc(nt,va),a,b);OSUnlockMutex(&nt->lock);return ok;
}
bool xr_nt_dpc_remove(XrNt *nt,uint32_t va){
    if(!nt)return false;
    OSLockMutex(&nt->lock);Dpc *d=find_dpc(nt,va);bool ok=false;
    if(d&&d->queued)for(unsigned i=0;i<nt->dpc_count;i++)if(nt->dpc_queue[i]==(unsigned)(d-nt->dpc)){
        memmove(nt->dpc_queue+i,nt->dpc_queue+i+1,--nt->dpc_count-i);
        d->queued=false;xr_guest_store(nt->dpc_memory,va+2,1,0);ok=true;break;
    }
    OSUnlockMutex(&nt->lock);return ok;
}
bool xr_nt_dpc_begin(XrNt *nt){
    if(!nt)return false;
    OSLockMutex(&nt->lock);bool ok=!nt->dpc_pumping;if(ok){nt->dpc_pumping=true;for(unsigned i=0;i<SLOTS;i++)if(nt->slot[i].obj)timer_refresh(nt,nt->slot[i].obj);dispatch_locked(nt);}OSUnlockMutex(&nt->lock);return ok;
}
bool xr_nt_dpc_next(XrNt *nt,XrDpcCall *call){
    OSLockMutex(&nt->lock);bool ok=nt->dpc_pumping&&nt->dpc_count&&call;
    if(ok){
        Dpc *d=&nt->dpc[nt->dpc_queue[0]];memmove(nt->dpc_queue,nt->dpc_queue+1,--nt->dpc_count);
        d->queued=false;d->active=true;*call=d->call;xr_guest_store(nt->dpc_memory,call->address+2,1,0);
    }
    OSUnlockMutex(&nt->lock);return ok;
}
void xr_nt_dpc_finish(XrNt *nt,uint32_t va){
    OSLockMutex(&nt->lock);Dpc *d=find_dpc(nt,va);if(d)d->active=false;OSUnlockMutex(&nt->lock);
}
void xr_nt_dpc_end(XrNt *nt){OSLockMutex(&nt->lock);nt->dpc_pumping=false;OSUnlockMutex(&nt->lock);}