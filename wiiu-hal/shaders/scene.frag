#version 430
layout(location=0) in vec2 vUV;
layout(location=1) in vec4 vColor;
layout(binding=0) uniform sampler2D uTexture;
layout(location=0) out vec4 fragColor;
void main() {
    fragColor = texture(uTexture, vUV) * vColor;
}
