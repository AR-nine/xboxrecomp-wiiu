#include "xr_imports.h"
#include "xr_nv2a_port.h"
#include "xr_io.h"
#include "xr_telemetry.h"
#include "xr_xbe_loader.h"
#include <string.h>
#include <coreinit/time.h>
#include <coreinit/thread.h>
extern void xr_telemetry_file_info(unsigned,uint32_t,uint32_t,uint32_t,uint64_t,uint64_t);
extern XrNtStatus xr_nt_volume_info_full(XrNt *,XrHandle,XrVolumeInfo *,uint64_t *);
extern XrNtStatus xr_nt_file_set_allocation(XrNt *,XrHandle,uint64_t);
uint32_t xr_recomp_seh(XrImports *r,const uint32_t *a,bool unwind);
uint32_t xr_recomp_fp_state(XrImports *r,uint32_t address,bool save);
uint32_t xr_recomp_shutdown_register(XrImports *r,uint32_t address,uint32_t enable);
uint32_t xr_recomp_irql(XrImports *r,uint32_t level,bool raise);
uint32_t xr_recomp_sync_interrupt(XrImports *r,const uint32_t *a);
uint32_t xr_recomp_bugcheck(XrImports *r,uint32_t code);
uint32_t xr_recomp_dbgprint(XrImports *r,uint32_t stack);
uint32_t xr_recomp_firmware_return(XrImports *r,uint32_t routine);
uint32_t xr_recomp_system_thread_create(XrImports *r,const uint32_t *a);
uint32_t xr_recomp_system_thread_terminate(XrImports *r,uint32_t status);
uint32_t xr_rtl_import(XrImports *r,unsigned ord,const uint32_t *a);
uint32_t xr_crypto_import(XrMemory *m,unsigned ord,const uint32_t *a);
typedef struct {unsigned ordinal,argc;const char *name;} Entry;
static const Entry entries[]={
#define XR_IMPORT(o,n,name) [o]={o,n,#name},
#include "xr_import_ordinals.inc"
#undef XR_IMPORT
};
static inline const Entry *entry_for(unsigned o){
    return o<sizeof entries/sizeof *entries&&entries[o].name?entries+o:NULL;
}
bool xr_import_supported(unsigned ordinal){return entry_for(ordinal)!=NULL;}
unsigned xr_import_ordinal(const char *name){if(!name)return 0;for(unsigned i=0;i<sizeof entries/sizeof *entries;i++)if(entries[i].name&&!strcmp(entries[i].name,name))return entries[i].ordinal;return 0;}
static bool ptr(XrMemory *m,uint32_t a,unsigned n){return a&&xr_ram_span(m,a,n);}
static bool get32(XrMemory *m,uint32_t a,uint32_t *v){uint64_t x;if(!ptr(m,a,4)||!xr_guest_load(m,a,4,&x))return false;*v=(uint32_t)x;return true;}
static void put32(XrMemory *m,uint32_t a,uint32_t v){xr_guest_store(m,a,4,v);}
static XrNtStatus many(XrImports *r,uint32_t count,uint32_t va,uint32_t type,uint32_t mode,uint32_t alert,uint32_t timeout,bool keyed){
    if(mode>1||alert>1||type>1)return XR_NT_INVALID_PARAMETER;
    if(!count||count>XR_NT_MAX_WAIT||!ptr(r->memory,va,count*4))return XR_NT_INVALID_PARAMETER;
    uint32_t ids[XR_NT_MAX_WAIT];for(unsigned i=0;i<count;i++)if(!get32(r->memory,va+4*i,&ids[i]))return XR_NT_INVALID_PARAMETER;
    int64_t t;uint64_t raw;if(timeout){if(!ptr(r->memory,timeout,8)||!xr_guest_load(r->memory,timeout,8,&raw))return XR_NT_INVALID_PARAMETER;memcpy(&t,&raw,8);}
    return keyed?xr_ke_wait_many_guest(r->nt,r->memory,ids,count,type==0,timeout?&t:NULL,mode,alert!=0):
        xr_nt_wait_many_ex(r->nt,ids,count,false,type==0,timeout?&t:NULL,mode,alert!=0);
}
static uint32_t open_error(XrImports *r,uint32_t io,uint32_t status){
    if(ptr(r->memory,io,8)){put32(r->memory,io,status);put32(r->memory,io+4,0);}
    return status;
}
static uint32_t open_file(XrImports *r,uint32_t out,uint32_t desired,uint32_t attrs,uint32_t io,uint32_t share,uint32_t options,uint32_t disposition){
    /* Local synchronous VFS: type/synchronous bits retain their existing
     * validation. Other recognized NT/Xbox bits are compatibility hints,
     * not access grants; no host cache-mode, write-through, EA, network-tree
     * or reparse-point semantics are implemented. The ordinary buffered
     * path is still used (also for unbuffered requests, as in upstream). */
    const uint32_t read_mask=0x80000089u,write_mask=0x40000116u,extra=0x00130000u;
    const uint32_t mode_options=0x71u;
    const uint32_t hint_options=0x2u       /* FILE_WRITE_THROUGH */
                               |0x4u       /* FILE_SEQUENTIAL_ONLY */
                               |0x8u       /* FILE_NO_INTERMEDIATE_BUFFERING */
                               |0x80u      /* FILE_CREATE_TREE_CONNECTION */
                               |0x200u     /* FILE_NO_EA_KNOWLEDGE */
                               |0x800u     /* FILE_RANDOM_ACCESS */
                               |0x4000u    /* Xbox FILE_OPEN_FOR_FREE_SPACE_QUERY */
                               |0x200000u  /* FILE_OPEN_REPARSE_POINT */
                               |0x800000u; /* FILE_OPEN_FOR_BACKUP_INTENT */
    const uint32_t supported_options=mode_options|hint_options;
    unsigned access=(desired&read_mask?XR_FILE_READ:0)|(desired&write_mask?XR_FILE_WRITE:0)|(desired&0x10000u?XR_FILE_DELETE:0);
    if((desired&~(read_mask|write_mask|extra))||!access||(share&~7u)||(options&~supported_options)||
       (options&0x41u)==0x41u||(options&0x30u)==0x30u)return open_error(r,io,XR_NT_NOT_SUPPORTED);
    return xr_nt_guest_open_shared(r->nt,r->memory,out,attrs,io,access,disposition,share,(options&1)?1:(options&0x40)?2:0);
}
static uint32_t invoke(XrImports *r,unsigned ord,const uint32_t *a){
    XrMemory *m=r->memory;XrNt *nt=r->nt;XrHandle h;uint32_t v,p;bool prev;XrNtStatus st;
    /* The DMA aperture pin does not cover the indexed resources.
     * Retire pending device reads before changes in page lifetime or
     * permissions. Never wait for PFIFO under the allocator lock. */
    if((ord==17||ord==170||ord==171||ord==182||ord==183||ord==184||ord==199||
        (ord==175&&a[2])||(ord==176&&a[1]))&&xr_nv2a_is_bound(m))
        xr_nv2a_worker_drain(m->nv2a.ctx);
    switch(ord){
    case 62:case 74:case 81:case 83:case 84:case 85:case 359:return xr_io_import(r,ord,a);
    case 47:return xr_recomp_shutdown_register(r,a[0],a[1]);
    case 139:case 142:return xr_recomp_fp_state(r,a[0],ord==142);
    case 168:
        if(a[1]&&!ptr(m,a[1],4))return 0;
        if(!xr_pages_claim_gpu(r->pages,a[0],&v))return 0;
        if(a[1])put32(m,a[1],0);
        return v;
    case 177:return xr_pages_map_io(r->pages,a[0],a[1],a[2],&v)?v:0;
    case 183:return xr_pages_unmap_io(r->pages,a[0],a[1])?XR_NT_OK:XR_NT_INVALID_PARAMETER;
    case 302:case 312:return xr_recomp_seh(r,a,ord==312);
    case 327:case 328:return xr_xbe_section_reference(m,a[0],ord==327);
    case 44:
        if(a[0]>=32||!ptr(m,a[1],1))return 0;
        xr_guest_store(m,a[1],1,a[0]);return a[0];
    case 95:return xr_recomp_bugcheck(r,a[0]);
    case 98:case 100:return xr_nt_interrupt_connect(nt,m,a[0],ord==98);
    case 109:return xr_nt_interrupt_init(nt,m,a);
    case 129:return xr_recomp_irql(r,2,true);
    case 153:return xr_recomp_sync_interrupt(r,a);
    case 247:return xr_nt_reference_name(nt,m,a);
    case 252:return a[0]<=1?0:XR_NT_INVALID_PARAMETER; /* virtual offline PHY */
    case 253:return a[0]<=1&&!a[1]?XR_NT_OK:XR_NT_NOT_SUPPORTED;
    case 200:{
        if(!ptr(m,a[4],8))return XR_NT_INVALID_PARAMETER;
        uint32_t size=0;uint16_t compression=0;
        if(a[1]||a[2]||a[3]||a[6]||a[7])st=XR_NT_NOT_SUPPORTED;
        else if(a[5]==0x9003cu&&(a[9]<2||!ptr(m,a[8],2)))st=XR_NT_BUFFER_TOO_SMALL;
        else if(a[5]==0x90028u&&(a[8]||a[9]))st=XR_NT_INVALID_PARAMETER;
        else if(!(st=xr_nt_fs_control(nt,a[0],a[5],&compression))&&a[5]==0x9003cu){
            xr_guest_store(m,a[8],2,compression);size=2;
        }
        put32(m,a[4],st);put32(m,a[4]+4,size);return st;}
    case 1:return xr_nt_av_saved(nt);
    case 2:
        if(a[3]&&!ptr(m,a[3],4))return XR_NT_INVALID_PARAMETER;
        st=xr_nt_av_option(nt,a[1],a[2],&v);if(!st&&a[3])put32(m,a[3],v);return st;
    case 3:
        if(a[5]&&!xr_ram_span(m,a[5],1))return XR_NT_INVALID_PARAMETER;
        return xr_nt_av_set_mode(nt,a[1],a[2],a[3],a[4],a[5]);
    case 45:case 50:
        if(a[2]>1||(ord==45&&!ptr(m,a[3],4)))return XR_NT_INVALID_PARAMETER;
        v=ord==50?a[3]:0;st=xr_nt_smbus(nt,a[0],a[1],a[2]!=0,ord==50,&v);
        if(!st&&ord==45)put32(m,a[3],v);
        return st;
    case 46: /* HalReadWritePCISpace: six stdcall arguments; upstream VOID.
              * Return diagnostic NTSTATUS in the runtime's thunk ABI. */
        if(a[5]>1)return XR_NT_INVALID_PARAMETER;
        return xr_nt_pci_access(nt,m,a[0],a[1],a[2],a[3],a[4],a[5]!=0);
    case 49:return xr_recomp_firmware_return(r,a[0]);
    case 358:return xr_nt_shutdown_pending(nt);
    case 360:return xr_recomp_firmware_return(r,0);
    case 65:return xr_nt_device_create(nt,m,r->pages,a[0],a[1],a[2],a[3],a[4],a[5]);
    case 68:return xr_nt_device_delete(nt,m,r->pages,a[0]);
    case 4:if(a[0]&&!ptr(m,a[0],1))return XR_NT_INVALID_PARAMETER;xr_nt_set_av_saved(nt,a[0]);return XR_NT_OK;
    case 14:case 15:return xr_pages_alloc_pool(r->pages,a[0],&v)?v:0;
    case 17:return xr_pages_free_pool(r->pages,a[0])?XR_NT_OK:XR_NT_INVALID_PARAMETER;
    case 23:return xr_pages_pool_size(r->pages,a[0]);
    case 24:
        if((a[1]&&!ptr(m,a[1],4))||(a[4]&&!ptr(m,a[4],4))||!a[2])return XR_NT_INVALID_PARAMETER;
        if(a[0]==0x101){
            /* Offline synthetic locally administered MAC, never host identity.
             * Factory Ethernet setting is a six-byte REG_BINARY. */
            const uint8_t mac[]={0x02,0,0,0,0,1};
            if(a[4])put32(m,a[4],sizeof mac);
            if(a[3]<sizeof mac)return XR_NT_BUFFER_TOO_SMALL;
            if(!xr_memory_ram_write(m,a[2],mac,sizeof mac))return XR_NT_INVALID_PARAMETER;
            if(a[1])put32(m,a[1],3);
            return XR_NT_OK;
        }
        st=xr_nt_query_setting(nt,a[0],&v);if(st)return st;
        if(a[3]>=4&&!ptr(m,a[2],4))return XR_NT_INVALID_PARAMETER;
        if(a[4])put32(m,a[4],4);
        if(a[3]<4)return XR_NT_BUFFER_TOO_SMALL;
        if(!ptr(m,a[2],4))return XR_NT_INVALID_PARAMETER;
        if(a[1])put32(m,a[1],4);
        put32(m,a[2],v);return XR_NT_OK;
    case 255:return xr_recomp_system_thread_create(r,a);
    case 258:return xr_recomp_system_thread_terminate(r,a[0]);
    case 248:return xr_nt_reference_pointer(nt,m,a[0]);
    case 246:
        if(!ptr(m,a[2],4))return XR_NT_INVALID_PARAMETER;
        st=xr_nt_reference_object(nt,m,a[0],a[1],&v);put32(m,a[2],st?0:v);return st;
    case 67:return xr_nt_guest_link_create(nt,m,a[0],a[1]);
    case 69:return xr_nt_guest_link_delete(nt,m,a[0]);
    case 203:return xr_nt_guest_link_open(nt,m,a[0],a[1]);
    case 215:return xr_nt_guest_link_query(nt,m,a[0],a[1],a[2]);
    case 92:case 140:st=xr_nt_thread_resume(nt,a[0],true,ord==92,&v);return st?st:v;
    case 93:st=xr_nt_thread_alert(nt,a[0],a[1],&prev);return st?st:prev;
    case 110:
        if(a[1]>1)return XR_NT_INVALID_PARAMETER;
        return xr_ke_initialize_mutant_guest(nt,m,a[0],a[1]!=0);
    case 131:{
        if(a[2]>1||a[3])return XR_NT_NOT_SUPPORTED;
        int32_t prior;st=xr_nt_mutant_release(nt,a[0],true,a[2]!=0,&prior);return st?st:(uint32_t)prior;}
    case 123:
        if(a[2])return XR_NT_NOT_SUPPORTED;
        st=xr_ke_event_guest(nt,m,a[0],XR_EVENT_PULSE,&prev);return st?st:prev;
    case 192:
        if(!ptr(m,a[0],4)||a[2]>1)return XR_NT_INVALID_PARAMETER;
        if(a[1])return XR_NT_NOT_SUPPORTED;
        st=xr_nt_create_mutant(nt,a[2]!=0,&h);if(!st)put32(m,a[0],h);return st;
    case 221:{
        if(a[1]&&!ptr(m,a[1],4))return XR_NT_INVALID_PARAMETER;
        int32_t prior;st=xr_nt_mutant_release(nt,a[0],false,false,&prior);if(!st&&a[1])put32(m,a[1],(uint32_t)prior);return st;}
    case 205:
        if(a[1]&&!ptr(m,a[1],4))return XR_NT_INVALID_PARAMETER;
        st=xr_nt_pulse_event(nt,a[0],false,&prev);if(!st&&a[1])put32(m,a[1],prev);return st;
    case 224:
        if(a[1]&&!ptr(m,a[1],4))return XR_NT_INVALID_PARAMETER;
        st=xr_nt_thread_resume(nt,a[0],false,false,&v);if(!st&&a[1])put32(m,a[1],v);return st;
    case 107:return xr_nt_dpc_init(nt,m,a[0],a[1],a[2]);
    case 119:return xr_nt_dpc_insert(nt,a[0],a[1],a[2]);
    case 137:return xr_nt_dpc_remove(nt,a[0]);
    case 124:case 143:{int32_t previous;st=xr_nt_thread_priority(nt,a[0],ord==143,ord==143?(int32_t)a[1]:0,&previous);return st?st:(uint32_t)previous;}
    case 97:
        st=xr_ke_timer_cancel(nt,a[0],&prev);return st?st:prev;
    case 113:
        if(a[1]>1||!ptr(m,a[0],40))return XR_NT_INVALID_PARAMETER;
        st=xr_ke_timer_init(nt,a[0],a[1]==0);if(!st){memset(xr_ram_span(m,a[0],40),0,40);xr_guest_store(m,a[0],1,8+a[1]);xr_guest_store(m,a[0]+2,1,40);}
        return st;
    case 149:case 150:{

        uint64_t raw=(uint64_t)a[1]|(uint64_t)a[2]<<32;int64_t due;memcpy(&due,&raw,sizeof due);
        st=xr_ke_timer_set_dpc(nt,a[0],due,ord==149?0:(int32_t)a[3],a[ord==149?3:4],&prev);return st?st:prev;}
    case 99:{
        uint64_t raw;int64_t t;
        if(a[0]>1||a[1]>1)return XR_NT_INVALID_PARAMETER;
        if(!ptr(m,a[2],8)||!xr_guest_load(m,a[2],8,&raw))return XR_NT_INVALID_PARAMETER;
        memcpy(&t,&raw,sizeof t);
        return xr_nt_delay(nt,t,a[0],a[1]!=0);}
    case 108: if(a[1]>1||a[2]>1)return XR_NT_INVALID_PARAMETER;return xr_ke_initialize_event_guest(nt,m,a[0],a[1]==0,a[2]!=0);
    case 112:if(!ptr(m,a[0],20))return XR_NT_INVALID_PARAMETER;return xr_ke_initialize_semaphore(nt,a[0],a[1],a[2]);
    case 128:if(!ptr(m,a[0],8))return XR_NT_INVALID_PARAMETER;xr_guest_store(m,a[0],8,xr_nt_system_time(nt));return XR_NT_OK;
    case 228:{
        uint64_t when,previous;if(!ptr(m,a[0],8)||!xr_guest_load(m,a[0],8,&when)||(a[1]&&!ptr(m,a[1],8)))return XR_NT_INVALID_PARAMETER;
        st=xr_nt_set_system_time(nt,when,&previous);if(!st&&a[1])xr_guest_store(m,a[1],8,previous);return st;}
    case 132:if(a[3])return XR_NT_NOT_SUPPORTED;st=xr_ke_release_semaphore(nt,a[0],a[2],&v);return st?st:v;
    case 138:st=xr_ke_event_guest(nt,m,a[0],XR_EVENT_RESET,&prev);return st?st:prev;
    case 145:if(a[2])return XR_NT_NOT_SUPPORTED;st=xr_ke_event_guest(nt,m,a[0],XR_EVENT_SET,&prev);return st?st:prev;
    case 151:{
        uint64_t start=(uint64_t)OSGetSystemTime(),ticks=((uint64_t)a[0]*OSTimerClockSpeed+999999u)/1000000u;
        while((uint64_t)OSGetSystemTime()-start<ticks){}
        return XR_NT_OK;}
    case 158:return many(r,a[0],a[1],a[2],a[4],a[5],a[6],true);
    case 159:{static unsigned waits;if(__atomic_fetch_add(&waits,1,__ATOMIC_RELAXED)<20)xr_telemetry_note("telemetry=guest_wait object=%08x reason=%u mode=%u alertable=%u timeout=%08x",a[0],a[1],a[2],a[3],a[4]);if(a[2]>1||a[3]>1)return XR_NT_INVALID_PARAMETER;return xr_nt_guest_wait_ex(nt,m,a[0],true,a[4],a[2],a[3]!=0);}
    case 165:return xr_pages_alloc(r->pages,0,a[0],XR_PAGE_SIZE,true,&v,NULL)?v:0;
    case 166:
        /* The guest buffer is contiguous in MEM2. Cache flags are
           virtual hints only; do not change host PPC cache mappings. */
        if((a[4]&~0x600u)!=4||(a[4]&0x600u)==0x600u)return 0;
        if(xr_pages_alloc_contiguous_range(r->pages,a[0],a[1],a[2],a[3],&v))return v;
        /* Compatibility for GPU buffers requesting the low 16 MiB.
         * Keep the underlying allocator strict, including its ownership,
         * pinning and alignment checks. Never relax malformed ranges. */
        if(a[2]>=0x01000000u||a[1]>a[2]||!a[0]||a[0]>a[2]-a[1]+1u)return 0;
        if(!xr_pages_alloc_low_spill(r->pages,a[0],a[1],a[3],&v))return 0;
        xr_telemetry_note("telemetry=mm_contiguous_fallback bytes=%u low=%08x high=%08x address=%08x",
                          a[0],a[1],a[2],v);
        return v;
    case 169:return !a[1]&&xr_pages_alloc_stack(r->pages,a[0],&v)?v:0;
    case 170:return xr_pages_free_stack(r->pages,a[0],a[1])?XR_NT_OK:XR_NT_INVALID_PARAMETER;
    case 173:return xr_ram_span(m,a[0],1)?a[0]&(XR_RAM_BYTES-1):0;
    case 175:if(a[2]>1)return XR_NT_INVALID_PARAMETER;return xr_pages_pin(r->pages,a[0],a[1],a[2]!=0)?XR_NT_OK:XR_NT_INVALID_PARAMETER;
    case 176:if(a[0]>=XR_RAM_BYTES||(a[0]&(XR_PAGE_SIZE-1))||a[1]>1)return XR_NT_INVALID_PARAMETER;return xr_pages_pin(r->pages,a[0],XR_PAGE_SIZE,a[1]!=0)?XR_NT_OK:XR_NT_INVALID_PARAMETER;
    case 181:{uint32_t stats[9];if(!ptr(m,a[0],36)||!xr_pages_statistics(r->pages,stats))return XR_NT_INVALID_PARAMETER;for(unsigned i=0;i<9;i++)put32(m,a[0]+4*i,stats[i]);return XR_NT_OK;}
    case 182:return xr_pages_protect(r->pages,a[0],a[1],a[2])?XR_NT_OK:XR_NT_INVALID_PARAMETER;
    case 178:return a[2]<=1&&xr_pages_mark_persistent(r->pages,a[0],a[1],a[2]!=0)?XR_NT_OK:XR_NT_INVALID_PARAMETER;
    case 179:return xr_pages_protection(r->pages,a[0]); /* tracked arena only */
    case 180:return xr_pages_allocation_info(r->pages,a[0],&v)?v:0;
    case 171:return xr_pages_free(r->pages,a[0],true)?XR_NT_OK:XR_NT_INVALID_PARAMETER;
    case 184: case 199:{
        uint32_t size_ptr=ord==184?a[2]:a[1];
        if(!get32(m,a[0],&p)||!get32(m,size_ptr,&v))return XR_NT_INVALID_PARAMETER;
        uint32_t x=a[0]&(XR_RAM_BYTES-1),y=size_ptr&(XR_RAM_BYTES-1);
        if(x<y+4&&y<x+4)return XR_NT_INVALID_PARAMETER;
        /* Do not protect/decommit the in-out pointers themselves. */
        if(p&&p<XR_RAM_BYTES){
            uint32_t lo=p&~(XR_PAGE_SIZE-1),span=v;
            if(ord==199&&!span&&!xr_pages_allocation_info(r->pages,p,&span))return XR_NT_INVALID_PARAMETER;
            uint64_t hi=((uint64_t)p+span+XR_PAGE_SIZE-1)&~(uint64_t)(XR_PAGE_SIZE-1);
            if((x<hi&&x+4>lo)||(y<hi&&y+4>lo))return XR_NT_INVALID_PARAMETER;
        }
        st=ord==184?xr_pages_vm_allocate(r->pages,&p,&v,a[1],a[3],a[4]):xr_pages_vm_free(r->pages,&p,&v,a[2]);
        if(st)return st;
        if(!xr_guest_store(m,a[0],4,p)||!xr_guest_store(m,size_ptr,4,v))return XR_NT_INVALID_PARAMETER;
        return XR_NT_OK;}
    case 217:{uint32_t out[7];if(!ptr(m,a[1],28))return XR_NT_INVALID_PARAMETER;
        if(!xr_pages_vm_query(r->pages,a[0],out))return XR_NT_NOT_SUPPORTED;
        for(unsigned i=0;i<7;i++)put32(m,a[1]+4*i,out[i]);
        return XR_NT_OK;}
    case 289:{if(!ptr(m,a[0],8))return XR_NT_INVALID_PARAMETER;unsigned len=0;
        if(a[1]){for(;len<0xffffu;len++){uint64_t c;if(a[1]>UINT32_MAX-len||!ptr(m,a[1]+len,1)||!xr_guest_load(m,a[1]+len,1,&c))return XR_NT_INVALID_PARAMETER;if(!c)break;}if(len==0xffffu)return XR_NT_INVALID_PARAMETER;}
        xr_guest_store(m,a[0],2,len);xr_guest_store(m,a[0]+2,2,a[1]?len+1:0);put32(m,a[0]+4,a[1]);return XR_NT_OK;}
    case 186:return xr_nt_reset_event(nt,a[0],NULL);
    case 187:return xr_nt_close(nt,a[0]);
    case 189: case 193:
        if(!ptr(m,a[0],4))return XR_NT_INVALID_PARAMETER;
        if(a[1])return XR_NT_NOT_SUPPORTED; /* no named objects */
        if(ord==189){if(a[2]>1)return XR_NT_INVALID_PARAMETER;st=xr_nt_create_event(nt,a[2]==0,a[3]!=0,&h);}
        else st=xr_nt_create_semaphore(nt,a[2],a[3],&h);
        if(!st)put32(m,a[0],h);
        return st;
    case 190:
        /* AllocationSize is an optional signed LARGE_INTEGER reservation hint.
         * FAT host VFS, like upstream kernel_file.c, does not preallocate.
         * Validate the pointer/value without changing EOF or existing data. */
        if(a[4]){uint64_t allocation;if(!xr_memory_access(m,a[4],8,XR_ACCESS_READ)||!xr_guest_load(m,a[4],8,&allocation)||(allocation>>63))return open_error(r,a[3],XR_NT_INVALID_PARAMETER);}
        if(a[7]>XR_FILE_OVERWRITE_IF||(a[7]!=XR_FILE_OPEN&&
            ((a[8]&1u)?((a[7]!=XR_FILE_CREATE&&a[7]!=XR_FILE_OPEN_IF)||(a[5]&~0x96u)):(a[5]&~0xa6u))))
            return open_error(r,a[3],XR_NT_NOT_SUPPORTED);
        return open_file(r,a[0],a[1],a[2],a[3],a[6],a[8],a[7]);
    case 195:return xr_nt_guest_delete(nt,m,a[0]);
    case 210:return xr_nt_guest_attributes(nt,m,a[0],a[1]);
    case 197:
        if(!ptr(m,a[1],4))return XR_NT_INVALID_PARAMETER;
        st=xr_nt_duplicate(nt,a[0],a[2],&h);if(!st)put32(m,a[1],h);return st;
    case 198:
        if(!ptr(m,a[1],8))return XR_NT_INVALID_PARAMETER;
        st=xr_nt_flush_file(nt,a[0]);put32(m,a[1],st);put32(m,a[1]+4,0);return st;
    case 201:
        if(a[1]&~0x0012000fu)return XR_NT_NOT_SUPPORTED;
        return xr_nt_guest_open_object_directory(nt,m,a[0],a[2]);
    case 202:return open_file(r,a[0],a[1],a[2],a[3],a[4],a[5],XR_FILE_OPEN);
    case 207:return xr_nt_guest_query_directory(nt,m,a);
    case 218:{
        if(!ptr(m,a[1],8))return XR_NT_INVALID_PARAMETER;
        uint32_t need=a[4]==3?24u:a[4]==7?32u:a[4]==4?8u:0u;
        if(!need)st=XR_NT_NOT_SUPPORTED;
        else if(a[3]<need||!ptr(m,a[2],need))st=XR_NT_BUFFER_TOO_SMALL;
        else if(a[4]==3||a[4]==7){
            XrVolumeInfo volume;uint64_t actual;st=xr_nt_volume_info_full(nt,a[0],&volume,&actual);
            if(!st){xr_guest_store(m,a[2],8,volume.total);xr_guest_store(m,a[2]+8,8,volume.available);
                if(a[4]==7)xr_guest_store(m,a[2]+16,8,actual);
                put32(m,a[2]+need-8,32);put32(m,a[2]+need-4,512);
            }
        }else{uint32_t type,flags;st=xr_nt_volume_device(nt,a[0],&type,&flags);if(!st){put32(m,a[2],type);put32(m,a[2]+4,flags);}}
        put32(m,a[1],st);put32(m,a[1]+4,st?0:need);return st;}
    case 196:{
        if(!ptr(m,a[4],8))return XR_NT_INVALID_PARAMETER;
        uint32_t n=0;
        if(a[1]||a[2]||a[3]||a[6]||a[7])st=XR_NT_NOT_SUPPORTED;
        else if(a[5]!=0x002d4800u&&a[5]!=0x00024800u)st=XR_NT_NOT_SUPPORTED;
        else if(a[9]&&(a[9]<4||!ptr(m,a[8],4)))st=XR_NT_BUFFER_TOO_SMALL;
        else if(!(st=xr_nt_media_verify(nt,a[0]))&&a[9]){put32(m,a[8],1);n=4;}
        put32(m,a[4],st);put32(m,a[4]+4,n);return st;}
    case 211:{
        if(!ptr(m,a[1],8))return XR_NT_INVALID_PARAMETER;
        uint32_t need=a[4]==5?24u:a[4]==14?8u:a[4]==4?40u:a[4]==34?56u:0u;XrFileInfo info;
        if(!need)st=XR_NT_NOT_SUPPORTED;
        else if(a[3]<need||!ptr(m,a[2],need))st=XR_NT_INVALID_PARAMETER;
        else if(a[4]==4||a[4]==34){
            XrFileAttributes attrs;st=xr_nt_handle_attributes(nt,a[0],&attrs);
            if(!st){
                memset(xr_ram_span(m,a[2],need),0,need);
                const uint64_t fields[]={attrs.creation,attrs.access,attrs.write,attrs.change};
                for(unsigned i=0;i<4;i++)xr_guest_store(m,a[2]+i*8,8,fields[i]);
                if(a[4]==4)put32(m,a[2]+32,attrs.attributes);
                else{xr_guest_store(m,a[2]+32,8,attrs.allocation);xr_guest_store(m,a[2]+40,8,attrs.size);put32(m,a[2]+48,attrs.attributes);}
            }
        }else if(a[4]==5){
            XrFileAttributes attrs;st=xr_nt_handle_attributes(nt,a[0],&attrs);
            if(!st){bool dir=(attrs.attributes&0x10u)!=0;
                if(!dir)st=xr_nt_file_info(nt,a[0],&info);
                if(!st){xr_guest_store(m,a[2],8,dir?0:info.allocation);xr_guest_store(m,a[2]+8,8,dir?0:info.size);put32(m,a[2]+16,dir?1:info.links);put32(m,a[2]+20,dir?0x100u:0);}
            }
        }else if(!(st=xr_nt_file_info(nt,a[0],&info)))xr_guest_store(m,a[2],8,info.position);
        put32(m,a[1],st);put32(m,a[1]+4,st?0:need);return st;}
    case 226:{
        if(!ptr(m,a[1],8))return XR_NT_INVALID_PARAMETER;
        uint64_t raw;
        if(a[4]!=14&&a[4]!=19&&a[4]!=20)st=XR_NT_NOT_SUPPORTED;
        else if(a[3]<8||!ptr(m,a[2],8)||!xr_guest_load(m,a[2],8,&raw))st=XR_NT_INVALID_PARAMETER;
        else st=a[4]==14?xr_nt_file_set_position(nt,a[0],raw):a[4]==19?xr_nt_file_set_allocation(nt,a[0],raw):xr_nt_file_set_size(nt,a[0],raw);
        put32(m,a[1],st);put32(m,a[1]+4,0);return st;}
    case 219: case 236:
        /* Completion is immediate; optional event is signaled only after IOSB.
         * APC context is opaque when no APC routine was requested. */
        if(a[2])return XR_NT_NOT_SUPPORTED;
        return xr_nt_guest_transfer_event(nt,m,a[0],a[1],a[4],a[5],a[6],a[7],ord==236);
    case 222: case 225:
        if((ord==222?a[2]:a[1])&&!ptr(m,ord==222?a[2]:a[1],4))return XR_NT_INVALID_PARAMETER;
        if(ord==222){st=xr_nt_release_semaphore(nt,a[0],a[1],&v);p=a[2];}
        else{st=xr_nt_set_event(nt,a[0],&prev);v=st?0:prev;p=a[1];}
        if(!st&&p)put32(m,p,v);
        return st;
    case 233:if(a[1]>1)return XR_NT_INVALID_PARAMETER;return xr_nt_guest_wait_ex(nt,m,a[0],false,a[2],1,a[1]!=0);
    case 234:if(a[1]>1||a[2]>1)return XR_NT_INVALID_PARAMETER;return xr_nt_guest_wait_ex(nt,m,a[0],false,a[3],a[1],a[2]!=0);
    case 235:return many(r,a[0],a[1],a[2],a[3],a[4],a[5],false);
    case 238:OSYieldThread();return XR_NT_OK;
    case 269:{
        uint32_t bytes=a[1]&~3u;
        if(bytes&&!ptr(m,a[0],bytes))return 0;
        for(uint32_t i=0;i<bytes;i+=4){if(!get32(m,a[0]+i,&v)||v!=a[2])return i;}
        return bytes;}
    case 277:case 291:case 294:
        /* x86 guest CS is a 20-byte opaque record, not a native mutex.
         * Valid packed structures and aliases share a single shadow lock. */
        p=a[0]&(XR_RAM_BYTES-1);
        if(!p||p>XR_KERNEL_DATA_BASE-20||!ptr(m,a[0],20))return XR_NT_INVALID_PARAMETER;
        if(ord==294){
            /* VOID export: a redundant leave from cleanup must never release
             * another thread's native mutex. Preserve the strict NT helper
             * status for diagnostics, not as a fabricated guest NTSTATUS. */
            st=xr_nt_critical_leave(nt,p);
            if(st)xr_telemetry_critical_leave(p,st);
            return 0;
        }
        return ord==277?xr_nt_critical_enter(nt,p):xr_nt_critical_init(nt,p);
    case 260:case 279:case 286:case 287:case 290:case 301:case 304:case 305:case 308:case 320:return xr_rtl_import(r,ord,a);
    case 335: case 336: case 337: case 338: case 339: case 340: case 344: case 345: case 346: case 347: case 349:return xr_crypto_import(m,ord,a);
    default:return XR_NT_NOT_SUPPORTED;
    }
}
static bool dispatch_ecx(XrImports *r,unsigned ordinal,XrImportFrame *f,uint32_t ecx,const XrKernelArgs *in){
    if(!r||!r->memory||!r->nt||!f)return false;
    const Entry *e=entry_for(ordinal);
    if(!e||(e->argc&&!ptr(r->memory,f->esp,e->argc*4))||f->esp>UINT32_MAX-e->argc*4)return false;
    if(ordinal==126||ordinal==127){uint64_t t=ordinal==126?(uint64_t)OSGetSystemTime():OSTimerClockSpeed;f->eax=(uint32_t)t;f->edx=(uint32_t)(t>>32);return true;}
    if(ordinal==8){f->eax=xr_recomp_dbgprint(r,f->esp);return true;} /* cdecl variadic: caller pops args */
    if(ordinal==160||ordinal==161){f->eax=xr_recomp_irql(r,ecx&255u,ordinal==160);return true;}
    if(ordinal==86||ordinal==87){uint32_t args[]={ecx,ordinal==87?f->edx&255u:f->edx};f->eax=xr_io_import(r,ordinal,args);return true;}
    if(ordinal==250||ordinal==251){f->eax=ordinal==250?xr_nt_dereference_object(r->nt,r->memory,ecx):xr_nt_reference_pointer(r->nt,r->memory,ecx);return true;}
    uint32_t local[10];
    if(e->argc>sizeof local/sizeof *local)return false;
    const uint32_t *args;
    if(in&&in->valid==((1u<<e->argc)-1))args=in->args;
    else{
        for(unsigned i=0;i<e->argc;i++)
            if(!get32(r->memory,f->esp+i*4,&local[i]))return false;
        args=local;
    }
    f->eax=invoke(r,ordinal,args);f->esp+=e->argc*4;return true;
}
/* Read the bounded guest ANSI object name without changing guest state.
 * This also covers calls rejected by the option validator before VFS. */
