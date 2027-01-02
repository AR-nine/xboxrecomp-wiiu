#version 430
// Each checked little-endian vertex is one 32-byte Espresso cache line.
// Fetch selects BGRA -> RGBA, normal bytes are UNORM in guest order.
layout(location=0) in vec3 aPosition;
layout(location=1) in vec4 aColor;
layout(location=2) in vec4 aCMP;
layout(location=3) in vec2 aUV;
layout(location=4) in vec4 aFog;
layout(location=0) out vec4 vColor;
layout(location=1) out vec4 vSecondary;
layout(location=2) out vec2 vUV0;
layout(location=3) out vec2 vUV1;
layout(location=4) out vec2 vUV2;
layout(location=5) out vec2 vUV3;
layout(std140,binding=0) uniform LightingBlock {
    vec4 row[4];
    vec4 world[3];
    vec4 light[4];
    vec4 eye;
    vec4 coeff;
    vec4 zRow;
    vec4 fog;      // fog coefficients, UV offset
    vec4 control;  // light type, fog limit, absolute flag, fog mode (-1 disables)
};
vec3 normalCMP(vec4 raw){
    // Signed NV2A 11:11:10 uses 1023 and 511 even for the negative limits.
    vec4 b=floor(raw*255.0+0.5);
    float y=floor(b.y/8.0),z=floor(b.z/64.0);
    vec3 q=vec3(b.x+(b.y-y*8.0)*256.0,y+(b.z-z*64.0)*32.0,z+b.w*4.0);
    q-=step(vec3(1024.0,1024.0,512.0),q)*vec3(2048.0,2048.0,1024.0);
    return q/vec3(1023.0,1023.0,511.0);
}
vec3 viewDirection(vec3 v){
    float d=dot(v,v);
    return d>0.0?v*inversesqrt(d):vec3(0.0);
}
void main(){
    vec4 p=vec4(aPosition,1.0);
    gl_Position=vec4(dot(row[0],p),dot(row[1],p),dot(row[2],p),dot(row[3],p));
    vColor=aColor;
    vSecondary=vec4(aFog.rgb,1.0);
    vUV0=aUV+fog.zw;
    vUV1=vec2(0.0);
    vUV2=vec2(0.0);
    vUV3=vec2(0.0);
    // Light row 3 is free outside the reflection program. Avoid touching
    // every packed colour on Espresso for ADD and scalar LIT programs.
    if(control.x==0.0){
        if(light[3].w==1.0)vColor=min(2.0*aColor,vec4(1.0));
        if(light[3].z>0.0)vUV1=(aPosition.zx+light[3].xx)*light[3].yy;
    }else if(control.x==3.0){
        float d=dot(normalCMP(aCMP),world[0].xyz);
        vColor=clamp(d*world[1]+world[2],0.0,1.0);
    }else if(control.x==5.0){
        vColor=clamp(world[0],0.0,1.0);
    }else{
        vec3 n=normalCMP(aCMP);
        if(control.x==1.0){
            vec4 N=vec4(dot(world[0].xyz,n),dot(world[1].xyz,n),dot(world[2].xyz,n),1.0);
            vec4 L=vec4(dot(light[0],N),dot(light[1],N),dot(light[2],N),dot(light[3],N));
            vec3 P=vec3(dot(world[0],p),dot(world[1],p),dot(world[2],p));
            vec3 V=viewDirection(eye.xyz-P);
            float d=dot(V,N.xyz);
            vec3 R=2.0*N.xyz*d-V;
            vUV1=R.xy;
            vUV2=vec2(R.z,0.0);
            float f=coeff.w-abs(d),f2=f*f;
            vColor=clamp(vec4(vec3(dot(L,N)),min(f2*f2*f*coeff.y+coeff.x,coeff.z)),0.0,1.0);
        }else{
            vec3 V=viewDirection(aPosition-eye.xyz);
            vec3 R=2.0*n*dot(n,light[0].xyz)-light[0].xyz;
            float b=max(dot(V,R),0.0);
            float spec=coeff.w==0.0?1.0:pow(b,clamp(coeff.w,-127.9961,127.9961));
            vColor.a=coeff.x>0.0?clamp((light[3].w==2.0?1.0:aColor.a)*spec,0.0,1.0):0.0;
        }
    }
    if(control.w>=0.0){
        float d=min(dot(zRow,p),control.y);
        float f=fog.x+d*fog.y-1.0;
        if(control.w==1.0)f=fog.x+exp2(d*fog.y*16.0)-1.5;
        if(control.w==2.0)f=fog.x+exp2(-d*d*fog.y*fog.y*32.0)-1.5;
        vSecondary.a=control.z>0.0?abs(f):f;
    }
}
