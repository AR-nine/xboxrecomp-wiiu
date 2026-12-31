#version 430
layout(location=0) in vec2 vUV;
layout(location=1) in vec4 vColor;
layout(binding=0) uniform sampler2D luma;
layout(binding=1) uniform sampler2D chromaU;
layout(binding=2) uniform sampler2D chromaV;
layout(location=0) out vec4 fragColor;
void main() {
    float y = texture(luma, vUV).r - 16.0/255.0;
    float u = texture(chromaU, vUV).r - 128.0/255.0;
    float v = texture(chromaV, vUV).r - 128.0/255.0;
    vec3 rgb = vec3(38139.0*y) + vec3(52298.0*v, -12812.0*u-26640.0*v, 66126.0*u);
    fragColor = vec4(clamp(rgb/32768.0, 0.0, 1.0), 1.0) * vColor;
}
