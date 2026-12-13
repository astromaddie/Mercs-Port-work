#include "xr_menus.h"

#include "lance.h"
#include "mercsshell_data.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum { LIST_X = 42, LIST_W = 556, ROW_TOP = 100, ROW_H = 41, ROWS = 8 };
static const float background[4] = {.025f,.045f,.059f,1}, ink[4] = {.85f,.94f,.87f,1},
                   muted[4] = {.53f,.69f,.66f,1}, accent[4] = {.55f,1,.76f,1},
                   selected[4] = {.09f,.24f,.21f,1}, hover[4] = {.06f,.14f,.14f,1};
static const char *const pause_rows[] = {"Resume Mission", "Restart Mission", "End Mission / Mission Select", "Game Options", "Pilot Controls"};
static const char *const result_rows[] = {"Replay Mission", "Mission Select"};

static int first_row(const mercs_vr_menu *m)
{
    int first = m->scene - ROWS / 2, last = m->catalog.count - ROWS;
    return first < 0 || last < 0 ? 0 : first > last ? last : first;
}

static const char *mission_title(const mercs_vr_menu *m, int i)
{
    return m->titles && m->titles[i][0] ? m->titles[i] : m->catalog.missions[i].scene;
}

static void mission_codename(const char *text, char title[96])
{
    for (const char *line = text; *line;) {
        line += strspn(line, " \t");
        const char *label = !strncasecmp(line, "Codename:", 9) ? line + 9 :
                            !strncasecmp(line, "Code Name:", 10) ? line + 10 : NULL;
        if (label) {
            label += strspn(label, " \t");
            size_t n = strcspn(label, "\n\r\t");
            if (n > 95) n = 95;
            while (n && label[n - 1] == ' ') --n;
            if (n) { memcpy(title, label, n); title[n] = 0; }
            return;
        }
        line += strcspn(line, "\n");
        if (*line) ++line;
    }
}

int mercs_vr_menu_init(mercs_vr_menu *m, prj_archive *archive, const char *current, bool show)
{
    if (mercs_vr_catalog_load(archive, &m->catalog)) return -1;
    m->titles = calloc((size_t)m->catalog.count, sizeof *m->titles);
    m->briefing = malloc(MERCS_SHELL_TEXT);
    for (int i = 0; i < m->catalog.count; ++i) {
        const char *scene = m->catalog.missions[i].scene;
        if (m->briefing && m->titles && !mercs_shell_briefing(archive, scene, m->briefing, MERCS_SHELL_TEXT))
            mission_codename(m->briefing, m->titles[i]);
        if (current && !strcasecmp(scene, current)) m->scene = i;
    }
    m->page = show ? MERCS_VR_MISSIONS : MERCS_VR_FLIGHT;
    m->can_resume = !show;
    return 0;
}

void mercs_vr_menu_destroy(mercs_vr_menu *m)
{
    free(m->catalog.missions);
    free(m->titles);
    free(m->briefing);
}

void mercs_vr_menu_pause(mercs_vr_menu *m)
{
    m->page = MERCS_VR_PAUSE;
    m->row = 0;
}

void mercs_vr_menu_result(mercs_vr_menu *m, const char *outcome)
{
    m->can_resume = false;
    m->page = MERCS_VR_RESULT;
    m->row = 0;
    snprintf(m->outcome, sizeof m->outcome, "%s", outcome);
}

const mercs_vr_mission *mercs_vr_menu_find(const mercs_vr_menu *m, const char *scene)
{
    for (int i = 0; i < m->catalog.count; ++i)
        if (!strcasecmp(scene, m->catalog.missions[i].scene)) return &m->catalog.missions[i];
    return NULL;
}

int mercs_vr_prepare_mission(prj_archive *archive, const mercs_vr_mission *mission)
{
    if (!mission) return -1;
    if (!mission->needs_roster) return prj_set_generated(archive, NULL, 0);
    lance_mercs_slot player = {.active = 1, .skeleton = "stalker", .loadout = "stk00std",
                               .name = "Stalker", .pilot = "Pilot"};
    unsigned char bytes[LANCE_MERCS_STAR_MAX_BYTES];
    size_t size;
    if (lance_mercs_star_bytes(archive, &player, 1, 0, 0, bytes, sizeof bytes, &size)) return -1;
    prj_record record = {.tag = "BWD", .name = "USERSTAR", .data = bytes, .size = size};
    return prj_set_generated(archive, &record, 1);
}

static int pointed_row(const mercs_vr_input *in)
{
    float x = in->panel_x * 640.0f, y = in->panel_y * 480.0f;
    if (!in->pointing || x < LIST_X || x >= LIST_X + LIST_W || y < ROW_TOP) return -1;
    const int row = (int)((y - ROW_TOP) / ROW_H);
    return row < ROWS && y < (float)(ROW_TOP + (row + 1) * ROW_H - 4) ? row : -1;
}

