#include "xr_game.h"
#include "xr_console_art.h"

#include <openxr/openxr.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_openxr.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

pilot_settings pilot = PILOT_DEFAULTS;

static const char pilot_format[] =
    "[vr]\naim_mode = %d\nmotion_sensitivity = %d\nmotion_smoothing_ms = %d\n"
    "stick_speed = %d\npersistent_throttle = %d\n";

static bool pilot_path(char *path, size_t size)
{
    char *dir = SDL_GetPrefPath("MechWarrior", "Frame");
    if (!dir) return false;
    int n = snprintf(path, size, "%spilot.toml", dir);
    SDL_free(dir);
    return n > 0 && (size_t)n < size;
}

static void pilot_load(void)
{
    char path[1024];
    if (!pilot_path(path, sizeof path)) return;
    FILE *f = fopen(path, "r");
    if (!f) return;
    pilot_settings p;
    if (fscanf(f, pilot_format, &p.mode, &p.sensitivity, &p.smoothing,
               &p.stick_speed, &p.persistent) == 5 && pilot_valid(p)) pilot = p;
    fclose(f);
}

void pilot_save(void)
{
    char path[1024], tmp[1032];
    if (!pilot_path(path, sizeof path)) return;
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (f) {
        int n = fprintf(f, pilot_format, pilot.mode, pilot.sensitivity, pilot.smoothing,
                        pilot.stick_speed, pilot.persistent);
        if (fclose(f) == 0 && n > 0 && rename(tmp, path) == 0) return;
        remove(tmp);
    }
    fprintf(stderr, "[openxr] Could not save pilot settings to %s\n", path);
}

#define FRAME_PROFILE "/interaction_profiles/valve/frame_controller_valve"
#define FRAME_EXTENSION "XR_VALVE_frame_controller_interaction"

typedef struct {
    XrSwapchain handle;
    SDL_GPUTexture **images;
    XrRect2Di rect;
} surface;

enum { EYE_SIZE = 2160, PERF_BUCKETS = 81 };

enum { PERF_SAMPLES = 2048 };
typedef enum { PERF_WAIT, PERF_RECORD, PERF_ENCODE, PERF_IMAGES, PERF_SUBMIT,
               PERF_RELEASE, PERF_THREAD, PERF_STAGES } perf_stage;

typedef struct {
    Uint64 samples[PERF_STAGES][PERF_SAMPLES];
    Uint64 wait, cpu_at, encode_at, encode, commands, upload_bytes;
    XrTime first, last, nominal_period;
    unsigned count;
} perf_trace;

static Uint64 thread_time_ns(void)
{
    struct timespec cpu;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu)) return 0;
    return (Uint64)cpu.tv_sec * 1000000000u + (Uint64)cpu.tv_nsec;
}

static int compare_ns(const void *a, const void *b)
{
    const Uint64 x = *(const Uint64 *)a, y = *(const Uint64 *)b;
    return (x > y) - (x < y);
}

static void print_profile(perf_trace *trace)
{
    if (!trace || trace->count < 2) return;
    static const char *const stages[] = {"xr wait", "game and record", "GPU encode",
        "swapchain wait", "queue submit", "release and end", "thread CPU"};
    const double seconds = (double)(trace->last - trace->first) * 1e-9;
    if (seconds > 0.0) fprintf(stderr,
        "[vr-perf] steady window %.3f s, %u intervals, %.2f fps, nominal %.3f ms, %.0f commands/frame, %.1f KiB uploaded/frame\n",
        seconds, trace->count - 1, (double)(trace->count - 1) / seconds,
        (double)trace->nominal_period * 1e-6, (double)trace->commands / trace->count,
        (double)trace->upload_bytes / (1024.0 * trace->count));
    for (int i = 0; i < PERF_STAGES; ++i) {
        Uint64 *values = trace->samples[i];
        qsort(values, trace->count, sizeof *values, compare_ns);
        fprintf(stderr, "[vr-perf] %s p50 %.3f ms p95 %.3f ms\n",
            stages[i], (double)values[(trace->count - 1) / 2] * 1e-6,
            (double)values[(trace->count * 95 + 99) / 100 - 1] * 1e-6);
    }
}

struct mercs_xr_game {
    XrInstance instance;
    XrSystemId system;
    XrSession session;
    pilot_state wrist;
    con_control console;
    con_picture last_picture;
    surface atlas;
    bool atlas_valid;
    XrAction click;
    SDL_GPUTransferBuffer *upload;
    XrSpace local, pointer_space;
    XrActionSet actions;
    XrAction buttons[VR_BUTTON_COUNT], sticks[2], pointer;
    XrView views[MERCS_XR_EYES];
    XrPosef anchor, menu_panel;
    XrFrameState state;
    XrTime last_time, start_time, view_down, focused_since;
    SDL_GPUDevice *gpu;
    surface targets[MERCS_XR_SURFACES];
    mercs_vr_input input;
    bool running, focused, exiting, pending, anchored, armed, smoke, logged_profile;
    bool view_recentered, focused_anchor, menu_active, menu_anchored;
    bool blank_eyes, last_eyes_blank;
    bool direct_failed;
    int64_t direct_format;
    int direct_count;
    unsigned submitted, reused_blank_eyes;
    Uint64 ready_deadline, render_begin;
    perf_trace *profile;
    XrTime period;
    unsigned perf_count, late_frames, render_histogram[PERF_BUCKETS];
};

static const XrViewConfigurationType stereo = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
static const XrViewStateFlags valid_poses = XR_VIEW_STATE_POSITION_VALID_BIT | XR_VIEW_STATE_ORIENTATION_VALID_BIT;

static bool checked(XrResult result, const char *operation)
{
    if (result == XR_SUCCESS) return true;
    fprintf(stderr, "[openxr] %s returned %d\n", operation, (int)result);
    return false;
}

mercs_xr_game *mercs_xr_new(void)
{
    mercs_xr_game *xr = calloc(1, sizeof *xr);
    if (xr) {
        pilot_load();
        if (!SDL_GetHint(SDL_HINT_OPENXR_LIBRARY))
            SDL_SetHint(SDL_HINT_OPENXR_LIBRARY, "libopenxr_loader.so.1");
        xr->smoke = getenv("MERCS_VR_SMOKE") != NULL;
        if (xr->smoke && getenv("MERCS_VR_PERF_ONLY")) xr->profile = calloc(1, sizeof *xr->profile);
    }
    return xr;
}

bool mercs_xr_device_props(mercs_xr_game *xr, uint32_t props)
{
    static const char *const extensions[] = {FRAME_EXTENSION};
    xr->instance = XR_NULL_HANDLE;
    return SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_XR_ENABLE_BOOLEAN, true) &&
           SDL_SetPointerProperty(props, SDL_PROP_GPU_DEVICE_CREATE_XR_INSTANCE_POINTER, &xr->instance) &&
           SDL_SetPointerProperty(props, SDL_PROP_GPU_DEVICE_CREATE_XR_SYSTEM_ID_POINTER, &xr->system) &&
           SDL_SetNumberProperty(props, SDL_PROP_GPU_DEVICE_CREATE_XR_FORM_FACTOR_NUMBER, XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY) &&
           SDL_SetNumberProperty(props, SDL_PROP_GPU_DEVICE_CREATE_XR_VERSION_NUMBER, XR_MAKE_VERSION(1, 0, 0)) &&
           SDL_SetStringProperty(props, SDL_PROP_GPU_DEVICE_CREATE_XR_APPLICATION_NAME_STRING, "MechWarrior 2: Mercenaries VR") &&
           SDL_SetNumberProperty(props, SDL_PROP_GPU_DEVICE_CREATE_XR_EXTENSION_COUNT_NUMBER, 1) &&
           SDL_SetPointerProperty(props, SDL_PROP_GPU_DEVICE_CREATE_XR_EXTENSION_NAMES_POINTER, (void *)extensions);
}

