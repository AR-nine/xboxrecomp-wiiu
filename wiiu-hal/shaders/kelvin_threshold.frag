#version 430
layout(location=0) in vec4 vColor;
layout(location=1) in vec4 vSecondary;
layout(std140,binding=1) uniform CombinerBlock { vec4 factors[19]; };
layout(location=0) out vec4 fragColor;
layout(location=2) in vec2 vUV0;
layout(binding=0) uniform sampler2D t0;
layout(location=3) in vec2 vUV1;
layout(binding=1) uniform sampler2D t1;
layout(location=4) in vec2 vUV2;
layout(binding=2) uniform sampler2D t2;
layout(location=5) in vec2 vUV3;
layout(binding=3) uniform sampler2D t3;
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
r9=texture(t1,vUV1);
r10=texture(t2,vUV2);
r11=texture(t3,vUV3);
r12.a=r8.a;
{
r1=factors[0]; r2=factors[1];
vec3 cA=r8.rgb;
vec3 cB=(vec3(1.0)-clamp(r0.rgb,vec3(0.0),vec3(1.0)));
vec3 cC=r1.rgb;
vec3 cD=(2.0*max(r0.rgb,vec3(0.0))-vec3(1.0));
vec3 cAB=cA*cB;
vec3 cCD=cC*cD;
vec3 cS=cAB+cCD;
float aA=r8.a;
float aB=(1.0-clamp(r0.a,0.0,1.0));
float aC=r1.a;
float aD=(2.0*max(r0.a,0.0)-1.0);
float aAB=aA*aB;
float aCD=aC*aD;
float aS=aAB+aCD;
r8.rgb=clamp((2.0*cS),-1.0,1.0);
r8.a=clamp((2.0*aS),-1.0,1.0);
}
{
r1=factors[2]; r2=factors[3];
vec3 cA=r9.rgb;
vec3 cB=(vec3(1.0)-clamp(r0.rgb,vec3(0.0),vec3(1.0)));
vec3 cC=r1.rgb;
vec3 cD=(2.0*max(r0.rgb,vec3(0.0))-vec3(1.0));
vec3 cAB=cA*cB;
vec3 cCD=cC*cD;
vec3 cS=cAB+cCD;
float aA=r9.a;
float aB=(1.0-clamp(r0.a,0.0,1.0));
float aC=r1.a;
float aD=(2.0*max(r0.a,0.0)-1.0);
float aAB=aA*aB;
float aCD=aC*aD;
float aS=aAB+aCD;
r9.rgb=clamp((2.0*cS),-1.0,1.0);
r9.a=clamp((2.0*aS),-1.0,1.0);
}
{
r1=factors[4]; r2=factors[5];
vec3 cA=r10.rgb;
vec3 cB=(vec3(1.0)-clamp(r0.rgb,vec3(0.0),vec3(1.0)));
vec3 cC=r1.rgb;
vec3 cD=(2.0*max(r0.rgb,vec3(0.0))-vec3(1.0));
vec3 cAB=cA*cB;
vec3 cCD=cC*cD;
vec3 cS=cAB+cCD;
float aA=r10.a;
float aB=(1.0-clamp(r0.a,0.0,1.0));
float aC=r1.a;
float aD=(2.0*max(r0.a,0.0)-1.0);
float aAB=aA*aB;
float aCD=aC*aD;
float aS=aAB+aCD;
r12.rgb=clamp(cS,-1.0,1.0);
r12.a=clamp(aS,-1.0,1.0);
}
{
r1=factors[6]; r2=factors[7];
vec3 cA=r11.rgb;
vec3 cB=(vec3(1.0)-clamp(r0.rgb,vec3(0.0),vec3(1.0)));
vec3 cC=r1.rgb;
vec3 cD=(2.0*max(r0.rgb,vec3(0.0))-vec3(1.0));
vec3 cAB=cA*cB;
vec3 cCD=cC*cD;
vec3 cS=cAB+cCD;
float aA=r11.a;
float aB=(1.0-clamp(r0.a,0.0,1.0));
float aC=r1.a;
float aD=(2.0*max(r0.a,0.0)-1.0);
float aAB=aA*aB;
float aCD=aC*aD;
float aS=aAB+aCD;
r5.rgb=clamp(cS,-1.0,1.0);
r5.a=clamp(aS,-1.0,1.0);
}
r1=factors[16]; r2=factors[17];
r15.rgb=clamp(r0.rgb,vec3(0.0),vec3(1.0))*clamp(r0.rgb,vec3(0.0),vec3(1.0));
r14.rgb=clamp(r5.rgb,0.0,1.0)+(clamp(r12.rgb,0.0,1.0));
r14.rgb=clamp(r14.rgb,0.0,1.0);
vec3 A=clamp(r1.rgb,vec3(0.0),vec3(1.0));
vec3 B=clamp(r8.rgb,vec3(0.0),vec3(1.0));
vec3 C=clamp(r9.rgb,vec3(0.0),vec3(1.0));
vec3 D=clamp(r14.rgb,vec3(0.0),vec3(1.0));
fragColor=vec4(clamp(A*B+(1.0-A)*C+D,0.0,1.0),clamp(r0.b,0.0,1.0));
if(factors[18].x>0.5){ vec2 p=mod(floor(gl_FragCoord.xy),4.0); vec2 lo=mod(p,2.0); vec2 hi=floor(p/2.0); float b0=2.0*lo.x+3.0*lo.y-4.0*lo.x*lo.y; float b1=2.0*hi.x+3.0*hi.y-4.0*hi.x*hi.y; float threshold=(4.0*b0+b1+0.5)/16.0; vec3 n=vec3(31.0,63.0,31.0); fragColor.rgb=floor(clamp(fragColor.rgb*n+threshold,vec3(0.0),n))/n; }
}
