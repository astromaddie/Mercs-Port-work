#ifndef XR_SIGHT_H
#define XR_SIGHT_H

#include <math.h>

/* Seat coordinates in metres, +Y up, -Z forward. Project every corner
 * separately so the sprite stays upright in the cockpit as the pilot rolls. */
typedef struct {
    float point[3], right[3], up[3], diameter;
} xr_sight;

static inline xr_sight xr_sight_make(float yaw, float pitch, float cm, int zoom)
{
    const float rad = 3.14159265f / 180.f;
    const float sy = sinf(yaw*rad), cy = cosf(yaw*rad);
    const float sp = sinf(pitch*rad), cp = cosf(pitch*rad);
    const float d = cm > 0 && cm <= 150000.f ? cm*.01f : 1500.f;
    /* A small angular floor keeps the original fine lines readable at range. */
    const xr_sight s = {
        {d*sy*cp, d*sp, -d*cy*cp}, {cy, 0, sy}, {-sp*sy, cp, sp*cy},
        d*(.031f + 2.3f/(d+44.f))*(zoom ? .76f : 1.f)
    };
    return s;
}

static inline int xr_sight_project(const xr_sight *s, const float pos[3], const float q[4],
                                   const float f[4], float u, float v, float out[2])
{
    float p[3];
    for (int i=0; i<3; ++i)
        p[i] = s->point[i]-pos[i]+s->diameter*(u*s->right[i]+v*s->up[i]);
    /* Multiply by the inverse eye rotation, including head roll and cant. */
    const float x=q[0], y=q[1], z=q[2], w=q[3];
    const float a=2*(y*p[2]-z*p[1]), b=2*(z*p[0]-x*p[2]), c=2*(x*p[1]-y*p[0]);
    const float depth=-(p[2]-w*c+x*b-y*a);
    if (!(depth>.025f)) return 0;
    out[0]=(2*(p[0]-w*a+y*c-z*b)/depth-f[1]-f[0])/(f[1]-f[0]);
    out[1]=(2*(p[1]-w*b+z*a-x*c)/depth-f[3]-f[2])/(f[3]-f[2]);
    return isfinite(out[0]) && isfinite(out[1]);
}
#endif
