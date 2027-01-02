#include "xr_telemetry.h"
#include "xr_boot.h"
#include "xr_lan.h"
#include <unistd.h>
#include <errno.h>
#include <coreinit/debug.h>
#include "xr_profile.h"
#include "xr_hot.h"
#include <strings.h>
#include <coreinit/time.h>
#include "xr_recomp_diagnostics.h"
#include <inttypes.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <string.h>

enum { ICALL,KBEGIN,KEND,VBEGIN,VEND,UNIMPL,NV_OK,NV_FAIL,WALK_FAIL,WALK_OBJECT_FAIL,DOORBELL,WBC,SPIN,CS_LEAVE,FILE_INFO,KINDS,LIMIT=20 };
typedef struct { unsigned count;uint64_t values[LIMIT]; } Seen;
typedef struct {
    FILE *log;uint64_t start,last_beat,last_sync;
    bool sd_log,first_create;
    uint32_t put,get,words,blocked;
    bool submitted;
    uint64_t kernel_calls,kernel_returns,vfs_calls,vfs_returns,unimpl,nv_ok,nv_fail,pb_ok,pb_fail;
    uint32_t kernel_last,kernel_return,eax,unimpl_last,first_rejected,first_unknown,first_sub,first_data,walk_result;
    bool dispatched,has_rejected,has_unknown;
    char vfs_path[1024],vfs_return_path[1024];uint32_t vfs_status;
    Seen seen[KINDS];unsigned kernel_error_lines,trace_remaining;bool trace_started;uint64_t cs_leave_guarded;
    uint64_t vfs_seen[2][256];unsigned vfs_seen_count[2];
} Telemetry;
static Telemetry s;
static atomic_bool nv_quiet;
static _Atomic uint32_t nv_pending;
/* No timer or lock per guest instruction. Split a DMA walk at each flip,
 * including multiple flips within one walk. Keep the first partial frame
 * out of the averages. */
static struct {uint64_t flip,start,busy,state,vertex,batch,interp;} producer;
static XrFrameProfile interval;
static uint64_t audio_ticks;

void xr_profile_dma_begin(void){
    if(xr_telemetry_active()){producer.start=OSGetSystemTime();}
}
void xr_profile_dma_end(void){
    if(!producer.start)return;
#if XR_PROFILE_TOP10
    uint32_t *counter=xr_hot_thread_counter();
    if(counter)*counter+=xr_hot_clock()-(uint32_t)producer.start;
#endif
    producer.busy+=OSGetSystemTime()-producer.start;
    producer.start=0;
}
void xr_profile_method(unsigned vertex,uint64_t ticks){
    if(!producer.start)return;
    if(vertex)producer.vertex+=ticks;
    else producer.state+=ticks;
}
void xr_profile_batch(uint64_t total,uint64_t interp){
    if(!producer.start)return;
    producer.batch+=total;
    producer.interp+=interp;
}
void xr_profile_flip(uint64_t *guest,uint64_t *dma,uint64_t phases[9]){
    if(!producer.start)return;
    uint64_t now=OSGetSystemTime();
    uint64_t elapsed=now-producer.flip;
    uint64_t busy=producer.busy+(now-producer.start);
    if(producer.flip && busy<=elapsed){
        *guest=elapsed-busy;
        *dma=busy;
    }
    phases[0]=producer.state;
    phases[1]=producer.vertex;
    phases[3]=producer.batch;
    phases[4]=producer.interp;
    producer.batch=producer.interp=0;
    producer.state=producer.vertex=0;
    producer.start=producer.flip=now;
    producer.busy=0;
}
void xr_profile_audio(uint64_t ticks){audio_ticks+=ticks;}
void xr_profile_present(uint64_t guest,uint64_t dma,uint64_t decode,
                        uint64_t submit,uint64_t bind,const uint64_t phases[17]){
    uint64_t audio=audio_ticks;
    audio_ticks=0;
    if(!guest&&!dma)return;
    if(decode>dma||bind>submit)return;
    interval.frames++;
    interval.guest+=guest;
    /* END includes synchronous HAL vertex packing and texture snapshots.
     * Charge those snapshots only once. Parsing includes DMA dispatch. */
    uint64_t rest=dma-decode;
    interval.nv2a+=rest;
    uint64_t wait=phases[2]<rest?phases[2]:rest;
    rest-=wait;
    uint64_t vertex=phases[1]>decode?phases[1]-decode:0;
    if(vertex>rest)vertex=rest;
    rest-=vertex;
    uint64_t state=phases[0]<rest?phases[0]:rest;
    interval.state+=state;
    interval.wait+=wait;
    interval.vertex+=vertex;
    uint64_t batch=phases[3]<vertex?phases[3]:vertex;
    uint64_t interp=phases[4]<batch?phases[4]:batch;
    interval.interp+=interp;
    interval.unpack+=batch-interp;
    interval.submit+=vertex-batch;
    interval.parse+=rest-state;
    interval.tex+=decode+bind;
    interval.decode+=decode;
    interval.bind+=bind;
    interval.snapshot+=phases[9];
    interval.cube+=phases[10];
    interval.flush+=phases[11];
    /* Upload timing includes the CPU -> GX2 publication. */
    uint64_t upload=phases[12]>phases[11]?phases[12]-phases[11]:0;
    interval.upload+=upload;
    uint64_t classified=phases[9]+phases[10]+phases[11]+upload;
    if(bind>classified)interval.lookup+=bind-classified;
    interval.gx2+=submit-bind;
    interval.pack+=phases[5];
    interval.target+=phases[6];
    interval.draw+=phases[7];
    interval.fence+=phases[8];
    uint64_t measured=phases[5]+phases[6]+phases[7]+phases[8];
    if(measured<submit-bind)interval.other+=submit-bind-measured;
    if(phases[13]>measured+bind)interval.tv_misc+=phases[13]-measured-bind;
    interval.drc+=phases[14];
    interval.scan+=phases[15];
    interval.finish+=phases[16];
    interval.apu+=audio;
}
static uint64_t average_us(uint64_t ticks,unsigned frames){
    return frames?OSTicksToMicroseconds(ticks)/frames:0;
}
/* Movie conversion runs on the guest CPU, texture upload on the presenter.
 * Track recent destination addresses across flips, including Xbox RAM aliases.
 * Consume tags on upload so reusing the same memory later is not charged. */