static void open_path(XrImports *r,XrImportFrame *f,char path[1024]){
    strcpy(path,"(invalid object name)");
    if(!r||!r->memory||!f||f->esp>UINT32_MAX-12)return;
    XrMemory *m=r->memory;uint32_t attrs,name,buffer;uint64_t len,max;
    if(!get32(m,f->esp+8,&attrs)||!ptr(m,attrs,12)||!get32(m,attrs+4,&name)||!ptr(m,name,8)||
       !xr_guest_load(m,name,2,&len)||!xr_guest_load(m,name+2,2,&max)||!len||len>max||len>=1024||
       !get32(m,name+4,&buffer)||!buffer||!xr_memory_ram_read(m,buffer,path,(size_t)len)){
        strcpy(path,"(invalid object name)");return;
    }
    if(memchr(path,0,(size_t)len)){strcpy(path,"(invalid object name)");return;}path[len]=0;
}
bool xr_import_dispatch_ecx(XrImports *r,unsigned ordinal,XrImportFrame *f,uint32_t ecx){
    if(!xr_telemetry_active())return dispatch_ecx(r,ordinal,f,ecx,NULL);
    xr_telemetry_kernel_begin(ordinal);
    XrKernelArgs in={.ecx=ecx};if(f){in.esp=f->esp;in.edx=f->edx;}
    const Entry *e=entry_for(ordinal);unsigned count=e?e->argc:0;
    if(r&&r->memory&&f){
        /* Share one validated snapshot with the dispatcher. Retain the
         * partial diagnostic when the caller passes a broken stack. */
        if(count>sizeof in.args/sizeof *in.args)count=sizeof in.args/sizeof *in.args;
        const uint8_t *stack=count&&in.esp&&in.esp<=UINT32_MAX-count*4?
            xr_ram_span(r->memory,in.esp,count*4):NULL;
        if(stack){
            for(unsigned i=0;i<count;i++){
                uint32_t word;memcpy(&word,stack+4*i,4);
                in.args[i]=__builtin_bswap32(word);
            }
            in.valid=(1u<<count)-1;
        }else for(unsigned i=0;i<count;i++)
            if(in.esp<=UINT32_MAX-4*i&&get32(r->memory,in.esp+4*i,&in.args[i]))in.valid|=1u<<i;
        if(ordinal==184){if((in.valid&1)&&get32(r->memory,in.args[0],&in.vm_base))in.vm_valid|=1;if((in.valid&4)&&get32(r->memory,in.args[2],&in.vm_size))in.vm_valid|=2;}
    }
    char path[1024];bool open=ordinal==190||ordinal==202;
    if(open){open_path(r,f,path);xr_telemetry_vfs(false,ordinal,path,0);}
    bool ok=dispatch_ecx(r,ordinal,f,ecx,&in);uint32_t eax=ok?f->eax:0;
    if(open)xr_telemetry_vfs(true,ordinal,path,ok?eax:XR_NT_INVALID_PARAMETER);
    if(ok&&(ordinal==211||ordinal==218||ordinal==226)&&(in.valid&0x1fu)==0x1fu){
        uint32_t information=0;uint64_t v0=0,v1=0;
        get32(r->memory,in.args[1]+4,&information);
        if(!eax&&ordinal!=226&&information>=8)xr_guest_load(r->memory,in.args[2],8,&v0);
        if(!eax&&ordinal!=226&&information>=16)xr_guest_load(r->memory,in.args[2]+8,8,&v1);
        xr_telemetry_file_info(ordinal,in.args[4],eax,information,v0,v1);
    }
    xr_telemetry_kernel_end(ordinal,ok,eax);
    /* Raw high-bit return values are not always status codes; avoid known
       pointer/time/size-returning exports in the limited error stream. */
    bool raw=ordinal==14||ordinal==15||ordinal==23||ordinal==44||ordinal==126||ordinal==127||
        ordinal==165||ordinal==166||ordinal==168||ordinal==169||ordinal==177||ordinal==173||ordinal==180;
    bool null_alloc=ok&&!eax&&(ordinal==14||ordinal==15||ordinal==165||ordinal==166||ordinal==168||ordinal==169||ordinal==177);
    if(!ok||null_alloc||(!raw&&(eax&0x80000000u)))xr_telemetry_kernel_error(ordinal,ok,eax,&in);
    return ok;
}
bool xr_import_dispatch(XrImports *r,unsigned ordinal,XrImportFrame *f){return xr_import_dispatch_ecx(r,ordinal,f,0);}
