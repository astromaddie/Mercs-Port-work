/* cc -std=c99 -Isrc tests/test_xr_pilot.c -lm -o test-pilot && ./test-pilot */
#include "xr_pilot.h"
#include <assert.h>

static void near_value(float x, float expected)
{
    assert(fabsf(x - expected) < .0001f);
}

static void sample(int hz)
{
    pilot_settings cfg = PILOT_DEFAULTS;
    pilot_state state = {0};
    float dt = 1.f / hz, x, y, pan = 0, tilt = 0;
    for (int i = 0; i <= 2 * hz; ++i) {
        float t = fminf(i * dt, 1);
        pilot_motion(&state, cfg, true, true, remainderf(176 + 20*t, 360), -8*t, dt, &x, &y);
        pilot_aim(cfg, true, false, 0, 0, x, y, dt, &pan, &tilt);
    }
    near_value(pan * 90, 15);
    near_value(-tilt * 60, -6);
    pilot_motion(&state, cfg, false, true, 90, 58, dt, &x, &y);
    near_value(x, 0); near_value(y, 0);
    pilot_motion(&state, cfg, true, true, 85, 52, dt, &x, &y);
    near_value(x, 0); near_value(y, 0);
    pilot_motion(&state, cfg, true, false, 84, 51, dt, &x, &y);
    pilot_motion(&state, cfg, true, true, 76, 41, dt, &x, &y);
    near_value(x, 0); near_value(y, 0);
    pilot_motion(&state, cfg, true, true, 120, 41, dt, &x, &y);
    near_value(x, 0);
    pilot_aim(cfg, true, true, 1, 1, 5, 5, dt, &pan, &tilt);
    near_value(pan, 0); near_value(tilt, 0);
    for (int i = 0; i < hz; ++i) pilot_aim(cfg, true, false, .5f, 1, 0, 0, dt, &pan, &tilt);
    pilot_aim(cfg, true, false, 0, 0, 0, 0, dt, &pan, &tilt);
    near_value(pan, .35f); near_value(tilt, -1);
    cfg.mode = PILOT_MOTION;
    cfg.smoothing = 0;
    pilot_motion(&state, cfg, true, true, 120, 41, dt, &x, &y);
    pilot_motion(&state, cfg, false, true, 113, 41, dt, &x, &y);
    near_value(x, 0);
    pilot_motion(&state, cfg, false, true, 115, 41, dt, &x, &y);
    near_value(x, 1.5f);
    cfg.mode = PILOT_CLASSIC;
    pilot_aim(cfg, true, false, 0, 0, x, y, dt, &pan, &tilt);
    near_value(pan, 0); near_value(tilt, 0);
    pilot_aim(cfg, false, false, 1, -1, x, y, dt, &pan, &tilt);
    near_value(pan, dt); near_value(tilt, dt);
    float v = 0;
    for (int i = 0; i < hz; ++i) v = pilot_throttle(&state, true, v, .6f, false, dt);
    near_value(pilot_throttle(&state, true, v, 0, false, dt), .6f);
    for (int i = 0; i < hz; ++i) v = pilot_throttle(&state, true, v, -1, false, dt);
    near_value(v, 0);
    v = pilot_throttle(&state, true, v, 0, false, dt);
    v = pilot_throttle(&state, true, v, -1, false, dt);
    near_value(v, -dt);
    near_value(pilot_throttle(&state, true, v, 1, true, dt), 0);
    near_value(pilot_throttle(&state, true, 0, 1, false, dt), 0);
    near_value(pilot_throttle(&state, false, 0, .5f, false, dt), .5f);
    printf("%d Hz passed\n", hz);
}

int main(void)
{
    sample(60); sample(90); sample(120);
    pilot_settings cfg = PILOT_DEFAULTS;
    for (int i = 0; i < 6; ++i) {
        for (int j = -13; j < 13; ++j) {
            pilot_change(&cfg, i, j < 0 ? -1 : 1);
            assert(pilot_valid(cfg));
        }
    }
    assert(cfg.mode == PILOT_HYBRID && cfg.sensitivity == 75 && !cfg.persistent);
}
