#include "xr_boot.h"
#include "xr_nt_guest.h"
#include "xr_io.h"
#include "xr_telemetry.h"
#include "xr_kernel_data.h"
#include "xr_guest_pages.h"
#include <coreinit/event.h>
#include <coreinit/mutex.h>
#include <coreinit/time.h>
#include <coreinit/thread.h>
#include <errno.h>
#include <dirent.h>
#include <ctype.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#define SLOTS 128u
#define PATH_CAP 1024u
typedef enum { EVENT, SEMAPHORE, TIMER, FILE_OBJECT, LINK_OBJECT, THREAD_OBJECT, MUTANT, DIRECTORY_OBJECT, NAMESPACE_DIRECTORY } Kind;
/* One host open per mounted raw image. Lifetime is guarded by nt->lock.
 * Each NT file object retains its own cursor, including across shared opens. */
typedef struct {OSMutex lock;int fd;unsigned users;bool writable;} RawDisk;
#include "xr_cafe_platform.h"
/* Read-only media only. The worker never holds an NT lock, guest pointer or
 * the demand fd. A completed window is immutable until the next request. */
typedef struct {
    OSEvent request,ready;
    XrThread *thread;
    int fd;
    off_t start;
    size_t valid;
    bool pending,stop;
    unsigned hits;
    unsigned char data[256*1024];
} Ahead;
static atomic_uint archive_count;
static int archive_worker(void *ctx){
    Ahead *a=ctx;
    for(;;){
        OSWaitEvent(&a->request);
        if(a->stop)return 0;
        ssize_t n=lseek(a->fd,a->start,SEEK_SET)<0?-1:read(a->fd,a->data,sizeof a->data);
        a->valid=n>0?(size_t)n:0;
        OSSignalEvent(&a->ready);
    }
}
static Ahead *archive_open(const char *path){
    if(atomic_fetch_add(&archive_count,1)<3){
        Ahead *a=calloc(1,sizeof *a);
        if(a){
            a->fd=open(path,O_RDONLY);
            if(a->fd>=0){
                OSInitEvent(&a->request,FALSE,OS_EVENT_MODE_AUTO);
                OSInitEvent(&a->ready,FALSE,OS_EVENT_MODE_AUTO);
                a->thread=xr_thread_start_affinity(archive_worker,a,65536,18,OS_THREAD_ATTRIB_AFFINITY_CPU0);
                if(a->thread)return a;
                close(a->fd);
            }
            free(a);
        }
    }
    atomic_fetch_sub(&archive_count,1);return NULL;
}
static void archive_close(Ahead *a){
    if(!a)return;
    if(a->pending)OSWaitEvent(&a->ready);
    a->stop=true;OSSignalEvent(&a->request);
    xr_thread_join(&a->thread,NULL);
    close(a->fd);free(a);atomic_fetch_sub(&archive_count,1);
}
static bool archive_hit(Ahead *a,int fd,off_t pos,void *dst,size_t n){
    if(a->pending){OSWaitEvent(&a->ready);a->pending=false;}
    if(pos<0||pos<a->start||n>a->valid||(size_t)(pos-a->start)>a->valid-n||
       pos>LONG_MAX-(long)n||lseek(fd,pos+n,SEEK_SET)<0)return false;
    memcpy(dst,a->data+(pos-a->start),n);
    if(!(a->hits++&127))xr_telemetry_note("telemetry=archive_hit offset=%u bytes=%u hits=%u",(unsigned)pos,(unsigned)n,a->hits);
    return true;
}
typedef struct Object {
    Kind kind; unsigned refs, granted_access, share;bool read_only_volume; OSMutex lock; XrMemory *shadow_mem;uint32_t shadow_va;
    union { struct { bool manual,signaled; } event;
            struct { uint32_t count,max; } sem;
            struct { bool manual,signaled,active;uint64_t due,period;uint32_t dpc; } timer;
            struct { int fd; unsigned access; RawDisk *disk; off_t cursor; bool wavebank,archive,failed; char *stage; Ahead *ahead; uint32_t reads; char path[PATH_CAP]; } file;struct {DIR *dir;char path[PATH_CAP],pattern[256],pending[256];bool started,eof;uint32_t index;} directory;char target[PATH_CAP];struct {OSThread *host;uint32_t key;int32_t base,increment;bool done,alerted[2];OSEvent *start_gate;bool *start_cancel;} thread;struct {OSThread *owner;uint32_t owner_key,depth;bool abandoned;struct Object *next;} mutant; } u;
} Object;
typedef struct Waiter { struct Waiter *next; OSEvent wake; bool granted,all,alertable; unsigned count,mode;OSThread *host; Object *objects[XR_NT_MAX_WAIT]; XrNtStatus result; } Waiter;
typedef struct { Object *obj; uint32_t generation,key; } Slot;
typedef struct {Object *obj;unsigned count;uint32_t address;} Ref;
typedef struct {XrMemory *memory;XrGuestPages *pages;uint32_t address,size,refs,driver,type;XrHandle backing;char name[128];} Device;
typedef struct {uint32_t address,routine,context,vector,irql;bool connected,share;} Interrupt;
typedef struct {XrDpcCall call;bool queued,active;} Dpc;
typedef struct Critical {struct Critical *next,*hash_next;uint32_t guest;OSMutex mutex;OSThread *owner;unsigned depth,entrants;} Critical;
typedef struct {OSThread *host;uint32_t guest,epoch,count,streak;} CsPoll;
static atomic_uint cs_present_epoch;
struct XrNt { RawDisk disk; CsPoll cs_poll[SLOTS];uint32_t cs_yields; OSMutex lock,interrupt_lock;XrIoState *io;XrShutdownCall notifications[32];unsigned notification_count;bool notifications_taken;XrMemory *notification_memory;Interrupt interrupts[32];uint32_t av_saved,av_mode,av_step,av_format,av_pitch,av_frame;bool shutdown_requested,clock_override;uint64_t clock_value,clock_anchor;uint8_t nv2a_pci[256];uint8_t smc_led_override,smc_led_states,smc_scratch,smc_version_index;Device devices[32];Critical *critical,*critical_buckets[128];unsigned critical_count; Slot slot[SLOTS];Object *links[26];Object *running[SLOTS];Object *owned_mutants;Ref reference[SLOTS];uint32_t next_reference;XrMemory *reference_memory; char mount[4][PATH_CAP]; Waiter *first,*last; Dpc dpc[SLOTS];uint8_t dpc_queue[SLOTS];unsigned dpc_count;bool dpc_pumping;XrMemory *dpc_memory; };

/* The producer flip is a progress epoch, not an emulated hardware wait.
 * Private runtime ABI: generated guest code does not depend on these fields. */
void xr_nt_cs_progress(void){atomic_fetch_add_explicit(&cs_present_epoch,1,memory_order_relaxed);}
static CsPoll *cs_poll_slot(XrNt *nt,OSThread *host){
    unsigned i=((uintptr_t)host>>5)%SLOTS;
    for(unsigned j=0;j<SLOTS;j++){CsPoll *p=&nt->cs_poll[(i+j)%SLOTS];if(p->host==host)return p;}
    for(unsigned j=0;j<SLOTS;j++){CsPoll *p=&nt->cs_poll[(i+j)%SLOTS];if(!p->host){p->host=host;return p;}}
    return NULL;
}
static void cs_poll_reset(XrNt *nt,OSThread *host){CsPoll *p=cs_poll_slot(nt,host);if(p)p->streak=p->count=0;}
uint32_t xr_nt_cs_yields(XrNt *nt){OSLockMutex(&nt->lock);uint32_t n=nt->cs_yields;OSUnlockMutex(&nt->lock);return n;}
static void xr_yield_guest_thread(unsigned streak){/* Sleep, not only yield: lower-priority workers also get a turn. */
    /* Increase the pause only for sustained polling without a present.
     * Back off no further than 0.8 ms, and never while owning a section. */
    unsigned shift=streak<4?0:streak<8?1:streak<16?2:3;
    OSSleepTicks((OSTime)((OSTimerClockSpeed+9999u)/10000u)<<shift);
}
static Object *thread_for_host(XrNt *nt,OSThread *host);
static Object *make_object(Kind kind){
    Object *o=xr_boot_calloc("object",1,sizeof *o);if(o){o->kind=kind;o->refs=1;OSInitMutex(&o->lock);}return o;
}
static bool save_crc(int fd,uint32_t *crc){
    uint8_t bytes[2048];uint32_t v=~0u;
    if(lseek(fd,0,SEEK_SET)<0)return false;
    for(;;){
        ssize_t n=read(fd,bytes,sizeof bytes);
        if(n<0){if(errno==EINTR)continue;return false;}
        if(!n)break;
        for(ssize_t i=0;i<n;i++){
            v^=bytes[i];
            for(unsigned j=0;j<8;j++)v=(v>>1)^(0xedb88320u&-(v&1u));
        }
    }
    *crc=~v;return true;
}
/* The old save stays in place until a single same-volume rename. Never
 * emulate rename by deleting the previous slot first. */
static bool save_finish(Object *o){
    int fd=o->u.file.fd;
    char *tmp=o->u.file.stage;
    uint32_t before,after;
    bool ok=!o->u.file.failed&&fsync(fd)==0&&save_crc(fd,&before);
    if(close(fd))ok=false;
    if(ok){
        fd=open(tmp,O_RDONLY);
        ok=fd>=0&&save_crc(fd,&after)&&before==after;
        if(fd>=0&&close(fd))ok=false;
    }
    if(ok)ok=rename(tmp,o->u.file.path)==0;
    if(!ok)unlink(tmp);
    free(tmp);return ok;
}
static bool drop_locked(Object *o){
    bool ok=true;
    if(--o->refs==0){
        if(o->kind==FILE_OBJECT){
            archive_close(o->u.file.ahead);
            if(o->u.file.stage)ok=save_finish(o);
            else if(!o->u.file.disk||!--o->u.file.disk->users)ok=close(o->u.file.fd)==0;
        }else if(o->kind==DIRECTORY_OBJECT&&o->u.directory.dir)closedir(o->u.directory.dir);
        free(o);
    }
    return ok;
}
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
    if(o->shadow_mem&&o->kind==MUTANT){xr_guest_store(o->shadow_mem,o->shadow_va+4,4,(uint32_t)(1-(int32_t)o->u.mutant.depth));xr_guest_store(o->shadow_mem,o->shadow_va+24,4,o->u.mutant.owner_key);xr_guest_store(o->shadow_mem,o->shadow_va+28,1,o->u.mutant.abandoned);}
    if(o->shadow_mem&&o->kind==EVENT)xr_guest_store(o->shadow_mem,o->shadow_va+4,4,o->u.event.signaled?1:0);
    if(o->shadow_mem&&o->kind==THREAD_OBJECT)xr_guest_store(o->shadow_mem,o->shadow_va+4,4,o->u.thread.done?1:0);
}
/* The guest header remains the source of truth, including inlined writes
 * to SignalState. Only a RAM span is allowed; never route through MMIO. */
static bool read_event_header(XrMemory *m,uint32_t va,bool *manual,bool *state){
    uint64_t type,size,signal;
    if(!va||(va&3)||!xr_ram_span(m,va,16)||
       !xr_guest_load(m,va,1,&type)||type>1||
       !xr_guest_load(m,va+2,1,&size)||(size!=4&&size!=16)||
       !xr_guest_load(m,va+4,4,&signal)||signal>1)return false;
    *manual=type==0;*state=signal!=0;return true;
}
static bool refresh_event(Object *o){
    return !o->shadow_mem||read_event_header(o->shadow_mem,o->shadow_va,&o->u.event.manual,&o->u.event.signaled);
}
static bool same_guest_event(const Object *a,const Object *b){
    return a==b||(a->kind==EVENT&&b->kind==EVENT&&a->shadow_mem&&a->shadow_mem==b->shadow_mem&&
        (a->shadow_va&(XR_RAM_BYTES-1))==(b->shadow_va&(XR_RAM_BYTES-1)));
}
/* A static KEVENT consumes no permanent registry slot. The temporary
 * host object lives only for an operation or wait; all aliases share RAM. */
