/* Optional unicast mirror. Only the worker touches sockets. No network
 * receive path and no backpressure on a guest holding the log lock. */
#include "xr_lan.h"
#include "xr_cafe_platform.h"
#include "xr_telemetry.h"
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

enum { CAP=256, PAYLOAD=1152, PORT=44052 };
typedef struct {unsigned len;char text[PAYLOAD];} Packet;
static struct {
    Packet *queue;
    struct sockaddr_in addr;
    XrThread *worker;
    const _Atomic uint32_t *guest;
    atomic_uint head,tail,dropped,presented,loops,audio;
    _Atomic(const char *) io;
    _Atomic(const char *) phase;
    atomic_bool stop;
} lan;

/* Single producer serialized by the telemetry lock. Drop whole lines
 * on overflow. Long records are split in sequence for reassembly. */
void xr_lan_record(const char *line,size_t bytes){
    if(!lan.queue)return;
    unsigned head=atomic_load(&lan.head),tail=atomic_load(&lan.tail);
    unsigned parts=(bytes+PAYLOAD-1)/PAYLOAD;
    if(parts>CAP-(head-tail)){atomic_fetch_add(&lan.dropped,1);return;}
    for(unsigned i=0;i<parts;i++){
        Packet *p=&lan.queue[(head+i)%CAP];
        size_t n=bytes>PAYLOAD?PAYLOAD:bytes;
        memcpy(p->text,line,n);p->len=n;line+=n;bytes-=n;
    }
    atomic_store(&lan.head,head+parts);
}
void xr_lan_frame(unsigned presented,const char *phase){
    if(!lan.queue)return;
    atomic_store(&lan.presented,presented);
    atomic_store(&lan.phase,phase);
}
/* Independent counters remain readable even when the log lock is held. */
void xr_lan_loop(void){if(lan.queue)atomic_fetch_add_explicit(&lan.loops,1,memory_order_relaxed);}
void xr_lan_audio(void){if(lan.queue)atomic_fetch_add_explicit(&lan.audio,1,memory_order_relaxed);}
void xr_lan_io(const char *phase){if(lan.queue)atomic_store(&lan.io,phase);}
static int sender(void *unused){
    (void)unused;
    int fd=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
    unsigned consecutive=0,reopens=0;
    unsigned seq=0,failed=0;
    uint64_t next=0,start=xr_monotonic_ns();
    for(;;){
        char buf[1280];
        uint64_t now=xr_monotonic_ns();
        int n=snprintf(buf,sizeof buf,"XR1 %u ",seq);
        unsigned tail=atomic_load(&lan.tail);
        if(fd<0){
            if(atomic_load(&lan.stop))break;
            xr_sleep_ns(250000000);
            fd=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
            if(fd>=0)reopens++;
            continue;
        }
        if(xr_lan_due(now,&next)){
            n+=snprintf(buf+n,sizeof buf-n,"telemetry=lan_alive presented=%u phase=%s guest_last_va=%08x dropped=%u send_errors=%u loops=%u audio=%u io=%s uptime_s=%u reopens=%u backlog=%u\n",
                atomic_load(&lan.presented),atomic_load(&lan.phase),atomic_load(lan.guest),
                atomic_load(&lan.dropped),failed,atomic_load(&lan.loops),atomic_load(&lan.audio),
                atomic_load(&lan.io),(unsigned)((now-start)/1000000000ull),reopens,atomic_load(&lan.head)-tail);
        }else if(tail!=atomic_load(&lan.head)){
            Packet *p=&lan.queue[tail%CAP];
            memcpy(buf+n,p->text,p->len);n+=p->len;
            atomic_store(&lan.tail,tail+1);
        }else{
            if(atomic_load(&lan.stop))break;
            xr_sleep_ns(5000000);continue;
        }
        if(sendto(fd,buf,n,MSG_DONTWAIT,(struct sockaddr *)&lan.addr,sizeof lan.addr)!=n){
            failed++;
            if(++consecutive>=8){
                close(fd);
                fd=-1;
                consecutive=0;
            }
        }else consecutive=0;
        seq++;
    }
    if(fd>=0)close(fd);
    return 0;
}
void xr_lan_start(const char *path,const _Atomic uint32_t *guest){
    FILE *f=fopen(path,"r");if(!f)return;
    char ip[32]={0};int ok=fgets(ip,sizeof ip,f)!=NULL;fclose(f);
    ip[strcspn(ip,"\r\n")]=0;
    unsigned a,b,c,d;char extra;
    if(!ok||sscanf(ip,"%3u.%3u.%3u.%3u%c",&a,&b,&c,&d,&extra)!=4||
       b>255||c>255||d==0||d>=255||
       !(a==10||(a==172&&b>=16&&b<=31)||(a==192&&b==168)||(a==127&&!b&&!c&&d==1))){
        xr_telemetry_note("telemetry=lan_debug invalid_ip=1");return;
    }
    lan.addr.sin_family=AF_INET;lan.addr.sin_port=htons(PORT);
    lan.addr.sin_addr.s_addr=htonl((a<<24)|(b<<16)|(c<<8)|d);
    atomic_store(&lan.head,0);atomic_store(&lan.tail,0);atomic_store(&lan.dropped,0);
    atomic_store(&lan.stop,false);lan.guest=guest;
    atomic_store(&lan.io,"idle");atomic_store(&lan.loops,0);atomic_store(&lan.audio,0);
    lan.queue=calloc(CAP,sizeof(Packet));
    if(lan.queue){
        xr_lan_frame(0,"boot");
        lan.worker=xr_thread_start(sender,NULL,65536,16);
        if(!lan.worker){free(lan.queue);lan.queue=NULL;}
    }
    xr_telemetry_note("telemetry=lan_debug worker=%u port=%u",(unsigned)(lan.worker!=NULL),PORT);
}
void xr_lan_stop(void){
    if(!lan.worker)return;
    atomic_store(&lan.stop,true);
    if(xr_thread_join(&lan.worker,NULL)){free(lan.queue);lan.queue=NULL;}
}
