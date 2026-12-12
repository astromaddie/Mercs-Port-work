#ifndef XR_GLOVES_H
#define XR_GLOVES_H
#include "xr_console.h"

/* Each controller supplies an aim frame. The mesh uses +Y along aim, +Z up.
 * Sleeve rings are stored in metres across and fractions along the forearm. */
typedef struct {
    con_vec origin, right, forward, up;
    bool tracked;
} glove_pose;

typedef struct {
    float palm[3][4], sleeve[3][4];
    float curl;
    bool visible;
} glove_draw;

static inline con_vec glove_add(con_vec a, con_vec b, float scale)
{
    return (con_vec){a.x+b.x*scale,a.y+b.y*scale,a.z+b.z*scale};
}

static inline con_vec glove_cross(con_vec a, con_vec b)
{
    return (con_vec){a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};
}

static inline void glove_rows(float m[3][4], con_vec x, con_vec y, con_vec z, con_vec p)
{
    m[0][0]=x.x; m[0][1]=y.x; m[0][2]=z.x; m[0][3]=p.x;
    m[1][0]=x.y; m[1][1]=y.y; m[1][2]=z.y; m[1][3]=p.y;
    m[2][0]=x.z; m[2][1]=y.z; m[2][2]=z.z; m[2][3]=p.z;
}

static inline float glove_curl(con_vec tip, bool pointer)
{
    if (pointer) return 0;
    float nearest=1;
    for (int i=0;i<CON_PANELS;i++) {
        con_vec p=con_local(i,glove_add(tip,con_mounts[i].p,-1));
        float x=fmaxf(0,fabsf(p.x)-CON_WIDTH*.5f);
        float y=fmaxf(0,fabsf(p.y)-CON_HEIGHT*.5f);
        nearest=fminf(nearest,x*x+y*y+p.z*p.z);
    }
    float t=fminf(1,fmaxf(0,(sqrtf(nearest)-.13f)/.12f));
    return t*t*(3-2*t);
}

/* Constrain only the rendered finger when the user pushes through a key.
 * The actual controller stays authoritative for press, hold and release. */
static inline glove_draw glove_place(glove_pose p, int side, const float cuff[3],
                                     const con_control *s, bool pointer, float travel)
{
    glove_draw g={0};
    if (!p.tracked) return g;
    g.visible=true;
    con_vec origin=p.origin;
    if (side) {
        con_vec tip=glove_add(origin,p.forward,CON_TIP);
        g.curl=glove_curl(tip,pointer);
        const con_hit h=s->hit;
        if (!pointer && h.panel>=0 && h.key) {
            const con_mount m=con_mounts[h.panel];
            const con_vec normal={sinf(m.yaw)*cosf(m.tilt),sinf(m.tilt),cosf(m.yaw)*cosf(m.tilt)};
            float offset=fmaxf(0,-h.gap);
            if (s->active==h.key && h.key<CON_ROW1) {
                float follow=fminf(1,fmaxf(0,(.022f-h.gap)/.018f));
                offset=(-travel-h.gap)*follow;
            }
            origin=glove_add(origin,normal,offset);
        }
    }
    glove_rows(g.palm,p.right,p.forward,p.up,origin);
    con_vec wrist=glove_add(glove_add(glove_add(origin,p.right,cuff[0]),p.forward,cuff[1]),p.up,cuff[2]);
    /* Keep the elbow low and behind the wrist, even across the body.
     * The longitudinal scale changes, but the sleeve diameter stays fixed. */
    const con_vec elbow={side?.266f:-.266f, fminf(-.515f,wrist.y-.075f),fmaxf(.035f,wrist.z+.12f)};
    con_vec arm=glove_add(elbow,wrist,-1);
    float len=sqrtf(arm.x*arm.x+arm.y*arm.y+arm.z*arm.z);
    float span=hypotf(arm.y,arm.z);
    con_vec z={0,-arm.z/span,arm.y/span};
    con_vec x=glove_cross(arm,z);
    x=(con_vec){x.x/len,x.y/len,x.z/len};
    glove_rows(g.sleeve,x,arm,z,wrist);
    return g;
}
#endif