static atomic_uint video_dest[4],video_cursor,video_decode,video_convert,video_upload;
static unsigned video_tag(uint32_t addr){return (addr&0x03ffffffu)+1;}
void xr_profile_video_decode(uint64_t ticks){
    atomic_fetch_add(&video_decode,(unsigned)ticks);
}
void xr_profile_video_convert(uint32_t dst,uint64_t ticks){
    atomic_fetch_add(&video_convert,(unsigned)ticks);
    atomic_store(&video_dest[atomic_fetch_add(&video_cursor,1)&3],video_tag(dst));
}
void xr_profile_video_upload(uint32_t offset,uint64_t ticks){
    for(unsigned i=0;i<4;i++){
        unsigned tag=video_tag(offset);
        if(atomic_load(&video_dest[i])==tag&&atomic_compare_exchange_strong(&video_dest[i],&tag,0)){
            atomic_fetch_add(&video_upload,(unsigned)ticks);
            return;
        }
    }
}
XrFrameProfile xr_profile_interval(void){
    const XrFrameProfile t=interval;
    interval=(XrFrameProfile){0};
    return (XrFrameProfile){
        .xmv_ff=average_us(atomic_exchange(&video_decode,0),t.frames),
        .xmv_yuv=average_us(atomic_exchange(&video_convert,0),t.frames),
        .xmv_upload=average_us(atomic_exchange(&video_upload,0),t.frames),
        .tv_misc=average_us(t.tv_misc,t.frames),.drc=average_us(t.drc,t.frames),
        .scan=average_us(t.scan,t.frames),.finish=average_us(t.finish,t.frames),
        .guest=average_us(t.guest,t.frames),.nv2a=average_us(t.nv2a,t.frames),
        .tex=average_us(t.tex,t.frames),.gx2=average_us(t.gx2,t.frames),
        .apu=average_us(t.apu,t.frames),.frames=t.frames,
        .interp=average_us(t.interp,t.frames),.unpack=average_us(t.unpack,t.frames),
        .submit=average_us(t.submit,t.frames),
        .pack=average_us(t.pack,t.frames),.target=average_us(t.target,t.frames),
        .draw=average_us(t.draw,t.frames),.fence=average_us(t.fence,t.frames),
        .other=average_us(t.other,t.frames),.parse=average_us(t.parse,t.frames),.vertex=average_us(t.vertex,t.frames),
        .state=average_us(t.state,t.frames),.wait=average_us(t.wait,t.frames),
        .lookup=average_us(t.lookup,t.frames),.snapshot=average_us(t.snapshot,t.frames),
        .cube=average_us(t.cube,t.frames),.flush=average_us(t.flush,t.frames),
        .upload=average_us(t.upload,t.frames),
        .decode=average_us(t.decode,t.frames),.bind=average_us(t.bind,t.frames)};
}
static OSMutex lock;
static _Atomic(XrHotSite *) hot_head;
static char hot_scene[64]="startup";
void xr_hot_finish(XrHotCall *call,uint32_t now){
    XrHotSite *site=call->site;
    /* Modulo arithmetic also handles timebase wrap. No pointers to
     * parent frames survive a guest nonlocal unwind. */
    uint32_t total=now-call->start,children=*call->accounted-call->prior;
    uint32_t self=total>=children?total-children:0;
    *call->accounted+=self;
    if(!__atomic_load_n(&site->linked,__ATOMIC_RELAXED)&&
       !__atomic_exchange_n(&site->linked,1,__ATOMIC_RELAXED)){
        XrHotSite *head=atomic_load(&hot_head);
        do{site->next=head;}while(!atomic_compare_exchange_weak(&hot_head,&head,site));
    }
    __atomic_fetch_add(&site->ticks,self,__ATOMIC_RELAXED);
    __atomic_fetch_add(&site->calls,1,__ATOMIC_RELAXED);
}
void xr_hot_report(char *text,size_t capacity){
    struct Hot {const char *name;uint32_t calls,ticks;} top[10]={0};
    if(!capacity)return;
    for(XrHotSite *p=atomic_load(&hot_head);p;p=p->next){
        uint32_t calls=__atomic_exchange_n(&p->calls,0,__ATOMIC_RELAXED);
        uint32_t ticks=__atomic_exchange_n(&p->ticks,0,__ATOMIC_RELAXED);
        if(!calls||strncmp(p->name,"sub_",4)||ticks<=top[9].ticks)continue;
        unsigned j=9;
        while(j&&ticks>top[j-1].ticks){top[j]=top[j-1];--j;}
        top[j]=(struct Hot){p->name,calls,ticks};
    }
    char scene[64]="startup";
    if(xr_telemetry_active()){
        OSLockMutex(&lock);memcpy(scene,hot_scene,sizeof scene);OSUnlockMutex(&lock);
    }
    int n=snprintf(text,capacity,"hot_scene=%s top10=",scene);
    for(unsigned i=0;i<10&&top[i].name&&n>=0&&(size_t)n<capacity;i++){
        int m=snprintf(text+n,capacity-n,"%s%s:%u:%llu",i?",":"",top[i].name,top[i].calls,
            (unsigned long long)OSTicksToMicroseconds((uint64_t)top[i].ticks));
        if(m<0)break;
        n+=m;
    }
}
static void hot_path(const char *path){
    const char *file=path;
    for(const char *p=path;*p;p++)if(*p=='\\'||*p=='/')file=p+1;
    const char *ext=strrchr(file,'.');
    if(!ext||(strcasecmp(ext,".xmv")&&strcasecmp(ext,".rws")&&strcasecmp(ext,".bgv")))return;
    unsigned i=0;
    for(;file[i]&&i+1<sizeof hot_scene;i++)
        hot_scene[i]=file[i]>' '&&file[i]<127&&file[i]!='='?file[i]:'_';
    hot_scene[i]=0;
}

