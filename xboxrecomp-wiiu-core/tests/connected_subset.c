#include "xr_pb_exec.h"
#include "xr_stream32.h"
#include "xr_indexed_draw.h"
#include <gx2/utils.h>
#include "hal/nv2a_gx2.h"
#include "xr_telemetry.h"
#include "xr_apu_port.h"
#include "xr_icall.h"
#include "hal/xboxrecomp_adapter.h"
#include "hal/pvideo.h"
#include "hal/input_wiiu.h"
#include "nv2a_backend_common.h"
#include "nv2a_wiiu_vertex.h"
#include "xr_pvideo.h"
#include "xr_pb_writes.h"
#include "apu_xaudio2.h"
#include <whb/proc.h>
#include <whb/sdcard.h>
#include <string.h>
static FILE *report;static unsigned checks,fail;
#define CHECK(x) do{checks++;if(!(x)){fail++;if(report)fprintf(report,"FAIL %d: %s\n",__LINE__,#x);}}while(0)
static XrMemory mem;static uint32_t pos;
static uint32_t word(float f){uint32_t u;memcpy(&u,&f,4);return u;}
static void push(uint32_t w){if(!xr_guest_store(&mem,pos,4,w))fail++;pos+=4;}
static void cmd(uint32_t m,uint32_t p){push((1u<<18)|m);push(p);}
static bool run(void){uint32_t words;return xr_pb_execute(0x4000,0x6000,0x4000,pos,4096,&words)==XR_PB_DONE&&words==(pos-0x4000)/4;}
static int16_t last_pcm[64];static unsigned received;
static int capture(const int16_t *p,int n){memcpy(last_pcm,p,(size_t)n*4);received+=(unsigned)n;return 1;}
static int reject_pcm(const int16_t *p,int n){(void)p;(void)n;return 0;}
static bool guest_fn(XrGuestThread *t,void *ctx){uint64_t a;if(!xr_fs_load(t,0x28,4,&a)||a!=t->kthread)return false;t->frame.eax=*(uint32_t *)ctx;return true;}
static int guest_thread_probe(void *arg){XrGuestThread *t=arg;if(!xr_guest_attach(t,OS_THREAD_SPECIFIC_10))return 0;bool ok=xr_guest_current(OS_THREAD_SPECIFIC_10)==t&&xr_guest_detach(t,OS_THREAD_SPECIFIC_10);return ok;}
static unsigned video_samples;
static bool video_test_sink(void *unused,uint8_t *rgba,unsigned w,unsigned h,unsigned x,unsigned y){
    (void)unused;
    CHECK(w==2&&h==2&&x==0&&y==0);
    CHECK(rgba[0]==0&&rgba[1]==0&&rgba[2]==0&&rgba[3]==255);
    CHECK(rgba[4]==255&&rgba[5]==255&&rgba[6]==255&&rgba[7]==255);
    CHECK(rgba[8]>245&&rgba[9]<10&&rgba[10]<10&&rgba[11]==255);
    video_samples++;return hal_xr_pvideo_submit(NULL,rgba,w,h,x,y);
}
/* Exercise real native submissions in this connected contract. */
static bool use_packets=true;
bool xr_port_native_draws(void){return use_packets;}
typedef struct {
    unsigned calls,prim,count,bytes;
    uint16_t indices[24];
    uint32_t vertices[4*64];
} DrawCapture;
static DrawCapture record;
static void record_draw(const struct nv2a_pb_draw *d){
    record.calls++;
    record.prim=d->prim;record.count=d->idx_count;record.bytes=d->inline_bytes;
    if(!d->inline_data||!record.bytes||record.bytes>sizeof record.vertices||record.count>24){fail++;return;}
    memcpy(record.indices,d->idx,2*record.count);
    memcpy(record.vertices,d->inline_buf,record.bytes);
}
static void compare_runs(NV2AState *gpu){
    static const struct nv2a_pb_backend tap={.on_draw=record_draw};
    for(unsigned kind=0;kind<18;kind++){
        DrawCapture reference={0};
        for(unsigned packet=0;packet<2;packet++){
            use_packets=packet!=0;
            if(!xr_pb_init(&mem,gpu)){fail++;return;}
            nv2a_pb_set_backend(&tap);
            memset(&record,0,sizeof record);
            unsigned prim=kind<12?5+kind%4:(unsigned[]){5,6,8}[kind%3];
            unsigned n=prim==5?3:4;
            pos=kind<8?0x4000:0x5800;
            cmd(0x200,640u<<16);cmd(0x204,480u<<16);
            cmd(0x208,0x128);cmd(0x20c,0x0a000a00);cmd(0x210,0x10000);cmd(0x214,0x200000);
            cmd(0x1760,0x42);cmd(0x176c,0x40);
            cmd(0x17fc,prim);
            for(unsigned v=0;v<n;v++){
                if(kind>=12){
                    cmd(0x194c,0xff007f01u+v*0x010101u);
                    push(0x818c8);push(word(-0.25f*v));push(word(0.125f+v));
                    if(kind>=15){push(0x81880);push(word(1+v));push(word(-0.5f*v));}
                    else{
                        push(0x101a00);push(word(1+v));push(word(-0.5f*v));
                        push(0x80000000u);push(word(1));
                    }
                    continue;
                }
                push(0x40141818);
                push(word(0.125f+v));push(word(-0.25f*kind));
                push(0x80000000u);push(word(1));push(0xff00ff00u+kind*16+v);
            }
            cmd(0x17fc,0);
            if(kind<8)CHECK(run());
            else{
                push(0x4001);
                unsigned traversed=0;
                CHECK(xr_pb_execute(0x4000,0x6000,0x5800,0x4000,4096,&traversed)==XR_PB_DONE);
                CHECK(traversed==(pos-0x5800)/4);
            }
            CHECK(xr_pb_scalar_ends()==(packet?0u:1u));
            CHECK(record.calls==1&&record.bytes==n*(kind<12?20:256));
            if(!packet)reference=record;
            else CHECK(!memcmp(&record,&reference,sizeof record));
            xr_pb_shutdown();
        }
    }
    use_packets=true;
}
static void indexed_test(void){
    uint32_t blur[]={5,0x818c8,0,0,0x818d0,1,1,0x818d8,2,2,0x818e0,3,3,
                     0x81880,0,0,0x81880,1,0,0x81880,0,1,0x417fc,0};
    XrDrawRun fx;
    for(unsigned i=0;i<24;i++)blur[i]=__builtin_bswap32(blur[i]);
    CHECK(xr_attr_run((const uint8_t *)blur,24,&fx)&&fx.count==3&&fx.packets==7);
    for(unsigned i=0;i<24;i++)CHECK(!xr_attr_run((const uint8_t *)blur,i,&fx));
    blur[10]=__builtin_bswap32(0x818e4);
    CHECK(!xr_attr_run((const uint8_t *)blur,24,&fx));
    uint32_t ribbon[]={6,0x4194c,0xa0b0c0d0,0x818c8,0,0x3f800000,
                       0x101a00,0,0,0,0x3f800000,0x101a00,1,2,3,4,
                       0x101a00,5,6,7,8,0x417fc,0};
    for(unsigned i=0;i<23;i++)ribbon[i]=__builtin_bswap32(ribbon[i]);
    XrDrawRun r;
    for(unsigned i=0;i<23;i++)CHECK(!xr_attr_run((const uint8_t *)ribbon,i,&r));
    CHECK(xr_attr_run((const uint8_t *)ribbon,23,&r)&&r.packets==5&&r.words==23&&r.count==3);

    ribbon[0]=__builtin_bswap32(8);
    CHECK(!xr_attr_run((const uint8_t *)ribbon,23,&r));
    uint32_t run[]={6,0x40041800,0x00010000,0x40001800,0x41808,2,0x417fc,0};
    for(unsigned k=0;k<8;k++)run[k]=__builtin_bswap32(run[k]);
    const uint8_t *data=(const uint8_t *)run;
    XrDrawRun parts;
    for(unsigned k=0;k<8;k++)CHECK(!xr_draw_run(data,k,3,16,&parts));
    CHECK(xr_draw_run(data,8,3,16,&parts)&&parts.count==3&&parts.words==8&&parts.packets==3);
    CHECK(!xr_draw_run(data,8,2,16,&parts));
    run[0]=__builtin_bswap32(7);
    CHECK(xr_draw_run(data,8,3,16,&parts)&&parts.prim==7);
    run[5]=__builtin_bswap32(65536);
    CHECK(!xr_draw_run(data,8,3,16,&parts));
    run[5]=__builtin_bswap32(2);run[3]=__builtin_bswap32(0x40001818);
    CHECK(!xr_draw_run(data,8,3,16,&parts));

    /* Independent line and point batches stop before a visibility
     * report. The report must run exactly once after the draw. */
    uint32_t trail[]={2,0x40041800,0x000b000a,0x417fc,0,0x417d0,0x1000020};
    for(unsigned i=0;i<7;i++)trail[i]=__builtin_bswap32(trail[i]);
    CHECK(xr_draw_run((const uint8_t *)trail,7,2,0,&parts)&&parts.words==5&&parts.count==2);
    trail[3]=__builtin_bswap32(0x417d0);
    CHECK(!xr_draw_run((const uint8_t *)trail,7,2,0,&parts));
    trail[0]=__builtin_bswap32(1);trail[3]=__builtin_bswap32(0x417fc);
    trail[1]=__builtin_bswap32(0x41808);trail[2]=__builtin_bswap32(15);
    CHECK(xr_draw_run((const uint8_t *)trail,7,1,0,&parts)&&parts.prim==1&&parts.count==1);
    uint32_t seq[]={8,0x417fc,0,0x417fc};
    for(unsigned i=0;i<4;i++)seq[i]=__builtin_bswap32(seq[i]);
    CHECK(xr_draw_run((const uint8_t *)seq,4,3,16,&parts)&&parts.words==3&&!parts.count);
    seq[2]=__builtin_bswap32(6);
    CHECK(!xr_draw_run((const uint8_t *)seq,4,3,16,&parts));
    uint32_t arrays[]={5,0x40081810,0x02000000,0x0200fffd,0x417fc,0};
    for(unsigned i=0;i<6;i++)arrays[i]=__builtin_bswap32(arrays[i]);
    CHECK(xr_draw_run((const uint8_t *)arrays,6,6,0,&parts)&&parts.count==6&&parts.kind==XR_RUN_ARRAY);
    CHECK(!xr_draw_run((const uint8_t *)arrays,6,5,0,&parts));
    arrays[3]=__builtin_bswap32(0x0200fffe);
    CHECK(!xr_draw_run((const uint8_t *)arrays,6,6,0,&parts));
    /* Prefix, body, zero-count tail, odd singleton and END. Extra data
     * must remain on the wire for the following state packet. */
    uint32_t w[]={6,0x40041800,0x00070003,0x40081800,0x00030007,0xfffe0001,
                  0x40001800,0x41808,65535,0x417fc,0,0x40100};
    for(unsigned i=0;i<12;i++)w[i]=__builtin_bswap32(w[i]);
    const uint8_t *p=(const uint8_t *)w;
    uint32_t inline_words[]={8,0x40081818,0,0x417fc,0x417fc,0,0x40100};
    for(unsigned i=0;i<7;i++)inline_words[i]=__builtin_bswap32(inline_words[i]);
    const uint8_t *raw=(const uint8_t *)inline_words;
    XrNativeBatch b;
    for(unsigned i=0;i<6;i++)CHECK(!xr_compact_batch(raw,i,&b));
    CHECK(xr_compact_batch(raw,7,&b)==XR_NATIVE_INLINE_TAG&&b.words==6&&b.count==2&&b.prim==8);
    inline_words[5]=1;CHECK(!xr_compact_batch(raw,7,&b));
    inline_words[5]=0;inline_words[1]=__builtin_bswap32(0x40083818);
    CHECK(!xr_compact_batch(raw,7,&b));
    inline_words[1]=__builtin_bswap32(0x41810);inline_words[4]=0;
    inline_words[2]=__builtin_bswap32(0x0200fffd);
    CHECK(xr_compact_batch(raw,5,&b)==XR_NATIVE_ARRAY_TAG&&b.words==5&&b.arg==65533&&b.count==3);
    inline_words[2]=__builtin_bswap32(0x0200fffe);
    CHECK(!xr_compact_batch(raw,5,&b));
    XrIndexedDraw draw;
    for(unsigned n=0;n<11;n++)CHECK(!xr_indexed_view(p,n,&draw));
    CHECK(xr_indexed_view(p,12,&draw)&&draw.words==11&&draw.runs==2);
    CHECK(draw.indices==7&&draw.primitive==6&&draw.odd==65535);
    CHECK(draw.lengths[0]==1&&draw.lengths[1]==2);
    CHECK(xr_draw_word(draw.pairs[0])==0x00070003);
    CHECK(xr_draw_word(draw.pairs[1]+4)==0xfffe0001);
    w[8]=__builtin_bswap32(65536);CHECK(!xr_indexed_view(p,12,&draw));
    w[8]=0;w[0]=__builtin_bswap32(5);CHECK(!xr_indexed_view(p,12,&draw));
    w[0]=__builtin_bswap32(6);w[10]=__builtin_bswap32(5);
    CHECK(!xr_indexed_view(p,12,&draw));
    w[10]=0;w[1]=__builtin_bswap32(0x40043800);
    CHECK(!xr_indexed_view(p,12,&draw));
    w[1]=__builtin_bswap32(0x40001800|(512u<<18));
    CHECK(!xr_indexed_view(p,12,&draw));
    unsigned meta=xr_mesh_meta(7,5,3);
    w[0]=__builtin_bswap32(meta);w[1]=__builtin_bswap32(0x00030001);
    w[2]=__builtin_bswap32(7);w[6]=~w[0];
    for(unsigned n=0;n<7;n++)CHECK(!xr_native_view(p,n,&draw));
    CHECK(xr_native_view(p,8,&draw)&&draw.words==7&&draw.indices==3);
    CHECK(draw.runs==1&&draw.odd==7&&xr_draw_word(draw.pairs[0])==0x00030001);
    w[6]=0;CHECK(!xr_native_view(p,8,&draw));
    w[0]=__builtin_bswap32(xr_mesh_meta(7,5,4));w[6]=~w[0];
    CHECK(!xr_native_view(p,8,&draw));
}

