#version 430
layout(location=0) in vec4 vColor;
layout(location=1) in vec4 vSecondary;
layout(std140,binding=1) uniform CombinerBlock { vec4 factors[19]; };
layout(location=0) out vec4 fragColor;
layout(location=2) in vec2 vUV0;
layout(binding=0) uniform sampler2D t0;
layout(location=3) in vec2 vUV1;
layout(binding=4) uniform sampler2D t1;
layout(location=4) in vec2 vUV2;
layout(binding=5) uniform sampler2D t2;
layout(location=5) in vec2 vUV3;
layout(binding=6) uniform sampler2D t3;
layout(binding=7) uniform sampler2D t4;
layout(binding=8) uniform sampler2D t5;
layout(binding=9) uniform sampler2D t6;
void main(){
vec4 r0=vec4(0.0);
vec4 r1=vec4(0.0);
vec4 r2=vec4(0.0);
vec4 r3=vec4(0.0);
vec4 r4=vec4(0.0);
vec4 r5=vec4(0.0);
vec4 r6=vec4(0.0);
vec4 r7=vec4(0.0);
vec4 r8=vec4(0.0);
vec4 r9=vec4(0.0);
vec4 r10=vec4(0.0);
vec4 r11=vec4(0.0);
vec4 r12=vec4(0.0);
vec4 r13=vec4(0.0);
vec4 r14=vec4(0.0);
vec4 r15=vec4(0.0);
r4=vColor; r5=vSecondary;
r8=texture(t0,vUV0);
vec3 raw=vec3(vUV1,vUV2.x);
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
st=clamp(0.5*(st+1.0),vec2(0.0),vec2(1.0));
if(face==0) r9=textureLod(t1,st,0.0);
if(face==1) r9=textureLod(t2,st,0.0);
if(face==2) r9=textureLod(t3,st,0.0);
if(face==3) r9=textureLod(t4,st,0.0);
if(face==4) r9=textureLod(t5,st,0.0);
if(face==5) r9=textureLod(t6,st,0.0);
r12.a=r8.a;
{
r1=factors[0]; r2=factors[1];
vec3 cA=r8.rgb;
vec3 cB=r4.rgb;
vec3 cC=max(r0.rgb,vec3(0.0));
vec3 cD=max(r0.rgb,vec3(0.0));
vec3 cAB=cA*cB;
vec3 cCD=cC*cD;
vec3 cS=cAB+cCD;
float aA=(1.0-clamp(r1.a,0.0,1.0));
float aB=r4.a;
float aC=(1.0-clamp(r0.a,0.0,1.0));
float aD=r1.a;
float aAB=aA*aB;
float aCD=aC*aD;
float aS=aAB+aCD;
r12.rgb=clamp((2.0*cAB),-1.0,1.0);
r12.a=clamp(aS,-1.0,1.0);
}
{
r1=factors[2]; r2=factors[3];
vec3 cA=max(r0.rgb,vec3(0.0));
vec3 cB=max(r0.rgb,vec3(0.0));
vec3 cC=max(r0.rgb,vec3(0.0));
vec3 cD=max(r0.rgb,vec3(0.0));
vec3 cAB=cA*cB;
vec3 cCD=cC*cD;
vec3 cS=cAB+cCD;
float aA=r8.a;
float aB=r12.a;
float aC=max(r0.a,0.0);
float aD=max(r0.a,0.0);
float aAB=aA*aB;
float aCD=aC*aD;
float aS=aAB+aCD;
r12.a=clamp(aAB,-1.0,1.0);
}
{
r1=factors[4]; r2=factors[5];
vec3 cA=max(r0.rgb,vec3(0.0));
vec3 cB=max(r0.rgb,vec3(0.0));
vec3 cC=max(r0.rgb,vec3(0.0));
vec3 cD=max(r0.rgb,vec3(0.0));
vec3 cAB=cA*cB;
vec3 cCD=cC*cD;
vec3 cS=cAB+cCD;
float aA=r12.a;
float aB=r1.a;
float aC=max(r0.a,0.0);
float aD=max(r0.a,0.0);
float aAB=aA*aB;
float aCD=aC*aD;
float aS=aAB+aCD;
r12.a=clamp(aAB,-1.0,1.0);
}
{
r1=factors[6]; r2=factors[7];
vec3 cA=max(vec3(r12.a),vec3(0.0));
vec3 cB=r9.rgb;
vec3 cC=r12.rgb;
vec3 cD=(vec3(1.0)-clamp(vec3(r12.a),vec3(0.0),vec3(1.0)));
vec3 cAB=cA*cB;
vec3 cCD=cC*cD;
vec3 cS=cAB+cCD;
float aA=max(r0.b,0.0);
float aB=max(r0.b,0.0);
float aC=max(r0.b,0.0);
float aD=max(r0.b,0.0);
float aAB=aA*aB;
float aCD=aC*aD;
float aS=aAB+aCD;
r12.rgb=clamp(cS,-1.0,1.0);
}
{
r1=factors[8]; r2=factors[9];
vec3 cA=max(r0.rgb,vec3(0.0));
vec3 cB=max(r0.rgb,vec3(0.0));
vec3 cC=max(r0.rgb,vec3(0.0));
vec3 cD=max(r0.rgb,vec3(0.0));
vec3 cAB=cA*cB;
vec3 cCD=cC*cD;
vec3 cS=cAB+cCD;
float aA=r8.a;
float aB=r9.a;
float aC=max(r0.a,0.0);
float aD=max(r0.a,0.0);
float aAB=aA*aB;
float aCD=aC*aD;
float aS=aAB+aCD;
r12.a=clamp(aAB,-1.0,1.0);
}
{
r1=factors[10]; r2=factors[11];
vec3 cA=max(r0.rgb,vec3(0.0));
vec3 cB=max(r0.rgb,vec3(0.0));
vec3 cC=max(r0.rgb,vec3(0.0));
vec3 cD=max(r0.rgb,vec3(0.0));
vec3 cAB=cA*cB;
vec3 cCD=cC*cD;
vec3 cS=cAB+cCD;
float aA=r12.a;
float aB=r1.a;
float aC=max(r0.a,0.0);
float aD=max(r0.a,0.0);
float aAB=aA*aB;
float aCD=aC*aD;
float aS=aAB+aCD;
r13.a=clamp(aAB,-1.0,1.0);
}
{
r1=factors[12]; r2=factors[13];
vec3 cA=max(r0.rgb,vec3(0.0));
vec3 cB=max(r0.rgb,vec3(0.0));
vec3 cC=max(r0.rgb,vec3(0.0));
vec3 cD=max(r0.rgb,vec3(0.0));
vec3 cAB=cA*cB;
vec3 cCD=cC*cD;
vec3 cS=cAB+cCD;
float aA=r13.a;
float aB=(1.0-clamp(r0.a,0.0,1.0));
float aC=r1.b;
float aD=(2.0*max(r0.a,0.0)-1.0);
float aAB=aA*aB;
float aCD=aC*aD;
float aS=aAB+aCD;
r13.a=clamp(aS,-1.0,1.0);
}
{
r1=factors[14]; r2=factors[15];
vec3 cA=max(r0.rgb,vec3(0.0));
vec3 cB=max(r0.rgb,vec3(0.0));
vec3 cC=max(r0.rgb,vec3(0.0));
vec3 cD=max(r0.rgb,vec3(0.0));
vec3 cAB=cA*cB;
vec3 cCD=cC*cD;
vec3 cS=cAB+cCD;
float aA=max(r13.a,0.0);
float aB=r1.a;
float aC=max(r0.a,0.0);
float aD=max(r0.a,0.0);
float aAB=aA*aB;
float aCD=aC*aD;
float aS=aAB+aCD;
r13.a=clamp((4.0*aAB),-1.0,1.0);
}
r1=factors[16]; r2=factors[17];
r15.rgb=clamp(r0.rgb,vec3(0.0),vec3(1.0))*clamp(r0.rgb,vec3(0.0),vec3(1.0));
r14.rgb=clamp(r5.rgb,0.0,1.0)+(clamp(r12.rgb,0.0,1.0));
r14.rgb=clamp(r14.rgb,0.0,1.0);
vec3 A=clamp(r1.rgb,vec3(0.0),vec3(1.0));
vec3 B=clamp(vec3(r13.a),vec3(0.0),vec3(1.0));
vec3 C=clamp(r0.rgb,vec3(0.0),vec3(1.0));
vec3 D=clamp(r12.rgb,vec3(0.0),vec3(1.0));
fragColor=vec4(clamp(A*B+(1.0-A)*C+D,0.0,1.0),(1.0-clamp(r0.b,0.0,1.0)));
if(factors[18].x>0.5){ vec2 p=mod(floor(gl_FragCoord.xy),4.0); vec2 lo=mod(p,2.0); vec2 hi=floor(p/2.0); float b0=2.0*lo.x+3.0*lo.y-4.0*lo.x*lo.y; float b1=2.0*hi.x+3.0*hi.y-4.0*hi.x*hi.y; float threshold=(4.0*b0+b1+0.5)/16.0; vec3 n=vec3(31.0,63.0,31.0); fragColor.rgb=floor(clamp(fragColor.rgb*n+threshold,vec3(0.0),n))/n; }
}
