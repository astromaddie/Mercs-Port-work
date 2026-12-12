#version 450
layout(set=2,binding=0) uniform sampler2D face;
layout(location=0) in vec2 uv;
layout(location=1) in vec3 color;
layout(location=0) out vec4 pixel;
void main() {
    pixel = texture(face,uv)*vec4(color,1);
}