static atomic_bool enabled,full_trace,icall_quiet;
static _Atomic uint32_t last_guest_va;
static _Atomic uint32_t logged_wbc;
static atomic_bool have_wbc;
enum { THREAD_TRACE_SLOTS=64 };
static struct __attribute__((aligned(32))) { _Atomic uint32_t thread,va,esp,calls; } thread_trace[THREAD_TRACE_SLOTS];
enum { PROFILE_SLOTS=64 };
static struct { _Atomic uint32_t va,calls;uint32_t samples;uint64_t ns; } profile[PROFILE_SLOTS];
XrProfileScope xr_profile_enter(uint32_t va){
    XrProfileScope scope={0};if(!va||!xr_telemetry_active())return scope;
    for(unsigned i=0;i<PROFILE_SLOTS;i++){
        unsigned slot=((va>>2)+i)&(PROFILE_SLOTS-1);
        uint32_t key=atomic_load_explicit(&profile[slot].va,memory_order_relaxed);
        if(!key&&!atomic_compare_exchange_strong(&profile[slot].va,&key,va)&&key!=va)continue;
        if(key&&key!=va)continue;
        uint32_t calls=atomic_fetch_add_explicit(&profile[slot].calls,1,memory_order_relaxed);
        if(calls<4||!(calls&63)){scope.slot=slot;scope.sampled=1;scope.start=xr_monotonic_ns();}
        return scope;
    }return scope;
}
void xr_profile_leave(XrProfileScope *scope){
    if(!scope->sampled||!xr_telemetry_active())return;
    uint64_t elapsed=xr_monotonic_ns()-scope->start;
    OSLockMutex(&lock);profile[scope->slot].samples++;profile[scope->slot].ns+=elapsed;OSUnlockMutex(&lock);
}
bool xr_telemetry_active(void){return atomic_load_explicit(&enabled,memory_order_acquire);}
/* A zero-length SD file must be diagnosable even if telemetry setup
 * fails. The initial WHB swap can precede the first guest command. Stop
 * logging allocations there, but keep checkpoints through presentation. */