static Object *guest_event_locked(XrMemory *m,uint32_t va){
    bool manual,state;uint32_t off=va&(XR_RAM_BYTES-1);
    if(!m||!off||off>XR_KERNEL_DATA_BASE-16||!read_event_header(m,va,&manual,&state))return NULL;
    Object *o=make_object(EVENT);if(o){o->shadow_mem=m;o->shadow_va=va;o->u.event.manual=manual;o->u.event.signaled=state;}
    return o;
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
static Object *acquire_filelike(XrNt *nt,XrHandle h){
    if(!nt)return NULL;
    OSLockMutex(&nt->lock);Slot *s=find_handle(nt,h);Object *o=s?s->obj:NULL;
    if(o&&(o->kind==FILE_OBJECT||o->kind==DIRECTORY_OBJECT)&&o->refs<UINT_MAX)o->refs++;else o=NULL;
    OSUnlockMutex(&nt->lock);return o;
}
static XrNtStatus remove_id(XrNt *nt,uint32_t id,bool keyed){
    if(!nt)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Slot *s=keyed?find_key(nt,id):find_handle(nt,id);
    if(!s){OSUnlockMutex(&nt->lock);return XR_NT_INVALID_HANDLE;}Object *o=s->obj;s->obj=NULL;s->key=0;bool ok=drop_locked(o);OSUnlockMutex(&nt->lock);return ok?XR_NT_OK:XR_NT_IO_ERROR;
}
XrNt *xr_nt_create(const XrMounts *m){
    if(!m)return NULL;
    const char *paths[]={m->d,m->t,m->u,m->z};XrNt *nt=xr_boot_calloc("nt",1,sizeof *nt);if(!nt)return NULL;
    for(unsigned i=0;i<4;i++){if(!paths[i]||!*paths[i]||strlen(paths[i])>=PATH_CAP){free(nt);return NULL;}strcpy(nt->mount[i],paths[i]);}
    /* Bus 1, device 0, function 0: NVIDIA NV2A, display/VGA controller. */
    nt->nv2a_pci[0]=0xde;nt->nv2a_pci[1]=0x10;nt->nv2a_pci[2]=0xa0;nt->nv2a_pci[3]=0x02;
    nt->nv2a_pci[0x0b]=0x03;
    OSInitMutex(&nt->disk.lock);OSInitMutex(&nt->lock);OSInitMutex(&nt->interrupt_lock);nt->io=xr_io_create();if(!nt->io){free(nt);return NULL;}return nt;
}
XrNt *xr_nt_create_app_mounts(const char *root){
    if(!root||!*root||strlen(root)>PATH_CAP-8)return NULL;
    char d[PATH_CAP],t[PATH_CAP],u[PATH_CAP],z[PATH_CAP];
    const char *slash=root[strlen(root)-1]=='/'?"":"/";
    snprintf(d,sizeof d,"%s%sgame",root,slash);snprintf(t,sizeof t,"%s%sT",root,slash);
    snprintf(u,sizeof u,"%s%sU",root,slash);snprintf(z,sizeof z,"%s%sZ",root,slash);
    XrMounts m={d,t,u,z};return xr_nt_create(&m);
}
void xr_nt_destroy(XrNt *nt){if(!nt)return;xr_io_destroy(nt->io);
    /* Unclosed staged saves at process shutdown are not a commit. */
    for(unsigned i=0;i<SLOTS;i++){
        Object *o=nt->slot[i].obj;
        if(o&&o->kind==FILE_OBJECT&&o->u.file.stage)o->u.file.failed=true;
    }
    while(nt->owned_mutants){Object *o=nt->owned_mutants;nt->owned_mutants=o->u.mutant.next;drop_locked(o);}for(unsigned i=0;i<SLOTS;i++)if(nt->slot[i].obj)drop_locked(nt->slot[i].obj);for(unsigned i=0;i<26;i++)if(nt->links[i])drop_locked(nt->links[i]);for(unsigned i=0;i<SLOTS;i++)if(nt->running[i])drop_locked(nt->running[i]);for(unsigned i=0;i<SLOTS;i++){Ref *r=&nt->reference[i];if(r->obj){Object *o=r->obj;if(o->shadow_mem)memset(xr_ram_span(o->shadow_mem,o->shadow_va,XR_OBJECT_REGION_STRIDE),0,XR_OBJECT_REGION_STRIDE);o->shadow_mem=NULL;o->shadow_va=0;while(r->count){r->count--;drop_locked(o);}}}while(nt->critical){Critical *next=nt->critical->next;free(nt->critical);nt->critical=next;}free(nt);}
XrNtStatus xr_nt_close(XrNt *nt,XrHandle h){return remove_id(nt,h,false);}
XrNtStatus xr_nt_duplicate(XrNt *nt,XrHandle h,uint32_t options,XrHandle *out){
    if(!nt||!out||(options&~3u))return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Slot *source=find_handle(nt,h);
    /* -2 is NtCurrentThread when supplied as a HANDLE (not an OBJECT_ATTRIBUTES root). */
    Object *object=source?source->obj:h==UINT32_C(0xfffffffe)?thread_for_host(nt,OSGetCurrentThread()):NULL;
    if(!object){OSUnlockMutex(&nt->lock);return XR_NT_INVALID_HANDLE;}
    if(object->refs==UINT_MAX){OSUnlockMutex(&nt->lock);return XR_NT_NO_MEMORY;}
    XrNtStatus r=XR_NT_NO_MEMORY;for(unsigned i=0;i<SLOTS;i++){
        Slot *dst=&nt->slot[i];if(dst->obj||dst->generation==0xffffffu)continue;
        ++dst->generation;dst->obj=object;dst->key=0;++dst->obj->refs;*out=handle_for(i,dst);
        if(source&&(options&1u)){Object *o=source->obj;source->obj=NULL;source->key=0;drop_locked(o);}
        r=XR_NT_OK;break;
    }OSUnlockMutex(&nt->lock);return r;
}

static int drive_letter(char c){if(c>='a'&&c<='z')c=(char)(c-'a'+'A');return c>='A'&&c<='Z'?c-'A':-1;}
static const char *strip_namespace(const char *p){if(!strncasecmp(p,"\\??\\",4))return p+4;if(!strncasecmp(p,"\\DosDevices\\",12))return p+12;return p;}
static bool sep(char c){return c=='/'||c=='\\';}
static int link_index(const char *name){
    if(!name)return -1;
    const char *p=strip_namespace(name);
    if(!p[0]||p[1]!=':'||(p[2]&&(!sep(p[2])||p[3])))return -1;
    return drive_letter(p[0]);
}
static int fixed_drive(int i){switch(i){case 3:return 0;case 19:return 1;case 20:return 2;case 25:return 3;default:return -1;}}
static bool device_mount(const char *p,unsigned *drive,const char **tail){
    static const char cd[]="\\Device\\CdRom0", hd[]="\\Device\\Harddisk0\\partition";
    size_t n=sizeof cd-1;
    if(!strncasecmp(p,cd,n)&&(!p[n]||sep(p[n]))){*drive=0;*tail=p+n;return true;}
    n=sizeof hd-1;
    if(!strncasecmp(p,hd,n)&&p[n]>='1'&&p[n]<='5'&&(!p[n+1]||sep(p[n+1]))){
        *drive=p[n]=='1'?2u:3u;*tail=p+n+1;return true;
    }
    return false;
}
static int base_target(const char *name){
    if(!name)return -1;
    const char *p=strip_namespace(name),*tail;unsigned drive;
    if(device_mount(p,&drive,&tail))return (int)drive;
    if(!p[0]||p[1]!=':'||(p[2]&&!sep(p[2])))return -1;
    return fixed_drive(drive_letter(p[0]));
}
/* Return the actual fixed mount and root flag, not a host-path prefix
 * guess (mount strings may overlap or even be identical). */
typedef struct {unsigned drive;bool root,partition0;} ResolvedMount;
bool xr_nt_path_is_partition0(const char *guest){
    if(!guest)return false;
    const char *p=strip_namespace(guest);
    static const char name[]="\\Device\\Harddisk0\\partition0";
    size_t n=sizeof name-1;
    return !strncasecmp(p,name,n)&&(!p[n]||(sep(p[n])&&!p[n+1]));
}
static XrNtStatus resolve_path(XrNt *nt,const char *guest,char *host,size_t cap,bool write,ResolvedMount *mount,bool follow_link){
    if(!nt||!guest||!host||!cap)return XR_NT_INVALID_PARAMETER;
    const char *p=guest;unsigned drive;
    if(!strncasecmp(p,"\\??\\",4))p+=4;else if(!strncasecmp(p,"\\DosDevices\\",12))p+=12;
    /* The raw disk has no child filesystem namespace. Only this exact
     * device name maps to the local virtual configuration image. */
    bool raw=xr_nt_path_is_partition0(guest);
    const char *tail;if(raw){drive=3;p="partition0.bin";}
    else if(device_mount(p,&drive,&tail)){p=tail;}
    else {
        if(!p[0]||p[1]!=':'||(p[2]&&!sep(p[2])))return XR_NT_INVALID_PARAMETER;
        int idx=drive_letter(p[0]);if(idx<0)return XR_NT_INVALID_PARAMETER;
        if(follow_link){
            char expanded[PATH_CAP];OSLockMutex(&nt->lock);Object *link=nt->links[idx];
            int n=link?snprintf(expanded,sizeof expanded,"%s%s",link->u.target,p+2):0;
            bool found=link!=NULL;OSUnlockMutex(&nt->lock);
            if(found){
                if(n<0||(size_t)n>=sizeof expanded)return XR_NT_INVALID_PARAMETER;
                /* Targets refer to the fixed mount layer, never another
                 * guest link; even same-letter registrations cannot recurse. */
                return resolve_path(nt,expanded,host,cap,write,mount,false);
            }
        }
        int fixed=fixed_drive(idx);if(fixed<0)return XR_NT_INVALID_PARAMETER;
        drive=(unsigned)fixed;p+=2;
    }
    if(write&&drive==0)return XR_NT_ACCESS_DENIED;
    size_t used=strlen(nt->mount[drive]),base=used;if(used>=cap)return XR_NT_INVALID_PARAMETER;memcpy(host,nt->mount[drive],used+1);
    while(*p){while(sep(*p))p++;if(!*p)break;const char *start=p;while(*p&&!sep(*p)){
        /* FATX permits dollar-prefixed components ($u, $c, $s). */
        unsigned char c=(unsigned char)*p;if(c<32||strchr(":*?\"<>|",c))return XR_NT_INVALID_PARAMETER;p++;}
        size_t len=(size_t)(p-start);if((len==1&&start[0]=='.')||(len==2&&start[0]=='.'&&start[1]=='.')||start[len-1]=='.'||start[len-1]==' ')return XR_NT_ACCESS_DENIED;
        bool slash=used&&host[used-1]!='/';if(len>=cap-used||(slash&&len>=cap-used-1))return XR_NT_INVALID_PARAMETER;
        if(slash)host[used++]='/';
        memcpy(host+used,start,len);used+=len;host[used]=0;
    }
    if(mount)*mount=(ResolvedMount){drive,used==base,raw};
    return XR_NT_OK;
}
XrNtStatus xr_nt_path(XrNt *nt,const char *guest,char *host,size_t cap,bool write){
    return resolve_path(nt,guest,host,cap,write,NULL,true);
}

bool xr_nt_path_is_mount_root(XrNt *nt,const char *guest){
    char host[PATH_CAP];ResolvedMount mount;
    return !resolve_path(nt,guest,host,sizeof host,false,&mount,true)&&mount.root;
}

static XrNtStatus create_event(XrNt *nt,uint32_t key,bool manual,bool initial,XrHandle *out){
    if(!nt||(!key&&!out))return XR_NT_INVALID_PARAMETER;
    Object *o=make_object(EVENT);if(!o)return XR_NT_NO_MEMORY;
    o->u.event.manual=manual;o->u.event.signaled=initial;XrNtStatus r=insert(nt,o,key,out);if(r!=XR_NT_OK)free(o);return r;
}
XrNtStatus xr_nt_create_event(XrNt *nt,bool manual,bool initial,XrHandle *out){return create_event(nt,0,manual,initial,out);}
XrNtStatus xr_ke_initialize_event(XrNt *nt,uint32_t key,bool manual,bool initial){if(!key||(key&3))return XR_NT_INVALID_PARAMETER;return create_event(nt,key,manual,initial,NULL);}
XrNtStatus xr_ke_initialize_event_guest(XrNt *nt,XrMemory *m,uint32_t va,bool manual,bool initial){
    uint32_t off=va&(XR_RAM_BYTES-1);
    if(!nt||!m||!off||(va&3)||off>XR_KERNEL_DATA_BASE-16||!xr_ram_span(m,va,16))return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);
    if(resolve_locked(nt,va,true)){OSUnlockMutex(&nt->lock);return XR_NT_NAME_COLLISION;}
    /* Reinitializing an object currently awaited is not valid. */
    for(Waiter *w=nt->first;w;w=w->next)for(unsigned i=0;i<w->count;i++){
        Object *o=w->objects[i];
        if(o->kind==EVENT&&o->shadow_mem==m&&(o->shadow_va&(XR_RAM_BYTES-1))==off){
            OSUnlockMutex(&nt->lock);return XR_NT_INVALID_PARAMETER;
        }
    }
    uint8_t header[16]={manual?0:1,0,4,0,initial?1:0};
    for(unsigned i=0;i<4;i++)header[8+i]=header[12+i]=(uint8_t)((va+8)>>(8*i));
    bool ok=xr_memory_ram_write(m,va,header,sizeof header);
    OSUnlockMutex(&nt->lock);return ok?XR_NT_OK:XR_NT_INVALID_PARAMETER;
}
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
static Object *thread_for_host(XrNt *nt,OSThread *host){
    for(unsigned i=0;i<SLOTS;i++)if(nt->running[i]&&nt->running[i]->u.thread.host==host)return nt->running[i];
    return NULL;
}
static bool take_alert(XrNt *nt,OSThread *host,unsigned mode){
    Object *thread=thread_for_host(nt,host);if(!thread)return false;
    for(unsigned i=0;i<=mode;i++)if(thread->u.thread.alerted[i]){thread->u.thread.alerted[i]=false;return true;}
    return false;
}
static void mutant_take(XrNt *nt,Object *o,OSThread *host){
    if(!o->u.mutant.depth){
        Object *thread=thread_for_host(nt,host);o->u.mutant.owner=host;o->u.mutant.owner_key=thread?thread->u.thread.key:0;
        o->u.mutant.next=nt->owned_mutants;nt->owned_mutants=o;o->refs++;
    }
    ++o->u.mutant.depth;o->u.mutant.abandoned=false;update_shadow(o);
}
static void mutant_unlock_all(XrNt *nt,Object *o,bool abandoned){
    Object **link=&nt->owned_mutants;while(*link&&*link!=o)link=&(*link)->u.mutant.next;
    if(*link!=o)abort();
    *link=o->u.mutant.next;o->u.mutant.next=NULL;o->u.mutant.owner=NULL;o->u.mutant.owner_key=0;o->u.mutant.depth=0;o->u.mutant.abandoned=abandoned;
    update_shadow(o);drop_locked(o);
}
static bool signaled(XrNt *nt,Object *o,OSThread *host){
    if(o->kind==MUTANT)return !o->u.mutant.depth||(o->u.mutant.owner==host&&o->u.mutant.depth<INT32_MAX);
    if(o->kind==TIMER){timer_refresh(nt,o);return o->u.timer.signaled;}
    return o->kind==THREAD_OBJECT?o->u.thread.done:o->kind==EVENT?(refresh_event(o)&&o->u.event.signaled):o->u.sem.count!=0;
}
static void consume(XrNt *nt,Object *o,OSThread *host){
    if(o->kind==THREAD_OBJECT)return;
    if(o->kind==MUTANT){mutant_take(nt,o,host);return;}
    if(o->kind==SEMAPHORE)--o->u.sem.count;else if(o->kind==TIMER){if(!o->u.timer.manual)o->u.timer.signaled=false;}else if(!o->u.event.manual){o->u.event.signaled=false;update_shadow(o);}
}
static bool grant(XrNt *nt,Waiter *w){
    if(w->alertable&&take_alert(nt,w->host,w->mode)){w->result=XR_NT_ALERTED;return w->granted=true;}
    if(!w->count)return false; /* alertable delay, not an empty successful WaitAll */
    if(w->all){
        for(unsigned i=0;i<w->count;i++)if(!signaled(nt,w->objects[i],w->host))return false;
        w->result=XR_NT_OK;
        for(unsigned i=0;i<w->count;i++){
            Object *o=w->objects[i];if(o->kind==MUTANT&&o->u.mutant.abandoned&&!w->result)w->result=XR_NT_ABANDONED+i;
            consume(nt,o,w->host);
        }
    }else{
        unsigned i=0;while(i<w->count&&!signaled(nt,w->objects[i],w->host))i++;if(i==w->count)return false;
        Object *o=w->objects[i];w->result=(o->kind==MUTANT&&o->u.mutant.abandoned?XR_NT_ABANDONED:0)+i;consume(nt,o,w->host);
    }
    return w->granted=true;
}
static void dispatch_locked(XrNt *nt){for(Waiter *w=nt->first;w;w=w->next)if(!w->granted&&grant(nt,w))OSSignalEvent(&w->wake);}
static XrNtStatus set_event(XrNt *nt,uint32_t id,bool keyed,bool set,bool *previous){
    if(!nt)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Object *o=resolve_locked(nt,id,keyed);
    if(!o||o->kind!=EVENT||!refresh_event(o)){OSUnlockMutex(&nt->lock);return XR_NT_INVALID_HANDLE;}
    if(previous)*previous=o->u.event.signaled;
    o->u.event.signaled=set;update_shadow(o);
    if(set)dispatch_locked(nt);
    OSUnlockMutex(&nt->lock);return XR_NT_OK;
}
XrNtStatus xr_ke_event_guest(XrNt *nt,XrMemory *m,uint32_t va,XrGuestEventOp op,bool *previous){
    if(!nt||!m||op>XR_EVENT_PULSE)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);
    Object *o=resolve_locked(nt,va,true);bool temporary=false;
    if(!o){o=guest_event_locked(m,va);temporary=o!=NULL;}
    XrNtStatus status=XR_NT_INVALID_HANDLE;
    if(o&&o->kind==EVENT&&(!o->shadow_mem||o->shadow_mem==m)&&refresh_event(o)){
        if(previous)*previous=o->u.event.signaled;
        if(op!=XR_EVENT_READ){
            o->u.event.signaled=op!=XR_EVENT_RESET;update_shadow(o);
            if(op!=XR_EVENT_RESET)dispatch_locked(nt);
            if(op==XR_EVENT_PULSE){o->u.event.signaled=false;update_shadow(o);}
        }
        status=XR_NT_OK;
    }
    if(temporary)drop_locked(o);
    OSUnlockMutex(&nt->lock);return status;
}
XrNtStatus xr_nt_io_event_begin(XrNt *nt,XrHandle handle,XrNtIoEvent **event){
    if(!nt||!event)return XR_NT_INVALID_PARAMETER;
    *event=NULL;if(!handle)return XR_NT_OK;
    Object *o=acquire(nt,handle,false,EVENT);if(!o)return XR_NT_INVALID_HANDLE;
    OSLockMutex(&nt->lock);
    if(!refresh_event(o)){drop_locked(o);OSUnlockMutex(&nt->lock);return XR_NT_INVALID_HANDLE;}
    o->u.event.signaled=false;update_shadow(o);*event=o;
    OSUnlockMutex(&nt->lock);return XR_NT_OK;
}
void xr_nt_io_event_end(XrNt *nt,XrNtIoEvent *event){
    if(!nt||!event)return;
    OSLockMutex(&nt->lock);event->u.event.signaled=true;update_shadow(event);
    dispatch_locked(nt);drop_locked(event);OSUnlockMutex(&nt->lock);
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
/* Guest wait safe point; no CPU1 callback or NT lock is held. */
extern bool xr_recomp_wait_can_pump(XrNt *nt);
extern bool xr_recomp_wait_pump(XrNt *nt);
static XrNtStatus wait_impl(XrNt *nt,XrMemory *m,const uint32_t *ids,unsigned count,bool keyed,bool all,const int64_t *timeout,unsigned mode,bool alertable,bool delay){
    if(!nt||(!delay&&(!ids||!count))||count>XR_NT_MAX_WAIT||mode>1)return XR_NT_INVALID_PARAMETER;
    if(timeout&&*timeout>0)return XR_NT_NOT_SUPPORTED;
    Waiter w={.count=count,.all=all,.host=OSGetCurrentThread(),.mode=mode,.alertable=alertable};bool timer_wait=false;OSLockMutex(&nt->lock);XrNtStatus r=XR_NT_OK;
    if(alertable&&!thread_for_host(nt,w.host)){r=XR_NT_NOT_SUPPORTED;goto done;}
    for(unsigned i=0;i<count;i++){
        Object *o=resolve_locked(nt,ids[i],keyed);bool temporary=false;
        if(!o&&keyed&&m){o=guest_event_locked(m,ids[i]);temporary=o!=NULL;}
        if(!o||(o->kind!=EVENT&&o->kind!=SEMAPHORE&&o->kind!=TIMER&&o->kind!=THREAD_OBJECT&&o->kind!=MUTANT)||
           (o->kind==EVENT&&(!refresh_event(o)||(m&&o->shadow_mem&&o->shadow_mem!=m)))){
            if(temporary)drop_locked(o);
            r=XR_NT_INVALID_HANDLE;goto done;
        }
        for(unsigned j=0;j<i;j++)if(same_guest_event(w.objects[j],o)){
            if(temporary)drop_locked(o);
            r=XR_NT_INVALID_PARAMETER;goto done;
        }
        w.objects[i]=o;if(!temporary)++o->refs;
        /* Inline guest writes do not call the host scheduler; poll only
         * memory-backed events and timers, preserving native wakeups. */
        if(o->kind==TIMER||(o->kind==EVENT&&o->shadow_mem))timer_wait=true;
    }
    if(grant(nt,&w))r=w.result;
    else if(timeout&&!*timeout)r=XR_NT_TIMEOUT;
    else {cs_poll_reset(nt,w.host);OSInitEvent(&w.wake,false,OS_EVENT_MODE_MANUAL);
        if(nt->last)nt->last->next=&w;else nt->first=&w;nt->last=&w;OSUnlockMutex(&nt->lock);
        bool pump=xr_recomp_wait_can_pump(nt),pump_failed=false;if(timer_wait||pump){
            const OSTime quantum=(OSTime)((OSTimerClockSpeed+999u)/1000u);
            OSTime start=OSGetSystemTime(),duration=timeout?relative_ticks(*timeout):INT64_MAX;
            for(;;){
                OSTime elapsed=OSGetSystemTime()-start;
                if(timeout&&elapsed>=duration)break;
                OSTime step=timeout&&duration-elapsed<quantum?duration-elapsed:quantum;
                if(pump&&!xr_recomp_wait_pump(nt)){pump_failed=true;break;}if(OSWaitEventWithTimeout(&w.wake,step))break;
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
        r=pump_failed?XR_NT_INVALID_PARAMETER:w.granted?w.result:XR_NT_TIMEOUT;
    }
done:
    for(unsigned i=0;i<count;i++)if(w.objects[i])drop_locked(w.objects[i]);
    OSUnlockMutex(&nt->lock);return r;
}
XrNtStatus xr_nt_wait_many_ex(XrNt *nt,const uint32_t *ids,unsigned count,bool keyed,bool all,const int64_t *timeout,unsigned mode,bool alertable){
    return wait_impl(nt,NULL,ids,count,keyed,all,timeout,mode,alertable,false);
}
XrNtStatus xr_ke_wait_many_guest(XrNt *nt,XrMemory *m,const uint32_t *ids,unsigned count,bool all,const int64_t *timeout,unsigned mode,bool alertable){
    if(!m)return XR_NT_INVALID_PARAMETER;
    return wait_impl(nt,m,ids,count,true,all,timeout,mode,alertable,false);
}
XrNtStatus xr_nt_wait_many(XrNt *nt,const uint32_t *ids,unsigned count,bool keyed,bool all,const int64_t *timeout){
    return xr_nt_wait_many_ex(nt,ids,count,keyed,all,timeout,0,false);
}
XrNtStatus xr_nt_delay(XrNt *nt,int64_t timeout,unsigned mode,bool alertable){
    XrNtStatus r=wait_impl(nt,NULL,NULL,0,false,false,&timeout,mode,alertable,true);
    if(!timeout&&r==XR_NT_TIMEOUT)OSYieldThread();
    return r==XR_NT_TIMEOUT?XR_NT_OK:r;
}
XrNtStatus xr_nt_wait(XrNt *nt,XrHandle h,const int64_t *t){return xr_nt_wait_many(nt,&h,1,false,false,t);}
XrNtStatus xr_ke_wait_for_single_object(XrNt *nt,uint32_t k,const int64_t *t){return xr_nt_wait_many(nt,&k,1,true,false,t);}

static XrNtStatus from_errno(int e){switch(e){case ENOENT:return XR_NT_NAME_NOT_FOUND;case EEXIST:return XR_NT_NAME_COLLISION;case EACCES:case EPERM:case EROFS:return XR_NT_ACCESS_DENIED;case ENOMEM:case EMFILE:case ENFILE:return XR_NT_NO_MEMORY;default:return XR_NT_IO_ERROR;}}
static bool compatible_share(XrNt *nt,const char *path,unsigned access,unsigned share){
    for(unsigned i=0;i<SLOTS;i++){
        Object *o=nt->slot[i].obj;if(!o)continue;
        const char *other=o->kind==FILE_OBJECT?o->u.file.path:o->kind==DIRECTORY_OBJECT?o->u.directory.path:NULL;
        if(other&&!strcasecmp(other,path)&&((access&~o->share)||(o->granted_access&~share)))return false;
    }
    return true;
}
static XrNtStatus directory_parent(const char *path);
static XrNtStatus ensure_mount_root(const char *path);
/* Virtual disk metadata, not a host disk or an actual Xbox config image.
 * The upstream partition table lives at LBA 4 (0x800). Preserve existing
 * images; initialize only a newly created leaf under the configured Z root.
 * Caller holds nt->lock. */
static void partition_le32(uint8_t *p,uint32_t v){
    for(unsigned i=0;i<4;i++)p[i]=(uint8_t)(v>>(8*i));
}
static XrNtStatus provision_partition0(XrNt *nt,const char *path,const char **phase,int *host_error){
    *phase="mount";
    XrNtStatus r=ensure_mount_root(nt->mount[3]);
    if(r){*host_error=errno;return r;}
    *phase="create";
    int fd=open(path,O_WRONLY|O_CREAT|O_EXCL,0666);
    if(fd<0){*host_error=errno;return from_errno(*host_error);}
    uint8_t image[4096]={0};
    memcpy(image,"BRFR",4);
    uint8_t *table=image+0x800;
    memcpy(table,"****PARTINFO****",16);
    static const struct {const char *name;uint32_t start,size;} parts[]={
        {"XBOX_PART_X",0x00000400,0x00177000},
        {"XBOX_PART_Y",0x00177400,0x00177000},
        {"XBOX_PART_Z",0x002ee400,0x00177000},
        {"XBOX_PART_C",0x00465400,0x000fa000},
        {"XBOX_PART_E",0x0055f400,0x00465400}
    };
    for(unsigned i=0;i<sizeof parts/sizeof parts[0];i++){
        uint8_t *e=table+48+i*32;
        memset(e,' ',16);memcpy(e,parts[i].name,strlen(parts[i].name));
        partition_le32(e+16,0x80000000u);
        partition_le32(e+20,parts[i].start);partition_le32(e+24,parts[i].size);
    }
    size_t n=0;
    while(n<sizeof image){
        ssize_t w=write(fd,image+n,sizeof image-n);
        if(w<0&&errno==EINTR)continue;
        if(w<=0){*phase="initialize";*host_error=w<0?errno:0;r=w<0?from_errno(*host_error):XR_NT_IO_ERROR;break;}
        n+=(size_t)w;
    }
    if(close(fd)&&!r){*phase="close";*host_error=errno;r=from_errno(*host_error);}
    if(r)unlink(path);
    return r;
}

XrNtStatus xr_nt_create_file_shared_ex(XrNt *nt,const char *guest,unsigned access,unsigned disp,unsigned share,XrHandle *out,uint32_t *information){
    if(information)*information=0;
    if(!nt||!out||!access||(access&~7u)||(share&~7u)||disp>XR_FILE_OVERWRITE_IF)return XR_NT_INVALID_PARAMETER;
    bool may_create=disp==XR_FILE_SUPERSEDE||disp==XR_FILE_CREATE||disp==XR_FILE_OPEN_IF||disp==XR_FILE_OVERWRITE_IF;
    bool truncate=disp==XR_FILE_SUPERSEDE||disp==XR_FILE_OVERWRITE||disp==XR_FILE_OVERWRITE_IF;
    if(truncate&&!(access&XR_FILE_WRITE))return XR_NT_ACCESS_DENIED;
    char path[PATH_CAP];ResolvedMount mount;
    /* A creation-capable disposition requires a writable namespace even
     * for a read-only returned handle. CD paths never reach host mutation. */
    XrNtStatus r=resolve_path(nt,guest,path,sizeof path,disp!=XR_FILE_OPEN||(access&(XR_FILE_WRITE|XR_FILE_DELETE))!=0,&mount,true);if(r)return r;
    if(mount.root)return XR_NT_FILE_IS_A_DIRECTORY;
    if(mount.partition0&&disp!=XR_FILE_OPEN&&disp!=XR_FILE_OPEN_IF)return XR_NT_NOT_SUPPORTED;
    Object *o=make_object(FILE_OBJECT);if(!o)return XR_NT_NO_MEMORY;
    o->read_only_volume=mount.drive==0;
    OSLockMutex(&nt->lock);
    int fd=-1;bool created=false,borrowed=false;struct stat st;
    const char *phase=NULL;int host_error=0;
    /* Check capacity before any creation or loss of file contents. */
    bool slot=false;for(unsigned i=0;i<SLOTS;i++)if(!nt->slot[i].obj&&nt->slot[i].generation!=0xffffffu){slot=true;break;}
    if(!slot){r=XR_NT_NO_MEMORY;goto failed;}
    if(mount.partition0&&!compatible_share(nt,path,access,share)){r=XR_NT_SHARING_VIOLATION;goto failed;}
    /* A staged exclusive create owns the guest name before rename. */
    if(mount.drive==2&&!compatible_share(nt,path,access,share)){r=XR_NT_SHARING_VIOLATION;goto failed;}
    if(may_create&&!mount.partition0){
        if((r=ensure_mount_root(nt->mount[mount.drive])))goto failed;
        if((r=directory_parent(path)))goto failed;
    }
    int rc;
    do{rc=stat(path,&st);}while(rc<0&&errno==EINTR);
    bool exists=rc==0;
    if(!exists&&errno!=ENOENT){phase="stat";host_error=errno;r=from_errno(host_error);goto failed;}
    if(exists){
        if(mount.partition0&&!S_ISREG(st.st_mode)){r=XR_NT_NOT_SUPPORTED;goto failed;}
        if(disp==XR_FILE_CREATE){r=XR_NT_NAME_COLLISION;goto failed;}
        if(!S_ISREG(st.st_mode)){r=S_ISDIR(st.st_mode)?XR_NT_FILE_IS_A_DIRECTORY:XR_NT_NOT_SUPPORTED;goto failed;}
    }else if(mount.partition0){
        /* Provision only after a definite ENOENT. Keep the existing image
         * untouched on all other failures, including transient SD errors. */
        r=provision_partition0(nt,path,&phase,&host_error);if(r)goto failed;
        exists=true;phase=NULL;
    }else if(!may_create){r=XR_NT_NAME_NOT_FOUND;goto failed;}
    if(!mount.partition0&&!compatible_share(nt,path,access,share)){r=XR_NT_SHARING_VIOLATION;goto failed;}
    /* Use a host read/write descriptor for writable guest handles and new
     * files (CafeOS buffered modes). Guest access is enforced separately.
     * O_EXCL prevents overwriting a file that appeared after stat. */
    int flags=(access&XR_FILE_WRITE)||!exists?O_RDWR:O_RDONLY;
    if(!exists)flags|=O_CREAT|O_EXCL;
    /* CafeOS may report EBUSY on a second writable open even when NT
     * sharing allows it. Never bypass compatible_share or guest access. */
    /* Whole-file replacements only. In-place random edits and shared
     * writers retain their normal NT visibility semantics. */
    if(mount.drive==2&&(access&XR_FILE_WRITE)&&!share&&(truncate||!exists)){
        static unsigned nonce;
        o->u.file.stage=malloc(PATH_CAP);
        if(!o->u.file.stage){r=XR_NT_NO_MEMORY;goto failed;}
        for(unsigned i=0;i<16;i++){
            int n=snprintf(o->u.file.stage,PATH_CAP,"%s.xr-%08x",path,++nonce);
            if(n<0||(size_t)n>=PATH_CAP){r=XR_NT_INVALID_PARAMETER;goto failed;}
            fd=open(o->u.file.stage,O_CREAT|O_EXCL|O_RDWR,0666);
            if(fd>=0||errno!=EEXIST)break;
        }
    }else if(mount.partition0&&nt->disk.users){
        if((access&XR_FILE_WRITE)&&!nt->disk.writable){r=XR_NT_ACCESS_DENIED;goto failed;}
        fd=nt->disk.fd;borrowed=true;
    }else{
        if(mount.partition0)flags=O_RDWR;
        do{fd=open(path,flags,0666);}while(fd<0&&exists&&errno==EINTR);
        if(fd<0&&mount.partition0&&!(access&XR_FILE_WRITE)){
            flags=O_RDONLY;
            do{fd=open(path,flags);}while(fd<0&&errno==EINTR);
        }
    }
    if(fd<0){phase="open";host_error=errno;r=from_errno(host_error);goto failed;}
    created=!exists&&!o->u.file.stage;
    do{rc=fstat(fd,&st);}while(rc<0&&errno==EINTR);
    if(rc){phase="fstat";host_error=errno;r=from_errno(host_error);goto failed;}
    if(!S_ISREG(st.st_mode)){r=S_ISDIR(st.st_mode)?XR_NT_FILE_IS_A_DIRECTORY:XR_NT_NOT_SUPPORTED;goto failed;}
    /* Truncate a validated open file, not an unverified path or directory. */
    if(truncate&&exists&&ftruncate(fd,0)){r=from_errno(errno);goto failed;}
    const char *ext=strrchr(path,'.');
    o->u.file.archive=o->read_only_volume && ext && (!strcasecmp(ext,".rws")||!strcasecmp(ext,".bgd")||
        !strcasecmp(ext,".bgv")||!strcasecmp(ext,".txd"));
    o->u.file.wavebank=ext && !strcasecmp(ext,".xwb");
    o->u.file.fd=fd;o->u.file.access=access;o->granted_access=access;o->share=share;memcpy(o->u.file.path,path,strlen(path)+1);
    r=insert(nt,o,0,out);if(r)goto failed;
    if(mount.partition0){
        if(!borrowed){nt->disk.fd=fd;nt->disk.writable=flags==O_RDWR;}
        nt->disk.users++;o->u.file.disk=&nt->disk;o->u.file.cursor=0;
    }
    if(information){
        /* Match the requested Xbox compatibility result for supersede and
         * overwrite-if, including when those dispositions create a file. */
        *information=disp==XR_FILE_SUPERSEDE?XR_FILE_SUPERSEDED:
                     truncate?XR_FILE_OVERWRITTEN:!exists?XR_FILE_CREATED:XR_FILE_OPENED;
    }
    OSUnlockMutex(&nt->lock);
    if(mount.partition0){
        xr_telemetry_partition0_opened();
        if(borrowed)xr_telemetry_note("telemetry=partition0_io phase=reuse status=00000000 access=%x share=%x",access,share);
    }
    return XR_NT_OK;
failed:
    if(fd>=0&&!borrowed)close(fd);
    if(o->u.file.stage){if(fd>=0)unlink(o->u.file.stage);free(o->u.file.stage);}
    if(created)unlink(path); /* only the newly created leaf, never old data */
    OSUnlockMutex(&nt->lock);free(o);
    if(mount.partition0&&phase)
        xr_telemetry_note("telemetry=partition0_io phase=%s errno=%d status=%08x access=%x share=%x disposition=%u",
                          phase,host_error,r,access,share,disp);
    return r;
}
XrNtStatus xr_nt_create_file_shared(XrNt *nt,const char *guest,unsigned access,unsigned disp,unsigned share,XrHandle *out){
    return xr_nt_create_file_shared_ex(nt,guest,access,disp,share,out,NULL);
}
XrNtStatus xr_nt_create_file(XrNt *nt,const char *guest,unsigned access,unsigned disp,XrHandle *out){return xr_nt_create_file_shared(nt,guest,access,disp,3,out);}
static XrNtStatus transfer(XrNt *nt,XrHandle h,void *buf,size_t n,const int64_t *off,size_t *done,bool writing){
    if(done)*done=0;
    if((!buf&&n)||n>INT_MAX||(off&&(*off<0||*off>LONG_MAX)))return XR_NT_INVALID_PARAMETER;
    Object *o=acquire(nt,h,false,FILE_OBJECT);if(!o)return XR_NT_INVALID_HANDLE;
    OSLockMutex(&o->lock);XrNtStatus r=XR_NT_OK;
    if(!(o->u.file.access&(writing?XR_FILE_WRITE:XR_FILE_READ)))r=XR_NT_ACCESS_DENIED;
    else {
        RawDisk *disk=o->u.file.disk;
        if(disk)OSLockMutex(&disk->lock);
        off_t start=off?(off_t)*off:o->u.file.cursor;
        if((off||disk)&&lseek(o->u.file.fd,start,SEEK_SET)<0)r=from_errno(errno);
        else{
            size_t total=0;
            if(o->u.file.archive&&n&&!writing){
                o->u.file.ahead=archive_open(o->u.file.path);
                o->u.file.archive=false;
            }
            Ahead *ahead=o->u.file.ahead;
            if(ahead&&n){
                if(!off)start=lseek(o->u.file.fd,0,SEEK_CUR);
                if(archive_hit(ahead,o->u.file.fd,start,buf,n))total=n;
            }
            while(total<n){
                ssize_t got=writing?write(o->u.file.fd,(uint8_t *)buf+total,n-total):
                                    read(o->u.file.fd,(uint8_t *)buf+total,n-total);
                if(got<0){if(errno==EINTR)continue;r=from_errno(errno);break;}
                if(!got){if(writing)r=XR_NT_IO_ERROR;else if(!total)r=XR_NT_EOF;break;}
                total+=(size_t)got;
            }
            if(done)*done=total;
            if(ahead&&n&&!r&&n==total&&start>=0&&start<=LONG_MAX-(long)n){
                off_t end=start+(off_t)n;
                if(end<ahead->start||(size_t)(end-ahead->start)>=ahead->valid){
                    ahead->start=end;ahead->pending=true;OSSignalEvent(&ahead->request);
                }
            }
            if(!writing && o->u.file.wavebank){
                unsigned seq=++o->u.file.reads;
                if(seq==1 || !(seq&63u) || r || total!=n)
                    xr_telemetry_note("telemetry=wavebank_read handle=%08x seq=%u offset=%lld requested=%u done=%u status=%08x",
                        h,seq,off?(long long)*off:-1LL,(unsigned)n,(unsigned)total,r);
            }
            if(disk)o->u.file.cursor=start+(off_t)total;
        }
        if(writing&&r)o->u.file.failed=true;
        if(disk)OSUnlockMutex(&disk->lock);
    }
    OSUnlockMutex(&o->lock);release(nt,o);return r;
}
XrNtStatus xr_nt_read_file(XrNt *nt,XrHandle h,void *p,size_t n,const int64_t *off,size_t *done){return transfer(nt,h,p,n,off,done,false);}
XrNtStatus xr_nt_write_file(XrNt *nt,XrHandle h,const void *p,size_t n,const int64_t *off,size_t *done){return transfer(nt,h,(void *)p,n,off,done,true);}
XrNtStatus xr_nt_flush_file(XrNt *nt,XrHandle h){Object *o=acquire(nt,h,false,FILE_OBJECT);if(!o)return XR_NT_INVALID_HANDLE;OSLockMutex(&o->lock);XrNtStatus r=fsync(o->u.file.fd)==0?XR_NT_OK:from_errno(errno);
    if(r&&o->u.file.stage)o->u.file.failed=true;
    OSUnlockMutex(&o->lock);release(nt,o);return r;}

XrNtStatus xr_nt_file_info(XrNt *nt,XrHandle h,XrFileInfo *out){
    if(!out)return XR_NT_INVALID_PARAMETER;
    Object *o=acquire(nt,h,false,FILE_OBJECT);if(!o)return XR_NT_INVALID_HANDLE;
    struct stat st;OSLockMutex(&o->lock);off_t pos=o->u.file.disk?o->u.file.cursor:lseek(o->u.file.fd,0,SEEK_CUR);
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
    OSLockMutex(&o->lock);
    RawDisk *disk=o->u.file.disk;
    if(disk)OSLockMutex(&disk->lock);
    XrNtStatus r=lseek(o->u.file.fd,(off_t)pos,SEEK_SET)<0?from_errno(errno):XR_NT_OK;
    if(disk){if(!r)o->u.file.cursor=(off_t)pos;OSUnlockMutex(&disk->lock);}
    OSUnlockMutex(&o->lock);release(nt,o);return r;
}
XrNtStatus xr_nt_file_set_size(XrNt *nt,XrHandle h,uint64_t size){
    if(size>LONG_MAX)return XR_NT_INVALID_PARAMETER;
    Object *o=acquire(nt,h,false,FILE_OBJECT);if(!o)return XR_NT_INVALID_HANDLE;
    OSLockMutex(&o->lock);XrNtStatus r=!(o->u.file.access&XR_FILE_WRITE)?XR_NT_ACCESS_DENIED:
        (ftruncate(o->u.file.fd,(off_t)size)?from_errno(errno):XR_NT_OK);
    if(r&&o->u.file.stage)o->u.file.failed=true;
    OSUnlockMutex(&o->lock);release(nt,o);return r;
}
XrNtStatus xr_nt_volume_info_full(XrNt *nt,XrHandle h,XrVolumeInfo *out,uint64_t *actual){
    if(!out||!actual)return XR_NT_INVALID_PARAMETER;
    Object *o=acquire_filelike(nt,h);if(!o)return XR_NT_INVALID_HANDLE;
    struct statvfs st={0};OSLockMutex(&o->lock);
    const char *path=o->kind==FILE_OBJECT?o->u.file.path:o->u.directory.path;
    XrNtStatus r=XR_NT_OK;int rc=statvfs(path,&st);uint64_t block=st.f_frsize?st.f_frsize:st.f_bsize;
    if(rc||!block||!st.f_blocks){
        /* Some SD backends succeed but return an empty geometry. Treat only
         * unavailable geometry as virtual capacity, never override a real
         * full disk (valid total, free == 0). */
        struct stat valid;int check=o->kind==FILE_OBJECT?fstat(o->u.file.fd,&valid):stat(path,&valid);
        if(check)r=from_errno(errno);
        else{out->total=UINT64_C(8)*1024*1024*1024/16384;out->available=o->read_only_volume?0:out->total;*actual=out->available;}
    }else if(st.f_blocks>UINT64_MAX/block||st.f_bavail>UINT64_MAX/block||st.f_bfree>UINT64_MAX/block)r=XR_NT_IO_ERROR;
    else{out->total=(uint64_t)st.f_blocks*block/16384;out->available=o->read_only_volume?0:(uint64_t)st.f_bavail*block/16384;
        *actual=o->read_only_volume?0:(uint64_t)st.f_bfree*block/16384;
        if(*actual>out->total){*actual=out->total;}if(out->available>*actual)out->available=*actual;}
    OSUnlockMutex(&o->lock);release(nt,o);return r;
}
XrNtStatus xr_nt_volume_info(XrNt *nt,XrHandle h,XrVolumeInfo *out){uint64_t actual;return xr_nt_volume_info_full(nt,h,out,&actual);}
XrNtStatus xr_nt_file_set_allocation(XrNt *nt,XrHandle h,uint64_t size){
    if(size>LONG_MAX)return XR_NT_INVALID_PARAMETER;
    Object *o=acquire(nt,h,false,FILE_OBJECT);if(!o)return XR_NT_INVALID_HANDLE;
    OSLockMutex(&o->lock);struct stat st;XrNtStatus r=XR_NT_OK;
    if(!(o->u.file.access&XR_FILE_WRITE))r=XR_NT_ACCESS_DENIED;
    else if(fstat(o->u.file.fd,&st))r=from_errno(errno);
    else if(size<(uint64_t)st.st_size&&ftruncate(o->u.file.fd,(off_t)size))r=from_errno(errno);
    /* FAT backend has no portable reservation above EOF; as upstream, grow
     * on actual writes rather than changing observed file size. */
    OSUnlockMutex(&o->lock);release(nt,o);return r;
}
XrNtStatus xr_nt_volume_device(XrNt *nt,XrHandle h,uint32_t *type,uint32_t *characteristics){
    if(!type||!characteristics)return XR_NT_INVALID_PARAMETER;
    Object *o=acquire_filelike(nt,h);if(!o)return XR_NT_INVALID_HANDLE;
    *type=o->read_only_volume?2u:7u; /* virtual CD-ROM view or disk view */
    *characteristics=o->read_only_volume?3u:0u;
    release(nt,o);return XR_NT_OK;
}
XrNtStatus xr_nt_fs_control(XrNt *nt,XrHandle h,uint32_t control,uint16_t *compression){
    if(control!=0x90028u&&control!=0x9003cu)return XR_NT_NOT_SUPPORTED;
    if(control==0x9003cu&&!compression)return XR_NT_INVALID_PARAMETER;
    Object *o=acquire_filelike(nt,h);if(!o)return XR_NT_INVALID_HANDLE;
    OSLockMutex(&o->lock);struct stat info;
    int rc=o->kind==FILE_OBJECT?fstat(o->u.file.fd,&info):stat(o->u.directory.path,&info);
    XrNtStatus st=rc?from_errno(errno):XR_NT_OK;
    if(!st&&control==0x9003cu)*compression=0; /* virtual FATX view, uncompressed */
    OSUnlockMutex(&o->lock);release(nt,o);return st;
}
XrNtStatus xr_nt_media_verify(XrNt *nt,XrHandle h){
    Object *o=acquire_filelike(nt,h);if(!o)return XR_NT_INVALID_HANDLE;
    XrNtStatus st=XR_NT_NOT_SUPPORTED;struct stat info;
    if(o->read_only_volume){
        OSLockMutex(&o->lock);int rc=o->kind==FILE_OBJECT?fstat(o->u.file.fd,&info):stat(o->u.directory.path,&info);
        st=rc?from_errno(errno):XR_NT_OK;OSUnlockMutex(&o->lock);
    }
    release(nt,o);return st;
}
/* Guest critical section bodies cannot contain native OSMutex structures or
 * host pointers. Shadows belong to this NT instance and survive until its
 * clients are quiescent. The registry lock is never held while blocking. */
static Critical *critical_find(XrNt *nt,uint32_t guest,bool create){
    /* The main list still owns destruction and thread-exit cleanup.
     * All insertions and lookups hold nt->lock. */
    unsigned bucket=((guest>>2)^(guest>>10))&127u;
    for(Critical *c=nt->critical_buckets[bucket];c;c=c->hash_next)
        if(c->guest==guest)return c;
    if(!create||nt->critical_count>=1024)return NULL;
    Critical *c=calloc(1,sizeof *c);if(!c)return NULL;
    c->hash_next=nt->critical_buckets[bucket];nt->critical_buckets[bucket]=c;
    c->guest=guest;OSInitMutex(&c->mutex);c->next=nt->critical;nt->critical=c;nt->critical_count++;return c;
}
XrNtStatus xr_nt_critical_init(XrNt *nt,uint32_t guest){
    if(!nt||!guest)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Critical *c=critical_find(nt,guest,true);
    XrNtStatus st=!c?XR_NT_NO_MEMORY:c->entrants?XR_NT_INVALID_PARAMETER:XR_NT_OK;
    OSUnlockMutex(&nt->lock);return st;
}
XrNtStatus xr_nt_critical_enter(XrNt *nt,uint32_t guest){
    if(!nt||!guest)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Critical *c=critical_find(nt,guest,true);
    if(c){
        OSThread *self=OSGetCurrentThread();
        // Never wait under the registry lock or bypass an outstanding entrant.
        if((!c->entrants||c->owner==self)&&OSTryLockMutex(&c->mutex)){
            c->entrants++;c->owner=self;c->depth++;
            OSUnlockMutex(&nt->lock);return XR_NT_OK;
        }
        c->entrants++;
        if(c->owner&&c->owner!=self)cs_poll_reset(nt,self);
    }
    OSUnlockMutex(&nt->lock);if(!c)return XR_NT_NO_MEMORY;
    OSLockMutex(&c->mutex);OSLockMutex(&nt->lock);
    c->owner=OSGetCurrentThread();c->depth++;
    OSUnlockMutex(&nt->lock);return XR_NT_OK;
}
XrNtStatus xr_nt_critical_leave(XrNt *nt,uint32_t guest){
    if(!nt||!guest)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Critical *c=critical_find(nt,guest,false);
    if(!c||!c->depth||c->owner!=OSGetCurrentThread()){OSUnlockMutex(&nt->lock);return XR_NT_INVALID_PARAMETER;}
    bool yield=false;uint32_t n=0,streak=0;
    if(!--c->depth){c->owner=NULL;OSThread *host=OSGetCurrentThread();CsPoll *p=cs_poll_slot(nt,host);
        if(p){uint32_t epoch=atomic_load_explicit(&cs_present_epoch,memory_order_relaxed);
            if(p->epoch!=epoch){p->epoch=epoch;p->count=p->streak=0;}
            if(p->guest!=guest)p->count=p->streak=0;
            p->guest=guest;
            if(++p->count>=(p->streak>=4?128u:1000u)){p->count=0;yield=true;
                /* Nested *different* sections must also be released first. */
                for(Critical *other=nt->critical;other;other=other->next)if(other->owner==host){yield=false;break;}
                if(yield){n=++nt->cs_yields;if(p->streak<16)p->streak++;streak=p->streak;}
            }
        }
    }
    c->entrants--;OSUnlockMutex(&nt->lock);OSUnlockMutex(&c->mutex);
    if(yield){
        if(n<=8||!(n&(n-1)))xr_telemetry_note("telemetry=cs_poll_yield guest=%08x count=%u streak=%u",guest,n,streak);
        xr_yield_guest_thread(streak);
    }
    return XR_NT_OK;
}uint32_t xr_nt_av_saved(XrNt *nt){if(!nt)return 0;OSLockMutex(&nt->lock);uint32_t v=nt->av_saved;OSUnlockMutex(&nt->lock);return v;}
void xr_nt_set_av_saved(XrNt *nt,uint32_t guest){if(nt){OSLockMutex(&nt->lock);nt->av_saved=guest;OSUnlockMutex(&nt->lock);}}
/* POSIX ctime is the closest available creation surrogate on CafeOS SD. */
static uint64_t unix_filetime(time_t t){int64_t s=(int64_t)t;return s < -INT64_C(11644473600)||s > INT64_C(1833029931770)?0:(uint64_t)(s+INT64_C(11644473600))*10000000u;}
static XrNtStatus file_attributes(const struct stat *st,XrFileAttributes *out,bool ro){
    if(!S_ISREG(st->st_mode)&&!S_ISDIR(st->st_mode))return XR_NT_NOT_SUPPORTED;
    if(st->st_size<0)return XR_NT_IO_ERROR;
    out->creation=unix_filetime(st->st_ctime);out->access=unix_filetime(st->st_atime);out->write=unix_filetime(st->st_mtime);out->change=out->write;
    out->size=S_ISDIR(st->st_mode)?0:(uint64_t)st->st_size;out->allocation=(out->size+4095u)&~UINT64_C(4095);
    out->attributes=S_ISDIR(st->st_mode)?0x10u:0x80u;
    if(ro||!(st->st_mode&S_IWUSR))out->attributes=(out->attributes&~0x80u)|1u;
    return XR_NT_OK;
}
XrNtStatus xr_nt_query_attributes(XrNt *nt,const char *guest,XrFileAttributes *out){
    if(!out)return XR_NT_INVALID_PARAMETER;
    char host[PATH_CAP];XrNtStatus r=xr_nt_path(nt,guest,host,sizeof host,false);if(r)return r;
    struct stat st;if(stat(host,&st))return from_errno(errno);
    char probe[PATH_CAP];return file_attributes(&st,out,xr_nt_path(nt,guest,probe,sizeof probe,true)==XR_NT_ACCESS_DENIED);
}
XrNtStatus xr_nt_handle_attributes(XrNt *nt,XrHandle h,XrFileAttributes *out){
    if(!out)return XR_NT_INVALID_PARAMETER;
    Object *o=acquire_filelike(nt,h);if(!o)return XR_NT_INVALID_HANDLE;
    OSLockMutex(&o->lock);struct stat st;int rc=o->kind==FILE_OBJECT?fstat(o->u.file.fd,&st):stat(o->u.directory.path,&st);
    XrNtStatus status=rc?from_errno(errno):file_attributes(&st,out,o->read_only_volume);
    OSUnlockMutex(&o->lock);release(nt,o);return status;
}
/* Some CafeOS/emulator mkdir backends create missing ancestors. NT
 * directory creation must be one component at a time, so check the parent
 * explicitly instead of relying on mkdir to reject a missing parent. */
static XrNtStatus directory_parent(const char *path){
    char parent[PATH_CAP];size_t n=strlen(path);
    while(n>1&&path[n-1]=='/')n--;
    while(n&&path[n-1]!='/')n--;
    if(!n)strcpy(parent,".");
    else{
        if(n>=sizeof parent)return XR_NT_INVALID_PARAMETER;
        memcpy(parent,path,n);parent[n]=0;
    }
    struct stat st;
    if(stat(parent,&st))return errno==ENOENT?XR_NT_PATH_NOT_FOUND:from_errno(errno);
    return S_ISDIR(st.st_mode)?XR_NT_OK:XR_NT_NOT_A_DIRECTORY;
}
/* Provision only the trusted configured mount root, not missing arbitrary
 * ancestors. Explicit NT directory creation handles just the leaf. */
static XrNtStatus ensure_mount_root(const char *path){
    struct stat st;
    if(stat(path,&st)){
        if(errno!=ENOENT)return from_errno(errno);
        XrNtStatus parent=directory_parent(path);if(parent)return parent;
        if(mkdir(path,0777)&&errno!=EEXIST)return errno==ENOENT?XR_NT_PATH_NOT_FOUND:from_errno(errno);
        if(stat(path,&st))return from_errno(errno);
    }
    return S_ISDIR(st.st_mode)?XR_NT_OK:XR_NT_NOT_A_DIRECTORY;
}
static XrNtStatus directory_open_error(const char *path,int error){
    struct stat st;
    if(error==ENOTDIR||(!stat(path,&st)&&!S_ISDIR(st.st_mode)))return XR_NT_NOT_A_DIRECTORY;
    return from_errno(error);
}
XrNtStatus xr_nt_create_directory_shared(XrNt *nt,const char *guest,unsigned access,unsigned disp,unsigned share,XrHandle *out,uint32_t *information){
    if(information)*information=0;
    if(!nt||!out||!access||(access&~7u)||(share&~7u)||disp<XR_FILE_OPEN||disp>XR_FILE_OPEN_IF)return XR_NT_INVALID_PARAMETER;
    bool create=disp!=XR_FILE_OPEN,created=false;
    char path[PATH_CAP];ResolvedMount mount;
    /* Creating a directory needs a writable namespace, not write access
     * on the returned handle (FILE_LIST_DIRECTORY alone is valid). */
    XrNtStatus st=resolve_path(nt,guest,path,sizeof path,create||(access&(XR_FILE_WRITE|XR_FILE_DELETE))!=0,&mount,true);if(st)return st;
    if(mount.partition0)return XR_NT_NOT_A_DIRECTORY;
    Object *o=make_object(DIRECTORY_OBJECT);if(!o)return XR_NT_NO_MEMORY;
    o->read_only_volume=mount.drive==0;
    OSLockMutex(&nt->lock);
    DIR *dir=NULL;
    if(!compatible_share(nt,path,access,share)){st=XR_NT_SHARING_VIOLATION;goto failed;}
    /* Avoid mutation if no handle can be returned. Lock covers the full
     * create/open decision and insertion against other guest callers. */
    bool slot=false;for(unsigned i=0;i<SLOTS;i++)if(!nt->slot[i].obj&&nt->slot[i].generation!=0xffffffu){slot=true;break;}
    if(!slot){st=XR_NT_NO_MEMORY;goto failed;}
    if(create){
        if(!mount.root&&(st=ensure_mount_root(nt->mount[mount.drive])))goto failed;
        if((st=directory_parent(path)))goto failed;
        if(!mkdir(path,0777))created=true;
        else{
            int error=errno;
            if(error!=EEXIST){st=error==ENOENT?XR_NT_PATH_NOT_FOUND:directory_open_error(path,error);goto failed;}
            if(disp==XR_FILE_CREATE){st=XR_NT_NAME_COLLISION;goto failed;}
        }
        dir=opendir(path);
    }else{
        dir=opendir(path);
        if(!dir&&errno==ENOENT&&mount.root&&mount.drive!=0){
            /* Preserve lazy volume-root opening; FILE_OPEN does not create
             * arbitrary child paths, and reports FILE_OPENED on success. */
            st=ensure_mount_root(path);if(st)goto failed;
            dir=opendir(path);
        }
    }
    if(!dir){st=directory_open_error(path,errno);goto failed;}
    o->u.directory.dir=dir;o->granted_access=access;o->share=share;strcpy(o->u.directory.path,path);
    st=insert(nt,o,0,out);
    if(st)goto failed;
    if(information)*information=created?XR_FILE_CREATED:XR_FILE_OPENED;
    OSUnlockMutex(&nt->lock);return XR_NT_OK;
failed:
    if(dir)closedir(dir);
    /* Do not remove an existing directory on failure. */
    if(created)rmdir(path);
    OSUnlockMutex(&nt->lock);free(o);return st;
}
XrNtStatus xr_nt_open_directory_shared(XrNt *nt,const char *guest,unsigned access,unsigned share,XrHandle *out){
    return xr_nt_create_directory_shared(nt,guest,access,XR_FILE_OPEN,share,out,NULL);
}
XrNtStatus xr_nt_open_directory_access(XrNt *nt,const char *guest,unsigned access,XrHandle *out){return xr_nt_open_directory_shared(nt,guest,access,3,out);}
XrNtStatus xr_nt_open_directory(XrNt *nt,const char *guest,XrHandle *out){return xr_nt_open_directory_access(nt,guest,XR_FILE_READ,out);}
static bool valid_pattern(const char *p){
    if(!p)return true;
    size_t n=strlen(p);if(n>=256)return false;
    for(unsigned i=0;i<n;i++)if((unsigned char)p[i]<32||strchr("\\/:<>|\"",p[i]))return false;
    return true;
}
static bool match_pattern(const char *p,const char *n){
    const char *star=NULL,*retry=NULL;
    while(*n){
        if(*p=='?'||(*p&&tolower((unsigned char)*p)==tolower((unsigned char)*n))){p++;n++;}
        else if(*p=='*'){star=p++;retry=n;}
        else if(star){p=star+1;n=++retry;}
        else return false;
    }
    while(*p=='*')p++;
    return !*p;
}
XrNtStatus xr_nt_query_directory(XrNt *nt,XrHandle h,const char *pattern,bool restart,size_t capacity,char name[256],XrFileAttributes *attr,size_t *length){
    if(!name||!attr||!length||!valid_pattern(pattern))return XR_NT_INVALID_PARAMETER;
    *length=0;Object *o=acquire(nt,h,false,DIRECTORY_OBJECT);if(!o)return XR_NT_INVALID_HANDLE;
    OSLockMutex(&o->lock);XrNtStatus st=XR_NT_NO_MORE_FILES;
    if(restart||!o->u.directory.started){
        if(restart){DIR *fresh=opendir(o->u.directory.path);if(!fresh){st=from_errno(errno);goto done;}closedir(o->u.directory.dir);o->u.directory.dir=fresh;}
        o->u.directory.pending[0]=0;o->u.directory.eof=false;o->u.directory.started=true;o->u.directory.index=0;
        strcpy(o->u.directory.pattern,(!pattern||!*pattern||!strcmp(pattern,"*.*"))?"*":pattern);
    }
    if(o->u.directory.eof)goto done;
    for(;;){
        if(!*o->u.directory.pending){
            errno=0;struct dirent *de=readdir(o->u.directory.dir);
            if(!de){if(errno)st=from_errno(errno);else o->u.directory.eof=true;break;}
            if(!strcmp(de->d_name,".")||!strcmp(de->d_name,"..")||!valid_pattern(de->d_name)||strlen(de->d_name)>=sizeof o->u.directory.pending||!match_pattern(o->u.directory.pattern,de->d_name))continue;
            strcpy(o->u.directory.pending,de->d_name);
        }
        size_t n=strlen(o->u.directory.pending);
        if(n>capacity){st=XR_NT_BUFFER_TOO_SMALL;break;} /* entry not lost */
        char path[PATH_CAP];int k=snprintf(path,sizeof path,"%s%s%s",o->u.directory.path,o->u.directory.path[strlen(o->u.directory.path)-1]=='/'?"":"/",o->u.directory.pending);
        if(k<0||(size_t)k>=sizeof path){st=XR_NT_INVALID_PARAMETER;break;}
        struct stat info;if(stat(path,&info)){st=from_errno(errno);o->u.directory.pending[0]=0;break;}
        st=file_attributes(&info,attr,o->read_only_volume);
        if(st==XR_NT_NOT_SUPPORTED){o->u.directory.pending[0]=0;continue;}
        if(!st){memcpy(name,o->u.directory.pending,n+1);*length=n;o->u.directory.pending[0]=0;o->u.directory.index++;}
        break;
    }
done:OSUnlockMutex(&o->lock);release(nt,o);return st;
}
XrNtStatus xr_nt_delete_file(XrNt *nt,const char *guest){
    char host[PATH_CAP];XrNtStatus r=xr_nt_path(nt,guest,host,sizeof host,true);if(r)return r;
    /* Only regular files within the explicit writable drive mounts. No dirs. */
    struct stat st;if(stat(host,&st))return from_errno(errno);
    if(!S_ISREG(st.st_mode))return XR_NT_ACCESS_DENIED;
    OSLockMutex(&nt->lock);
    if(!compatible_share(nt,host,XR_FILE_DELETE,7)){OSUnlockMutex(&nt->lock);return XR_NT_SHARING_VIOLATION;}
    r=unlink(host)?from_errno(errno):XR_NT_OK;OSUnlockMutex(&nt->lock);return r;
}
/* Supported bodies are an event dispatcher header or an opaque file token.
 * Never return native pointers. Monotonic cells prevent stale-pointer ABA. */
XrNtStatus xr_nt_reference_object(XrNt *nt,XrMemory *m,XrHandle h,uint32_t type,uint32_t *guest){
    if(!nt||!m||!m->ram||!guest)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);XrNtStatus st=XR_NT_INVALID_HANDLE;Slot *s=find_handle(nt,h);
    Object *o=s?s->obj:h==UINT32_C(0xfffffffe)?thread_for_host(nt,OSGetCurrentThread()):NULL;
    if(!o)goto done;
    unsigned ordinal=o->kind==EVENT?16:(o->kind==FILE_OBJECT||o->kind==DIRECTORY_OBJECT)?71:o->kind==THREAD_OBJECT?259:0;
    if(!ordinal){st=XR_NT_NOT_SUPPORTED;goto done;}
    if(type&&type!=xr_kernel_data_type(m,ordinal)&&type!=xr_kernel_data_address(m,ordinal)){st=XR_NT_OBJECT_TYPE_MISMATCH;goto done;}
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
    }drop_locked(o);st=XR_NT_OK;}else for(unsigned i=0;i<32;i++){Device *d=&nt->devices[i];if(d->address==va&&d->memory==m&&d->refs){--d->refs;xr_guest_store(m,va+4,4,d->refs+1);st=XR_NT_OK;break;}}
    OSUnlockMutex(&nt->lock);return st;
}
/* Read-only virtual configuration, not console EEPROM decryption.
 * Factory AV and game-region words describe the virtual North American
 * console; no real EEPROM, policy/password or arbitrary index is exposed. */
