#ifndef MERCS_XR_GAME_H
#define MERCS_XR_GAME_H

#include <stdbool.h>
#include "xr_pilot.h"
#include "xr_console.h"
#include <stddef.h>
#include <stdint.h>

enum { MERCS_XR_EYES = 2, MERCS_XR_HUD = 2, MERCS_XR_SURFACES = 3 };
enum { MERCS_XR_HUD_WIDTH = 1024, MERCS_XR_HUD_HEIGHT = 768 };

typedef enum {
    VR_FIRE, VR_GROUP_FIRE, VR_JUMP, VR_BACK, VR_WEAPON, VR_TARGET,
    VR_INSPECT, VR_GROUP, VR_NAV, VR_PREV_TARGET, VR_UP, VR_DOWN,
    VR_MENU, VR_RECENTER, VR_ALIGN, VR_CENTER, VR_PRECISION, VR_STOP, VR_BUTTON_COUNT
} mercs_vr_button;

typedef struct {
    float move_x, move_y, aim_x, aim_y, panel_x, panel_y;
    con_action console;
    float motion_x, motion_y;
    bool pointing;
    bool held[VR_BUTTON_COUNT], pressed[VR_BUTTON_COUNT];
} mercs_vr_input;

/* Pose relative to the pilot's seated orientation, in OpenXR axes and metres. */
typedef struct {
    float quat[4], pos[3], tangents[4];   /* left, right, down, up */
    int width, height;
} mercs_vr_eye;

typedef struct {
    mercs_vr_eye eyes[MERCS_XR_EYES];
    mercs_vr_input input;
    float dt, elapsed;
    bool focused, smoke;
    unsigned frame;
} mercs_vr_frame;

struct SDL_GPUDevice;
struct SDL_GPUTexture;
struct SDL_GPUCommandBuffer;
typedef struct mercs_xr_game mercs_xr_game;

mercs_xr_game *mercs_xr_new(void);
bool mercs_xr_device_props(mercs_xr_game *xr, uint32_t props);
bool mercs_xr_start(mercs_xr_game *xr, struct SDL_GPUDevice *gpu);
int mercs_xr_begin(mercs_xr_game *xr, mercs_vr_frame *frame);  /* -2 error, -1 exit, 0 idle, 1 render */
bool mercs_xr_submit(mercs_xr_game *xr, struct SDL_GPUCommandBuffer *commands,
                   struct SDL_GPUTexture *const surfaces[MERCS_XR_SURFACES]);
bool mercs_xr_direct_targets(mercs_xr_game *xr, struct SDL_GPUTexture *eyes[MERCS_XR_EYES]);
bool mercs_xr_profiling(const mercs_xr_game *xr);
void mercs_xr_encoded(mercs_xr_game *xr, uint64_t start, uint64_t elapsed, unsigned commands, size_t uploaded);
void mercs_xr_menu(mercs_xr_game *xr, bool active);
bool mercs_xr_blank_eyes(mercs_xr_game *xr);
void mercs_xr_stop(mercs_xr_game *xr);  /* release session and its textures before GPU device */
void mercs_xr_free(mercs_xr_game *xr);

#endif