static void briefing(mercs_vr_menu *m, prj_archive *archive)
{
    if (!m->briefing) m->briefing = malloc(MERCS_SHELL_TEXT);
    if (m->briefing) {
        m->briefing[0] = 0;
        mercs_shell_briefing(archive, m->catalog.missions[m->scene].scene, m->briefing, MERCS_SHELL_TEXT);
    }
    m->scroll = m->max_scroll = 0;
    m->page = MERCS_VR_BRIEFING;
}

mercs_vr_menu_action mercs_vr_menu_input(mercs_vr_menu *m, prj_archive *archive, const mercs_vr_input *in,
                                        const char *active, const char **launch)
{
    const bool back = in->pressed[VR_BACK] || in->pressed[VR_MENU];
    const bool click = in->pointing && in->pressed[VR_FIRE];
    const bool confirm = in->pressed[VR_JUMP];
    const int move = (int)in->pressed[VR_DOWN] - (int)in->pressed[VR_UP];
    const int hit = pointed_row(in);
    *launch = NULL;
    switch (m->page) {
    case MERCS_VR_PILOT: {
        if (back) {
            m->page = MERCS_VR_PAUSE;
            m->row = 4;
            return MERCS_VR_WAIT;
        }
        int delta = (int)in->pressed[VR_DOWN] - (int)in->pressed[VR_UP];
        m->row = (m->row + 6 + delta) % 6;
        bool pick = click && hit >= 0 && hit < 6;
        if (pick) m->row = hit;
        int step = (int)in->pressed[VR_NAV] - (int)in->pressed[VR_PREV_TARGET];
        if (confirm || pick || (step && m->row != 5)) {
            pilot_change(&pilot, m->row, step ? step : 1);
            pilot_save();
        }
        return MERCS_VR_WAIT;
    }
    case MERCS_VR_MISSIONS: {
        if (back && m->can_resume) { mercs_vr_menu_pause(m); break; }
        const int row = first_row(m) + hit;
        int step = move + ROWS * ((int)in->pressed[VR_NAV] - (int)in->pressed[VR_PREV_TARGET]);
        m->scene = SDL_clamp(m->scene + step, 0, m->catalog.count - 1);
        if (click && hit >= 0 && row < m->catalog.count) {
            m->scene = row;
            briefing(m, archive);
        } else if (confirm) briefing(m, archive);
        break;
    }
    case MERCS_VR_BRIEFING:
        if (back) { m->page = MERCS_VR_MISSIONS; break; }
        m->scroll = SDL_clamp(m->scroll + move, 0, m->max_scroll);
        if (confirm || (click && in->panel_x >= .625f && in->panel_y >= .80f && in->panel_y < .90f)) {
            *launch = m->catalog.missions[m->scene].scene;
            return MERCS_VR_LAUNCH;
        }
        break;
    case MERCS_VR_PAUSE:
    case MERCS_VR_RESULT: {
        bool pause = m->page == MERCS_VR_PAUSE;
        const int n = pause ? 5 : 2;
        m->row = (m->row + n + move) % n;
        if (back && pause) return MERCS_VR_RESUME;
        if (back && !pause) { m->page = MERCS_VR_MISSIONS; break; }
        if (click && hit >= 0 && hit < n) m->row = hit;
        else if (!confirm) break;
        if (pause && m->row == 0) return MERCS_VR_RESUME;
        if (pause && m->row == 3) return MERCS_VR_OPTIONS;
        if (pause && m->row == 4) { m->page = MERCS_VR_PILOT; m->row = 0; return MERCS_VR_WAIT; }
        if (m->row == (pause ? 1 : 0)) {
            *launch = active;
            return MERCS_VR_LAUNCH;
        }
        m->page = MERCS_VR_MISSIONS;
        break;
    }
    case MERCS_VR_FLIGHT:
        break;
    }
    return MERCS_VR_WAIT;
}

static void draw_row(hud *h, int row, const char *label, bool active, bool pointed)
{
    const float y = (float)(ROW_TOP + row * ROW_H);
    if (active || pointed) hud_rect(h, LIST_X, y, LIST_W, ROW_H - 4, active ? selected : hover);
    if (active) hud_rect(h, LIST_X, y, 3, ROW_H - 4, accent);
    char text[112];
    snprintf(text, sizeof text, "%s", label);
    size_t n = strlen(text);
    while (n && hud_text_width(h, text) > LIST_W - 34) text[--n] = 0;
    hud_text(h, LIST_X + 16, y + 10, text, active ? accent : ink);
}

