#include "xr_nv2a_walk_internal.h"
#include "xr_ram_scalar.h"
#include "xr_indexed_draw.h"
#include "../ports/nv2a/nv2a_state.h"
/* Diagnostic builds can stamp the producing PC alongside FIFO writes.
 * Report the original physical header, even in a CPU1 snapshot. */
extern void xr_pb_origin(unsigned address,unsigned called,unsigned first) __attribute__((weak));
static bool valid(uint32_t a,uint32_t lo,uint32_t hi){return !(a&3)&&a>=lo&&a<hi;}
static inline XrPbResult fetch(XrMemory *m,const uint8_t *ram,uint32_t *get,uint32_t lo,uint32_t hi,uint32_t budget,uint32_t *n,uint32_t *word){
    if(*n>=budget)return XR_PB_LIMIT;
    if(!valid(*get,lo,hi))return XR_PB_BAD_ADDRESS;
    if(ram&&*get<XR_KERNEL_DATA_BASE)*word=(uint32_t)xr_ram_scalar_read(ram+*get,4);
    else{
        uint64_t v;
        if(!xr_guest_load(m,*get,4,&v))return XR_PB_BAD_ADDRESS;
        *word=(uint32_t)v;
    }
    *get+=4;(*n)++;return XR_PB_DONE;
}
XrPbResult xr_nv2a_walk_streams(NV2AState *d,XrMemory *mem,uint32_t lo,uint32_t hi,
    uint32_t get,uint32_t put,uint32_t budget,uint32_t *words,bool relative,
    XrNv2aMethodSink owner,XrNv2aPacketSink stream,XrNv2aPacketSink state,XrNv2aLinearCheck check,XrNv2aDrawSink draw){
    uint32_t origin=0,n=0,ret=0;bool called=false;XrPbResult r=XR_PB_DONE;
    if(!d||!mem||lo>=hi||hi>XR_RAM_BYTES||((lo|hi|get|put)&3)||get<lo||get>hi||put<lo||put>hi||!xr_memory_access(mem,lo,hi-lo,XR_ACCESS_READ)){r=XR_PB_BAD_ADDRESS;goto end;}
    /* Only the synchronous executor guarantees ownership of the checked,
     * contiguous physical range. Keep arbitrary sinks and live exports scalar. */
    const uint8_t *ram=owner&&d->method_sink==owner?mem->ram:NULL;
    /* A synchronizing prefix (including a jump over padding) must
     * finish before copying the tail. Never speculate across CALL or
     * acknowledge a query/notify whose result is still pending. Cap the
     * extra work even in a malicious loop of branches or semaphores. */
    unsigned retries=ram&&d->queue&&check?2:0;
try_release:
    if(ram&&d->queue&&check&&put>get&&put<=XR_KERNEL_DATA_BASE&&
       put-get>=32&&(put-get)/4<=budget-n){
        const uint8_t *copy=xr_nv2a_snapshot(d,ram+get,put-get);
        if(copy&&check(copy,put-get)){
            /* No branches or embedded writes. Rebase within the snapshot
             * without ever forming a pointer before its allocation. */
            xr_nv2a_snapshot_ready(d,ram,put,relative?put:hi,check);
            origin=get;retries=0;ram=copy;put-=get;get=lo=0;hi=put;
        }
    }
    while(get!=put||called){uint32_t w;r=fetch(mem,ram,&get,lo,hi,budget,&n,&w);if(r)break;
        /* Try one complete indexed draw without reading through a PUT,
         * budget, branch boundary or live kernel export. Retain the
         * scalar fault position for incomplete and irregular packets. */
        bool native=w==XR_NATIVE_MESH_TAG||xr_batch_tag(w);
        /* At ring wrap, GET can exceed PUT. The tail remains a
         * bounded command interval up to hi, just like a CALL body.
         * draw() validates the grammar and will not eat JUMP/RETURN. */
        if((native || (w==0x417fcu && (called||get!=put))) && ram && draw && get<XR_KERNEL_DATA_BASE){
            uint32_t last=!called&&get<=put?put:hi;
            if(last>XR_KERNEL_DATA_BASE)last=XR_KERNEL_DATA_BASE;
            unsigned avail=(last-get)/4;
            if(avail>budget-n)avail=budget-n;
            if(!native&&avail&&xr_pb_origin)
                xr_pb_origin(origin+get-4,called,avail>=2?xr_draw_word(ram+get+4):0);
            bool ok=true;
            unsigned used=draw(ram+get,avail,native?w:0,&ok);
            if(used){
                get+=used*4;n+=used;
                if(!ok){r=XR_PB_SINK_REJECTED;break;}
                /* Adjacent native commands do not need scalar Kelvin
                 * decode, GET validation or another aperture lookup.
                 * Peek only within the same checked PUT and budget.
                 * Leave invalid tails to fetch for exact fault offsets. */
                if(native&&!called){
                    avail-=used;
                    while(avail>=6){
                        uint32_t tag=xr_draw_word(ram+get);
                        if(tag!=XR_NATIVE_MESH_TAG&&!xr_batch_tag(tag))break;
                        used=draw(ram+get+4,avail-1,tag,&ok);
                        if(!used)break;
                        get+=4*(1+used);n+=1+used;avail-=1+used;
                        if(!ok){r=XR_PB_SINK_REJECTED;goto end;}
                    }
                }
                continue;
            }
        }
        if((w&3)==1||(w&0xe0000003u)==0x20000000u){uint32_t dest=(w&3)==1?w&~3u:w&0x1ffffffcu;if(relative&&dest>=hi-lo){r=XR_PB_BAD_ADDRESS;break;}get=(relative?lo:0)+dest;}
        else if((w&3)==2){if(called){r=XR_PB_BAD_COMMAND;break;}called=true;ret=get;uint32_t dest=w&~3u;if(relative&&dest>=hi-lo){r=XR_PB_BAD_ADDRESS;break;}get=(relative?lo:0)+dest;}
        else if((w&0xffff0003u)==0x00020000u){if(!called){r=XR_PB_BAD_COMMAND;break;}get=ret;called=false;}
        else{uint32_t mode=w&0xe0030003u;if(mode!=0&&mode!=0x40000000u){r=XR_PB_BAD_COMMAND;break;}
            uint32_t count=(w>>18)&0x7ff,sub=(w>>13)&7,method=w&0x1ffc;
            if(count&&(mode==0&&method+4*(count-1)>=0x2000)){r=XR_PB_BAD_COMMAND;break;}
            if(count>(hi-get)/4||(!called&&get<=put&&count>(put-get)/4)){r=XR_PB_BAD_ADDRESS;break;}
            /* The entire payload is within the checked DMA span. Keep
             * reads interleaved with dispatch: a method can write a later
             * word. Preserve precise fault position and the scalar path
             * for short budgets, live exports and arbitrary callbacks. */
            if(ram&&count&&count<=budget-n&&get+4*count<=XR_KERNEL_DATA_BASE){
                uint32_t end=get+4*count,increment=mode?0:4;
                XrNv2aPacketSink packet=mode?stream:state;
                /* A split draw may have just one trailing index, a
                 * color or a UV pair left in this PUT. */
                if(packet&&(count>=(mode?2u:4u)||
                   (method>=0x1800&&method<=0x1818)||
                   (method>=0x1880&&method<0x1b00)||
                   (method>=0x1500&&method<=0x1524))&&
                   packet(sub,method,ram+get,count,d->pgraph.regs+method/4)){
                    n+=count;get=end;
                }else{
                    do{
                        uint32_t value=(uint32_t)xr_ram_scalar_read(ram+get,4);
                        get+=4;n++;
                        if(!xr_nv2a_method(d,sub,method,value)){r=XR_PB_SINK_REJECTED;goto end;}
                        method+=increment;
                    }while(get<end);
                }
                count=0;
            }
            for(uint32_t i=0;i<count;i++){uint32_t v;r=fetch(mem,ram,&get,lo,hi,budget,&n,&v);if(r)goto end;
                if(!xr_nv2a_method(d,sub,method,v)){r=XR_PB_SINK_REJECTED;goto end;}
                if(!mode)method+=4;
            }
        }
        if(get!=put&&!valid(get,lo,hi)){r=XR_PB_BAD_ADDRESS;break;}
        if(retries&&!called&&get<put&&put-get>=32){
            unsigned first=w&0x1ffc;
            /* Only retry after a control transition or a potentially
             * synchronizing method. Revalidate the entire remaining span
             * against the updated subchannel and current guest memory. */
            if((w&3)||(w&0xe0000003u)==0x20000000u||first==0||
               first==0x1d4||first==0x1d8||first==0x17d0||first==0x1d70||
               (w&0xffff0003u)==0x00020000u){
                --retries;
                goto try_release;
            }
        }
    }
end:if(words)*words=n;return r;
}

XrPbResult xr_nv2a_walk(NV2AState *d,XrMemory *m,uint32_t lo,uint32_t hi,uint32_t get,uint32_t put,uint32_t budget,uint32_t *words){return xr_nv2a_walk_streams(d,m,lo,hi,get,put,budget,words,false,NULL,NULL,NULL,NULL,NULL);}
XrPbResult xr_nv2a_walk_dma(NV2AState *d,XrMemory *m,uint32_t lo,uint32_t hi,uint32_t get,uint32_t put,uint32_t budget,uint32_t *words){return xr_nv2a_walk_streams(d,m,lo,hi,get,put,budget,words,true,NULL,NULL,NULL,NULL,NULL);}