static bool action(mercs_xr_game *xr, XrAction *out, XrActionSuggestedBinding *binding,
                   XrActionType type, const char *name, const char *label, const char *path)
{
    XrActionCreateInfo info = {.type = XR_TYPE_ACTION_CREATE_INFO, .actionType = type};
    SDL_strlcpy(info.actionName, name, sizeof info.actionName);
    SDL_strlcpy(info.localizedActionName, label, sizeof info.localizedActionName);
    if (!checked(xrCreateAction(xr->actions, &info, out), "xrCreateAction") ||
        !checked(xrStringToPath(xr->instance, path, &binding->binding), path))
        return false;
    binding->action = *out;
    return true;
}

static bool setup_input(mercs_xr_game *xr)
{
    static const struct { const char *name, *label, *path; } buttons[VR_BUTTON_COUNT] = {
        [VR_FIRE] = {"fire", "Fire Selected Weapon", "/user/hand/right/input/trigger/value"},
        [VR_GROUP_FIRE] = {"group_fire", "Fire Weapon Group", "/user/hand/left/input/trigger/value"},
        [VR_JUMP] = {"jump", "Jump Jets", "/user/hand/right/input/a/click"},
        [VR_BACK] = {"back", "Back", "/user/hand/right/input/b/click"},
        [VR_WEAPON] = {"weapon", "Cycle Weapon", "/user/hand/right/input/x/click"},
        [VR_TARGET] = {"target", "Next Target", "/user/hand/right/input/y/click"},
        [VR_INSPECT] = {"inspect", "Inspect Target", "/user/hand/right/input/bumper/click"},
        [VR_GROUP] = {"group", "Cycle Weapon Group", "/user/hand/left/input/bumper/click"},
        [VR_NAV] = {"nav", "Next Nav Point", "/user/hand/left/input/dpad_right/click"},
        [VR_PREV_TARGET] = {"prev_target", "Previous Target", "/user/hand/left/input/dpad_left/click"},
        [VR_UP] = {"up", "Menu Up", "/user/hand/left/input/dpad_up/click"},
        [VR_DOWN] = {"down", "Menu Down", "/user/hand/left/input/dpad_down/click"},
        [VR_MENU] = {"pause", "Pause Menu", "/user/hand/right/input/menu/click"},
        [VR_RECENTER] = {"view", "Back or Recenter", "/user/hand/left/input/view/click"},
        [VR_ALIGN] = {"align", "Align Legs", "/user/hand/left/input/thumbstick/click"},
        [VR_CENTER] = {"center", "Center Torso", "/user/hand/right/input/thumbstick/click"},
        [VR_PRECISION] = {"precision", "Motion Aim", "/user/hand/right/input/squeeze/value"},
        [VR_STOP] = {"stop", "Stop Throttle", "/user/hand/left/input/squeeze/value"}
    };
    const XrActionSetCreateInfo set = {
        .type = XR_TYPE_ACTION_SET_CREATE_INFO, .actionSetName = "flight", .localizedActionSetName = "Flight"
    };
    XrActionSuggestedBinding bindings[VR_BUTTON_COUNT + 4];
    XrInteractionProfileSuggestedBinding profile = {
        .type = XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING,
        .countSuggestedBindings = SDL_arraysize(bindings), .suggestedBindings = bindings
    };
    if (!checked(xrCreateActionSet(xr->instance, &set, &xr->actions), "xrCreateActionSet")) return false;
    for (int i = 0; i < VR_BUTTON_COUNT; ++i) {
        if (!action(xr, &xr->buttons[i], &bindings[i],
                    i == VR_PRECISION || i == VR_STOP ? XR_ACTION_TYPE_FLOAT_INPUT : XR_ACTION_TYPE_BOOLEAN_INPUT,
                    buttons[i].name, buttons[i].label, buttons[i].path)) return false;
    }
    if (!action(xr, &xr->sticks[0], &bindings[VR_BUTTON_COUNT], XR_ACTION_TYPE_VECTOR2F_INPUT,
                "drive", "Throttle and Steer", "/user/hand/left/input/thumbstick") ||
        !action(xr, &xr->sticks[1], &bindings[VR_BUTTON_COUNT + 1], XR_ACTION_TYPE_VECTOR2F_INPUT,
                "aim", "Aim Torso", "/user/hand/right/input/thumbstick") ||
        !action(xr, &xr->pointer, &bindings[VR_BUTTON_COUNT + 2], XR_ACTION_TYPE_POSE_INPUT,
                "menu_pointer", "Menu Pointer", "/user/hand/right/input/aim/pose") ||
        !action(xr, &xr->click, &bindings[VR_BUTTON_COUNT + 3], XR_ACTION_TYPE_VIBRATION_OUTPUT,
                "console_click", "Console Click", "/user/hand/right/output/haptic") ||
        !checked(xrStringToPath(xr->instance, FRAME_PROFILE, &profile.interactionProfile), "Frame interaction profile") ||
        !checked(xrSuggestInteractionProfileBindings(xr->instance, &profile), "Frame suggested bindings"))
        return false;
    fprintf(stderr, "[openxr] Frame suggested bindings accepted\n");
    const XrSessionActionSetsAttachInfo attach = {
        .type = XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO, .countActionSets = 1, .actionSets = &xr->actions
    };
    const XrActionSpaceCreateInfo pointer = {
        .type = XR_TYPE_ACTION_SPACE_CREATE_INFO, .action = xr->pointer, .poseInActionSpace.orientation.w = 1
    };
    return checked(xrAttachSessionActionSets(xr->session, &attach), "xrAttachSessionActionSets") &&
           checked(xrCreateActionSpace(xr->session, &pointer, &xr->pointer_space), "xrCreateActionSpace");
}

static void destroy_surfaces(mercs_xr_game *xr)
{
    if (xr->atlas.images) SDL_DestroyGPUXRSwapchain(xr->gpu,xr->atlas.handle,xr->atlas.images);
    if (xr->upload) SDL_ReleaseGPUTransferBuffer(xr->gpu,xr->upload);
    xr->atlas = (surface){0};
    xr->upload = NULL;
    xr->atlas_valid = false;
    for (int i = MERCS_XR_SURFACES - 1; i >= 0; --i) {
        surface *target = &xr->targets[i];
        if (target->images) SDL_DestroyGPUXRSwapchain(xr->gpu, target->handle, target->images);
        else if (target->handle) xrDestroySwapchain(target->handle);
        *target = (surface){0};
    }
}

