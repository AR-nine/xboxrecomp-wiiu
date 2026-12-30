#include "xr_nt_guest.h"
#include "xr_telemetry.h"
#include <string.h>

static bool le(XrMemory *m,uint32_t a,unsigned n,uint64_t *v){
    return a&&xr_ram_span(m,a,n)&&xr_guest_load(m,a,n,v);
}
static void iosb(XrMemory *m,uint32_t a,XrNtStatus status,uint32_t info){
    xr_guest_store(m,a,4,status);xr_guest_store(m,a+4,4,info);
}
static XrNtStatus object_path(XrNt *nt,XrMemory *m,uint32_t attrs,char path[1024],bool empty){
    uint64_t root,name,len,max,buffer;
    if(!attrs||!xr_ram_span(m,attrs,12)||!le(m,attrs,4,&root)||!le(m,attrs+4,4,&name))return XR_NT_INVALID_PARAMETER;
    char relative[1024];
    if(!name){if(!empty)return XR_NT_INVALID_PARAMETER;relative[0]=0;}
    else{
        if(!le(m,(uint32_t)name,2,&len)||!le(m,(uint32_t)name+2,2,&max)||!le(m,(uint32_t)name+4,4,&buffer)||(!len&&!empty)||len>max||len>=sizeof relative)return XR_NT_INVALID_PARAMETER;
        if(len&&(!buffer||len>XR_RAM_BYTES-((uint32_t)buffer&(XR_RAM_BYTES-1))||!xr_memory_ram_read(m,(uint32_t)buffer,relative,(size_t)len)))return XR_NT_INVALID_PARAMETER;
        /* Upstream file paths are C strings. Accept a counted terminal
         * NUL, but never silently discard an embedded suffix. */
        if(len&&relative[len-1]==0)len--;
        if((!len&&!empty)||memchr(relative,0,(size_t)len))return XR_NT_INVALID_PARAMETER;
        relative[len]=0;
    }
    return xr_nt_namespace_name(nt,(uint32_t)root,relative,path,1024);
}
XrNtStatus xr_nt_guest_open_shared(XrNt *nt,XrMemory *m,uint32_t out,uint32_t attrs,uint32_t io,unsigned access,unsigned disposition,unsigned share,unsigned kind){
    if(!out||!io||!attrs||!xr_ram_span(m,out,4)||!xr_ram_span(m,io,8)||!xr_ram_span(m,attrs,12))return XR_NT_INVALID_PARAMETER;
    XrNtStatus r=XR_NT_INVALID_PARAMETER;char path[1024];uint32_t info=0;
    if(disposition>XR_FILE_OVERWRITE_IF){r=XR_NT_NOT_SUPPORTED;goto finish;}
    r=object_path(nt,m,attrs,path,false);if(r)goto finish;
    /* The raw device has no directory form. Do the backing file check
     * once under the NT lock, including on synchronous NtOpenFile. */
    if(!kind&&xr_nt_path_is_partition0(path))kind=2;
    if(!kind){
        XrFileAttributes info;r=xr_nt_query_attributes(nt,path,&info);
        /* A missing writable mount root is a directory even before it has
         * been materialized. The directory opener alone may create it. */
        if(r==XR_NT_NAME_NOT_FOUND)kind=disposition==XR_FILE_OPEN&&xr_nt_path_is_mount_root(nt,path)?1:2;
        else if(r)goto finish;
        else kind=(info.attributes&0x10)?1:2;
    }
    XrHandle h;
    if(kind==1){
        if(disposition<XR_FILE_OPEN||disposition>XR_FILE_OPEN_IF){r=XR_NT_NOT_SUPPORTED;goto finish;}
        r=xr_nt_create_directory_shared(nt,path,access,disposition,share,&h,&info);
    }else r=xr_nt_create_file_shared_ex(nt,path,access,disposition,share,&h,&info);
    if(!r)xr_guest_store(m,out,4,h);
finish:
    iosb(m,io,r,r==XR_NT_OK?info:0u);return r;
}
XrNtStatus xr_nt_guest_open_kind(XrNt *nt,XrMemory *m,uint32_t out,uint32_t attrs,uint32_t io,unsigned access,unsigned disposition,bool directory){return xr_nt_guest_open_shared(nt,m,out,attrs,io,access,disposition,3,directory?1:2);}
XrNtStatus xr_nt_guest_open(XrNt *nt,XrMemory *m,uint32_t out,uint32_t attrs,uint32_t io,unsigned access,unsigned disposition){return xr_nt_guest_open_kind(nt,m,out,attrs,io,access,disposition,false);}
XrNtStatus xr_nt_guest_open_object_directory(XrNt *nt,XrMemory *m,uint32_t out,uint32_t attrs){
    if(!out||!xr_ram_span(m,out,4))return XR_NT_INVALID_PARAMETER;
    char path[1024];XrNtStatus st=object_path(nt,m,attrs,path,true);if(st)return st;
    XrHandle h;st=xr_nt_open_object_directory(nt,path,&h);if(!st)xr_guest_store(m,out,4,h);return st;
}
XrNtStatus xr_nt_guest_transfer_event(XrNt *nt,XrMemory *m,XrHandle h,XrHandle event,uint32_t io,uint32_t buffer,uint32_t n,uint32_t offset,bool write){
    const unsigned ordinal=write?236:219;
    bool trace=xr_telemetry_full_trace();
    uint64_t raw=0;int64_t off=0;size_t done=0;XrNtStatus r=XR_NT_INVALID_PARAMETER;XrNtIoEvent *completion=NULL;
    bool offset_ok=!offset||le(m,offset,8,&raw);
    if(trace)xr_telemetry_note("telemetry=file_io_enter ordinal=%u handle=%08x iosb=%08x buffer=%08x length=%u offset_ptr=%08x offset_valid=%u offset_value=%016llx",
         ordinal,h,io,buffer,n,offset,(unsigned)offset_ok,(unsigned long long)raw);
    if(!io||!xr_ram_span(m,io,8))goto finish;
    /* The entire requested span must be contiguous, writable guest RAM,
     * including any page boundary. The host never receives an unchecked VA. */
    void *p=n&&n<=INT32_MAX&&buffer?xr_ram_span(m,buffer,n):NULL;
    if((n&&!p)||!offset_ok)goto store;
    if(offset)memcpy(&off,&raw,sizeof off);
    r=xr_nt_io_event_begin(nt,event,&completion);if(r)goto store;
    r=write?xr_nt_write_file(nt,h,p,n,offset?&off:NULL,&done):xr_nt_read_file(nt,h,p,n,offset?&off:NULL,&done);
store:
    iosb(m,io,r,(uint32_t)done);
    xr_nt_io_event_end(nt,completion);
finish:
    if(trace)xr_telemetry_note("telemetry=file_io_return ordinal=%u status=%08x transferred=%u requested=%u",ordinal,r,(unsigned)done,n);
    return r;
}
XrNtStatus xr_nt_guest_transfer(XrNt *nt,XrMemory *m,XrHandle h,uint32_t io,uint32_t buffer,uint32_t n,uint32_t offset,bool write){
    return xr_nt_guest_transfer_event(nt,m,h,0,io,buffer,n,offset,write);
}
XrNtStatus xr_nt_guest_wait_ex(XrNt *nt,XrMemory *m,uint32_t object,bool keyed,uint32_t timeout,unsigned mode,bool alertable){
    uint64_t raw;int64_t t;if(timeout){if(!le(m,timeout,8,&raw))return XR_NT_INVALID_PARAMETER;memcpy(&t,&raw,sizeof t);}
    return keyed?xr_ke_wait_many_guest(nt,m,&object,1,false,timeout?&t:NULL,mode,alertable):
        xr_nt_wait_many_ex(nt,&object,1,false,false,timeout?&t:NULL,mode,alertable);
}
XrNtStatus xr_nt_guest_wait(XrNt *nt,XrMemory *m,uint32_t object,bool keyed,uint32_t timeout){return xr_nt_guest_wait_ex(nt,m,object,keyed,timeout,0,false);}
XrNtStatus xr_nt_guest_attributes(XrNt *nt,XrMemory *m,uint32_t attrs,uint32_t info){
    if(!info||!xr_ram_span(m,info,56))return XR_NT_INVALID_PARAMETER;
    char path[1024];XrNtStatus st=object_path(nt,m,attrs,path,false);if(st)return st;
    XrFileAttributes a;st=xr_nt_query_attributes(nt,path,&a);if(st)return st;
    const uint64_t fields[]={a.creation,a.access,a.write,a.change,a.allocation,a.size};
    for(unsigned i=0;i<6;i++)xr_guest_store(m,info+8*i,8,fields[i]);
    xr_guest_store(m,info+48,4,a.attributes);xr_guest_store(m,info+52,4,0);return XR_NT_OK;
}
XrNtStatus xr_nt_guest_delete(XrNt *nt,XrMemory *m,uint32_t attrs){
    char path[1024];XrNtStatus st=object_path(nt,m,attrs,path,false);return st?st:xr_nt_delete_file(nt,path);
}
static XrNtStatus ansi_path(XrMemory *m,uint32_t desc,char path[1024]){
    /* Input-only counted string: copy from RAM, not a writable span or
     * scalar load with MMIO fallback. XBE .rdata is a valid source. */
    uint8_t raw[8];
    if(!desc||(desc&(XR_RAM_BYTES-1))>XR_RAM_BYTES-sizeof raw||!xr_memory_ram_read(m,desc,raw,sizeof raw))return XR_NT_INVALID_PARAMETER;
    uint32_t n=(uint32_t)raw[0]|(uint32_t)raw[1]<<8,cap=(uint32_t)raw[2]|(uint32_t)raw[3]<<8;
    uint32_t p=(uint32_t)raw[4]|(uint32_t)raw[5]<<8|(uint32_t)raw[6]<<16|(uint32_t)raw[7]<<24;
    if(!p||!n||n>cap||n>=1024||n>XR_RAM_BYTES-(p&(XR_RAM_BYTES-1))||!xr_memory_ram_read(m,p,path,n)||memchr(path,0,n))return XR_NT_INVALID_PARAMETER;
    path[n]=0;return XR_NT_OK;
}
XrNtStatus xr_nt_guest_link_create(XrNt *nt,XrMemory *m,uint32_t name,uint32_t target){
    char a[1024],b[1024];XrNtStatus st=ansi_path(m,name,a);if(st)return st;st=ansi_path(m,target,b);return st?st:xr_nt_link_create(nt,a,b);
}
XrNtStatus xr_nt_guest_link_delete(XrNt *nt,XrMemory *m,uint32_t name){
    char a[1024];XrNtStatus st=ansi_path(m,name,a);return st?st:xr_nt_link_delete(nt,a);
}
XrNtStatus xr_nt_guest_link_open(XrNt *nt,XrMemory *m,uint32_t out,uint32_t attrs){
    if(!out||!xr_ram_span(m,out,4))return XR_NT_INVALID_PARAMETER;
    char path[1024];XrNtStatus st=object_path(nt,m,attrs,path,false);if(st)return st;
    XrHandle h;st=xr_nt_link_open(nt,path,&h);if(!st)xr_guest_store(m,out,4,h);return st;
}
XrNtStatus xr_nt_guest_link_query(XrNt *nt,XrMemory *m,uint32_t h,uint32_t target,uint32_t len){
    uint64_t cap,buffer;if(!target||!xr_ram_span(m,target,8)||!le(m,target+2,2,&cap)||!le(m,target+4,4,&buffer)||(len&&!xr_ram_span(m,len,4)))return XR_NT_INVALID_PARAMETER;
    void *span=cap&&buffer?xr_ram_span(m,(uint32_t)buffer,(size_t)cap):NULL;if(cap&&!span)return XR_NT_INVALID_PARAMETER;
    size_t n=0;XrNtStatus st=xr_nt_link_query(nt,h,span,(size_t)cap,&n);
    if(st==XR_NT_OK||st==XR_NT_BUFFER_TOO_SMALL){if(len)xr_guest_store(m,len,4,n);if(!st)xr_guest_store(m,target,2,n);}
    return st;
}

