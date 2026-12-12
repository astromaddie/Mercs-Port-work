#ifndef XR_PILOT_H
#define XR_PILOT_H
#include <math.h>
#include <stdbool.h>
#include <stdio.h>

/* Settings are shared across the three titles. Flight state belongs to one session. */
enum { PILOT_HYBRID, PILOT_MOTION, PILOT_CLASSIC };
typedef struct {
    int mode, sensitivity, smoothing, stick_speed, persistent;
} pilot_settings;
#define PILOT_DEFAULTS { PILOT_HYBRID, 75, 25, 100, 0 }
extern pilot_settings pilot;
void pilot_save(void);

typedef struct {
    float yaw, pitch, pending_x, pending_y;
    bool anchored, detent;
} pilot_state;

static inline bool pilot_valid(pilot_settings p)
{
    return p.mode >= 0 && p.mode <= PILOT_CLASSIC &&
        p.sensitivity >= 25 && p.sensitivity <= 200 && p.sensitivity % 25 == 0 &&
        p.smoothing >= 0 && p.smoothing <= 100 && p.smoothing % 25 == 0 &&
        p.stick_speed >= 25 && p.stick_speed <= 150 && p.stick_speed % 25 == 0 &&
        (p.persistent == 0 || p.persistent == 1);
}

static inline void pilot_change(pilot_settings *p, int row, int step)
{
    switch (row) {
    case 0: p->mode = (p->mode + 3 + step) % 3; break;
    case 1: p->sensitivity = 25 + (p->sensitivity - 25 + 200 + step * 25) % 200; break;
    case 2: p->smoothing = (p->smoothing + 125 + step * 25) % 125; break;
    case 3: p->stick_speed = 25 + (p->stick_speed - 25 + 150 + step * 25) % 150; break;
    case 4: p->persistent = !p->persistent; break;
    case 5: *p = (pilot_settings)PILOT_DEFAULTS; break;
    }
}

static inline void pilot_label(char *s, size_t n, int row, pilot_settings p)
{
    const char *modes[] = {"Hybrid", "Motion", "Classic"};
    switch (row) {
    case 0: snprintf(s, n, "Aiming   %s", modes[p.mode]); break;
    case 1: snprintf(s, n, "Motion Sensitivity   %d%%", p.sensitivity); break;
    case 2: snprintf(s, n, "Motion Smoothing   %d ms", p.smoothing); break;
    case 3: snprintf(s, n, "Stick Speed   %d%%", p.stick_speed); break;
    case 4: snprintf(s, n, "Throttle   %s", p.persistent ? "Persistent" : "Direct"); break;
    default: snprintf(s, n, "Restore Defaults"); break;
    }
}

/* Aim in tracking space. The head, controller translation and wrist roll do
 * not drive the torso. Throw away the old reference on every clutch edge. */
static inline void pilot_motion(pilot_state *s, pilot_settings p, bool grip, bool tracked,
                                float yaw, float pitch, float dt, float *x, float *y)
{
    *x = *y = 0;
    bool active = p.mode == PILOT_MOTION ? !grip : p.mode == PILOT_HYBRID && grip;
    if (!active || !tracked || !isfinite(yaw) || !isfinite(pitch) || fabsf(pitch) > 85 ||
        !(dt > 0 && dt <= .0667f)) {
        s->anchored = false;
        s->pending_x = s->pending_y = 0;
        return;
    }
    float dx = remainderf(yaw - s->yaw, 360.f), dy = pitch - s->pitch;
    s->yaw = yaw;
    s->pitch = pitch;
    if (!s->anchored || fabsf(dx) > 30 || fabsf(dy) > 30) {
        s->anchored = true;
        s->pending_x = s->pending_y = 0;
        return;
    }
    const float k = p.smoothing ? -expm1f(-dt * 1000.f / p.smoothing) : 1.f;
    s->pending_x += dx * (p.sensitivity * .01f);
    s->pending_y += dy * (p.sensitivity * .01f);
    *x = k * s->pending_x;
    *y = k * s->pending_y;
    s->pending_x -= *x;
    s->pending_y -= *y;
}

/* A held stick can brake to zero, but reversing requires a fresh push. */
static inline float pilot_throttle(pilot_state *s, bool persistent, float old,
                                   float axis, bool stop, float dt)
{
    if (!persistent) { s->detent = false; return axis; }
    if (stop) { s->detent = true; return 0; }
    if (axis == 0) s->detent = false;
    if (s->detent) return 0;
    float v = old + axis * dt;
    if ((old > 0 && v <= 0) || (old < 0 && v >= 0)) {
        s->detent = true;
        return 0;
    }
    return fmaxf(-1.f, fminf(1.f, v));
}

static inline float pilot_stick(float v)
{
    return v * (.4f + .6f * fabsf(v));
}

static inline void pilot_aim(pilot_settings p, bool classic_position, bool center,
                             float x, float y, float dx, float dy, float dt,
                             float *pan, float *tilt)
{
    if (center) { *pan = *tilt = 0; return; }
    if (p.mode == PILOT_CLASSIC) {
        if (classic_position) { *pan = x; *tilt = -y; }
        else { *pan += x * dt; *tilt -= y * dt; }
        return;
    }
    const float rate = dt * .01f * p.stick_speed;
    *pan += pilot_stick(x) * rate + dx / 90.f;
    *tilt -= pilot_stick(y) * rate + dy / 60.f;
}
#endif