XrNtStatus xr_nt_query_setting(XrNt *nt,uint32_t index,uint32_t *value){
    if(!nt||!value)return XR_NT_INVALID_PARAMETER;
    switch(index){
    case 0:case 8:case 9:case 0x0a:case 0x11:*value=0;return XR_NT_OK;
    case 7:*value=1;return XR_NT_OK;
    case 0x103:*value=0x00400100u;return XR_NT_OK; /* factory AV: NTSC-M, 60Hz, no pack bits */
    case 0x104:*value=1;return XR_NT_OK; /* factory game region: North America */
    default:return XR_NT_NAME_NOT_FOUND;
    }
}
XrNtStatus xr_nt_reference_pointer(XrNt *nt,XrMemory *m,uint32_t va){
    if(!nt||!m)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Ref *r=find_reference(nt,va);XrNtStatus st=XR_NT_INVALID_HANDLE;
    if(r&&nt->reference_memory==m){if(r->obj->refs==UINT_MAX)st=XR_NT_NO_MEMORY;else{r->obj->refs++;r->count++;st=XR_NT_OK;}}else for(unsigned i=0;i<32;i++){Device *d=&nt->devices[i];if(d->address==va&&d->memory==m){if(d->refs>=UINT_MAX-1)st=XR_NT_NO_MEMORY;else{++d->refs;xr_guest_store(m,va+4,4,d->refs+1);st=XR_NT_OK;}break;}}
    OSUnlockMutex(&nt->lock);return st;
}
/* Guest link records target only the fixed mount layer. D stays read-only,
 * U and Z stay within their partition, and T may address its dedicated
 * mount or title data inside partition1 (U). No host links or chains. */
