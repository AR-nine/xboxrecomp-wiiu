/* Bounded OHCI general TD executor and one USB XID device, adapted from
 * upstream src/usb/ohci.c and usb_gamepad.c. No isochronous transfer support. */
#include "xr_boot.h"
#include "xr_ohci.h"
#include "xr_telemetry.h"
#include <stdlib.h>
#include <string.h>
enum {REV=0,CTL=4,CMD=8,STS=12,IEN=16,IDS=20,HCCA=24,
      PERIOD=28,CHED=32,CUR=36,BHED=40,BUR=44,DONE=48,FI=52,FR=56,FN=60,
      PS=64,LS=68,RHA=72,RHB=76,RHS=80,PORT=84};
enum {WDH=2,SF=4,UE=16,FNO=32,RHSC=64,MIE=0x80000000u,
      CCS=1,PES=2,PSS=4,PPS=0x100,CSC=0x10000,PESC=0x20000,PRSC=0x100000,
      CC_OK=0,CC_STALL=4,CC_NO_DEVICE=5,CC_UNDERRUN=9,CC_BUFFER=12};
typedef struct {struct XrOhci *owner;OSMutex lock;uint32_t reg[25];uint64_t frame_ns;
    unsigned index,trace,requests,reports,errors;uint32_t done_pending;
    bool attached,control_active,control_in;uint8_t address,configuration,pending_address,pending_config;
    uint8_t response[64];unsigned length,sent,expected;bool set_address,set_config;
    XrXidInput input;void *context;
} Controller;
struct XrOhci {XrMemory *m;Controller hc[2],aux; /* aux belongs to hc[0].lock */};
static const uint8_t device_desc[]={18,1,0x10,1,0,0,0,8,0x5e,4,0x89,2,0x21,1,0,0,0,1};
static const uint8_t config_desc[]={9,2,32,0,1,1,0,0x80,50,9,4,0,0,2,0x58,0x42,0,0,
                                  7,5,0x81,3,32,0,4,7,5,2,3,32,0,4};
