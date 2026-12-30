#version 430
layout(location=0) in vec4 aPosition;
layout(location=1) in vec4 aColor;
layout(location=2) in vec4 aSecondary;
layout(location=3) in vec2 aUV0;
layout(location=2) out vec2 vUV0;
layout(location=4) in vec2 aUV1;
layout(location=3) out vec2 vUV1;
layout(location=5) in vec2 aUV2;
layout(location=4) out vec2 vUV2;
layout(location=6) in vec2 aUV3;
layout(location=5) out vec2 vUV3;
layout(location=0) out vec4 vColor;
layout(location=1) out vec4 vSecondary;
// std140. The first four vectors are the clip matrix, followed by
// world rows, light rows, eye, Fresnel, pre-viewport Z and fog controls.
layout(std140,binding=0) uniform LightingBlock {
    mat4 mvp;
    vec4 world[3];
    vec4 light[4];
    vec4 eye;
    vec4 coeff;
    vec4 zRow;
    vec4 fog;
    vec4 control;
};
void main(){
    // The HAL supplies homogeneous clip coordinates, as in the Kelvin
    // passthrough VS. Keep the object position separate for lighting.
    gl_Position=aPosition;
    vec4 objectPos=vec4(aUV3,aSecondary.a,control.x==1.0?aColor.r:aUV2.y);
    vColor=aColor;
    vSecondary=vec4(aSecondary.rgb,1.0);
    vUV0=aUV0; vUV1=aUV1; vUV2=aUV2; vUV3=vec2(0.0);
    vec4 n=vec4(aUV1,aUV2);
    if(control.x==1.0){
        vec4 N=vec4(dot(world[0].xyz,n.xyz),dot(world[1].xyz,n.xyz),dot(world[2].xyz,n.xyz),n.w);
        vec4 L=vec4(dot(light[0],N),dot(light[1],N),dot(light[2],N),dot(light[3],N));
        vec3 P=vec3(dot(world[0],objectPos),dot(world[1],objectPos),dot(world[2],objectPos));
        vec3 V=normalize(eye.xyz-P);
        float d=dot(V,N.xyz);
        vec3 R=2.0*N.xyz*d-V;
        vUV1=R.xy; vUV2=vec2(R.z,0.0);
        float f=coeff.w-abs(d);
        float f2=f*f;
        vColor=clamp(vec4(vec3(dot(L,N)),min(f2*f2*f*coeff.y+coeff.x,coeff.z)),0.0,1.0);
    }
    if(control.x==2.0){
        vec3 v=normalize(objectPos.xyz-eye.xyz);
        vec3 r=2.0*n.xyz*dot(n.xyz,light[0].xyz)-light[0].xyz;
        float spec=coeff.x>0.0?pow(max(0.0,dot(v,r)),clamp(coeff.w,-127.9961,127.9961)):0.0;
        vColor.a=clamp(aColor.a*spec,0.0,1.0);
        vUV1=vec2(0.0);vUV2=vec2(0.0);
    }
    if(control.w>=0.0){
        float d=min(control.x==0.0?aUV3.x:dot(zRow,objectPos),control.y);
        float f=fog.x+d*fog.y-1.0;
        if(control.w==1.0) f=fog.x+exp2(d*fog.y*16.0)-1.5;
        if(control.w==2.0) f=fog.x+exp2(-d*d*fog.y*fog.y*32.0)-1.5;
        vSecondary.a=control.z>0.0?abs(f):f;
    }
}
