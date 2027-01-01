#version 430
// Deformed mesh with two relative palette addresses and one fixed row set.
// Input is the existing seven-attribute float layout. Rows are already
// blended in guest order. Keep the normal full precision through lighting.
layout(location=0) in vec4 aPosition;
layout(location=1) in vec4 aColor;
layout(location=2) in vec4 aSecondary;
layout(location=3) in vec2 aUV0;
layout(location=4) in vec2 aUV1;
layout(location=5) in vec2 aUV2;
layout(location=6) in vec2 aUV3;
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
    vec4 fog;
    vec4 control;
};
void main() {
    // The small effect variants share the existing fetch and constant
    // block. In these modes aColor is a normal and aUV1 carries UV1.
    if(control.x>=3.0){
        gl_Position=vec4(dot(row[0],aPosition),dot(row[1],aPosition),
                         dot(row[2],aPosition),dot(row[3],aPosition));
        vUV0=aUV0;
        vUV1=vec2(0.0);
        vUV2=vec2(0.0);
        vUV3=vec2(0.0);
        vSecondary=vec4(aUV2,aUV3.x,1.0);
        if(control.x==3.0){
            float d=dot(aColor.xyz,world[0].xyz);
            vColor=clamp(d*world[1]+world[2],0.0,1.0);
        }else if(control.x==4.0){
            vColor=vec4(0.0,0.0,0.0,1.0);
            vUV1=aUV1+world[0].xy;
        }else vColor=clamp(world[0],0.0,1.0);
        if(control.w>=0.0){
            float d=min(dot(zRow,aPosition),control.y);
            float f=fog.x+d*fog.y-1.0;
            if(control.w==1.0)f=fog.x+exp2(d*fog.y*16.0)-1.5;
            if(control.w==2.0)f=fog.x+exp2(-d*d*fog.y*fog.y*32.0)-1.5;
            vSecondary.a=control.z>0.0?abs(f):f;
        }
        return;
    }
    vec4 p=vec4(aPosition.xyz,1.0);
    vec3 n=vec3(aUV3,aPosition.w);
    vec4 yRow=vec4(aUV1,aUV2);
    vec4 skinned=vec4(dot(p,aColor),dot(p,yRow),dot(p,aSecondary),1.0);
    vec3 normal=vec3(dot(n,aColor.xyz),dot(n,yRow.xyz),dot(n,aSecondary.xyz));
    gl_Position=vec4(dot(row[0],skinned),dot(row[1],skinned),
                     dot(row[2],skinned),dot(row[3],skinned));
    vec4 N=vec4(dot(normal,world[0].xyz),dot(normal,world[1].xyz),
                dot(normal,world[2].xyz),1.0);
    vec4 L=vec4(dot(N,light[0]),dot(N,light[1]),dot(N,light[2]),dot(N,light[3]));
    vec3 pos=vec3(dot(skinned,world[0]),dot(skinned,world[1]),dot(skinned,world[2]));
    vec3 ray=eye.xyz-pos;
    float square=dot(ray,ray);
    vec3 V=square>0.0?ray*inversesqrt(square):vec3(0.0);
    float d=dot(N.xyz,V);
    vec3 R=(N.xyz+N.xyz)*d-V;
    float f=coeff.w-abs(d);
    float f2=f*f;
    float alpha=min(f2*f2*f*coeff.y+coeff.x,coeff.z);
    vColor=clamp(vec4(vec3(dot(L,N)),alpha),0.0,1.0);
    vSecondary=vec4(0.0,0.0,0.0,1.0);
    vUV0=aUV0;
    vUV1=R.xy;
    vUV2=vec2(R.z,0.0);
    vUV3=vec2(0.0);
}
