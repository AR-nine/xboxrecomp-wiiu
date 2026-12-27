#include "xr_nt_guest.h"
#include <string.h>

static bool le(XrMemory *m,uint32_t a,unsigned n,uint64_t *v){
    return a&&xr_ram_span(m,a,n)&&xr_guest_load(m,a,n,v);
}
static void iosb(XrMemory *m,uint32_t a,XrNtStatus status,uint32_t info){
    xr_guest_store(m,a,4,status);xr_guest_store(m,a+4,4,info);
}
XrNtStatus xr_nt_guest_open(XrNt *nt,XrMemory *m,uint32_t out,uint32_t attrs,uint32_t io,unsigned access,unsigned disposition){
    if(!out||!io||!attrs||!xr_ram_span(m,out,4)||!xr_ram_span(m,io,8)||!xr_ram_span(m,attrs,12))return XR_NT_INVALID_PARAMETER;
    uint64_t root,name,len,max,buffer;
    XrNtStatus r=XR_NT_INVALID_PARAMETER;
    if(disposition!=XR_FILE_OPEN){r=XR_NT_NOT_SUPPORTED;goto finish;}
    if(!le(m,attrs,4,&root)||!le(m,attrs+4,4,&name)||!name||!xr_ram_span(m,(uint32_t)name,8))goto finish;
    if(root){r=XR_NT_NOT_SUPPORTED;goto finish;}
    if(!le(m,(uint32_t)name,2,&len)||!le(m,(uint32_t)name+2,2,&max)||!le(m,(uint32_t)name+4,4,&buffer)||!buffer||!len||len>max||len>=1024)goto finish;
    char path[1024];if(!xr_memory_read(m,(uint32_t)buffer,path,(size_t)len)||memchr(path,0,(size_t)len))goto finish;
    path[len]=0;XrHandle h;r=xr_nt_create_file(nt,path,access,disposition,&h);
    if(r==XR_NT_OK)xr_guest_store(m,out,4,h);
finish:
    /* Information (FILE_OPENED/CREATED etc.) is not inferred from disposition;
     * this reduced bridge supports open-existing only. */
    iosb(m,io,r,r==XR_NT_OK?1u:0u);return r;
}
XrNtStatus xr_nt_guest_transfer(XrNt *nt,XrMemory *m,XrHandle h,uint32_t io,uint32_t buffer,uint32_t n,uint32_t offset,bool write){
    if(!io||!xr_ram_span(m,io,8))return XR_NT_INVALID_PARAMETER;
    void *p=n&&buffer?xr_ram_span(m,buffer,n):NULL;uint64_t raw;int64_t off;size_t done=0;XrNtStatus r;
    if((n&&!p)||(offset&&!le(m,offset,8,&raw)))r=XR_NT_INVALID_PARAMETER;
    else {if(offset)memcpy(&off,&raw,sizeof off);r=write?xr_nt_write_file(nt,h,p,n,offset?&off:NULL,&done):xr_nt_read_file(nt,h,p,n,offset?&off:NULL,&done);}
    iosb(m,io,r,(uint32_t)done);return r;
}
XrNtStatus xr_nt_guest_wait(XrNt *nt,XrMemory *m,uint32_t object,bool keyed,uint32_t timeout){
    uint64_t raw;int64_t t;if(timeout){if(!le(m,timeout,8,&raw))return XR_NT_INVALID_PARAMETER;memcpy(&t,&raw,sizeof t);}
    return keyed?xr_ke_wait_for_single_object(nt,object,timeout?&t:NULL):xr_nt_wait(nt,object,timeout?&t:NULL);
}
static XrNtStatus object_path(XrMemory *m,uint32_t attrs,char path[1024]){
    uint64_t root,name,len,max,buffer;
    if(!attrs||!xr_ram_span(m,attrs,12)||!le(m,attrs,4,&root)||!le(m,attrs+4,4,&name))return XR_NT_INVALID_PARAMETER;
    if(root)return XR_NT_NOT_SUPPORTED;
    if(!name||!xr_ram_span(m,(uint32_t)name,8)||!le(m,(uint32_t)name,2,&len)||!le(m,(uint32_t)name+2,2,&max)||!le(m,(uint32_t)name+4,4,&buffer)||!buffer||!len||len>max||len>=1024)return XR_NT_INVALID_PARAMETER;
    if(!xr_ram_span(m,(uint32_t)buffer,(size_t)len)||!xr_memory_read(m,(uint32_t)buffer,path,(size_t)len)||memchr(path,0,(size_t)len))return XR_NT_INVALID_PARAMETER;
    path[len]=0;return XR_NT_OK;
}
XrNtStatus xr_nt_guest_attributes(XrNt *nt,XrMemory *m,uint32_t attrs,uint32_t info){
    if(!info||!xr_ram_span(m,info,56))return XR_NT_INVALID_PARAMETER;
    char path[1024];XrNtStatus st=object_path(m,attrs,path);if(st)return st;
    XrFileAttributes a;st=xr_nt_query_attributes(nt,path,&a);if(st)return st;
    const uint64_t fields[]={a.creation,a.access,a.write,a.change,a.allocation,a.size};
    for(unsigned i=0;i<6;i++)xr_guest_store(m,info+8*i,8,fields[i]);
    xr_guest_store(m,info+48,4,a.attributes);xr_guest_store(m,info+52,4,0);return XR_NT_OK;
}
XrNtStatus xr_nt_guest_delete(XrNt *nt,XrMemory *m,uint32_t attrs){
    char path[1024];XrNtStatus st=object_path(m,attrs,path);return st?st:xr_nt_delete_file(nt,path);
}
