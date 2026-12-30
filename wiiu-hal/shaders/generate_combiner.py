"""Emit a straight-line GLSL implementation of an NV2A combiner program.
Register layout and math match xboxrecomp's nv2a_combiner.h/.c.
Constants are uniforms, never baked into the program key. Input JSON words
may be integers or hex strings. Texture shader support: independent 2D
sampling (mode 1) or disabled (mode 0), 2D plus cube (0x61), signed G8B8 bump (0xc1), T0 passthrough (4); all others rejected.
"""
import argparse, json
from pathlib import Path

def generate(p):
    ctl=p["control"]; stages=ctl&255; modes=p["shader"]
    if not 0<=stages<=8 or ctl & ~0x111ff: raise ValueError("combiner control")
    if modes not in (4,0x61,0xc1) and (modes>>20 or any((modes>>(5*i)&31) not in (0,1) for i in range(4))): raise ValueError("texture program")
    validin={0,1,2,3,4,5,8,9,10,11,12,13}
    validout={0,4,5,8,9,10,11,12,13}
    vert=["#version 430","layout(location=0) in vec4 aPosition;",
          "layout(location=1) in vec4 aColor;","layout(location=2) in vec4 aSecondary;"]
    frag=["#version 430","layout(location=0) in vec4 vColor;","layout(location=1) in vec4 vSecondary;",
          "layout(std140,binding=1) uniform CombinerBlock { vec4 factors[19]; };",
          "layout(location=0) out vec4 fragColor;"]
    for i in range(4):
        vert += [f"layout(location={3+i}) in vec2 aUV{i};",f"layout(location={2+i}) out vec2 vUV{i};"]
        # Keep the reflection bank separate from ordinary draws on units 0..3.
        binding=i+3 if modes==0x61 and i else i
        frag += [f"layout(location={2+i}) in vec2 vUV{i};",f"layout(binding={binding}) uniform sampler2D t{i};"]
    vert += ["layout(location=0) out vec4 vColor;","layout(location=1) out vec4 vSecondary;",
             "void main(){ gl_Position=aPosition; vColor=aColor; vSecondary=aSecondary;"]
    vert += [f"vUV{i}=aUV{i};" for i in range(4)]+["}"]
    if modes==0x61:
        frag += [f"layout(binding={i+3}) uniform sampler2D t{i};" for i in range(4,7)]
    frag += ["void main(){"]+[f"vec4 r{i}=vec4(0.0);" for i in range(16)]
    frag += ["r4=vColor; r5=vSecondary;"]  # fog unsupported unless input zero
    frag += [f"r{8+i}=texture(t{i},vUV{i});" for i in range(4) if (modes>>(5*i)&31)==1]
    if modes==4:
        frag += ["r8=clamp(vec4(vUV0,vUV1),0.0,1.0);"]
    if modes==0xc1:
        if stages>7: raise ValueError("bump matrix requires factor slot 14")
        # Signed bytes are biased before filtering. NV2A stores the matrix by column.
        frag += ["vec2 dsdt=(r8.bg*255.0-vec2(128.0))/127.0;",
                 "vec4 bm=factors[14];",
                 "r9=texture(t1,vUV1+bm.xy*dsdt.x+bm.zw*dsdt.y);"]
    if modes==0x61:
        # Normalize by the dominant magnitude, exactly as nv2a_cube_face.
        # The scale cancels in a cube lookup. Use the -X center for a
        # degenerate interpolant, even if the GPU flushes it to zero.
        # Clamp before filtering to guard reciprocal rounding at ties.
        frag += ["""vec3 raw=vec3(vUV1,vUV2.x);
vec3 mag=abs(raw);
float major=max(max(mag.x,mag.y),mag.z);
vec3 dir=raw/max(major,1.0e-12);
if(!(major>1.0e-12)) dir=vec3(-1.0,0.0,0.0);
mag=abs(dir);
vec2 st;
int face;
if(mag.x>=mag.y && mag.x>=mag.z){
    face=dir.x>0.0?0:1;
    st=vec2(dir.x>0.0?-dir.z:dir.z,-dir.y);
}else if(mag.y>=mag.z){
    face=dir.y>0.0?2:3;
    st=vec2(dir.x,dir.y>0.0?dir.z:-dir.z);
}else{
    face=dir.z>0.0?4:5;
    st=vec2(dir.z>0.0?dir.x:-dir.x,-dir.y);
}
st=clamp(0.5*(st+1.0),vec2(0.0),vec2(1.0));"""]
        frag += [f"if(face=={i}) r9=textureLod(t{i+1},st,0.0);" for i in range(6)]
    # Single-texture fog programs reserve secondary RGBA for fog color and factor.
    if p.get("fog_secondary"):frag += ["r3=vSecondary;"]
    if p.get("fog_disabled"):frag += ["r3.a=1.0;"]
    frag += ["r12.a=r8.a;"]
    def inp(b,alpha=False,final=False,i=None):
        reg=b&15; a=b&16; m=b>>5
        if reg not in validin and not(final and reg in (14,15)): raise ValueError("input register")
        # With fog disabled A = fog.a = 1 makes final C irrelevant.
        if reg==5 and p.get("fog_secondary"):
            raise ValueError("secondary color is reserved for fog")
        if reg==3 and not p.get("fog_secondary"):
            if not p.get("fog_disabled") or (not a and not (final and i==2 and byt(p["final0"],0)==0x13)):
                raise ValueError("requires variable fog input")
        t=f"r{reg}"+(".a" if a else ".b") if alpha else (f"vec3(r{reg}.a)" if a else f"r{reg}.rgb")
        z="0.0" if alpha else "vec3(0.0)"; one="1.0" if alpha else "vec3(1.0)"
        if final:
            if m>1: raise ValueError("final input mapping")
            q=f"clamp({t},{z},{one})"; return f"({one}-{q})" if m else q
        q=f"max({t},{z})"
        return [q,f"({one}-clamp({t},{z},{one}))",f"(2.0*{q}-{one})",f"({one}-2.0*{q})",
                f"({q}-0.5)",f"(0.5-{q})",t,f"(-{t})"][m]
    def outmap(x,m):
        if m not in (0,1,2,3,4,6): raise ValueError("output map")
        v={0:x,1:f"({x}-0.5)",2:f"(2.0*{x})",3:f"(2.0*({x}-0.5))",4:f"(4.0*{x})",6:f"(0.5*{x})"}[m]
        return f"clamp({v},-1.0,1.0)"
    def byt(w,i):return w>>(24-8*i)&255
    for s in range(stages):
        ci,ai,co,ao=(p[k][s] for k in ("color_icw","alpha_icw","color_ocw","alpha_ocw"))
        if co>>20 or ao&~0x3cfff: raise ValueError("output flags")
        frag += ["{",f"r1=factors[{2*(s if ctl&0x1000 else 0)}]; r2=factors[{2*(s if ctl&0x10000 else 0)+1}];"]
        if (co|ao)&0x4000:
            frag+=["bool sel=r12.a>=0.5;" if ctl&0x100 else "bool sel=mod(floor(clamp(r12.a,0.0,1.0)*255.0+0.5),2.0)>=1.0;"]
        for alpha,ic,oc,prefix,typ in ((False,ci,co,"c","vec3"),(True,ai,ao,"a","float")):
            for i,n in enumerate("ABCD"): frag += [f"{typ} {prefix}{n}={inp(byt(ic,i),alpha)};"]
            frag += [f"{typ} {prefix}AB="+(f"vec3(dot({prefix}A,{prefix}B))" if not alpha and oc&0x2000 else f"{prefix}A*{prefix}B")+";",
                     f"{typ} {prefix}CD="+(f"vec3(dot({prefix}C,{prefix}D))" if not alpha and oc&0x1000 else f"{prefix}C*{prefix}D")+";",
                     f"{typ} {prefix}S="+(f"(sel?{prefix}CD:{prefix}AB)" if oc&0x4000 else f"{prefix}AB+{prefix}CD")+";"]
        for oc,prefix,lane in ((co,"c","rgb"),(ao,"a","a")):
            for shift,name in ((4,"AB"),(0,"CD"),(8,"S")):
                dst=oc>>shift&15
                if dst not in validout: raise ValueError("output register")
                if dst:frag += [f"r{dst}.{lane}={outmap(prefix+name,oc>>15&7)};"]
        for bit,shift,name in ((19,4,"AB"),(18,0,"CD")):
            dst=co>>shift&15
            if co&(1<<bit) and dst:frag += [f"r{dst}.a={outmap('c'+name+'.b',co>>15&7)};"]
        frag += ["}"]
    f0,f1=p["final0"],p["final1"]
    if f1&31:raise ValueError("final flags")
    frag += ["r1=factors[16]; r2=factors[17];",
             f"r15.rgb={inp(byt(f1,0),final=True)}*{inp(byt(f1,1),final=True)};",
             "r14.rgb="+("1.0-clamp(r5.rgb,0.0,1.0)" if f1&64 else "clamp(r5.rgb,0.0,1.0)")+"+("+("1.0-clamp(r12.rgb,0.0,1.0)" if f1&32 else "clamp(r12.rgb,0.0,1.0)") + ");"]
    if f1&128:frag += ["r14.rgb=clamp(r14.rgb,0.0,1.0);"]
    for i,n in enumerate("ABCD"):frag += [f"vec3 {n}={inp(byt(f0,i),final=True,i=i)};"]
    frag += [f"fragColor=vec4(clamp(A*B+(1.0-A)*C+D,0.0,1.0),{inp(byt(f1,2),alpha=True,final=True)});","if(factors[18].x>0.5){ vec2 p=mod(floor(gl_FragCoord.xy),4.0); vec2 lo=mod(p,2.0); vec2 hi=floor(p/2.0); float b0=2.0*lo.x+3.0*lo.y-4.0*lo.x*lo.y; float b1=2.0*hi.x+3.0*hi.y-4.0*hi.x*hi.y; float threshold=(4.0*b0+b1+0.5)/16.0; vec3 n=vec3(31.0,63.0,31.0); fragColor.rgb=floor(clamp(fragColor.rgb*n+threshold,vec3(0.0),n))/n; }","}"]
    return "\n".join(vert)+"\n","\n".join(frag)+"\n"
if __name__=="__main__":
    a=argparse.ArgumentParser();a.add_argument("json",type=Path);a.add_argument("out",type=Path);args=a.parse_args()
    def convert(v):return [convert(x) for x in v] if isinstance(v,list) else int(v,0) if isinstance(v,str) else v
    p={k:convert(v) for k,v in json.loads(args.json.read_text()).items()}
    v,f=generate(p)
    args.out.mkdir(parents=True,exist_ok=True)
    (args.out/"kelvin.vert").write_text(v);(args.out/"kelvin.frag").write_text(f)