static bool create_surfaces(mercs_xr_game *xr, const XrViewConfigurationView views[MERCS_XR_EYES],
                            SDL_GPUTextureFormat format)
{
    for (int i = 0; i < MERCS_XR_SURFACES; ++i) {
        const bool hud = i == MERCS_XR_HUD;
        surface *target = &xr->targets[i];
        /* Keep the launch size fixed. The Frame's recommended extent is the upper bound. */
        XrSwapchainCreateInfo info = {
            .type = XR_TYPE_SWAPCHAIN_CREATE_INFO,
            .usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT,
            .sampleCount = 1, .faceCount = 1, .arraySize = 1, .mipCount = 1,
            .width = hud ? MERCS_XR_HUD_WIDTH : SDL_min(views[i].recommendedImageRectWidth, EYE_SIZE),
            .height = hud ? MERCS_XR_HUD_HEIGHT : SDL_min(views[i].recommendedImageRectHeight, EYE_SIZE)
        };
        SDL_GPUTextureFormat view_format = format;
        if (xr->direct_format && !hud) {
            info.format = xr->direct_format;
            info.usageFlags |= XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT;
            view_format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        }
        if (!checked(SDL_CreateGPUXRSwapchain(xr->gpu, xr->session, &info, view_format,
                                             &target->handle, &target->images), "SDL_CreateGPUXRSwapchain")) return false;
        target->rect.extent = (XrExtent2Di){(int32_t)info.width, (int32_t)info.height};
        fprintf(stderr, "[openxr] %s %u x %u RGBA8 sRGB%s\n", hud ? "HUD" : i == 0 ? "left eye" : "right eye",
                info.width, info.height, xr->direct_format && !hud ? " (direct)" : "");
    }
    return true;
}

static bool make_targets(mercs_xr_game *xr)
{
    uint32_t count;
    XrViewConfigurationView views[MERCS_XR_EYES] = {
        {.type = XR_TYPE_VIEW_CONFIGURATION_VIEW}, {.type = XR_TYPE_VIEW_CONFIGURATION_VIEW}
    };
    if (!checked(xrEnumerateViewConfigurationViews(xr->instance, xr->system, stereo, MERCS_XR_EYES,
                                                 &count, views), "xrEnumerateViewConfigurationViews") ||
        count != MERCS_XR_EYES) return false;
    int format_count = 0;
    SDL_GPUTextureFormat *formats = SDL_GetGPUXRSwapchainFormats(xr->gpu, xr->session, &format_count);
    SDL_GPUTextureFormat format = SDL_GPU_TEXTUREFORMAT_INVALID;
    for (int i = 0; formats && i < format_count; ++i) {
        if (formats[i] == SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB) {
            format = formats[i];
            break;
        }
    }
    SDL_free(formats);
    if (format == SDL_GPU_TEXTUREFORMAT_INVALID) {
        fprintf(stderr, "[openxr] RGBA8 sRGB eye images unavailable\n");
        return false;
    }
    /* A patched SDL Vulkan backend advertises the runtime format it can
     * expose as an UNORM view. The platform keeps interpreting it as sRGB. */
    xr->direct_format = SDL_GetNumberProperty(SDL_GetGPUDeviceProperties(xr->gpu),
                                              "SDL.gpu.device.xr.rgba8_srgb_swapchain_format", 0);
    if (create_surfaces(xr, views, format)) return true;
    if (!xr->direct_format) return false;
    SDL_WaitForGPUIdle(xr->gpu);
    destroy_surfaces(xr);
    xr->direct_format = 0;
    fprintf(stderr, "[openxr] Direct eye targets unavailable; using eye copies\n");
    return create_surfaces(xr, views, format);
}

static bool console_start(mercs_xr_game *xr);

bool mercs_xr_start(mercs_xr_game *xr, SDL_GPUDevice *gpu)
{
    xr->gpu = gpu;
    const XrSessionCreateInfo session = {.type = XR_TYPE_SESSION_CREATE_INFO};
    const XrReferenceSpaceCreateInfo space = {
        .type = XR_TYPE_REFERENCE_SPACE_CREATE_INFO, .referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL,
        .poseInReferenceSpace.orientation.w = 1.f
    };
    XrEnvironmentBlendMode modes[3];
    uint32_t count = 0;
    if (!checked(xrEnumerateEnvironmentBlendModes(xr->instance, xr->system, stereo, SDL_arraysize(modes),
                                                 &count, modes), "xrEnumerateEnvironmentBlendModes"))
        return false;
    bool opaque = false;
    for (uint32_t i = 0; i < count; ++i) opaque |= modes[i] == XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    if (!opaque) return false;
    xr->ready_deadline = SDL_GetTicks() + 30000;
    bool started = checked(SDL_CreateGPUXRSession(gpu, &session, &xr->session), "SDL_CreateGPUXRSession") &&
           setup_input(xr) && checked(xrCreateReferenceSpace(xr->session, &space, &xr->local), "xrCreateReferenceSpace") &&
           make_targets(xr);
    if (started && !console_start(xr))
        fprintf(stderr,"[openxr] console unavailable, keeping controller bindings\n");
    return started;
}

static bool events(mercs_xr_game *xr)
{
    for (;;) {
        XrEventDataBuffer event = {.type = XR_TYPE_EVENT_DATA_BUFFER};
        XrResult result = xrPollEvent(xr->instance, &event);
        if (result == XR_EVENT_UNAVAILABLE) return true;
        if (!checked(result, "xrPollEvent")) return false;
        if (event.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
            xr->exiting = true;
            return true;
        }
        if (event.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) xr->anchored = xr->menu_anchored = false;
        if (event.type == XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED) xr->logged_profile = false;
        if (event.type != XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) continue;
        const XrEventDataSessionStateChanged *change = (const void *)&event;
        if (change->session != xr->session) continue;
        const XrSessionState state = change->state;
        fprintf(stderr, "[openxr] session state %d\n", (int)state);
        xr->focused = state == XR_SESSION_STATE_FOCUSED;
        if (!xr->focused) {
            xr->input = (mercs_vr_input){0};
            xr->armed = false;
            xr->wrist = (pilot_state){0};
            xr->view_down = xr->focused_since = 0;
        }
        if (state == XR_SESSION_STATE_READY) {
            const XrSessionBeginInfo begin = {.type = XR_TYPE_SESSION_BEGIN_INFO, .primaryViewConfigurationType = stereo};
            if (!checked(xrBeginSession(xr->session, &begin), "xrBeginSession")) return false;
            xr->running = true;
        } else if (state == XR_SESSION_STATE_STOPPING) {
            if (!checked(xrEndSession(xr->session), "xrEndSession")) return false;
            xr->running = false;
            xr->last_time = 0;
        } else if (state == XR_SESSION_STATE_LOSS_PENDING || state == XR_SESSION_STATE_EXITING) {
            xr->exiting = true;
        }
    }
}

static float deadzone(float axis)
{
    const float magnitude = fabsf(axis);
    return magnitude <= .18f ? 0.f : copysignf((magnitude - .18f) / .82f, axis);
}