XrNtStatus xr_nt_link_create(XrNt *nt,const char *name,const char *target){
    int i=link_index(name),mount=base_target(target);
    if(!nt||i<0||mount<0||strlen(target)>=PATH_CAP)return XR_NT_INVALID_PARAMETER;
    int fixed=fixed_drive(i);
    if(fixed>=0&&fixed!=mount&&!(fixed==1&&mount==2))return XR_NT_INVALID_PARAMETER;
    char path[PATH_CAP];XrNtStatus st=resolve_path(nt,target,path,sizeof path,false,NULL,false);if(st)return st;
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
    if(!nt||!name||!out)return XR_NT_INVALID_PARAMETER;
    int i=link_index(name);if(i<0)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Object *o=nt->links[i];if(o)o->refs++;OSUnlockMutex(&nt->lock);
    if(!o){
        /* The fixed mount remains available if no explicit link is registered. */
        const char *target=i==3?"\\Device\\CdRom0":i==20?"\\Device\\Harddisk0\\partition1":i==25?"\\Device\\Harddisk0\\partition2":i==19?"T:\\":NULL;
        if(!target)return XR_NT_NAME_NOT_FOUND;
        o=make_object(LINK_OBJECT);if(!o)return XR_NT_NO_MEMORY;strcpy(o->u.target,target);
    }
    if(!o)return XR_NT_NAME_NOT_FOUND;
    XrNtStatus st=insert(nt,o,0,out);if(st)release(nt,o);return st;
}
static unsigned object_namespace(const char *p){
    if(!strcasecmp(p,"\\??")||!strcasecmp(p,"\\??\\")||!strcasecmp(p,"\\DosDevices")||!strcasecmp(p,"\\DosDevices\\"))return 1;
    if(!strcasecmp(p,"\\BaseNamedObjects")||!strcasecmp(p,"\\BaseNamedObjects\\")||!strcasecmp(p,"\\Win32NamedObjects")||!strcasecmp(p,"\\Win32NamedObjects\\"))return 2;
    return 0;
}
XrNtStatus xr_nt_namespace_name(XrNt *nt,XrHandle root,const char *name,char *out,size_t cap){
    if(!nt||!name||!out||!cap)return XR_NT_INVALID_PARAMETER;
    unsigned ns=0;
    /* XDK -3 is the DOS device namespace (upstream bridge_build_oa).
       Keep -2 + explicit drive spelling compatible with earlier runtimes. */
    if(root==UINT32_C(0xfffffffd))ns=1;
    else if(root==UINT32_C(0xfffffffe))ns=name[0]&&name[1]==':'?1:2;
    else if(root){
        Object *o=acquire(nt,root,false,NAMESPACE_DIRECTORY);
        if(!o)return XR_NT_INVALID_HANDLE;
        ns=object_namespace(o->u.target);release(nt,o);
    }
    if(ns&&sep(name[0]))return XR_NT_INVALID_PARAMETER;
    const char *prefix=ns==1?"\\??\\":ns==2?"\\Win32NamedObjects\\":"";
    size_t n=strlen(prefix),len=strlen(name);
    if(n>=cap||len>=cap-n)return XR_NT_INVALID_PARAMETER;
    memcpy(out,prefix,n);memcpy(out+n,name,len+1);return XR_NT_OK;
}
XrNtStatus xr_nt_open_object_directory(XrNt *nt,const char *name,XrHandle *out){
    if(!nt||!name||!out)return XR_NT_INVALID_PARAMETER;
    unsigned ns=object_namespace(name);if(!ns)return XR_NT_NAME_NOT_FOUND;
    Object *o=make_object(NAMESPACE_DIRECTORY);if(!o)return XR_NT_NO_MEMORY;
    strcpy(o->u.target,ns==1?"\\??":"\\Win32NamedObjects");
    XrNtStatus st=insert(nt,o,0,out);if(st)free(o);return st;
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
        Object *mut=nt->owned_mutants;while(mut){Object *next=mut->u.mutant.next;if(mut->u.mutant.owner==o->u.thread.host)mutant_unlock_all(nt,mut,true);mut=next;}
        /* Release only guest critical sections owned by this exiting host. */
        for(Critical *c=nt->critical;c;c=c->next)if(c->owner==o->u.thread.host){
            unsigned depth=c->depth;c->depth=0;c->owner=NULL;c->entrants-=depth;
            while(depth--)OSUnlockMutex(&c->mutex);
        }
        CsPoll *poll=cs_poll_slot(nt,o->u.thread.host);if(poll)memset(poll,0,sizeof *poll);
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
static bool dpc_address(uint32_t va,uint32_t *off){
    if((va&3)||!((va>=4096&&va<XR_KERNEL_DATA_BASE)||
        (va>=0x80000000u&&va<0x84000000u)))return false;
    *off=va&(XR_RAM_BYTES-1);
    return *off<=XR_KERNEL_DATA_BASE-28;
}
static Dpc *find_dpc(XrNt *nt,uint32_t va){
    uint32_t off;if(!dpc_address(va,&off))return NULL;
    for(unsigned i=0;i<SLOTS;i++)if(nt->dpc[i].call.address&&
        (nt->dpc[i].call.address&(XR_RAM_BYTES-1))==off)return &nt->dpc[i];
    return NULL;
}
XrNtStatus xr_nt_dpc_init(XrNt *nt,XrMemory *m,uint32_t va,uint32_t routine,uint32_t context){
    uint32_t off;if(!nt||!m||!dpc_address(va,&off)||!routine||routine>=XR_KERNEL_DATA_BASE||!xr_ram_span(m,va,28))return XR_NT_INVALID_PARAMETER;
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
        d->queued=false;xr_guest_store(nt->dpc_memory,d->call.address+2,1,0);ok=true;break;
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
XrNtStatus xr_nt_thread_alert(XrNt *nt,uint32_t key,unsigned mode,bool *previous){
    if(!nt||mode>1)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Object *o=thread_by_key(nt,key);XrNtStatus st=XR_NT_INVALID_HANDLE;
    if(o&&!o->u.thread.done){
        if(previous)*previous=o->u.thread.alerted[mode];
        o->u.thread.alerted[mode]=true;dispatch_locked(nt);st=XR_NT_OK;
    }
    OSUnlockMutex(&nt->lock);return st;
}
XrNtStatus xr_nt_thread_hold_start(XrNt *nt,uint32_t key,void *gate,bool *cancel){
    if(!nt||!gate||!cancel)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Object *o=thread_by_key(nt,key);XrNtStatus st=XR_NT_INVALID_HANDLE;
    if(o&&!o->u.thread.done&&!o->u.thread.start_gate){o->u.thread.start_gate=gate;o->u.thread.start_cancel=cancel;st=XR_NT_OK;}
    OSUnlockMutex(&nt->lock);return st;
}
void xr_nt_thread_cancel_start(XrNt *nt,uint32_t key,void *gate){
    if(!nt||!gate)return;
    OSLockMutex(&nt->lock);Object *o=thread_by_key(nt,key);
    if(o&&o->u.thread.start_gate==gate){
        __atomic_store_n(o->u.thread.start_cancel,true,__ATOMIC_RELEASE);
        o->u.thread.start_gate=NULL;o->u.thread.start_cancel=NULL;OSSignalEvent(gate);
    }
    OSUnlockMutex(&nt->lock);
}
XrNtStatus xr_nt_thread_resume(XrNt *nt,uint32_t id,bool keyed,bool alert,uint32_t *previous){
    if(!nt||!previous)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Object *o=resolve_locked(nt,id,keyed);XrNtStatus st=XR_NT_INVALID_HANDLE;
    if(o&&o->kind==THREAD_OBJECT&&!o->u.thread.done){
        *previous=o->u.thread.start_gate?1:0;
        if(alert){o->u.thread.alerted[0]=true;dispatch_locked(nt);}
        if(o->u.thread.start_gate){OSEvent *gate=o->u.thread.start_gate;o->u.thread.start_gate=NULL;o->u.thread.start_cancel=NULL;OSSignalEvent(gate);}
        st=XR_NT_OK;
    }
    OSUnlockMutex(&nt->lock);return st;
}
static XrNtStatus create_mutant(XrNt *nt,uint32_t key,bool initial,XrHandle *out,XrMemory *m){
    if(!nt||(!key&&!out))return XR_NT_INVALID_PARAMETER;
    Object *o=make_object(MUTANT);if(!o)return XR_NT_NO_MEMORY;
    /* Publish and initialize under the same recursive registry lock. */
    OSLockMutex(&nt->lock);XrNtStatus st=insert(nt,o,key,out);
    if(!st){
        if(m){o->shadow_mem=m;o->shadow_va=key;memset(xr_ram_span(m,key,32),0,32);xr_guest_store(m,key,1,2);xr_guest_store(m,key+2,1,8);xr_guest_store(m,key+8,4,key+8);xr_guest_store(m,key+12,4,key+8);xr_guest_store(m,key+16,4,key+16);xr_guest_store(m,key+20,4,key+16);}
        if(initial)mutant_take(nt,o,OSGetCurrentThread());else update_shadow(o);
    }else free(o);
    OSUnlockMutex(&nt->lock);return st;
}
XrNtStatus xr_nt_create_mutant(XrNt *nt,bool initial,XrHandle *out){return create_mutant(nt,0,initial,out,NULL);}
XrNtStatus xr_ke_initialize_mutant(XrNt *nt,uint32_t key,bool initial){return !key||(key&3)?XR_NT_INVALID_PARAMETER:create_mutant(nt,key,initial,NULL,NULL);}
XrNtStatus xr_ke_initialize_mutant_guest(XrNt *nt,XrMemory *m,uint32_t key,bool initial){
    if(!m||!key||(key&3)||key>XR_KERNEL_DATA_BASE-32||!xr_ram_span(m,key,32))return XR_NT_INVALID_PARAMETER;
    return create_mutant(nt,key,initial,NULL,m);
}
XrNtStatus xr_nt_mutant_release(XrNt *nt,uint32_t id,bool keyed,bool abandoned,int32_t *previous){
    if(!nt)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Object *o=resolve_locked(nt,id,keyed);XrNtStatus st=XR_NT_INVALID_HANDLE;
    if(o&&o->kind==MUTANT){
        if(o->u.mutant.owner!=OSGetCurrentThread())st=XR_NT_MUTANT_NOT_OWNED;
        else{
            if(previous)*previous=1-(int32_t)o->u.mutant.depth;
            if(abandoned||o->u.mutant.depth==1){mutant_unlock_all(nt,o,abandoned);dispatch_locked(nt);}
            else{--o->u.mutant.depth;update_shadow(o);}
            st=XR_NT_OK;
        }
    }
    OSUnlockMutex(&nt->lock);return st;
}
XrNtStatus xr_nt_pulse_event(XrNt *nt,uint32_t id,bool keyed,bool *previous){
    if(!nt)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);Object *o=resolve_locked(nt,id,keyed);XrNtStatus st=XR_NT_INVALID_HANDLE;
    if(o&&o->kind==EVENT&&refresh_event(o)){
        if(previous)*previous=o->u.event.signaled;
        o->u.event.signaled=true;update_shadow(o);dispatch_locked(nt);o->u.event.signaled=false;update_shadow(o);st=XR_NT_OK;
    }
    OSUnlockMutex(&nt->lock);return st;
}
/* DEVICE_OBJECT subset, independent of host pointers and guest pool frees.
 * No IRP dispatch or driver list ownership is inferred from an arbitrary
 * DRIVER_OBJECT pointer. Named devices are reserved in this local registry. */
XrNtStatus xr_nt_device_create(XrNt *nt,XrMemory *m,XrGuestPages *pages,uint32_t driver,uint32_t extension,uint32_t name,uint32_t type,uint32_t exclusive,uint32_t output){
    if(!nt||!m||!pages||!output||(output&3)||output>XR_KERNEL_DATA_BASE-4||!xr_ram_span(m,output,4)||extension>65536||type>255||exclusive>1||(driver&&(!xr_ram_span(m,driver,4)||driver>=XR_KERNEL_DATA_BASE)))return XR_NT_INVALID_PARAMETER;
    char text[128]={0};
    if(name){
        uint64_t len,cap,buf;
        if(!xr_ram_span(m,name,8)||!xr_guest_load(m,name,2,&len)||!xr_guest_load(m,name+2,2,&cap)||!xr_guest_load(m,name+4,4,&buf)||!len||len>cap||len>=sizeof text||!buf||!xr_ram_span(m,(uint32_t)buf,(size_t)len)||!xr_memory_ram_read(m,(uint32_t)buf,text,(size_t)len)||memchr(text,0,(size_t)len))return XR_NT_INVALID_PARAMETER;
        if(strncasecmp(text,"\\Device\\",8)||!text[8])return XR_NT_NOT_SUPPORTED;
        for(unsigned i=8;i<len;i++)if((unsigned char)text[i]<32||strchr("/\\:*?<>|\"",text[i]))return XR_NT_INVALID_PARAMETER;
    }
    OSLockMutex(&nt->lock);Device *free_slot=NULL;XrNtStatus st=XR_NT_NO_MEMORY;
    for(unsigned i=0;i<32;i++){
        Device *d=&nt->devices[i];if(!d->address){if(!free_slot)free_slot=d;}
        else if(*text&&!strcasecmp(text,d->name)){st=XR_NT_NAME_COLLISION;goto done;}
    }
    uint32_t address=0,bytes=0x48+extension;
    if(free_slot&&xr_pages_alloc_device(pages,bytes,&address)){
        if(output>=address&&output<address+bytes){xr_pages_free_device(pages,address);st=XR_NT_INVALID_PARAMETER;goto done;}
        *free_slot=(Device){.memory=m,.pages=pages,.address=address,.size=bytes,.driver=driver,.type=type};strcpy(free_slot->name,text);
        xr_guest_store(m,address,2,3);xr_guest_store(m,address+2,2,0x48);xr_guest_store(m,address+4,4,1);
        xr_guest_store(m,address+8,4,driver);xr_guest_store(m,address+0x14,4,0x80u|(exclusive?8u:0u));
        xr_guest_store(m,address+0x18,4,extension?address+0x48:0);xr_guest_store(m,address+0x1c,1,type);xr_guest_store(m,address+0x1e,1,1);xr_guest_store(m,address+0xc,4,address);xr_guest_store(m,address+0x20,4,type==2?2048:512);
        xr_guest_store(m,address+0x28,2,4);xr_guest_store(m,address+0x2a,1,12);xr_guest_store(m,address+0x2c,4,address+0x2c);xr_guest_store(m,address+0x30,4,address+0x2c);
        xr_guest_store(m,output,4,address);st=XR_NT_OK;
    }
done:OSUnlockMutex(&nt->lock);return st;
}
XrNtStatus xr_nt_device_delete(XrNt *nt,XrMemory *m,XrGuestPages *pages,uint32_t address){
    if(!nt||!m||!pages||!address)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);XrNtStatus st=XR_NT_INVALID_HANDLE;
    for(unsigned i=0;i<32;i++){Device *d=&nt->devices[i];if(d->address==address&&d->memory==m&&d->pages==pages){
        if(!d->refs&&xr_pages_free_device(pages,address)){if(d->backing)xr_nt_close(nt,d->backing);memset(d,0,sizeof *d);st=XR_NT_OK;}
        else st=XR_NT_ACCESS_DENIED;
        break;
    }}
    OSUnlockMutex(&nt->lock);return st;
}
XrNtStatus xr_nt_av_set_mode(XrNt *nt,uint32_t step,uint32_t mode,uint32_t format,uint32_t pitch,uint32_t frame){
    if(!nt)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);nt->av_step=step;nt->av_mode=mode;nt->av_format=format;nt->av_pitch=pitch;nt->av_frame=frame;OSUnlockMutex(&nt->lock);
    return XR_NT_OK;
}
XrNtStatus xr_nt_av_option(XrNt *nt,uint32_t option,uint32_t param,uint32_t *value){
    if(!nt||!value)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);XrNtStatus st=XR_NT_OK;
    switch(option){
        case 1:*value=nt->av_mode;break;
        case 2:nt->av_mode=param;*value=0;break;
        case 6:*value=0x00400104;break; /* virtual HDTV pack, NTSC-M, 60Hz */
        case 8:*value=4;break; /* virtual encoder type */
        case 9:case 14:*value=0x57;break; /* 480i/p, 720p, widescreen, 60Hz */
        case 10:case 11:case 12:*value=0;break; /* encoder-only controls, no host TV hardware */
        case 13:nt->av_mode=0;*value=0;break;
        /* XDK reads bit 0 of the output for field parity. Our progressive
         * display has no alternating fields. Always initialize the result,
         * matching the upstream virtual encoder's zero response. */
        case 0x0f:*value=0;break;
        default:st=XR_NT_NOT_SUPPORTED;break;
    }
    OSUnlockMutex(&nt->lock);return st;
}
XrNtStatus xr_nt_smbus(XrNt *nt,uint32_t slave,uint32_t command,bool word,bool write,uint32_t *value){
    if(!nt||!value||slave>255||command>255)return XR_NT_INVALID_PARAMETER;
    if(word||slave!=0x20||(*value>255&&write))return XR_NT_NOT_SUPPORTED;
    OSLockMutex(&nt->lock);XrNtStatus st=XR_NT_OK;
    if(write){
        switch(command){case 7:nt->smc_led_override=(uint8_t)*value;break;case 8:nt->smc_led_states=(uint8_t)*value;break;case 0x1b:nt->smc_scratch=(uint8_t)*value;break;default:st=XR_NT_NOT_SUPPORTED;break;}
    }else{
        switch(command){
            case 1:{static const uint8_t version[]={'P','0','1'};*value=version[nt->smc_version_index++%3];nt->smc_version_index%=3;break;}
            case 3:{struct stat info;*value=!stat(nt->mount[0],&info)&&S_ISDIR(info.st_mode)?0x60:0x10;break;}
            case 4:*value=4;break; /* same virtual AV pack as AV query */
            case 7:*value=nt->smc_led_override;break;
            case 8:*value=nt->smc_led_states;break;
            case 0x1b:*value=nt->smc_scratch;break;
            default:st=XR_NT_NOT_SUPPORTED;break;
        }
    }
    OSUnlockMutex(&nt->lock);return st;
}
void xr_nt_request_shutdown(XrNt *nt){if(nt){OSLockMutex(&nt->lock);nt->shutdown_requested=true;OSUnlockMutex(&nt->lock);}}
bool xr_nt_shutdown_pending(XrNt *nt){if(!nt)return false;OSLockMutex(&nt->lock);bool pending=nt->shutdown_requested;OSUnlockMutex(&nt->lock);return pending;}
/* Adjust guest wall time only. Relative timers, TSC and host filesystem
 * timestamps deliberately remain independent of this virtual offset. */