/* Wrap at words, with a forced advance for an overlong word. */
static int draw_briefing(hud *h, const char *text, int first)
{
    int n = 0;
    const int visible = 13;
    if (!text || !*text) {
        hud_text(h, LIST_X, ROW_TOP, "Briefing Unavailable", muted);
        return 0;
    }
    while (*text) {
        char line[160];
        size_t used = 0, word = 0;
        while (text[used] && text[used] != '\n' && used < sizeof line - 1) {
            line[used] = text[used];
            if (line[used] == ' ') word = used;
            line[++used] = 0;
            if (hud_text_width(h, line) > LIST_W) {
                used = word ? word : used > 1 ? used - 1 : 1;
                break;
            }
        }
        line[used] = 0;
        if (n >= first && n < first + visible)
            hud_text(h, LIST_X, 98.0f + (float)(n - first) * 20.0f, line, ink);
        ++n;
        text += used;
        while (*text == ' ') ++text;
        if (*text == '\n') ++text;
    }
    return n > visible ? n - visible : 0;
}

void mercs_vr_menu_draw(mercs_vr_menu *m, hud *h, const mercs_vr_input *in, const char *loading)
{
    const int hit = pointed_row(in);
    hud_text_scale(h, 1.45f);
    hud_rect(h, 0, 0, 640, 480, background);
    hud_rect(h, LIST_X, 74, LIST_W, 1, muted);
    if (loading) {
        hud_text(h, LIST_X, 28, "Loading Mission", accent);
        hud_text(h, LIST_X, 100, loading, ink);
        return;
    }
    switch (m->page) {
    case MERCS_VR_PILOT: {
        hud_text(h, LIST_X, 25, "Pilot Controls", accent);
        for (int i = 0; i < 6; ++i) {
            char label[64];
            pilot_label(label, sizeof label, i, pilot);
            draw_row(h, i, label, i == m->row, hit == i);
        }
        const char *hint = pilot.mode == PILOT_MOTION ? "Hold Right Grip to Reposition Your Hand" :
                           pilot.mode == PILOT_HYBRID ? "Hold Right Grip for Motion Aim" : "Stick Aiming";
        hud_text(h, LIST_X, 376, hint, muted);
        if (pilot.persistent) hud_text(h, LIST_X, 400, "Left Grip Stops the Throttle", muted);
        hud_text(h, LIST_X, 439, "D-Pad: Adjust    A: Change    B: Back", muted);
        break;
    }
    case MERCS_VR_MISSIONS: {
        hud_text(h, LIST_X, 28, "Mission Select", accent);
        const int first = first_row(m);
        for (int i = first; i < first + ROWS && i < m->catalog.count; ++i) {
            const char *code = m->catalog.missions[i].scene, *title = mission_title(m, i);
            char label[125];
            if (strcmp(code, title)) snprintf(label, sizeof label, "%s  /  %s", code, title);
            else snprintf(label, sizeof label, "%s", code);
            draw_row(h, i - first, label, i == m->scene, hit == i - first);
        }
        char count[24];
        snprintf(count, sizeof count, "%d / %d", m->scene + 1, m->catalog.count);
        hud_text(h, LIST_X, 445, "D-Pad: Browse    A: Briefing", muted);
        hud_text(h, LIST_X + LIST_W - hud_text_width(h, count), 445, count, muted);
        break;
    }
    case MERCS_VR_BRIEFING:
        hud_text(h, LIST_X, 26, "Mission Briefing", accent);
        hud_text(h, LIST_X, 52, mission_title(m, m->scene), muted);
        m->max_scroll = draw_briefing(h, m->briefing, m->scroll);
        hud_rect(h, 400, 384, 198, 46, selected);
        hud_text(h, 417, 397, "Launch Mission", accent);
        hud_text(h, LIST_X, 445, "D-Pad: Scroll    A: Launch    B: Back", muted);
        break;
    case MERCS_VR_PAUSE:
    case MERCS_VR_RESULT: {
        const bool pause = m->page == MERCS_VR_PAUSE;
        hud_text(h, LIST_X, 28, pause ? "Mission Paused" : m->outcome, accent);
        for (int i = 0; i < (pause ? 5 : 2); ++i)
            draw_row(h, i, pause ? pause_rows[i] : result_rows[i], i == m->row, hit == i);
        if (pause) hud_text(h, LIST_X, 445, "A: Select    B: Resume", muted);
        break;
    }
    case MERCS_VR_FLIGHT:
        break;
    }
    if (in->pointing)
        hud_circle(h, in->panel_x * 640.0f, in->panel_y * 480.0f, 4.0f, 2.0f, accent);
}