static void packet_test(NV2AState *gpu){
    indexed_test();
    bool ok=xr_pb_init(&mem,gpu);
    CHECK(ok);if(!ok)return;
    uint32_t retained=0;
    /* Start and end partway through combiner rows. The four arrays
     * have a different physical order in the host shader struct. */
    pos=0x4000;push((26u<<18)|0xa6c);
    for(unsigned i=0;i<26;i++)push(100+i);
    push((8u<<18)|0x1a30);
    for(unsigned i=0;i<8;i++)push(word((float)i+1));
    CHECK(run());
    const struct nv2a_pb_vsh *xf=nv2a_pb_vsh_state();
    CHECK(!xf->rc_f0[2]&&xf->rc_f0[3]==100&&xf->rc_f0[7]==104);
    CHECK(xf->rc_f1[0]==105&&xf->rc_f1[7]==112&&xf->rc_aocw[0]==113);
    CHECK(xf->rc_aocw[7]==120&&xf->rc_cicw[0]==121&&xf->rc_cicw[4]==125&&!xf->rc_cicw[5]);
    CHECK(xr_pb_method_state(0,0xad0,&retained)&&retained==125);
    CHECK(xf->inl[3][0]==1.f&&xf->inl[3][3]==4.f&&xf->inl[4][3]==8.f);
    /* Hit the split attribute path with signed 2S/4S and normalized
     * unsigned components, before a separate indexed submission. */
    pos=0x4000;cmd(0x17fc,6);CHECK(run());
    pos=0x4000;cmd(0x190c,0x7fff8000);push(0x819a0);push(0xffff0002);push(0xfffc0003);
    cmd(0x1954,0xff0000ff);CHECK(run());
    CHECK(xf->inl[3][0]==-32768.f&&xf->inl[3][1]==32767.f);
    CHECK(xf->inl[4][0]==2&&xf->inl[4][1]==-1&&xf->inl[4][2]==3&&xf->inl[4][3]==-4);
    CHECK(xf->inl[5][0]==1&&xf->inl[5][1]==0&&xf->inl[5][3]==1);
    pos=0x4000;cmd(0x17fc,0);CHECK(run()&&!xr_pb_scalar_ends());
    pos=0x4000;cmd(0x17fc,6);CHECK(run());
    CHECK(nv2a_pb_gpu_state()->prim==6);
    pos=0x4000;cmd(0x1808,9);
    push(0x40000000u|(2u<<18)|0x1800);push(0x00020001);push(0x00040003);
    CHECK(run());
    const struct nv2a_pb_gpu *draw=nv2a_pb_gpu_state();
    CHECK(draw->idx_count==5&&draw->idx[0]==9&&draw->idx[1]==1&&draw->idx[2]==2&&
          draw->idx[3]==3&&draw->idx[4]==4);
    CHECK(xr_pb_method_state(0,0x1800,&retained)&&retained==0x00040003);
    xr_pb_shutdown();
    /* A bad third index must replay the first two exactly once. A short
     * budget stops just before that index and never consumes it. */
    for(unsigned limited=0;limited<2;limited++){
        ok=xr_pb_init(&mem,gpu);CHECK(ok);if(!ok)return;
        pos=0x4000;cmd(0x17fc,6);push(0x40000000u|(4u<<18)|0x1808);
        push(7);push(12);push(65536);push(22);
        uint32_t words=0;
        XrPbResult result=xr_pb_execute(0x4000,0x6000,0x4000,pos,limited?5:7,&words);
        CHECK(result==(limited?XR_PB_LIMIT:XR_PB_SINK_REJECTED)&&words==(limited?5u:6u));
        CHECK(draw->idx_count==2&&draw->idx[0]==7&&draw->idx[1]==12);
        CHECK(xr_pb_method_state(0,0x1808,&retained)&&retained==12);
        xr_pb_shutdown();
    }
}
static void stream32_test(void){
    const unsigned offsets[]={0,16,20,24,12};
    for(unsigned is_rgba=0;is_rgba<2;is_rgba++){
        WHBGfxShaderGroup s={0};
        bool loaded=is_rgba?hal_xr_stream32_rgba_load(&s):hal_xr_stream32_load(&s);
        CHECK(loaded);
        if(!loaded)continue;
        CHECK(s.numAttributes==5&&s.vertexShader->attribVarCount==5);
        CHECK(s.vertexShader->uniformBlockCount==1&&s.vertexShader->uniformBlocks[0].size==256);
        CHECK(!((uintptr_t)s.vertexShader->program&255u)&&!((uintptr_t)s.fetchShader.program&255u));
        for(unsigned i=0;i<5;i++)
            CHECK(s.attributes[i].location==i&&s.attributes[i].offset==offsets[i]&&
                  s.attributes[i].endianSwap==GX2_ENDIAN_SWAP_NONE);
        CHECK(s.attributes[1].format==GX2_ATTRIB_FORMAT_UNORM_8_8_8_8&&
              s.attributes[1].mask==(is_rgba?GX2_COMP_MAP(0,1,2,3):GX2_COMP_MAP(2,1,0,3)));
        CHECK(s.attributes[2].format==GX2_ATTRIB_FORMAT_UNORM_8_8_8_8&&
              s.attributes[2].mask==GX2_COMP_MAP(0,1,2,3)&&
              s.attributes[3].format==GX2_ATTRIB_FORMAT_FLOAT_32_32);
        hal_xr_shader_free(&s);
    }
    uint8_t p[12]={0,0,128,63,0,0,0,192,0,0,64,64};
    uint8_t uv[8]={0,0,0,63,0,0,0,191};
    const uint8_t bgra[]={17,34,51,68},rgba[]={51,34,17,68};
    uint32_t out[8],other[8];
    const uint8_t *v=(const uint8_t *)out;
    for(unsigned i=0;i<8;i++){
        /* Both endpoints of each signed component, including the
         * sign bits and both byte boundaries in 11:11:10. */
        uint32_t w=(i&1?1024u:1023u)|((i&2?1024u:1023u)<<11)|((i&4?512u:511u)<<22);
        const uint8_t cmp[]={(uint8_t)w,(uint8_t)(w>>8),(uint8_t)(w>>16),(uint8_t)(w>>24)};
        CHECK(xr_stream32_pack(out,p,bgra,cmp,uv,0x00332211));
        CHECK(xr_stream32_pack(other,p,rgba,cmp,uv,0x00332211));
        CHECK(!memcmp(out,other,16)&&!memcmp(out+5,other+5,12));
        CHECK(!memcmp(v,p,12)&&!memcmp(v+20,cmp,4)&&!memcmp(v+24,uv,8));
        CHECK(v[12]==17&&v[13]==34&&v[14]==51&&v[15]==255);
        CHECK(!memcmp(out+4,bgra,4)&&!memcmp(other+4,rgba,4));
        float ref[4];nv2a_cmp_decode(w,ref);
        int x=v[20]+(v[21]%8)*256,y=v[21]/8+(v[22]%64)*32,z=v[22]/64+v[23]*4;
        CHECK(ref[0]==(x>=1024?x-2048:x)/1023.f&&ref[1]==(y>=1024?y-2048:y)/1023.f&&
              ref[2]==(z>=512?z-1024:z)/511.f);
    }
    /* Sparse order and a nonzero base. Compare every fetched byte. */
    uint8_t positions[3][12],colors[3][4],normals[3][4],uvs[3][8];
    for(unsigned i=0;i<3;i++){
        memcpy(positions[i],p,12);positions[i][1]=(uint8_t)(i+1);
        memcpy(colors[i],bgra,4);colors[i][0]=(uint8_t)(i+10);
        memset(normals[i],i+11,4);memcpy(uvs[i],uv,8);
    }
    XrIndexedPlanes planes={positions[0],colors[0],normals[0],uvs[0],12,4,4,8,0x334455};
    uint16_t order[3]={65535,65533,65534};
    uint32_t packed[24];
    CHECK(xr_stream32_gather(packed,&planes,order,65533,3));
    CHECK(xr_xbox_matches((uint8_t *)packed,&planes,order,65533,3,0));
    normals[2][2]^=4;
    CHECK(!xr_xbox_matches((uint8_t *)packed,&planes,order,65533,3,0));
    normals[2][2]^=4;
    for(unsigned i=0;i<3;i++){
        unsigned j=order[i]-65533;
        CHECK(xr_stream32_pack(out,positions[j],colors[j],normals[j],uvs[j],planes.fog));
        CHECK(!memcmp(packed+8*i,out,sizeof out));
    }
    uint8_t inter[3][28];
    for(unsigned j=0;j<3;j++){
        memcpy(inter[j],positions[j],12);memcpy(inter[j]+12,colors[j],4);
        memcpy(inter[j]+16,normals[j],4);memcpy(inter[j]+20,uvs[j],8);
    }
    XrIndexedPlanes ip={inter[0],inter[0]+12,inter[0]+16,inter[0]+20,28,28,28,28,planes.fog};
    uint32_t actual[24];
    CHECK(xr_xbox_layout(&ip)==2);
    CHECK(xr_xbox_snapshot(actual,&ip,order,65533,3,2));
    for(unsigned k=0;k<3;k++){
        CHECK(!memcmp(actual+k*8,inter[order[k]-65533],28));
        CHECK(actual[k*8+7]==packed[k*8+3]);
    }
    /* Compare the same reordered raw lanes across all alignment phases
     * against the original byte stream. No numeric float comparison. */
    for(unsigned shift=0;shift<4;shift++){
        _Alignas(4) uint8_t bytes[sizeof inter+4];
        memcpy(bytes+shift,inter,sizeof inter);
        XrIndexedPlanes moved=ip;
        moved.pos=bytes+shift;
        CHECK(xr_xbox_snapshot(actual,&moved,order,65533,3,2));
        for(unsigned k=0;k<3;k++)
            CHECK(!memcmp(actual+k*8,inter[order[k]-65533],28)&&actual[k*8+7]==packed[k*8+3]);
        bytes[shift+27]=0x7f;
        CHECK(!xr_xbox_snapshot(actual,&moved,order,65533,3,2));
    }
    /* A failed unaligned pack can leave partial output. Restore the
     * reference before testing that every single-byte mutation misses. */
    CHECK(xr_xbox_snapshot(actual,&ip,order,65533,3,2));
    CHECK(xr_fetch_key(&ip,order,65533,3,5)==
          ((actual[0]^(actual[16]*33u)^actual[9]^3u^(5u<<16))*2654435761u));
    CHECK(xr_xbox_matches((uint8_t *)actual,&ip,order,65533,3,2));
    uint8_t *bad_uv=(uint8_t *)actual+32+27;
    uint8_t saved_uv=*bad_uv;
    *bad_uv=0x7f;
    CHECK(!xr_xbox_matches((uint8_t *)actual,&ip,order,65533,3,2));
    *bad_uv=saved_uv;
    for(unsigned byte=0;byte<sizeof inter;byte++){
        inter[byte/28][byte%28]^=1;
        CHECK(!xr_xbox_matches((uint8_t *)actual,&ip,order,65533,3,2));
        inter[byte/28][byte%28]^=1;
    }
    ip.fog^=1;
    CHECK(!xr_xbox_matches((uint8_t *)actual,&ip,order,65533,3,2));
    ip.fog^=1;
    for(unsigned fmt=1;fmt<=3;fmt++){
        CHECK(xr_xbox_snapshot(actual,&ip,order,65533,3,fmt));
        CHECK(xr_xbox_matches((uint8_t *)actual,&ip,order,65533,3,fmt));
        actual[14]^=1;
        CHECK(!xr_xbox_matches((uint8_t *)actual,&ip,order,65533,3,fmt));
    }
    ip.normal_stride++;
    CHECK(!xr_xbox_layout(&ip));
    ip.normal_stride--;
    CHECK(xr_stream32_gather(actual,&ip,order,65533,3)&&!memcmp(actual,packed,sizeof actual));
    for(unsigned j=0;j<5;j++){
        unsigned k=3+4*j+(j>=3?8:0);
        unsigned char save=inter[0][k];inter[0][k]=0xdf;
        CHECK(!xr_stream32_gather(actual,&ip,order,65533,3));
        inter[0][k]=save;
    }
    positions[1][3]=127;
    CHECK(!xr_stream32_gather(packed,&planes,order,65533,3));
    uv[3]=127;CHECK(!xr_stream32_pack(out,p,NULL,NULL,uv,0));
    p[7]=255;CHECK(!xr_stream32_pack(out,p,NULL,NULL,NULL,0));
}
static void render_test(void){
    HalNvRect tv=hal_nv2a_fit_480(1280,720),drc=hal_nv2a_fit_480(854,480);
    CHECK(tv.x==160&&!tv.y&&tv.w==960&&tv.h==720);
    CHECK(drc.x==107&&!drc.y&&drc.w==640&&drc.h==480);
    NV2AState *gpu=xr_nv2a_create(&mem);CHECK(gpu!=NULL);if(!gpu)return;
    packet_test(gpu);compare_runs(gpu);
    bool gx=hal_gx2_init();CHECK(gx);WHBGfxShaderGroup shader={0};bool loaded=gx&&hal_xr_shader_load(&shader);CHECK(loaded);
    bool exec=xr_pb_init(&mem,gpu);CHECK(exec);bool reg=false;
    if(loaded){
        stream32_test();
        for(unsigned variant=1;variant<=26;variant++){
            WHBGfxShaderGroup group={0};
            bool ok=hal_xr_four_shader_load(&group,variant);
            CHECK(ok);
            if(ok){
                CHECK(group.vertexShader->attribVarCount==7&&!group.vertexShader->uniformBlockCount&&
                      !group.vertexShader->uniformVarCount&&group.pixelShader->uniformBlockCount==1);
                hal_xr_shader_free(&group);
            }
        }
    }
    if(loaded&&exec){HalXrNvConfig cfg={.context=&mem,.read=xr_memory_read,.width=1280,.height=720,.probe_frames=true,.shader=&shader};reg=hal_xr_nv2a_register(&cfg);CHECK(reg);}
    if(reg){
        extern uint32_t *hal_xr_stream32_reserve(unsigned vertices,unsigned indices);
        uint32_t *first=hal_xr_stream32_reserve(4,6);
        CHECK(first&&!((uintptr_t)first&(GX2_VERTEX_BUFFER_ALIGNMENT-1u)));
        CHECK(first&&hal_xr_stream32_reserve(3,6)==first);
        CHECK(!hal_xr_stream32_reserve(0,6)&&!hal_xr_stream32_reserve(65537,6));
        CHECK(!hal_xr_stream32_reserve(4,0));
        const float verts[3][4]={{60,60,0,1},{540,80,0,1},{160,400,0,1}};
        for(unsigned i=0;i<3;i++)for(unsigned j=0;j<4;j++)CHECK(xr_guest_store(&mem,0x8000+16*i+4*j,4,word(verts[i][j])));
        const uint32_t colors[]={0xffff8080,0xff80ff80,0xff8080ff};
        for(unsigned i=0;i<3;i++){CHECK(xr_guest_store(&mem,0x8100+4*i,4,colors[i]));CHECK(xr_guest_store(&mem,0x8200+8*i,4,word(.5f)));CHECK(xr_guest_store(&mem,0x8204+8*i,4,word(.5f)));}
        CHECK(xr_guest_store(&mem,0x8300,4,0xffffffff));
        /* No vertices, no render target and unused fixed-function state. */
        pos=0x4000;cmd(0x294,0x00020001);cmd(0x43c,8);
        cmd(0x17fc,8);cmd(0x17fc,0);
        CHECK(run()&&!xr_pb_faulted());
        CHECK(!hal_xr_nv2a_stats().accepted&&!hal_xr_nv2a_stats().rejected);
        uint32_t retained=0;
        CHECK(xr_pb_method_state(0,0x294,&retained)&&retained==0x00020001);
        /* Both method modes use the checked payload loop. Check the
         * increment and the final non-incrementing register value. */
        pos=0x4000;push((2u<<18)|0x200);push(320u<<16);push(240u<<16);
        push(0x40000000u|(3u<<18)|0x294);push(0);push(0x00020001);push(0);
        CHECK(run());
        CHECK(xr_pb_method_state(0,0x200,&retained)&&retained==(320u<<16));
        CHECK(xr_pb_method_state(0,0x204,&retained)&&retained==(240u<<16));
        CHECK(xr_pb_method_state(0,0x294,&retained)&&!retained);
        pos=0x4000;cmd(0x294,0);cmd(0x43c,0);CHECK(run());
        pos=0x4000;cmd(0x200,640u<<16);cmd(0x204,480u<<16);cmd(0x208,0x128);cmd(0x20c,0x0a000a00);cmd(0x210,0x10000);cmd(0x214,0x200000);cmd(0x1d8c,0xffffff5a);cmd(0x1d94,3);cmd(0x1d90,0xff123456);cmd(0x1d94,0xf0);cmd(0x1d8c,0xffffff5a);cmd(0x1d90,0x00123456);cmd(0x1d94,0x83);
        cmd(0x1720,0x8000);cmd(0x1760,0x1042);cmd(0x172c,0x8100);cmd(0x176c,0x440);cmd(0x1744,0x8200);cmd(0x1784,0x822);
        cmd(0x1b00,0x8300);cmd(0x1b04,0x1200);cmd(0x1b08,0x101);cmd(0x1b0c,0x40000000);cmd(0x1b10,4u<<16);cmd(0x1b1c,0x10001);
        cmd(0x17fc,5);cmd(0x1810,0x02000000);cmd(0x17fc,0);cmd(0x12c,0);cmd(0x130,0);
        CHECK(run());uint32_t clear_method=0;CHECK(xr_pb_method_state(0,0x1d94,&clear_method)&&clear_method==0x83);uint8_t stencil_value=0;CHECK(xr_pb_stencil_sample(0x200000,2560,0x128,0,0,&stencil_value)&&stencil_value==0x5a);CHECK(xr_pb_stencil_sample(0x200000,2560,0x128,639,479,&stencil_value)&&stencil_value==0x5a);CHECK(!xr_pb_stencil_sample(0x200000,2560,0x128,640,479,&stencil_value));HalXrNvStats s=hal_xr_nv2a_stats();CHECK(s.accepted==1&&s.frames==1&&s.rejected==0);
        HalDisplayState state=hal_display_init();CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));CHECK(hal_xr_nv2a_stats().render_errors==0);
        pos=0x4000;cmd(0x1b0c,0);cmd(0x1784,0);cmd(0x30c,1);cmd(0x35c,1);cmd(0x354,0x207);cmd(0x290,0x00100001);
        /* Complete nonidentity composite, screen-space translation. */
        for(unsigned i=0;i<16;i++)cmd(0x680+4*i,word(i%5==0?1.f:i==3?20.f:0.f));
        cmd(0x1d90,0xff222244);cmd(0x1d94,0xf0);cmd(0x17fc,5);push(0x40000000u|(10u<<18)|0x1818);
        for(unsigned i=0;i<3;i++){
            if(i==2)push(0x40000000u|(5u<<18)|0x1818);
            for(unsigned j=0;j<4;j++)push(word(verts[i][j]));
            push(colors[i]);
        }
        cmd(0x17fc,0);cmd(0x12c,0);cmd(0x130,0);CHECK(run());s=hal_xr_nv2a_stats();CHECK(s.accepted==2&&s.frames==2&&s.rejected==0);CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        uint32_t tail=0;
        CHECK(xr_pb_method_state(0,0x1818,&tail)&&tail==colors[2]);
        CHECK(xr_pb_method_state(0,0x17fc,&tail)&&tail==0);
        /* Ordered quad, inline vertex stream, real GX2 triangle draw. */
        pos=0x4000;cmd(0x17fc,8);push(0x40000000u|(20u<<18)|0x1818);
        for(unsigned i=0;i<4;i++){float x=(i==0||i==3)?60.f:540.f,y=i<2?60.f:400.f;
            push(word(x));push(word(y));push(word(0));push(word(1));push(0xffffffff);}
        cmd(0x17fc,0);cmd(0x12c,0);cmd(0x130,0);
        CHECK(run());s=hal_xr_nv2a_stats();CHECK(s.accepted==3&&s.frames==3&&s.rejected==0);
        CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        /* BC3 block with opaque alpha and uniform red color; no game assets. */
        CHECK(xr_guest_store(&mem,0x8400,4,0x0000ffff)&&xr_guest_store(&mem,0x8404,4,0)&&xr_guest_store(&mem,0x8408,4,0xf800f800)&&xr_guest_store(&mem,0x840c,4,0));
        pos=0x4000;for(unsigned i=0;i<16;i++)cmd(0x680+4*i,word(i%5==0?1.f:0.f));
        cmd(0x204,(448u<<16)|16);cmd(0x1d94,0xf1);cmd(0x1760,0x22);cmd(0x176c,0x40);cmd(0x1784,0x22);
        cmd(0x358,0x00010101);cmd(0x304,1);cmd(0x344,0x302);cmd(0x348,0x303);cmd(0x350,0x8006);
        cmd(0x1b00,0x8400);cmd(0x1b04,(2u<<24)|(2u<<20)|0x0f00);cmd(0x1b08,0x101);cmd(0x1b0c,0x40000000);cmd(0x1b1c,0x40004);
        cmd(0x17fc,8);push(0x40000000u|(20u<<18)|0x1818);
        for(unsigned i=0;i<4;i++){push(word((i==0||i==3)?60.f:540.f));push(word(i<2?60.f:400.f));push(0xffffffff);push(word((i==0||i==3)?0.f:1.f));push(word(i<2?0.f:1.f));}
        cmd(0x17fc,0);cmd(0x12c,0);cmd(0x130,0);
        CHECK(run());s=hal_xr_nv2a_stats();CHECK(s.accepted==4&&s.frames==4&&s.rejected==0);CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        /* Program-mode vertex inputs v0/v3/v9, MOV to oPos/oD0/oT0. */
        pos=0x4000;cmd(0x1e9c,0);
        const unsigned inputs[]={0,3,9},outputs[]={0,3,9};
        for(unsigned i=0;i<3;i++){cmd(0xb00,0);cmd(0xb04,(1u<<21)|(inputs[i]<<9)|0x1b);cmd(0xb08,2u<<26);cmd(0xb0c,0xf800|(outputs[i]<<3)|(i==2));}
        cmd(0x1ea0,0);cmd(0x1e94,6);
        /* A VSH draw ignores fixed-function XF state across a
         * 32-register boundary but preserves their actual constant rows. */
        cmd(0x6fc,word(2.f));cmd(0x700,word(3.f));cmd(0x7bc,word(4.f));
        /* D-only final source equals AB*1; general stage SUM = AB. */
        cmd(0x1e60,1);cmd(0x288,0xc);cmd(0x28c,0x1c80);cmd(0xac0,0x04080000);cmd(0x260,0x14180000);cmd(0x1e40,0xc00);cmd(0xaa0,0xc00);
        /* Inactive stage state must not disable the draw. */
        cmd(0x1b48,0x101);cmd(0x1b4c,0x3ffc0);cmd(0x1b54,0x02042000);cmd(0x1b64,0xff000000);
        cmd(0x1b08,0x10303);cmd(0x1b24,0xff000000);cmd(0x1d7c,0xffff0000);cmd(0x1d78,1);cmd(0xaf0,word(320));
        cmd(0x1e68,0x7f800000);cmd(0x1e78,0x00210000);cmd(0x30c,1);cmd(0x35c,0);cmd(0x354,0x207);cmd(0x1d84,3);
        cmd(0x17fc,8);push(0x40000000u|(20u<<18)|0x1818);
        for(unsigned i=0;i<4;i++){push(word((i==0||i==3)?60.f:540.f));push(word(i<2?60.f:400.f));push(0xffffffff);push(word((i==0||i==3)?0.f:1.f));push(word(i<2?0.f:1.f));}
        cmd(0x17fc,0);cmd(0x12c,0);cmd(0x130,0);
        CHECK(run());s=hal_xr_nv2a_stats();CHECK(s.accepted==5&&s.frames==5&&s.rejected==0);CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        CHECK(xr_pb_method_state(0,0x6fc,&retained)&&retained==word(2.f));
        CHECK(nv2a_pb_vsh_state()->c[0x47][3]==2.f&&nv2a_pb_vsh_state()->c[0x4c][0]==3.f);
        CHECK(nv2a_pb_vsh_state()->c[0x5f][3]==4.f);
        pos=0x4000;cmd(0x6fc,0);cmd(0x700,0);cmd(0x7bc,0);CHECK(run());
        /* Linear packed YUY2 and UYVY: distinct row padding, pixel-space UVs,
         * synthetic black/white/red pairs. Both must reach real GX2 draws. */
        for(unsigned i=0;i<2;i++){
            unsigned format=0x24+i;
            const uint8_t yuy[4]={16,128,235,128},uyvy[4]={128,16,128,235};
            const uint8_t *row=i?uyvy:yuy;uint32_t argb=0;
            CHECK(nv2a_tex_decode_texel(format,row,0,NULL,0,&argb)&&argb==0xff000000);
            CHECK(nv2a_tex_decode_texel(format,row,1,NULL,0,&argb)&&argb==0xffffffff);
            CHECK(xr_memory_write(&mem,0x8700,row,4));
            CHECK(xr_guest_store(&mem,0x8704,4,0xdeadbeef));
            CHECK(xr_memory_write(&mem,0x8708,row,4));
            pos=0x4000;cmd(0x1b00,0x8700);cmd(0x1b04,format<<8);cmd(0x1b10,8u<<16);cmd(0x1b14,0x02062000);cmd(0x1b1c,0x20002);
            cmd(0x17fc,8);push(0x40000000u|(20u<<18)|0x1818);
            for(unsigned j=0;j<4;j++){push(word((j==0||j==3)?60.f:540.f));push(word(j<2?60.f:400.f));push(0xffffffff);push(word((j==0||j==3)?0.f:2.f));push(word(j<2?0.f:2.f));}
            cmd(0x17fc,0);cmd(0x12c,0);cmd(0x130,0);
            CHECK(run());s=hal_xr_nv2a_stats();CHECK(s.accepted==6+i&&s.frames==6+i&&s.rejected==0);
            CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
            CHECK(hal_xr_nv2a_stats().yuv_draws_presented==i+1);
        }
        /* Linear BGRA guest bytes: preserve A8 when alpha can participate,
         * treat X8 as opaque, and permit opacity when alpha is not observable. */
        for(unsigned i=0;i<3;i++){
            unsigned fmt=i==2?0x1e:0x12;
            CHECK(xr_guest_store(&mem,0x8800,4,0x00112233)&&xr_guest_store(&mem,0x8804,4,0x00445566)&&xr_guest_store(&mem,0x8808,4,0x00778899)&&xr_guest_store(&mem,0x880c,4,0x00aabbcc));
            pos=0x4000;cmd(0x304,i==0);cmd(0x300,0);cmd(0x358,0x00010101);
            cmd(0x1b00,0x8800);cmd(0x1b04,fmt<<8);cmd(0x1b10,8u<<16);cmd(0x1b1c,0x20002);
            cmd(0x17fc,8);push(0x40000000u|(20u<<18)|0x1818);
            for(unsigned j=0;j<4;j++){push(word((j==0||j==3)?60.f:540.f));push(word(j<2?60.f:400.f));push(0xffffffff);push(word((j==0||j==3)?0.f:2.f));push(word(j<2?0.f:2.f));}
            cmd(0x17fc,0);cmd(0x12c,0);cmd(0x130,0);
            CHECK(run());s=hal_xr_nv2a_stats();CHECK(s.accepted==8+i&&s.frames==8+i&&s.rejected==0);
            CHECK(s.linear_format==fmt&&s.linear_samples==1&&s.linear_nonblack==1&&s.linear_zero_alpha==1&&s.linear_opaque==(i!=0));
            CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        }
        /* P8 Morton indices with a 32-entry palette, independent synthetic image. */
        CHECK(xr_guest_store(&mem,0x8c00,4,0x01000100));
        CHECK(xr_guest_store(&mem,0x8d00,4,0xff0000ff)&&xr_guest_store(&mem,0x8d04,4,0xff00ff00));
        pos=0x4000;cmd(0x1b00,0x8c00);cmd(0x1b04,(1u<<24)|(1u<<20)|0x0b00);cmd(0x1b20,0x8d0c);
        cmd(0x17fc,8);push(0x40000000u|(20u<<18)|0x1818);
        for(unsigned j=0;j<4;j++){push(word((j==0||j==3)?60.f:540.f));push(word(j<2?60.f:400.f));push(0xffffffff);push(word((j==0||j==3)?0.f:1.f));push(word(j<2?0.f:1.f));}
        cmd(0x17fc,0);cmd(0x12c,0);cmd(0x130,0);
        CHECK(run());s=hal_xr_nv2a_stats();CHECK(s.accepted==11&&s.frames==11&&!s.rejected);
        CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        /* Indexed inline strip with repeated indices, then fan. The
         * program consumes v0/v3/v9; varying colors exercise flat shading. */
        for(unsigned topology=6;topology<=7;topology++){
            pos=0x4000;cmd(0x1e94,6);cmd(0x1ea0,0);cmd(0x37c,0x1d00);cmd(0x9fc,topology-6);
            cmd(0x17fc,topology);
            if(topology==6){cmd(0x1800,0x00010000);cmd(0x1800,0x00020002);cmd(0x1800,0x00030001);}
            push(0x40000000u|(20u<<18)|0x1818);
            for(unsigned j=0;j<4;j++){push(word((j==0||j==3)?60.f:540.f));push(word(j<2?60.f:400.f));push(0xff000000u|(0x555555u*j));push(word((j==0||j==3)?0.f:1.f));push(word(j<2?0.f:1.f));}
            if(topology==7){cmd(0x1800,0x00010000);cmd(0x1800,0x00030002);}
            cmd(0x17fc,0);cmd(0x12c,0);cmd(0x130,0);
            CHECK(run());s=hal_xr_nv2a_stats();CHECK(s.accepted==topology+6&&s.frames==topology+6&&!s.rejected);
            CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        }
        /* Every NV097 blend factor, including alpha-lane semantics. */
        const uint32_t factors[]={0,1,0x300,0x301,0x302,0x303,0x304,0x305,0x306,0x307,0x308,0x8001,0x8002,0x8003,0x8004};
        const GX2BlendMode rgb[]={GX2_BLEND_MODE_ZERO,GX2_BLEND_MODE_ONE,GX2_BLEND_MODE_SRC_COLOR,GX2_BLEND_MODE_INV_SRC_COLOR,
            GX2_BLEND_MODE_SRC_ALPHA,GX2_BLEND_MODE_INV_SRC_ALPHA,GX2_BLEND_MODE_DST_ALPHA,GX2_BLEND_MODE_INV_DST_ALPHA,
            GX2_BLEND_MODE_DST_COLOR,GX2_BLEND_MODE_INV_DST_COLOR,GX2_BLEND_MODE_SRC_ALPHA_SAT,GX2_BLEND_MODE_BLEND_FACTOR,
            GX2_BLEND_MODE_INV_BLEND_FACTOR,GX2_BLEND_MODE_CONSTANT_ALPHA,GX2_BLEND_MODE_INV_CONSTANT_ALPHA};
        const GX2BlendMode alpha[]={GX2_BLEND_MODE_ZERO,GX2_BLEND_MODE_ONE,GX2_BLEND_MODE_SRC_ALPHA,GX2_BLEND_MODE_INV_SRC_ALPHA,
            GX2_BLEND_MODE_SRC_ALPHA,GX2_BLEND_MODE_INV_SRC_ALPHA,GX2_BLEND_MODE_DST_ALPHA,GX2_BLEND_MODE_INV_DST_ALPHA,
            GX2_BLEND_MODE_DST_ALPHA,GX2_BLEND_MODE_INV_DST_ALPHA,GX2_BLEND_MODE_ONE,GX2_BLEND_MODE_CONSTANT_ALPHA,
            GX2_BLEND_MODE_INV_CONSTANT_ALPHA,GX2_BLEND_MODE_CONSTANT_ALPHA,GX2_BLEND_MODE_INV_CONSTANT_ALPHA};
        HalNvBlend b;
        for(unsigned i=0;i<sizeof factors/sizeof factors[0];i++){
            CHECK(hal_nv2a_blend_decode(factors[i],factors[i],0x8006,0x80402010,&b));
            CHECK(b.src==rgb[i]&&b.dst==rgb[i]&&b.src_alpha==alpha[i]&&b.dst_alpha==alpha[i]&&b.constant_argb==0x80402010);
        }
        CHECK(!hal_nv2a_blend_decode(0x309,1,0x8006,0,&b));
        CHECK(!hal_nv2a_blend_decode(1,1,0x8009,0,&b));
        const uint32_t equations[]={0x800b,0x800a,0x8006,0x8007,0x8008};
        const GX2BlendCombineMode combines[]={GX2_BLEND_COMBINE_MODE_REV_SUB,GX2_BLEND_COMBINE_MODE_SUB,GX2_BLEND_COMBINE_MODE_ADD,GX2_BLEND_COMBINE_MODE_MIN,GX2_BLEND_COMBINE_MODE_MAX};
        for(unsigned i=0;i<5;i++){
            CHECK(hal_nv2a_blend_decode(0x302,1,equations[i],0,&b)&&b.equation==combines[i]);
            CHECK(b.src==(i>=3?GX2_BLEND_MODE_ONE:GX2_BLEND_MODE_SRC_ALPHA)&&b.dst==GX2_BLEND_MODE_ONE);
            pos=0x4000;cmd(0x37c,0x1d01);cmd(0x304,1);cmd(0x344,0x302);cmd(0x348,1);cmd(0x350,equations[i]);
            /* Same shape as the reported 380-word draw, but synthetic UI geometry.
             * No ARRAY_ELEMENT or DRAW_ARRAYS commands: indices are implicit. */
            unsigned count=i==0?76:4;
            cmd(0x17fc,i==0?6:7);push(0x40000000u|((count*5u)<<18)|0x1818);
            for(unsigned j=0;j<count;j++){
                float x=i==0?60.f+(j/2)*12.f:((j==0||j==3)?60.f:540.f);
                float y=i==0?(j&1?400.f:60.f):(j<2?60.f:400.f);
                push(word(x));push(word(y));push(0x80ffffff);push(word(x/640.f));push(word(y/480.f));
            }
            cmd(0x17fc,0);cmd(0x12c,0);cmd(0x130,0);
            CHECK(run());s=hal_xr_nv2a_stats();CHECK(s.accepted==14+i&&s.frames==14+i&&!s.rejected);
            CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
            CHECK(hal_xr_nv2a_stats().render_errors==0);
        }
        /* FONT and BC textures through real GX2: FLOAT3 with a normal,
         * diffuse and UV, vertex-program mode, indices into inline vertices. */
        const unsigned formats[]={0x19,0x00,0x13,0x1a,0x04,0x02,0x05,0x0c,0x0e};
        for(unsigned i=0;i<sizeof formats/sizeof formats[0];i++){
            unsigned fmt=formats[i],linear=fmt==0x13;
            CHECK(xr_guest_store(&mem,0x8e00,8,UINT64_C(0xffffffffffffffff))&&xr_guest_store(&mem,0x8e08,8,UINT64_C(0xffffffffffffffff)));
            pos=0x4000;cmd(0x300,1);cmd(0x33c,0x204);cmd(0x340,0x80);cmd(0x350,0x8006);
            cmd(0x1b00,0x8e00);cmd(0x1b04,(linear?0:((1u<<24)|(1u<<20)))|(fmt<<8));cmd(0x1b10,4u<<16);cmd(0x1b1c,0x20002);
            cmd(0x1760,0x32);cmd(0x1768,0x32);cmd(0x17fc,5);cmd(0x1800,0x00010000);cmd(0x1808,2);
            push(0x40000000u|(27u<<18)|0x1818);
            for(unsigned j=0;j<3;j++){push(word(j==1?540.f:60.f));push(word(j==2?400.f:60.f));push(word(0.f));push(word(0.f));push(word(0.f));push(word(1.f));push(0xffffffff);push(word(j==1?1.f:0.f));push(word(j==2?1.f:0.f));}
            cmd(0x17fc,0);cmd(0x12c,0);cmd(0x130,0);
            CHECK(run());s=hal_xr_nv2a_stats();CHECK(s.accepted==19+i&&s.frames==19+i&&!s.rejected);
            CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));CHECK(hal_xr_nv2a_stats().render_errors==0);
        }
        /* Writable depth with Z/stencil occlusion optimization: untextured
         * FLOAT3 + packed BYTE4 color + FLOAT2 UV, implicit strip indices. */
        pos=0x4000;cmd(0x181c,word(1.f));cmd(0x1820,word(2.f));cmd(0x1824,word(3.f));cmd(0x1d84,3);cmd(0x308,1);cmd(0x39c,0x405);cmd(0x3a0,0x900);cmd(0x30c,1);cmd(0x35c,1);cmd(0x354,0x207);cmd(0x290,0x00100001);
        cmd(0x1b0c,0);cmd(0x1e70,0);cmd(0xac0,0x04200000);cmd(0x260,0x14200000);cmd(0x300,0);cmd(0x1760,0x32);cmd(0x1768,0);cmd(0x176c,0x44);cmd(0x1784,0x22);
        cmd(0x17fc,6);push(0x40000000u|(24u<<18)|0x1818);
        for(unsigned j=0;j<4;j++){push(word(j&1?500.f:100.f));push(word(j<2?80.f:400.f));push(word(0.f));push(0xffffffff);push(word(0.f));push(word(0.f));}
        cmd(0x17fc,0);cmd(0x12c,0);cmd(0x130,0);
        CHECK(run());CHECK(nv2a_pb_vsh_state()->control0==0x00100001);s=hal_xr_nv2a_stats();CHECK(s.accepted==28&&s.frames==28&&!s.rejected);
        CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));CHECK(hal_xr_nv2a_stats().render_errors==0);
        pos=0x4000;cmd(0x290,0);cmd(0x35c,0);cmd(0x308,0);cmd(0x320,1);cmd(0x324,1);cmd(0x17fc,2);push(0x40000000u|(12u<<18)|0x1818);
        for(unsigned j=0;j<2;j++){push(word(j?500.f:100.f));push(word(j?400.f:80.f));push(word(0.f));push(0xffffffff);push(word(0.f));push(word(0.f));}
        cmd(0x17fc,0);cmd(0x12c,0);cmd(0x130,0);
        CHECK(run());s=hal_xr_nv2a_stats();CHECK(s.accepted==29&&s.frames==29&&!s.rejected);
        CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));CHECK(hal_xr_nv2a_stats().render_errors==0);
        /* Synthetic FLOAT3 strip, complete BC1 mip chain, and 16-bit index
         * boundary. The 128x128 clip is on the display surface, not RTT. */
        bool vertices_ok=true;
        for(unsigned i=0;i<65536;i++){
            uint32_t base=0x400000+20*i;
            float x=(i&1)?112.f:16.f,y=(float)(16+((i/2)%96));
            vertices_ok=vertices_ok&&xr_guest_store(&mem,base,4,word(x))&&xr_guest_store(&mem,base+4,4,word(y))&&xr_guest_store(&mem,base+8,4,word(0.f))&&xr_guest_store(&mem,base+12,4,word((i&1)?1.f:0.f))&&xr_guest_store(&mem,base+16,4,word((float)((i/2)%96)/96.f));
        }
        CHECK(vertices_ok);
        for(unsigned i=0;i<7;i++)CHECK(xr_guest_store(&mem,0x8e00+8*i,8,UINT64_C(0x00000000f800f800)));
        CHECK(xr_telemetry_begin(report));
        for(unsigned batch=0;batch<2;batch++){
            unsigned count=batch?65536:1545;
            /* A mirror of a read-only page is a legal vertex and DMA
             * source. No part of a span may cross an inaccessible page. */
            uint8_t old0=mem.page_protect[0x400],old1=mem.page_protect[0x401];
            mem.page_protect[0x400]=2;mem.page_protect[0x401]=1;
            CHECK(xr_ram_read_span(&mem,0x80400000,4096)==mem.ram+0x400000);
            CHECK(!xr_ram_span(&mem,0x400000,1)&&!xr_ram_read_span(&mem,0x400fff,2));
            CHECK(!xr_ram_read_span(&mem,0x83ffffff,2)&&!xr_ram_read_span(&mem,0xfd000000,4));
            mem.page_protect[0x401]=old1;
            pos=0x4000;cmd(0x1e94,batch?6:4);cmd(0x320,0);cmd(0x324,0);cmd(0x1d84,0);cmd(0x30c,0);cmd(0x35c,0);cmd(0x200,128u<<16);cmd(0x204,128u<<16);
            push((16u<<18)|0x680);
            for(unsigned i=0;i<16;i++)push(word(i%5==0?1.f:i==3?1.f:0.f));
            cmd(0x1720,0x80400000);cmd(0x1760,0x1432);cmd(0x176c,0);cmd(0x1744,0x8040000c);cmd(0x1784,0x1422);
            cmd(0x1b00,0x8e00);cmd(0x1b04,0x03340c20); /* 8x8, four levels */
            cmd(0x1b08,0x101);cmd(0x1b0c,0x4003ffc0);cmd(0x1b14,0x02060000);
            cmd(0x1e70,1);cmd(0xac0,0x08200000);cmd(0x260,0x18200000);
            cmd(0x17fc,6);
            if(!batch){
                push(0x40000000u|(((count-3)/2)<<18)|0x1800);
                for(unsigned i=0;i<count-3;i+=2)push(i|((i+1)<<16));
                push(0x40000000u|(3u<<18)|0x1808);
                for(unsigned i=count-3;i<count;i++)push(i);
            }else{
                push(0x40000000u|(256u<<18)|0x1810);
                for(unsigned i=0;i<count;i+=256)push(0xff000000u|i);
            }
            cmd(0x17fc,0);cmd(0x12c,0);cmd(0x130,0);
            uint8_t original=mem.page_protect[4];mem.page_protect[4]=2;
            CHECK(run());mem.page_protect[4]=original;mem.page_protect[0x400]=old0;
            if(!batch){
                CHECK(xr_pb_method_state(0,0x1800,&retained)&&retained==((1541u<<16)|1540u));
                CHECK(xr_pb_method_state(0,0x1808,&retained)&&retained==1544u);
            }else CHECK(xr_pb_method_state(0,0x1810,&retained)&&retained==0xff00ff00u);
            CHECK(xr_pb_method_state(0,0x6bc,&retained)&&retained==word(1.f));
            s=hal_xr_nv2a_stats();CHECK(s.accepted==30+batch&&s.frames==30+batch&&!s.rejected);
            CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));CHECK(hal_xr_nv2a_stats().render_errors==0);
        }
        /* A signed 11:11:10 normal at offset 12. DP3(normal, light)
         * feeds diffuse RGB. Keep positions and UVs in the same 24-byte stream. */
        float normal[4];
        nv2a_cmp_decode(1023u|(1025u<<11)|(511u<<22),normal);
        CHECK(normal[0]==1&&normal[1]==-1&&normal[2]==1&&normal[3]==1);
        nv2a_cmp_decode(1024u|(2047u<<11)|(512u<<22),normal);
        CHECK(normal[0]==-1024.f/1023&&normal[1]==-1.f/1023&&normal[2]==-512.f/511);
        for(unsigned i=0;i<3;i++){
            uint32_t va=0x600000+24*i;
            CHECK(xr_guest_store(&mem,va,4,word(i==1?110.f:12.f)));
            CHECK(xr_guest_store(&mem,va+4,4,word(i==2?110.f:12.f)));
            CHECK(xr_guest_store(&mem,va+8,4,word(1.f)));
            CHECK(xr_guest_store(&mem,va+12,4,(511u-100*i)<<22));
            CHECK(xr_guest_store(&mem,va+16,4,word(i==1?1.f:0.f)));
            CHECK(xr_guest_store(&mem,va+20,4,word(i==2?1.f:0.f)));
        }
        HalXrNvStats pre=hal_xr_nv2a_stats();
        pos=0x4000;cmd(0x1e94,6);cmd(0x1e9c,48);cmd(0x1ea0,48);
        cmd(0x1ea4,0);push((4u<<18)|0xb80);push(0);push(0);push(word(1.f));push(0);
        cmd(0xb00,0);cmd(0xb04,(1u<<21)|0x1b);cmd(0xb08,2u<<26);cmd(0xb0c,0xf800);
        cmd(0xb00,0);cmd(0xb04,(5u<<21)|(2u<<9)|0x1b);
        cmd(0xb08,(2u<<26)|(0x1bu<<17)|(3u<<11));cmd(0xb0c,0xf818);
        cmd(0xb00,0);cmd(0xb04,(1u<<21)|(9u<<9)|0x1b);cmd(0xb08,2u<<26);cmd(0xb0c,0xf849);
        cmd(0x1720,0x600000);cmd(0x1760,0x1832);cmd(0x1728,0x60000c);cmd(0x1768,0x1816);
        cmd(0x1744,0x600010);cmd(0x1784,0x1822);
        cmd(0xac0,0x04080000);cmd(0x260,0x14180000);
        /* Exceed 16 MiB with distinct BC3 images, then submit a 10-level chain. */
        for(unsigned i=0;i<17;i++){
            cmd(0x1b00,0x700000+(i<<20));cmd(0x1b04,i==16?0x079a0f29:0x0aa10f29);
            cmd(0x17fc,5);cmd(0x1810,0x02000000);cmd(0x17fc,0);
        }
        cmd(0x12c,0);cmd(0x130,0);CHECK(run());
        CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        s=hal_xr_nv2a_stats();CHECK(!s.texture_fail_reason&&!s.dropped&&!s.render_errors);
        CHECK(s.draws_presented==pre.draws_presented+17&&s.frames==pre.frames+1);
        /* Four DP4 writes and the viewport MUL/RCC + MAD pair. Use an
         * independent program slot so the next test retains its state. */
        pos=0x4000;cmd(0x1e9c,64);cmd(0x1ea0,64);cmd(0x1ea4,12);
        /* Incrementing uploads, then scalar instructions in the same
         * program. Inspect both the row cursors and method shadow. */
        push((24u<<18)|0xb80);
        for(unsigned row=0;row<6;row++)for(unsigned j=0;j<4;j++)
            push(word(row==4?1.f:row==j?1.f:0.f));
        push((16u<<18)|0xb00);
        for(unsigned row=0;row<4;row++){
            push(0);push((7u<<21)|((12+row)<<13)|0x1b);
            push((2u<<26)|(0x1bu<<17)|(3u<<11));
            push((0x8000u>>row)|0x800);
        }
        CHECK(run());
        CHECK(nv2a_pb_vsh_state()->load==68&&nv2a_pb_vsh_state()->cload==18);
        CHECK(nv2a_pb_vsh_state()->c[16][3]==1.f&&nv2a_pb_vsh_state()->c[17][3]==0.f);
        CHECK(xr_pb_method_state(0,0xb3c,&retained)&&retained==0x1800);
        CHECK(xr_pb_method_state(0,0xbcc,&retained)&&retained==word(1.f));
        pos=0x4000;
        /* V3 is an independent D3DCOLOR stream. V0/V9 are interleaved
         * FLOAT3/FLOAT2 with CMP padding. A repeated index in a strip
         * must reuse the first transformed vertex, including its UV. */
        cmd(0x176c,0x440);
        cmd(0xb00,0);cmd(0xb04,(1u<<21)|(3u<<9)|0x1b);cmd(0xb08,2u<<26);cmd(0xb0c,0xf818);
        cmd(0xb00,0);cmd(0xb04,(1u<<21)|(9u<<9)|0x1b);cmd(0xb08,2u<<26);cmd(0xb0c,0xf848);
        cmd(0xb00,0);cmd(0xb04,(2u<<21)|(3u<<25)|(16u<<13)|0x1b);
        cmd(0xb08,(12u<<28)|(1u<<26)|(0x1bu<<17)|(3u<<11)|(255u<<2)|3);
        cmd(0xb0c,(1u<<28)|(8u<<16)|0xe800);
        cmd(0xb00,0);cmd(0xb04,(4u<<21)|(17u<<13)|0x1b);
        cmd(0xb08,(12u<<28)|(1u<<26)|(1u<<13)|(1u<<11)|(0x1bu<<2));
        cmd(0xb0c,(3u<<28)|0xe801);
        cmd(0x17fc,5);cmd(0x1810,0x02000000);cmd(0x17fc,0);
        cmd(0x17fc,6);cmd(0x1800,2);cmd(0x1800,1|(2u<<16));cmd(0x17fc,0);
        cmd(0x176c,0);cmd(0x12c,0);cmd(0x130,0);CHECK(run());
        CHECK(nv2a_pb_vsh_state()->load==72);
        CHECK(xr_pb_method_state(0,0x1800,&retained)&&retained==(1|(2u<<16)));
        CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        CHECK(hal_xr_nv2a_stats().matrix_draws==s.matrix_draws+2);
        CHECK(hal_xr_nv2a_stats().matrix_vertices==s.matrix_vertices+6);
        CHECK(hal_xr_nv2a_stats().arena_draws==s.arena_draws+2);
        s=hal_xr_nv2a_stats();
        /* DP3 lighting plus a cube direction from the packed normal. */
        pre=s;pos=0x4000;cmd(0x1ea0,48);cmd(0x1e9c,50);
        cmd(0xb00,0);cmd(0xb04,(1u<<21)|(9u<<9)|0x1b);cmd(0xb08,2u<<26);cmd(0xb0c,0xf848);
        cmd(0xb00,0);cmd(0xb04,(1u<<21)|(2u<<9)|0x1b);cmd(0xb08,2u<<26);cmd(0xb0c,0xf851);
        cmd(0x200,640u<<16);cmd(0x204,480u<<16);cmd(0x208,0x128);
        cmd(0x20c,0xa000a00);cmd(0x210,0x02c44000);cmd(0x214,0x02b18000);cmd(0x30c,1);
        cmd(0x1e70,0x61);cmd(0x1e60,0x11108);cmd(0x288,0x011d000c);cmd(0x28c,0x2080);
        cmd(0x1e20,0x19ffe8d2);cmd(0x1e24,0x44ffffa5);
        const uint32_t alpha_in[]={0x31d430d1,0xd8dc1010,0xdcd11010,0,0xd8d91010,0xdcd11010,0xdd30c150,0x1dd11010};
        const uint32_t alpha_out[]={0xc00,0xc0,0xc0,0,0xc0,0xd0,0xd00,0x200d0};
        for(unsigned i=0;i<8;i++){
            cmd(0xac0+4*i,i==0?0xc8c40000:i==3?0x1cc9cc3c:0);
            cmd(0x1e40+4*i,i==0?0x100c0:i==3?0xc00:0);
            cmd(0x260+4*i,alpha_in[i]);cmd(0xaa0+4*i,alpha_out[i]);
        }
        cmd(0x1b40,0x02dd6000);cmd(0x1b44,0x0771062d);cmd(0x1b48,0x10303);
        cmd(0x1b4c,0x4003ffc0);cmd(0x1b54,0x02042000);
        cmd(0x17fc,6);cmd(0x1810,0x02000000);cmd(0x17fc,0);
        /* Five-stage blended material. Render a swizzled RGB565 face
         * adjacent to the cube and sample it in the following pass. */
        cmd(0x200,128u<<16);cmd(0x204,128u<<16);cmd(0x208,0x07070213);
        cmd(0x20c,0x0a000100);cmd(0x210,0x02dce000);cmd(0x30c,0);cmd(0x304,1);
        cmd(0x1e60,0x11105);cmd(0x288,0xc00);cmd(0x28c,0x1c80);
        const uint32_t gloss_in[]={0xc1d430d1,0xd930c150,0x1dd11010,0xdc30dd30,0xdcd81010};
        const uint32_t gloss_out[]={0xc00,0xd00,0x200d0,0xc00,0xc0};
        for(unsigned i=0;i<5;i++){
            cmd(0xac0+4*i,i==0?0xc9200000:i==3?0xc1dd20cc:0);
            cmd(0x1e40+4*i,i==0?0xc0:i==3?0xc00:0);
            cmd(0x260+4*i,gloss_in[i]);cmd(0xaa0+4*i,gloss_out[i]);
        }
        cmd(0x17fc,6);cmd(0x1810,0x02000000);cmd(0x17fc,0);
        cmd(0x200,640u<<16);cmd(0x204,480u<<16);cmd(0x208,0x128);
        cmd(0x20c,0x0a000a00);cmd(0x210,0x02c44000);cmd(0x304,0);
        cmd(0x1b00,0x02dce000);cmd(0x1b04,0x07710529);
        /* Leave the cube enabled but select a single texture program. */
        cmd(0x1e70,1);cmd(0x1e60,0x11101);cmd(0x288,0xc00);cmd(0x28c,0x1c80);
        cmd(0xac0,0xc8c40000);cmd(0x260,0xd8301010);cmd(0x1e40,0x100c0);cmd(0xaa0,0xc0);
        cmd(0x17fc,6);cmd(0x1810,0x02000000);cmd(0x17fc,0);
        /* T0.rgb unchanged, T0.a multiplied by stage C0.a. */
        cmd(0x304,1);cmd(0x344,0x302);cmd(0x348,0x303);
        cmd(0xac0,0xc8200000);cmd(0x260,0xd8d11010);cmd(0x1e40,0xc0);cmd(0xa60,0x80ff0000);
        cmd(0x17fc,6);cmd(0x1810,0x02000000);cmd(0x17fc,0);
        /* Texture times per-draw constant with both alpha test and blend. */
        cmd(0x300,1);cmd(0x33c,0x204);cmd(0x340,0x20);
        cmd(0xac0,0xc8c10000);cmd(0x260,0xd8d11010);cmd(0xa60,0x807f3fff);
        cmd(0x17fc,6);cmd(0x1810,0x02000000);cmd(0x17fc,0);
        cmd(0xac0,0x02080000);cmd(0xa80,0x40ff7f20);
        cmd(0x17fc,6);cmd(0x1810,0x02000000);cmd(0x17fc,0);cmd(0x300,0);
        cmd(0x304,0);cmd(0x29c,0x2601);cmd(0x2a4,1);cmd(0x2a8,0xffa05020);
        cmd(0x9c0,0x3fc00000);cmd(0x9c4,0xbf000000);
        cmd(0xac0,0xc8c40000);cmd(0x260,0);cmd(0x1e40,0x100c0);cmd(0xaa0,0);
        cmd(0x288,0x130c0300);cmd(0x28c,0x1180);
        cmd(0x17fc,6);cmd(0x1810,0x02000000);cmd(0x17fc,0);
        cmd(0x260,0xd8d11010);cmd(0xaa0,0xc0);cmd(0x28c,0x1c80);
        cmd(0x17fc,6);cmd(0x1810,0x02000000);cmd(0x17fc,0);
        cmd(0xac0,0xc8c10000);cmd(0x260,0xd2301010);cmd(0x1e40,0xc0);
        cmd(0xa60,0x0067645d);cmd(0xa80,0xbf000000);
        cmd(0x17fc,6);cmd(0x1810,0x02000000);cmd(0x17fc,0);
        cmd(0x260,0xd8d21010);cmd(0xa60,0x00424341);cmd(0xa80,0xff000000);
        cmd(0x17fc,6);cmd(0x1810,0x02000000);cmd(0x17fc,0);
        /* sunlit */
        cmd(0x1e60,0x11102);cmd(0x288,0x130c0300);cmd(0x28c,0x1c80);
        cmd(0xac0,0xc8c40000);cmd(0x260,0xd8d41010);cmd(0x1e40,0x100c0);cmd(0xaa0,0xc0);
        cmd(0xa60,0x0);cmd(0xa80,0x0);
        cmd(0xac4,0xdcc120cc);cmd(0x264,0x0);cmd(0x1e44,0xc00);cmd(0xaa4,0x0);
        cmd(0xa64,0xfde4ac);cmd(0xa84,0x0);
        cmd(0x17fc,6);cmd(0x1810,0x02000000);cmd(0x17fc,0);
        /* Fog remains enabled but this program uses only texture RGB and writes zero alpha. */
        cmd(0x1e60,0x11101);cmd(0x288,0xc00);cmd(0x28c,0x80);
        cmd(0xac0,0xc8200000);cmd(0x260,0xd8301010);cmd(0x1e40,0xc0);cmd(0xaa0,0xc0);
        cmd(0xa60,0x0);cmd(0xa80,0x0);
        cmd(0x17fc,6);cmd(0x1810,0x02000000);cmd(0x17fc,0);
        /* Signed 128x128 G8B8, three mips, offset the second sampler. */
        cmd(0x1e70,0xc1);cmd(0x1b00,0x02da4000);cmd(0x1b04,0x07732829);
        cmd(0x1b14,0xe2063f01);cmd(0x1b40,0x02dce000);cmd(0x1b44,0x07710529);
        cmd(0x1b68,0x3d800000);cmd(0x1b6c,0);cmd(0x1b70,0xbd800000);cmd(0x1b74,0);
        cmd(0x1e60,0x11101);cmd(0x288,0xc00);cmd(0x28c,0x3c80);
        cmd(0xac0,0xc4200000);cmd(0x260,0xd9301010);cmd(0x1e40,0xc0);cmd(0xaa0,0xc0);
        cmd(0xa60,0x0);cmd(0xa80,0x0);
        cmd(0x17fc,6);cmd(0x1810,0x02000000);cmd(0x17fc,0);
        /* Keep the bump matrix live while switching to independent UVs. */
        cmd(0x1b68,0x3f000000);cmd(0x1b70,0x3f000000);cmd(0x1b14,0x02042000);
        /* Two 2D samplers with independent UVs and a SPARE1 crossfade. */
        cmd(0x2a4,0);cmd(0x1e70,0x21);cmd(0x1b04,0x05610629);
        cmd(0x1b40,0x01016180);cmd(0x1b44,0x07a10f29);cmd(0x1b48,0x10301);
        cmd(0x1e60,0x11102);cmd(0x288,0xc00);cmd(0x28c,0x80);
        cmd(0xac0,0xc1c90000);cmd(0x260,0xd1d91010);cmd(0x1e40,0xd0);cmd(0xaa0,0xd0);
        cmd(0xa60,0xff7f7f7f);cmd(0xa80,0x0);
        cmd(0xac4,0xcdddc83d);cmd(0x264,0xddddd83d);cmd(0x1e44,0xc00);cmd(0xaa4,0xc00);
        cmd(0xa64,0x0);cmd(0xa84,0x0);
        cmd(0x17fc,6);cmd(0x1810,0x02000000);cmd(0x17fc,0);
        cmd(0x1b68,0);cmd(0x1b70,0);cmd(0x1b74,0);
        /* Repeated P8 draws share only byte-identical expanded snapshots. */
        cmd(0x1e70,1);cmd(0x1e60,0x11101);cmd(0x1b00,0x8c00);
        cmd(0x1b04,0x01110b29);cmd(0x1b20,0x8d0c);cmd(0x1b4c,0);
        cmd(0xac0,0xc8200000);cmd(0x260,0xd8301010);cmd(0x1e40,0xc0);cmd(0xaa0,0xc0);
        for(unsigned i=0;i<2;i++){cmd(0x17fc,6);cmd(0x1810,0x02000000);cmd(0x17fc,0);}
        /* lacquer */
        cmd(0x1e70,0x61);cmd(0x1e60,0x11103);cmd(0x288,0xc);cmd(0x28c,0x1c80);
        cmd(0xac0,0xc9d10000);cmd(0x260,0xd9d11010);cmd(0x1e40,0xd0);cmd(0xaa0,0xd0);
        cmd(0xa60,0x7ffde4ac);cmd(0xa80,0x44ffffa5);
        cmd(0xac4,0xc8c40000);cmd(0x264,0xd8301010);cmd(0x1e44,0x100c0);cmd(0xaa4,0xc0);
        cmd(0xa64,0x44ffffa5);cmd(0xa84,0x44ffffa5);
        cmd(0xac8,0x14cdcc34);cmd(0x268,0x0);cmd(0x1e48,0xc00);cmd(0xaa8,0x0);
        cmd(0xa68,0x44ffffa5);cmd(0xa88,0x44ffffa5);
        /* P8 + cube, with 19 indices referencing the synthetic CMP triangle. */
        cmd(0x304,1);cmd(0x344,0x302);cmd(0x348,0x303);
        cmd(0x1b00,0x00d04600);cmd(0x1b04,0x08910b29);cmd(0x1b20,0x8d0c);
        cmd(0x1b40,0x02dd6000);cmd(0x1b44,0x0771062d);cmd(0x1b48,0x10303);
        cmd(0x1b4c,0x4003ffc0);cmd(0x1b54,0x02042000);
        cmd(0x17fc,6);
        for(unsigned i=0;i<19;i++)cmd(0x1808,i%3);
        cmd(0x17fc,0);cmd(0x304,0);cmd(0x1b4c,0);
        /* Lines using T0 passthrough and fog without a bound image. */
        cmd(0x2a4,1);cmd(0x1e70,4);cmd(0x1b0c,0);cmd(0x1e68,0x7f800000);
        cmd(0x1e60,0x11101);cmd(0x288,0x13000300);cmd(0x28c,0x1c80);
        cmd(0xac0,0x34280000);cmd(0x260,0x34281010);cmd(0x1e40,0xc0);cmd(0xaa0,0xc0);
        cmd(0xa60,0x0);cmd(0xa80,0x0);
        cmd(0x17fc,2);cmd(0x1810,0x01000000);cmd(0x17fc,0);
        cmd(0x1b0c,0x4003ffc0);cmd(0x1e68,0);
        /* flare */
        cmd(0x1e70,0x1);cmd(0x1e60,0x1);cmd(0x288,0xc);cmd(0x28c,0x1c80);
        cmd(0xac0,0x4080000);cmd(0x260,0x14200000);cmd(0x1e40,0x10c00);cmd(0xaa0,0xc00);
        cmd(0xa60,0x0);cmd(0xa80,0x0);
        cmd(0x2a4,0);cmd(0x1e94,4);cmd(0x294,0x20001);cmd(0x43c,8);
        cmd(0x480,word(-1.f));cmd(0x840,word(1.f));cmd(0x9d8,word(1.f));
        cmd(0xaf0,word(320.f));cmd(0xaf4,word(-240.f));cmd(0x9fc,1);
        for(unsigned i=0;i<16;i++)cmd(0x680+4*i,word(i%5==0?1.f:i==3?10.f:0.f));
        cmd(0x1760,0x32);cmd(0x1768,0);cmd(0x176c,0x40);cmd(0x1784,0x22);
        /* Indexed FLOAT3, primary and UV: fixed function expands 24 words to 28. */
        cmd(0x1b04,0x07710c29);cmd(0x304,1);cmd(0x348,1);
        cmd(0x308,1);cmd(0x39c,0x405);cmd(0x30c,1);cmd(0x35c,0);cmd(0x290,0x100001);
        cmd(0x344,0x302);cmd(0x1b08,0x10101);cmd(0x1b0c,0x4003ffc0);cmd(0x1b14,0x02042000);
        cmd(0x17fc,8);push(0x40000000u|(24u<<18)|0x1818);
        for(unsigned i=0;i<4;i++){
            float u=i==1||i==2,vv=i>=2;
            push(word(50+100*u));push(word(50+100*vv));push(word(1));
            push(0x80ffffff);push(word(u));push(word(vv));
        }
        cmd(0x1800,0x00010000);cmd(0x1800,0x00030002);
        cmd(0x17fc,0);cmd(0x308,0);
        /* W = x - 100 crosses the eye plane for the left two vertices. */
        cmd(0x6b0,word(1.f));cmd(0x6bc,word(-100.f));
        cmd(0x17fc,8);push(0x40000000u|(24u<<18)|0x1818);
        for(unsigned i=0;i<4;i++){
            float u=i==1||i==2,vv=i>=2;
            push(word(50+100*u));push(word(50+100*vv));push(word(1));
            push(0x80ffffff);push(word(u));push(word(vv));
        }
        cmd(0x17fc,0);cmd(0x6b0,0);cmd(0x6bc,word(1.f));
        cmd(0x304,0);cmd(0x348,0x303);cmd(0x1e94,6);
        cmd(0x1760,0x1832);cmd(0x1768,0x1816);cmd(0x176c,0);cmd(0x1784,0x1822);
        /* modulate2 */
        cmd(0x1e70,0x1);cmd(0x1e60,0x11101);cmd(0x288,0xc);cmd(0x28c,0x1c80);
        cmd(0xac0,0xc8c40000);cmd(0x260,0xd8d41010);cmd(0x1e40,0x100c0);cmd(0xaa0,0xc0);
        cmd(0xa60,0x0);cmd(0xa80,0x0);
        /* FLOAT4 + packed primary + two UVs, seven BC3 levels. */
        cmd(0x1760,0x42);cmd(0x1768,0);cmd(0x176c,0x40);cmd(0x1784,0x22);cmd(0x1788,0x22);
        cmd(0x1b00,0x01016180);cmd(0x1b04,0x06670f29);cmd(0x1b08,0x10303);
        cmd(0x1b0c,0x4003ffc0);cmd(0x1b14,0x02042000);
        cmd(0x304,1);cmd(0x344,0x302);cmd(0x348,0x303);cmd(0x350,0x8006);
        cmd(0x308,1);cmd(0x39c,0x405);cmd(0x30c,1);cmd(0x35c,0);cmd(0x290,0x100001);
        cmd(0x1e9c,32);const unsigned quad_out[]={0,3,9,10};
        for(unsigned i=0;i<4;i++){
            cmd(0xb00,0);cmd(0xb04,(1u<<21)|(quad_out[i]<<9)|0x1b);
            cmd(0xb08,2u<<26);cmd(0xb0c,0xf800|(quad_out[i]<<3)|(i==3));
        }
        cmd(0x1ea0,32);
        for(unsigned flip=0;flip<2;flip++){
            cmd(0x3a0,0x900+flip);cmd(0x17fc,8);push(0x40000000u|(36u<<18)|0x1818);
            for(unsigned j=0;j<4;j++){
                unsigned i=flip?3-j:j;
                float u=i==1||i==2,vv=i>=2;
                push(word(100+128*u));push(word(100+128*vv));push(word(8388608.f));push(word(2.f));
                push(0x80808080);push(word(u));push(word(vv));push(word(1-u));push(word(1-vv));
            }
            cmd(0x17fc,0);
        }
        /* Rear view: 36 inline words, two BC3 inputs, preserve target alpha. */
        cmd(0x308,0);cmd(0x358,0x10101);
        cmd(0x1e70,0x21);cmd(0x1e60,0x11102);cmd(0x288,0xc00);cmd(0x28c,0x1c80);
        cmd(0xac0,0xc8d80000);cmd(0x260,0);cmd(0x1e40,0xc0);cmd(0xaa0,0);
        cmd(0xac4,0xc9d9cc39);cmd(0x264,0xc9d9cc39);cmd(0x1e44,0xc00);cmd(0xaa4,0xc00);
        cmd(0x1b00,0x01010000);cmd(0x1b04,0x05510f29);cmd(0x1b08,0x10301);cmd(0x1b14,0x02062000);
        cmd(0x1b40,0x01016180);cmd(0x1b44,0x07a10f29);cmd(0x1b48,0x10301);cmd(0x1b4c,0x4003ffc0);
        cmd(0x1b50,0x01400000);cmd(0x1b54,0x02042000);cmd(0x1b5c,0x00a00078);
        cmd(0x17fc,8);push(0x40000000u|(36u<<18)|0x1818);
        for(unsigned j=0;j<4;j++){
            float x=j==1||j==2,y=j>=2;
            push(word(100+128*x));push(word(100+128*y));push(word(8388608.f));push(word(1.f));
            push(0x80808080);push(word(x));push(word(y));push(word(1-x));push(word(1-y));
        }
        cmd(0x17fc,0);cmd(0x1b4c,0);cmd(0x1b14,0x02042000);
        /* Rear overlay: retain the RGB-only write mask and source-alpha blend. */
        cmd(0x1e70,1);cmd(0x1e60,1);cmd(0x288,0xc);cmd(0x28c,0x1c80);
        cmd(0xac0,0x08040000);cmd(0x260,0x14200000);cmd(0x1e40,0x10c00);cmd(0xaa0,0xc00);
        cmd(0x17fc,8);push(0x40000000u|(36u<<18)|0x1818);
        for(unsigned j=0;j<4;j++){
            float x=j==1||j==2,y=j>=2;
            push(word(100+128*x));push(word(100+128*y));push(word(8388608.f));push(word(1.f));
            push(0x80808080);push(word(x));push(word(y));push(word(1-x));push(word(1-y));
        }
        cmd(0x17fc,0);cmd(0x358,0x1010101);
        cmd(0x304,0);cmd(0x1788,0);cmd(0x1ea0,48);
        cmd(0x1760,0x1832);cmd(0x1768,0x1816);cmd(0x176c,0);cmd(0x1784,0x1822);
        /* bright2 */
        cmd(0x1e70,0x1);cmd(0x1e60,0x11101);cmd(0x288,0xc00);cmd(0x28c,0x80);
        cmd(0xac0,0xc8200000);cmd(0x260,0x0);cmd(0x1e40,0x100c0);cmd(0xaa0,0x0);
        cmd(0xa60,0x0);cmd(0xa80,0x0);
        cmd(0x1b00,0x01016180);cmd(0x1b04,0x06670f29);cmd(0x1b08,0x10303);cmd(0x1b0c,0x4003ffc0);
        cmd(0x17fc,6);cmd(0x1810,0x02000000);cmd(0x17fc,0);
        cmd(0x17fc,6);cmd(0x1810,0x02000000);cmd(0x17fc,0);
        cmd(0x2a4,0);cmd(0x12c,0);cmd(0x130,0);cmd(0x30c,0);cmd(0x1b4c,0);CHECK(run());
        CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        s=hal_xr_nv2a_stats();CHECK(!s.rejected&&!s.dropped&&!s.render_errors);
        CHECK(s.clip_diffuse>pre.clip_diffuse);
        CHECK(s.texture_hits>pre.texture_hits);
        CHECK(s.draws_presented==pre.draws_presented+25&&s.frames==pre.frames+1);
        CHECK(s.texture_snapshot_hits>=pre.texture_snapshot_hits+2);
        CHECK(s.offscreen_samples==pre.offscreen_samples+11&&s.offscreen_passes==pre.offscreen_passes+1);
        /* Single point, indexed T0 point, then T3 point sprites without
         * texture coordinates. All five draws share one flip. */
        {
            HalXrNvStats old=hal_xr_nv2a_stats();
            for(unsigned i=0;i<8;i++)CHECK(xr_guest_store(&mem,0x9800+8*i,8,
                i&1?UINT64_C(0x00000000ffffffff):UINT64_C(0x000000000000ffff)));
            pos=0x4000;
            cmd(0x200,640u<<16);cmd(0x204,480u<<16);cmd(0x208,0x128);
            cmd(0x20c,0x0a000a00);cmd(0x210,0x02c44000);cmd(0x214,0x02b18000);
            cmd(0x1e94,4);cmd(0x30c,1);cmd(0x35c,0);cmd(0x290,0x100001);cmd(0x308,1);
            cmd(0x304,1);cmd(0x344,0x302);cmd(0x348,1);cmd(0x350,0x8006);
            cmd(0x358,0x01010101);cmd(0x310,0);cmd(0x300,0);cmd(0x2a4,0);
            for(unsigned i=0;i<16;i++)cmd(0x1760+4*i,0);
            push((4u<<18)|0x1720);push(0x8000);push(0);push(0);push(0x8100);
            push((4u<<18)|0x1760);push(0x32);push(0);push(0);push(0x40);
            cmd(0x1b0c,0);cmd(0x1e70,0);cmd(0x1e60,0);cmd(0x288,4);cmd(0x28c,0x1400);
            cmd(0x43c,20);cmd(0x17fc,1);push(0x40000000u|(4u<<18)|0x1818);
            push(word(100.f));push(word(200.f));push(word(1.f));push(0x80ff8040);
            cmd(0x17fc,0);
            /* A single BEGIN/END crosses DMA kicks, the old 1024-vertex
             * limit and every growth boundary up to index 0xffff. */
            cmd(0x43c,8);cmd(0x17fc,1);cmd(0x194c,0xffffffff);
            CHECK(run()&&!xr_pb_faulted());
            bool complete=true;
            for(unsigned row=0;row<256&&complete;row++){
                pos=0x4000;
                for(unsigned column=0;column<256;column++){
                    push((4u<<18)|0x1a00);
                    push(word(100.f+column));push(word(80.f+row));
                    push(word(1.f));push(0x3f800000);
                }
                complete=run();
            }
            CHECK(complete&&!xr_pb_faulted());
            CHECK(xr_pb_method_state(0,0x172c,&retained)&&retained==0x8100);
            CHECK(xr_pb_method_state(0,0x176c,&retained)&&retained==0x40);
            CHECK(xr_pb_method_state(0,0x1a0c,&retained)&&retained==0x3f800000);
            pos=0x4000;cmd(0x17fc,0);
            /* The ordinary indexed array following END must be unaffected. */
            cmd(0x1b00,0x9800);cmd(0x1b04,0x03310f29);cmd(0x1b08,0x10101);
            cmd(0x1b0c,0x4003ffc0);cmd(0x1784,0x22);cmd(0x1e70,1);
            cmd(0x1e60,1);cmd(0x288,0xc);cmd(0x28c,0x1c80);cmd(0x1e40,0xc00);cmd(0xaa0,0xc00);
            cmd(0xac0,0x08040000);cmd(0x260,0x14180000);
            cmd(0x43c,32);cmd(0x17fc,1);cmd(0x1808,0);push(0x40000000u|(6u<<18)|0x1818);
            push(word(200.f));push(word(200.f));push(word(1.f));push(0x80ffffff);
            push(word(.5f));push(word(.5f));cmd(0x17fc,0);
            cmd(0x1784,0);cmd(0x1b0c,0x3ffc0);cmd(0x1e70,0x8000);
            cmd(0x1bc0,0x9800);cmd(0x1bc4,0x03310f29);cmd(0x1bc8,0x10101);
            cmd(0x1bcc,0x4003ffc4);cmd(0x1bd0,0x0a000000);cmd(0x1bd4,0x02042000);cmd(0x1bdc,0x028001e0);
            cmd(0xac0,0x0b040000);cmd(0x260,0x141b0000);
            cmd(0x43c,64);cmd(0x31c,1);cmd(0x17fc,1);push(0x40000000u|(8u<<18)|0x1818);
            for(unsigned i=0;i<2;i++){
                push(word(300.f+20.f*i));push(word(200.f));push(word(1.f));push(0xc0ff8040);
            }
            cmd(0x17fc,0);
            /* Enabling a separate, unused T0 must not suppress T3 or
             * require a UV0 array. Replay a 232-word particle batch. */
            cmd(0x1b00,0x10000);cmd(0x1b04,0x06610f29);cmd(0x1b0c,0x4003ffc0);
            cmd(0x1b14,0x02042000);cmd(0x1e70,0x8001);
            cmd(0x17fc,1);push(0x40000000u|(232u<<18)|0x1818);
            for(unsigned i=0;i<58;i++){
                push(word(30.f+10.f*i));push(word(210.f));push(word(1.f));push(0x80ffe080);
            }
            cmd(0x17fc,0);cmd(0x31c,0);cmd(0x1b0c,0);cmd(0x1bcc,0);cmd(0x308,0);cmd(0x304,0);cmd(0x30c,0);
            cmd(0x12c,0);cmd(0x130,0);
            CHECK(run()&&!xr_pb_faulted());
            CHECK(xr_pb_method_state(0,0x43c,&retained)&&retained==64);
            CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
            s=hal_xr_nv2a_stats();
            CHECK(s.accepted==old.accepted+5&&s.frames==old.frames+1);
            CHECK(s.draws_presented==old.draws_presented+5&&!s.render_errors&&!s.rejected&&!s.dropped);
        }
        /* Full Kelvin packet path: 52 inline dwords, ordered quad, packed
         * pitch 0x0a000280, actual uploaded vertex program and four samplers.
         * Synthetic textures only; no title data. */
        for(unsigned page=0;page<2;page++){
            uint32_t fb=page?0x029ec000:0x028c0000;
            HalXrNvStats old=hal_xr_nv2a_stats();
            for(unsigned t=0;t<4;t++)for(unsigned i=0;i<4;i++)
                CHECK(xr_guest_store(&mem,0x9200+t*64+i*4,4,0xff102030u+(t<<16)));
            pos=0x4000;cmd(0x200,640u<<16);cmd(0x204,480u<<16);cmd(0x208,0x128);
            cmd(0x20c,0x0a000a00);cmd(0x210,fb);cmd(0x214,0x200000);
            cmd(0x1d98,639u<<16);cmd(0x1d9c,479u<<16);cmd(0x1d90,0xff234567);if(!page){
                cmd(0x204,448u<<16);cmd(0x1d9c,447u<<16);cmd(0x1d94,0xf0);
                cmd(0x204,480u<<16);cmd(0x1d9c,479u<<16);
            }
            if(page){
                /* Signed W crosses the eye plane in a swizzled mesh pass. */
                cmd(0x200,128u<<16);cmd(0x204,128u<<16);cmd(0x208,0x07070228);
                cmd(0x20c,0x02000200);cmd(0x210,0x02dd6000);cmd(0x214,0x02e36000);
                cmd(0x1d98,127u<<16);cmd(0x1d9c,127u<<16);cmd(0x1d94,0xf1);
                cmd(0x1ea0,0);cmd(0x304,0);cmd(0x30c,1);cmd(0x35c,1);cmd(0x358,0x10101);
                cmd(0x1e70,1);cmd(0x1e60,0x11101);cmd(0xac0,0xc8c40000);cmd(0x260,0);
                cmd(0x1e40,0x100c0);cmd(0xaa0,0);cmd(0x288,0x130c0300);cmd(0x28c,0x1180);
                for(unsigned i=0;i<16;i++)cmd(0x1760+4*i,0);
                for(unsigned t=1;t<4;t++)cmd(0x1b0c+64*t,0);
                cmd(0x1b00,0x8e00);cmd(0x1b04,0x03340c20);cmd(0x1b08,0x101);cmd(0x1b0c,0x4003ffc0);cmd(0x1b14,0x02060000);
                cmd(0x1760,0x42);cmd(0x176c,0x40);cmd(0x1784,0x22);
                cmd(0x17fc,6);push(0x40000000u|(28u<<18)|0x1818);
                for(unsigned i=0;i<4;i++){
                    push(word(i&1?112.f:16.f));push(word(i>=2?112.f:16.f));push(word(1.f));
                    push(word(i?1.f:-1.f));push(0xff808080);push(word(.5f));push(word(.5f));
                }
                cmd(0x17fc,0);
                /* Single sampler on the extended shader path, ten BC3 mip levels. */
                cmd(0x1b00,0x180000);cmd(0x1b04,0x079a0f29);cmd(0x1b14,0x02063e01);
                cmd(0x1e60,0x11102);cmd(0xac4,0xd8c120cc);cmd(0x264,0);
                cmd(0x1e44,0xc00);cmd(0xaa4,0);cmd(0xa64,0xffe8d2);cmd(0x28c,0x1880);
                cmd(0x358,0x1010101);cmd(0x17fc,6);push(0x40000000u|(28u<<18)|0x1818);
                for(unsigned i=0;i<4;i++){
                    push(word(i&1?112.f:16.f));push(word(i>=2?112.f:16.f));push(word(1.f));
                    push(word(1.f));push(0xff808080);push(word(.5f));push(word(.5f));
                }
                cmd(0x17fc,0);cmd(0x1b14,0x02060000);
                /* Two UV sets, swizzled RGBA + BC3, spare1 alpha interpolation. */
                cmd(0x35c,0);cmd(0x358,0x1010101);cmd(0x1e70,0x21);cmd(0x1e60,0x11102);
                cmd(0xac0,0xc1c90000);cmd(0x260,0xd1d91010);cmd(0x1e40,0xd0);cmd(0xaa0,0xd0);
                cmd(0xac4,0xcdddc83d);cmd(0x264,0xddddd83d);cmd(0x1e44,0xc00);cmd(0xaa4,0xc00);
                cmd(0x288,0xc00);cmd(0x28c,0x80);cmd(0xa60,0xff7f7f7f);
                cmd(0x1b00,0x100000);cmd(0x1b04,0x05610629);cmd(0x1b08,0x10101);
                cmd(0x1b40,0x110000);cmd(0x1b44,0x07710f29);cmd(0x1b48,0x10101);
                cmd(0x1b4c,0x4003ffc0);cmd(0x1b54,0x02042000);cmd(0x1788,0x22);
                cmd(0x1e9c,32);const unsigned dual_out[]={0,3,9,10};
                for(unsigned i=0;i<4;i++){cmd(0xb00,0);cmd(0xb04,(1u<<21)|(dual_out[i]<<9)|0x1b);cmd(0xb08,2u<<26);cmd(0xb0c,0xf800|(dual_out[i]<<3)|(i==3));}
                cmd(0x1ea0,32);cmd(0x17fc,5);push(0x40000000u|(27u<<18)|0x1818);
                for(unsigned i=0;i<3;i++){
                    push(word(i==1?112.f:16.f));push(word(i==2?112.f:16.f));push(word(1.f));push(word(1.f));
                    push(0xffffffff);push(word(.25f));push(word(.5f));push(word(.75f));push(word(.25f));
                }
                cmd(0x17fc,0);
                cmd(0x17fc,5);
                for(unsigned i=0;i<3;i++){
                    cmd(0x18c8,word(i==0?-.5f:.5f));cmd(0x18cc,word(.25f));
                    cmd(0x18d0,word(.75f));cmd(0x18d4,word(.5f));
                    cmd(0x1518,word(i==1?112.f:16.f));cmd(0x151c,word(i==2?112.f:16.f));
                    cmd(0x1520,word(1.f));cmd(0x1524,word(1.f));
                }
                cmd(0x17fc,0);cmd(0x30c,0);cmd(0x35c,0);
                cmd(0x200,640u<<16);cmd(0x204,480u<<16);cmd(0x208,0x128);
                cmd(0x20c,0x0a000a00);cmd(0x210,fb);cmd(0x214,0x200000);
            }
            /* A FLOAT3 scene before downsampling. Page 1 starts without a clear. */
            cmd(0x1e94,6);cmd(0x1ea0,0);cmd(0x310,0);
            cmd(0x1e70,1);cmd(0x1e60,0x10101);cmd(0xac0,0x08200000);cmd(0x260,0x18200000);
            cmd(0x1e40,0xc00);cmd(0xaa0,0xc00);cmd(0x288,0xc);cmd(0x28c,0x1c00);
            for(unsigned i=0;i<16;i++)cmd(0x1760+4*i,0);
            cmd(0x1720,0x400000);cmd(0x1760,0x1432);cmd(0x1744,0x40000c);cmd(0x1784,0x1422);
            for(unsigned t=1;t<4;t++)cmd(0x1b0c+64*t,0);
            cmd(0x1b00,0x8e00);cmd(0x1b04,0x03340c20);cmd(0x1b08,0x101);cmd(0x1b0c,0x4003ffc0);cmd(0x1b14,0x02060000);
            cmd(0x17fc,6);cmd(0x1810,0xff000000);cmd(0x17fc,0);
            cmd(0x200,320u<<16);cmd(0x204,240u<<16);cmd(0x208,0x113);
            cmd(0x20c,0x0a000280);cmd(0x210,0x02d70000);cmd(0x214,0);
            cmd(0x1d98,319u<<16);cmd(0x1d9c,239u<<16);cmd(0x1d90,0xf800); /* partial overwrite, no clear */
            cmd(0x304,0);cmd(0x308,0);cmd(0x30c,0);cmd(0x310,1);cmd(0x358,0x01010101);
            for(unsigned i=0;i<16;i++)cmd(0x1760+4*i,0);
            cmd(0x1760,0x42);cmd(0x176c,0x40);
            for(unsigned t=0;t<4;t++){
                unsigned m=0x1b00+0x40*t;
                cmd(0x1784+4*t,0x22);cmd(m,0x9200+t*64);cmd(m+4,0x11229);
                cmd(m+8,0x10303);cmd(m+0xc,0x4003ffc0);cmd(m+0x10,8u<<16);
                cmd(m+0x14,0x02042000);cmd(m+0x1c,0x20002);cmd(m+0x24,0xff000000);
                if(t==0){cmd(m,fb);cmd(m+0x10,2560u<<16);cmd(m+0x1c,(640u<<16)|480);}
            }
            cmd(0x1e9c,8);const unsigned outs[]={0,3,9,10,11,12};
            for(unsigned i=0;i<6;i++){cmd(0xb00,0);cmd(0xb04,(1u<<21)|(outs[i]<<9)|0x1b);cmd(0xb08,2u<<26);cmd(0xb0c,0xf800|(outs[i]<<3)|(i==5));}
            cmd(0x1ea0,8);cmd(0x1e94,6);
            cmd(0x1e70,0x8421);cmd(0x1e60,0x11102);
            cmd(0xac0,0x11c8c931);cmd(0xac4,0x11ccca31);cmd(0x260,0x11d8d931);cmd(0x264,0x11dcda31);
            cmd(0x1e40,0xc00);cmd(0x1e44,0xc00);cmd(0xaa0,0xc00);cmd(0xaa4,0xc00);
            cmd(0xa60,0x7f003f7f);cmd(0xa64,0xa8003f7f);
            cmd(0x288,0x110c0b00);cmd(0x28c,0x1c80);cmd(0x1e20,0xbf003f7f);
            cmd(0x1e68,0x7f800000);cmd(0x17fc,8);
            push(0x40000000u|(52u<<18)|0x1818);
            for(unsigned i=0;i<4;i++){
                push(word(i==1||i==2?300.f:20.f));push(word(i>=2?220.f:20.f));
                push(word(0));push(word(1));push(0xffffffff);
                for(unsigned t=0;t<4;t++){push(word(i==1||i==2?(t?2.f-.25f*t:640.f):0.f));push(word(i>=2?(t?2.f:480.f):0.f));}
            }
            cmd(0x17fc,0);
            /* Immediate TRIANGLES: three 16xfloat4 register snapshots = 192 words. */
            cmd(0x1e60,0x11104);cmd(0x288,0x0108090e);cmd(0x28c,0x80);
            cmd(0x1e20,0x80808080);cmd(0x1e24,0);cmd(0x310,0);
            const unsigned dst[]={0x10800,0x10900,0xc00,0x500};
            for(unsigned t=0;t<4;t++){
                unsigned m=0x1b00+64*t;
                cmd(m,fb);cmd(m+4,0x11229);cmd(m+8,0x10404);cmd(m+12,0x4003ffc0);
                cmd(m+16,2560u<<16);cmd(m+20,0x02032000);cmd(m+28,(640u<<16)|480);cmd(m+36,0xff000000);
                cmd(0xac0+4*t,0xc820c140u+(t<<24));cmd(0x260+4*t,0xd830d150u+(t<<24));
                cmd(0x1e40+4*t,dst[t]);cmd(0xaa0+4*t,dst[t]);cmd(0xa60+4*t,0x00bfbfbf);
            }
            cmd(0x17fc,5);
            for(unsigned i=0;i<3;i++){
                for(unsigned t=0;t<4;t++){
                    cmd(0x18c8+8*t,word((i==1?1280.f:0.f)+(t&1?0.5f:-0.5f)));
                    cmd(0x18cc+8*t,word((i==2?960.f:0.f)+(t&2?0.5f:-0.5f)));
                }
                cmd(0x1518,word(i==1?640.f:0.f));cmd(0x151c,word(i==2?480.f:0.f));
                cmd(0x1520,word(0.f));cmd(0x1524,word(1.f));
            }
            cmd(0x17fc,0);
            /* Weighted reduction into the next RGB565 level. */
            cmd(0x200,160u<<16);cmd(0x204,120u<<16);cmd(0x20c,0xa000140);cmd(0x210,0x02d98000);
            cmd(0x1e60,0x11102);cmd(0x288,0xc0d);cmd(0x1e20,0);
            cmd(0xac0,0xc8c1c9c2);cmd(0xac4,0xcac1cbc2);cmd(0x260,0xd8d1d9d2);cmd(0x264,0xdad1dbd2);
            cmd(0x1e40,0xc00);cmd(0xaa0,0xc00);cmd(0x1e44,0xd00);cmd(0xaa4,0xd00);
            cmd(0xa60,0x2d2d2d);cmd(0xa64,0x6b6b6b);cmd(0xa80,0xff6b6b6b);cmd(0xa84,0xff2d2d2d);
            for(unsigned t=0;t<4;t++){
                unsigned m=0x1b00+64*t;
                cmd(m,0x02d70000);cmd(m+4,0x11129);cmd(m+16,640u<<16);
                cmd(m+28,(320u<<16)|240);cmd(m+20,0x02042000);
            }
            cmd(0x17fc,5);
            for(unsigned i=0;i<3;i++){
                for(unsigned t=0;t<4;t++){
                    cmd(0x18c8+8*t,word((i==1?640.f:0.f)+(t&1?0.5f:-0.5f)));
                    cmd(0x18cc+8*t,word((i==2?480.f:0.f)+(t&2?0.5f:-0.5f)));
                }
                cmd(0x1518,word(i==1?320.f:0.f));cmd(0x151c,word(i==2?240.f:0.f));
                cmd(0x1520,word(0.f));cmd(0x1524,word(1.f));
            }
            cmd(0x17fc,0);
            /* Three samples and destination constant alpha, same extent. */
            cmd(0x210,0x02da4000);cmd(0x1e70,0x421);cmd(0x288,0xc00);
            cmd(0xac4,0xcac120cc);cmd(0x264,0xdad130dc);cmd(0x1e44,0xc00);cmd(0xaa4,0xc00);
            cmd(0xa60,0x656565);cmd(0xa64,0x656565);cmd(0xa80,0xff656565);cmd(0xa84,0);
            cmd(0x304,1);cmd(0x344,1);cmd(0x348,0x8003);cmd(0x34c,0x80000000);
            for(unsigned t=0;t<3;t++){
                unsigned m=0x1b00+64*t;
                cmd(m,0x02d98000);cmd(m+16,320u<<16);cmd(m+28,(160u<<16)|120);
            }
            cmd(0x17fc,5);
            for(unsigned i=0;i<3;i++){
                for(unsigned t=0;t<4;t++){
                    cmd(0x18c8+8*t,word((i==1?320.f:0.f)+(t&1?0.5f:-0.5f)));
                    cmd(0x18cc+8*t,word((i==2?240.f:0.f)+(t&2?0.5f:-0.5f)));
                }
                cmd(0x1518,word(i==1?320.f:0.f));cmd(0x151c,word(i==2?240.f:0.f));
                cmd(0x1520,word(0.f));cmd(0x1524,word(1.f));
            }
            cmd(0x17fc,0);
            cmd(0x304,0);
            for(unsigned t=0;t<4;t++){cmd(0x1b08+64*t,0x10303);cmd(0x1b14+64*t,0x02042000);}
            cmd(0xac0,0x11c8c931);cmd(0xac4,0x11ccca31);cmd(0x1e40,0xc00);cmd(0x1e44,0xc00);
            cmd(0xa60,0x7f003f7f);cmd(0xa64,0xa8003f7f);cmd(0x1e20,0xbf003f7f);
            /* A second pass samples the produced RGB565 target. */
            cmd(0x310,0);cmd(0x200,640u<<16);cmd(0x204,480u<<16);cmd(0x208,0x128);cmd(0x20c,0x0a000a00);
            cmd(0x210,fb);cmd(0x214,0x200000);
            cmd(0x1e70,0x8421);cmd(0x1e60,0x11102);
            cmd(0x260,0);cmd(0x264,0xdbd41010);cmd(0xaa0,0);cmd(0xaa4,0xc0);
            cmd(0x288,0xc);cmd(0x28c,0x1c80);cmd(0xa64,0xbf003f7f);cmd(0x1e20,0);
            CHECK(xr_guest_store(&mem,0x9400,8,0x000000000000ffffULL));
            CHECK(xr_guest_store(&mem,0x9408,8,0x00000000f800f800ULL));
            for(unsigned t=0;t<3;t++){unsigned m=0x1b00+0x40*t;cmd(m,0x02d70000);cmd(m+4,0x11129);cmd(m+0x10,640u<<16);cmd(m+0x1c,(320u<<16)|240);}
            if(page){ /* Sample the active color attachment through a fenced copy. */
                cmd(0x1bc0,fb);cmd(0x1bc4,0x11229);cmd(0x1bd0,2560u<<16);cmd(0x1bdc,(640u<<16)|480);
            }else{cmd(0x1bc0,0x9400);cmd(0x1bc4,0x02210f29);}
            cmd(0x17fc,8);push(0x40000000u|(52u<<18)|0x1818);
            for(unsigned i=0;i<4;i++){
                push(word(i==1||i==2?640.f:0.f));push(word(i>=2?480.f:0.f));push(word(0));push(word(1));push(0xffffffff);
                for(unsigned t=0;t<4;t++){push(word(i==1||i==2?(t==3?(page?640.f:1.f):320.f):0.f));push(word(i>=2?(t==3?(page?480.f:1.f):240.f):0.f));}
            }
            cmd(0x17fc,0);
            /* Resolve the 160x120 filtered image and an active framebuffer snapshot. */
            cmd(0x1e70,0x21);cmd(0x1e60,0x11101);cmd(0x1b8c,0);cmd(0x1bcc,0);
            cmd(0xac0,0xc9d120c8);cmd(0x260,0xd8301010);cmd(0x1e40,0x10c00);cmd(0xaa0,0xc0);
            cmd(0x288,0xc00);cmd(0x28c,0x1c80);cmd(0xa60,page?0x40000000:0);
            cmd(0x1b00,fb);cmd(0x1b04,0x11229);cmd(0x1b10,2560u<<16);cmd(0x1b1c,(640u<<16)|480);
            cmd(0x1b40,0x02da4000);cmd(0x1b44,0x11129);cmd(0x1b50,320u<<16);cmd(0x1b5c,(160u<<16)|120);
            cmd(0x17fc,8);
            for(unsigned i=0;i<4;i++){
                float x=i==1||i==2?640.f:0.f,y=i>=2?480.f:0.f;
                cmd(0x18c8,word(x));cmd(0x18cc,word(y));cmd(0x18d0,word(x*.25f));cmd(0x18d4,word(y*.25f));
                cmd(0x1518,word(x));cmd(0x151c,word(y));cmd(0x1520,0);cmd(0x1524,word(1.f));
            }
            cmd(0x17fc,0);cmd(0x12c,0);cmd(0x130,0);
            CHECK(run());s=hal_xr_nv2a_stats();CHECK(s.accepted==old.accepted+7+4*page&&s.frames==old.frames+1&&!s.rejected);
            CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
            s=hal_xr_nv2a_stats();CHECK(s.offscreen_passes==old.offscreen_passes+4+6*page&&s.offscreen_samples==old.offscreen_samples+17+page);
            CHECK(s.draws_presented==old.draws_presented+3&&!s.render_errors);
            CHECK(!s.texture_fail_reason&&!s.dropped);CHECK(!s.alias_reason);
            CHECK(s.scene_resolves==old.scene_resolves+1);
            CHECK(s.four_submitted==old.four_submitted+4);CHECK(s.four_presented==old.four_presented+4);
        }
        /* Clear alpha to zero, draw RGB into the scene, then source-over a blue background. */
        pre=hal_xr_nv2a_stats();pos=0x4000;
        cmd(0x200,640u<<16);cmd(0x204,480u<<16);cmd(0x208,0x128);cmd(0x20c,0x0a000a00);
        cmd(0x210,0x02c44000);cmd(0x214,0x02b18000);cmd(0x1d98,639u<<16);cmd(0x1d9c,479u<<16);
        cmd(0x1d90,0x00ff0000);cmd(0x1d94,0xf0);
        cmd(0x1e94,6);cmd(0x1ea0,0);cmd(0x310,0);cmd(0x304,0);cmd(0x300,0);cmd(0x308,0);cmd(0x30c,0);
        cmd(0x1e70,1);cmd(0x1e60,0x10101);cmd(0xac0,0x08200000);cmd(0x260,0x18200000);
        cmd(0x1e40,0xc00);cmd(0xaa0,0xc00);cmd(0x288,0xc);cmd(0x28c,0x1c00);
        for(unsigned i=0;i<16;i++)cmd(0x1760+4*i,0);
        cmd(0x1720,0x400000);cmd(0x1760,0x1432);cmd(0x1744,0x40000c);cmd(0x1784,0x1422);
        for(unsigned i=1;i<4;i++)cmd(0x1b0c+64*i,0);
        cmd(0x358,0x10101);cmd(0x1b00,0x8e00);cmd(0x1b04,0x03340c20);cmd(0x1b08,0x101);cmd(0x1b0c,0x4003ffc0);cmd(0x1b14,0x02060000);
        cmd(0x17fc,6);cmd(0x1810,0x02000000);cmd(0x17fc,0);
        cmd(0x210,0x028c0000);cmd(0x1d90,0xff0000ff);cmd(0x1d94,0xf0);
        cmd(0x304,1);cmd(0x344,0x302);cmd(0x348,0x303);cmd(0x350,0x8006);
        cmd(0x1b00,0x02c44000);cmd(0x1b04,0x11229);cmd(0x1b08,0x10303);cmd(0x1b10,2560u<<16);
        cmd(0x1b14,0x02042000);cmd(0x1b1c,(640u<<16)|480);
        cmd(0x17fc,6);cmd(0x1810,0x02000000);cmd(0x17fc,0);cmd(0x12c,0);cmd(0x130,0);
        CHECK(run());CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        s=hal_xr_nv2a_stats();CHECK(s.opaque_rt_binds==pre.opaque_rt_binds+1);
        CHECK(s.offscreen_samples==pre.offscreen_samples+1&&!s.render_errors&&!s.dropped);
        /* Draw with the same programmable material as the preceding
         * ordered resolve. Exercise both an odd strip and a shared edge. */
        pre=s;
        pos=0x4000;
        cmd(0x17fc,6);push(0x40041800);push(0x00010000);
        cmd(0x1808,2);cmd(0x17fc,0);
        cmd(0x17fc,5);push(0x40041800);push(0x00010000);
        push(0x40081800);push(0x00000002);push(0x00010002);
        cmd(0x17fc,0);cmd(0x12c,0);cmd(0x130,0);
        CHECK(run());
        CHECK(xr_pb_method_state(0,0x17fc,&retained)&&retained==0);
        CHECK(xr_pb_method_state(0,0x1800,&retained)&&retained==0x00010002);
        CHECK(xr_pb_method_state(0,0x1808,&retained)&&retained==2);
        CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        s=hal_xr_nv2a_stats();
        CHECK(s.frames==pre.frames+1&&!s.render_errors&&!s.rejected&&!s.dropped);
        CHECK(s.draws_presented==pre.draws_presented+2);
        xr_telemetry_end();pos=0x4000;cmd(0x320,0);cmd(0x324,0);cmd(0x1d84,0);cmd(0x1760,0x1042);cmd(0x1768,0);cmd(0x300,0);CHECK(run());
        pos=0x4000;cmd(0x37c,0x1d01);cmd(0x1e94,6);cmd(0x1ea0,135);CHECK(run()&&!xr_pb_faulted());
        long log_start=report?ftell(report):-1;CHECK(report&&xr_telemetry_begin(report));
        pos=0x4000;cmd(0x17fc,5);cmd(0x1810,0x02000000);cmd(0x17fc,0);CHECK(!run()&&xr_pb_faulted());
        xr_telemetry_end();bool logged=false;
        if(report&&log_start>=0&&fseek(report,log_start,SEEK_SET)==0){char line[1024];while(fgets(line,sizeof line,report))if(strstr(line,"telemetry=nv2a_draw_rejected phase=end")&&strstr(line,"pos_type=")&&strstr(line,"tex_format="))logged=true;fseek(report,0,SEEK_END);}
        CHECK(logged);
        CHECK(hal_xr_nv2a_stats().frames==39&&hal_xr_nv2a_stats().draws_presented==89);
        s=hal_xr_nv2a_stats();CHECK(s.probe_attempts>0&&s.probe_attempts<=4);if(report)fprintf(report,"probe_readable=%u probe_samples=%u probe_changed=%u probe_nonblack=%u probe_nonuniform=%u probe_hash=%08x\n",s.probe_ok,s.probe.samples,s.probe.changed,s.probe.nonblack,s.probe.nonuniform,s.probe.hash);
        /* Synthetic YUY2: two rows, padded stride; base and offset distinct.
         * 0x8900 is BASE0, 0x8700 is the hardware buffer doorbell. */
        XrMmioDevice bus=xr_nv2a_bus(gpu);xr_pvideo_set_sink(gpu,video_test_sink,NULL);
        CHECK(xr_guest_store(&mem,0x8608,4,0x80eb8010));
        CHECK(xr_guest_store(&mem,0x8610,4,0xf0515a51));
        uint64_t reg=0;
        for(unsigned bank=0;bank<2;bank++){
            unsigned i=bank*4,bit=1u<<(bank*4);
            CHECK(bus.write(bus.ctx,0x8900+i,4,0x8600));
            CHECK(bus.write(bus.ctx,0x8908+i,4,0xff));
            CHECK(bus.write(bus.ctx,0x8920+i,4,8));
            CHECK(bus.write(bus.ctx,0x8928+i,4,0x20002));
            CHECK(bus.write(bus.ctx,0x8950+i,4,0x20002));
            CHECK(bus.write(bus.ctx,0x8958+i,4,0x10008));
            CHECK(bus.write(bus.ctx,0x8140,4,bit));
            CHECK(bus.write(bus.ctx,0x8700,4,bit));
            CHECK(bus.read(bus.ctx,0x8700,4,&reg)&&reg==bit);
            xr_nv2a_tick(gpu);
            CHECK(bus.read(bus.ctx,0x8700,4,&reg)&&reg==0);
            CHECK(bus.read(bus.ctx,0x8100,4,&reg)&&(reg&bit));
            CHECK(bus.write(bus.ctx,0x8100,1,bit));
            CHECK(bus.read(bus.ctx,0x8100,4,&reg)&&!(reg&bit));
            CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        }
        CHECK(video_samples==2&&hal_xr_pvideo_frames()==2);
        CHECK(bus.write(bus.ctx,0x8704,4,1));CHECK(bus.write(bus.ctx,0x8700,4,1));xr_nv2a_tick(gpu);
        CHECK(video_samples==2&&!hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        xr_pvideo_set_sink(gpu,NULL,NULL);
        hal_xr_nv2a_unregister();
    }
    if(exec)xr_pb_shutdown();if(loaded)hal_xr_shader_free(&shader);if(gx)hal_gx2_shutdown();xr_nv2a_destroy(gpu);
}
static void audio_test(void){
    XrApuVoices *v=xr_apu_voices_create(&mem);CHECK(v!=NULL);if(!v)return;
    /* Numeric PCM test pattern, not a musical recording. */
    uint8_t pcm[]={0x00,0x10,0x00,0x20,0x00,0x30,0x00,0x40};CHECK(xr_apu_dma_write(&mem,0x9001,pcm,sizeof pcm));
    XrApuVoiceConfig c={.address=0x9001,.frames=4,.channels=1,.step_q16=65536,.gain_l=.5f,.gain_r=.5f};
    CHECK(xr_apu_voice_start(v,0,&c));CHECK(!xr_apu_voice_mix(v,2,reject_pcm));CHECK(xr_apu_voice_mix(v,2,capture)&&received==2&&last_pcm[0]>2000&&last_pcm[0]<2100&&last_pcm[1]==last_pcm[0]&&last_pcm[2]>4000);
    CHECK(xr_apu_voice_mix(v,2,capture)&&!xr_apu_voice_active(v,0));c.loop=true;c.loop_start=1;c.loop_end=4;c.step_q16=32768;CHECK(xr_apu_voice_start(v,0,&c));CHECK(xr_apu_voice_start(v,1,&c));CHECK(xr_apu_voice_mix(v,32,capture)&&xr_apu_voice_active(v,0)&&xr_apu_voice_active(v,1));
    c.address=XR_APU_BASE;CHECK(!xr_apu_voice_start(v,2,&c));
    hal_xr_audio_prepare();bool ax=xa2_init()!=0;CHECK(ax);if(ax){for(unsigned i=0;i<16;i++)CHECK(xr_apu_voice_mix(v,32,xa2_submit_samples));xa2_expect_drain();for(unsigned i=0;i<30;i++){hal_xr_audio_pump();xr_sleep_ns(2000000);}CHECK(xa2_samples_played()>0);xa2_shutdown();}
    xr_apu_voices_destroy(v);
}
static void adpcm_test(void){
    uint8_t mono[36]={0},stereo[72]={0};int16_t decoded[128];
    mono[0]=0x34;mono[1]=0x12;mono[3]=0x77; /* reserved is ignored */
    CHECK(xr_apu_decode_adpcm(mono,sizeof mono,1,decoded,64));
    CHECK(decoded[0]==0x1234&&decoded[63]==0x1234);
    mono[0]=0;mono[1]=0;mono[4]=0x71;
    CHECK(xr_apu_decode_adpcm(mono,sizeof mono,1,decoded,64)&&decoded[0]==0&&decoded[1]==1&&decoded[2]==12);
    mono[0]=0xfe;mono[1]=0x7f;mono[2]=88;mono[4]=0x07;
    CHECK(xr_apu_decode_adpcm(mono,sizeof mono,1,decoded,64)&&decoded[1]==32767);
    stereo[1]=0x10;stereo[5]=0xf0;stereo[8]=1;stereo[12]=9;
    CHECK(xr_apu_decode_adpcm(stereo,sizeof stereo,2,decoded,128)&&decoded[0]==4096&&decoded[1]==-4096&&decoded[2]==4097&&decoded[3]==-4097);
    CHECK(!xr_apu_decode_adpcm(stereo,71,2,decoded,128));
    CHECK(!xr_apu_decode_adpcm(stereo,72,2,decoded,127));
    CHECK(!xr_apu_decode_adpcm(stereo,72,3,decoded,128));
    uint8_t blocks[72]={0};blocks[1]=0x20;blocks[37]=0x40;
    CHECK(xr_apu_dma_write(&mem,0xd001,blocks,sizeof blocks));
    XrApuVoices *v=xr_apu_voices_create(&mem);CHECK(v!=NULL);if(!v)return;
    XrApuVoiceConfig c={.address=0xd001,.frames=128,.channels=1,.step_q16=65536,.gain_l=.5f,.gain_r=.5f,.format=XR_APU_XBOX_ADPCM};
    CHECK(xr_apu_voice_start(v,0,&c));
    CHECK(xr_apu_voice_mix(v,32,capture)&&last_pcm[0]>4000&&last_pcm[0]<4200);
    CHECK(xr_apu_voice_mix(v,32,capture));
    CHECK(xr_apu_voice_mix(v,32,capture)&&last_pcm[0]>8100&&last_pcm[0]<8300);
    CHECK(xr_apu_voice_mix(v,32,capture)&&!xr_apu_voice_active(v,0));
    c.loop=true;c.loop_start=0;c.loop_end=128;
    CHECK(xr_apu_voice_start(v,0,&c));
    hal_xr_audio_prepare();bool ax=xa2_init()!=0;CHECK(ax);
    if(ax){for(unsigned i=0;i<16;i++)CHECK(xr_apu_voice_mix(v,32,xa2_submit_samples));xa2_expect_drain();for(unsigned i=0;i<30;i++){hal_xr_audio_pump();xr_sleep_ns(2000000);}CHECK(xa2_samples_played()>0);xa2_shutdown();}
    c.address=XR_RAM_BYTES-35;CHECK(!xr_apu_voice_start(v,0,&c));
    xr_apu_voices_destroy(v);
}
static void icall_test(const char *root){
    XrGuestPages *pages=xr_pages_create(&mem,0x200000,0x200000);XrMounts mounts={root,root,root,root};XrNt *nt=xr_nt_create(&mounts);CHECK(pages&&nt);XrGuestThread a={0},b={0};XrIcallTable *table=xr_icall_create(4);CHECK(table!=NULL);
    if(!pages||!nt||!table)goto done;
    CHECK(xr_guest_store(&mem,0xa000,4,0x12345678));CHECK(xr_thread_guest_init(&a,&mem,pages,65536,0xa000,4,12));CHECK(xr_thread_guest_init_xbe(&b,&mem,pages,65536,0xa000,4,12));
    if(!a.fs||!b.fs)goto done;uint64_t u=0;CHECK(a.fs!=b.fs&&a.tls!=b.tls);CHECK(xr_guest_load(&mem,a.tls,4,&u)&&u==0x12345678);CHECK(xr_guest_load(&mem,a.tls+4,8,&u)&&u==0);CHECK(xr_fs_load(&a,0x18,4,&u)&&u==a.fs);CHECK(xr_fs_store(&a,0x100,4,99));CHECK(xr_fs_load(&b,0x100,4,&u)&&u==0);
    CHECK(xr_guest_load(&mem,b.tls,4,&u)&&u==b.tls+4);CHECK(xr_fs_load(&b,4,4,&u)&&u-b.tls==20);CHECK(xr_guest_load(&mem,b.kthread+0x28,4,&u)&&u==b.tls);
    CHECK(xr_guest_attach(&a,OS_THREAD_SPECIFIC_10));CHECK(xr_guest_current(OS_THREAD_SPECIFIC_10)==&a);CHECK(!xr_guest_attach(&b,OS_THREAD_SPECIFIC_10));
    XrThread *worker=xr_thread_start(guest_thread_probe,&b,65536,16);int code=0;CHECK(worker!=NULL);if(worker)CHECK(xr_thread_join(&worker,&code)&&code==1);CHECK(xr_guest_current(OS_THREAD_SPECIFIC_10)==&a);CHECK(xr_guest_detach(&a,OS_THREAD_SPECIFIC_10));
    XrImports r={&mem,nt,pages};uint32_t value=0xc001cafe;CHECK(xr_icall_add(table,0x12000,guest_fn,&value));CHECK(xr_icall_seal(table));CHECK(xr_icall(table,&r,&a,0x12000)&&a.frame.eax==value);CHECK(!xr_icall(table,&r,&a,0x12004));
    CHECK(xr_guest_store(&mem,0xb000,4,0x8000007e));CHECK(xr_guest_store(&mem,0xb004,4,0x8000007f));CHECK(xr_guest_store(&mem,0xb008,4,0x80000121));CHECK(xr_guest_store(&mem,0xb00c,4,0x80000fff));
    CHECK(!xr_thunks_bind(&mem,0xb000,4));CHECK(xr_guest_load(&mem,0xb000,4,&u)&&u==0x8000007e);CHECK(xr_thunks_bind(&mem,0xb000,3));
    CHECK(xr_guest_load(&mem,0xb000,4,&u)&&xr_icall(table,&r,&a,(uint32_t)u));uint64_t counter=(uint64_t)a.frame.edx<<32|a.frame.eax;
    CHECK(xr_guest_load(&mem,0xb004,4,&u)&&xr_icall(table,&r,&a,(uint32_t)u)&&a.frame.eax>0&&a.frame.edx==0);xr_sleep_ns(2000000);CHECK(xr_guest_load(&mem,0xb000,4,&u)&&xr_icall(table,&r,&a,(uint32_t)u)&&(((uint64_t)a.frame.edx<<32)|a.frame.eax)>counter);
    CHECK(xr_memory_write(&mem,0xc000,"sample",7));a.frame.esp-=8;CHECK(xr_guest_store(&mem,a.frame.esp,4,0xc100)&&xr_guest_store(&mem,a.frame.esp+4,4,0xc000));CHECK(xr_guest_load(&mem,0xb008,4,&u)&&xr_icall(table,&r,&a,(uint32_t)u)&&a.frame.eax==0&&a.frame.esp==a.tls);CHECK(xr_guest_load(&mem,0xc100,2,&u)&&u==6);
    a.frame.esp-=8;CHECK(xr_guest_store(&mem,a.frame.esp,4,a.stack)&&xr_guest_store(&mem,a.frame.esp+4,4,0xc200));CHECK(xr_import_dispatch(&r,217,&a.frame)&&a.frame.eax==0);CHECK(xr_guest_load(&mem,0xc210,4,&u)&&u==0x1000);
    a.frame.esp-=4;CHECK(xr_guest_store(&mem,a.frame.esp,4,0xc300));CHECK(xr_import_dispatch(&r,128,&a.frame)&&a.frame.eax==0);CHECK(xr_guest_load(&mem,0xc300,8,&u)&&u>UINT64_C(125911584000000000));
    XrGuestThread tls={0};uint32_t dir[]={0xa000,0xa008,0xc400,0xc500,12,0};
    for(unsigned i=0;i<6;i++)CHECK(xr_guest_store(&mem,0xc600+4*i,4,dir[i]));
    CHECK(xr_guest_store(&mem,0xc500,4,0x12000));
    CHECK(!xr_thread_guest_init_tls_directory(&tls,&mem,pages,65536,0xc600)&&tls.fs==0);
    CHECK(xr_guest_store(&mem,0xc500,4,0)&&xr_guest_store(&mem,0xa004,4,0xabcdef01));
    CHECK(xr_thread_guest_init_tls_directory(&tls,&mem,pages,65536,0xc600));
    CHECK(xr_guest_load(&mem,tls.tls+8,4,&u)&&u==0xabcdef01);
    CHECK(xr_guest_load(&mem,0xc400,4,&u)&&u==0u-tls.tls_block_bytes/4);
    xr_thread_guest_destroy(&tls);
done:xr_thread_guest_destroy(&a);xr_thread_guest_destroy(&b);xr_icall_destroy(table);xr_nt_destroy(nt);xr_pages_destroy(pages);
}
static void input_latch_test(void){
    {
        XrPbWrites w={0};
        uint32_t offset,n;
        xr_pb_writes_reset(&w);
        uint64_t first=w.epoch;
        xr_pb_written(&w,8,16);
        xr_pb_written(&w,48,64);
        CHECK(xr_pb_dirty_span(&w,first,16,32,&offset,&n)&&n==0);
        xr_pb_written(&w,10,17);
        CHECK(xr_pb_dirty_span(&w,first,16,32,&offset,&n)&&offset==0&&n==1);
        uint64_t prev=w.epoch;
        xr_pb_written(&w,47,51);
        CHECK(xr_pb_dirty_span(&w,prev,16,32,&offset,&n)&&offset==31&&n==1);
        CHECK(xr_pb_dirty_span(&w,first,16,32,&offset,&n)&&offset==0&&n==32);
        xr_pb_writes_reset(&w);
        CHECK(!xr_pb_dirty_span(&w,prev,16,32,&offset,&n));
        prev=w.epoch;
        for(unsigned i=0;i<XR_PB_WRITES;i++)xr_pb_written(&w,24,28);
        CHECK(xr_pb_dirty_span(&w,prev,16,32,&offset,&n)&&offset==8&&n==4);
        xr_pb_written(&w,24,28);
        CHECK(!xr_pb_dirty_span(&w,prev,16,32,&offset,&n));
    }
    HalButtonLatch l={0};
    hal_button_latch_update(&l,HAL_INPUT_A,0);
    hal_button_latch_update(&l,0,0);
    CHECK(hal_button_latch_read(&l)==HAL_INPUT_A);
    CHECK(hal_button_latch_read(&l)==0);
    hal_button_latch_update(&l,0,HAL_INPUT_START);
    CHECK(hal_button_latch_read(&l)==HAL_INPUT_START);
    CHECK(hal_button_latch_read(&l)==0);
    hal_button_latch_update(&l,HAL_INPUT_A|HAL_INPUT_START,0);
    CHECK(hal_button_latch_read(&l)==3&&hal_button_latch_read(&l)==3);
    hal_button_latch_update(&l,0,0);CHECK(hal_button_latch_read(&l)==0);
}
int main(void){WHBProcInit();if(!WHBMountSdCard()){WHBProcShutdown();return 2;}const char *root=WHBGetSdCardMountPath();char path[512];snprintf(path,sizeof path,"%s/xr-connected-subset.txt",root);report=fopen(path,"w+");CHECK(xr_memory_init(&mem));if(mem.ram){input_latch_test();render_test();audio_test();adpcm_test();icall_test(root);xr_memory_shutdown(&mem);}if(report){fprintf(report,"checks=%u\nfail=%u\n",checks,fail);fclose(report);}WHBUnmountSdCard();WHBProcShutdown();return fail?1:0;}
