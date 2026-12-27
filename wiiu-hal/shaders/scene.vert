#version 430
layout(location=0) in vec4 aPosition;
layout(location=1) in vec2 aUV;
layout(location=2) in vec4 aColor;
layout(location=0) out vec2 vUV;
layout(location=1) out vec4 vColor;
layout(std140, binding=0) uniform MatrixBlock { mat4 uModelViewProj; };
void main() {
    gl_Position = uModelViewProj * aPosition;
    vUV = aUV;
    vColor = aColor;
}
