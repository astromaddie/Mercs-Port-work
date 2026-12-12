#version 450
// One baked mesh in seated OpenXR coordinates, packed in 0.1 mm units.
layout(location=0) in ivec4 positionAndKey;
layout(location=1) in ivec2 texel;
layout(location=2) in vec4 tint;
layout(set=1,binding=0,std140) uniform Eye {
    vec4 eye;
    vec4 inverseOrientation;
    vec4 projection;
    vec4 press;
};
layout(location=0) out vec2 uv;
layout(location=1) out vec3 color;
void main() {
    vec3 p = vec3(positionAndKey.xyz)*0.0001 - eye.xyz;
    if (positionAndKey.w == int(press.w)) p -= press.xyz;
    vec3 axis = inverseOrientation.xyz;
    vec3 v = p + 2.0*cross(axis,cross(axis,p)+inverseOrientation.w*p);
    float d = -v.z;
    gl_Position = vec4(v.xy*projection.xy - d*projection.zw, d-0.025, d);
    // Corner of the texture is reserved for the baked, unlettered surfaces.
    uv = (tint.a == 0.0 ? vec2(1.5) : vec2(texel)/8.0) / vec2(1152,352);
    color = tint.rgb;
}
