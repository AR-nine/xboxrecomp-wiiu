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
layout(std140,binding=0) uniform MatrixBlock { mat4 uModelViewProj; };
void main(){ gl_Position=uModelViewProj*aPosition; vColor=aColor; vSecondary=aSecondary;
vUV0=aUV0;
vUV1=aUV1;
vUV2=aUV2;
vUV3=aUV3;
}