static const uint8_t xid_desc[]={16,0x42,0,1,1,2,20,6,255,255,255,255,255,255,255,255};
static uint16_t le16(const uint8_t *p){return (uint16_t)(p[0]|p[1]<<8);}
static uint32_t le32(const uint8_t *p){return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static void put32(uint8_t *p,uint32_t v){for(unsigned i=0;i<4;i++)p[i]=(uint8_t)(v>>(8*i));}
/* Both RAM aliases name the same physical bytes here. Reject MMIO, address
 * wrap before touching any guest DMA structure; CPU virtual NULL is not used. */
static bool dma_address(uint32_t a,size_t n){
    if(a>=0x80000000u&&a<0x84000000u)a-=0x80000000u;
    return a<XR_RAM_BYTES&&n<=XR_RAM_BYTES-a;
}
/* Bus addresses are physical, including the Xbox kernel's low-page
 * DMA arena. Use the physical alias so CPU virtual NULL stays protected. */
static uint32_t bus_va(uint32_t a){return a<XR_RAM_BYTES?a|0x80000000u:a;}
static bool dma_read(Controller *h,uint32_t a,void *p,size_t n){return dma_address(a,n)&&xr_memory_ram_read(h->owner->m,bus_va(a),p,n);}
static bool dma_write(Controller *h,uint32_t a,const void *p,size_t n){return dma_address(a,n)&&xr_memory_ram_write(h->owner->m,bus_va(a),p,n);}
static bool dword(Controller *h,uint32_t a,uint32_t *v){uint8_t b[4];if(!dma_read(h,a,b,4))return false;*v=le32(b);return true;}
static bool writeword(Controller *h,uint32_t a,uint32_t v){uint8_t b[4];put32(b,v);return dma_write(h,a,b,4);}
static void device_reset(Controller *h){h->address=h->configuration=0;h->control_active=false;h->set_address=h->set_config=false;}
static void reset(Controller *h){
    memset(h->reg,0,sizeof h->reg);h->reg[REV/4]=0x10;h->reg[FI/4]=0x27782edf;
    h->reg[PS/4]=0x3e67;h->reg[LS/4]=0x628;h->reg[RHA/4]=0x202;
    h->reg[PORT/4]=h->reg[PORT/4+1]=PPS;h->frame_ns=xr_monotonic_ns();h->done_pending=0;device_reset(h);
    if(!h->index&&h->owner->aux.attached){
        device_reset(&h->owner->aux);
        h->reg[PORT/4+1]|=CCS|CSC;h->reg[STS/4]|=RHSC;
    }
    if(h->attached){h->reg[PORT/4]|=CCS|CSC;h->reg[STS/4]|=RHSC;}
}
static void report(Controller *h,uint8_t p[20]){
    memset(p,0,20);p[1]=20;
    if(h->input&&!h->input(h->context,p)){memset(p,0,20);p[1]=20;}
    p[0]=0;p[1]=20;
}
static void log_report(Controller *h,const uint8_t p[20]){
    if(h->reports++<8||p[2]||p[4]){
        if(h->reports<=8||!(h->reports&63))
            xr_telemetry_note("telemetry=xid_input hc=%u report=%u digital=%02x a=%u b=%u lt=%u rt=%u",h->index,h->reports,p[2],p[4],p[5],p[10],p[11]);
    }
}
static void answer(Controller *h,const uint8_t *data,unsigned n){
    if(n>h->expected)n=h->expected;
    if(n)memcpy(h->response,data,n);
    h->length=n;
}
static bool setup(Controller *h,const uint8_t s[8]){
    unsigned type=s[0],req=s[1],val=le16(s+2),index=le16(s+4);
    h->control_active=false;h->control_in=(type&0x80)!=0;
    h->expected=le16(s+6);h->length=h->sent=0;h->set_address=h->set_config=false;
    if(h->requests++<40)xr_telemetry_note("telemetry=xid_setup type=%02x req=%02x value=%04x index=%04x length=%u",type,req,val,index,h->expected);
    uint8_t data[20]={0};bool ok=false;
    if(type==0x80&&req==6){
        if(val==0x100){answer(h,device_desc,sizeof device_desc);ok=true;}
        if(val==0x200){answer(h,config_desc,sizeof config_desc);ok=true;}
    }else if(type==0&&req==5&&val<=127&&!index&&!h->expected){h->set_address=true;h->pending_address=val;ok=true;}
    else if(type==0&&req==9&&val<=1&&!index&&!h->expected){h->set_config=true;h->pending_config=val;ok=true;}
    else if(type==0x80&&req==8){data[0]=h->configuration;answer(h,data,1);ok=true;}
    else if((type==0x80||type==0x81||type==0x82)&&req==0){answer(h,data,2);ok=true;}
    else if(type==0x81&&req==10&&!index){answer(h,data,1);ok=true;}
    else if(type==1&&req==11&&!val&&!index&&!h->expected)ok=true;
    else if(type==2&&req==1&&!val&&!h->expected)ok=true; /* CLEAR_FEATURE ENDPOINT_HALT */
    else if(type==0xc1&&req==6&&val==0x4200&&!index){answer(h,xid_desc,sizeof xid_desc);ok=true;}
    else if(type==0xc1&&req==1&&!index&&(val==0x100||val==0x200)){
        unsigned n=val==0x100?20:6;memset(data,255,n);data[0]=0;data[1]=n;if(n==20)data[3]=0;
        answer(h,data,n);ok=true;
    }else if(type==0xa1&&req==1&&!index&&(val==0x100||val==0)){
        report(h,data);answer(h,data,20);log_report(h,data);ok=true;
    }else if(type==0x21&&req==9&&!index&&(val==0x200||val==0)&&h->expected==6)ok=true; /* XID output report */
    h->control_active=ok;
    if(!ok)xr_telemetry_note("telemetry=xid_stall type=%02x req=%02x value=%04x",type,req,val);
    return ok;
}
extern void hal_input_xid_rumble(unsigned,uint16_t,uint16_t) __attribute__((weak));
static void motor(Controller *h,const uint8_t *p){
    if(!p[0]&&p[1]==6&&hal_input_xid_rumble)
        hal_input_xid_rumble(h->index,le16(p+2),le16(p+4));
}
static void status_stage(Controller *h){
    if(!h->control_in&&h->expected==6&&h->sent==6)motor(h,h->response);
    if(h->set_address){h->address=h->pending_address;xr_telemetry_note("telemetry=xid_address address=%u",h->address);}
    if(h->set_config){h->configuration=h->pending_config;xr_telemetry_note("telemetry=xid_configuration value=%u",h->configuration);}
    h->control_active=false;h->set_address=h->set_config=false;
}
/* OHCI CBP/BE can name two noncontiguous pages. Validate both fragments
 * before any transfer. Never use guest-controlled arithmetic as host pointer. */
typedef struct {uint32_t a,b;unsigned first,len;} Buffer;
static bool buffer(Controller *h,uint32_t cbp,uint32_t be,bool write,Buffer *out){
    *out=(Buffer){0};if(!cbp)return true;
    if(!dma_address(cbp,1)||!dma_address(be,1))return false;
    out->a=cbp;
    if((cbp&~4095u)==(be&~4095u)){if(be<cbp)return false;out->len=out->first=be-cbp+1;}
    else {out->first=4096-(cbp&4095);out->b=be&~4095u;out->len=out->first+(be&4095)+1;}
    unsigned flags=write?XR_ACCESS_WRITE:XR_ACCESS_READ;
    return xr_memory_access(h->owner->m,bus_va(cbp),out->first,flags)&&
        (out->len==out->first||xr_memory_access(h->owner->m,bus_va(out->b),out->len-out->first,flags));
}
static bool transfer(Controller *h,const Buffer *b,uint8_t *p,unsigned n,bool in){
    if(n>b->len)return false;
    unsigned first=n<b->first?n:b->first;
    if(first&&!(in?dma_write(h,b->a,p,first):dma_read(h,b->a,p,first)))return false;
    return n==first||(in?dma_write(h,b->b,p+first,n-first):dma_read(h,b->b,p+first,n-first));
}
static unsigned execute(Controller *h,uint32_t ed,uint32_t info,uint32_t cbp,uint32_t be,uint32_t *next_cbp,unsigned *packets){
    unsigned ep=(ed>>7)&15,dir=(ed>>11)&3,dp=dir?dir:((info>>19)&3),mps=(ed>>16)&2047;
    *next_cbp=cbp;*packets=0;
    /* A guest may enumerate only the first root hub. EP0 and interrupt
     * endpoints use the selected port device, TDs still retire on its hub. */
    Controller *aux=&h->owner->aux;
    if(!h->index&&aux->attached&&(h->reg[PORT/4+1]&PES)&&(ed&127)==aux->address)
        h=aux;
    else if(!h->attached||!(h->reg[PORT/4]&PES)||(ed&127)!=h->address)return CC_NO_DEVICE;
    if(dp>2||!mps||(ed&0x8000))return CC_STALL;
    Buffer b;if(!buffer(h,cbp,be,dp==2,&b))return CC_BUFFER;
    unsigned n=0;uint8_t data[64];
    if(dp==0){
        if(ep||b.len!=8||!transfer(h,&b,data,8,false))return CC_BUFFER;
        /* A USB SETUP can succeed even when the requested data stage stalls. */
        setup(h,data);n=8;
    }else if(ep==0){
        if(!h->control_active)return CC_STALL;
        if(!b.len&&((dp==2)!=h->control_in)){
            if(!h->control_in&&h->sent!=h->expected)return CC_STALL;
            status_stage(h);
        }else if(dp==2&&h->control_in){
            n=h->length-h->sent;if(n>b.len)n=b.len;
            if(n&&!transfer(h,&b,h->response+h->sent,n,true))return CC_BUFFER;
            h->sent+=n;
        }else if(dp==1&&!h->control_in){
            if(b.len>h->expected-h->sent||b.len>sizeof data||!transfer(h,&b,data,b.len,false))return CC_BUFFER;
            if(h->expected==6)memcpy(h->response+h->sent,data,b.len);
            h->sent+=b.len;n=b.len;
        }else return CC_STALL;
    }else if(ep==1&&dp==2&&h->configuration){
        if(b.len<20)return CC_UNDERRUN;
        report(h,data);if(!transfer(h,&b,data,20,true))return CC_BUFFER;n=20;log_report(h,data);
    }else if(ep==2&&dp==1&&h->configuration){
        if(b.len!=6||!transfer(h,&b,data,6,false))return CC_STALL;
        motor(h,data);n=6;
    }else return CC_STALL;
    *next_cbp=n>=b.len?0:(n<b.first?b.a+n:b.b+n-b.first);
    *packets=n?(n+mps-1)/mps:1;
    /* A short IN with rounding clear reports underrun, never fake full length. */
    if(dp==2&&n<b.len&&!(info&(1u<<18)))return CC_UNDERRUN;
    return CC_OK;
}
static void walk(Controller *h,uint32_t ed,unsigned *budget){
    for(unsigned ei=0;ed&&ei<64&&*budget;ei++){
        uint8_t e[16];if((ed&15)||!dma_read(h,ed,e,16)){h->reg[STS/4]|=UE;return;}
        uint32_t flags=le32(e),tail=le32(e+4)&~15u,head=le32(e+8),next_ed=le32(e+12)&~15u;
        if(!(flags&0x4000)&&!(flags&0x8000)&&!(head&1)){
            while((head&~15u)!=tail&&*budget){
                uint32_t td=head&~15u;uint8_t t[16];--*budget;
                if(!td||!dma_read(h,td,t,16)||!xr_memory_access(h->owner->m,bus_va(td),16,XR_ACCESS_WRITE)||
                   !xr_memory_access(h->owner->m,bus_va(ed+8),4,XR_ACCESS_WRITE)){h->reg[STS/4]|=UE;return;}
                uint32_t info=le32(t),cbp=le32(t+4),next=le32(t+8)&~15u,be=le32(t+12),new_cbp;
                if(next==td||td==ed){h->reg[STS/4]|=UE;return;}
                unsigned packets=0,cc=execute(h,flags,info,cbp,be,&new_cbp,&packets);
                unsigned toggle=(info>>24)&3,carry=toggle>=2?toggle&1:(head>>1)&1;
                if(cc==CC_OK)carry^=packets&1;
                put32(t,(info&0x0fffffffu)|(cc<<28));put32(t+4,new_cbp);put32(t+8,h->done_pending);
                head=next|(carry<<1)|(cc?1u:0u);
                if(!dma_write(h,td,t,16)||!writeword(h,ed+8,head)){h->reg[STS/4]|=UE;return;}
                h->done_pending=td;if(cc){if(h->errors++<24)xr_telemetry_note("telemetry=xid_td_error cc=%u ed=%08x td=%08x info=%08x cbp=%08x be=%08x flags=%08x",cc,ed,td,info,cbp,be,flags);break;}
                /* One interrupt transaction per endpoint per scheduler pass. */
                if(((flags>>7)&15)!=0)break;
            }
        }
        if(next_ed==ed){h->reg[STS/4]|=UE;return;}ed=next_ed;
    }
}
static void publish(Controller *h){
    uint32_t a=h->reg[HCCA/4];if(!h->done_pending||(h->reg[STS/4]&WDH))return;
    if(!a||!writeword(h,a+0x84,h->done_pending)){h->reg[STS/4]|=UE;return;}
    h->reg[DONE/4]=h->done_pending;h->done_pending=0;h->reg[STS/4]|=WDH;
}
static void tick(Controller *h){
    uint64_t now=xr_monotonic_ns();
    if((h->reg[CTL/4]&0xc0)!=0x80){h->frame_ns=now;return;}
    uint64_t elapsed=(now-h->frame_ns)/1000000;
    if(!elapsed)return;
    h->frame_ns+=elapsed*1000000;uint32_t old=h->reg[FN/4];
    h->reg[FN/4]=(old+elapsed)&0xffff;
    h->reg[STS/4]|=SF;if(elapsed>0xffffu-old)h->reg[STS/4]|=FNO;
    uint32_t a=h->reg[HCCA/4];
    if(a){uint8_t b[2]={(uint8_t)h->reg[FN/4],(uint8_t)(h->reg[FN/4]>>8)};
        if(!dma_address(a,256)||!dma_write(h,a+0x80,b,2)){h->reg[STS/4]|=UE;return;}}
    if(!h->attached)return;
    unsigned budget=128;
    if(h->reg[CTL/4]&0x10){walk(h,h->reg[CHED/4],&budget);h->reg[CMD/4]&=~2u;}
    if(h->reg[CTL/4]&0x20){walk(h,h->reg[BHED/4],&budget);h->reg[CMD/4]&=~4u;}
    /* Advance elapsed slots, visiting each at most once even after a long host delay.
     * De-duplicate identical heads within this pass. */
    if(a&&(h->reg[CTL/4]&4)){
        uint32_t seen[32];unsigned count=0,steps=elapsed>32?32:(unsigned)elapsed;
        for(unsigned i=0;i<steps&&budget;i++){uint32_t ed;if(!dword(h,a+4*((old+i+1)&31),&ed)){h->reg[STS/4]|=UE;break;}
            ed&=~15u;if(!ed)continue;bool duplicate=false;for(unsigned j=0;j<count;j++)if(seen[j]==ed)duplicate=true;
            if(!duplicate){seen[count++]=ed;walk(h,ed,&budget);}}
    }
    publish(h);
}
static bool access_ok(uint32_t off,unsigned n){return (n==1||n==2||n==4)&&!(off&(n-1))&&off<4096&&n<=4096-off;}
static bool rd(void *ctx,uint32_t off,unsigned n,uint64_t *v){
    Controller *h=ctx;if(!v||!access_ok(off,n))return false;
    OSLockMutex(&h->lock);tick(h);uint32_t a=off&~3u,w=a/4<25?h->reg[a/4]:0;
    if(a==IDS)w=h->reg[IEN/4];
    if(a==FR&&(h->reg[CTL/4]&0xc0)==0x80){
        uint32_t fi=h->reg[FI/4]&0x3fff;
        uint64_t ns=xr_monotonic_ns()-h->frame_ns;if(ns>1000000)ns=1000000;
        w=fi-(uint32_t)(ns*fi/1000000);
    }
    *v=(w>>(8*(off&3)))&(UINT32_MAX>>(32-8*n));OSUnlockMutex(&h->lock);return true;
}
static bool wr(void *ctx,uint32_t off,unsigned n,uint64_t val){
    Controller *h=ctx;if(!access_ok(off,n))return false;
    OSLockMutex(&h->lock);tick(h);
    uint32_t a=off&~3u,shift=8*(off&3),mask=(UINT32_MAX>>(32-8*n))<<shift,
        v=((uint32_t)val<<shift)&mask,old=a/4<25?h->reg[a/4]:0,next=(old&~mask)|v;
    if(xr_boot_trace_write(h->trace++,48))xr_telemetry_note("telemetry=ohci_write hc=%u offset=%04x val=%08x",h->index,off,(uint32_t)val);
    switch(a){
    case REV:case FR:case FN:case PERIOD:case DONE:break;
    case CMD:
        if(v&1)reset(h);
        else {h->reg[CMD/4]|=v&6;
            if(!h->attached&&(((v&2)&&h->reg[CHED/4])||((v&4)&&h->reg[BHED/4])))h->reg[STS/4]|=UE;}
        break;
    case STS:
        if((v&WDH)&&(old&WDH)){uint32_t hcca=h->reg[HCCA/4];if(hcca)writeword(h,hcca+0x84,0);h->reg[DONE/4]=0;}
        h->reg[STS/4]&=~v;break;
    case IEN:
        h->reg[IEN/4]|=v;
        if((v&RHSC)&&((h->reg[PORT/4]|h->reg[PORT/4+1])&0x1f0000u))h->reg[STS/4]|=RHSC;
        break;
    case IDS:h->reg[IEN/4]&=~v;break;
    case HCCA:h->reg[HCCA/4]=next&~255u;break;
    case CHED:case CUR:case BHED:case BUR:h->reg[a/4]=next&~15u;break;
    case RHA:h->reg[RHA/4]=(next&~255u)|2;break;
    case RHS:break;
    case PORT:case PORT+4:{
        uint32_t *p=&h->reg[a/4];*p&=~(v&0x1f0000u);
        if(v&1){if(*p&PES)*p|=PESC;*p&=~PES;}
        if((v&2)&&(*p&CCS))*p|=PES;
        if((v&4)&&(*p&PES))*p|=PSS;
        if(v&8)*p&=~PSS;
        if((v&16)&&(*p&CCS)){
            Controller *dev=a==PORT?h:&h->owner->aux;
            *p|=PES|PRSC;device_reset(dev);
            xr_telemetry_note("telemetry=xid_port_reset hc=%u hub=%u port=%u",dev->index,h->index,(a-PORT)/4);
        }
        if(!(h->reg[RHA/4]&0x200)){if(v&0x100)*p|=PPS;if(v&0x200)*p&=~(PPS|PES);}
        if(*p&0x1f0000u)h->reg[STS/4]|=RHSC;
        break;}
    default:if(a/4<25&&a<PORT)h->reg[a/4]=next;break;
    }
    OSUnlockMutex(&h->lock);return true;
}
XrOhci *xr_ohci_create(XrMemory *m){
    if(!m||!m->ram||m->ohci0.ctx||m->ohci1.ctx)return NULL;
    XrOhci *o=xr_boot_calloc("ohci",1,sizeof *o);if(!o)return NULL;o->m=m;
    for(unsigned i=0;i<2;i++){Controller *h=&o->hc[i];h->owner=o;h->index=i;OSInitMutex(&h->lock);reset(h);
        xr_memory_bind_device(m,i?XR_MMIO_OHCI1:XR_MMIO_OHCI0,(XrMmioDevice){h,rd,wr});}
    return o;
}
bool xr_ohci_attach_gamepad(XrOhci *o,XrXidInput input,void *context){
    if(!o||!input)return false;
    Controller *h=&o->hc[0];OSLockMutex(&h->lock);
    h->attached=true;h->input=input;h->context=context;device_reset(h);
    h->reg[PORT/4]|=CCS|CSC|PPS;h->reg[STS/4]|=RHSC;OSUnlockMutex(&h->lock);
    xr_telemetry_note("telemetry=xid_connected hc=0 port=0 address=0");return true;
}
bool xr_ohci_attach_second(XrOhci *o,XrXidInput input,void *context){
    if(!o||!input)return false;
    Controller *h=&o->hc[1];OSLockMutex(&h->lock);
    if(!h->attached){
        h->input=input;h->context=context;h->attached=true;device_reset(h);
        xr_telemetry_note("telemetry=xid_connected hc=1 port=0 address=0 hub=1 irq=9");
        h->reg[PORT/4]|=CCS|CSC|PPS;h->reg[STS/4]|=RHSC;
    }
    OSUnlockMutex(&h->lock);return true;
}
/* Select once, after the guest has started its USB stack. An unconfigured
 * OHCI1 has no ISR, so use the free port of the primary hub in that case.
 * Do not acknowledge RHSC on behalf of the guest or invent an address. */
bool xr_ohci_hotplug_second(XrOhci *o,XrXidInput input,void *context){
    if(!o||!input)return false;
    Controller *second=&o->hc[1],*h=&o->hc[0],*d=&o->aux;
    OSLockMutex(&second->lock);
    bool ready=second->attached||((second->reg[CTL/4]&0xc0)==0x80&&second->reg[HCCA/4]);
    OSUnlockMutex(&second->lock);
    if(ready)return xr_ohci_attach_second(o,input,context);
    OSLockMutex(&h->lock);
    if(!h->configuration||!h->address||(h->reg[CTL/4]&0xc0)!=0x80){
        OSUnlockMutex(&h->lock);return false;
    }
    if(!d->attached){
        d->owner=o;d->index=1;d->attached=true;d->input=input;d->context=context;device_reset(d);
        h->reg[PORT/4+1]|=CCS|CSC|PPS;
        h->reg[STS/4]|=RHSC;
        xr_telemetry_note("telemetry=xid_connected hc=1 hub=0 port=1 irq=1 enable=%08x",h->reg[IEN/4]);
    }
    OSUnlockMutex(&h->lock);return true;
}
void xr_ohci_destroy(XrOhci *o){if(!o)return;for(unsigned i=0;i<2;i++)xr_memory_bind_device(o->m,i?XR_MMIO_OHCI1:XR_MMIO_OHCI0,(XrMmioDevice){0});free(o);}
void xr_ohci_tick(XrOhci *o){if(!o)return;for(unsigned i=0;i<2;i++){Controller *h=&o->hc[i];OSLockMutex(&h->lock);tick(h);OSUnlockMutex(&h->lock);}}
bool xr_ohci_irq_pending(XrMemory *m,unsigned vector){
    if(!m||(vector!=1&&vector!=9))return false;
    XrMmioDevice *d=vector==1?&m->ohci0:&m->ohci1;
    if(d->read!=rd||!d->ctx)return false;
    Controller *h=d->ctx;OSLockMutex(&h->lock);tick(h);
    uint32_t en=h->reg[IEN/4];bool pending=(en&MIE)&&(en&h->reg[STS/4]&~MIE);
    OSUnlockMutex(&h->lock);return pending;
}
