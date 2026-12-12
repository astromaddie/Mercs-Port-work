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
    vec4 palm[3];
    vec4 sleeve[3];
};
layout(location=0) out vec2 uv;
layout(location=1) out vec3 color;
void main() {
    vec3 p = vec3(positionAndKey.xyz)*0.0001;
    bool hand = eye.w != 0.0;
    if (hand) {
        // The key and UV fields carry the index finger's relaxed pose delta.
        p += vec3(positionAndKey.w, texel)*(.0001*press.x);
        vec4 h = vec4(p,1);
        if (tint.a == 0.0)
            p = vec3(dot(palm[0],h),dot(palm[1],h),dot(palm[2],h));
        else
            p = vec3(dot(sleeve[0],h),dot(sleeve[1],h),dot(sleeve[2],h));
    } else if (positionAndKey.w == int(press.w)) p -= press.xyz;
    p -= eye.xyz;
    vec3 axis = inverseOrientation.xyz;
    vec3 v = p + 2.0*cross(axis,cross(axis,p)+inverseOrientation.w*p);
    float d = -v.z;
    gl_Position = vec4(v.xy*projection.xy - d*projection.zw, d-0.025, d);
    // Corner of the texture is reserved for the baked, unlettered surfaces.
    uv = (hand || tint.a == 0.0 ? vec2(1.5) : vec2(texel)/8.0) / vec2(1152,352);
    color = tint.rgb;
}