static atomic_bool boot_active,boot_allocations;
bool xr_boot_sd_log(void){return xr_telemetry_active()&&s.sd_log;}
static void sync_log(FILE *log){
    xr_lan_io("flush");
    if(fflush(log)){
        xr_lan_io("idle");
        OSReport("xr: log flush failed errno=%d\n",errno);
        return;
    }
    int fd=fileno(log);
    if(fd<0){xr_lan_io("idle");return;}
    xr_lan_io("fsync");
    int result;
    do{result=fsync(fd);}while(result<0&&errno==EINTR);
    xr_lan_io("idle");
    /* A failing SD stream cannot reliably report its own error. */
    if(result<0)OSReport("xr: log sync failed errno=%d\n",errno);
}
bool xr_boot_log_start(FILE *log){
    if(!log)return false;
    int unbuffered=setvbuf(log,NULL,_IONBF,0)==0;
    if(fputs("telemetry=boot stage=main.enter\n",log)==EOF)return false;
    sync_log(log);
    if(ferror(log))return false;
    fprintf(log,"telemetry=boot stage=log.open unbuffered=%u\n",(unsigned)unbuffered);
    sync_log(log);
    if(ferror(log))return false;
    atomic_store(&boot_allocations,true);
    atomic_store(&boot_active,true);
    return true;
}
void xr_boot_checkpoint(void){
    if(atomic_load(&boot_active))xr_telemetry_checkpoint();
}
void xr_telemetry_checkpoint(void){
    if(!xr_telemetry_active())return;
    OSLockMutex(&lock);
    if(s.log)sync_log(s.log);
    OSUnlockMutex(&lock);
}
void xr_boot_event(const char *tag,const void *address,size_t bytes){
    if(!atomic_load_explicit(&boot_active,memory_order_relaxed)||!xr_telemetry_active())return;
    if(bytes){
        if(!atomic_load_explicit(&boot_allocations,memory_order_relaxed))return;
        /* Format locally so an unbuffered SD stream receives one write
         * per allocation, including the many small ICALL slot tables. */
        char line[176];
        int len=snprintf(line,sizeof line,"telemetry=boot_alloc name=%.64s bytes=%u addr=%p ok=%u\n",
                         tag,(unsigned)bytes,address,(unsigned)(address!=NULL));
        if(len>0&&(size_t)len<sizeof line){
            OSLockMutex(&lock);
            if(s.log){
                fwrite(line,1,(size_t)len,s.log);
                if(address)fflush(s.log);else sync_log(s.log);
            }
            OSUnlockMutex(&lock);
        }
    }else{
        xr_telemetry_note("telemetry=boot stage=%s",tag);
        xr_boot_checkpoint();
        if(!strcmp(tag,"GX2SwapScanBuffers.ready"))atomic_store(&boot_allocations,false);
        if(!strcmp(tag,"guest_frame.presented"))atomic_store(&boot_active,false);
    }
}
bool xr_telemetry_begin(FILE *log){
    if(!log||xr_telemetry_active())return false;
    atomic_store(&nv_quiet,false);atomic_store(&nv_pending,0);
    memset(&producer,0,sizeof producer);interval=(XrFrameProfile){0};audio_ticks=0;
    atomic_store(&have_wbc,false);
    memset(&s,0,sizeof s);for(unsigned i=0;i<PROFILE_SLOTS;i++){atomic_store(&profile[i].va,0);atomic_store(&profile[i].calls,0);profile[i].samples=0;profile[i].ns=0;}for(unsigned i=0;i<THREAD_TRACE_SLOTS;i++){atomic_store(&thread_trace[i].thread,0);atomic_store(&thread_trace[i].va,0);atomic_store(&thread_trace[i].esp,0);atomic_store(&thread_trace[i].calls,0);}atomic_store_explicit(&full_trace,false,memory_order_relaxed);atomic_store_explicit(&icall_quiet,false,memory_order_relaxed);atomic_store_explicit(&last_guest_va,0,memory_order_relaxed);OSInitMutex(&lock);s.log=log;s.start=xr_monotonic_ns();s.last_beat=s.start;
    s.last_sync=s.start;s.sd_log=atomic_load(&boot_active);
    atomic_store_explicit(&enabled,true,memory_order_release);return true;
}
void xr_telemetry_lan(const char *path){xr_lan_start(path,&last_guest_va);}
void xr_telemetry_end(void){
    xr_lan_stop();
    if(!xr_telemetry_active())return;
    atomic_store(&boot_active,false);
    atomic_store(&boot_allocations,false);
    OSLockMutex(&lock);sync_log(s.log);s.log=NULL;
    atomic_store_explicit(&enabled,false,memory_order_release);OSUnlockMutex(&lock);
}
/* Serialized by lock. Assemble a whole line before touching an
 * unbuffered FILE. Keep the scratch space off guest worker stacks. */
static char record[10240],escaped[2][4096];
static void vline(const char *fmt,va_list args){
    va_list copy;
    va_copy(copy,args);
    xr_lan_io("format");
    int n=vsnprintf(record,sizeof record,fmt,copy);
    va_end(copy);
    if(n>=0&&(size_t)n<sizeof record){
        record[n]='\n';
        xr_lan_record(record,(size_t)n+1);
        xr_lan_io("write");
        fwrite(record,1,(size_t)n+1,s.log);
    }else{
        vfprintf(s.log,fmt,args);
        fputc('\n',s.log);
    }
    xr_lan_io("flush");
    fflush(s.log);
    xr_lan_io("idle");
}
static void line(const char *fmt,...){
    va_list args;va_start(args,fmt);vline(fmt,args);va_end(args);
}
void xr_telemetry_note(const char *fmt,...){
    if(!xr_telemetry_active())return;
    OSLockMutex(&lock);
    va_list args;va_start(args,fmt);vline(fmt,args);va_end(args);
    OSUnlockMutex(&lock);
}
void xr_telemetry_mem_fault(XrMemory *m,uint32_t va,size_t size,bool write,uint32_t guest_va,uint32_t esp,uint32_t kthread,uint32_t stack_base,uint32_t stack_end,const char *kind){
    if(!xr_telemetry_active())return;
    uint8_t bytes[4];uint32_t ret=0;
    bool valid=esp>=stack_base&&esp<stack_end&&stack_end-esp>=4&&xr_memory_ram_read(m,esp,bytes,sizeof bytes);
    if(valid)for(unsigned i=0;i<4;i++)ret|=(uint32_t)bytes[i]<<(8*i);
    xr_telemetry_note("telemetry=mem_fault va=%08x size=%u write=%u guest_last_va=%08x esp=%08x kthread=%08x kind=%s top_ret=%08x top_ret_valid=%u",
        va,(unsigned)size,(unsigned)write,guest_va,esp,kthread,kind,ret,(unsigned)valid);
}
static bool first(unsigned kind,uint64_t key){
    Seen *p=&s.seen[kind];if(p->count>=LIMIT)return false;
    for(unsigned i=0;i<p->count;i++)if(p->values[i]==key)return false;
    p->values[p->count++]=key;return true;
}
/* Guest paths/text are not log syntax or format strings. Escape controls,
 * quotes and backslash, and retain bounded original ANSI bytes. */