static uint64_t clock_locked(XrNt *nt){
    uint64_t hz=OSTimerClockSpeed;
    if(!nt->clock_override){
        uint64_t ticks=(uint64_t)OSGetTime();
        return (UINT64_C(12591158400)+ticks/hz)*10000000u+(ticks%hz)*10000000u/hz;
    }
    uint64_t ticks=(uint64_t)OSGetSystemTime()-nt->clock_anchor;
    uint64_t elapsed=(ticks/hz)*10000000u+(ticks%hz)*10000000u/hz;
    return elapsed>(uint64_t)INT64_MAX-nt->clock_value?(uint64_t)INT64_MAX:nt->clock_value+elapsed;
}
uint64_t xr_nt_system_time(XrNt *nt){
    if(!nt)return 0;
    OSLockMutex(&nt->lock);uint64_t v=clock_locked(nt);OSUnlockMutex(&nt->lock);return v;
}
XrNtStatus xr_nt_set_system_time(XrNt *nt,uint64_t v,uint64_t *previous){
    if(!nt||v>INT64_MAX)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);if(previous)*previous=clock_locked(nt);
    nt->clock_value=v;nt->clock_anchor=(uint64_t)OSGetSystemTime();nt->clock_override=true;
    OSUnlockMutex(&nt->lock);return XR_NT_OK;
}
/* Configuration mechanism #1 on the explicitly bound guest port bus.
 * Never reaches host PCI hardware. Reads publish only after every access
 * succeeds; writes may be partial if a device rejects a later transaction. */