static mercs_vr_input poll_input(mercs_xr_game *xr)
{
    mercs_vr_input next = {0};
    const XrActiveActionSet active = {.actionSet = xr->actions};
    const XrActionsSyncInfo sync = {.type = XR_TYPE_ACTIONS_SYNC_INFO, .countActiveActionSets = 1, .activeActionSets = &active};
    if (!xr->focused || xrSyncActions(xr->session, &sync) != XR_SUCCESS) {
        xr->armed = false;
        xr->wrist.anchored = false;
        return next;
    }
    XrActionStateGetInfo get = {.type = XR_TYPE_ACTION_STATE_GET_INFO};
    for (int i = 0; i < VR_BUTTON_COUNT; ++i) {
        if (i == VR_PRECISION || i == VR_STOP) {
            XrActionStateFloat grip = {.type = XR_TYPE_ACTION_STATE_FLOAT};
            get.action = xr->buttons[i];
            if (xrGetActionStateFloat(xr->session, &get, &grip) == XR_SUCCESS && grip.isActive)
                next.held[i] = grip.currentState >= (xr->input.held[i] ? .35f : .60f);
            continue;
        }
        XrActionStateBoolean value = {.type = XR_TYPE_ACTION_STATE_BOOLEAN};
        get.action = xr->buttons[i];
        if (xrGetActionStateBoolean(xr->session, &get, &value) == XR_SUCCESS && value.isActive)
            next.held[i] = value.currentState != XR_FALSE;
    }
    XrVector2f axes[2] = {0};
    for (int i = 0; i < 2; ++i) {
        XrActionStateVector2f vec = {.type = XR_TYPE_ACTION_STATE_VECTOR2F};
        get.action = xr->sticks[i];
        if (xrGetActionStateVector2f(xr->session, &get, &vec) == XR_SUCCESS && vec.isActive)
            axes[i] = vec.currentState;
    }
    next.move_x = deadzone(axes[0].x);
    next.move_y = deadzone(axes[0].y);
    next.aim_x = deadzone(axes[1].x);
    next.aim_y = deadzone(axes[1].y);
    if (!xr->logged_profile) {
        XrPath hand;
        XrInteractionProfileState profile = {.type = XR_TYPE_INTERACTION_PROFILE_STATE};
        char path[XR_MAX_PATH_LENGTH];
        uint32_t length;
        if (xrStringToPath(xr->instance, "/user/hand/right", &hand) == XR_SUCCESS &&
            xrGetCurrentInteractionProfile(xr->session, hand, &profile) == XR_SUCCESS && profile.interactionProfile &&
            xrPathToString(xr->instance, profile.interactionProfile, sizeof path, &length, path) == XR_SUCCESS) {
            fprintf(stderr, "[openxr] active profile %s\n", path);
            xr->logged_profile = true;
        }
    }
    if (!xr->armed) {
        bool neutral = next.move_x == 0 && next.move_y == 0 && next.aim_x == 0 && next.aim_y == 0;
        /* A relaxed grip must not block menu buttons or flight after focus returns. */
        for (int i = 0; i < VR_BUTTON_COUNT; ++i)
            if (i != VR_PRECISION && i != VR_STOP) neutral &= !next.held[i];
        xr->armed = neutral;
        return (mercs_vr_input){0};
    }
    for (int i = 0; i < VR_BUTTON_COUNT; ++i) next.pressed[i] = next.held[i] && !xr->input.held[i];
    return next;
}

static XrQuaternionf mul(XrQuaternionf a, XrQuaternionf b)
{
    return (XrQuaternionf){
        a.w*b.x + a.x*b.w + a.y*b.z - a.z*b.y,
        a.w*b.y - a.x*b.z + a.y*b.w + a.z*b.x,
        a.w*b.z + a.x*b.y - a.y*b.x + a.z*b.w,
        a.w*b.w - a.x*b.x - a.y*b.y - a.z*b.z
    };
}

static XrVector3f rotate(XrQuaternionf q, XrVector3f v)
{
    const XrQuaternionf r = mul(mul(q, (XrQuaternionf){v.x, v.y, v.z, 0}),
                                (XrQuaternionf){-q.x, -q.y, -q.z, q.w});
    return (XrVector3f){r.x, r.y, r.z};
}

con_display con_live;

static void console_input(mercs_xr_game *xr, mercs_vr_frame *frame)
{
    con_control *s = &xr->console;
    mercs_vr_input *in = &frame->input;
    const bool grip = in->held[VR_STOP];
    const bool trigger = in->held[VR_FIRE];
    const bool enabled = xr->atlas.handle && con_live.enabled && xr->armed && xr->focused &&
        !xr->menu_active && !in->pressed[VR_RECENTER] && !in->pressed[VR_MENU];
    if (!enabled) {
        *s = (con_control){.hit.panel = -1, .require_release = trigger};
        return;
    }
    XrSpaceLocation loc = {.type = XR_TYPE_SPACE_LOCATION};
    const XrSpaceLocationFlags valid = XR_SPACE_LOCATION_POSITION_TRACKED_BIT |
        XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT |
        XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
    con_hit h = {.panel=-1};
    if (xrLocateSpace(xr->pointer_space, xr->local, xr->state.predictedDisplayTime, &loc) == XR_SUCCESS &&
            (loc.locationFlags & valid) == valid) {
        const XrQuaternionf inverse = {0,-xr->anchor.orientation.y,0,xr->anchor.orientation.w};
        const XrVector3f pos = loc.pose.position, a = xr->anchor.position;
        const XrVector3f o = rotate(inverse,(XrVector3f){pos.x-a.x,pos.y-a.y,pos.z-a.z});
        const XrVector3f v = rotate(inverse,rotate(loc.pose.orientation,(XrVector3f){0,0,-1}));
        h = con_pick(&con_live,(con_vec){o.x,o.y,o.z},(con_vec){v.x,v.y,v.z},grip);
    }
    /* Decide brake vs pointer on the squeeze edge, not halfway through a drag. */
    if (!grip) s->brake = false;
    else if (in->pressed[VR_STOP]) s->brake = pilot.persistent && h.panel < 0;
    if (s->brake) h = (con_hit){.panel=-1};
    if (!grip || !s->brake) in->held[VR_STOP] = false;
    const bool pointing = grip && !s->brake;
    if (pointing || h.panel >= 0) {
        s->capture = true;
        xr->wrist.anchored = false;
        in->motion_x = in->motion_y = 0;
    }
    if (s->capture) {
        in->pressed[VR_FIRE] = in->held[VR_FIRE] = false;
        in->pressed[VR_GROUP_FIRE] = in->held[VR_GROUP_FIRE] = false;
        if (!pointing && h.panel < 0 && !trigger && !xr->input.held[VR_GROUP_FIRE]) s->capture = false;
    }
    in->console = con_step(s,h,pointing,trigger,xr->input.pressed[VR_FIRE],frame->dt);
    if (in->console) {
        const XrHapticActionInfo info = {.type=XR_TYPE_HAPTIC_ACTION_INFO,.action=xr->click};
        const XrHapticVibration pulse = {.type=XR_TYPE_HAPTIC_VIBRATION,.duration=18000000,
                                         .frequency=XR_FREQUENCY_UNSPECIFIED,.amplitude=.32f};
        xrApplyHapticFeedback(xr->session,&info,(const XrHapticBaseHeader *)&pulse);
    }
}