static const char *quote(char out[4096],const char *text){
    static const char hex[]="0123456789abcdef";
    char *p=out;
    *p++='"';
    for(unsigned i=0;text&&text[i]&&i<1023;i++){
        unsigned c=(unsigned char)text[i];
        if(c=='"'||c=='\\'){*p++='\\';*p++=(char)c;}
        else if(c<32||c>=127){*p++='\\';*p++='x';*p++=hex[c>>4];*p++=hex[c&15];}
        else *p++=(char)c;
    }
    *p++='"';*p=0;
    return out;
}
static uint64_t path_key(unsigned ordinal,const char *path){
    uint64_t h=UINT64_C(14695981039346656037)^ordinal;
    for(unsigned i=0;path&&path[i]&&i<1023;i++){h^=(unsigned char)path[i];h*=UINT64_C(1099511628211);}
    return h;
}
bool xr_telemetry_full_trace(void){
    return xr_telemetry_active()&&atomic_load_explicit(&full_trace,memory_order_acquire);
}
void xr_telemetry_partition0_opened(void){
    if(!xr_telemetry_active())return;
    OSLockMutex(&lock);
    if(!s.trace_started){
        s.trace_started=true;
        /* The unbuffered default SD log must not issue thousands of
         * synchronous writes on the first disk read. Standalone diagnostic
         * sessions still have the original detailed trace budget. */
        if(s.sd_log){
            line("telemetry=trace_mode reason=partition0 mode=bounded");
            sync_log(s.log);
            OSUnlockMutex(&lock);
            return;
        }
        s.trace_remaining=8192;
        atomic_store_explicit(&icall_quiet,false,memory_order_release);
        memset(s.seen,0,DOORBELL*sizeof s.seen[0]);s.kernel_error_lines=0;
        atomic_store_explicit(&full_trace,true,memory_order_release);
        line("telemetry=trace_mode reason=partition0 mode=all_icall_kernel");
    }
    OSUnlockMutex(&lock);
}
void xr_telemetry_icall(uint32_t a,uint32_t esp,uint32_t kthread,uint32_t host_sp){
    if(!xr_telemetry_active()||atomic_load_explicit(&icall_quiet,memory_order_acquire))return;
    OSLockMutex(&lock);if(xr_telemetry_full_trace()||first(ICALL,a))
        line("telemetry=icall target=%08" PRIx32 " esp=%08" PRIx32 " kthread=%08" PRIx32 " host_sp=%08" PRIx32,a,esp,kthread,host_sp);
    if(s.trace_remaining&&!--s.trace_remaining){
        atomic_store_explicit(&full_trace,false,memory_order_release);
        s.kernel_error_lines=0;line("telemetry=trace_mode reason=trace_budget mode=bounded");
    }
    if(!s.trace_remaining&&s.seen[ICALL].count>=LIMIT)atomic_store_explicit(&icall_quiet,true,memory_order_release);
    OSUnlockMutex(&lock);
}
void xr_telemetry_guest_target(uint32_t va){
    if(xr_telemetry_active())atomic_store_explicit(&last_guest_va,va,memory_order_relaxed);
}
/* Owner-side sampling. A target is a dispatch breadcrumb, not a PC or
 * an inclusive duration. Do not count a sleeping thread repeatedly. */
