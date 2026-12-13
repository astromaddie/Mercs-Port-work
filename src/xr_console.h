#ifndef XR_CONSOLE_H
#define XR_CONSOLE_H
#include <math.h>
#include <stdbool.h>
#include <stdint.h>

/* Seat coordinates are in metres, +Y up and -Z forward. Drawing and contact
 * use the same centre, orientation and key rectangles. */
enum { CON_LEFT, CON_MIDDLE, CON_RIGHT, CON_PANELS };
enum { CON_W = 384, CON_H = 352, CON_STRIDE = CON_W * CON_PANELS };
#define CON_TIP .10f
#define CON_WIDTH .2952f
#define CON_HEIGHT .2862f
typedef struct { float x, y, z; } con_vec;
typedef struct { con_vec p; float yaw, tilt; } con_mount;
static const con_mount con_mounts[CON_PANELS] = {
    {{-.3546f, -.3744f, -.4914f},  .5061455f, .76794487f},
    {{     0, -.3852f, -.5886f},          0, .87266463f},
    {{ .3546f, -.3744f, -.4914f}, -.5061455f, .76794487f}
};

typedef enum {
    CON_NONE, CON_OUT, CON_MAP, CON_IN, CON_NAV, CON_AUTO, CON_GOALS,
    CON_STATUS, CON_COMMS, CON_POWER, CON_OVERRIDE, CON_EJECT,
    CON_GROUP1, CON_GROUP2, CON_GROUP3, CON_CYCLE, CON_LINK, CON_ZOOM,
    CON_ROW1, CON_ROW2, CON_ROW3, CON_ROW4, CON_ROW5, CON_ROW6,
    CON_ROW7, CON_ROW8, CON_ROW9, CON_BACK, CON_MISSION
} con_action;
typedef struct { int x, y, w, h; } con_rect;
enum { CON_FRIEND, CON_FOE, CON_NEUTRAL, CON_WAYPOINT, CON_BLIPS=128 };
typedef struct {
    int8_t x, y;
    uint8_t kind, selected;
} con_blip;

typedef struct {
    con_blip blips[CON_BLIPS];
    int count, contacts;
    bool radar;
    int heading, nav, distance, range, bearing, heat, group, selected, page, rows;
    float zoom_center[2];  /* left eye clip space */
    bool enabled, map, autopilot, goals, shutdown, linked, override, zoom, startup, status, lit[9];
    char weapon[4][14], row[10][22];
    int number[10];
} con_display;
extern con_display con_live;

/* The HUD has already applied this game's visibility and range rules.
 * Quantize at panel resolution so subpixel motion doesn't dirty the atlas. */
static inline void con_plot(con_display *d, float x, float forward, int kind, bool selected)
{
    if (!isfinite(x) || !isfinite(forward)) return;
    float length=hypotf(x,forward);
    // Reserve the centre for the player's chevron. Keep bearings unchanged.
    if (!isfinite(length)) return;
    float scale=(15.f+42.f*fminf(1,length))/fmaxf(.00001f,length);
    int slot=d->count;
    if (slot==CON_BLIPS) {
        if (!selected) return;
        slot--;
        if (d->blips[slot].kind!=CON_WAYPOINT) --d->contacts;
    } else ++d->count;
    d->blips[slot]=(con_blip){(int8_t)lrintf(x*scale),(int8_t)lrintf(-forward*scale),
                              (uint8_t)kind,selected};
    if (kind!=CON_WAYPOINT) ++d->contacts;
}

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
    return panel == CON_MIDDLE && d->page >= 0 ? d->rows + 1 : 6;
}

static inline con_rect con_box(int panel, int i, const con_display *d)
{
    if (panel == CON_MIDDLE && d->page >= 0) {
        if (i == d->rows) return (con_rect){106, 285, 172, 49};
        if (d->rows <= 5) return (con_rect){24, 56 + i*45, 336, 41};
        return (con_rect){20 + 174*(i%2), 56 + i/2*45, 170, 41};
    }
    if (panel == CON_MIDDLE) {
        if (i == 5) return (con_rect){226, 66, 116, 46};
        if (i >= 3) return (con_rect){53+(i-3)*160, 229, 118, 67};
        return (con_rect){40+i*106, 140, 92, 35};
    }
    return (con_rect){38+(i%3)*108, 232+(i/3)*55, 92, 35};
}

/* Top of the cap at rest. The stationary contact plane keeps travel from
 * moving the target out from under a controller while confirming a hold. */
static inline float con_surface(con_action key)
{
    if (key == CON_MISSION) return .00963f;  /* Systems glass */
    if (key >= CON_ROW1) return .04212f;
    if (key == CON_OVERRIDE || key == CON_EJECT) return .036f;
    return key ? .01845f : 0.f;
}

static inline con_action con_key(int panel, int i, const con_display *d)
{
    if (panel == CON_MIDDLE && d->page >= 0)
        return i == d->rows ? CON_BACK : (con_action)(CON_ROW1 + i);
    if (panel == CON_MIDDLE && i == 5) return CON_MISSION;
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
        const int count = con_count(i,d);
        // Intersect raised keys before the backing, including off-axis rays.
        for (int j=0; j<=count; ++j) {
            con_action key = j<count ? con_key(i,j,d) : CON_NONE;
            float depth = con_surface(key);
            float t = pointer ? (depth-o.z)/v.z : CON_TIP;
            float gap = o.z + t*v.z - depth;
            if (t<0 || t>=near || (!pointer && (gap>.085f || gap<-.05f))) continue;
            float u = .5f + (o.x + t*v.x)/CON_WIDTH;
            float w = .5f - (o.y + t*v.y)/CON_HEIGHT;
            if (!(u >= 0 && u < 1 && w >= 0 && w < 1)) continue;
            int x = (int)(u*CON_W), y = (int)(w*CON_H);
            if (key) {
                con_rect r = con_box(i,j,d);
                if (x<r.x || x>=r.x+r.w || y<r.y || y>=r.y+r.h) continue;
            }
            near = t;
            best = (con_hit){i,x,y,gap,key};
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