static bool console_start(mercs_xr_game *xr)
{
    XrSystemProperties props = {.type=XR_TYPE_SYSTEM_PROPERTIES};
    if (XR_FAILED(xrGetSystemProperties(xr->instance,xr->system,&props)) ||
        props.graphicsProperties.maxLayerCount < 6) return false;
    const XrSwapchainCreateInfo info = {
        .type=XR_TYPE_SWAPCHAIN_CREATE_INFO,
        .usageFlags=XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT,
        .sampleCount=1,.faceCount=1,.arraySize=1,.mipCount=1,.width=CON_STRIDE,.height=CON_H
    };
    const SDL_GPUTransferBufferCreateInfo transfer = {
        .usage=SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,.size=CON_STRIDE*CON_H*4
    };
    xr->upload=SDL_CreateGPUTransferBuffer(xr->gpu,&transfer);
    if (!xr->upload || XR_FAILED(SDL_CreateGPUXRSwapchain(xr->gpu,xr->session,&info,
            SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB,&xr->atlas.handle,&xr->atlas.images)))
        return false;
    xr->console.hit.panel = -1;
    fprintf(stderr,"[openxr] console atlas %dx%d, layer limit %u\n",
            CON_STRIDE,CON_H,props.graphicsProperties.maxLayerCount);
    return true;
}

static XrPosef console_pose(const mercs_xr_game *xr, int i)
{
    const con_mount m = con_mounts[i];
    XrQuaternionf yaw = {0,sinf(m.yaw*.5f),0,cosf(m.yaw*.5f)};
    XrQuaternionf pitch = {-sinf(m.tilt*.5f),0,0,cosf(m.tilt*.5f)};
    XrVector3f p = rotate(xr->anchor.orientation,(XrVector3f){m.p.x,m.p.y,m.p.z});
    XrVector3f a = xr->anchor.position;
    return (XrPosef){mul(xr->anchor.orientation,mul(yaw,pitch)),{a.x+p.x,a.y+p.y,a.z+p.z}};
}

static int console_layers(mercs_xr_game *xr, XrCompositionLayerQuad *faces,
                          const XrCompositionLayerBaseHeader **layers)
{
    if (!xr->atlas.handle || !con_live.enabled || xr->menu_active || (xr->blank_eyes && !con_live.map)) return 0;
    for (int i=0; i<CON_PANELS; ++i) {
        faces[i]=(XrCompositionLayerQuad){
            .type=XR_TYPE_COMPOSITION_LAYER_QUAD,.space=xr->local,
            .eyeVisibility=XR_EYE_VISIBILITY_BOTH,.pose=console_pose(xr,i),
            .size={CON_WIDTH,CON_HEIGHT},
            .subImage={xr->atlas.handle,{{i*CON_W,0},{CON_W,CON_H}},0}
        };
        layers[i]=(const XrCompositionLayerBaseHeader *)&faces[i];
    }
    if (!con_live.zoom || con_live.map) return CON_PANELS;
    /* A magnified video inset uses the forward optical centre. Both eyes
     * view the same monitor. Leave the world projection and head tracking alone. */
    XrCompositionLayerQuad *scope=&faces[3];
    *scope=faces[CON_RIGHT];
    XrVector3f offset=rotate(scope->pose.orientation,(XrVector3f){0,.044f,.003f});
    scope->pose.position.x+=offset.x;
    scope->pose.position.y+=offset.y;
    scope->pose.position.z+=offset.z;
    scope->size=(XrExtent2Df){.282f,.112f};
    XrFovf f=xr->views[0].fov;
    int w=xr->targets[0].rect.extent.width, h=xr->targets[0].rect.extent.height;
    float sx=w/(tanf(f.angleRight)-tanf(f.angleLeft)), sy=h/(tanf(f.angleUp)-tanf(f.angleDown));
    int dx=(int)(sx*.11f),dy=(int)(sy*.044f);
    int x=(int)(-sx*tanf(f.angleLeft)), y=(int)(sy*tanf(f.angleUp));
    if (dx<1 || dy<1 || x<dx || y<dy || x+dx>w || y+dy>h) return CON_PANELS;
    scope->subImage=(XrSwapchainSubImage){xr->targets[0].handle,{{x-dx,y-dy},{2*dx,2*dy}},0};
    layers[3]=(const XrCompositionLayerBaseHeader *)scope;
    return CON_PANELS+1;
}

/* Only redraw an atlas that changed. No readbacks or per-button GPU work. */
static bool console_prepare(mercs_xr_game *xr)
{
    const con_control *s=&xr->console;
    con_picture pic={.display=con_live,.panel=s->hit.panel,.x=s->hit.x,.y=s->hit.y,
                     .hover=s->hit.key,.down=s->active};
    if (s->active && con_delay(s->active)>0)
        pic.progress=(int)fminf(100,100*s->held/con_delay(s->active));
    if (xr->atlas_valid && memcmp(&pic,&xr->last_picture,sizeof pic)==0) return false;
    uint32_t *pixels=SDL_MapGPUTransferBuffer(xr->gpu,xr->upload,true);
    if (!pixels) return false;
    for (int i=0;i<CON_PANELS;++i) con_draw((con_canvas){pixels+i*CON_W},i,&pic);
    SDL_UnmapGPUTransferBuffer(xr->gpu,xr->upload);
    xr->last_picture=pic;
    return true;
}

static XrPosef menu_pose(const mercs_xr_game *xr)
{
    const XrVector3f l = xr->views[0].pose.position, r = xr->views[1].pose.position;
    const XrVector3f front = rotate(xr->views[0].pose.orientation, (XrVector3f){0,0,-1});
    const float yaw = atan2f(-front.x,-front.z);
    return (XrPosef){
        .orientation = {0,sinf(yaw*.5f),0,cosf(yaw*.5f)},
        .position = {(l.x+r.x)*.5f-2.f*sinf(yaw), (l.y+r.y)*.5f, (l.z+r.z)*.5f-2.f*cosf(yaw)}
    };
}

bool mercs_xr_blank_eyes(mercs_xr_game *xr)
{
    xr->blank_eyes = true;
    return xr->last_eyes_blank;
}

void mercs_xr_menu(mercs_xr_game *xr, bool active)
{
    if (active != xr->menu_active) {
        xr->wrist.anchored = false;
        xr->armed = false;
    }
    if (active && (!xr->menu_active || !xr->menu_anchored)) {
        xr->menu_panel = menu_pose(xr);
        xr->menu_anchored = true;
    }
    xr->menu_active = active;
}