XrNtStatus xr_nt_pci_access(XrNt *nt,XrMemory *m,uint32_t bus,uint32_t slot,uint32_t reg,uint32_t buffer,uint32_t bytes,bool write){
    if(!nt||!m||bus>255||slot>255||reg>=256||!bytes||bytes>256-reg||!buffer||!xr_memory_access(m,buffer,bytes,write?XR_ACCESS_READ:XR_ACCESS_WRITE))return XR_NT_INVALID_PARAMETER;
    uint8_t data[256];if(write&&!xr_memory_ram_read(m,buffer,data,bytes))return XR_NT_INVALID_PARAMETER;
    /* A supplied port bus owns PCI configuration. Without one, provide
     * the virtual NV2A endpoint only; never access physical PCI hardware. */
    if(!m->ports.write&&!m->ports.read){
        if(bus!=1||slot!=0)return XR_NT_NOT_SUPPORTED;
        OSLockMutex(&nt->lock);
        XrNtStatus st=XR_NT_OK;
        if(write){
            /* Vendor/device ID is immutable, even across mixed-width writes. */
            for(uint32_t i=0;i<bytes;i++)if(reg+i>=4)nt->nv2a_pci[reg+i]=data[i];
        }else if(!xr_memory_ram_write(m,buffer,nt->nv2a_pci+reg,bytes))st=XR_NT_INVALID_PARAMETER;
        OSUnlockMutex(&nt->lock);return st;
    }
    if(!m->ports.write||(!write&&!m->ports.read))return XR_NT_NOT_SUPPORTED;
    OSLockMutex(&nt->lock);XrNtStatus st=XR_NT_OK;
    for(uint32_t i=0;i<bytes;){
        uint32_t offset=reg+i,width=1;
        if(!(offset&3)&&bytes-i>=4)width=4;else if(!(offset&1)&&bytes-i>=2)width=2;
        uint32_t selector=0x80000000u|(bus<<16)|((slot&31u)<<11)|((slot>>5)<<8)|(offset&0xfcu);
        uint32_t value=0;uint16_t port=(uint16_t)(0xcfc+(offset&3));
        if(!xr_port_write(m,0xcf8,4,selector)){st=XR_NT_IO_ERROR;break;}
        if(write){
            for(unsigned j=0;j<width;j++)value|=(uint32_t)data[i+j]<<(8*j);
            if(!xr_port_write(m,port,width,value)){st=XR_NT_IO_ERROR;break;}
        }else{
            if(!xr_port_read(m,port,width,&value)){st=XR_NT_IO_ERROR;break;}
            for(unsigned j=0;j<width;j++)data[i+j]=(uint8_t)(value>>(8*j));
        }
        i+=width;
    }
    if(!write&&!st&&!xr_memory_ram_write(m,buffer,data,bytes))st=XR_NT_INVALID_PARAMETER;
    OSUnlockMutex(&nt->lock);return st;
}
/* Name lookup for locally created devices only; names are counted ANSI.
 * No arbitrary guest object pointers become references. */