uint32_t xr_sample_thread_target(void){
    static uint32_t previous[THREAD_TRACE_SLOTS];
    unsigned best=0;
    uint32_t target=0;
    for(unsigned slot=0;slot<THREAD_TRACE_SLOTS;slot++){
        uint32_t n=atomic_load_explicit(&thread_trace[slot].calls,memory_order_acquire);
        unsigned delta=n-previous[slot];
        previous[slot]=n;
        if(delta<=best||!n)continue;
        best=delta;
        target=atomic_load_explicit(&thread_trace[slot].va,memory_order_relaxed);
    }
    return target;
}
void xr_telemetry_thread_target(uint32_t thread,uint32_t va,uint32_t esp){
    xr_telemetry_thread_batch(thread,va,esp,1);
}
void xr_telemetry_thread_batch(uint32_t thread,uint32_t va,uint32_t esp,uint32_t count){
    if(!count||!xr_telemetry_active())return;
    atomic_store_explicit(&last_guest_va,va,memory_order_relaxed);
    if(!thread)return;
    for(unsigned i=0;i<THREAD_TRACE_SLOTS;i++){
        unsigned slot=(((thread>>4)^(thread>>12))+i)&(THREAD_TRACE_SLOTS-1);
        uint32_t key=atomic_load_explicit(&thread_trace[slot].thread,memory_order_relaxed);
        if(key==0&&!atomic_compare_exchange_strong(&thread_trace[slot].thread,&key,thread)&&key!=thread)continue;
        if(key!=0&&key!=thread)continue;
        atomic_store_explicit(&thread_trace[slot].va,va,memory_order_relaxed);
        atomic_store_explicit(&thread_trace[slot].esp,esp,memory_order_relaxed);
        /* One attached worker owns this kthread until detach. The
         * heartbeat is read-only. Publish the count after VA and ESP. */
        uint32_t calls=atomic_load_explicit(&thread_trace[slot].calls,memory_order_relaxed);
        atomic_store_explicit(&thread_trace[slot].calls,calls+count,memory_order_release);
        return;
    }
}
void xr_telemetry_kernel_begin(unsigned o){
    if(!xr_telemetry_active())return;
    OSLockMutex(&lock);s.kernel_calls++;s.kernel_last=o;
    if(xr_telemetry_full_trace()||first(KBEGIN,o))line("telemetry=kernel_enter ordinal=%u",o);
    OSUnlockMutex(&lock);
}
void xr_telemetry_kernel_end(unsigned o,bool dispatched,uint32_t eax){
    if(!xr_telemetry_active())return;
    OSLockMutex(&lock);s.kernel_returns++;s.kernel_return=o;s.dispatched=dispatched;s.eax=eax;
    /* Ke event operations return the prior LONG state. The runtime
     * preserves diagnostic NTSTATUS on invalid arguments. */
    bool event_state=(o==123||o==138||o==145)&&dispatched&&eax<=1;
    bool child=s.sd_log&&o==255&&!s.first_create;
    if(xr_telemetry_full_trace()||first(KEND,((uint64_t)o<<3)|((unsigned)dispatched<<2)|((unsigned)event_state<<1)|(event_state&&eax==1))||child)
        line("telemetry=kernel_return ordinal=%u dispatched=%u eax=%08" PRIx32 "%s",o,(unsigned)dispatched,eax,event_state?" return_kind=long":"");
    if(child){s.first_create=true;sync_log(s.log);}
    OSUnlockMutex(&lock);
}
void xr_telemetry_kernel_error(unsigned o,bool dispatched,uint32_t eax,const XrKernelArgs *a){
    if(!xr_telemetry_active()||!a)return;
    OSLockMutex(&lock);
    if(xr_telemetry_full_trace()||s.kernel_error_lines<LIMIT){
        s.kernel_error_lines++;
        line("telemetry=kernel_error ordinal=%u dispatched=%u eax=%08" PRIx32 " esp=%08" PRIx32 " ecx=%08" PRIx32 " edx=%08" PRIx32
             " arg_valid=%02x arg0=%08" PRIx32 " arg1=%08" PRIx32 " arg2=%08" PRIx32 " arg3=%08" PRIx32 " arg4=%08" PRIx32
             " arg5=%08" PRIx32 " arg6=%08" PRIx32 " arg7=%08" PRIx32 " arg8=%08" PRIx32 " vm_valid=%x vm_base=%08" PRIx32 " vm_size=%08" PRIx32 " result_kind=%s",
             o,(unsigned)dispatched,eax,a->esp,a->ecx,a->edx,a->valid,a->args[0],a->args[1],a->args[2],a->args[3],a->args[4],a->args[5],a->args[6],a->args[7],a->args[8],a->vm_valid,a->vm_base,a->vm_size,!dispatched?"dispatch_failure":eax?"status":"null_pointer");
    }
    OSUnlockMutex(&lock);
}
void xr_telemetry_critical_leave(uint32_t address,uint32_t status){
    if(!xr_telemetry_active())return;
    OSLockMutex(&lock);s.cs_leave_guarded++;
    if(first(CS_LEAVE,address))line("telemetry=critical_leave_guarded address=%08x status=%08x",address,status);
    OSUnlockMutex(&lock);
}
static bool vfs_first(bool returned,uint64_t key){
    unsigned k=returned?1:0,n=s.vfs_seen_count[k];
    for(unsigned i=0;i<n;i++)if(s.vfs_seen[k][i]==key)return false;
    if(n==256)return false;
    s.vfs_seen[k][s.vfs_seen_count[k]++]=key;return true;
}
void xr_telemetry_vfs(bool returned,unsigned o,const char *path,uint32_t status){
    if(!xr_telemetry_active())return;
    if(!path)path="(unavailable)";
    OSLockMutex(&lock);
    char *dest=returned?s.vfs_return_path:s.vfs_path;snprintf(dest,1024,"%s",path);
    if(returned&&!status)hot_path(path);
    if(returned){s.vfs_returns++;s.vfs_status=status;}else s.vfs_calls++;
    if(vfs_first(returned,path_key(o,path)^((uint64_t)status<<32))){
        const char *quoted=quote(escaped[0],dest);
        if(returned)line("telemetry=vfs_return ordinal=%u path=%s status=%08" PRIx32,o,quoted,status);
        else line("telemetry=vfs_open ordinal=%u path=%s",o,quoted);
    }
    OSUnlockMutex(&lock);
}
void xr_telemetry_unimpl(uint32_t va,const char *text){
    if(!xr_telemetry_active())return;
    OSLockMutex(&lock);s.unimpl++;s.unimpl_last=va;
    if(first(UNIMPL,va)){
        char b[161];snprintf(b,sizeof b,"%.160s",text?text:"(unknown)");
        line("telemetry=unimpl va=%08" PRIx32 " text=%s",va,quote(escaped[0],b));
    }
    OSUnlockMutex(&lock);
}
void xr_telemetry_file_info(unsigned ordinal,uint32_t klass,uint32_t status,uint32_t information,uint64_t first_value,uint64_t second_value){
    if(!xr_telemetry_active())return;
    OSLockMutex(&lock);uint64_t key=((uint64_t)ordinal<<48)|((uint64_t)(klass&0xffffu)<<32)|status;
    if(first(FILE_INFO,key))line("telemetry=file_info ordinal=%u class=%u status=%08x information=%u value0=%llu value1=%llu",ordinal,klass,status,information,(unsigned long long)first_value,(unsigned long long)second_value);
    OSUnlockMutex(&lock);
}
void xr_telemetry_nv_method(uint32_t sub,uint32_t klass,uint32_t method,uint32_t data,bool ok,bool unknown){
    if(!xr_telemetry_active())return;
    if(ok&&atomic_load_explicit(&nv_quiet,memory_order_relaxed)){
        atomic_fetch_add_explicit(&nv_pending,1,memory_order_relaxed);
        return;
    }
    OSLockMutex(&lock);
    bool first_rejected=!ok&&!s.has_rejected;
    if(ok)s.nv_ok++;else{
        s.nv_fail++;
        if(!s.has_rejected){s.has_rejected=true;s.first_rejected=method;s.first_sub=sub;s.first_data=data;}
        if(unknown&&!s.has_unknown){s.has_unknown=true;s.first_unknown=method;line("telemetry=nv2a_first_unsupported sub=%u method=%04" PRIx32 " data=%08" PRIx32 " class=%04" PRIx32,sub,method,data,klass);}
    }
    if(first_rejected||first(ok?NV_OK:NV_FAIL,((uint64_t)klass<<32)|((uint64_t)sub<<16)|method))line("telemetry=nv2a_method accepted=%u sub=%u method=%04" PRIx32 " data=%08" PRIx32 " unknown=%u class=%04" PRIx32,(unsigned)ok,sub,method,data,(unsigned)unknown,klass);
    if(s.seen[NV_OK].count==LIMIT)atomic_store_explicit(&nv_quiet,true,memory_order_relaxed);
    OSUnlockMutex(&lock);
}
/* For callers that already logged the first method of a repeated run. */
void xr_telemetry_nv_repeated(uint32_t accepted){
    if(xr_telemetry_active())atomic_fetch_add_explicit(&nv_pending,accepted,memory_order_relaxed);
}
/* All words share a first-seen key. Log the original first value until
 * the budget is exhausted, then account for a whole stream in one add. */