XrNtStatus xr_nt_guest_query_directory(XrNt *nt,XrMemory *m,const uint32_t *a){
    if(!a[4]||!xr_ram_span(m,a[4],8))return XR_NT_INVALID_PARAMETER;
    XrNtStatus st=XR_NT_INVALID_PARAMETER;uint32_t info=0;char pattern[1024],name[256];size_t n=0;XrFileAttributes attrs;
    if(a[1]||a[2]||a[3]||a[7]!=1){st=XR_NT_NOT_SUPPORTED;goto done;}
    if(a[9]>1||!a[5]||!xr_ram_span(m,a[5],a[6]))goto done;
    if(a[6]<64){st=XR_NT_BUFFER_TOO_SMALL;goto done;}
    if(a[8]){st=ansi_path(m,a[8],pattern);if(st)goto done;}
    st=xr_nt_query_directory(nt,a[0],a[8]?pattern:NULL,a[9]!=0,a[6]-64,name,&attrs,&n);
    if(!st){
        const uint64_t fields[]={attrs.creation,attrs.access,attrs.write,attrs.change,attrs.size,attrs.allocation};
        xr_guest_store(m,a[5],4,0);xr_guest_store(m,a[5]+4,4,0);
        for(unsigned i=0;i<6;i++)xr_guest_store(m,a[5]+8+i*8,8,fields[i]);
        xr_guest_store(m,a[5]+56,4,attrs.attributes);xr_guest_store(m,a[5]+60,4,n);xr_memory_ram_write(m,a[5]+64,name,n);info=(uint32_t)(64+n);
    }
done:iosb(m,a[4],st,info);return st;
}