static void menu_pointer(mercs_xr_game *xr, mercs_vr_frame *frame)
{
    if (!xr->menu_active || !xr->focused) return;
    if (frame->input.pressed[VR_RECENTER] || !xr->menu_anchored) {
        xr->menu_panel = menu_pose(xr);
        xr->menu_anchored = true;
    }
    XrSpaceLocation aim = {.type = XR_TYPE_SPACE_LOCATION};
    if (xrLocateSpace(xr->pointer_space, xr->local, xr->state.predictedDisplayTime, &aim) != XR_SUCCESS ||
        (aim.locationFlags & (XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT)) !=
                             (XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT)) return;
    const XrPosef panel = xr->menu_panel;
    const XrQuaternionf inverse = {0,-panel.orientation.y,0,panel.orientation.w};
    const XrVector3f origin = rotate(inverse, (XrVector3f){
        aim.pose.position.x-panel.position.x, aim.pose.position.y-panel.position.y, aim.pose.position.z-panel.position.z
    });
    const XrVector3f ray = rotate(inverse, rotate(aim.pose.orientation, (XrVector3f){0,0,-1}));
    if (ray.z >= -1e-4f || origin.z <= 0) return;
    const float t = -origin.z/ray.z;
    frame->input.panel_x = .5f + (origin.x+t*ray.x)/1.9f;
    frame->input.panel_y = .5f - (origin.y+t*ray.y)/1.425f;
    frame->input.pointing = frame->input.panel_x >= 0 && frame->input.panel_x <= 1 &&
                            frame->input.panel_y >= 0 && frame->input.panel_y <= 1;
}

static void locate_eyes(mercs_xr_game *xr, mercs_vr_frame *frame)
{
    const XrVector3f left = xr->views[0].pose.position, right = xr->views[1].pose.position;
    const XrVector3f center = {(left.x + right.x)*.5f, (left.y + right.y)*.5f, (left.z + right.z)*.5f};
    if (!xr->anchored || xr->input.pressed[VR_RECENTER]) {
        const XrVector3f forward = rotate(xr->views[0].pose.orientation, (XrVector3f){0, 0, -1});
        const float half_yaw = .5f * atan2f(-forward.x, -forward.z);
        xr->anchor = (XrPosef){{0, sinf(half_yaw), 0, cosf(half_yaw)}, center};
        xr->anchored = true;
    }
    const XrQuaternionf q = xr->anchor.orientation;
    const XrQuaternionf inverse = {-q.x, -q.y, -q.z, q.w};
    XrVector3f lean = {center.x-xr->anchor.position.x, center.y-xr->anchor.position.y, center.z-xr->anchor.position.z};
    const float length = sqrtf(lean.x*lean.x + lean.y*lean.y + lean.z*lean.z);
    if (length > .35f) { lean.x *= .35f/length; lean.y *= .35f/length; lean.z *= .35f/length; }
    for (int i = 0; i < MERCS_XR_EYES; ++i) {
        const XrView *view = &xr->views[i];
        const XrVector3f pos = view->pose.position;
        const XrVector3f eye = rotate(inverse, (XrVector3f){
            lean.x+pos.x-center.x, lean.y+pos.y-center.y, lean.z+pos.z-center.z
        });
        const XrQuaternionf facing = mul(inverse, view->pose.orientation);
        frame->eyes[i] = (mercs_vr_eye){
            .quat = {facing.x, facing.y, facing.z, facing.w}, .pos = {eye.x, eye.y, eye.z},
            .tangents = {tanf(view->fov.angleLeft), tanf(view->fov.angleRight),
                         tanf(view->fov.angleDown), tanf(view->fov.angleUp)},
            .width = xr->targets[i].rect.extent.width, .height = xr->targets[i].rect.extent.height
        };
    }
}

static bool end_frame(mercs_xr_game *xr, uint32_t count, const XrCompositionLayerBaseHeader *const *layers)
{
    const XrFrameEndInfo end = {
        .type = XR_TYPE_FRAME_END_INFO, .displayTime = xr->state.predictedDisplayTime,
        .environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE, .layerCount = count, .layers = layers
    };
    xr->pending = false;
    return checked(xrEndFrame(xr->session, &end), "xrEndFrame");
}

bool mercs_xr_profiling(const mercs_xr_game *xr)
{
    return xr && xr->profile;
}

void mercs_xr_encoded(mercs_xr_game *xr, uint64_t start, uint64_t elapsed, unsigned commands, size_t uploaded)
{
    perf_trace *trace = xr->profile;
    trace->encode_at = start;
    trace->encode = elapsed;
    const XrTime age = xr->state.predictedDisplayTime - xr->start_time;
    if (age >= 3000000000 && age <= 11000000000) {
        trace->commands += commands;
        trace->upload_bytes += uploaded;
    }
}

