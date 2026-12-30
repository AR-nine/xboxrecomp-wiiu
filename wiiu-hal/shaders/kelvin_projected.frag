#version 430
layout(location=0) in vec2 vUV;
layout(location=1) in vec4 vColor;
layout(binding=0) uniform sampler2D uTexture;
layout(location=0) out vec4 fragColor;
// In the opaque T0 pass the combiner discards the primary color and
// emits alpha zero. Its spare varying carries the original oT0.w.
void main() {
    fragColor = vec4(textureProj(uTexture, vec3(vUV, vColor.a)).rgb, 0.0);
}
