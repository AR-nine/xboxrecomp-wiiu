#version 430
// Compile once with RASTER_EXTENDED for Kelvin combiners and once without
// it for the 40-byte position / UV / color stream.
layout(location=0) in vec4 aPosition;
#ifdef RASTER_EXTENDED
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
#else
layout(location=1) in vec2 aUV;
layout(location=2) in vec4 aColor;
layout(location=0) out vec2 vUV;
layout(location=1) out vec4 vColor;
#endif
layout(std140,binding=0) uniform LightingBlock {
    vec4 row[4];
    vec4 viewport; // 2/w, 2/h, reciprocal depth range, projection selector
    vec4 uvSize;   // base UV scale and point radius in NDC
    vec4 extra;
    vec4 last;
    vec4 reserved[8];
};
void main(){
    vColor=aColor;
#ifdef RASTER_EXTENDED
    vUV0=aUV0*uvSize.xy;
    vUV1=aUV1*extra.xy;
    vUV2=aUV2*extra.zw;
    vUV3=aUV3*last.xy;
    vSecondary=aSecondary;
#else
    vUV=aUV*uvSize.xy;
#endif
    if(viewport.w==0.0){
        gl_Position=vec4(dot(row[0],aPosition),dot(row[1],aPosition),
                         dot(row[2],aPosition),dot(row[3],aPosition));
    }else{
        // XYZRHW arrives in guest viewport pixels. Preserve the sign of W.
        vec4 p=vec4(aPosition.x*viewport.x-1.0,1.0-aPosition.y*viewport.y,
                    aPosition.z*viewport.z,1.0)/aPosition.w;
#ifndef RASTER_EXTENDED
        if(viewport.w>=2.0){
            if(viewport.w==3.0){
                vec4 centre=vec4(p.xy,p.w,1.0);
                float w=dot(row[2],centre);
                p=vec4(dot(row[0],centre),dot(row[1],centre),
                       (w-0.15)*(500.0/499.85),w);
            }
            if(viewport.w==3.0&&(p.w<0.15||p.w>250.0))p=vec4(0.0,0.0,-1.0,1.0);
            p.xy+=(aUV*2.0-1.0)*uvSize.zw*p.w;
        }
#endif
        gl_Position=p;
    }
}