int mercs_xr_begin(mercs_xr_game *xr, mercs_vr_frame *frame)
{
    if (xr->pending && !end_frame(xr, 0, NULL)) return -2;
    if (!events(xr)) return -2;
    if (xr->exiting) return -1;
    if (!xr->running) {
        if (xr->smoke && SDL_GetTicks() > xr->ready_deadline) return -2;
        SDL_Delay(10);
        return 0;
    }
    xr->blank_eyes = false;
    xr->state = (XrFrameState){.type = XR_TYPE_FRAME_STATE};
    perf_trace *trace = xr->profile;
    if (trace) trace->cpu_at = thread_time_ns();
    const Uint64 wait_at = trace ? SDL_GetTicksNS() : 0;
    if (!checked(xrWaitFrame(xr->session, NULL, &xr->state), "xrWaitFrame")) return -2;
    const XrResult begun = xrBeginFrame(xr->session, NULL);
    if (begun != XR_FRAME_DISCARDED && !checked(begun, "xrBeginFrame")) return -2;
    xr->pending = true;
    const XrTime now = xr->state.predictedDisplayTime;
    if (xr->period / 1000 != xr->state.predictedDisplayPeriod / 1000) {
        xr->period = xr->state.predictedDisplayPeriod;
        fprintf(stderr, "[openxr] predicted display period %.3f ms\n", (double)xr->period * 1e-6);
    }
    xr->render_begin = SDL_GetTicksNS();
    if (trace) {
        trace->wait = xr->render_begin - wait_at;
        trace->encode_at = xr->render_begin;
        trace->encode = 0;
        const XrDuration period = xr->state.predictedDisplayPeriod;
        if (period > 0 && (!trace->nominal_period || period < trace->nominal_period))
            trace->nominal_period = period;
    }
    if (!xr->start_time) xr->start_time = now;
    const double elapsed = (double)(now - xr->start_time) * 1e-9;
    if (xr->smoke && elapsed > 12.0) return -1;
    if (begun == XR_FRAME_DISCARDED || (!xr->state.shouldRender && !xr->smoke)) {
        xr->last_time = 0;
        return end_frame(xr, 0, NULL) ? 0 : -2;
    }
    const XrViewLocateInfo locate = {
        .type = XR_TYPE_VIEW_LOCATE_INFO, .viewConfigurationType = stereo, .displayTime = now, .space = xr->local
    };
    XrViewState state = {.type = XR_TYPE_VIEW_STATE};
    uint32_t count;
    for (int i = 0; i < MERCS_XR_EYES; ++i) xr->views[i] = (XrView){.type = XR_TYPE_VIEW};
    if (!checked(xrLocateViews(xr->session, &locate, &state, MERCS_XR_EYES, &count, xr->views), "xrLocateViews")) return -2;
    if (count != MERCS_XR_EYES || ((state.viewStateFlags & valid_poses) != valid_poses && !xr->smoke)) {
        xr->wrist.anchored = false;
        xr->last_time = 0;
        return end_frame(xr, 0, NULL) ? 0 : -2;
    }
    if (xr->smoke) {
        /* Deterministic display poses are available only for the one-shot unattended run. */
        const float yaw = elapsed >= 8 ? 3.14159265f : elapsed >= 4 ? 1.57079633f : 0.f;
        const XrQuaternionf orientation = {0, sinf(.5f*yaw), 0, cosf(.5f*yaw)};
        for (int i = 0; i < MERCS_XR_EYES; ++i) {
            xr->views[i].pose = (XrPosef){orientation, rotate(orientation, (XrVector3f){i == 0 ? -.032f : .032f, 0, 0})};
        }
    }

    mercs_vr_input input = poll_input(xr);
    const bool view_pressed = input.pressed[VR_RECENTER];
    input.pressed[VR_RECENTER] = false;
    if (view_pressed) {
        xr->view_down = now;
        xr->view_recentered = false;
    }
    if (xr->view_down && input.held[VR_RECENTER] && !xr->view_recentered && now - xr->view_down >= 1000000000) {
        input.pressed[VR_RECENTER] = true;
        xr->view_recentered = true;
    }
    if (xr->view_down && !input.held[VR_RECENTER]) {
        if (!xr->view_recentered) input.pressed[VR_BACK] = true;
        xr->view_down = 0;
    }
    if (xr->focused && !xr->smoke && !xr->focused_anchor) {
        if (!xr->focused_since) xr->focused_since = now;
        if (now - xr->focused_since >= 400000000) {
            xr->anchored = false;
            xr->focused_anchor = true;
        }
    }
    if (xr->smoke && elapsed > 8.5 && elapsed < 11.5) {
        input.move_y = .65f;
        input.move_x = .25f;
        input.held[VR_FIRE] = elapsed >= 9.0 && elapsed < 10.0;
    }
    xr->input = input;
    const bool playing = xr->focused || xr->smoke;
    const float dt = xr->last_time && now > xr->last_time ? (float)((double)(now - xr->last_time) * 1e-9) : 0.f;
    xr->last_time = playing ? now : 0;
    *frame = (mercs_vr_frame){
        .input = input, .elapsed = (float)elapsed, .dt = playing ? fminf(dt, 1.f/15.f) : 0.f, .focused = playing,
        .smoke = xr->smoke, .frame = xr->submitted
    };
    locate_eyes(xr, frame);
    if (!xr->menu_active && xr->armed && !xr->smoke && !input.pressed[VR_RECENTER] &&
        !input.pressed[VR_MENU] && !input.pressed[VR_CENTER] && pilot.mode != PILOT_CLASSIC &&
        input.held[VR_PRECISION] == (pilot.mode == PILOT_HYBRID)) {
        XrSpaceLocation aim = {.type = XR_TYPE_SPACE_LOCATION};
        const XrSpaceLocationFlags flags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT |
                                           XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
        bool tracked = xrLocateSpace(xr->pointer_space, xr->local, xr->state.predictedDisplayTime,
                                     &aim) == XR_SUCCESS && (aim.locationFlags & flags) == flags;
        XrVector3f v = rotate(aim.pose.orientation, (XrVector3f){0, 0, -1});
        const float deg = 57.2957795f;
        pilot_motion(&xr->wrist, pilot, input.held[VR_PRECISION], tracked,
                     atan2f(v.x, -v.z) * deg, atan2f(v.y, hypotf(v.x, v.z)) * deg,
                     dt, &frame->input.motion_x, &frame->input.motion_y);
    } else {
        xr->wrist.anchored = false;
    }
    console_input(xr, frame);
    menu_pointer(xr, frame);
    return 1;
}