XrNtStatus xr_nt_reference_name(XrNt *nt,XrMemory *m,const uint32_t *a){
    uint64_t len,cap,buf;char name[128];
    if(!nt||!m||!a[0]||!a[4]||a[4]>XR_KERNEL_DATA_BASE-4||!xr_ram_span(m,a[4],4)||
       !xr_guest_load(m,a[0],2,&len)||!xr_guest_load(m,a[0]+2,2,&cap)||!xr_guest_load(m,a[0]+4,4,&buf)||
       !len||len>cap||len>=sizeof name||!buf||!xr_ram_span(m,(uint32_t)buf,(size_t)len)||
       !xr_memory_ram_read(m,(uint32_t)buf,name,(size_t)len)||memchr(name,0,(size_t)len))return XR_NT_INVALID_PARAMETER;
    name[len]=0;
    if((a[1]&~0x40u)||a[3])return XR_NT_NOT_SUPPORTED;
    OSLockMutex(&nt->lock);XrNtStatus st=XR_NT_NAME_NOT_FOUND;uint32_t result=0;
    for(unsigned i=0;i<32;i++){
        Device *d=&nt->devices[i];if(!d->address||d->memory!=m||!d->name[0])continue;
        if((a[1]&0x40u)?strcasecmp(d->name,name):strcmp(d->name,name))continue;
        if(a[2])st=XR_NT_OBJECT_TYPE_MISMATCH;
        else if(d->refs>=UINT_MAX-1)st=XR_NT_NO_MEMORY;
        else if(a[4]>=d->address&&a[4]<d->address+d->size)st=XR_NT_INVALID_PARAMETER;
        else{++d->refs;result=d->address;xr_guest_store(m,result+4,4,d->refs+1);st=XR_NT_OK;}
        break;
    }
    xr_guest_store(m,a[4],4,result);OSUnlockMutex(&nt->lock);return st;
}
static Interrupt *interrupt_find(XrNt *nt,uint32_t address){
    for(unsigned i=0;i<32;i++)if(nt->interrupts[i].address==address)return &nt->interrupts[i];
    return NULL;
}
XrNtStatus xr_nt_interrupt_init(XrNt *nt,XrMemory *m,const uint32_t *a){
    if(!nt||!m||!a[0]||(a[0]&3)||a[0]>XR_KERNEL_DATA_BASE-44||!xr_ram_span(m,a[0],44)||
        !a[1]||!xr_ram_span(m,a[1],1)||a[3]>=32||(uint8_t)a[4]<1||(uint8_t)a[4]>31||a[5]>1||(uint8_t)a[6]>1)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->interrupt_lock);Interrupt *i=interrupt_find(nt,a[0]);XrNtStatus st=XR_NT_NO_MEMORY;
    if(i&&i->connected)st=XR_NT_ACCESS_DENIED;
    else{
        if(!i)for(unsigned j=0;j<32;j++)if(!nt->interrupts[j].address){i=&nt->interrupts[j];break;}
        if(i){*i=(Interrupt){.address=a[0],.routine=a[1],.context=a[2],.vector=a[3],.irql=(uint8_t)a[4],.share=(uint8_t)a[6]!=0};
            memset(xr_ram_span(m,a[0],44),0,44);
            xr_guest_store(m,a[0],4,a[1]);xr_guest_store(m,a[0]+4,4,a[2]);xr_guest_store(m,a[0]+8,4,a[3]);st=XR_NT_OK;}
    }
    OSUnlockMutex(&nt->interrupt_lock);if(!st)xr_telemetry_note("telemetry=interrupt_init vector=%u irql=%u routine=%08x context=%08x object=%08x",a[3],(uint8_t)a[4],a[1],a[2],a[0]);return st;
}
bool xr_nt_interrupt_connect(XrNt *nt,XrMemory *m,uint32_t address,bool connect){
    if(!nt||!m||!address||!xr_ram_span(m,address,44))return false;
    OSLockMutex(&nt->interrupt_lock);Interrupt *i=interrupt_find(nt,address);bool ok=i&&i->connected!=connect;
    if(ok&&connect)for(unsigned j=0;j<32;j++){Interrupt *other=&nt->interrupts[j];if(other!=i&&other->connected&&other->vector==i->vector&&(!i->share||!other->share)){ok=false;break;}}
    if(ok)i->connected=connect;
    OSUnlockMutex(&nt->interrupt_lock);return ok;
}
bool xr_nt_interrupt_enter(XrNt *nt,XrMemory *m,uint32_t address,uint32_t *irql){
    if(!nt||!m||!address||!irql||!xr_ram_span(m,address,44))return false;
    OSLockMutex(&nt->interrupt_lock);Interrupt *i=interrupt_find(nt,address);
    if(!i||!i->connected){OSUnlockMutex(&nt->interrupt_lock);return false;}
    *irql=i->irql;return true;
}
bool xr_nt_interrupt_next(XrNt *nt,unsigned vector,unsigned *cursor,XrInterruptCall *call){
    if(!nt||!cursor||!call||vector>=32)return false;
    /* A cooperative pump may run on a guest holding other resources.
     * Never make that worker wait for KeSynchronizeExecution. The device
     * keeps its level asserted until the ISR acknowledges it. A later
     * pump retries delivery and checks the level again under the lock. */
    if(!OSTryLockMutex(&nt->interrupt_lock))return false;
    while(*cursor<32){Interrupt *i=&nt->interrupts[(*cursor)++];
        if(i->connected&&i->vector==vector){*call=(XrInterruptCall){i->address,i->routine,i->context,i->irql};return true;}}
    OSUnlockMutex(&nt->interrupt_lock);return false;
}
void xr_nt_interrupt_leave(XrNt *nt){OSUnlockMutex(&nt->interrupt_lock);}
/* Guest HAL_SHUTDOWN_REGISTRATION: routine, priority, LIST_ENTRY. The
 * shadow owns order and validates addresses; links are a guest circular list. */
