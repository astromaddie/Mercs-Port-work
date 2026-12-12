#ifndef XR_CONSOLE_H
#define XR_CONSOLE_H
#include <math.h>
#include <stdbool.h>
#include <stdint.h>

/* Seat coordinates are in metres, +Y up and -Z forward. Drawing and contact
 * use the same centre, orientation and key rectangles. */
enum { CON_LEFT, CON_MIDDLE, CON_RIGHT, CON_PANELS };
enum { CON_W = 384, CON_H = 352, CON_STRIDE = CON_W * CON_PANELS };
#define CON_WIDTH .332f
#define CON_HEIGHT .304f
typedef struct { float x, y, z; } con_vec;
typedef struct { con_vec p; float yaw, tilt; } con_mount;
static const con_mount con_mounts[CON_PANELS] = {
    {{-.384f, -.375f, -.444f},  .5061455f, .6108652f},
    {{     0, -.390f, -.550f},          0, .6806784f},
    {{ .384f, -.375f, -.444f}, -.5061455f, .6108652f}
};

typedef enum {
    CON_NONE, CON_OUT, CON_MAP, CON_IN, CON_NAV, CON_AUTO, CON_GOALS,
    CON_STATUS, CON_COMMS, CON_POWER, CON_OVERRIDE, CON_EJECT,
    CON_GROUP1, CON_GROUP2, CON_GROUP3, CON_CYCLE, CON_LINK, CON_ZOOM,
    CON_ROW1, CON_ROW2, CON_ROW3, CON_ROW4, CON_ROW5, CON_ROW6,
    CON_ROW7, CON_ROW8, CON_ROW9, CON_BACK
} con_action;
typedef struct { int x, y, w, h; } con_rect;
typedef struct {
    int heading, nav, distance, range, bearing, heat, group, selected, page, rows;
    bool enabled, map, autopilot, goals, shutdown, linked, override, zoom, startup, status, lit[9];
    char weapon[4][14], row[10][22];
    int number[10];
} con_display;
extern con_display con_live;

typedef struct {
    int panel, x, y;
    float gap;
    con_action key;
} con_hit;

typedef struct {
    con_hit hit;
    con_action active, ready;
    float held;
    bool contact, blocked, capture, brake, require_release;
} con_control;

static inline int con_count(int panel, const con_display *d)
{
    return panel != CON_MIDDLE ? 6 : d->page < 0 ? 5 : d->rows + 1;
}

static inline con_rect con_box(int panel, int i, const con_display *d)
{
    if (panel == CON_MIDDLE && d->page >= 0) {
        if (i == d->rows) return (con_rect){106, 285, 172, 49};
        if (d->rows <= 5) return (con_rect){24, 56 + i*45, 336, 41};
        return (con_rect){20 + 174*(i%2), 56 + i/2*45, 170, 41};
    }
    if (panel == CON_MIDDLE) {
        if (i >= 3) return (con_rect){24 + (i-3)*172, 237, 164, 88};
        return (con_rect){20 + i*116, 151, 110, 58};
    }
    return (con_rect){20 + (i%3)*116, 210 + (i/3)*66, 110, 57};
}

static inline con_action con_key(int panel, int i, const con_display *d)
{
    if (panel == CON_MIDDLE && d->page >= 0)
        return i == d->rows ? CON_BACK : (con_action)(CON_ROW1 + i);
    return (con_action)((panel == CON_LEFT ? CON_OUT : panel == CON_RIGHT ? CON_GROUP1 : CON_STATUS) + i);
}

static inline con_vec con_local(int panel, con_vec a)
{
    const con_mount m = con_mounts[panel];
    float s = sinf(m.yaw), c = cosf(m.yaw), t = sinf(m.tilt), b = cosf(m.tilt);
    float z = s*a.x + c*a.z;
    return (con_vec){c*a.x - s*a.z, b*a.y - t*z, t*a.y + b*z};
}

/* With the grip down intersect the controller ray. Otherwise use the
 * fingertip, 10 cm down that ray, to press through a key's surface. */
static inline con_hit con_pick(const con_display *d, con_vec origin, con_vec ray, bool pointer)
{
    con_hit best = {.panel = -1};
    float near = 2;
    for (int i = 0; i < CON_PANELS; ++i) {
        const con_vec m = con_mounts[i].p;
        con_vec o = con_local(i, (con_vec){origin.x-m.x, origin.y-m.y, origin.z-m.z});
        con_vec v = con_local(i, ray);
        if (v.z > -.08f || o.z < 0) continue;
        float t = pointer ? -o.z/v.z : .10f;
        float z = o.z + t*v.z;
        if (t >= near || (!pointer && (z > .085f || z < -.05f))) continue;
        float u = .5f + (o.x + t*v.x)/CON_WIDTH;
        float w = .5f - (o.y + t*v.y)/CON_HEIGHT;
        if (!(u >= 0 && u < 1 && w >= 0 && w < 1)) continue;
        near = t;
        best = (con_hit){i, (int)(u*CON_W), (int)(w*CON_H), z, CON_NONE};
        for (int j = 0; j < con_count(i,d); ++j) {
            con_rect r = con_box(i,j,d);
            if (best.x >= r.x && best.x < r.x+r.w && best.y >= r.y && best.y < r.y+r.h) {
                best.key = con_key(i,j,d);
                break;
            }
        }
    }
    return best;
}

static inline float con_delay(con_action key)
{
    return key == CON_EJECT ? 1.5f : key == CON_POWER || key == CON_OVERRIDE ? .8f : 0;
}

static inline con_action con_step(con_control *s, con_hit h, bool pointer, bool down,
                                  bool pressed, float dt)
{
    s->hit = h;
    if (!down) s->require_release = false;
    bool start = false;
    if (pointer) {
        s->contact = false;
        s->ready = CON_NONE;
        start = pressed && !s->require_release;
    } else {
        if (h.panel < 0 || h.gap > .022f) {
            s->contact = false;
            s->ready = h.key;
        }
        if (!s->require_release && h.key && h.key == s->ready && h.gap <= .004f && !s->contact) {
            start = true;
            s->contact = true;
        }
        down = s->contact;
    }
    if (!down || h.key != s->active || !(dt > 0 && dt < .1f)) {
        s->active = CON_NONE;
        s->held = 0;
        s->blocked = false;
    }
    if (start && h.key && dt > 0 && dt < .1f) s->active = h.key;
    if (!s->active || s->blocked) return CON_NONE;
    s->held += dt;
    if (s->held < con_delay(s->active)) return CON_NONE;
    s->blocked = true;
    return s->active;
}
#endif