bool mercs_xr_direct_targets(mercs_xr_game *xr, SDL_GPUTexture *eyes[MERCS_XR_EYES])
{
    if (!xr || !xr->direct_format || !xr->pending || (xr->blank_eyes && xr->last_eyes_blank)) return false;
    const XrSwapchainImageAcquireInfo acquire = {.type = XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    const XrSwapchainImageWaitInfo wait = {.type = XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, .timeout = XR_INFINITE_DURATION};
    for (int i = 0; i < MERCS_XR_EYES; ++i) {
        const surface *target = &xr->targets[i];
        uint32_t index;
        if (!checked(xrAcquireSwapchainImage(target->handle, &acquire, &index), "direct eye acquire") ||
            !checked(xrWaitSwapchainImage(target->handle, &wait), "direct eye wait")) {
            xr->direct_failed = true;
            return false;
        }
        eyes[i] = target->images[index];
        ++xr->direct_count;
    }
    return true;
}

bool mercs_xr_submit(mercs_xr_game *xr, SDL_GPUCommandBuffer *commands, SDL_GPUTexture *const surfaces[MERCS_XR_SURFACES])
{
    if (!xr->pending) {
        SDL_CancelGPUCommandBuffer(commands);
        return false;
    }
    XrCompositionLayerProjectionView eyes[MERCS_XR_EYES] = {0};
    const XrCompositionLayerProjection projection = {
        .type = XR_TYPE_COMPOSITION_LAYER_PROJECTION, .space = xr->local,
        .viewCount = MERCS_XR_EYES, .views = eyes
    };
    const XrVector3f panel = rotate(xr->anchor.orientation, (XrVector3f){0, 0, -1.5f});
    XrCompositionLayerQuad hud = {
        .type = XR_TYPE_COMPOSITION_LAYER_QUAD, .space = xr->local,
        .layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
        .eyeVisibility = XR_EYE_VISIBILITY_BOTH,
        .subImage = {xr->targets[MERCS_XR_HUD].handle, xr->targets[MERCS_XR_HUD].rect, 0},
        .pose = {xr->anchor.orientation, {xr->anchor.position.x + panel.x, xr->anchor.position.y + panel.y, xr->anchor.position.z + panel.z}},
        .size = {1.18f, .885f}
    };
    if (xr->menu_active && xr->menu_anchored) {
        hud.pose = xr->menu_panel;
        hud.size = (XrExtent2Df){1.9f,1.425f};
    }
    XrCompositionLayerQuad faces[4];
    const XrCompositionLayerBaseHeader *layers[6] = {
        (const XrCompositionLayerBaseHeader *)&projection, (const XrCompositionLayerBaseHeader *)&hud
    };
    perf_trace *trace = xr->profile;
    int extra = console_layers(xr,faces,layers+2);
    const bool redraw = extra && console_prepare(xr);
    if (!redraw && !xr->atlas_valid) extra = 0;
    const Uint64 acquire_at = trace ? SDL_GetTicksNS() : 0;
    Uint64 submit_at = 0;
    const XrSwapchainImageAcquireInfo acquire = {.type = XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    const XrSwapchainImageWaitInfo wait = {.type = XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, .timeout = XR_INFINITE_DURATION};
    const XrSwapchainImageReleaseInfo release = {.type = XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    for (int i = 0; i < MERCS_XR_EYES; ++i) {
        const surface *target = &xr->targets[i];
        eyes[i] = (XrCompositionLayerProjectionView){
            .type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW, .pose = xr->views[i].pose, .fov = xr->views[i].fov,
            .subImage = {target->handle, target->rect, 0}
        };
    }
    /* OpenXR samples the most recently released image. Keep the two black
     * images in their swapchains while the menu quad continues to update. */
    const bool reuse = xr->blank_eyes && xr->last_eyes_blank;
    const int first = reuse || xr->direct_count == MERCS_XR_EYES ? MERCS_XR_HUD : 0;
    uint32_t indices[MERCS_XR_SURFACES];
    int available = first;
    bool ok = !xr->direct_failed;
    for (int i = first; ok && i < MERCS_XR_SURFACES; ++i) {
        const surface *target = &xr->targets[i];
        if (!surfaces[i] ||
            !checked(xrAcquireSwapchainImage(target->handle, &acquire, &indices[i]), "xrAcquireSwapchainImage") ||
            !checked(xrWaitSwapchainImage(target->handle, &wait), "xrWaitSwapchainImage")) {
            ok = false;
            break;
        }
        ++available;
    }
    uint32_t atlas_index = 0;
    bool acquired = false;
    if (ok && redraw) {
        acquired = checked(xrAcquireSwapchainImage(xr->atlas.handle,&acquire,&atlas_index),"console acquire");
        ok = acquired && checked(xrWaitSwapchainImage(xr->atlas.handle,&wait),"console wait");
    }
    if (ok) {
        SDL_GPUCopyPass *pass = SDL_BeginGPUCopyPass(commands);
        if (acquired) {
            const SDL_GPUTextureTransferInfo src = {.transfer_buffer=xr->upload,
                .pixels_per_row=CON_STRIDE,.rows_per_layer=CON_H};
            const SDL_GPUTextureRegion dst = {.texture=xr->atlas.images[atlas_index],
                .w=CON_STRIDE,.h=CON_H,.d=1};
            SDL_UploadToGPUTexture(pass,&src,&dst,false);
        }
        for (int i = first; i < MERCS_XR_SURFACES; ++i) {
            const surface *target = &xr->targets[i];
            const SDL_GPUTextureLocation src = {.texture = surfaces[i]};
            const SDL_GPUTextureLocation dst = {.texture = target->images[indices[i]]};
            /* A raw RGBA8 copy preserves the encoded colour in the sRGB view. */
            SDL_CopyGPUTextureToTexture(pass, &src, &dst, (Uint32)target->rect.extent.width,
                                       (Uint32)target->rect.extent.height, 1, false);
        }
        SDL_EndGPUCopyPass(pass);
        /* Submit rendering and copies on the Vulkan queue owned by this XR session.
         * The runtime synchronizes its reads after this submission, per XR_KHR_vulkan_enable2.
         * All queue submissions and release/end calls stay on this thread. */
        if (trace) submit_at = SDL_GetTicksNS();
        ok = SDL_SubmitGPUCommandBuffer(commands);
        if (!ok) fprintf(stderr, "[openxr] submit eye copies: %s\n", SDL_GetError());
    } else SDL_CancelGPUCommandBuffer(commands);
    const Uint64 release_at = trace ? SDL_GetTicksNS() : 0;
    for (int i = 0; i < xr->direct_count; ++i)
        if (!checked(xrReleaseSwapchainImage(xr->targets[i].handle, &release), "direct eye release")) ok = false;
    xr->direct_count = 0;
    for (int i = first; i < available; ++i)
        if (!checked(xrReleaseSwapchainImage(xr->targets[i].handle, &release), "xrReleaseSwapchainImage")) ok = false;
    if (acquired) {
        if (!checked(xrReleaseSwapchainImage(xr->atlas.handle,&release),"console release")) ok = false;
        xr->atlas_valid = ok;
    }
    if (!end_frame(xr, ok ? 2 + extra : 0, ok ? layers : NULL) || !ok) return false;
    ++xr->submitted;
    xr->last_eyes_blank = xr->blank_eyes;
    if (reuse) ++xr->reused_blank_eyes;
    if (trace) {
        const XrTime now = xr->state.predictedDisplayTime, age = now - xr->start_time;
        if (age >= 3000000000 && age <= 11000000000 && trace->count < PERF_SAMPLES) {
            const unsigned i = trace->count++;
            if (!i) trace->first = now;
            trace->last = now;
            trace->samples[PERF_WAIT][i] = trace->wait;
            trace->samples[PERF_RECORD][i] = trace->encode_at - xr->render_begin;
            trace->samples[PERF_ENCODE][i] = trace->encode;
            trace->samples[PERF_IMAGES][i] = submit_at - acquire_at;
            trace->samples[PERF_SUBMIT][i] = release_at - submit_at;
            trace->samples[PERF_RELEASE][i] = SDL_GetTicksNS() - release_at;
            const Uint64 cpu = thread_time_ns();
            trace->samples[PERF_THREAD][i] = cpu > trace->cpu_at ? cpu - trace->cpu_at : 0;
        }
    }
    if (xr->smoke) {
        const XrTime age = xr->state.predictedDisplayTime - xr->start_time;
        /* Exclude admission and readback frames from the work-time distribution. */
        const bool capture_frame = !getenv("MERCS_VR_PERF_ONLY") &&
                                   (age / 1000000000 == 6 || age / 1000000000 == 10);
        if (age > 2500000000 && !capture_frame) {
            const Uint64 work = SDL_GetTicksNS() - xr->render_begin;
            const unsigned bucket = (unsigned)SDL_min(work / 250000, PERF_BUCKETS - 1);
            ++xr->render_histogram[bucket];
            ++xr->perf_count;
            if (xr->period > 0 && work > (Uint64)xr->period) ++xr->late_frames;
        }
    }
    if (xr->submitted == 1 || (xr->smoke && xr->submitted % 120 == 0))
        fprintf(stderr, "[openxr] stereo projections submitted %u\n", xr->submitted);
    return true;
}

void mercs_xr_stop(mercs_xr_game *xr)
{
    if (!xr) return;
    if (xr->pending) end_frame(xr, 0, NULL);
    if (xr->gpu) SDL_WaitForGPUIdle(xr->gpu);
    print_profile(xr->profile);
    if (xr->smoke && xr->reused_blank_eyes)
        fprintf(stderr, "[vr-perf] reused black eye images on %u frames\n", xr->reused_blank_eyes);
    if (xr->perf_count) {
        unsigned coverage = 0;
        for (unsigned i = 0; i < PERF_BUCKETS; ++i) {
            coverage += xr->render_histogram[i];
            if (coverage * 100 >= xr->perf_count * 95) {
                fprintf(stderr, "[vr-perf] submit work p95 %.2f ms, %u/%u above the display period\n",
                        (double)(i + 1) * .25, xr->late_frames, xr->perf_count);
                break;
            }
        }
    }
    if (xr->submitted)
        fprintf(stderr, "[openxr] session complete: %u stereo frames, %.2f s of display time\n",
                xr->submitted, (double)(xr->state.predictedDisplayTime - xr->start_time) * 1e-9);
    destroy_surfaces(xr);
    if (xr->pointer_space) xrDestroySpace(xr->pointer_space);
    if (xr->local) xrDestroySpace(xr->local);
    if (xr->session) xrDestroySession(xr->session);
    if (xr->actions) xrDestroyActionSet(xr->actions);
}

void mercs_xr_free(mercs_xr_game *xr)
{
    if (!xr) return;
    /* Successful creation hands ownership of the instance to the application. */
    if (xr->gpu && xr->instance) xrDestroyInstance(xr->instance);
    free(xr->profile);
    free(xr);
}