XrNtStatus xr_nt_shutdown_register(XrNt *nt,XrMemory *m,uint32_t address,uint32_t routine,int32_t priority,bool enable){
    if(!nt||!m||!address||(address&3)||address>XR_KERNEL_DATA_BASE-16||!xr_ram_span(m,address,16))return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);XrNtStatus st=XR_NT_OK;unsigned n=nt->notification_count,i=0;
    if(nt->notifications_taken||(nt->notification_memory&&nt->notification_memory!=m)){xr_telemetry_note("shutdown_registration=denied snapshot_taken=%u owner_mismatch=%u",(unsigned)nt->notifications_taken,(unsigned)(nt->notification_memory&&nt->notification_memory!=m));st=XR_NT_ACCESS_DENIED;goto done;}
    while(i<n&&nt->notifications[i].address!=address)i++;
    if(enable){
        if(i<n){st=XR_NT_NAME_COLLISION;goto done;}
        if(n==32){st=XR_NT_NO_MEMORY;goto done;}
        for(i=0;i<n;i++)if(priority>nt->notifications[i].priority)break;
        memmove(nt->notifications+i+1,nt->notifications+i,(n-i)*sizeof *nt->notifications);
        nt->notifications[i]=(XrShutdownCall){address,routine,priority};n++;
    }else{
        if(i==n){st=XR_NT_NAME_NOT_FOUND;goto done;}
        memmove(nt->notifications+i,nt->notifications+i+1,(n-i-1)*sizeof *nt->notifications);n--;
        xr_guest_store(m,address+8,4,address+8);xr_guest_store(m,address+12,4,address+8);
    }
    nt->notification_memory=m;nt->notification_count=n;
    for(i=0;i<n;i++){
        uint32_t va=nt->notifications[i].address+8;
        xr_guest_store(m,va,4,nt->notifications[(i+1)%n].address+8);
        xr_guest_store(m,va+4,4,nt->notifications[(i+n-1)%n].address+8);
    }
done:OSUnlockMutex(&nt->lock);return st;
}
unsigned xr_nt_shutdown_take(XrNt *nt,XrShutdownCall out[32]){
    OSLockMutex(&nt->lock);unsigned n=0;
    if(!nt->notifications_taken){nt->notifications_taken=true;n=nt->notification_count;memcpy(out,nt->notifications,n*sizeof *out);}
    OSUnlockMutex(&nt->lock);return n;
}
XrIoState *xr_nt_io(XrNt *nt){return nt?nt->io:NULL;}
bool xr_nt_event_exists(XrNt *nt,uint32_t address){
    OSLockMutex(&nt->lock);Object *o=resolve_locked(nt,address,true);bool ok=o&&o->kind==EVENT;OSUnlockMutex(&nt->lock);return ok;
}
XrNtStatus xr_nt_device_acquire(XrNt *nt,XrMemory *m,uint32_t address,uint32_t *driver,uint32_t *stack){
    if(!nt||!m||!address||!driver||!stack)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&nt->lock);XrNtStatus st=XR_NT_INVALID_HANDLE;
    for(unsigned i=0;i<32;i++){Device *d=&nt->devices[i];if(d->address!=address||d->memory!=m)continue;
        uint64_t slots;
        if(!xr_guest_load(m,address+0x1e,1,&slots)||!slots||slots>8||d->refs>=UINT_MAX-1){st=XR_NT_INVALID_PARAMETER;break;}
        d->refs++;xr_guest_store(m,address+4,4,d->refs+1);*driver=d->driver;*stack=(uint32_t)slots;st=XR_NT_OK;break;
    }
    OSUnlockMutex(&nt->lock);return st;
}
XrNtStatus xr_nt_device_bind_file(XrNt *nt,XrMemory *m,uint32_t address,const char *path,unsigned access){
    if(!nt||!m||!path||!(access&XR_FILE_READ)||(access&~3u))return XR_NT_INVALID_PARAMETER;
    XrHandle h;XrNtStatus st=xr_nt_create_file(nt,path,access,XR_FILE_OPEN,&h);if(st)return st;
    OSLockMutex(&nt->lock);st=XR_NT_INVALID_HANDLE;
    for(unsigned i=0;i<32;i++){Device *d=&nt->devices[i];if(d->address!=address||d->memory!=m)continue;
        if(d->backing||d->driver||(d->type==2&&(access&XR_FILE_WRITE)))st=XR_NT_ACCESS_DENIED;
        else{d->backing=h;st=XR_NT_OK;}break;
    }
    OSUnlockMutex(&nt->lock);if(st)xr_nt_close(nt,h);return st;
}
XrNtStatus xr_nt_device_io(XrNt *nt,XrMemory *m,uint32_t address,uint32_t major,uint32_t buffer,uint32_t length,int64_t offset,uint32_t control,uint32_t *done){
    *done=0;XrHandle handle=0;OSLockMutex(&nt->lock);
    for(unsigned i=0;i<32;i++){Device *d=&nt->devices[i];if(d->address==address&&d->memory==m){handle=d->backing;break;}}
    OSUnlockMutex(&nt->lock);
    if(!handle)return XR_IO_INVALID_REQUEST;
    if(major==6)return xr_nt_flush_file(nt,handle);
    if(major==10||major==11){
        if(control!=0x002d4800u&&control!=0x00024800u)return XR_IO_INVALID_REQUEST;
        XrFileInfo info;XrNtStatus st=xr_nt_file_info(nt,handle,&info);if(st)return st;
        if(length){if(length<4||!buffer||!xr_ram_span(m,buffer,4))return XR_NT_BUFFER_TOO_SMALL;
            xr_guest_store(m,buffer,4,1);*done=4;}return XR_NT_OK;
    }
    if(major!=2&&major!=3)return XR_IO_INVALID_REQUEST;
    if(offset<0||length>16u*1024u*1024u||(length&&(!buffer||!xr_ram_span(m,buffer,length))))return XR_NT_INVALID_PARAMETER;
    size_t n=0;void *data=length?xr_ram_span(m,buffer,length):NULL;
    XrNtStatus st=major==2?xr_nt_read_file(nt,handle,data,length,&offset,&n):xr_nt_write_file(nt,handle,data,length,&offset,&n);
    *done=(uint32_t)n;return st;
}