#ifndef MERCS_XR_MENUS_H
#define MERCS_XR_MENUS_H

#include <SDL3/SDL.h>

#include "hud.h"
#include "xr_game.h"

typedef struct {
    char scene[16];
    bool needs_roster;
} mercs_vr_mission;

typedef struct {
    mercs_vr_mission *missions;
    int count;
} mercs_vr_catalog;

typedef enum {
    MERCS_VR_FLIGHT, MERCS_VR_MISSIONS, MERCS_VR_BRIEFING, MERCS_VR_PAUSE, MERCS_VR_RESULT, MERCS_VR_PILOT
} mercs_vr_menu_page;

typedef enum {
    MERCS_VR_WAIT, MERCS_VR_RESUME, MERCS_VR_OPTIONS, MERCS_VR_LAUNCH
} mercs_vr_menu_action;

typedef struct {
    mercs_vr_catalog catalog;
    char (*titles)[96];
    char *briefing;
    char outcome[96];
    mercs_vr_menu_page page;
    int scene, row, scroll, max_scroll;
    bool can_resume;
} mercs_vr_menu;

int mercs_vr_catalog_load(prj_archive *archive, mercs_vr_catalog *catalog);
int mercs_vr_menu_init(mercs_vr_menu *menu, prj_archive *archive, const char *current, bool show);
void mercs_vr_menu_destroy(mercs_vr_menu *menu);
void mercs_vr_menu_pause(mercs_vr_menu *menu);
void mercs_vr_menu_result(mercs_vr_menu *menu, const char *outcome);
const mercs_vr_mission *mercs_vr_menu_find(const mercs_vr_menu *menu, const char *scene);
int mercs_vr_prepare_mission(prj_archive *archive, const mercs_vr_mission *mission);
mercs_vr_menu_action mercs_vr_menu_input(mercs_vr_menu *menu, prj_archive *archive, const mercs_vr_input *input,
                                        const char *active, const char **launch);
void mercs_vr_menu_draw(mercs_vr_menu *menu, hud *canvas, const mercs_vr_input *input, const char *loading);

#endif