void xr_telemetry_nv_kelvin_stream(uint32_t sub,uint32_t method,uint32_t first_word,uint32_t count){
    if(!count||!xr_telemetry_active())return;
    if(!atomic_load_explicit(&nv_quiet,memory_order_relaxed)){
        xr_telemetry_nv_method(sub,0x97,method,first_word,true,false);
        count--;
    }
    if(count)atomic_fetch_add_explicit(&nv_pending,count,memory_order_relaxed);
}
/* Preserve first-seen method diagnostics until the per-run budget is
 * exhausted. Then charge all words with one atomic counter operation. */
void xr_telemetry_nv_kelvin_range(uint32_t sub,uint32_t method,const uint32_t *values,uint32_t count){
    if(!xr_telemetry_active())return;
    if(atomic_load_explicit(&nv_quiet,memory_order_relaxed)){
        atomic_fetch_add_explicit(&nv_pending,count,memory_order_relaxed);
        return;
    }
    for(uint32_t i=0;i<count;i++)
        xr_telemetry_nv_method(sub,0x97,method+i*4,values[i],true,false);
}
void xr_telemetry_nv_walk(unsigned result,uint32_t words){
    if(!xr_telemetry_active())return;
    OSLockMutex(&lock);s.walk_result=result;if(result){s.pb_fail++;if(first(WALK_FAIL,result))line("telemetry=nv2a_walk_rejected result=%u words=%u",result,words);}else s.pb_ok++;
    OSUnlockMutex(&lock);
}
void xr_telemetry_nv_walk_object(unsigned result,uint32_t words,uint32_t instance,const uint32_t inst[4],bool valid){
    if(!xr_telemetry_active())return;
    OSLockMutex(&lock);s.walk_result=result;
    if(result){
        s.pb_fail++;
        uint64_t key=((uint64_t)instance<<32)|result;
        for(unsigned i=0;i<4;i++)key=(key^inst[i])*UINT64_C(1099511628211);
        if(first(WALK_OBJECT_FAIL,key))line("telemetry=nv2a_walk_rejected result=%u words=%u mode=object instance=%08" PRIx32
            " inst_w0=%08" PRIx32 " inst_w1=%08" PRIx32 " inst_w2=%08" PRIx32 " inst_w3=%08" PRIx32 " inst_valid=%u",
            result,words,instance,inst[0],inst[1],inst[2],inst[3],(unsigned)valid);
    }else s.pb_ok++;
    OSUnlockMutex(&lock);
}
void xr_telemetry_nv_doorbell(uint32_t put,uint32_t get,uint32_t instance,const char *status,const char *mode,uint32_t words,uint32_t blocked){
    if(!xr_telemetry_active())return;
    OSLockMutex(&lock);
    /* Capture progress even after the first-seen log budget runs out.
     * Never fsync the SD card here: the caller still owns PFIFO. */
    if(s.sd_log){
        s.put=put;s.get=get;s.words=words;s.blocked=blocked;
        s.submitted=!strcmp(status,"submit");
    }
    uint64_t key=((uint64_t)put<<32)|get;key^=path_key(instance,status);
    if(first(DOORBELL,key))line("telemetry=nv2a_doorbell put=%08" PRIx32 " get=%08" PRIx32 " status=%s mode=%s instance=%08" PRIx32 " words=%u blocked=%08" PRIx32,put,get,status,mode,instance,words,blocked);
    OSUnlockMutex(&lock);
}
void xr_boot_scanout(const char *phase,unsigned presented,bool ticked){
    if(!xr_boot_sd_log())return;
    OSLockMutex(&lock);
    line("telemetry=boot_scanout phase=%s presented=%u ticked=%u put=%08x get=%08x pending=%u words=%u blocked=%08x"
         " pb_accepted=%" PRIu64 " pb_rejected=%" PRIu64 " guest_last_va=%08x"
         " elapsed_ms=%" PRIu64 " kernel_calls=%" PRIu64 " kernel_returns=%" PRIu64
         " kernel_last=%u kernel_return=%u vfs_calls=%" PRIu64 " vfs_returns=%" PRIu64,
         phase,presented,(unsigned)ticked,s.put,s.get,(unsigned)s.submitted,s.words,s.blocked,
         s.pb_ok,s.pb_fail,atomic_load_explicit(&last_guest_va,memory_order_relaxed),
         (xr_monotonic_ns()-s.start)/UINT64_C(1000000),s.kernel_calls,s.kernel_returns,
         s.kernel_last,s.kernel_return,s.vfs_calls,s.vfs_returns);
    sync_log(s.log);
    OSUnlockMutex(&lock);
}
void xr_telemetry_nv_pfb_wbc(uint32_t value){
    if(!xr_telemetry_active())return;
    /* Skip duplicate diagnostics only. PFB still handles each flush. */
    if(atomic_load_explicit(&have_wbc,memory_order_acquire)&&
       atomic_load_explicit(&logged_wbc,memory_order_relaxed)==value)return;
    OSLockMutex(&lock);
    if(first(WBC,value))line("telemetry=nv2a_pfb_wbc val=%08" PRIx32,value);
    atomic_store_explicit(&logged_wbc,value,memory_order_relaxed);
    atomic_store_explicit(&have_wbc,true,memory_order_release);
    OSUnlockMutex(&lock);
}
void xr_telemetry_spin_wait(uint32_t va){
    if(!xr_telemetry_active())return;
    OSLockMutex(&lock);if(first(SPIN,va))line("telemetry=spin_wait va=%08" PRIx32,va);OSUnlockMutex(&lock);
}
void xr_telemetry_heartbeat(uint64_t pcm,unsigned frames,unsigned presented,bool done,bool final){
    if(!xr_telemetry_active())return;
    uint64_t now=xr_monotonic_ns();if(!final&&now-s.last_beat<UINT64_C(1000000000))return;
    XrIcallTrace trace;
    xr_lan_frame(presented,"trace_snapshot");
    if(final)xr_recomp_trace_snapshot(&trace);
    else if(!xr_recomp_trace_try_snapshot(&trace))return;
    xr_lan_frame(presented,"heartbeat_lock");
    if(final)OSLockMutex(&lock);
    else if(!OSTryLockMutex(&lock))return;
    xr_lan_frame(presented,"heartbeat_record");
    s.last_beat=now;
    s.nv_ok+=atomic_exchange_explicit(&nv_pending,0,memory_order_relaxed);
    uint32_t last=trace.count?trace.targets[(trace.index-1)&(ICALL_TRACE_SIZE-1)]:0;
    line("telemetry=%s elapsed_ms=%" PRIu64 " guest_done=%u frames=%u presented=%u g_icall_count=%" PRIu64 " icall_last=%08" PRIx32 " guest_last_va=%08" PRIx32
        " kernel_calls=%" PRIu64 " kernel_returns=%" PRIu64 " kernel_last=%u kernel_return_ordinal=%u kernel_dispatched=%u kernel_eax=%08" PRIx32
        " vfs_calls=%" PRIu64 " vfs_returns=%" PRIu64 " vfs_last=%s vfs_return_path=%s"
        " vfs_status=%08" PRIx32 " unimpl_count=%" PRIu64 " unimpl_last=%08" PRIx32
        " nv2a_accepted=%" PRIu64 " nv2a_rejected=%" PRIu64 " nv2a_has_rejected=%u nv2a_first_rejected=%04" PRIx32
        " nv2a_first_sub=%u nv2a_first_data=%08" PRIx32 " nv2a_has_unsupported=%u nv2a_first_unsupported=%04" PRIx32
        " cs_leave_guarded=%" PRIu64 " pb_accepted=%" PRIu64 " pb_rejected=%" PRIu64 " pb_last_result=%u xa2_samples_played=%" PRIu64,
        final?"final":"heartbeat",(now-s.start)/1000000,(unsigned)done,frames,presented,
        trace.count,last,atomic_load_explicit(&last_guest_va,memory_order_relaxed),s.kernel_calls,s.kernel_returns,s.kernel_last,s.kernel_return,(unsigned)s.dispatched,s.eax,s.vfs_calls,s.vfs_returns,
        quote(escaped[0],s.vfs_path),quote(escaped[1],s.vfs_return_path),
        s.vfs_status,s.unimpl,s.unimpl_last,s.nv_ok,s.nv_fail,(unsigned)s.has_rejected,s.first_rejected,s.first_sub,s.first_data,
        (unsigned)s.has_unknown,s.first_unknown,s.cs_leave_guarded,s.pb_ok,s.pb_fail,s.walk_result,pcm);
    for(unsigned i=0;i<THREAD_TRACE_SLOTS;i++){
        uint32_t calls=atomic_load_explicit(&thread_trace[i].calls,memory_order_acquire);
        if(calls)line("telemetry=thread_progress kthread=%08x va=%08x esp=%08x targets=%u",atomic_load(&thread_trace[i].thread),atomic_load(&thread_trace[i].va),atomic_load(&thread_trace[i].esp),calls);
    }
    for(unsigned i=0;i<PROFILE_SLOTS;i++)if(profile[i].samples)
        line("telemetry=profile va=%08x calls=%u samples=%u inclusive_ns=%" PRIu64,atomic_load(&profile[i].va),atomic_load(&profile[i].calls),profile[i].samples,profile[i].ns);
    /* fflush pushes stdio bytes, fsync also asks CafeOS to commit file
     * length. Preserve progress after a reset without syncing each draw. */
    const bool early=presented<4&&now-s.start<UINT64_C(10000000000);
    if(s.sd_log&&(final||early||atomic_load(&boot_active)||now-s.last_sync>=UINT64_C(5000000000))){
        sync_log(s.log);
        s.last_sync=now;
    }
    OSUnlockMutex(&lock);
}
