/* msim.c - see msim.h. */
#include "msim.h"
static unsigned rnd_ms(unsigned *x);
#include "fx.h"
#include "wtable.h"
#include "datapath.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <limits.h>

#include "bwd.h"
#include "bwdplace.h"
#include "mercsvoice_data.h"
#include "mercsmotionaudio.h"

static float g_block_n[3] = {0, 1, 0};   /* see refuse() */
static const char *g_block_what;   /* TEST ONLY (MW2_BLOCK_TRACE): what refused the last step */
#define MSIM_CONTACT_HOLD 10   /* 1/30 s moves without a touch before contact mode ends (sliding round a mech: TNJ1 at most 3 between touches) */
static int g_block_id = -1;        /* what refused the last msim_can_step_hr move: the world part (a terrain piece too), -1 none */
static int g_hit_kind;             /* the last refusal: 1 the segment hit (g_hit_t along it), 2 a type 6 sphere (g_push) */
static float g_hit_t, g_push[3], g_hit_at[4];   /* the hit's length along the extended segment; the pushed centre; the object's sphere */
static float g_hit_ext;            /* the extension of the last tested move (R walking; msim_can_move) */
static int g_impact_part = -1;     /* the object of the last msim_world_impact (its first hit) and its centre */
static float g_impact_at[4];
/* DOS 0x2af00–0x2af44 reads standoff distance, group fire, heat percent
 * times 65 / 100, and the lead-aim flag from the GPS6 row. */
static const struct { unsigned short standoff_cm; unsigned char heat_limit, lead, group; } dos_ai_fire_profile[] = {
    {0, 48, 0, 0}, {20000, 48, 0, 0}, {20000, 65, 0, 1},
    {15000, 48, 0, 1}, {15000, 48, 0, 1}, {25000, 48, 0, 0},
    {15000, 52, 1, 0}, {25000, 48, 0, 0}, {30000, 48, 1, 0}
};
static const float fallback_player_combat_height = 950.0f;

static int dos_aircraft(int unit_class)
{
    return msim_dos_int && (unit_class == 2 || unit_class == 8);
}

static int32_t msim_ticks_at(int64_t elapsed_ms)
{
    return (int32_t)(elapsed_ms * 182 / 1000);
}

static unsigned mission_roll(void *ctx, unsigned bound)
{
    msim *s = ctx;
    if (s->dos_rng.seeded) return ai_dos_rng_roll(&s->dos_rng, bound);
    return bound ? rnd_ms(&s->rng) % bound : 0;
}

static int dos_particle_random(void *ctx, int bound)
{
    return (int)mission_roll(ctx, (unsigned)bound);
}

static int32_t mission_fall_roll(void *ctx)
{
    msim *s = ctx;
    return ai_dos_rng_gaussian(&s->dos_rng);
}

static unsigned startup_delay(msim *s)
{
    /* DOS 0x32bbd uses six full seconds. The retail Windows controller
     * uses 1086 ticks (0x1001ab97). Both roll a further 0..363 ticks. */
    return (msim_dos_int ? 1092u : 1086u) + mission_roll(s, 364);
}

static int32_t dos_tick_deadline_ms(int32_t now, unsigned delay)
{
    /* The first native millisecond that reaches the given DOS tick. */
    int64_t first_tick = (int64_t)msim_ticks_at(now) + delay;
    return (int32_t)((first_tick * 1000 + 181) / 182);
}

static float startup_online_at(const msim *s, unsigned delay)
{
    if (!msim_dos_int) return (float)s->now + (float)delay * 1000.0f / 182.0f;
    return (float)dos_tick_deadline_ms(s->now, delay + 1);  /* strict at DOS 0x32c7f */
}

static unsigned start_player_powerup(msim *s)
{
    unsigned delay = startup_delay(s);
    s->player_online_at = startup_online_at(s, delay);
    /* DOS 0x32c59 plays the local startup effect. Its 0x517e8 rate
     * draw follows the delay draw even with the original sound disabled. */
    if (s->dos_rng.seeded) s->player_startup_sound_variant = mission_roll(s, 10);
    return delay;
}

static const msim_nav *find_nav(const msim *s, const char *name)
{
    int i;
    for (i = 0; i < s->nav_count; i++) if (strcasecmp(s->navs[i].name, name) == 0) return &s->navs[i];
    return NULL;
}

static world_actor *group_leader(msim *s, int table)
{
    /* the first living member leads (the original leader, or its successor once it is destroyed) */
    int i;
    for (i = 0; i < s->actor_count; i++)
        if (s->actors[i].table == table && s->actors[i].leader && !(s->armed && s->armed[i] && s->units[i].destroyed)) return &s->actors[i];
    for (i = 0; i < s->actor_count; i++)
        if (s->actors[i].table == table && !(s->armed && s->armed[i] && s->units[i].destroyed)) return &s->actors[i];
    return NULL;
}

/* ---- lancemate orders (engine 0x10014390 / 0x10014290 / 0x10031810) ---- */
const char *const MSIM_STATUS_TEXT[14] = {"None ", "Idle ", "Avoiding ", "Targeting ", "Engaging ", "Disengaging ",
    "In Formation ", "Reconning ", "Defending ", "En Route ", "Disengaging ", "Silent ", "Shutdown ", "Destroyed "};
const char *const MSIM_FORMATION_TEXT[7] = {"Echelon Left", "Echelon Right", "Line Abreast", "Line Astern", "V Form",
    "Wedge", "No Formation"};
/* Mercs DOS 0xb5700 / retail Windows 0x100a5080. Most order acknowledgements
 * use a hired pilot's own bank instead; only the dispatcher's default cases
 * concatenate these generic point/message records. */
static const mercs_voice_line ORDER_MSG[11] = {
    {0, "cannot do this"}, {2, "attacking your target"}, {168, "joining formation"},
    {289, "patrolling your target"}, {97, "running awayyyyyy"}, {29, "reports target destroyed"},
    {30, "destroyed"}, {49, "critical hit"}, {4, "ejecting"}, {6, "reports system shutdown"},
    {37, "reports task complete. Rejoining formation"}};
static const char *const POINT_TEXT[3] = {"All points", "Point 2", "Point 3"};
static const int POINT_VOICE[3] = {1, 287, 288};   /* DOS 0xb56dc / Windows 0x100a5058 */

/* DOS 0x52cb8 / Windows 0x10007f49. Point0 addresses the two lancemates in
 * order; phrase0 alternates their two check-in lines. Missing pilot slots are
 * silent, rather than being assigned an arbitrary voice. */
void msim_pilot_message(msim *s, int point, int phrase)
{
    const mercs_voice_line *lines[2];
    char text[256];
    int p, first, last, n = 0, voice;
    if (!s || point < 0 || (point >= 3 && point != 4) || phrase < 0 || phrase >= 8) return;
    first = point ? point : 1; last = point ? point : 2;
    for (p = first; p <= last; p++) {
        int identity = s->pilot_voice[p], row = phrase;
        if (identity < 0 || identity >= 33) continue;
        if (phrase == 0) { row = s->pilot_alternate[p] != 0; s->pilot_alternate[p] ^= 1; }
        lines[n++] = &MERCS_PILOT_VOICE[identity][row];
    }
    if (!n) return;
    if (n == 2) snprintf(text, sizeof text, "%s %s", lines[0]->text, lines[1]->text);
    else snprintf(text, sizeof text, "%s", lines[0]->text);
    voice = lines[0]->voice | (n == 2 ? lines[1]->voice << 16 : 0);
    if (s->on_message) s->on_message(s->message_user, text, voice);
    if (s->log) s->log(s->log_user, text);
}

/* The GPS loader assigns the group-local slot in encounter order, reserving
 * slot4 for the first class2/8 vehicle in the player's group (0x1006ec1e).
 * Unit initialization forwards GPS attribute7 to the pilot selector only for
 * that group (0x10026bbf..0x10026bf7); the setter accepts slots1..5 except4. */
static void pilot_voices_load(msim *s, prj_archive *a, const bwd_mission *m, int player_table)
{
    int r, c, slots[16] = {0}, support = 0;
    for (r = 0; r < m->record_count; r++) for (c = 0; c < m->records[r].chunk_count; c++) {
        bwd_gps g;
        prj_record sr;
        int table, slot, cls = -1;
        if (bwd_gps_decode(&m->records[r].chunks[c], &g) != 0) continue;
        table = g.table >= 0 && g.table < 16 ? g.table : 0;
        if (table != player_table) continue;
        if (prj_read_named(a, "BWD", g.skeleton, &sr) == PRJ_OK) {
            int n = bwd_chunks(sr.data, sr.size, NULL, 0), k;
            bwd_chunk *chunks = n > 0 ? calloc((size_t)n, sizeof *chunks) : NULL;
            if (chunks) {
                bwd_chunks(sr.data, sr.size, chunks, n);
                for (k = 0; k < n; k++) if (!strcmp(chunks[k].tag, "GP") && chunks[k].size >= 4)
                    cls = (int16_t)(chunks[k].data[2] | chunks[k].data[3] << 8);
                free(chunks);
            }
            prj_record_free(&sr);
        }
        if (cls < 0) continue;   /* no successfully loaded original unit */
        if ((cls == 2 || cls == 8) && !support) { slot = 4; support = 1; }
        else slot = slots[table]++;
        if (slot > 0 && slot < 6 && slot != 4 && (uint16_t)g.attributes[7] < 33)
            s->pilot_voice[slot] = (uint16_t)g.attributes[7];
    }
}

static uint32_t stats_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}

/* DOS GT allocation0x6210e precedes render-object lookup and does not filter
 * by hit points, objective class or visibility. The startup0x62d78 therefore
 * counts all authored GT entries, including ones outside the collision list.
 * Walk includes at their authored positions; AFFL is local to each record. */
static int stats_initial_things(const bwd_mission *m, int record, int *active,
                               const uint8_t team_all[64], unsigned *count,
                               mercs_car_record *car)
{
    int k, affl = -1;
    const bwd_record *r;
    if (record < 0 || record >= m->record_count || active[record]) return -1;
    active[record] = 1;
    r = &m->records[record];
    for (k = 0; k < r->chunk_count; k++) {
        const bwd_chunk *ch = &r->chunks[k];
        if (!strcmp(ch->tag, "AFFL") && ch->size >= 4)
            affl = (int32_t)stats_u32(ch->data);
        else if (!strcmp(ch->tag, "GT") && ch->size >= 68) {
            if (*count >= 254) return -1; /* original thing allocator bound */
            mercs_car_count_initial(car, 1, affl < 0 || affl >= 64 ? 2 : team_all[affl]);
            (*count)++;
        } else if (!strcmp(ch->tag, "INCL")) {
            uint16_t id;
            char name[11];
            int child;
            if (bwd_incl(ch, &id, name)) return -1;
            (void)id;
            for (child = 0; child < m->record_count; child++)
                if (!strcasecmp(m->records[child].name, name)) break;
            if (child < m->record_count &&
                stats_initial_things(m, child, active, team_all, count, car)) return -1;
        }
    }
    active[record] = 0;
    return 0;
}

static int stats_initial_load(msim *s, prj_archive *a, const bwd_mission *m)
{
    mercs_car_record car;
    uint8_t team_all[64] = {0}, star_all[64] = {0};
    unsigned things = 0;
    int r, c, i, *active;
    prj_record sr;
    /* STAR has two intentional indices (DOS0x609c8 / Win0x1003265b):
     * each table's ordinal selects its actor alliance, while the first word
     * maps a GT's AFFL to an alliance. Preserve both; neither is UI friendliness. */
    for (r = 0; r < m->record_count; r++) for (c = 0; c < m->records[r].chunk_count; c++) {
        const bwd_chunk *ch = &m->records[r].chunks[c];
        if (!strcmp(ch->tag, "STAR")) {
            size_t q;
            for (q = 0; q + 24 <= ch->size; q += 24) {
                uint32_t affiliation = stats_u32(ch->data + q);
                uint8_t alliance = (uint8_t)stats_u32(ch->data + q + 4);
                if (q / 24 < 64) star_all[q / 24] = alliance;
                if (affiliation < 64) team_all[affiliation] = alliance;
            }
        }
    }
    s->player_alliance = s->player_table >= 0 && s->player_table < 64 ?
                         star_all[s->player_table] : 2;
    s->player_unit_class = 1;
    if (prj_read_named(a, "BWD", s->player_skel, &sr) == PRJ_OK) {
        int n = bwd_chunks(sr.data, sr.size, NULL, 0);
        bwd_chunk *ch = n > 0 ? calloc((size_t)n, sizeof *ch) : NULL;
        if (ch) {
            bwd_chunks(sr.data, sr.size, ch, n);
            for (i = 0; i < n; i++) if (!strcmp(ch[i].tag, "GP") && ch[i].size >= 4)
                s->player_unit_class = (int16_t)(ch[i].data[2] | ch[i].data[3] << 8);
            free(ch);
        }
        prj_record_free(&sr);
    }
    s->player_unit.unit_class = s->player_unit_class;
    memcpy(car.bytes, s->career, sizeof car.bytes);
    mercs_car_count_initial(&car, 0, (uint8_t)s->player_alliance);
    for (i = 0; i < s->actor_count; i++)
        mercs_car_count_initial(&car, 0, (uint8_t)s->actors[i].alliance);
    active = calloc((size_t)(m->record_count ? m->record_count : 1), sizeof *active);
    if (!active) return -1;
    i = m->record_count ? stats_initial_things(m, 0, active, team_all, &things, &car) : 0;
    free(active);
    if (i) return -1;
    memcpy(s->career, car.bytes, sizeof s->career);
    return 0;
}

/* Mercs GPS group slots: player0, ordinary mates1/2, first class2/8 aircraft4.
 * The support slot does not advance the ordinary slot counter. */
static int star_point(const msim *s, int actor)
{
    int i, n = 1, support = 0;
    for (i = 0; i < s->actor_count; i++) {
        int point;
        if (!s->actors[i].friendly || s->actors[i].table != s->player_table) continue;
        if (!support && (s->actors[i].unit_class == 2 || s->actors[i].unit_class == 8)) { point = 4; support = 1; }
        else point = n++;
        if (i == actor) return point;
    }
    return 0;
}
static int star_member(const msim *s, int point)
{
    int i;
    if (point <= 0) return -1;
    for (i = 0; i < s->actor_count; i++)
        if (star_point(s, i) == point) return i;
    return -1;
}
static void msim_order_message(msim *s, int point, int msg)
{
    char line[96];
    static const int pilot_phrase[11] = {-1, 2, 4, 3, 5, 6, 7, -1, -1, 1, -2};
    if (point < 0 || msg < 0 || msg > 10 || pilot_phrase[msg] == -2) return;
    /* Mercs dispatcher DOS0x52e40 / Windows0x10008156: message10 is silent. */
    if (pilot_phrase[msg] >= 0) { msim_pilot_message(s, point, pilot_phrase[msg]); return; }
    if (point >= 0 && point < 3) snprintf(line, sizeof line, "%s %s", POINT_TEXT[point], ORDER_MSG[msg].text);
    else snprintf(line, sizeof line, "%s", ORDER_MSG[msg].text);
    if (s->on_message) s->on_message(s->message_user, line, point >= 0 && point < 3 ? POINT_VOICE[point] | ORDER_MSG[msg].voice << 16 : ORDER_MSG[msg].voice);
    if (s->log) s->log(s->log_user, line);
}

int msim_point_actor(const msim *s, int point)
{
    int i = star_member(s, point);
    return i >= 0 && !(s->armed[i] && s->units[i].destroyed) && !(s->minds && s->minds[i].state == AI_DEAD) ? i : -1;
}

int msim_resolve_point(const msim *s, int point)
{
    int first = msim_point_actor(s, 1) >= 0, second = msim_point_actor(s, 2) >= 0;
    if (point == 0) return first ? (second ? 0 : 1) : second ? 2 : -1;
    return (point == 1 && first) || (point == 2 && second) ? point : -1;
}
int msim_select_point(msim *s, int point)
{
    point = msim_resolve_point(s, point);
    if (point >= 0) msim_pilot_message(s, point, 0);
    return point;
}

int msim_point_status(const msim *s, int point)
{
    int i = star_member(s, point);
    if (i < 0) return 0;
    if (s->armed[i] && s->units[i].destroyed) return 13;
    return s->minds ? s->minds[i].state + 1 : 0;
}

static void guard_drop(ai_mind *m);
static void guard_enter(const msim *s, ai_mind *m, int code);
static void ai_wake(msim *s, int i);
static unsigned rnd_ms(unsigned *x);
static int node_target_list(const msim *s, const mtbl_node *n, int *code, int max);
static int command_code(int target)
{
    if (MSIM_IS_THING(target)) return 0x40000 | MSIM_THING_OF(target);
    if (MSIM_IS_NAV(target)) return 0x10000 | MSIM_NAV_OF(target);
    return target >= 0 ? 0x20000 | (target + 1) : 0;
}
static int command_target_destroyed(const msim *s, int target)
{
    if (target >= 0) return target >= s->actor_count || (s->armed[target] && s->units[target].destroyed);
    if (MSIM_IS_THING(target)) {
        int b = MSIM_THING_OF(target);
        return b >= s->bld_count || s->bld[b].hp <= 0 || (s->bld[b].flags & 4);
    }
    return 0;
}
/* DOS0x1e348: group navref is the first kind0x20 node's first resolved target,
 * or the first node's target when there is no such return node. It is unrelated
 * to the player's currently selected cockpit nav. */
static int command_return_target(const msim *s, int table)
{
    const mtbl_table *t;
    int i, node = 0, code[40], n;
    if (table < 0 || table >= s->logic.table_count) return -1;
    t = &s->logic.tables[table];
    if (!t->node_count) return -1;
    for (i = 0; i < t->node_count; i++) if (t->nodes[i].kind == 0x20) { node = i; break; }
    n = node_target_list(s, &t->nodes[node], code, 40);
    if (!n) return -1;
    if ((code[0] >> 16) == 1) return MSIM_TGT_NAV(code[0] & 0xffff);
    if ((code[0] >> 16) == 4) return MSIM_TGT_THING(code[0] & 0xffff);
    return (code[0] >> 16) == 2 ? (code[0] & 0xffff) - 1 : -1;
}
int msim_command(msim *s, int point, int order, int target)
{
    int a, selected = -1, msg = -1, allowed = 1, code = 0;
    static const int MENU_INDEX[12] = {7, 7, 2, 1, 7, 3, 7, 4, 5, 7, 7, 6};   /* 0x10264468 values per order */
    if (!s->cmd || !s->cmd_target || !s->minds || point < 0 || point >= 8) return 0;
    if (point && (selected = msim_point_actor(s, point)) < 0) return 0;
    switch (order) {
    case MSIM_CMD_ATTACK: msg = 1; break;
    case MSIM_CMD_JOIN: msg = 2; break;
    case MSIM_CMD_DEFEND: msg = 3; break;
    case MSIM_CMD_DISENGAGE: msg = 4; break;
    case MSIM_CMD_SHUTDOWN: msg = 9; break;
    case MSIM_CMD_ENGAGE: break;
    default: return 0;
    }
    /* The original keyboard wrappers update the menu before validating the
     * selected target. Aircraft orders leave the ordinary command record alone. */
    if (point != 4) s->last_cmd[point] = MENU_INDEX[order];
    if (order == MSIM_CMD_ATTACK || order == MSIM_CMD_DEFEND) {
        if (target >= 0) {
            if (target >= s->actor_count || (point && target == selected)) return 0;
        } else if (MSIM_IS_THING(target)) {
            if (MSIM_THING_OF(target) >= s->bld_count) return 0;
        } else if (MSIM_IS_NAV(target)) {
            if (order == MSIM_CMD_ATTACK || MSIM_NAV_OF(target) >= s->nav_count) return 0;
        } else return 0;
        code = command_code(target);
    } else if (order == MSIM_CMD_JOIN) code = 0x20000; /* resolved 0x2201: player leader */
    else if (order == MSIM_CMD_DISENGAGE) { target = command_return_target(s, s->player_table); code = command_code(target); }
    for (a = 0; a < s->actor_count; a++) {
        ai_mind *m;
        int slot = star_point(s, a);
        if (!slot || (point && a != selected)) continue;
        if (code == (0x20000 | (a + 1))) continue; /* selected recipient itself */
        /* DOS0x2d23c keeps this eligibility flag across iterator calls. Once
         * support is excluded, later group members are excluded too. */
        if (slot == 4 && (point == 0 || (order != MSIM_CMD_ATTACK && order != MSIM_CMD_JOIN))) allowed = 0;
        if (!allowed || (s->armed[a] && s->units[a].destroyed)) continue;
        m = &s->minds[a];
        if (m->state == AI_DEAD || (s->ai_ok && !ai_allows(&s->ai, m, order))) continue;
        if (order == MSIM_CMD_ENGAGE) {                                /* toggles engage; the command flags clear */
            if (s->engage) s->engage[a] = !s->engage[a];
            s->cmd[a] = 0; s->cmd_target[a] = -1;
            m->lock_bits &= ~3;
            continue;
        }
        s->cmd[a] = order;
        s->cmd_target[a] = order == MSIM_CMD_ATTACK || order == MSIM_CMD_DEFEND || order == MSIM_CMD_DISENGAGE ? target : -1;
        if (order == MSIM_CMD_JOIN && s->engage) s->engage[a] = 0;
        if (m->state == AI_FOLLOW || m->state == AI_PATROL) guard_drop(m);   /* exit 0x10013680 (5 / 7) -> 0x10013e90 */
        if (order == MSIM_CMD_DEFEND) m->counter = 0;
        else { m->prev_state = m->state; m->saved_tgt = m->tgt; m->saved_node_tgt = m->node_tgt; m->counter = 1; }
        m->node_tgt = code; m->to_navref = 0;
        m->tgt = order == MSIM_CMD_ATTACK && target >= 0 ? target : -2;
        m->state = order; m->target = order == MSIM_CMD_ATTACK;
        m->lock_bits = order == MSIM_CMD_ATTACK ? 1 : order == MSIM_CMD_JOIN || order == MSIM_CMD_SHUTDOWN ? 3 : 2;
        if (order == MSIM_CMD_ATTACK)    /* DOS0x2c604 */
            ai_set_fire_delay(m, msim_dos_int, msim_ticks_at(s->now), mission_roll(s, 10) * 18u);
        if (s->defend_leg) s->defend_leg[a] = 0;
        if (order == MSIM_CMD_DEFEND) guard_enter(s, m, code);
        if (order == MSIM_CMD_SHUTDOWN) { if (s->powered_down) s->powered_down[a] = 1; }
        else ai_wake(s, a);
    }
    /* Engage at Will sends no message: 0x10014390 leaves the message index at -1 for it (0x10031870's
     * engaged / disengaged lines belong to the systems: MASC, autopilot, chain fire ...) */
    if (order != MSIM_CMD_ENGAGE) msim_order_message(s, point, msg);
    return 1;
}

int msim_set_formation(msim *s, int formation)
{
    static const char *const FTBL[6] = {"echelonl", "echelonr", "lineabreast", "lineastern", "vform", "wedge"};
    static const char *const SAID[6] = {"echelon left", "echelon right", "line abreast", "line astern", "vee form", "wedge"};
    char line[64];
    int p, a;
    if (formation < 0 || formation > 5 || !s->arch) return -1;
    for (a = 0; a < s->actor_count; a++) {
        float x, z;
        p = star_point(s, a);
        if (!p || p == 4) continue;
        if (world3d_formation(s->arch, FTBL[formation], p, &x, &z) == 0) { s->actors[a].form_x = x; s->actors[a].form_z = z; }
    }
    s->star_formation = formation;
    s->last_cmd[0] = 0;
    snprintf(line, sizeof line, "Formation change to %s", SAID[formation]);   /* 0x10031850, table 0x1024ed40 */
    {   /* Mercs table DOS0xb5784 / Windows0x100a5108: prefix then formation name. */
        static const int NV[6] = {74, 76, 77, 78, 81, 82};
        if (s->on_message) s->on_message(s->message_user, line, 3 | NV[formation] << 16);
    }
    if (s->log) s->log(s->log_user, line);
    return 0;
}

/* position of a named target: nav point, a group (by its spawn record), or the player */
static int target_pos(msim *s, const char *name, float *x, float *z, float *radius)
{
    const msim_nav *n = find_nav(s, name);
    int i;
    *radius = 20000.0f;
    /* objects and groups: 200 m (engine 0x10009b80 compares squared distance with 4e8) */
    if (strcasecmp(name, "UserStar") == 0) { *x = s->player[0]; *z = s->player[2]; *radius = 20000.0f; return 0; }
    if (n) { *x = n->x; *z = n->z; *radius = n->radius; return 0; }
    for (i = 0; i < s->actor_count; i++)
        if (s->actors[i].leader && strcasecmp(s->actors[i].group, name) == 0) {
            *x = (float)s->actors[i].mech.origin[0]; *z = (float)s->actors[i].mech.origin[2]; *radius = 20000.0f;
            return 0;
        }
    return -1;
}

/* turrets (class 3) and doors (class 7) have their own controller and locomotion (0x10021a50 / 0x100219e0, 0x10021f20 /
 * 0x10021e60): they never walk, turn their body or fall - a turret stays where it was placed, turning only its twist */
static int fixed_unit(const world_actor *ac) { return ac->unit_class == 3 || ac->unit_class == 7; }
static unsigned class_widen(unsigned c) { if (c & 0x730) c |= 0x730; if (c & 3) c |= 3; return c; }   /* 0x1003ddf0 */
/* A node's targets and their test (engine 0x1003ff60 attach, 0x1000a1d0 / 0x10009a50 / 0x10009ab0 / 0x10009b80), see
 * mtbl_world.targets. Attached: units of the record (GPS class +0x18; the player for UserStar, its USERSTAR GPS), nav
 * points of the record (NAVP class +0x1a) and things of the record (GT class +0x12), each when its class widened by
 * 0x1003ddf0 shares a bit with the node kind - at most 40 (0x28). Per target:
 *   destroyed (kinds 1 / 2 / 4): a unit's flags & 0xe, a thing's flags & 0xe, a nav point never
 *   visited (8 / 0x20): a unit inspected by the side, a nav point reached by the player (flag 0x20, set by the reach
 *     test below), a thing inspected
 *   within (0x100 / 0x2000), from the table's unit (table 0: the player; else the group's leader): a nav point within
 *     its radius (3D; radius < 1 -> 200 m), a unit or a thing within 200 m (3D, squared distance <= 4e8, _DAT_1024710c) */
/* Mercs DOS0x1cb40 / Win0x1004db2b reads current actor body XYZ,
 * not feet. Scenery uses the object centre, with a scene-origin fallback
 * when its object is absent (DOS object getter / Win0x1000dde1). */
static int thing_position(const msim *s, int b, float p[3]);
static int tgt_within(msim *s, int table, int type, int idx)
{
    float ux, uy, uz, tx, ty, tz, r = 20000.0f;
    if (table == s->player_table) { ux = s->player[0]; uy = s->player_unit.y + s->player_centre_h; uz = s->player[2]; }
    else {
        world_actor *l = group_leader(s, table);
        if (!l) return 0;
        int a = (int)(l - s->actors);
        ux = (float)l->mech.origin[0]; uy = s->units[a].y + (s->centre_h ? s->centre_h[a] : 550.0f); uz = (float)l->mech.origin[2];
    }
    if (type == 1) {
        msim_nav *n = &s->navs[idx];
        tx = n->x; ty = n->y; tz = n->z; r = n->radius >= 1.0f ? n->radius : 20000.0f;
    } else if (type == 2) {
        /* Original target flags 2 / 4 reject; bit8 alone does not.
         * The native death sequence represents bit2 as destroyed without
         * intact_out; an intact ejected body retains its range position. */
        if (idx < 0) {
            if ((s->player_unit_flags & 6) || (s->player_unit.destroyed && !s->player_unit.intact_out)) return 0;
            tx = s->player[0]; ty = s->player_unit.y + s->player_centre_h; tz = s->player[2];
        } else {
            if ((s->actors[idx].unit_flags & 6) ||
                (s->armed && s->armed[idx] && s->units[idx].destroyed && !s->units[idx].intact_out)) return 0;
            tx = (float)s->actors[idx].mech.origin[0];
            ty = s->units[idx].y + (s->centre_h ? s->centre_h[idx] : 550.0f);
            tz = (float)s->actors[idx].mech.origin[2];
        }
    } else {
        float p[3];
        /* Arrival does not apply the targeting helper's alive/shown gates. */
        if (!thing_position(s, idx, p)) return 0;
        tx = p[0]; ty = p[1]; tz = p[2];
    }
    if ((ux - tx) * (ux - tx) + (uy - ty) * (uy - ty) + (uz - tz) * (uz - tz) > r * r) return 0;
    if (type == 1 && table == s->player_table && s->navs[idx].shown) s->navs[idx].visited = 1; /* 0x10009b80: player's side visited (0x20;
                                                     * the player's unit, a nav with NAVP +16 set - DOS 0x16190 the same) */
    return 1;
}
static int tgt_test(msim *s, int table, uint32_t kind, int type, int idx)
{
    if (kind & (MTBL_K_DESTROY1 | MTBL_K_DESTROY2 | MTBL_K_PROTECT)) {
        if (type == 1) return 0;
        if (type == 2) {
            if (idx < 0) return (s->player_unit_flags & 14) || s->player_unit.destroyed;
            return (s->actors[idx].unit_flags & 14) || (s->armed[idx] && s->units[idx].destroyed);
        }
        return (s->bld[idx].flags & 14) || s->bld[idx].hp <= 0;
    }
    if (kind & (MTBL_K_SCAN | MTBL_K_ALLMAIN)) {
        if (type == 1) return s->navs[idx].visited;
        if (type == 2) return idx >= 0 && s->inspected && s->inspected[idx];
        return s->bld[idx].inspected;
    }
    return tgt_within(s, table, type, idx);
}
static int cb_targets(void *u, int table, int node, uint32_t kind, const char *t, int *n_ok)
{
    msim *s = u;
    int i, n = 0, ok = 0;
    (void)node;
    *n_ok = 0;
    if (!t) return 0;
    if (strcasecmp(t, "UserStar") == 0 && (class_widen(s->player_class) & kind)) { n++; ok += tgt_test(s, table, kind, 2, -1); }
    for (i = 0; i < s->actor_count && n < 40; i++)
        if (strcasecmp(s->actors[i].group, t) == 0 && (class_widen(s->actors[i].obj_class) & kind)) { n++; ok += tgt_test(s, table, kind, 2, i); }
    for (i = 0; i < s->nav_count && n < 40; i++)
        if (strcasecmp(s->navs[i].name, t) == 0 && (class_widen(s->navs[i].cls) & kind)) { n++; ok += tgt_test(s, table, kind, 1, i); }
    for (i = 0; s->world && i < s->bld_count && n < 40; i++)
        if (strcasecmp(s->world->parts[s->bld[i].intact].rec, t) == 0 && (class_widen((unsigned)s->bld[i].type) & kind)) { n++; ok += tgt_test(s, table, kind, 4, i); }
    *n_ok = ok;
    return n;
}

/* the nodes' radio messages (the training instructor, the campaign's star-mates and command): the start message when a
 * node becomes active, the finish message when it succeeds - SNDS records by name, on the voice channel */
/* the node radio lines are its SUCCESS and FAILURE messages (the "S" and "F" names): S when the node succeeds, F
 * when it fails - nothing when a node is merely armed. So the start node's line (yell00bS, the opener) plays as the
 * mission starts, a training step's instruction (trn1_02S) once the previous step completes, a LEAVE warning
 * (genetr2S) when the player strays, and an objective's report when it is actually achieved */
static void cb_started(void *u, int t, int i) { (void)u; (void)t; (void)i; }
static void cb_finished(void *u, int t, int i, int ok)
{
    msim *s = u;
    char line[160];
    const mtbl_node *n = &s->logic.tables[t].nodes[i];
    const char *say = ok ? n->sound_start : n->sound_finish;
    /* engine 0x10009d60: only the player's star, once per node index (announce flags 0x10208040). (Its
     * "%s successful" / "%s failed" text goes to 0x100086d0, which appends it to a log file - not the screen.)
     * Nothing is queued once the end sequence has flushed the radio (0x10031640 sets DAT_1024f6c4) */
    if (t == s->player_table && !s->logic.announced[i] && !s->logic.silent && !(s->end_flush_at && s->now >= s->end_flush_at)) {
        if (say[0] && strcmp(say, "NULL") != 0 && s->on_radio) { if (getenv("MERCS_RADIO_TRACE")) fprintf(stderr, "radio node %d at %d ms\n", i, (int)s->now); s->on_radio(s->shot_user, say); }   /* TEST ONLY trace */
        s->logic.announced[i] = 1;
    }
    if (!s->log) return;
    snprintf(line, sizeof line, "%6.1fs table %d node %d %s %s%s%s%s", (double)s->now / 1000.0, t, i, mtbl_kind_name(n->kind),
             ok ? "ok" : "FAILED", n->target[0] ? " target " : "", n->target, n->text[0] ? "" : "");
    s->log(s->log_user, line);
    if (n->text[0]) {
        snprintf(line, sizeof line, "        objective \"%s\" %s", n->text, ok ? "complete" : "failed");
        s->log(s->log_user, line);
    }
}

int msim_init(msim *s, prj_archive *a, const char *scene, world_actor *actors, int count)
{
    int player_table;
    bwd_mission m;
    prj_record rec;
    int i, k;
    const char *pl_rec;
    mercs_weather weather = {0};
    const char *ai_seed = getenv("MERCS_AI_SEED");   /* TEST ONLY */
    memset(s, 0, sizeof *s);
    {
        mercs_car_record fresh;
        mercs_car_init_dos(&fresh);
        memcpy(s->career, fresh.bytes, sizeof s->career);
    }
    /* Original selector slots at DOS0xb56b4 / Windows0x100a5030. Slots1..3
     * start absent; support slots4/5 retain the original bank32 defaults. */
    for (i = 0; i < 4; i++) s->pilot_voice[i] = -1;
    s->pilot_voice[4] = s->pilot_voice[5] = 32;
    snprintf(s->scene, sizeof s->scene, "%s", scene);
    s->actors = actors;
    s->actor_count = count;
    s->rng = 12345u;
    if (msim_dos_int) ai_dos_rng_seed(&s->dos_rng, ai_seed ? (uint32_t)strtoul(ai_seed, NULL, 0) : s->rng);
    {   /* the planet (PLNT chunk) before any unit is built */
        bwd_mission bm;
        combat_planet pl = {1.0f, 0, 100000.0f, 0};
        s->fx_light_ok = 1;
        int r, c;
        if (bwd_mission_load(a, scene, &bm) == 0) {
            for (r = 0; r < bm.record_count; r++)
                for (c = 0; c < bm.records[r].chunk_count; c++) {
                    const bwd_chunk *ch = &bm.records[r].chunks[c];
                    if (!strcmp(ch->tag, "CLIM") && ch->size >= 6)
                        s->sound_range_m = (int16_t)(ch->data[4] | ch->data[5] << 8);
                    if (msim_dos_int && s->dos_particle_far <= 0 && !strcmp(ch->tag, "VIEW") && ch->size >= 8)
                        s->dos_particle_far = (int32_t)(ch->data[4] | ch->data[5] << 8 | ch->data[6] << 16 | (uint32_t)ch->data[7] << 24);
                    if (msim_dos_int && !strcmp(ch->tag, "WTHR"))
                        mercs_weather_load(&weather, ch->data, ch->size);
                    /* DOS BTHG handler at 0x6222f binds each projectile
                     * object to the next slot. Retail uses MW2_SHT1. */
                    if (msim_dos_int && !strcmp(ch->tag, "BTHG") && ch->size >= 4 && s->dos_shot_kind_count < 255)
                        s->dos_shot_kinds[s->dos_shot_kind_count++] = (int16_t)(ch->data[2] | ch->data[3] << 8);
                    if (strcmp(ch->tag, "PLNT") != 0 || ch->size < 56) continue;
                    pl.gravity_g = (float)(int32_t)(ch->data[0] | (ch->data[1] << 8) | (ch->data[2] << 16) | ((uint32_t)ch->data[3] << 24)) / 65536.0f;
                    pl.temperature = (int32_t)(ch->data[28] | (ch->data[29] << 8) | (ch->data[30] << 16) | ((uint32_t)ch->data[31] << 24));
                    pl.jet_damping = (float)(int32_t)(ch->data[32] | (ch->data[33] << 8) | (ch->data[34] << 16) | ((uint32_t)ch->data[35] << 24));
                    pl.hostile = (ch->data[48] | ch->data[49] | ch->data[50] | ch->data[51]) == 0;
                    s->fx_light_ok = ch->size < 60 || (ch->data[56] | ch->data[57] | ch->data[58] | ch->data[59]) == 0;
                }
            bwd_mission_free(&bm);
        }
        {   /* the mission configuration's overrides (0x1003de10 PLNT handler): DAT_1024ac6c is MW2DIF.CFG read into 0x17
             * zeroed bytes (0x10008ae3 -> 0x100408a0; MW2NET.CFG in a network game): +0xf (16.16) replaces the gravity, +0x13
             * the temperature, when not 0. The shell writes 8 bytes (Combat Variables, FUN_000258e0: fwrite 8 x 1), so a
             * single-player game never has them - only a longer file would */
            unsigned char *dif = NULL;
            size_t dlen = 0;
            dp_add_roots_from_env();
            if (dp_read_file("MW2DIF.CFG", &dif, &dlen) == 0) {
                if (dlen >= 0x17) {
                    int32_t gv = (int32_t)(dif[0xf] | dif[0x10] << 8 | dif[0x11] << 16 | (uint32_t)dif[0x12] << 24);
                    int32_t tv = (int32_t)(dif[0x13] | dif[0x14] << 8 | dif[0x15] << 16 | (uint32_t)dif[0x16] << 24);
                    if (gv) pl.gravity_g = (float)gv / 65536.0f;
                    if (tv) pl.temperature = tv;
                }
                free(dif);
            }
        }
        if (pl.gravity_g <= 0) pl.gravity_g = 1.0f;
        if (getenv("MERCS_DEBUG_PLANET")) fprintf(stderr, "planet %s: %.4f g, temp %d, jet damping %.0f\n", scene, pl.gravity_g, (int)pl.temperature, pl.jet_damping);
        combat_set_planet(&pl);
        s->planet = pl;
        /* top speed falls with the planet's gravity: DOSBox, the Timber Wolf at full throttle reads 75 kph on JACK (1.1 g)
         * and 90 on YELL (0.9 g) - YELL timed by its nav range: 34.6 m per 2.135 s = 58.3 km/h; both fit walk MP x
         * 300 cm/s / g (54 / 1.1 = 49, 54 / 0.9 = 60). Engine 0x100190d0: controller +0x88 /= g x 0.0296 x 33.784; DOS
         * in integers (msim_top_speed) */
        for (i = 0; i < count; i++)
            if (actors[i].speed > 0) actors[i].speed = msim_top_speed((int)lrintf(actors[i].speed / 300.0f), pl.gravity_g);
    }
    s->units = calloc((size_t)(count > 0 ? count : 1), sizeof *s->units);
    /* Until startup completes, throttle, turning, jets and weapons stay disabled. */
    s->online_at = calloc((size_t)(count > 0 ? count : 1), sizeof *s->online_at);
    s->ai_focus = malloc((size_t)(count > 0 ? count : 1) * sizeof *s->ai_focus);
    s->ai_who = malloc((size_t)(count > 0 ? count : 1) * sizeof *s->ai_who);
    for (i = 0; s->ai_focus && s->ai_who && i < count; i++) s->ai_focus[i] = s->ai_who[i] = -2;
    s->powered_down = calloc((size_t)(count > 0 ? count : 1), sizeof *s->powered_down);
    s->sd_at = calloc((size_t)(count > 0 ? count : 1), sizeof *s->sd_at);
    s->seen_node = malloc((size_t)(count > 0 ? count : 1) * sizeof *s->seen_node);
    for (i = 0; s->seen_node && i < count; i++) s->seen_node[i] = -2;
    for (i = 0; s->online_at && i < count; i++)
        s->online_at[i] = msim_dos_int ? INFINITY : startup_online_at(s, startup_delay(s));
    if (msim_dos_int) s->player_online_at = INFINITY;
    else start_player_powerup(s);
    combat_damage_live = getenv("MERCS_NO_STARTUP") != NULL;   /* DAT_1024c570 = 0 at the mission start (0x1002388d) */
    s->armed = calloc((size_t)(count > 0 ? count : 1), sizeof *s->armed);
    if (!s->units || !s->armed) return -1;
    for (i = 0; i < count; i++) {
        char up[16];
        size_t q;
        for (q = 0; actors[i].loadout[q] && q < sizeof up - 1; q++) up[q] = (char)toupper((unsigned char)actors[i].loadout[q]);
        up[q] = '\0';
        s->armed[i] = combat_init(&s->units[i], a, up) == 0;
        if (s->dos_rng.seeded) {
            s->units[i].damage_roll = mission_roll;
            s->units[i].fall_roll = mission_fall_roll;
            s->units[i].damage_rng = s;
        }
        s->units[i].unit_class = actors[i].unit_class;
        s->units[i].dos_turret_reset = msim_dos_int && actors[i].unit_class == 3;
        unsigned behavior = actors[i].ai_gps6;
        s->units[i].hold_fire_above = msim_dos_int && (actors[i].unit_class == 1 || dos_aircraft(actors[i].unit_class)) &&
            behavior < sizeof dos_ai_fire_profile / sizeof dos_ai_fire_profile[0]
            ? dos_ai_fire_profile[behavior].heat_limit : 65.0f;
        /* one position for drawing, collision and simulation (engine object +0x50..+0x58): the unit starts at its spawn
         * point's height (NAVP y) - a turret on a cliff top fires from there, a unit above the ground falls to it */
        s->units[i].y = s->units[i].ground = (float)actors[i].mech.origin[1];
        mech3d_hit_weights(&actors[i].mech, s->units[i].hit_w);
    }
    /* the player's mech: the shell writes it to USERSTAR.BWD (first GPS) before launching */
    snprintf(s->player_skel, sizeof s->player_skel, "TIMBRWLF");
    snprintf(s->player_loadout, sizeof s->player_loadout, "TBR00STD");
    s->player_class = 6;   /* the usual GPS class (destroy / protect) when there is no USERSTAR */
    s->player_unit_flags = 0x400;
    player_table = 0;
    {
        unsigned char *d = NULL;
        size_t len = 0, o = 12;
        static int roots;
        if (!roots) { dp_add_roots_from_env(); roots = 1; }
        int from_tree = 0;
        {   /* the player is the mission tree's GPS with +0x0e == 0 (engine 0x1003f36b sets 0x10259c74 for it, whichever
             * record holds it): the shell's USERSTAR in the campaign / Instant Action (an external part of the tree),
             * the mission's own TNx#USS1 in Cadet Training - the training launch writes no star file (shell
             * FUN_000375a0 skips FUN_0003abb0 -> FUN_0001d540 for screen 14), so a USERSTAR.BWD on disk is stale there */
            bwd_mission pm;
            int r, c, k;
            if (bwd_mission_load(a, scene, &pm) == 0) {
                for (r = 0; r < pm.record_count && !from_tree; r++)
                    for (c = 0; c < pm.records[r].chunk_count && !from_tree; c++) {
                        const bwd_chunk *pc = &pm.records[r].chunks[c];
                        bwd_gps g;
                        if (bwd_gps_decode(pc, &g) != 0 || !g.is_player || !g.skeleton[0] || !g.loadout[0]) continue;
                        if (pc->size >= 26) s->player_class = (unsigned)(pc->data[24] | pc->data[25] << 8);
                        if (pc->size >= 28) s->player_unit_flags = (unsigned)(pc->data[26] | pc->data[27] << 8);
                        player_table = g.table >= 0 && g.table < 0x10 ? g.table : 0;   /* GPS +4 -> unit +8 (0x1003f34b) */
                        snprintf(s->player_skel, sizeof s->player_skel, "%s", g.skeleton);
                        snprintf(s->player_loadout, sizeof s->player_loadout, "%s", g.loadout);
                        for (k = 0; s->player_skel[k]; k++) s->player_skel[k] = (char)toupper((unsigned char)s->player_skel[k]);
                        for (k = 0; s->player_loadout[k]; k++) s->player_loadout[k] = (char)toupper((unsigned char)s->player_loadout[k]);
                        from_tree = 1;
                    }
                bwd_mission_free(&pm);
            }
        }
        if (!from_tree && dp_read_file("USERSTAR.BWD", &d, &len) == 0) {
            while (o + 8 <= len) {
                uint32_t sz = (uint32_t)(d[o + 4] | (d[o + 5] << 8) | (d[o + 6] << 16) | ((uint32_t)d[o + 7] << 24));
                if (sz < 8 || o + sz > len) break;
                if (memcmp(d + o, "GPS", 3) == 0) {
                    bwd_chunk c;
                    bwd_gps g;
                    memset(&c, 0, sizeof c);
                    memcpy(c.tag, "GPS", 4);
                    c.data = d + o + 8;
                    c.size = sz - 8;
                    if (c.size >= 26) s->player_class = (unsigned)(c.data[24] | c.data[25] << 8);   /* GPS +0x18 (0x1003f38b) */
                    if (c.size >= 28) s->player_unit_flags = (unsigned)(c.data[26] | c.data[27] << 8);
                    if (bwd_gps_decode(&c, &g) == 0 && g.skeleton[0] && g.loadout[0]) {
                        int k;
                        player_table = g.table >= 0 && g.table < 0x10 ? g.table : 0;   /* GPS +4 -> unit +8 (0x1003f34b) */
                        snprintf(s->player_skel, sizeof s->player_skel, "%s", g.skeleton);
                        snprintf(s->player_loadout, sizeof s->player_loadout, "%s", g.loadout);
                        for (k = 0; s->player_skel[k]; k++) s->player_skel[k] = (char)toupper((unsigned char)s->player_skel[k]);
                        for (k = 0; s->player_loadout[k]; k++) s->player_loadout[k] = (char)toupper((unsigned char)s->player_loadout[k]);
                    }
                    break;
                }
                o += sz;
            }
            free(d);
        }
    }
    if (getenv("MERCS_DEBUG_LOADOUT")) fprintf(stderr, "player loadout %s\n", s->player_loadout);   /* tests */
    if (combat_init(&s->player_unit, a, s->player_loadout) != 0) {
        if (getenv("MERCS_DEBUG_LOADOUT")) fprintf(stderr, "loadout %s failed: TBR00STD\n", s->player_loadout);
        snprintf(s->player_skel, sizeof s->player_skel, "TIMBRWLF");
        snprintf(s->player_loadout, sizeof s->player_loadout, "TBR00STD");
        combat_init(&s->player_unit, a, s->player_loadout);
    }
    if (s->dos_rng.seeded) {
        s->player_unit.damage_roll = mission_roll;
        s->player_unit.fall_roll = mission_fall_roll;
        s->player_unit.damage_rng = s;
    }
    {   /* Combat Variables: MW2DIF.CFG (the install's, via the datapath roots): +0 unlimited ammo, +1 invulnerability,
         * +3 collision damage, +4 heat tracking, +5 difficulty (defaults: a fresh install's 0 0 1 1 1 1) */
        unsigned char *dif = NULL;
        size_t dlen = 0;
        unsigned char v[8] = {0, 0, 1, 1, 1, 1, 0, 0};
        if (dp_read_file("MW2DIF.CFG", &dif, &dlen) == 0) { memcpy(v, dif, dlen < 8 ? dlen : 8); free(dif); }
        s->player_unit.unlimited_ammo = v[0] != 0;
        s->player_unit.invulnerable = v[1] != 0;
        s->collision_damage = v[3] != 0;
        s->splash = v[2] != 0;   /* SPLASH DAMAGE ("Splash Damage ON / OFF", MW2.EXE 0x46e90 strings), default on */
        for (i = 0; i < count; i++) s->units[i].no_collision_damage = v[3] == 0;   /* a global switch (DAT_1024ac6c + 3): falls too */
        s->player_unit.no_heat = v[4] == 0;
        s->player_unit.no_collision_damage = v[3] == 0;
        combat_set_player_difficulty(&s->player_unit, v[5]);
        s->difficulty = v[5];
        /* the loader's armour factor by difficulty (engine 0x10041410, DOS 0x4c760): the player x 4, the player's side
         * (alliance 0) x 3 / 3 / 4, others x 1 / 3 / 4 - armour and rear armour only */
        combat_set_armor_mult(&s->player_unit, combat_armor_mult(1, 0, v[5]));
        for (i = 0; i < count; i++)
            if (s->armed[i]) combat_set_armor_mult(&s->units[i], combat_armor_mult(0, actors[i].friendly ? 0 : actors[i].alliance, v[5]));
        {   /* MW2SND.CFG +0x24: chunky explosions (default on) */
            unsigned char *snd = NULL;
            size_t sl = 0;
            s->chunky = 1;
            if (dp_read_file("MW2SND.CFG", &snd, &sl) == 0) { if (sl >= 0x28) s->chunky = (snd[0x24] | snd[0x25] << 8 | snd[0x26] << 16 | snd[0x27] << 24) != 0; free(snd); }
        }
        if (getenv("MERCS_DEBUG_LOADOUT")) fprintf(stderr, "MW2DIF: unlimited ammo %d, invulnerable %d, collision damage %d, heat tracking %d, difficulty %d\n", v[0], v[1], v[3], v[4], v[5]);
    }
    s->player_unit.hold_fire_above = 65.0f;      /* headless test player; glview sets 0 (you decide) */
    pl_rec = s->player_skel;
    if (mech3d_load(a, s->player_skel, 0, &s->pl_mech) == 0 || (pl_rec = "TIMBRWLF", mech3d_load(a, pl_rec, 0, &s->pl_mech) == 0)) {
        s->pl_mech_ok = 1;
        mech3d_hit_weights(&s->pl_mech, s->player_unit.hit_w);
        /* in the cockpit view the player's object is switched to level of detail 4 (0x100267d0: camera mode 0,
         * 0x1002df50) and the swap (0x10026330 -> 0x10026430) takes the old pieces out of the collision list and
         * puts the new representation's in (0x10029a00, 0x1000db80): the shots meet the cockpit set - head, arms,
         * upper and lower legs (TIMBRWLF: TW5_HEAD 3.5 m wide against TW1_HEAD's 7.3, no hips) */
        s->pl_pit_ok = mech3d_load(a, pl_rec, 4, &s->pl_pit) == 0 && s->pl_pit.part_count > 0;
        if (s->pl_pit_ok) mech3d_use_skeleton(&s->pl_pit, &s->pl_mech);
    }
    s->player_cockpit = 1;
    {   /* each effect type's card radius (its geometry's +0x40: the farthest vertex, 0x100291fd) for the area damage */
        fx_defs *fd = calloc(1, sizeof *fd);
        if (fd && fx_load(a, fd) == 0) {
            for (i = 0; i < FX_TYPES; i++) s->fx_radius[i] = sqrtf(fd->half_w[i] * fd->half_w[i] + fd->half_h[i] * fd->half_h[i]);
            if (msim_dos_int) s->dos_fx_defs = fd;
        }
        if (!s->dos_fx_defs) free(fd);
    }
    s->ai_ok = ai_load(&s->ai, a) == 0;
    s->minds = calloc((size_t)(count ? count : 1), sizeof *s->minds);
    s->arch = a;
    s->col_repr = calloc((size_t)(count ? count : 1), 1);
    s->col_lod = calloc((size_t)(count ? count : 1), sizeof *s->col_lod);
    s->col_lod_ok = calloc((size_t)(count ? count : 1), sizeof *s->col_lod_ok);
    s->no_col_lod = getenv("MERCS_NO_COL_LOD") != NULL || getenv("MERCS_NO_LOD") != NULL;   /* TEST ONLY */
    s->cmd = calloc((size_t)(count ? count : 1), sizeof *s->cmd);
    s->cmd_target = calloc((size_t)(count ? count : 1), sizeof *s->cmd_target);
    s->engage = calloc((size_t)(count ? count : 1), sizeof *s->engage);
    s->player_victim = -1;
    s->mate_target = calloc((size_t)(count ? count : 1), sizeof *s->mate_target);
    s->defend_leg = calloc((size_t)(count ? count : 1), sizeof *s->defend_leg);
    s->ai_lock = calloc((size_t)(count ? count : 1), sizeof *s->ai_lock);
    s->provoked = calloc((size_t)(count ? count : 1), sizeof *s->provoked);
    s->anim_pl = calloc((size_t)(count ? count : 1), sizeof *s->anim_pl);
    for (i = 0; s->anim_pl && i < count; i++) anim_player_init(&s->anim_pl[i], actors[i].mech.anim_rate > 0 ? actors[i].mech.anim_rate : 70);
    s->bump_with = calloc((size_t)(count ? count : 1), sizeof *s->bump_with);
    s->aim = calloc((size_t)(count ? count : 1), sizeof *s->aim);
    memset(&s->player_aim, 0, sizeof s->player_aim);
    s->reticle_actor = s->reticle_bld = -1;
    s->contact_frac = calloc((size_t)(count ? count : 1), sizeof *s->contact_frac);
    s->contact_acc = calloc((size_t)(count ? count : 1), sizeof *s->contact_acc);
    s->across = calloc((size_t)(count ? count : 1), sizeof *s->across);
    s->contact_hold = calloc((size_t)(count ? count : 1), sizeof *s->contact_hold);
    s->player_sel_w = 0;
    s->player_lock_target = -1;
    s->inspected = calloc((size_t)(count ? count : 1), 1);
    s->player_nav = -1;
    s->star_formation = -1;
    for (i = 0; i < 8; i++) s->last_cmd[i] = 7;                       /* "No Cmd" */
    for (i = 0; i < count && s->engage && s->cmd_target; i++) {
        s->cmd_target[i] = -1;
        if (s->mate_target) s->mate_target[i] = -1;
        s->engage[i] = !(actors[i].friendly && actors[i].table == s->player_table);
    }
    for (i = 0; s->minds && i < count; i++) {
        ai_init(&s->minds[i], actors[i].leader ? AIP_LDEFEND : AIP_FDEFEND);
        if (msim_dos_int && s->ai_ok && s->seen_node && s->powered_down) {
            s->minds[i].state = AI_SHUTDOWN;
            s->powered_down[i] = 1;
        }
        if (s->dos_rng.seeded) s->minds[i].dos_rng = &s->dos_rng;
        else if (ai_seed) s->minds[i].rng ^= (unsigned)strtoul(ai_seed, NULL, 0) * 2654435761u;
    }
    s->air_speed = calloc((size_t)(count ? count : 1), sizeof *s->air_speed);
    s->avoid_turn = calloc((size_t)(count ? count : 1), sizeof *s->avoid_turn);
    s->avoid_thr = calloc((size_t)(count ? count : 1), sizeof *s->avoid_thr);
    s->avoid_next = calloc((size_t)(count ? count : 1), sizeof *s->avoid_next);
    s->avoid_side = calloc((size_t)(count ? count : 1), sizeof *s->avoid_side);
    s->avoid_len = calloc((size_t)(count ? count : 1), sizeof *s->avoid_len);
    s->height = calloc((size_t)(count ? count : 1), sizeof *s->height);
    s->wreck_until = calloc((size_t)count + 1, sizeof *s->wreck_until);
    s->msg_seen = calloc((size_t)(count ? count : 1), sizeof *s->msg_seen);
    s->twist_limit = calloc((size_t)(count ? count : 1), sizeof *s->twist_limit);
    s->radius = calloc((size_t)(count > 0 ? count : 1), sizeof *s->radius);
    s->fly_seen = calloc((size_t)count + 1, sizeof *s->fly_seen);
    s->centre_h = calloc((size_t)(count > 0 ? count : 1), sizeof *s->centre_h);
    for (i = 0; s->twist_limit && s->radius && s->centre_h && i < count; i++) {
        prj_record mg;
        s->twist_limit[i] = 90.0f;
        s->radius[i] = 450.0f;
        s->centre_h[i] = 550.0f;
        if (prj_read_named(a, "MGEO", actors[i].skel, &mg) == PRJ_OK) {
            if (mg.size >= 24)
                s->twist_limit[i] = (float)(int32_t)(mg.data[20] | (mg.data[21] << 8) | (mg.data[22] << 16) | ((uint32_t)mg.data[23] << 24)) / 65536.0f;
            if (mg.size >= 28) {   /* int[6]: Timber Wolf 545, Kit Fox 450, Mad Dog 500, Nova 600, Elemental 170 */
                int32_t r = (int32_t)(mg.data[24] | (mg.data[25] << 8) | (mg.data[26] << 16) | ((uint32_t)mg.data[27] << 24));
                int32_t hc = (int32_t)(mg.data[0] | (mg.data[1] << 8) | (mg.data[2] << 16) | ((uint32_t)mg.data[3] << 24));
                if (r > 0 && r < 5000) s->radius[i] = (float)r;
                int air = actors[i].unit_class == 2 || actors[i].unit_class == 5 || actors[i].unit_class == 8;
                /* Mercs MGDF loading (DOS0x61ff5 / Win0x1006d892) retains
                 * class-2 centres too: SPA1 SHILONEA/CHIPPEWB/STINGRAB
                 * use 213000 cm. The skeleton publishes this centre once. */
                if (hc > 0 && (hc < 5000 || air)) s->centre_h[i] = (float)hc;
            }
            prj_record_free(&mg);
        }
    }
    {
        prj_record mg;
        s->player_radius = 545.0f; s->player_centre_h = 550.0f;
        if (prj_read_named(a, "MGEO", s->player_skel, &mg) == PRJ_OK) {
            if (mg.size >= 28) {
                int32_t r = (int32_t)(mg.data[24] | (mg.data[25] << 8) | (mg.data[26] << 16) | ((uint32_t)mg.data[27] << 24));
                int32_t hc = (int32_t)(mg.data[0] | (mg.data[1] << 8) | (mg.data[2] << 16) | ((uint32_t)mg.data[3] << 24));
                if (r > 0 && r < 5000) s->player_radius = (float)r;
                if (hc > 0 && hc < 5000) s->player_centre_h = (float)hc;
            }
            prj_record_free(&mg);
        }
    }
    for (i = 0; s->height && i < count; i++) {
        int p2, v;
        float top = 0;
        for (p2 = 0; p2 < actors[i].mech.part_count; p2++) {
            const mech3d_part *pp = &actors[i].mech.parts[p2];
            if (pp->model.object_count < 1) continue;
            for (v = 0; v < pp->model.objects[0].vert_count; v++) {
                float y = (float)(pp->model.objects[0].verts[v].y + pp->pos[1] - actors[i].mech.origin[1]);
                if (y > top) top = y;
            }
        }
        s->height[i] = top > 100 ? top : 600;
    }
    if (prj_read_named(a, "BWD", scene, &rec) != PRJ_OK) return -1;
    mtbl_logic_init(&s->logic, rec.data, rec.size);
    prj_record_free(&rec);
    s->player_table = player_table;
    s->logic.player_table = player_table;
    s->logic.dos = msim_dos_int;
    /* nav points: every NAVP in the mission tree, keyed by its record name */
    if (bwd_mission_load(a, scene, &m) == 0) {
        if (stats_initial_load(s, a, &m)) { bwd_mission_free(&m); return -1; }
        s->music_track = m.music_track;
        pilot_voices_load(s, a, &m, player_table);
        for (i = 0; i < m.record_count && s->nav_count < MSIM_MAX_NAVS; i++)
            for (k = 0; k < m.records[i].chunk_count; k++) {
                bwd_navpoint nv;
                if (bwd_navp(&m.records[i].chunks[k], &nv) != 0) continue;
                /* Mercs 0x437ec transforms NAVP XYZ by the active BLK
                 * matrix, including a block entered before an INCL. */
                if (bwd_place_nav(&m, m.records[i].name, &nv) != 0) {
                    bwd_mission_free(&m); return -1;
                }
                snprintf(s->navs[s->nav_count].name, sizeof s->navs[0].name, "%s", m.records[i].name);
                snprintf(s->navs[s->nav_count].label, sizeof s->navs[0].label, "%.21s", nv.name);
                /* engine 0x1001cea0: skipped when NAVP +16 is 0 or +22 differs from the unit's +8 - the player's table,
                 * its GPS +4 (the loader 0x1003f34b: the byte, 0 when 0x10 or more; 0 in all 50 mission trees' player GPS
                 * and in the shell's USERSTAR). The runtime flags (+0x24 of the nav record, NAVP +18 at load: 0 in all 629
                 * NAVPs) gain only 1 (the AI's own temporary points, 0x1001cab0 - never in the player's list) and 0x20
                 * (visited); 0x40 (0x1001cea0 with 0x10000, 0x10015c00's 0x1000ad40 call) and 0x100 (0x10020e40) are
                 * never set */
                s->navs[s->nav_count].selectable = nv.shown != 0 && nv.team == player_table;
                s->navs[s->nav_count].shown = nv.shown != 0;
                s->navs[s->nav_count].x = (float)nv.x;
                s->navs[s->nav_count].y = (float)nv.y;
                s->navs[s->nav_count].z = (float)nv.z;
                /* NAVP radius x100 (assumed metres -> cm); engine default 20,000 when unset */
                s->navs[s->nav_count].radius = nv.radius > 0 ? (float)nv.radius * 100.0f : 20000.0f;
                {   /* NAVP +0x1a: the class the objective nodes attach it by (0x1003ef3a) */
                    const bwd_chunk *nc = &m.records[i].chunks[k];
                    s->navs[s->nav_count].cls = nc->size >= 28 ? (unsigned)(nc->data[26] | nc->data[27] << 8) : 0x100u;
                }
                s->nav_count++;
                break;
            }
        bwd_mission_free(&m);
    }
    /* the player starts at table 0's start node target (e.g. CYANST01) */
    if (s->logic.table_count > 0) {
        const msim_nav *st = find_nav(s, s->logic.tables[0].nodes[0].target);
        if (st) { s->player[0] = st->x; s->player[2] = st->z; s->player_unit.y = st->y; if (getenv("MERCS_DBG_START")) fprintf(stderr, "START %s y=%.0f ground=%.0f\n", st->name, (double)st->y, (double)msim_ground(s, st->x, st->z, 1e9f)); }
    }
    s->player_target = -1;
    s->player_facing = 0;
    {   /* the start point's facing */
        bwd_mission bm;
        int r, c;
        if (s->logic.table_count > 0 && bwd_mission_load(a, scene, &bm) == 0) {
            for (r = 0; r < bm.record_count; r++)
                if (strcasecmp(bm.records[r].name, s->logic.tables[0].nodes[0].target) == 0)
                    for (c = 0; c < bm.records[r].chunk_count; c++) {
                        bwd_navpoint nv;
                        if (bwd_navp(&bm.records[r].chunks[c], &nv) == 0) { s->player_heading = s->player_facing = nv.heading; break; }
                    }
            bwd_mission_free(&bm);
        }
    }
    if (msim_dos_int && (s->dos_particles = malloc(sizeof *s->dos_particles))) {
        mercs_particles_init(s->dos_particles, MERCS_PARTICLES_DOS, s->rng);
        s->dos_particles->random_value = dos_particle_random;
        s->dos_particles->random_user = s;
        s->dos_particles->weather = weather;
    }
    return 0;
}


/* Each AI unit's enemy: friendlies (the player's lance) fight the nearest live hostile mech; hostiles
 * fight the nearest of the player and the friendlies. Returns 0 if there is none.
 * *who = actor index, or -1 for the player. */
/* power down (0x10014520 states 10 / 11: object +0x14 |= 0x10, mech +0xa0 |= 3) and wake (0x10013790: a new state entry
 * clears it and runs startup again; NONPSTRT 0x104 at the mech once the player is up) */
static unsigned rnd_ms(unsigned *x);
static void positional_sound(msim *s, int sound, const float pos[3], int mirror);
static int actor_controller_offline(const msim *s, int i, int32_t controller_time)
{
    if (s->online_at && controller_time < s->online_at[i]) return 1;
    if (msim_dos_int && s->actors[i].unit_class == 3 && s->minds && s->ai_ok) return 0;
    return s->powered_down && s->powered_down[i];
}

static void ai_power_down(msim *s, int i)
{
    if (s->powered_down) s->powered_down[i] = 1;
    if (s->minds) ai_release_flank(&s->minds[i]);
    if (msim_dos_int && s->actors[i].unit_class == 3 && s->online_at) {
        s->units[i].dos_turret_reset = s->units[i].offline = 1;
        s->online_at[i] = INFINITY;
    }
}
/* a unit's state 0 -> 1 (0x1001ab71): an enemy (0x10019040 == 1) NONPSTRT 0x104 only once the player is up (+0x15 &
 * 0x20), any other MECTURX2 0x10c - both at the mech (Mercs0x100220ab/0x100220d5) */
static void unit_startup_sound(msim *s, int i)
{
    if (msim_dos_int && s->actors[i].unit_class == 3) return;   /* turret 0x3a6c9 only starts its timer */
    float p3[3] = {(float)s->actors[i].mech.origin[0], s->units[i].y, (float)s->actors[i].mech.origin[2]};
    int enemy = (s->actors[i].friendly ? 0 : s->actors[i].alliance) == 1;
    if (msim_dos_int)
        p3[1] += s->centre_h ? s->centre_h[i] : 550.0f;
    if (!enemy) positional_sound(s, 0x10c, p3, 0);
    else if (s->now >= s->player_online_at && !s->player_unit.destroyed) positional_sound(s, 0x11b, p3, 0);   /* +0x15 & 0x20: set at state 2, kept through a shutdown (state 3), cleared in states 0 / 4 */
}
static void ai_wake(msim *s, int i)
{
    if (!s->powered_down || !s->powered_down[i]) return;
    s->powered_down[i] = 0;
    /* DOS draws the power-up delay inside the unit's controller. A star
     * order may change its power state during another unit's callback. */
    if (msim_dos_int && s->online_at && s->minds && s->ai_ok) {
        s->online_at[i] = INFINITY;
        if (s->actors[i].unit_class == 3) {
            s->units[i].dos_turret_reset = 0;
            s->units[i].offline = 1;
        }
        return;
    }
    if (s->online_at) s->online_at[i] = startup_online_at(s, startup_delay(s));
    unit_startup_sound(s, i);
}
/* TEST ONLY (glview MW2_TEST_APOWER): power actor i down (up = 0) or wake it (up = 1) as a mission node would */
void msim_test_power(msim *s, int i, int up)
{
    if (i < 0 || i >= s->actor_count) return;
    if (up) ai_wake(s, i); else ai_power_down(s, i);
}
static int task_pos(const msim *s, int code, float p[3], float *range);
static int pick_enemy(const msim *s, int i, float *ex, float *ez, float *ey, float *eface, float *eh, int *who)
{
    const world_actor *ac = &s->actors[i];
    float best = 1e30f, x0 = (float)ac->mech.origin[0], z0 = (float)ac->mech.origin[2];
    int k, found = 0;
    /* the enemy iterator (0x10013a50): units of another alliance, never neutrals (2); a neutral itself picks nobody -
     * DOSBox (TNW1: the instructor, alliance 2, never fires at the player unprovoked over 40 s; session 11's trace) -
     * until the player hits it (0x10014110 -> 0x10013370, s->player_victim). A unit turned on its attacker
     * (0x10012520, s->ai_focus) takes that one. */
    int self_al = ac->friendly ? 0 : ac->alliance, f = s->ai_focus ? s->ai_focus[i] : -2;
    if (s->cmd && s->cmd_target && s->cmd[i] == MSIM_CMD_ATTACK) {
        int t = s->cmd_target[i]; float p[3], r;
        if (!task_pos(s, command_code(t), p, &r)) return 0;
        *ex = p[0]; *ey = p[1]; *ez = p[2];
        *eface = t >= 0 ? s->actors[t].mech.heading : 0;
        *eh = t >= 0 && s->height ? s->height[t] : 0;
        *who = t >= 0 ? t : -3;
        return 1;
    }
    if (f == -1 && !s->player_unit.destroyed) {
        *ex = s->player[0]; *ez = s->player[2]; *ey = s->player_unit.y; *eface = s->player_facing; *eh = 0; *who = -1;
        return 1;
    }
    if (f >= 0 && f < s->actor_count && s->armed[f] && !s->units[f].destroyed) {
        *ex = (float)s->actors[f].mech.origin[0]; *ez = (float)s->actors[f].mech.origin[2];
        *ey = s->units[f].y; *eface = s->actors[f].mech.heading; *eh = s->height ? s->height[f] : 0; *who = f;
        return 1;
    }
    if (s->minds && s->minds[i].tgt != -2) {   /* the target condition 7 / the group assignment gave it (engine +0x14e) */
        int t = s->minds[i].tgt;
        if (t == -1 && !s->player_unit.destroyed) {
            *ex = s->player[0]; *ez = s->player[2]; *ey = s->player_unit.y; *eface = s->player_facing; *eh = 0; *who = -1;
            return 1;
        }
        if (t >= 0 && t < s->actor_count && s->armed[t] && !s->units[t].destroyed) {
            *ex = (float)s->actors[t].mech.origin[0]; *ez = (float)s->actors[t].mech.origin[2];
            *ey = s->units[t].y; *eface = s->actors[t].mech.heading; *eh = s->height ? s->height[t] : 0; *who = t;
            return 1;
        }
    }
    if (s->minds && s->minds[i].tgt == -2 && (s->minds[i].state == AI_TARGET || s->minds[i].state == AI_ATTACK) &&
        ((s->minds[i].node_tgt >> 16) == 1 || (s->minds[i].node_tgt >> 16) == 4)) {
        /* a node task's nav point or thing as the target +0x14e (0x10014ba0 kinds 1 / 2 / 8): aimed at and fired on like a
         * unit (0x100231a0, 0x100232b0's window by its distance); destroyed -> none (condition 6 / 0x10013c40 flag 4).
         * who = -3: not a unit */
        float p[3], r;
        if (!task_pos(s, s->minds[i].node_tgt, p, &r)) return 0;
        *ex = p[0]; *ez = p[2]; *ey = p[1]; *eface = 0; *eh = 0; *who = -3;
        return 1;
    }
    if (self_al != 0 && !s->player_unit.destroyed && (self_al != 2 || s->player_victim == i || (s->provoked && s->provoked[i] > 0))) {
        float dx = s->player[0] - x0, dz = s->player[2] - z0;
        best = dx * dx + dz * dz;
        *ex = s->player[0]; *ez = s->player[2]; *ey = s->player_unit.y; *eface = s->player_facing; *eh = 0; *who = -1;
        found = 1;
    }
    for (k = 0; k < s->actor_count; k++) {
        float dx, dz, d;
        int al = s->actors[k].friendly ? 0 : s->actors[k].alliance;
        if (k == i || !s->armed[k] || s->units[k].destroyed || al == self_al || al == 2 || self_al == 2) continue;
        dx = (float)s->actors[k].mech.origin[0] - x0; dz = (float)s->actors[k].mech.origin[2] - z0;
        d = dx * dx + dz * dz;
        if (d < best) {
            best = d; found = 1; *who = k;
            *ex = (float)s->actors[k].mech.origin[0]; *ez = (float)s->actors[k].mech.origin[2];
            *ey = s->units[k].y; *eface = s->actors[k].mech.heading; *eh = s->height ? s->height[k] : 0;
        }
    }
    return found;
}

/* condition 7's pick (engine 0x10012fd0 -> 0x10012de0): the enemies in iterator order (the player, then the units),
 * keeping each one nearer than all before it; a mech already attacked by a groupmate (state 2 / 3 with it as target)
 * is passed over unless the group's node kind is 4. *nearest = the nearest enemy's distance (the in-range test
 * 0x10012b40). Returns the pick (-1 the player, an actor) or -2 none. */
static int c7_pick(const msim *s, int i, float *nearest)
{
    const world_actor *ac = &s->actors[i];
    float best = 1e30f, x0 = (float)ac->mech.origin[0], z0 = (float)ac->mech.origin[2];
    int self_al = ac->friendly ? 0 : ac->alliance, pick = -2, k, q;
    int cur = ac->table < s->logic.table_count ? s->logic.current[ac->table] : -1;
    int kind4 = cur >= 0 && s->logic.tables[ac->table].nodes[cur].kind == 4;
    *nearest = 1e30f;
    for (k = -1; k < s->actor_count; k++) {
        float dx, dz, d;
        int claimed = 0;
        if (k < 0) {
            if (self_al == 0 || s->player_unit.destroyed || (self_al == 2 && s->player_victim != i && !(s->provoked && s->provoked[i] > 0))) continue;
            dx = s->player[0] - x0; dz = s->player[2] - z0;
        } else {
            int al = s->actors[k].friendly ? 0 : s->actors[k].alliance;
            if (k == i || !s->armed[k] || s->units[k].destroyed || al == self_al || al == 2 || self_al == 2) continue;
            dx = (float)s->actors[k].mech.origin[0] - x0; dz = (float)s->actors[k].mech.origin[2] - z0;
        }
        d = sqrtf(dx * dx + dz * dz);
        if (d >= best) continue;
        best = d;
        for (q = 0; q < s->actor_count && !kind4 && s->minds; q++) {
            const ai_mind *mq = &s->minds[q];
            float a1, a2, a3, a4, a5;
            int wq = -2;
            if (q == i || s->actors[q].table != ac->table || !s->armed[q] || s->units[q].destroyed) continue;
            if (mq->state != AI_TARGET && mq->state != AI_ATTACK) continue;
            if (!pick_enemy(s, q, &a1, &a2, &a3, &a4, &a5, &wq)) continue;
            if (wq == k) { claimed = 1; break; }
        }
        if (!claimed) pick = k;
    }
    *nearest = best;
    return best < 1e30f ? pick : -2;
}

/* group target sharing (0x10011c50 -> 0x10014ba0 -> 0x10014920): a sighting posted to the group's leader (condition 7
 * with its target, +0x144 / +0x146) sends ONE member at the target per event - not the leader, not commanded
 * (+0x152 & 3), not in state 2 / 3, with weapons left (0x10020880) and the engage flag +0x154 set; the leader only if no
 * member qualifies. The member is the one whose loadout rating +0x150 (combat_mek_rating, 0x10041c80) is closest to
 * the target's (|difference| as ints of the two u16s; the first in lance order on a tie; a difference of 0x7fff or more
 * never wins). leader: actor index, -1 = the player leads (the player's star). */
static int assign_ok(const msim *s, int q)
{
    const ai_mind *m = &s->minds[q];
    if (!s->armed[q] || s->units[q].destroyed || (s->cmd && s->cmd[q]) || m->fled || m->lock_bits) return 0;
    if (m->state == AI_TARGET || m->state == AI_ATTACK || (s->engage && !s->engage[q])) return 0;
    if (combat_max_range(&s->units[q]) <= 0) return 0;
    return ai_allows(&s->ai, m, AI_TARGET);   /* 0x10013e00 -> 0x10013d90 */
}
static void ai_wake(msim *s, int i);
static void group_assign(msim *s, int table, int leader, int who)
{
    int q, pick = -1, best = 0x7fff;
    int want = who == -1 ? s->player_unit.rating : who >= 0 && who < s->actor_count ? s->units[who].rating : 0;
    for (q = 0; q < s->actor_count; q++) {
        int d;
        if (s->actors[q].table != table || q == leader || (leader < 0 && !s->actors[q].friendly)) continue;
        if (!assign_ok(s, q)) continue;
        d = abs((int)s->units[q].rating - want);
        if (d < best) { best = d; pick = q; }
    }
    if (pick < 0 && leader >= 0 && assign_ok(s, leader)) pick = leader;
    if (pick < 0) return;
    {
        ai_mind *m = &s->minds[pick];
        m->prev_state = m->state; m->state = AI_TARGET; m->target = 1; m->tgt = who;
        ai_set_fire_delay(m, msim_dos_int, msim_ticks_at(s->now),
                          ai_target_entry_ticks(msim_dos_int, mission_roll(s, 10)));
        ai_wake(s, pick);
    }
}

/* Mercs node assignment: DOS0x2df5c / Windows0x1002bd38. The group's leader
 * runs it once per AI callback, never for the player's star. The node
 * kind (+0x3c) must be non-zero and not 0x10 / 0x200 / 0x400 / 0x800 (mask 0xe10). The node's attached targets
 * (+0x128 count, +0x129 ids; cb_targets' order and class test) are taken in order; a target is skipped once done
 * (0x10013c40: kinds 1 / 2 / 4 / 0x1000 destroyed, 8 / 0x100 inspected / visited) or once covered: the node's count
 * (+0xb3; 0 = every member, leader included, not powered down) of members already on it (+0x14e) in the kind's state
 * (1 / 2: 2 or 3; 4: 7; 8: 2; 0x20 / 0x100 / 0x400: 8; 0x1000: any; 0x2000: 4). The first target left gets ONE member:
 * the first in lance order, not the leader, idle (0) or following (5) with weapons left (0x10020880); else the leader if
 * it idles with weapons; it enters the kind's state on the target (0x10013d40 -> 0x10013e00; while it has a state pushed
 * (+0x140), that pushed state is replaced instead) and takes the node's lock bits (0x100146e0) | 0x40 in +0x152.
 * The state by kind (0x10014e63..0x10014f30): 1 / 2 / 8 -> 2 (target), 4 -> 7 (patrol round it, 0x10013f00), 0x20 / 0x100 ->
 * 8 (go to it), 0x2000 -> 4 (flee it), 0x1000 -> 0 after the nuclear producer
 * (DOS0x65ba8 / Win0x1004c173) requests effect22 at the selected member body.
 * A newly ready earlier node can be published after its turn in the single
 * ascending MTBL pass, so its leader consumes it before the next table update.
 * Kinds 0x20 / 0x2000 retain the inherited target-test interpretation below. The target
 * code goes to +0x14c and +0x14e alike (0x10013e00 -> 0x10012a00): the movement (0x100130f0) heads for it, the aim
 * (0x100231a0) and the weapons' window (0x100232b0) take it - a nav point or a thing as much as a unit (pick_enemy). */
/* a task target (the node's code: 0x20000 | unit + 1 (0 the player), 0x10000 | nav point, 0x40000 | thing): where it is
 * (a thing: its box's centre - the engine's object +0x34 is its world bounding centre, 0x10029c10) and the reference
 * range 0x10013450 gives it: a nav point its radius (at least 100 cm), a unit or a thing 100 m. 0: gone (a destroyed
 * unit or thing, or none) */
/* a thing's point (engine 0x100257a0 / DOS 0x367f0, from the radar 0x10003960 / DOS 0x11cce, the target update
 * 0x1001d2d0 and the guidance 0x10045910): its OBJ entry's object (+0x1c, 0x101be5fc / DOS 0x101e90 +0x1c: set for every
 * object loaded, freed only while hidden, 0x10025310 -> 0x10025730) gives its world bounding centre +0x34..+0x3c - the
 * local vertex box's middle (0x10029060) through the node's placement (0x10029c10); only without an object the node's
 * +0x60..+0x68 (0x1000f7e0 / DOS 0x1df60), the model's origin. (The port had taken the origin: YELLSCN1's Wolf Dropship
 * waited 1-2 px from DOS's blip on the radar.) Position lookup itself does not
 * reject destroyed/hidden things: arrival uses it too. thing_point below
 * applies the existing radar/aim/guidance eligibility gates. */
static int thing_position(const msim *s, int b, float p[3])
{
    const mech3d_part *pp;
    if (!s->world || b < 0 || b >= s->bld_count) return 0;
    if (s->bld[b].intact < 0 || s->bld[b].intact >= s->world->part_count) return 0;
    pp = &s->world->parts[s->bld[b].intact];
    p[0] = (float)pp->pos[0]; p[1] = (float)pp->pos[1]; p[2] = (float)pp->pos[2];
    if (!pp->hidden && pp->model.object_count > 0 && pp->model.objects[0].vert_count > 0) {
        const wtb_object *o = &pp->model.objects[0];
        float mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
        float c[3];
        int v, j;
        for (v = 0; v < o->vert_count; v++) {
            const float q[3] = {(float)o->verts[v].x, (float)o->verts[v].y, (float)o->verts[v].z};
            for (j = 0; j < 3; j++) { if (q[j] < mn[j]) mn[j] = q[j]; if (q[j] > mx[j]) mx[j] = q[j]; }
        }
        for (j = 0; j < 3; j++) c[j] = (mn[j] + mx[j]) * 0.5f;
        if (pp->has_rot) {   /* (as part_vertex) */
            const float *R = pp->rot;
            for (j = 0; j < 3; j++) p[j] = R[j * 3] * c[0] + R[j * 3 + 1] * c[1] + R[j * 3 + 2] * c[2] + (float)pp->pos[j];
        } else {
            const float cy = cosf(pp->yaw * 3.14159265f / 180.0f), sy = sinf(pp->yaw * 3.14159265f / 180.0f);
            p[0] = cy * c[0] + sy * c[2] + (float)pp->pos[0];
            p[1] = c[1] + (float)pp->pos[1];
            p[2] = -sy * c[0] + cy * c[2] + (float)pp->pos[2];
        }
    }
    return 1;
}
/* Radar/aim/guidance retain their existing live, visible eligibility rules. */
static int thing_point(const msim *s, int b, float p[3])
{
    if (!s->world || b < 0 || b >= s->bld_count || s->bld[b].hp <= 0) return 0;
    if (s->bld[b].intact < 0 || s->bld[b].intact >= s->world->part_count ||
        s->world->parts[s->bld[b].intact].hidden) return 0;
    return thing_position(s, b, p);
}
int msim_thing_point(const msim *s, int b, float p[3]) { return thing_point(s, b, p); }
/* Mercs DOS0x350fc/0x35364 and Win0x10082d2f/0x1008304a cache
 * unit body centers or the thing's object point. Native y is feet; the
 * current controller center changes during falling and is also used by
 * aircraft placement. Rendered height and the eye are separate quantities.
 * Only AI control initializes behavior row3's class-1 foot-target mode. */
int msim_lock_delta(const msim *s, int source, int target, float delta[3])
{
    float from[3], to[3], target_center = 0;
    int target_class = 0, k;
    if (!s || !delta || source < -1 || source >= s->actor_count) return 0;
    if (source == -1) {
        from[0] = s->player[0]; from[1] = s->player_unit.y + s->player_centre_h; from[2] = s->player[2];
    } else {
        if (!s->actors || !s->units) return 0;
        from[0] = (float)s->actors[source].mech.origin[0];
        from[1] = s->units[source].y + (s->centre_h ? s->centre_h[source] : 550.0f);
        from[2] = (float)s->actors[source].mech.origin[2];
    }
    if (MSIM_IS_THING(target)) {
        if (!thing_point(s, MSIM_THING_OF(target), to)) return 0;
    } else if (target == -1) {
        if (s->player_unit.destroyed) return 0;
        target_center = s->player_centre_h; target_class = s->player_unit_class;
        to[0] = s->player[0]; to[1] = s->player_unit.y + target_center; to[2] = s->player[2];
    } else {
        if (target < 0 || target >= s->actor_count || !s->actors || !s->units ||
            !s->armed || !s->armed[target] || s->units[target].destroyed) return 0;
        target_center = s->centre_h ? s->centre_h[target] : 550.0f;
        target_class = s->actors[target].unit_class;
        to[0] = (float)s->actors[target].mech.origin[0];
        to[1] = s->units[target].y + target_center;
        to[2] = (float)s->actors[target].mech.origin[2];
    }
    if (source >= 0 && s->difficulty != 0 && s->actors[source].gps_control == 2 &&
        s->actors[source].ai_gps6 == 3 && target_class == 1) to[1] -= target_center;
    for (k = 0; k < 3; k++) delta[k] = to[k] - from[k];
    return 1;
}
static int task_pos(const msim *s, int code, float p[3], float *range)
{
    int type = code >> 16, idx = code & 0xffff;
    *range = 10000.0f;
    if (type == 2) {
        idx--;
        if (idx < 0) { if (s->player_unit.destroyed) return 0; p[0] = s->player[0]; p[1] = s->player_unit.y; p[2] = s->player[2]; return 1; }
        if (idx >= s->actor_count || !s->armed[idx] || s->units[idx].destroyed) return 0;
        p[0] = (float)s->actors[idx].mech.origin[0]; p[1] = s->units[idx].y; p[2] = (float)s->actors[idx].mech.origin[2];
        return 1;
    }
    if (type == 1) {
        if (idx >= s->nav_count) return 0;
        p[0] = s->navs[idx].x; p[1] = s->navs[idx].y; p[2] = s->navs[idx].z;
        *range = s->navs[idx].radius >= 100.0f ? s->navs[idx].radius : 100.0f;
        return 1;
    }
    if (type == 4 && idx < s->bld_count && s->bld[idx].hp > 0) {
        if (msim_dos_int) return thing_point(s, idx, p);
        int k;
        for (k = 0; k < 3; k++) p[k] = (s->bld[idx].mn[k] + s->bld[idx].mx[k]) * 0.5f;
        return 1;
    }
    return 0;
}
/* the unit's own temporary nav points (ai_mind.guard). Leaving state 5 or 7 (0x10013680 -> 0x10013e90) deletes them
 * walking the nav table by index: each deletion (0x1001cb40) shifts the rest down while the index still steps on, so
 * only every other one goes - the 1st, 3rd, 5th ... (the port keeps a unit's points apart from the other units': in the
 * engine's one table another unit's point between two of them takes the skip instead - ASSUMED none) */
static void guard_drop(ai_mind *m)
{
    int r, w = 0;
    for (r = 1; r < m->guard_n; r += 2, w++) { m->guard[w][0] = m->guard[r][0]; m->guard[w][1] = m->guard[r][1]; }
    m->guard_n = w;
}
/* entering patrol (0x10013790 case 7 -> 0x10013f00): four 30 m nav points (0x1001cab0) at x - R, z - R, x + R, z + R
 * round the target (R = 0x10013450's range; a thing 250 m, 0x46c35000), appended to the table in that order; the goal is
 * the first own point in the table (0x10014050(0x100) -> 0x1001dac0(1) -> 0x1001cca0 from index 1). On arriving (DEFLT
 * state 7: condition 3, the goal within its radius) the rule re-enters state 7 with the target (ref2 0x40 -> +0x14e):
 * exit (every other point deleted) and entry again - so the goal walks -x, -z, +z, -z of the next ring and then stays
 * on the oldest -x point left: a guard round a fixed target ends standing at its x - R point */
static void guard_enter(const msim *s, ai_mind *m, int code)
{
    static const float PX[4] = {-1, 0, 1, 0}, PZ[4] = {0, -1, 0, 1};
    float c[3], r;
    int k;
    if (!task_pos(s, code, c, &r)) return;   /* 0x10013f00: no position, no points */
    if ((code >> 16) == 4) r = 25000.0f;
    for (k = 0; k < 4 && m->guard_n < 16; k++, m->guard_n++) {   /* 0x1001cab0 refuses past 0x80 nav points */
        m->guard[m->guard_n][0] = c[0] + PX[k] * r;
        m->guard[m->guard_n][1] = c[2] + PZ[k] * r;
    }
}
static int node_target_list(const msim *s, const mtbl_node *n, int *code, int max)
{
    int i, c = 0;
    const char *t = n->target;
    if (!t[0] || strcasecmp(t, "NULL") == 0) return 0;
    if (strcasecmp(t, "UserStar") == 0 && (class_widen(s->player_class) & n->kind) && c < max) code[c++] = 0x20000;
    for (i = 0; i < s->actor_count && c < max; i++)
        if (strcasecmp(s->actors[i].group, t) == 0 && (class_widen(s->actors[i].obj_class) & n->kind)) code[c++] = 0x20000 | (i + 1);
    for (i = 0; i < s->nav_count && c < max; i++)
        if (strcasecmp(s->navs[i].name, t) == 0 && (class_widen(s->navs[i].cls) & n->kind)) code[c++] = 0x10000 | i;
    for (i = 0; s->world && i < s->bld_count && c < max; i++)
        if (strcasecmp(s->world->parts[s->bld[i].intact].rec, t) == 0 && (class_widen((unsigned)s->bld[i].type) & n->kind)) code[c++] = 0x40000 | i;
    return c;
}
static int node_target_done(msim *s, int table, uint32_t kind, int code)   /* 0x10013c40 */
{
    int type = code >> 16, idx = code & 0xffff;
    if (type == 2) idx--;   /* -1 = the player */
    if (kind == 1 || kind == 2 || kind == 4 || kind == 0x1000) return type == 1 ? 0 : tgt_test(s, table, MTBL_K_DESTROY2, type, idx);
    if (kind == 8 || kind == 0x100) return tgt_test(s, table, MTBL_K_SCAN, type, idx);
    return 1;   /* other kinds: the engine's test bit is uninitialised (no enemy star's node uses them) */
}
static int node_state(uint32_t kind, int st)   /* the kind's state test in the count (0x10014ba0) */
{
    switch (kind) {
    case 1: case 2: return st == AI_TARGET || st == AI_ATTACK;
    case 4: return st == AI_PATROL;
    case 8: return st == AI_TARGET;
    case 0x20: case 0x100: case 0x200: case 0x400: return st == AI_GODIRECT;
    case 0x1000: return 1;
    case 0x2000: return st == AI_FLEE;
    default: return 0;
    }
}
static int on_target(const msim *s, int q, int code)   /* +0x14e == the target */
{
    const ai_mind *m = &s->minds[q];
    if ((code >> 16) == 2) return (m->state == AI_TARGET || m->state == AI_ATTACK) ? m->tgt == (code & 0xffff) - 1 : m->node_tgt == code;
    return m->node_tgt == code;
}
static void effect(msim *s, int type, const float p[3], int chunks);
static void nuclear_start(msim *s, const float p[3]);
static void node_assign(msim *s, int table, int leader)
{
    int cur = table < s->logic.table_count ? s->logic.current[table] : -1;
    const mtbl_node *n;
    int code[40], nt, members = 0, q, k, pick = -1, tcode = 0;
    uint32_t kind;
    if (cur < 0) return;
    n = &s->logic.tables[table].nodes[cur];
    kind = n->kind;
    if (kind == 0 || (kind & 0xe10)) return;
    for (q = 0; q < s->actor_count; q++)
        if (s->actors[q].table == table && s->armed[q] && !s->units[q].destroyed && !(s->powered_down && s->powered_down[q])) members++;
    if (!members) return;
    nt = node_target_list(s, n, code, 40);
    for (k = 0; k < nt && !tcode; k++) {
        int left = n->need ? n->need : members;
        if (node_target_done(s, table, kind, code[k])) continue;
        for (q = 0; q < s->actor_count && left; q++) {
            if (s->actors[q].table != table || !s->armed[q] || s->units[q].destroyed || (s->powered_down && s->powered_down[q])) continue;
            if (on_target(s, q, code[k]) && node_state(kind, s->minds[q].state)) left--;
        }
        if (left) tcode = code[k];
    }
    if (!tcode) return;
    for (q = 0; q < s->actor_count && pick < 0; q++) {
        const ai_mind *m = &s->minds[q];
        if (q == leader || s->actors[q].table != table || !s->armed[q] || s->units[q].destroyed || (s->powered_down && s->powered_down[q])) continue;
        if (m->state == AI_IDLE || (m->state == AI_FOLLOW && !combat_out_of_weapons(&s->units[q]))) pick = q;
    }
    if (pick < 0) {
        if (s->minds[leader].state != AI_IDLE || combat_out_of_weapons(&s->units[leader])) return;
        pick = leader;
    }
    {
        ai_mind *m = &s->minds[pick];
        int unit = (tcode >> 16) == 2, st = (kind == 1 || kind == 2 || kind == 8) ? AI_TARGET : kind == 4 ? AI_PATROL :
                                             (kind == 0x100 || kind == 0x20) ? AI_GODIRECT : kind == 0x1000 ? AI_IDLE : -1;
        if (st < 0) return;
        if (kind == 0x1000) {
            /* Mercs arms its independent wave and requests the effect before
             * post-state admission/stack handling. Source-2 is retained;
             * no weapon30 direct-impact damage is added. */
            const float p[3] = {(float)s->actors[pick].mech.origin[0],
                s->units[pick].y + (s->centre_h ? s->centre_h[pick] : 550.0f),
                (float)s->actors[pick].mech.origin[2]};
            nuclear_start(s, p);
        }
        m->lock_bits |= n->lock == 1 ? 2 : n->lock == 2 ? 1 : 0;   /* +0x152 |= 0x100146e0(+0xb7) | 0x40, whatever follows */
        /* 0x10013d40: with a state pushed (+0x140 = 1) the (state, target) pair is written to slot +0x140 (+0x12c) - the
         * pop reads slot +0x140 - 1 (+0x128): the assignment is lost */
        if (m->counter) return;
        if (!ai_allows(&s->ai, m, st)) return;                      /* 0x10013e00 -> 0x10013d90 */
        if (getenv("MERCS_DEBUG_NODE_TASKS")) {   /* TEST ONLY */
            float tp[3] = {0, 0, 0}, tr = 0;
            task_pos(s, tcode, tp, &tr);
            fprintf(stderr, "node task %.2f table %d kind %#x actor %d (%s) state %d -> %d target %#x %s at %.0f,%.0f,%.0f range %.0f\n", s->now / 1000.0,
                    table, (unsigned)kind, pick, s->actors[pick].name, m->state, st, (unsigned)tcode, n->target, tp[0], tp[1], tp[2], tr);
        }
        if (m->state == AI_FOLLOW || m->state == AI_PATROL) guard_drop(m);   /* exit 0x10013680 cases 5 / 7 -> 0x10013e90 */
        m->node_tgt = tcode;
        m->prev_state = m->state; m->state = st; m->target = st == AI_TARGET; m->tgt = unit && st == AI_TARGET ? (tcode & 0xffff) - 1 : -2;
        m->to_navref = 0;
        if (st == AI_TARGET) ai_set_fire_delay(m, msim_dos_int, msim_ticks_at(s->now),
                                              ai_target_entry_ticks(msim_dos_int, mission_roll(s, 10)));
        if (st == AI_PATROL) guard_enter(s, m, tcode);                       /* entry case 7 -> 0x10013f00 */
        ai_wake(s, pick);
    }
}

static float wrap180(float a)
{
    while (a > 180) a -= 360;
    while (a < -180) a += 360;
    return a;
}

static int32_t dos_horizontal_range(int32_t x, int32_t z, int32_t yaw)
{
    const int use_x = llabs((long long)x) > llabs((long long)z);
    const int32_t component = use_x ? x : z;
    const int32_t direction = bwd_angle_sin(yaw + (use_x ? 0 : 90 * 65536));
    return direction ? (int32_t)((int64_t)component * 0x20000000 / direction) : 0;
}

static const float *dos_view_origin(const msim *s, float fallback[3])
{
    if (s->sound_listener_ok) return s->sound_listener;
    if (s->player_eye_ok) return s->player_eye;
    fallback[0] = s->player[0];
    fallback[1] = s->player_unit.y;
    fallback[2] = s->player[2];
    /* A simulation without a renderer still has the authored cockpit eye.
     * The DOS effects depend on camera distance before consuming a draw. */
    if (s->pl_mech_ok && s->pl_mech.eye_ok)
        for (int axis = 0; axis < 3; ++axis)
            fallback[axis] += s->pl_mech.eye_pos[axis] - s->pl_mech.mount_from[axis];
    else fallback[1] += s->player_centre_h;
    return fallback;
}

static int dos_positional_rate(msim *s, const float pos[3], int mirror)
{
    /* DOS 0x51640 admits the source before 0x517e8 draws its sample
     * rate. The draw does not depend on the mixer accepting the sound. */
    float fallback[3];
    const float *ear = dos_view_origin(s, fallback);
    const float *from = mirror ? pos : ear;
    const float *to = mirror ? ear : pos;
    int32_t x = (int32_t)to[0] - (int32_t)from[0];
    int32_t y = (int32_t)to[1] - (int32_t)from[1];
    int32_t z = (int32_t)to[2] - (int32_t)from[2];
    int32_t horizontal = dos_horizontal_range(x, z, bwd_angle_atan2(x, z));
    int32_t pitch = bwd_angle_atan2(y, horizontal);
    int32_t cosine = bwd_angle_sin(pitch + 90 * 65536);
    int meters = cosine ? (int)((int64_t)horizontal * 0x20000000 / cosine / 100) : 0;
    if (meters < 0 || (s->sound_range_m && meters >= s->sound_range_m) || meters >= 50000) return -1;
    return (int)mission_roll(s, 10);
}

static void positional_sound(msim *s, int sound, const float pos[3], int mirror)
{
    if (s->dos_rng.seeded) {
        int rate = dos_positional_rate(s, pos, mirror);
        if (rate < 0) return;
        if (s->on_rate_sound) {
            s->on_rate_sound(s->shot_user, sound, pos, (unsigned)rate, mirror);
            return;
        }
    }
    if (s->on_sound) s->on_sound(s->shot_user, sound, pos);
}

void msim_landing_sound(msim *s, const float pos[3], float vy)
{
    const float threshold = msim_dos_int ? -0x56276 / 65536.0f : -5.384f;
    const float hard = msim_dos_int ? -0x10275e / 65536.0f : -16.154f;
    if (vy < threshold)
        positional_sound(s, vy >= hard ? MERCS_SOUND_LANDING_SOFT : MERCS_SOUND_LANDING_HARD, pos, 0);
}

static void dos_footstep(msim *s, int actor)
{
    combat_unit *u = actor < 0 ? &s->player_unit : &s->units[actor];
    int sound = u->footstep_sound;
    u->footstep_sound = 0;
    if (sound <= 0 || u->destroyed) return;
    /* DOS 0x269b4 consumes the gait key's sound bit during the controller
     * callback, after AI has run and before jump jets update. */
    const float pos[3] = {
        actor < 0 ? s->player[0] : (float)s->actors[actor].mech.origin[0],
        u->y + (actor < 0 ? s->player_centre_h : s->centre_h ? s->centre_h[actor] : 550.0f),
        actor < 0 ? s->player[2] : (float)s->actors[actor].mech.origin[2],
    };
    positional_sound(s, sound, pos, 1);
}

static void ai_horizontal_geometry(float dx, float dz, float *distance, float *bearing)
{
    if (!msim_dos_int) {
        *distance = sqrtf(dx * dx + dz * dz);
        *bearing = atan2f(dx, dz) * 180.0f / 3.14159265f;
        return;
    }
    /* DOS 0x35a6c obtains horizontal range by dividing the dominant
     * component by its Q29 direction component and truncating to cm. */
    const int32_t x = (int32_t)dx, z = (int32_t)dz;
    const int32_t yaw = bwd_angle_atan2(x, z);
    *distance = (float)dos_horizontal_range(x, z, yaw);
    *bearing = (float)yaw / 65536.0f;
}

static void ai_enemy_geometry(ai_view *v)
{
    ai_horizontal_geometry(v->enemy_x - v->self_x, v->enemy_z - v->self_z,
                           &v->enemy_dist, &v->enemy_bearing);
}

static void combat_step(msim *s, float dt);
static void combat_actor_fire(msim *s, int i, float ticks);
static void dos_triggered_weapons(msim *s, int actor, uint32_t started);
static void dos_jet_controller(msim *s, combat_unit *u, int jet, const mech3d *m);

static void dos_actor_weapons(msim *s, int actor)
{
    combat_unit *u = &s->units[actor];
    dos_triggered_weapons(s, actor, combat_ai_trigger(u));
    combat_tick_weapons(u, (float)s->fx_delta_ticks);
    combat_actor_fire(s, actor, (float)s->fx_delta_ticks);
}
static void terrain_release(void *t);
static float wrap180(float a);
static int los_blocked(const msim *s, float x0, float y0, float z0, float x1, float y1, float z1);
static int ai_fire_clear(msim *s, int self, int who, const float from[3], const float target[3], int *reason);
static void avoid_obstacles(msim *s, int i, ai_mind *m, float goal_bearing, float dt);
static void dos_avoid_obstacles(msim *s, int actor, ai_mind *m, float bearing,
                                float prior_turn, float prior_throttle, int prior_reverse);
static int unit_sphere(const msim *s, int k, float q[3], float *r2, float ov[3]);

static int dos_landing_jet(const combat_unit *u, float body_center, int held)
{
    /* DOS 0x38a84 keeps the previous input inside the speed band and
     * above 200 m in world coordinates. A tank at zero can still ask. */
    if (u->jet_fuel < 0 || u->jet_ddy == 0 || body_center >= 20000) return held;
    const double speed = (double)u->vy * 65536.0;
    if (speed <= -899860) return 1;
    if (speed > -793993) return 0;
    return held;
}

/* DOS 0x39fe8 estimates flight time with the selected weapon and the
 * target's signed speed along the line of sight. A prediction inside
 * this controller step or beyond projectile life leaves direct aim. */
static int dos_lead_point(int32_t delta[3], const int32_t velocity[3],
                          int range, int speed, int life, int frame_ticks)
{
    int64_t dot = 0;
    double squared = 0;
    for (int axis = 0; axis < 3; ++axis) {
        dot += ((int64_t)delta[axis] * velocity[axis] + 32768) >> 16;
        squared += (double)velocity[axis] * velocity[axis];
    }
    if (squared == 0) return 0;
    int target_speed = (int)(sqrt(squared) / 65536.0);
    if (dot < 0) target_speed = -target_speed;
    int flight = abs(target_speed) == speed ? 2 : range / (speed - target_speed);
    if (flight <= frame_ticks || flight > life) return 0;
    for (int axis = 0; axis < 3; ++axis)
        delta[axis] += (int32_t)(((int64_t)velocity[axis] * flight) >> 16);
    return 1;
}

static void dos_lead_aim(const msim *s, int actor, int target, const float delta[3], ai_view *v)
{
    const combat_unit *u = &s->units[actor];
    const int slot = u->ai_sel;
    v->lead_bearing = v->enemy_bearing;
    v->lead_elev = v->enemy_elev;
    if (target < -1 || slot < 0 || slot >= u->weapon_count) return;
    const int weapon = u->weapons[slot].weapon;
    int speed = (int)combat_weapon_speed(weapon);
    if (speed <= 0) return;
    float point[3], radius, vel[3];
    if (!unit_sphere(s, target, point, &radius, vel)) return;
    if (target >= 0 && s->across) {
        const float yaw = s->actors[target].mech.heading * 3.14159265f / 180.0f;
        const float across = s->across[target] / 182.0f;
        vel[0] += cosf(yaw) * across;
        vel[2] -= sinf(yaw) * across;
    }
    int32_t predicted[3], velocity[3];
    for (int axis = 0; axis < 3; ++axis) {
        predicted[axis] = (int32_t)delta[axis];
        velocity[axis] = (int32_t)lrintf(vel[axis] * 65536.0f);
    }
    if (!dos_lead_point(predicted, velocity, (int)v->enemy_dist, speed,
                        combat_weapon_life(weapon), v->delta_ticks)) return;
    const int32_t yaw = bwd_angle_atan2(predicted[0], predicted[2]);
    const int32_t horizontal = dos_horizontal_range(predicted[0], predicted[2], yaw);
    v->lead_bearing = (float)yaw / 65536.0f;
    v->lead_elev = (float)bwd_angle_atan2(predicted[1], horizontal) / 65536.0f;
}

static void ai_fire_input(msim *s, int i, int has_enemy, int who, float distance,
                          const float from[3], const float target[3])
{
    ai_mind *m = &s->minds[i];
    combat_unit *u = &s->units[i];
    if (m->rule_fired) return; /* a committed AIT rule holds the previous inputs */
    u->ai_trigger = 0;
    if (!has_enemy || !m->wants_fire) return;
    u->lock_target = !(m->lock & 0x80) ? -2 : who >= -1 ? who
                   : who == -3 && (m->node_tgt >> 16) == 4 ? MSIM_TGT_THING(m->node_tgt & 0xffff) : -2;
    const unsigned profile = s->actors[i].ai_gps6;
    const int group = msim_dos_int && profile < sizeof dos_ai_fire_profile / sizeof dos_ai_fire_profile[0] &&
                      dos_ai_fire_profile[profile].group;
    const int fw = group ? combat_ai_select_group(u, distance) : combat_ai_select(u, distance, mission_roll, s);
    u->ai_trigger = fw >= 0 && ai_fire_clear(s, i, who, from, target, NULL);
    if (u->ai_trigger && u->weapons[fw].state == CW_READY && msim_weapon_guided(u->weapons[fw].weapon))
        msim_enemy_fire_notice(s, i, who);
}

/* Mercs DOS 0x32684 reads the old drive speed before the movement servos
 * run. An AI mech with zero integer km/h has no ground turn demand. */
static int32_t dos_ai_leg_demand(float turn, float speed, int aircraft)
{
    int kmh = (int32_t)(speed * (65536.0f / 182.0f)) / 10000;
    if (kmh == 0) return 0;
    if (kmh > 80) kmh = 80;
    /* DOS 0x326c6 doubles the steering gain for GP classes 2 and 8. */
    int32_t demand = (int32_t)(turn * 64.0f) * (aircraft ? 180 : 90);
    int32_t cosine = bwd_angle_sin(((kmh % 360) + 90) * 65536);
    return (int32_t)(((int64_t)demand * cosine + (1LL << 28)) >> 29);
}

/* DOS 0x5c20c multiplies in 32 bits and divides toward zero. */
static int32_t dos_servo_step(int32_t value, int32_t demand, int ticks, int time_constant)
{
    int32_t diff = (int32_t)((uint32_t)demand - (uint32_t)value);
    int32_t advance = (int32_t)((uint32_t)diff * (uint32_t)ticks) / time_constant;
    return (diff < 0 ? advance <= diff : advance >= diff) ? demand : (int32_t)((uint32_t)value + (uint32_t)advance);
}

float msim_dos_aim_servo(float value, float demand, int ticks, int time_constant)
{
    return (float)dos_servo_step((int32_t)lrintf(value * 65536.0f),
                                (int32_t)lrintf(demand * 65536.0f), ticks, time_constant) / 65536.0f;
}

/* DOS 0x30d0c steps the 54-tick servo, then 0x3194d integrates its rate. */
static float dos_ai_leg_step(int32_t *rate, int32_t demand, float heading, int ticks)
{
    *rate = dos_servo_step(*rate, demand, ticks, 54);
    int32_t angle = (int32_t)lrintf(heading * 65536.0f);
    angle += (int32_t)((uint32_t)*rate * (uint32_t)ticks) / 182;
    return wrap180((float)angle / 65536.0f);
}

/* DOS 0x32881 prepares the speed demand from the last throttle reading.
 * Both servos then advance on the next movement pass (0x30d17/0x30d22). */
static void dos_ai_mech_drive(ai_mind *m, float top, int reverse, int enabled, int ticks)
{
    const float speed_scale = 65536.0f / 182.0f;
    const int32_t throttle = (int32_t)lrintf(m->thr_servo * 1024.0f);
    const int32_t throttle_target = enabled ? (int32_t)lrintf(m->throttle * 1024.0f) : 0;
    const int32_t stride = (int32_t)lrintf(top * speed_scale / 1024.0f);
    int32_t speed_target = enabled && throttle >= 32 ? throttle * stride : 0;
    if (reverse) speed_target = -(speed_target >> 1);
    const int32_t speed = dos_servo_step((int32_t)lrintf(m->spd_servo * speed_scale),
                                        speed_target, ticks, m->drive_slow ? 91 : 36);
    m->thr_servo = dos_servo_step(throttle, throttle_target, ticks, 36) / 1024.0f;
    m->spd_servo = (float)speed / speed_scale;
    m->speed += (m->spd_servo - m->speed) * fminf(1.0f, ticks / 45.0f);
}

/* DOS 0x31248–0x3129f moves each world axis using the velocity at
 * the start of the frame plus half its change, in 16.16 cm/tick.
 * Keep fractional cm for the port's endpoint and contact rounding. */
static float dos_ai_travel(float start, float end, int ticks)
{
    const float fixed_scale = 65536.0f / 182.0f;
    int32_t initial = (int32_t)lrintf(start * fixed_scale);
    int32_t change = (int32_t)lrintf(end * fixed_scale) - initial;
    return (float)((int64_t)(initial + (change >> 1)) * ticks) / 65536.0f;
}

/* DOS 0x2b5b0 and Windows 0x10027cd0 publish the class-8 altitude
 * after the ordinary vertical integration and landing checks. The 300 cm
 * limit is per controller callback, and only changes the published height. */
static float class8_altitude(float before, float integrated, float center, float throttle, int32_t *pitch)
{
    int64_t old_body = (int32_t)(before + center);
    int64_t body = (int32_t)(integrated + center);
    const int input = (int)(throttle * 1024.0f);
    body -= input * ((body >> 1) / 1024);
    if (pitch) {
        /* DOS 0x2b618 pitches one degree per physics callback toward
         * ten degrees down when descending and ten up when climbing. */
        int32_t target = (body < old_body ? 10 : body > old_body ? -10 : 0) * 65536;
        if (*pitch < target) *pitch += 65536;
        else if (*pitch > target) *pitch -= 65536;
    }
    if (body < old_body - 300) body = old_body - 300;
    if (body > old_body + 300) body = old_body + 300;
    return (float)body - center;
}

static int32_t dos_aircraft_roll(int32_t roll, float turn)
{
    /* DOS 0x2b538 reads the signed whole part of the new turn input.
     * Banks outside the ten-degree window advance by five degrees. */
    int32_t target = -((int32_t)lrintf(turn * 65536.0f) >> 16) * 5760;
    if (target - roll > 10 * 65536) return roll + 5 * 65536;
    if (roll - target > 10 * 65536) return roll - 5 * 65536;
    return target;
}

static unsigned rnd_ms(unsigned *x);
static unsigned rnd_ms(unsigned *x) { *x = *x * 1103515245u + 12345u; return (*x >> 16) & 0x7FFF; }
static float frand_ms(unsigned *x) { return (float)rnd_ms(x) / 32768.0f; }
static int32_t dos_q16_product(int32_t value, int32_t q16);
static void projectile_particle(msim *s, int kind, const float pos[3], const float move[3]);

static int32_t dos_planet_gravity(float g)
{
    return dos_q16_product(0x794, (int32_t)lrintf(g * 65536.0f));
}


/* engine death state 4 (0x1001a180 / 0x10021f20 -> 0x1001be40): the death explosion (0x0d) at once,
 * then for 0x712 ticks, each tick a 21% chance of an explosion (type 3, 60%) or debris (0x10b, 40%)
 * at a Gaussian offset (sd 512 cm) around the wreck */
static float gauss(unsigned *rng)
{
    float g = 0;
    int k;
    for (k = 0; k < 30; k++) g += frand_ms(rng);
    return (g - 15.0f) / 1.5811388f;   /* the engine's table: sum of 30 rand(), unit spread */
}

static msim_debris *new_debris(msim *s)
{
    unsigned slot = 0;
    if (s->debris_count >= MSIM_MAX_DEBRIS) return NULL;
    if (msim_dos_int) {
        uint8_t occupied[MSIM_MAX_DEBRIS + 1] = {0};
        for (int i = 0; i < s->debris_count; ++i)
            if (s->debris[i].moving) occupied[s->debris[i].dos_motion_slot] = 1;
        /* A settled model stays visible while its physics slot can be used
         * by the next object. DOS 0x362d8 takes the lowest free slot. */
        for (slot = 1; slot <= MSIM_MAX_DEBRIS && occupied[slot]; ++slot) {}
        if (slot > MSIM_MAX_DEBRIS) return NULL;
    }
    msim_debris *d = &s->debris[s->debris_count++];
    memset(d, 0, sizeof *d);
    d->dos_motion_slot = (uint8_t)slot;
    d->moving = 1;
    return d;
}


/* debris: launched with Gaussian velocities (5.5 cm/tick sd sideways, (g + 1) x 5.5 up) and spins
 * (0.5 / tick sd); gravity 0.0296 cm/tick^2; on landing vy = -vy / 4, and at random the horizontal
 * speed and spin halve and reflect; at rest below 0.5525 cm/tick (engine 0x100152e0, 0x100156f0) */
static void spawn_debris(msim *s, int count, const float p[3])
{
    /* (not gated by CHUNKY EXPLOSIONS: the engine reads that only when instantiating GT 0x8000 debris nodes, 0x100254ad) */
    int32_t now = msim_ticks_at(s->now);
    int chunks = 0, k;
    msim_debris *models[FX_CARD_SLOTS] = {NULL};
    int capacity = msim_dos_int && s->dos_fx_defs ? s->dos_fx_defs->slots[11] : FX_CARD_SLOTS;
    if (capacity > FX_CARD_SLOTS) capacity = FX_CARD_SLOTS;
    for (k = 0; k < s->debris_count; k++) {
        msim_debris *d = &s->debris[k];
        if (d->kind >= 2) continue;
        if (msim_dos_int && (d->moving || d->until > 0)) models[d->dos_chunk_slot] = d;
        if (!msim_dos_int || d->until > 0) ++chunks;
    }
    /* MW2_SHT1 has 32 chunk (type 0x0b) objects - the chunks' own pool; the physics bodies (128) are shared with the
     * blown-off parts (0x10015230) */
    for (int slot = 0; count > 0 && chunks < capacity && slot < capacity; ++slot) {
        msim_debris *d = models[slot];
        if (d && d->until > 0) continue;
        if (d) {
            /* DOS 0x362d8 finds the model's existing physics slot before
             * searching for a free one. It may still move after it fades. */
            const uint8_t motion_slot = d->dos_motion_slot;
            memset(d, 0, sizeof *d);
            d->dos_motion_slot = motion_slot;
            d->moving = 1;
        } else d = new_debris(s);
        if (!d) break;
        d->dos_chunk_slot = (uint8_t)slot;
        d->kind = msim_dos_int && s->dos_fx_defs ? s->dos_fx_defs->chunk_model[slot] : chunks & 1;
        ++chunks;
        --count;
        memcpy(d->p, p, sizeof d->p);
        if (s->dos_rng.seeded) {
            /* DOS 0x363b8 takes signed Gaussian draws in x, z, y order.
             * Gravity scales the initial speed, and +1 applies to y. */
            int gravity = (int)((int64_t)dos_planet_gravity(s->planet.gravity_g) * 1024 / 0x794);
            if (gravity <= 0) gravity = 1;
            const int axes[3] = {0, 2, 1};
            for (int j = 0; j < 3; ++j) {
                const int axis = axes[j];
                const int32_t sample = mission_fall_roll(s) + (axis == 1 ? 1024 : 0);
                d->v[axis] = (float)dos_q16_product((int32_t)((int64_t)sample * 65536 / gravity), 360088) / 65536.0f;
            }
            for (int j = 0; j < 3; ++j)
                d->spin[j] = (float)(mission_fall_roll(s) * 32408 / 1024) / 65536.0f;
        } else {
            d->v[0] = gauss(&s->rng) * 5.5f;
            d->v[1] = (gauss(&s->rng) + 1.0f) * 5.5f;
            d->v[2] = gauss(&s->rng) * 5.5f;
            for (k = 0; k < 3; k++) d->spin[k] = gauss(&s->rng) * 0.5f;
        }
        d->until = fx_duration(11) + (msim_dos_int ? 0 : now);
    }
}

/* an effect through 0x10045d00: types 3 and 4 (the missile family - every sub-type: ground 0x0c, player 0x11, structure
 * 0x13 / 0x14) also throw a 0x10b, four chunks (0x10045dcc / 0x10045e1c set the follow-up, 0x100463de), but only when
 * the effect itself was placed (a refused one - a neighbour within 5 m, a full pool - returns before it) */
/* TEST ONLY (MW2_AIM_TRACE): a player shot's impact against the reticle's line (the eye along the aim): the angle off
 * it seen from the eye (deg), and the miss distance from the line (cm) */
static void aim_trace(const msim *s, const msim_shot *sh, const char *what, const float p[3])
{
    const float *d = sh->aim_d;
    float ay = atan2f(d[0], d[2]), v[3], t, m[3], ml, vl;
    int k;
    if (!getenv("MERCS_AIM_TRACE") || !s->player_eye_ok) return;
    for (k = 0; k < 3; k++) v[k] = p[k] - sh->aim_o[k];
    t = v[0] * d[0] + v[1] * d[1] + v[2] * d[2];
    for (k = 0; k < 3; k++) m[k] = v[k] - d[k] * t;
    ml = sqrtf(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]); vl = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    printf("AIMHIT now=%d %s range=%.0f off_deg=%.3f miss_cm=%.0f right=%.0f up=%.0f conv=%.0f w=%d\n", (int)s->now, what, t, vl > 0 ? asinf(ml / vl) * 180.0f / 3.14159265f : 0.0f, ml,
           m[0] * cosf(ay) - m[2] * sinf(ay), m[1], s->player_conv, sh->weapon);
}
static int missile_fx(int weapon) { int v = combat_weapon_visual(weapon); return v >= 0 && ((v & 0xff) == 3 || (v & 0xff) == 4 || (v & 0xff) == 34 || (v & 0xff) == 35); }
int msim_effect_attach_point(const msim *s, int actor, int node, float point[3])
{
    const mech3d *m;
    int i, j;
    if (!s || !point || node < 0 || actor < -1 || actor >= s->actor_count) return 0;
    if (actor == -1) {
        if (!s->pl_mech_ok && !s->pl_shown_ok) return 0;
        m = s->pl_shown_ok ? &s->pl_shown : &s->pl_mech;
    } else m = &s->actors[actor].mech;
    /* Detached parts retain the same model node. Their native debris record
     * now owns that node's world translation. */
    for (i = 0; i < s->debris_count; i++) {
        const msim_debris *d = &s->debris[i];
        if (d->kind == 2 && d->actor == actor && d->part >= 0 && d->part < m->part_count && m->parts[d->part].node == node) {
            memcpy(point, d->p, sizeof d->p); return 1;
        }
    }
    for (i = 0; i < m->part_count; i++) if (m->parts[i].node == node) {
        const combat_unit *unit = actor == -1 ? &s->player_unit : &s->units[actor];
        /* The detached node was removed: do not reconnect its lingering
         * Inferno effect to the still-posed copy on the original actor. */
        if (unit->body_detached || mech3d_fly_loc(m, i, mech3d_fly_mask(unit->loc_gone))) return 0;
        for (j = 0; j < 3; j++) point[j] = (float)m->parts[i].pos[j];
        return 1;
    }
    return 0;
}
/* effect types whose live effect damages the units round it (0x1025b180: +0x18 of the 0x1025b168 rows) */
static void effect_source_visual_point(msim *s, int type, const float p[3], int chunks, int owner, int actor, int node, int visual, const float light_point[3])
{
    float attached_point[3];
    const float *where = p;
    int attached = fx_attaches(type) && msim_effect_attach_point(s, actor, node, attached_point);
    if (attached) where = attached_point;
    s->fx_attached = attached; s->fx_attach_actor = actor; s->fx_attach_node = node;
    s->fx_source_visual = visual; s->fx_visual_valid = 1;
    s->fx_light_point_valid = light_point != NULL;
    if (light_point) memcpy(s->fx_light_point, light_point, sizeof s->fx_light_point);
    else memset(s->fx_light_point, 0, sizeof s->fx_light_point);
    s->fx_instance = -1; s->fx_generation = 0;
    s->fx_refused = 0;
    if (s->on_effect) s->on_effect(s->shot_user, type, where);
    else if (s->dos_fx_defs) {
        if (!s->dos_fx_world) s->dos_fx_world = calloc(1, sizeof *s->dos_fx_world);
        if (s->dos_fx_world) {
            int slot = fx_spawn(s->dos_fx_world, s->dos_fx_defs, type, where, msim_ticks_at(s->now), s->fx_delta_ticks);
            s->fx_refused = slot < 0;
            if (slot >= 0 && attached)
                s->dos_fx_world->e[slot].remaining = fx_initial_life(type, 1, s->fx_delta_ticks);
        }
    }
    /* The frontend may return immediately on pool refusal or no display.
     * Neither path may leak E into the next ordinary producer. */
    s->fx_light_point_valid = 0;
    memset(s->fx_light_point, 0, sizeof s->fx_light_point);
    s->fx_attached = 0; s->fx_visual_valid = 0;
    if (chunks && !s->fx_refused) spawn_debris(s, 4, where);
    if (s->dos_rng.seeded && !s->fx_refused && fx_sound(type) > 0) {
        /* DOS 0x65183 rolls a chance only for a probabilistic sound.
         * The admitted positional sample then draws its playback rate. */
        int sound = fx_sound_roll(type, -1);
        if (sound < 0) sound = fx_sound_roll(type, (int)mission_roll(s, 100));
        if (sound > 0) positional_sound(s, sound, where, 1);
    }
    if (!s->fx_refused && fx_damage_q16(type) && s->area_count < (int)(sizeof s->area / sizeof s->area[0])) {
        struct msim_area *a = &s->area[s->area_count++];
        a->type = type; memcpy(a->pos, where, sizeof a->pos); a->r = s->fx_radius[type];
        a->duration = fx_duration(type);
        a->remaining = fx_initial_life(type, attached, s->fx_delta_ticks);
        a->owner = owner; a->attached = attached; a->actor = actor; a->node = node;
        a->instance = s->fx_instance; a->generation = s->fx_generation;
    }
}
static void effect_source_visual(msim *s, int type, const float p[3], int chunks, int owner, int actor, int node, int visual)
{
    effect_source_visual_point(s, type, p, chunks, owner, actor, node, visual, NULL);
}
static void effect_source(msim *s, int type, const float p[3], int chunks, int owner, int actor, int node)
{
    effect_source_visual(s, type, p, chunks, owner, actor, node, type);
}
static void effect(msim *s, int type, const float p[3], int chunks)
{
    effect_source(s, type, p, chunks, -2, -2, -1);
}
static void nuclear_start(msim *s, const float p[3])
{
    /* DOS0x65ba8 / Win0x1004c173: the singleton is armed before the
     * ordinary type22 request. Pool refusal does not cancel it; a second
     * producer replaces it, even if that producer's visual is refused. */
    s->nuclear_wave.radius_cap_cm = 10000;
    if (s->on_palette) s->on_palette(s->shot_user, 18, 2 * fx_duration(22), 2, s->fx_delta_ticks);
    memcpy(s->nuclear_wave.pos, p, sizeof s->nuclear_wave.pos);
    s->nuclear_wave.radius_cm = 0;
    s->nuclear_wave.remaining_ticks = 2 * fx_duration(22);
    effect(s, 22, p, 0);
}
void msim_nuke_actor(msim *s, int a)
{
    /* cheat "itsdabooomb" (DOS 0x65ba8 / Win 0x1004c173 on the target): the nuclear producer at the object's position */
    float p[3];
    if (!s || a < 0 || a >= s->actor_count) return;
    p[0] = (float)s->actors[a].mech.origin[0]; p[1] = s->units[a].y; p[2] = (float)s->actors[a].mech.origin[2];
    nuclear_start(s, p);
}
static void projectile_impact_point(msim *s, const msim_shot *shot, const float p[3], int flags, int actor, int node, const float backoff[3])
{
    int visual = combat_weapon_visual(shot->weapon), type = fx_impact_type(visual, flags);
    float presentation[3];
    const float *where = p;
    s->fx_light_point_valid = 0;
    memset(s->fx_light_point, 0, sizeof s->fx_light_point);
    /* DOS64ad8 / Win1004ab46 / dedicated10052a90 / Ti10011ea8:
     * only bullet-on-unit presentation substitutes E.x/E.z, keeping C.y.
     * Direct damage and ordinary impact card/audio/area centers remain C. */
    if ((visual & 0xff) == 5 && (flags & FX_HIT_UNIT) && backoff) {
        presentation[0] = backoff[0]; presentation[1] = p[1]; presentation[2] = backoff[2];
        where = presentation;
    }
    if (type >= 0) effect_source_visual_point(s, type, where, missile_fx(shot->weapon), shot->owner, actor, node, visual & 0xff, backoff);
    else {
        int chunks = fx_impact_chunks(visual, flags);
        if (chunks) spawn_debris(s, chunks, p);
    }
}
static void projectile_impact(msim *s, const msim_shot *shot, const float p[3], int flags, int actor, int node)
{
    projectile_impact_point(s, shot, p, flags, actor, node, NULL);
}
static void projectile_segment_impact(msim *s, const msim_shot *shot, const float p[3],
                                      const float start[3], const float delta[3], int flags, int actor, int node)
{
    float end[3] = {start[0] + delta[0], start[1] + delta[1], start[2] + delta[2]}, backoff[3];
    combat_projectile_backoff(start, end, p, backoff);
    projectile_impact_point(s, shot, p, flags, actor, node, backoff);
}
static void building_damage(msim *s, int b, float dmg, int owner, const float at[3]);
static int thing_model_radius(const mech3d_part *p);

/* Win0x1007c066 drops class0x70 and ungrouped location-detached objects.
 * group is the model's own OBJL value, not the native inherited decal group. */
static int debris_model_eligible(const mech3d_part *p, int location)
{
    return p && p->model.object_count > 0 && (p->objtype & 0xf0) != 0x70 &&
           (!location || (p->objl && p->group != 0));
}

static void debris_capture_rotation(msim_debris *d, const mech3d_part *p)
{
    if (p->has_rot) memcpy(d->base_rot, p->rot, sizeof d->base_rot);
    else {
        float a = p->yaw * 3.14159265f / 180.0f, c = cosf(a), sn = sinf(a);
        float r[9] = {c, 0, sn, 0, 1, 0, -sn, 0, c};
        memcpy(d->base_rot, r, sizeof r);
    }
    d->base_rot_ok = 1;
}

void msim_debris_transform(const msim_debris *d, mech3d_part *p)
{
    float a, b, c, ca, sa, cb, sb, cc, sc, r[9];
    int i, j;
    if (!d || !p) return;
    a = d->ang[0] * 3.14159265f / 180.0f;
    b = d->ang[1] * 3.14159265f / 180.0f;
    c = d->ang[2] * 3.14159265f / 180.0f;
    ca = cosf(a); sa = sinf(a); cb = cosf(b); sb = sinf(b); cc = cosf(c); sc = sinf(c);
    r[0] = cb * cc + sb * sa * sc; r[1] = -cb * sc + sb * sa * cc; r[2] = sb * ca;
    r[3] = ca * sc; r[4] = ca * cc; r[5] = -sa;
    r[6] = -sb * cc + cb * sa * sc; r[7] = sb * sc + cb * sa * cc; r[8] = cb * ca;
    for (i = 0; i < 3; i++) p->pos[i] = (int32_t)d->p[i];
    p->has_rot = 1;
    if (d->base_rot_ok) {
        for (i = 0; i < 3; i++) for (j = 0; j < 3; j++)
            p->rot[i * 3 + j] = r[i * 3] * d->base_rot[j] + r[i * 3 + 1] * d->base_rot[3 + j] + r[i * 3 + 2] * d->base_rot[6 + j];
    } else memcpy(p->rot, r, sizeof r);
    if (d->kind < 2) for (i = 0; i < 9; i++) p->rot[i] *= 2.0f;
    p->hidden = p->moving = 0;
    if (d->destructible) p->objtype = 0x50;
    p->group = 0;
}

static const mech3d_part *debris_source_part(const msim *s, const msim_debris *d)
{
    const mech3d *m = NULL;
    if (d->kind == 3) m = s->world;
    else if (d->kind == 2) {
        if (d->actor == -1) m = &s->pl_mech;
        else if (d->actor >= 0 && d->actor < s->actor_count) m = &s->actors[d->actor].mech;
    }
    return m && d->part >= 0 && d->part < m->part_count ? &m->parts[d->part] : NULL;
}

/* Original sphere test uses signed32 deltas and unsigned64 squares. It
 * accepts exact tangency; its final equality branch compares only the low
 * word (observed in both retail engines), retained even for huge deltas. */
static int debris_area_contains(const int32_t delta[3], int32_t radius)
{
    uint64_t distance = 0, r2 = (uint64_t)((int64_t)radius * radius);
    int i;
    for (i = 0; i < 3; i++) distance += (uint64_t)((int64_t)delta[i] * delta[i]);
    return distance < r2 || (uint32_t)distance == (uint32_t)r2;
}

static void debris_damage(msim *s, int index, int32_t damage_q16)
{
    msim_debris *d;
    float point[3];
    if (index < 0 || index >= s->debris_count || !(d = &s->debris[index])->destructible) return;
    d->health_q16 = (int32_t)((uint32_t)d->health_q16 - (uint32_t)damage_q16);
    if (d->health_q16 >= 0) return;
    memcpy(point, d->p, sizeof point);
    s->debris[index] = s->debris[--s->debris_count];
    /* Win0x1007c3c2 / DOS0x36720: secondary explosion has no owner. */
    effect(s, 7, point, 0);
}

static void debris_area_damage(msim *s, const float center[3], int32_t radius, int coefficient, int ticks)
{
    int i;
    for (i = s->debris_count - 1; i >= 0; i--) {
        msim_debris *d = &s->debris[i];
        const mech3d_part *p;
        int32_t delta[3], sum_radius;
        int j;
        if (!d->destructible || !(p = debris_source_part(s, d))) continue;
        for (j = 0; j < 3; j++) delta[j] = (int32_t)((uint32_t)(int32_t)d->p[j] - (uint32_t)(int32_t)center[j]);
        sum_radius = (int32_t)((uint32_t)radius + (uint32_t)thing_model_radius(p));
        if (!debris_area_contains(delta, sum_radius)) continue;
        /* Both binaries pass rounded WHOLE HP as raw Q16 health units.
         * Do not multiply this area result by65536 as direct hits do. */
        debris_damage(s, i, fx_thing_damage(coefficient, ticks));
    }
}
/* Mercs retail Windows 0x1004b4ef / 0x1004b839: per-type Q16 damage and
 * heat coefficients; quarter damage to the head in both retail engines.
 * State4 doubles damage only. Type22/35 ignore the splash preference, and
 * type35 expands 24 cm/tick. Both retail engines use approximate distance.
 * A broken-up wreck's empty controller is excluded by original flag0x100.
 * The separate network player-only gate has no single-player consumer. */
static void area_apply(msim *s, const float center[3], float radius, int32_t debris_radius, int owner,
                       int damage_coefficient, int heat_coefficient, int unit_splash, int ticks)
{
    int u, l;
    for (u = -1; unit_splash && u < s->actor_count; u++) {
        combat_unit *cu = u < 0 ? &s->player_unit : &s->units[u];
        int was_destroyed = cu->destroyed;
        float x = u < 0 ? s->player[0] : (float)s->actors[u].mech.origin[0], z = u < 0 ? s->player[2] : (float)s->actors[u].mech.origin[2];
        float y = cu->y + (u < 0 ? s->player_centre_h : s->centre_h ? s->centre_h[u] : 550.0f), rr = u < 0 ? s->player_radius : (s->radius ? s->radius[u] : 450.0f), dx = x - center[0], dy = y - center[1], dz = z - center[2];
        int32_t damage_q16 = (int32_t)((int64_t)ticks * damage_coefficient);
        int32_t heat_q16 = (int32_t)((int64_t)ticks * heat_coefficient);
        float d;
        if (cu->destroyed && !cu->intact_out) damage_q16 *= 2;
        d = (float)damage_q16 / 65536.0f;
        if (cu->body_detached || (u >= 0 && !s->armed[u])) continue;
        {   /* Both retail Mercs engines use max + (other axes)/4. */
            float p0 = fabsf(dx), p1 = fabsf(dy), p2 = fabsf(dz), q;
            if (p0 < p1) { q = p0; p0 = p1; p1 = q; }
            if (p0 < p2) { q = p0; p0 = p2; p2 = q; }
            if ((p0 * 4.0f + p1 + p2) * 0.25f >= rr + radius) continue;
        }
        /* Mercs 0x1004b839 passes arithmetic Q16 damage>>2 to the head.
         * Its heat coefficient is independent of the destroyed-state multiplier. */
        combat_damage_at(cu, (float)(damage_q16 >> 2) / 65536.0f, 1, &s->rng);
        for (l = 2; l <= 8; l++) combat_damage_at(cu, d, l, &s->rng);
        cu->heat += (float)heat_q16 / 65536.0f;
        if (!was_destroyed && cu->destroyed) msim_record_unit_loss(s, u, owner, cu->ejected ? 5 : 4);
    }
    /* Mercs Win0x1004b9f3 / DOS0x655bc: world things receive the area
     * consumer even when the unit splash preference is disabled. Original
     * fixed multiply rounds to whole hit points before damage dispatch. */
    for (u = s->bld_count - 1; s->world && u >= 0; u--) {
        struct msim_building *b = &s->bld[u];
        float p[3], d[3], maximum, rr;
        int j, hp;
        if (b->hp <= 0 || (b->flags & 4) || b->intact < 0 || b->intact >= s->world->part_count || s->world->parts[b->intact].hidden) continue;
        rr = (float)thing_model_radius(&s->world->parts[b->intact]);
        for (j = 0; j < 3; j++) { p[j] = (b->mn[j] + b->mx[j]) * 0.5f; d[j] = fabsf(p[j] - center[j]); }
        maximum = fmaxf(d[0], fmaxf(d[1], d[2]));
        if (maximum + (d[0] + d[1] + d[2] - maximum) * 0.25f >= rr + radius) continue;
        hp = fx_thing_damage(damage_coefficient, ticks);
        building_damage(s, u, (float)hp, owner, p);
    }
    /* The debris boundary is integer-valued. Keep the singleton's exact
     * signed32 radius even in declared overflow controls; ordinary effects
     * retain their pre-existing float-to-integer conversion at the caller. */
    debris_area_damage(s, center, debris_radius, damage_coefficient, ticks);
}

static void nuclear_step(msim *s, int ticks)
{
    /* DOS0x65c74 / Win0x1004c273 runs first in the original FX update:
     * grow with signed32 wrapping, cap, apply all three area consumers,
     * then subtract the entire raw delta, even on the final positive step.
     * No visual-instance, allocation or unit-splash preference gate applies. */
    if (s->nuclear_wave.remaining_ticks <= 0) return;
    s->nuclear_wave.radius_cm = (int32_t)((uint32_t)s->nuclear_wave.radius_cm + (uint32_t)ticks * 200u);
    if (s->nuclear_wave.radius_cm > s->nuclear_wave.radius_cap_cm)
        s->nuclear_wave.radius_cm = s->nuclear_wave.radius_cap_cm;
    area_apply(s, s->nuclear_wave.pos, (float)s->nuclear_wave.radius_cm,
               s->nuclear_wave.radius_cm, -2, 4096, 0, 1, ticks);
    s->nuclear_wave.remaining_ticks = (int32_t)((uint32_t)s->nuclear_wave.remaining_ticks - (uint32_t)ticks);
}

static void area_damage(msim *s, int ticks)
{
    int k;
    if (ticks < 0) return;
    for (k = 0; k < s->area_count; ) {
        struct msim_area *a = &s->area[k];
        float radius = fx_area_radius(a->type, a->r, a->duration - a->remaining);
        if (a->attached && !msim_effect_attach_point(s, a->actor, a->node, a->pos)) a->attached = 0;
        area_apply(s, a->pos, radius, (int32_t)radius, a->owner, fx_damage_q16(a->type), fx_heat_q16(a->type),
                   s->splash || fx_always_splash(a->type), ticks);
        /* Original DOS 0x652e3..0x653d8 / Windows 0x1004b6b5 onward:
         * a live effect applies the whole frame's damage BEFORE subtracting
         * the integer delta and clearing it, even on the last/overshoot step. */
        a->remaining -= ticks;
        if (a->remaining <= 0 && !(s->on_effect_retains && a->instance >= 0 &&
            s->on_effect_retains(s->shot_user, a->instance, a->generation))) {
            s->area[k] = s->area[--s->area_count]; continue;
        }
        k++;
    }
}

/* a bin explosion (0x100167b0, the count not 0): explosion 7 at the location's node (0x1000fec0 / 0x1000f760 ->
 * 0x10045c30) - a damaging effect type (0x1025b180), so it hurts every location of the units round it, the exploding
 * one too (area_damage): the node 0x1000fec0 finds - the first in the tree whose model's group (+0x16) is the
 * location, else the centre torso's - at its object's world bounding centre (0x1000f760 -> 0x10029890: the box middle of the part's vertices placed
 * by the node, mech3d_group_point) */
static void ammo_booms(msim *s)
{
    int u;
    for (u = -1; u < s->actor_count; u++) {
        combat_unit *cu = u < 0 ? &s->player_unit : &s->units[u];
        const mech3d *m = u < 0 ? &s->pl_mech : msim_unit_hull(s, u);   /* its node objects: the drawn representation's */
        float o[3], p[3], h;
        int loc = cu->ammo_boom_loc;
        if (!loc) continue;
        cu->ammo_boom_loc = 0;
        if (u >= 0 && !s->armed[u]) continue;
        o[0] = u < 0 ? s->player[0] : (float)s->actors[u].mech.origin[0];
        o[1] = cu->y;
        o[2] = u < 0 ? s->player[2] : (float)s->actors[u].mech.origin[2];
        h = u < 0 ? s->player_facing : s->actors[u].mech.heading;
        if (mech3d_group_point(m, loc, o, h, p) != 0) continue;   /* no such node: no explosion (0x100167b0) */
        effect(s, 7, p, 0);
    }
}

/* a destroyed location's parts fly off (engine 0x10015410: same physics, 0xe24 ticks, pool of 128) */
/* the parts a newly destroyed location sends flying (engine 0x10016640 -> 0x1000ff70 -> 0x10015530 / 0x10015410: the
 * location's node and everything under it - the centre torso carries the hips, so all of a mech; same physics as the
 * chunks, 0xe24 ticks, 128 bodies), each part once: those under a location in `mask` and under none in `old` */
static void detach_parts(msim *s, int unit, unsigned mask, unsigned old, int whole_body)
{
    const mech3d *m = unit < 0 ? &s->pl_mech : &s->actors[unit].mech;
    int32_t now = (int32_t)((int64_t)s->now * 182 / 1000);
    int q, k;
    for (q = 0; q < m->part_count && s->debris_count < MSIM_MAX_DEBRIS; q++) {
        msim_debris *d;
        if (!debris_model_eligible(&m->parts[q], 1) || (!whole_body && !mech3d_fly_loc(m, q, mask)) || mech3d_fly_loc(m, q, old)) continue;
        d = new_debris(s);
        if (!d) break;
        d->kind = 2; d->actor = unit; d->part = q;
        d->destructible = 1; d->health_q16 = 0x100000;
        debris_capture_rotation(d, &m->parts[q]);
        for (k = 0; k < 3; k++) d->p[k] = (float)m->parts[q].pos[k];
        d->v[0] = gauss(&s->rng) * 5.5f;
        d->v[1] = (gauss(&s->rng) + 1.0f) * 5.5f;
        d->v[2] = gauss(&s->rng) * 5.5f;
        for (k = 0; k < 3; k++) { d->ang[k] = 0; d->spin[k] = gauss(&s->rng) * 0.5f; }
        d->until = now + fx_debris_duration();
    }
}
static void blow_off(msim *s, int unit, unsigned mask, unsigned old)
{
    detach_parts(s, unit, mask, old, 0);
}
int msim_break_wreck(msim *s, int actor)
{
    combat_unit *u;
    float point[3];
    unsigned removed;
    if (!s || actor < -1 || actor >= s->actor_count || (actor >= 0 && !s->armed[actor])) return 0;
    u = actor < 0 ? &s->player_unit : &s->units[actor];
    if (!u->destroyed || u->intact_out || u->body_detached) return 0;
    /* The original recursive walk sees only nodes still on the body. The
     * native source geometry is retained for detached-particle drawing, so
     * fly_seen supplies the nodes already removed by an earlier limb loss. */
    removed = s->fly_seen ? s->fly_seen[actor + 1] : 0;
    detach_parts(s, actor, 0, removed, 1);
    u->body_detached = 1;
    u->vy = 0;
    if (actor < 0) {
        point[0] = s->player[0]; point[1] = u->y + s->player_centre_h; point[2] = s->player[2];
        memset(s->player_vel, 0, sizeof s->player_vel);
    } else {
        point[0] = (float)s->actors[actor].mech.origin[0];
        point[1] = u->y + (s->centre_h ? s->centre_h[actor] : 550.0f);
        point[2] = (float)s->actors[actor].mech.origin[2];
        if (s->minds) s->minds[actor].speed = 0;
        if (s->air_speed) s->air_speed[actor] = 0;
        if (s->across) s->across[actor] = 0;
    }
    if (s->on_sound) s->on_sound(s->shot_user, 0xa9, point);
    return 1;
}
static void blow_offs(msim *s)
{
    int u;
    if (!s->fly_seen) return;
    for (u = -1; u < s->actor_count; u++) {
        const combat_unit *cu = u < 0 ? &s->player_unit : &s->units[u];
        unsigned mask = mech3d_fly_mask(cu->loc_gone);
        if (cu->body_detached || (u >= 0 && !s->armed[u])) continue;
        if (mask != s->fly_seen[u + 1]) { blow_off(s, u, mask, s->fly_seen[u + 1]); s->fly_seen[u + 1] = mask; }
    }
}

static void dos_chunk_step(msim *s, msim_debris *d, int ticks)
{
    /* DOS 0x3684c moves the CHUNKER1/2 models in whole centimeters.
     * The ground query starts at the old foot, half a model radius down. */
    const int half_radius = (d->kind == 0 ? 47 : 38) >> 1;
    const int32_t gravity = dos_planet_gravity(s->planet.gravity_g);
    const int32_t dv = -gravity * ticks;
    const int32_t old_vy = (int32_t)(d->v[1] * 65536.0f);
    const int32_t foot = (int32_t)d->p[1] - half_radius;
    int32_t vy = old_vy + dv;
    int32_t dy = (int32_t)(((int64_t)(old_vy + (dv >> 1)) * ticks) >> 16);
    if (vy <= 0) {
        const int32_t ground = (int32_t)msim_ground(s, d->p[0], d->p[2], (float)foot);
        if (ground >= foot + dy) {
            d->moving = old_vy <= 0 && vy <= -36008;
            dy = ground - foot;
            vy = -(vy >> 2);
            if (mission_roll(s, 2)) {
                vy >>= 1;
                for (int axis = 0; axis < 3; axis += 2)
                    d->v[axis] = -(float)((int32_t)(d->v[axis] * 65536.0f) >> 1) / 65536.0f;
                for (int axis = 0; axis < 3; ++axis)
                    d->spin[axis] = -(float)((int32_t)(d->spin[axis] * 65536.0f) >> 1) / 65536.0f;
            }
        }
    }
    d->v[1] = (float)vy / 65536.0f;
    const float move[3] = {
        (float)dos_q16_product(ticks, (int32_t)(d->v[0] * 65536.0f)),
        (float)dy,
        (float)dos_q16_product(ticks, (int32_t)(d->v[2] * 65536.0f))
    };
    if (s->dos_particles && d->moving)
        projectile_particle(s, MERCS_PARTICLE_DEBRIS, d->p, move);
    for (int axis = 0; axis < 3; ++axis) {
        d->p[axis] += move[axis];
        d->ang[axis] += d->spin[axis] * (float)ticks;
    }
}

static void debris_move(msim *s, msim_debris *d, float ticks)
{
    if (msim_dos_int && d->kind < 2) {
        dos_chunk_step(s, d, (int)ticks);
        return;
    }
    /* Windows 0x100156f0. At rest the slot's motion is cleared and the
     * model stays. Reflections and remaining velocity use floats. */
    const float gravity = msim_dos_int ? 0.0296f * s->planet.gravity_g : 0.0296f;
    const float old_vy = d->v[1];
    float vy = old_vy - gravity * ticks;
    float y = d->p[1] + (old_vy - 0.5f * gravity * ticks) * ticks;
    int rest = 0;
    if (vy < 1e-7f) {
        const float ground = msim_ground(s, d->p[0], d->p[2], d->p[1]);
        if (y <= ground) {
            rest = vy > -0.5525f || old_vy > 1e-7f;
            y = ground;
            vy = -vy * 0.25f;
            const unsigned bounce = s->dos_rng.seeded ? mission_roll(s, 2) : rnd_ms(&s->rng) % 2;
            if (bounce) { vy *= 0.5f; d->v[0] *= -0.5f; d->v[2] *= -0.5f; }
            for (int k = 0; k < 3; ++k) d->spin[k] *= -0.5f;
        }
    }
    d->p[0] += d->v[0] * ticks; d->p[2] += d->v[2] * ticks;
    for (int k = 0; k < 3; ++k) d->ang[k] += d->spin[k] * ticks;
    d->p[1] = y; d->v[1] = vy;
    if (rest) {
        d->moving = 0;
        memset(d->v, 0, sizeof d->v);
        memset(d->spin, 0, sizeof d->spin);
    }
}

static void debris_step(msim *s, float ticks)
{
    const int32_t now = (int32_t)((int64_t)s->now * 182 / 1000);
    msim_debris *motion[MSIM_MAX_DEBRIS + 1] = {NULL};
    for (int i = 0; i < s->debris_count; ++i) {
        msim_debris *d = &s->debris[i];
        /* Registered objects persist at the expiry boundary and in the
         * post-destruction view. Chunks use their separate effect life. */
        if (d->destructible ? (now > d->until && !s->player_lost) : !msim_dos_int && now >= d->until) {
            s->debris[i--] = s->debris[--s->debris_count];
            continue;
        }
    }
    /* Register the active pointers after expired models have been removed. */
    for (int i = 0; i < s->debris_count; ++i) {
        msim_debris *d = &s->debris[i];
        if (!d->moving) continue;
        if (d->dos_motion_slot) motion[d->dos_motion_slot] = d;
        else debris_move(s, d, ticks);
    }
    if (msim_dos_int)
        for (int slot = 1; slot <= MSIM_MAX_DEBRIS; ++slot)
            if (motion[slot]) debris_move(s, motion[slot], ticks);
}

static void dos_expire_chunks(msim *s, int ticks)
{
    /* DOS 0x651c4 hides the model when its visual life ends. The physics
     * callback keeps emitting smoke until it settles or the model is reused. */
    for (int i = 0; i < s->debris_count; ++i) {
        msim_debris *d = &s->debris[i];
        if (d->kind >= 2) continue;
        if (d->until > 0) d->until -= ticks;
        if (d->until <= 0 && !d->moving) s->debris[i--] = s->debris[--s->debris_count];
    }
}

static int stats_same_star(const msim *s, int actor)
{
    return actor == -1 || (actor >= 0 && actor < s->actor_count &&
                           s->actors[actor].table == s->player_table);
}

static void stats_loss_context(const msim *s, int victim, int source,
                               int32_t state, mercs_car_unit_loss *e)
{
    const combat_unit *u = victim == -1 ? &s->player_unit : &s->units[victim];
    memset(e, 0, sizeof *e);
    e->loss.is_player = victim == -1;
    e->loss.actor_flags = (uint16_t)(victim == -1 ? s->player_unit_flags :
                                    s->actors[victim].unit_flags);
    e->loss.invulnerable = u->invulnerable;
    e->loss.controller_state = state;
    e->loss.hazardous_ejection = u->ejected == 2;
    e->unit_class = victim == -1 ? s->player_unit_class : s->actors[victim].unit_class;
    e->alliance = (uint8_t)(victim == -1 ? s->player_alliance : s->actors[victim].alliance);
    e->same_player_star = stats_same_star(s, victim);
    e->killer_is_player = source == -1;
}

/* 0x10059a10: the wreck's design prefix (shell: <name>STD), its armour per
 * location divided by the difficulty's armour factor (DAT_100aea44+5: 1, 3, 4 -
 * every wreck alike, whatever its side's factor was) and its structure; a
 * location with no structure and no front or rear armour left keeps nothing. */
static void salvage_record(msim *s, int victim)
{
    static const int K[3] = {1, 3, 4};
    const combat_unit *u = victim == -1 ? &s->player_unit : &s->units[victim];
    const char *loadout = victim == -1 ? s->player_loadout : s->actors[victim].loadout;
    mercs_salvage_wreck *w;
    int l, k = K[s->difficulty >= 0 && s->difficulty <= 2 ? s->difficulty : 2];
    if (s->salvage_count >= MERCS_SALVAGE_MAX_WRECKS || !loadout || strlen(loadout) < 5) return;
    w = &s->salvage[s->salvage_count++];
    memset(w, 0, sizeof *w);
    snprintf(w->name, sizeof w->name, "%.5s", loadout);
    for (l = 0; l < 8; l++) {
        w->front[l] = (int32_t)(u->armor[l] / (float)k);
        w->rear[l] = (int32_t)(u->rear[l] / (float)k);
        w->internal[l] = (int32_t)u->internal[l];
        if (u->internal[l] <= 0 && (u->armor[l] / (float)k <= 0 || u->rear[l] / (float)k <= 0))
            w->front[l] = w->rear[l] = w->internal[l] = 0;
    }
}

int msim_record_unit_loss(msim *s, int victim, int source, int32_t state)
{
    mercs_car_record car;
    mercs_car_unit_loss event;
    const combat_unit *u;
    if (!s || s->actor_count < 0 || victim < -1 || victim >= s->actor_count || source < -2 ||
        source >= s->actor_count || (s->actor_count && (!s->actors || !s->units)) ||
        (victim >= 0 && !s->msg_seen)) return -1;
    u = victim == -1 ? &s->player_unit : &s->units[victim];
    if (!u->destroyed || (victim == -1 ? s->player_counted || s->debug_invulnerable :
                          (s->msg_seen[victim] & 4) != 0)) return 0;
    stats_loss_context(s, victim, source, state, &event);
    if ((event.loss.is_player && event.loss.invulnerable && state != 7) ||
        (event.loss.actor_flags & 6)) return 0;
    memcpy(car.bytes, s->career, sizeof car.bytes);
    if (mercs_car_count_unit_loss(&car, &event)) return -1;
    memcpy(s->career, car.bytes, sizeof s->career);
    /* mercsw.dll 0x10035ef6 -> 0x10059a10: a unit of the player's star, or an
     * enemy (alliance 1) mech (class 1) the player killed */
    if (event.same_player_star || (event.killer_is_player && event.unit_class == 1 && event.alliance == 1))
        salvage_record(s, victim);
    if (victim == -1) s->player_counted = 1;
    else s->msg_seen[victim] |= 4;
    return 1;
}
static void wrecks(msim *s, int32_t dt_ms)
{
    int32_t now = (int32_t)((int64_t)s->now * 182 / 1000);
    int64_t f;
    int i;
    if (!s->wreck_until) return;
    for (i = 0; i <= s->actor_count; i++) {
        const combat_unit *u = i < s->actor_count ? &s->units[i] : &s->player_unit;
        float x, y, z;
        if (i < s->actor_count && !s->armed[i]) continue;
        if (!u->destroyed || u->intact_out) continue;   /* state 5 has no death sequence (0x1001a180 case 4 only) */
        if (i < s->actor_count) { x = (float)s->actors[i].mech.origin[0]; z = (float)s->actors[i].mech.origin[2]; y = u->y + s->height[i] * 0.5f; }
        else { x = s->player[0]; z = s->player[2]; y = u->y + 500.0f; }
        if (s->wreck_until[i] == 0) {
            float p[3] = {x, y, z};
            if (i == s->actor_count && s->on_player_down) s->on_player_down(s->shot_user);
            effect(s, 0x0d, p, 0);   /* 0x1001be40 (+0x8c == 0): a damaging type - area damage round the wreck (0x10046490) */
            s->wreck_until[i] = now + 0x712;
            continue;
        }
        /* once per controller update - per FRAME, not per tick (0x1001a180 runs once a frame, its timers in ticks;
         * DOSBox: two or three explosions at a time, where 21 % of 182 ticks a second gave a wall of them); the frame
         * rate taken as 30 a second (ASSUMED, as the display damage) */
        for (f = (int64_t)(s->now - dt_ms) * 30 / 1000 + 1; f <= (int64_t)s->now * 30 / 1000 && (int32_t)(f * 1000 / 30 * 182 / 1000) < s->wreck_until[i]; f++) {
            if ((int)(frand_ms(&s->rng) * 100.0f) < 21) {
                float p[3] = {x + gauss(&s->rng) * 512.0f, y, z + gauss(&s->rng) * 512.0f};
                if ((int)(frand_ms(&s->rng) * 100.0f) < 60) effect(s, 3, p, 1);   /* + its four chunks */
                else spawn_debris(s, 4, p);   /* 0x10b: (0x100 >> 8) & 1 -> four chunks (0x10045f06 -> 0x10046d40) */
            }
        }
    }
}

static void part_vertex(const mech3d_part *p, const wtb_vertex *v, float out[3]);
/* the world box of a part as placed now */
static int part_box(const mech3d_part *p, float mn[3], float mx[3])
{
    int v, j;
    for (j = 0; j < 3; j++) { mn[j] = 1e30f; mx[j] = -1e30f; }
    if (p->model.object_count < 1 || p->model.objects[0].vert_count < 1) return -1;
    for (v = 0; v < p->model.objects[0].vert_count; v++) {
        float q[3];
        part_vertex(p, &p->model.objects[0].verts[v], q);
        for (j = 0; j < 3; j++) { if (q[j] < mn[j]) mn[j] = q[j]; if (q[j] > mx[j]) mx[j] = q[j]; }
    }
    return 0;
}
/* a thing's bounding sphere (its collision object's +0x34..+0x40, 0x10029890: the vertex box's centre, the farthest
 * vertex), as the target bracket draws it (0x10022ea0); 0 when gone */
int msim_thing_sphere(const msim *s, int b, float c[3], float *r)
{
    const mech3d_part *pp;
    float mn[3], mx[3], best = 0;
    int v;
    if (!thing_point(s, b, c)) return 0;
    pp = &s->world->parts[s->bld[b].intact];
    if (part_box(pp, mn, mx) != 0) return 0;
    for (v = 0; v < 3; v++) c[v] = (mn[v] + mx[v]) * 0.5f;
    for (v = 0; v < pp->model.objects[0].vert_count; v++) {
        float q[3], d;
        part_vertex(pp, &pp->model.objects[0].verts[v], q);
        d = (q[0] - c[0]) * (q[0] - c[0]) + (q[1] - c[1]) * (q[1] - c[1]) + (q[2] - c[2]) * (q[2] - c[2]);
        if (d > best) best = d;
    }
    *r = sqrtf(best);
    return 1;
}

/* path tasks (world3d_paths): move the carried world parts; a carried structure's box follows it */
static void mov_refresh(msim *s);
static void paths_step(msim *s)
{
    const float tick = msim_dos_int ? (float)msim_ticks_at(s->now) : (float)((double)s->now * 182.0 / 1000.0);
    const int ended = world3d_paths_step(s->paths, (mech3d *)s->world, tick) > 0;
    if (ended)
        s->world_dirty = s->world_rebuild = 1;   /* parts whose paths ended: back in the static mesh and collision */
    for (int b = 0; b < s->bld_count; b++) {
        struct msim_building *g = &s->bld[b];
        /* When a path ends, its moving bit is already clear at its final
         * position. Refresh that last position for objective areas and hits. */
        if (g->hp > 0 && g->intact >= 0 && g->intact < s->world->part_count && (ended || s->world->parts[g->intact].moving))
            part_box(&s->world->parts[g->intact], g->mn, g->mx);
    }
    mov_refresh(s);
}

/* 0x100174f0(c, 0) -> 0x10016280 with the unit itself as the killer (+0x114 = its own id): the ordinary death (state 4,
 * the death sequence: wrecks), the destroyed counters (MW2CAR.CFG, as for a kill: units destroyed, a wingman lost),
 * no kill for the player */
static void self_destruct(msim *s, int i)
{
    combat_unit *u = &s->units[i];
    char line[128];
    if (u->destroyed) return;
    u->destroyed = 1;
    msim_record_unit_loss(s, i, i, 7);
    if (s->log) {
        snprintf(line, sizeof line, "%6.1fs %s (%s) self-destructs - DESTROYED", (double)s->now / 1000.0, s->actors[i].name, s->actors[i].group);
        s->log(s->log_user, line);
    }
}

/* Mercs unit death dispatch: DOS0x2f3ac..0x2f3fa / Windows0x10004f45..0x10005015.
 * Alliance1 only; class1 -> message21 (SNDS65), class2/5/8 ->23 (67),
 * class3 ->25 (68), class4 ->22 (66), class6/7 silent. Class2 really uses
 * the aircraft line in both originals. Lancemate death uses its pilot bank.
 * Enemy restart: DOS0x32d09 / Windows0x100221ce -> message26 (SNDS69). */
static void unit_messages(msim *s)
{
    int i;
    int pl_up = !s->player_unit.destroyed && !((float)s->now < s->player_online_at && !getenv("MERCS_NO_STARTUP"));   /* +0x15 & 0x20 (kept while shut down) */
    if (!s->msg_seen || !s->armed) return;
    for (i = 0; i < s->actor_count; i++) {
        const world_actor *ac = &s->actors[i];
        const combat_unit *u = &s->units[i];
        int enemy = (ac->friendly ? 0 : ac->alliance) == 1;
        if (!s->armed[i] || (s->msg_seen[i] & 1)) continue;
        if (u->destroyed) {
            static const char *const KILL[9] = {NULL, "Enemy mech destroyed", "Enemy aircraft destroyed", "Enemy target destroyed",
                                                "Enemy vehicle destroyed", "Enemy aircraft destroyed", NULL, NULL, "Enemy aircraft destroyed"};
            static const int KILL_VOICE[9] = {0, 65, 67, 68, 66, 67, 0, 0, 67};
            int c = ac->unit_class;
            /* Direct impacts and self actions are recorded before this
             * once-only observation. Other losses receive no guessed killer. */
            msim_record_unit_loss(s, i, -2, u->ejected ? 5 : 4);
            s->msg_seen[i] |= 1;
            if (enemy && c >= 0 && c < 9 && KILL[c] && s->on_message) s->on_message(s->message_user, KILL[c], KILL_VOICE[c]);
            if (ac->friendly && ac->table == 0) msim_order_message(s, star_point(s, i), 6);   /* "Point n destroyed" */
            continue;
        }
        /* DOS MW2.EXE 0x32cbd (mech power state 2): the message plays only when the unit's +0x14 bit 0x10 is still set
         * as it comes up - a restart after a heat shutdown (state 3 sets the bit every tick). An AI woken from a hold
         * node goes through the state setter 0x2c604, which clears the bit itself, so it comes up silently (DOSBox
         * GRA1SCN1: no "Enemy power-up detected"; traced with a breakpoint at 0x32cd9 that never fires). */
        if (u->shutdown) s->msg_seen[i] |= 2;
        else if (s->powered_down && s->powered_down[i]) s->msg_seen[i] &= ~2;
        else if ((s->msg_seen[i] & 2) && !(s->online_at && (float)s->now < s->online_at[i])) {   /* the start-up done */
            s->msg_seen[i] &= ~2;
            if (enemy && pl_up && s->on_message) s->on_message(s->message_user, "Enemy power-up detected", 69);
        }
    }
}

static void collision_lods(msim *s);
static int test_floor(const msim *s, float x, float z, float *lo, float *hi);
int msim_fx_ticks_for_step(const msim *s, int32_t dt_ms)
{
    if (dt_ms <= 0) return 0;
    return msim_ticks_at((int64_t)s->now + dt_ms) - msim_ticks_at(s->now);
}
int msim_fall_step(msim *s, int actor, mech3d *m, int32_t ticks)
{
    combat_unit *u;
    float *center;
    int32_t old_angle, new_center, delta[3], point[3];
    int grounded, contact = 0, i, changed;
    if (!s || !m || actor < -1 || actor >= s->actor_count || ticks <= 0) return 0;
    u = actor < 0 ? &s->player_unit : &s->units[actor];
    center = actor < 0 ? &s->player_centre_h : s->centre_h ? &s->centre_h[actor] : NULL;
    if (!center || !u->fall_active || u->body_detached || (u->destroyed && u->y <= u->ground)) return 0;
    old_angle = u->fall_angle; grounded = u->y <= u->ground;
    m->origin[1] = (int32_t)u->y;
    m->fall_active = 1; m->fall_pitch = old_angle; m->fall_center = (int32_t)*center;
    mech3d_pose(m, (const anim_set *)m->pose_anim, m->pose_t);
    if (grounded || fabsf(u->y - u->ground) <= 100.0f)
        for (i = 0; i < 2; ++i)
            if (!mech3d_fall_point(m, i, mech3d_fly_mask(u->loc_gone), point) &&
                (int32_t)msim_ground(s, (float)point[0], (float)point[2], (float)point[1]) >= point[1]) contact = 1;
    changed = combat_fall_frame(u, ticks, grounded, (int32_t)(u->y - u->ground), contact);
    if (changed & 3) {
        mech3d_fall_geometry(old_angle, u->fall_angle, m->centre_h,
                             (int32_t)lrintf(m->heading * 65536.0f), &new_center, delta);
        /* Native y denotes feet; original object+0x54 denotes body center.
         * Preserve that center through airborne recovery, and add only
         * the original center arc for a grounded fall. */
        u->y += *center - (float)new_center;
        if (changed & 1) {
            for (i = 0; i < 3; i += 2)
                m->origin[i] = (int32_t)((uint32_t)m->origin[i] + (uint32_t)delta[i]);
            u->y += (float)delta[1];
        }
        *center = (float)new_center;
        m->origin[1] = (int32_t)u->y;
        m->fall_pitch = u->fall_angle; m->fall_center = new_center;
        mech3d_pose(m, (const anim_set *)m->pose_anim, m->pose_t);
        if (actor < 0) {
            s->player[0] = (float)m->origin[0]; s->player[1] = u->y; s->player[2] = (float)m->origin[2];
        }
    }
    if ((changed & 4) && s->on_sound) {
        const float p[3] = {(float)m->origin[0], u->y + *center, (float)m->origin[2]};
        s->on_sound(s->shot_user, 0xee, p); /* Mercs body ground impact, once per contact latch */
    }
    return changed;
}
static void begin_dos_exit(msim *s)
{
    /* DOS 0x5797a / 0x57a0a starts both timers when it posts the exit
     * message. The radio flush and mission return both compare strictly. */
    s->dos_exit_wait = 0;
    s->dos_exiting = 1;
    s->end_flush_at = dos_tick_deadline_ms(s->now, 265);
    s->end_at = dos_tick_deadline_ms(s->now, 365);
    if (s->on_message) s->on_message(s->message_user, "Exiting Mission Area...", -0x1536);
}

static void mission_outcome_radio(msim *s)
{
    if (!s->outcome || !s->on_radio) return;
    const mtbl_table *table = &s->logic.tables[s->player_table];
    const char *sound = s->outcome == 2 ? table->win_sound : s->outcome == 3 ? table->lose_sound : "BET68";
    if (sound[0]) s->on_radio(s->shot_user, sound);
}

static void cb_dos_resolved(void *user, int table, int result)
{
    msim *s = user;
    /* 0x1d334 latches the first announcement for the player, even
     * when a later node writes a different result into the table. */
    if (table == s->player_table && !s->outcome) {
        s->outcome = result;
        mission_outcome_radio(s);
    }
}

static void mission_end_step(msim *s, int32_t previous_ms)
{
    if (s->player_unit.intact_out && !s->eject_at) s->eject_at = s->now;
    /* DOS 0x32e3a sets a 910-tick camera deadline and 0x32e5b
     * raises the end flag as soon as the clock reaches it. */
    const int32_t ejection_deadline = !s->eject_at ? 0 : s->dos_end ? dos_tick_deadline_ms(s->eject_at, 910) :
                                                    s->eject_at + 0x389 * 1000 / 182;
    const int ejection_active = s->eject_at && s->now < ejection_deadline;
    /* mission end (engine 0x10009f50 for the player's star; 0x100374e0 end sequence: 0x71c ticks) */
    if (!s->ending) {
        int already_announced = s->dos_end && s->outcome;
        if (!already_announced && s->logic.result[s->player_table]) s->outcome = s->logic.result[s->player_table];
        if (s->debug_invulnerable && s->player_unit.destroyed) s->player_unit.destroyed = 0;
        if (s->player_unit.destroyed && !s->player_counted)
            msim_record_unit_loss(s, -1, -2, s->player_unit.ejected ? 5 : 4);
        /* DOS 0x1d334 announces a result on resolution. The exit manager
         * waits separately for the queue to drain. Windows 0x1000a9b0
         * waits before entering its end sequence. */
        if ((s->logic.result[s->player_table] && (s->dos_end || (!ejection_active && !s->radio_busy))) ||
            (s->player_unit.destroyed && !ejection_active)) {
            char line[96];
            /* DOS MW2.EXE 0x16e80 (the star results): with the end flag set (DAT_0009620c: the player destroyed, state 4,
             * at once; ejected, state 5, 0x38e ticks on) the player's star still unresolved fails - "Mission failed" and
             * the table's failure line (0x164f0), DOSBox: shown 0.5 s after Ctrl+Alt+x. (The 3Dfx DLL's 0x1000a9b0 lacks
             * the branch; kept per the user's report - docs/reference/dos_selfdestruct_mission_failed.png) */
            if (s->player_unit.destroyed && !s->logic.result[s->player_table]) {
                s->logic.result[s->player_table] = 3;
                s->logic.result_time[s->player_table] = (int32_t)s->now;
                if (!already_announced) s->outcome = 3;
            }
            s->ending = 1;
            s->player_lost = s->player_unit.destroyed;
            if (!s->dos_end) {
                s->end_flush_at = s->now + 0x108 * 1000 / 182;   /* 0x100374e0: radio flushed 264 ticks in */
                s->end_at = s->now + 0x71c * 1000 / 182;         /* mission over 1820 ticks in */
            }
            snprintf(line, sizeof line, "%6.1fs %s", s->now / 1000.0, s->outcome ? msim_outcome_text(s) : "player destroyed: mission over");
            if (s->log) s->log(s->log_user, line);
            /* the star's outcome line (0x10009f50): MTBL header +0x12 on success, +0x1d on failure, BET68 for time
             * exceeded - queued at priority 0x50, so it survives the flush */
            if (!already_announced) mission_outcome_radio(s);
            /* "Press CTRL-Q to exit..." on the message bar: 0x1536 ticks at priority 100 (0x10002f20) */
            if (s->dos_end) s->dos_resolved_s = (s->logic.result_time[s->player_table] >= 0 ? s->logic.result_time[s->player_table] : s->now) / 1000;   /* star +8; -1 alone is unset */
            /* Mercenaries DOS (MW2.EXE 0x57918, single player: 0xb5dfc = 0): with the player's mech destroyed (0xa8e38) the
             * top bar says "Exiting Mission Area..." (0xa30cc, priority 0x64) and the sim leaves 0x16c ticks later
             * (0xb5e1c -> 0xa7e60). DOSBox DOU1 (shot down) and GRA1 (Ctrl+Alt+X): no "Press any key to exit..." - that
             * prompt is not in any Mercenaries DOS file (the original MechWarrior 2's, carried over) */
            if (s->dos_end && s->player_unit.destroyed && !s->player_unit.intact_out) {
                begin_dos_exit(s);
            }
            /* The player's star resolved, mech still up: MW2.EXE 0x1df08 (the star loop) sets 0xb5e48 on a tick after the
             * player's star (0xa8f44, the alliance-0 table, 0x6274e) has its result, once the radio queue is empty
             * (0xb5ba4, the playing line's list head, 0x52426 / 0x52463) and no launch switch holds the end (0xb5e34:
             * switches D / M / X and network play, 0x54182 / 0x54234 / 0x54298); the manager 0x57918 then puts the same
             * "Exiting Mission Area..." up (0x579b1) and leaves 0x16c ticks on (0xb5e1c -> 0xa7e60). The outcome line is
             * queued here (below), so the wait for an empty queue runs in the steps after this one */
            else if (s->dos_end) s->dos_exit_wait = 1;
            else if (s->on_message) s->on_message(s->message_user, "Press CTRL-Q to exit...", -0x1536);
        }
    } else if (!s->over && s->dos_end && s->dos_exiting) {
        if (s->now >= s->end_at) { s->over = 1; s->ended_at = s->now; }
    } else if (!s->over && s->dos_end && s->dos_exit_wait) {
        /* The DOS exit manager runs before the player controller. It
         * observes the completed ejection camera on the next callback. */
        if (previous_ms >= ejection_deadline && (!s->radio_busy || s->player_unit.destroyed)) begin_dos_exit(s);
    } else if (!s->over && s->now >= s->end_at) {
        s->over = 1;
        s->ended_at = s->now;
    }
}

static void publish_actor_order(msim *s, int i, int cur, int in_star)
{
    world_actor *ac = &s->actors[i];
    ai_mind *m = &s->minds[i];
    int prog;
    /* order program: engine 0x10014520 / 0x10014700. order = lowest set bit of the node kind
     * + 1 (no node = 0x200); the per-class tables (identical for classes 1-8) give: */
    {
        static const int LEAD[15] = {AIP_DEFLT, AIP_LDESTROY, AIP_LDESTROY, AIP_LDEFEND, AIP_LRECON, AIP_DEFLT, AIP_LRECON,
                                     AIP_DEFLT, AIP_DEFLT, AIP_LRECON, AIP_DEFLT, AIP_DEFLT, AIP_DEFLT, AIP_DEFLT, AIP_LLEAVE};
        static const int FOLL[15] = {AIP_DEFLT, AIP_FDESTROY, AIP_FDESTROY, AIP_FDEFEND, AIP_FRECON, AIP_DEFLT, AIP_FRECON,
                                     AIP_DEFLT, AIP_DEFLT, AIP_FRECON, AIP_DEFLT, AIP_DEFLT, AIP_DEFLT, AIP_DEFLT, AIP_FLEAVE};
        uint32_t k = cur >= 0 ? s->logic.tables[ac->table].nodes[cur].kind : 0x200;
        int order = 0, b;
        for (b = 0; b < 16; b++) if (k & (1u << b)) { order = b + 1; break; }
        if (order > 14) order = 0;
        prog = ac->leader ? LEAD[order] : FOLL[order];
        if (prog == AIP_DEFLT) prog = -1;          /* DEFLT already in slot 0 */
    }
    if (msim_dos_int && in_star && s->seen_node && s->seen_node[i] == -2) {
        s->seen_node[i] = cur;
        if (m->state == AI_SHUTDOWN && !(s->cmd && s->cmd[i])) {
            m->state = AI_FOLLOW;
            ai_wake(s, i);
        }
    }
    if (!in_star && s->seen_node && cur != s->seen_node[i]) {   /* 0x10014520 on the star's node change */
        uint32_t kn = cur >= 0 ? s->logic.tables[ac->table].nodes[cur].kind : 0;
        int lk = cur >= 0 ? s->logic.tables[ac->table].nodes[cur].lock : 0;
        s->seen_node[i] = cur;
        m->lock_bits = lk == 1 ? 2 : lk == 2 ? 1 : 0;   /* +0x152 = (+0x152 & ~3) | 0x100146e0(node +0xb7) | 0x40 */
        /* DOS 0x2d5d4 compares the kind's low word for equality: 0x400 -> rest (10), 0x800 / 0x10 -> shutdown (11) */
        if ((kn & 0xffff) == 0x400) { m->state = AI_REST; m->target = 0; ai_power_down(s, i); }
        else if ((kn & 0xffff) == 0x800 || (kn & 0xffff) == 0x10) { m->state = AI_SHUTDOWN; m->target = 0; ai_power_down(s, i); }
        else {   /* the leader idles, the members follow; targets are assigned on a later callback */
            int next = ac->leader ? AI_IDLE : AI_FOLLOW;
            /* Mercs current-order transition installs its order program
             * before state admission. For the new instant producer, a
             * pushed/rejected HOLD exit must stay powered down: otherwise
             * the next leader callback could emit a blast never admitted
             * by the original transition. Other order entry remains outside
             * this correction (DOS0x2d5d4 / Win0x1002b120). */
            if (kn == 0x1000) m->progs[1] = prog;
            if (kn != 0x1000 || (!m->counter && ai_allows(&s->ai, m, next))) {
                ai_wake(s, i);
                if (m->state == AI_FOLLOW || m->state == AI_PATROL) guard_drop(m);
                m->state = next; m->target = 0; m->node_tgt = 0;
            }
        }
    }
    if (m->progs[1] != prog) {
        m->progs[1] = prog;
        /* engine 0x10014520 on a node change: kind 0x400 -> rest (10), 0x800 -> shutdown (11); otherwise the leader
         * idles (0) and the members follow (5). The player's star stops there - its mates stay in formation on the
         * player (node targets are never assigned to it; the bug where JACK's mates walked off to en01Star at the
         * start). Other stars then get the node's targets one member a tick (0x10014ba0, node_assign). */
        if (in_star) { if (!(s->cmd && s->cmd[i]) && m->state != AI_REST && m->state != AI_SHUTDOWN) { m->state = AI_FOLLOW; m->target = 0; } }
    }
}

static void actor_wreck_motion(msim *s, int i, float dt)
{
    world_actor *ac = &s->actors[i];
    ai_mind *m = &s->minds[i];
    if (s->armed[i] && s->units[i].destroyed && !s->units[i].intact_out && !s->units[i].body_detached && !fixed_unit(ac) && s->units[i].y > s->units[i].ground + 1.0f) {
        /* destroyed (state 4): the physics 0x10019310 (DOS 0x26990) returns at once for a unit in state 4 on the ground
         * (object +0x78) - it stops dead; killed in the air it flies on at its velocity (no drive, LAB_1001aae9), falls
         * and freezes on touching down (0x1000c4d0 sets +0x78). Its move is the ordinary one (0x1000b5e0: the 3D segment
         * centre to centre with the frame's (v + a t / 2) t fall, against the collision list): refused - a wall, a
         * roof, a hillside, a sphere - Mercs state4 calls DOS0x29004 / Win0x10080048 before the position is written:
         * its remaining nodes become registered debris and controller flag0x100 excludes the empty body.
         * The ground is asked at its new CENTRE (0x10019d8b -> 0x10010080, as for a live unit). The port had moved the
         * wreck with no move test and asked the ground at its feet: an enemy killed in the air flew through buildings
         * and hillsides and came to rest inside them (player report "enemies falling through geometry") */
        float h = ac->mech.heading * 3.14159265f / 180.0f, v = m->speed, a = s->across ? s->across[i] : 0.0f;   /* the one velocity */
        float x0 = (float)ac->mech.origin[0], z0 = (float)ac->mech.origin[2], ch = s->centre_h ? s->centre_h[i] : 550.0f;
        float nx = x0 + (sinf(h) * v + cosf(h) * a) * dt, nz = z0 + (cosf(h) * v - sinf(h) * a) * dt;
        float dy = combat_jets_dy(&s->units[i], 0, dt);
        float p0[3] = {x0, s->units[i].y + ch, z0}, p1[3] = {nx, s->units[i].y + ch + dy, nz};
        float normal[3], center[3], contact_radius, velocity[3];
        int unit_hit = msim_unit_contact(s, i, p0, p1, normal, center, &contact_radius, velocity);
        if (unit_hit != -2 || !msim_can_move(s, x0, z0, nx, nz, s->units[i].y, dy, ch, s->radius ? s->radius[i] : 450.0f)) {
            msim_break_wreck(s, i);
            m->speed = 0; if (s->air_speed) s->air_speed[i] = 0; if (s->across) s->across[i] = 0;
            s->units[i].vy = 0;
            s->units[i].ground = s->units[i].y;   /* frozen where it was (+0x10d): never moved again */
        } else {
            ac->mech.origin[0] = (int32_t)lrintf(nx);
            ac->mech.origin[2] = (int32_t)lrintf(nz);
            s->units[i].ground = msim_ground(s, nx, nz, s->units[i].y + dy + ch);
            float previous_y = s->units[i].y;
            if (msim_dos_int)
                combat_jets_dos_motion(&s->units[i], 0, dt, &s->rng, s->units[i].ground);
            else combat_jets(&s->units[i], 0, dt, &s->rng);
            if (s->units[i].landed_vy < -0x56276 / 65536.0f) msim_break_wreck(s, i);
            if (s->units[i].y <= s->units[i].ground + 1.0f) { m->speed = 0; if (s->air_speed) s->air_speed[i] = 0; if (s->across) s->across[i] = 0; }
            /* State4 also reaches the class2 publication unless
             * collision or a hard landing detached the body. */
            if (ac->unit_class == 2 && !s->units[i].body_detached) s->units[i].y = 0.0f;
            else if (ac->unit_class == 8 && !s->units[i].body_detached)
                s->units[i].y = class8_altitude(previous_y, s->units[i].y, ch, 0.0f,
                                               msim_dos_int ? &ac->mech.air_pitch : NULL);
        }
        ac->mech.origin[1] = (int32_t)msim_draw_y(s, i);
    }
}

static void actor_motion_step(msim *s, int i, int32_t dt_ms, float dt, const ai_view *view)
{
    world_actor *ac = &s->actors[i];
    ai_mind *m = &s->minds[i];
    const int dos_mech = msim_dos_int && ac->unit_class == 1;
    const int dos_air = dos_aircraft(ac->unit_class);
    const int dos_turret = msim_dos_int && ac->unit_class == 3;
    if (msim_dos_int) m->dos_gait_throttle = m->thr_servo;
    /* every class but turrets and doors drives with the mech controller (0x1001a180 / 0x10019310): vehicles too, at
     * their MEK speed (they have no walk animation; the old !have_anim test kept every tank, hovercraft and gunship
     * at its spawn point) */
    if (s->units[i].shutdown || s->units[i].immobile || fixed_unit(ac)) m->throttle = 0;
    if (fixed_unit(ac)) { m->turn = 0; m->jet = 0; m->jet_forward = 0; m->jet_back = 0; m->jet_side = 0; }
    const int32_t controller_time = msim_dos_int ? s->now - dt_ms : s->now;
    const int starting = s->online_at && controller_time < s->online_at[i];
    if (msim_dos_int) s->units[i].offline = actor_controller_offline(s, i, controller_time);
    if (msim_dos_int ? s->units[i].offline : starting) {
        m->throttle = 0; m->jet = 0; m->jet_forward = 0; m->jet_back = 0;
        if (!dos_mech && !dos_air) m->turn = 0;
        if (!msim_dos_int) m->wants_fire = 0;
    }
    /* DOS 0x2813c tests moves only in controller states 2 (online)
     * and 4 (destroyed, handled above). Ground following still runs. */
    const int collide = !msim_dos_int || (!s->units[i].offline && !s->units[i].shutdown);
    if (view && s->avoid_turn && m->state != AI_ATTACK) {
        float bearing = m->state == AI_TARGET ? view->enemy_bearing :
                        view->has_goal ? view->goal_bearing : ac->mech.heading;
        avoid_obstacles(s, i, m, bearing, dt);
    }
    if (dos_mech || dos_air || dos_turret) {
        /* DOS 0x30cf6/0x30d06 apply the inputs published during the
         * previous AI callback. Startup holds the servos at rest. */
        if (collide) {
            float limit = s->twist_limit ? s->twist_limit[i] : 90.0f;
            float demand = fmaxf(-limit, fminf(limit, m->twist_demand));
            /* DOS 0x3a359/0x3a36f initialize both turret axes to 0.8 s,
             * truncated to 145 ticks. Full travel takes the shortest turn. */
            if (dos_turret && limit >= 360.0f) demand = m->twist + wrap180(demand - m->twist);
            m->twist = msim_dos_aim_servo(m->twist, demand, s->fx_delta_ticks, dos_turret ? 145 : 109);
            if (dos_turret && limit >= 360.0f) m->twist = wrap180(m->twist);
            m->pitch = msim_dos_aim_servo(m->pitch, m->pitch_demand, s->fx_delta_ticks, dos_turret ? 145 : 36);
        }
    } else {   /* aim servos (0x1003b7e0, see ai.h): twist T = 0.6 s x 181 = 108.6 ticks toward the demand clamped to the MGEO
         * limit (0x1001a180), pitch T = 0.2 s = 36.2 ticks; value += dt x (target - value) / T, no overshoot */
        float lim = s->twist_limit ? s->twist_limit[i] : 90.0f, tw = m->twist_demand, ticks = dt * 182.0f;
        float kt = ticks / 108.6f, kp = ticks / 36.2f;
        if (lim < 360.0f) { if (tw > lim) tw = lim; if (tw < -lim) tw = -lim; }
        m->twist += (tw - m->twist) * (kt < 1.0f ? kt : 1.0f);
        m->pitch += (m->pitch_demand - m->pitch) * (kp < 1.0f ? kp : 1.0f);
    }
    ac->mech.twist = m->twist;   /* drawn, and the weapon mounts follow it */
    mech3d_set_aim(&ac->mech,m->pitch,s->aim && s->aim[i].ok?s->aim[i].conv.value:50000);
    {
        const float previous_y = s->units[i].y;
        float kmh, rate, h, spd, top = ac->speed * s->units[i].speed_gain;
        /* the throttle -> speed chain (msim_drive_step: servos +0x44 / +0x24 and the velocity approach, 0x1001a180 /
         * 0x100190d0), the player's rule; reverse (input +0x2f, manoeuvres 8 / 10) only asks the gait code for the
         * reverse sequence (+0x88 = 2, 0x1000b3a0) and the drive turns x -0.5 once that sequence PLAYS (+0x84 == 2,
         * 0x1001a90a), as the player's (glview pl_move): from a run the stride goes run -> walk -> reverse first.
         * Class 4 units take the asked sequence at once (0x1000b3a0: object +0 == 4 -> +0x84 = +0x88); other
         * units without a walk animation never play one (+0x84 stays -1, 0x1000b5a0) - no reverse drive. The
         * throttle itself stays positive. AI mechs get no 12.5% turning creep (that is for object +0x10 != 2, the
         * player); 0x1001f910's 10% is set by ai.c */
        /* the moves: in contact with a mech or a wall in 1/30 s steps, the remainder carried, until MSIM_CONTACT_HOLD
         * steps in a row have touched nothing - the engine's contact responses are per frame and frame-rate dependent
         * (0x1000ba20, 0x1000b5e0), the port takes the 30 fps reference (as the player's, glview pl_locomote); out of
         * contact the frame is one move */
        float rest = dt, sdt;
        /* the frame's vertical move goes into the move test with the horizontal one (engine 0x10019310 -> 0x1000b5e0:
         * one 3D segment; walking it is 0): combat_jets makes it below unless a move was refused - then the 3D
         * impact's vertical move and reflected vertical velocity stand (dy_done, vy3) */
        /* the jets firing (input +0x1d, fuel c[0x30] > 0, state 2: 0x10019310): with the legs turning (input +0xc not 0)
         * or a directional jet held (+0x1e / +0x1f / +0x20 / +0x21) no lift - the vertical acceleration 0 (rising: -g),
         * 0x100196cc..0x10019711; else lift (combat_jets). The flag is combat_unit.jet_forward (combat_jets_dy /
         * combat_jets) */
        int firing = m->jet && s->units[i].jets > 0 && s->units[i].jet_fuel > 0 && !s->units[i].no_jump && !s->units[i].shutdown;
        int jdir = m->jet_side < 0 ? 1 : m->jet_side > 0 ? 2 : m->jet_forward ? 3 : m->jet_back ? 4 : 0;   /* the first of
                                                                               * left, right, forward, back */
        if (!firing || m->turn != 0.0f) jdir = 0;
        s->units[i].jet_forward = firing && (m->turn != 0.0f || jdir);
        float dy_frame = fixed_unit(ac) ? 0.0f : combat_jets_dy(&s->units[i], m->jet, dt), dy_done = 0.0f, vy3 = 0.0f;
        int imp3 = 0, land3 = 0;
        int cm = s->contact_acc && s->contact_hold && s->contact_hold[i] > 0;
        if (cm) s->contact_acc[i] += dt;
        else if (s->contact_acc) s->contact_acc[i] = 0;
        for (;;) {
            int touched = 0;
            if (cm) {
                if (s->contact_acc[i] < 1.0f / 30.0f - 1e-5f) break;
                s->contact_acc[i] -= 1.0f / 30.0f;
                sdt = 1.0f / 30.0f;
            } else sdt = rest;
            /* ONE velocity (engine 0x10019310, +0xf4 / +0xfc), kept here as m->speed along the heading and across[i]
             * across it (+ right): on the ground with the jets not firing it approaches heading x c[0xb] (m->speed by
             * msim_drive_step, across at 1/45 per tick to 0); airborne or with the jets firing it is HELD - the servos
             * run, a turn does not swing it - and only the directional jets' thrust and drag act, on all of it (the
             * player's rule, glview: "Jet terminal speed", "Airborne velocity held"). The port had restarted every
             * grounded frame from the walking speed, so an AI unit's ground thrust never built up */
            int air = s->units[i].y > s->units[i].ground + 1.0f, freev = air || firing;
            float v0 = m->speed, across0 = s->across ? s->across[i] : 0.0f, hd0 = ac->mech.heading;
            float a0 = across0;
            int move_ticks = sdt == dt ? s->fx_delta_ticks : (int)lrintf(sdt * 182.0f);
            int revp = ac->unit_class == 4 ? m->reverse : (s->anim_pl && ac->have_anim && s->anim_pl[i].cur == 2);
            float steer_speed = m->spd_servo;
            const int drive = !(s->units[i].shutdown || s->units[i].immobile);
            if (dos_mech) dos_ai_mech_drive(m, top, revp, drive, move_ticks);
            else msim_drive_step(&m->thr_servo, &m->spd_servo, &m->speed, m->throttle, revp ? -0.5f : 1.0f, top,
                                 drive, m->drive_slow, sdt * 182.0f);
            if (freev) m->speed = v0;
            kmh = fabsf(m->spd_servo) * 0.036f;
            const float turn_input = (dos_mech || dos_air) && s->units[i].offline ? 0.0f : m->turn;
            rate = turn_input / 1024.0f * 90.0f * cosf((kmh < 80.0f ? kmh : 80.0f) * 3.14159265f / 180.0f);   /* by c[0xb] x 6.516 (0x1001a180) */
            int jets_held = m->jet && s->units[i].jets > 0 && !s->units[i].no_jump && !s->units[i].shutdown && s->units[i].jet_fuel >= 0;
            if (jets_held)
                rate = (msim_dos_int ? firing : s->units[i].jet_fuel - sdt * 182.0f > 0) ? m->turn / 1024.0f * 90.0f * 2.0f : 0.0f;   /* the jets held (a
                               * tank, state 2): x2 (0x102473d4) while fuel is left after the burn, else no turn (0x1001a180) */
            if (dos_mech || dos_air) {
                int airborne = s->units[i].y - s->units[i].ground > s->centre_h[i];
                int32_t demand = jets_held ? (int32_t)lrintf(rate * 65536.0f) :
                    airborne || s->units[i].immobile ? 0 : dos_ai_leg_demand(turn_input, steer_speed, dos_air);
                ac->mech.heading = dos_ai_leg_step(&m->dos_leg_rate, demand, hd0, move_ticks);
            } else ac->mech.heading = wrap180(ac->mech.heading + rate * sdt);
            /* DOS applies walking thrust in the old leg direction before publishing the turn. */
            if (dos_mech && !freev && s->across)
                a0 = s->across[i] *= fmaxf(0.0f, 1.0f - sdt * 182.0f / 45.0f);
            if ((freev || dos_mech) && s->across && ac->mech.heading != hd0) {
                float d = (ac->mech.heading - hd0) * 3.14159265f / 180.0f, cd = cosf(d), sd = sinf(d);
                float along = m->speed;
                m->speed = along * cd + a0 * sd; s->across[i] = a0 * cd - along * sd;
            }
            s->units[i].throttle_frac = fabsf(m->thr_servo) > 1.0f ? 1.0f : fabsf(m->thr_servo);   /* walking heat: c[0x13] - 1/64 (0x1001aac8) */
            {   /* the directional jets (0x10019310 / DOS 0x26ba2): v += ticks x (T dir + drag(v)), the drag f = k S + B of
                 * the whole velocity at the start of the step (msim_jet_drag, S the DOS (4 max + min) >> 2 of its x / z):
                 * terminal L = 2.5 x the top speed; world components under 0.0625 cm/tick snap to 0 */
                float dv = 0;
                combat_jets_forward(&s->units[i], jdir != 0, sdt, &dv);
                s->units[i].jet_forward = firing && (m->turn != 0.0f || jdir);   /* the no-lift flag (above) */
                if (dv > 0) {
                    float hh = ac->mech.heading * 3.14159265f / 180.0f, sh = sinf(hh), ch = cosf(hh), ticks = sdt * 182.0f;
                    float ac0 = s->across ? s->across[i] : 0.0f;
                    float vx = (sh * m->speed + ch * ac0) / 182.0f, vz = (ch * m->speed - sh * ac0) / 182.0f;   /* cm/tick */
                    float dx = jdir == 3 ? sh : jdir == 4 ? -sh : jdir == 2 ? ch : -ch;
                    float dz = jdir == 3 ? ch : jdir == 4 ? -ch : jdir == 2 ? -sh : sh;
                    float ax = fabsf(vx), az = fabsf(vz), S = ax > az ? ax + az * 0.25f : az + ax * 0.25f, kq, B, nvx, nvz;
                    msim_jet_drag(s->units[i].jet_ddy, ac->speed, &kq, &B);
                    nvx = vx + dx * dv; nvz = vz + dz * dv;
                    if (S > 1e-7f && (kq != 0 || B != 0)) { float f = kq * S + B; nvx -= vx * f * ticks; nvz -= vz * f * ticks; }
                    if (fabsf(nvx) < 0.0625f) nvx = 0;
                    if (fabsf(nvz) < 0.0625f) nvz = 0;
                    m->speed = (sh * nvx + ch * nvz) * 182.0f;
                    if (s->across) s->across[i] = (ch * nvx - sh * nvz) * 182.0f;
                }
            }
            spd = m->speed;
            if (s->air_speed) s->air_speed[i] = spd;
            h = ac->mech.heading * 3.14159265f / 180.0f;
            {
                float acr = 0.0f;
                if (s->across && s->across[i] != 0.0f) {   /* the velocity across the heading (a contact / impact, the side
                                                             * jets): x (1 - ticks / 45) on the ground with the jets not
                                                             * firing, held otherwise; zero under 0.0625 cm/tick (0x10019310,
                                                             * 0x102473b4 / 0x102473d0), the move by the mean */
                    float kq = sdt * 182.0f / 45.0f, a1 = s->across[i];
                    if (!freev && !dos_mech) s->across[i] *= kq < 1.0f ? 1.0f - kq : 0.0f;
                    acr = 0.5f * (a1 + s->across[i]);
                    if (fabsf(s->across[i]) < 0.0625f * 182.0f) s->across[i] = 0;
                }
                float vx = sinf(h) * spd + cosf(h) * acr;
                float vz = cosf(h) * spd - sinf(h) * acr;
                float dx = vx * sdt, dz = vz * sdt;
                if (dos_mech) {
                    float previous = hd0 * 3.14159265f / 180.0f;
                    dx = dos_ai_travel(sinf(previous) * v0 + cosf(previous) * across0, vx, move_ticks);
                    dz = dos_ai_travel(cosf(previous) * v0 - sinf(previous) * across0, vz, move_ticks);
                }
                float nx = (float)ac->mech.origin[0] + dx;
                float nz = (float)ac->mech.origin[2] + dz;
                if (s->contact_frac) {   /* the sub-cm rest of the last contact projection */
                    nx += s->contact_frac[i][0]; nz += s->contact_frac[i][1];
                    s->contact_frac[i][0] = s->contact_frac[i][1] = 0;
                }
                {   /* mech-mech contact, in 3D (engine 0x1000b5e0 -> 0x1000ba20 spheres, 0x10019310): the unit touched, the
                     * normal from its centre to this one's, the relative speed. On top of it (normal y above 0.7071) with
                     * the feet within 10 m of the terrain: landed - no damage to either, the mover stood on the terrain at its
                     * projection onto the sphere and pushed out of the sphere by the next frame's move; else this one
                     * takes collision damage by the normal (0x1000c160 / 0x1000c1f0: legs from below, head from above x
                     * the tonnage ratio, else arm / torso) on every contact tick - only the mover: the other takes damage
                     * only from its own movement's contacts (0x10019d77) - and a clang once per contact (on_sound -1). Walking or airborne, the move's end is projected onto the r1 + r2 sphere and
                     * it bounces off along the normal at half the relative speed (0x1000ba20 +0xf4 = n x max(1, dv / 2)) -
                     * pressing on, it slides round the other (the port had pushed a walker back 60 cm at -30 % speed). */
                    float x0 = (float)ac->mech.origin[0], z0 = (float)ac->mech.origin[2], ticks = sdt * 182.0f;
                    float ch = s->centre_h ? s->centre_h[i] : 550.0f, air = s->units[i].y > s->units[i].ground + 1.0f;
                    float vy = air ? s->units[i].vy : 0.0f;
                    float p0[3] = {x0, s->units[i].y + ch, z0}, p1[3] = {nx, s->units[i].y + ch + vy * ticks, nz};
                    float n[3], c[3], rr = 0, ov[3], sv[3] = {sinf(h) * spd / 182.0f, vy, cosf(h) * spd / 182.0f};
                    if (dos_mech) {
                        sv[0] += cosf(h) * acr / 182.0f;
                        sv[2] -= sinf(h) * acr / 182.0f;
                    }
                    int hit = collide ? msim_unit_contact(s, i, p0, p1, n, c, &rr, ov) : -2, pushout = 0;
                    /* set down inside the sphere of the unit it landed on (bump_with < 0): this frame's move ends inside it
                     * whatever its direction - the engine's push-out (0x1000ba20 tests only that the end is inside) */
                    if (hit == -2 && collide && s->bump_with && s->bump_with[i] < 0 && msim_unit_inside(s, i, -s->bump_with[i] - 2, p1, n, c, &rr, ov)) {
                        hit = -s->bump_with[i] - 2; pushout = 1;
                    }
                    if (hit != -2) {
                        /* the second try (0x10019a61, DOS 0x27109): the move to the end projected onto the sphere, tested
                         * again - refused by rounding (msim_contact_retest), the velocity is doubled (0x102473d4, DOS
                         * 0x2713b) and the projected end kept (the same object: a unit's id output is 0 both times) */
                        const float vx2 = msim_contact_retest(p0, p1, c, rr) ? 2.0f : 1.0f;
                        touched = 1;
                        /* the engine's speeds (0x1000ba20): it copies the other's z velocity over its own (+0x108) before
                         * 0x1000c160 takes the difference, so the damage speed is |(dvx, dvy)|; the bounce is half of
                         * |(dvx, dvy, the other's vz)|, at least 1 cm/tick */
                        float dvx = sv[0] - ov[0], dvy = sv[1] - ov[1], dv = sqrtf(dvx * dvx + dvy * dvy);
                        float bs = 0.5f * sqrtf(dvx * dvx + dvy * dvy + ov[2] * ov[2]);
                        float py = c[1] + n[1] * rr - ch, hl = sqrtf(n[0] * n[0] + n[2] * n[2]);   /* projected onto its sphere */
                        float gnd = msim_ground(s, c[0] + n[0] * rr, c[2] + n[2] * rr, py + ch);   /* 0x10010080 at the centre */
                        if (getenv("MERCS_CONTACT_TRACE")) fprintf(stderr, "contact %.2fs actor %d -> %d n %.2f %.2f %.2f dv %.2f feet %.0f above %.0f air %d\n", s->now / 1000.0, i, hit, n[0], n[1], n[2], dv, py, py - gnd, (int)air);
                        if (n[1] > 0.70710677f && py - gnd < 1000.0f && py - gnd > -10000.0f) {   /* landed on it (0x10019c4e) */
                            /* the engine: the position projected onto the sphere (0x1000ba20), the feet taken as 1 cm under
                             * the terrain there (local_5c = -1) - so it stands on the terrain at that point, inside the
                             * sphere - vy 0, the velocity n x max(1, dv / 2) across the ground, the contact count cleared;
                             * the next frame's move pushes it out (above) */
                            float gx = c[0] + n[0] * rr, gz = c[2] + n[2] * rr;
                            if (bs < 1.0f) bs = 1.0f;
                            bs *= vx2;
                            (void)hl;
                            ac->mech.origin[0] = (int32_t)lrintf(gx); ac->mech.origin[2] = (int32_t)lrintf(gz);
                            s->units[i].ground = gnd;
                            s->units[i].y = s->units[i].ground; s->units[i].vy = 0;
                            if (s->air_speed) s->air_speed[i] = 0;
                            m->speed = spd = (n[0] * sinf(h) + n[2] * cosf(h)) * bs * 182.0f;   /* along the heading */
                            if (s->bump_with) s->bump_with[i] = -(hit + 2);
                        } else {
                            if (s->collision_damage)   /* every contact tick, the mover only (0x10019d6a -> 0x1000c160) */
                                combat_collision_unit(&s->units[i], dv, n, ac->mech.heading + m->twist, hit == -1 ? s->player_unit.tons : s->units[hit].tons, &s->rng);
                            if (s->bump_with && s->bump_with[i] != hit + 2) {
                                if (s->on_sound && dv > 0.5f) { float p3[3] = {(x0 + c[0]) * 0.5f, s->units[i].y, (z0 + c[2]) * 0.5f}; s->on_sound(s->shot_user, -1, p3); }
                                s->bump_with[i] = hit + 2;
                            }
                            {   /* bounced off / pushed out: to the sphere's surface, moving away along the normal (walking too) */
                                if (bs < 1.0f) bs = 1.0f;
                                bs *= vx2;
                                float rp = air || pushout ? rr + 1.0f : rr;   /* walking: onto the sphere itself (0x1000ba20) */
                                float gx = c[0] + n[0] * rp, gz = c[2] + n[2] * rp;
                                ac->mech.origin[0] = (int32_t)lrintf(gx); ac->mech.origin[2] = (int32_t)lrintf(gz);
                                if (s->contact_frac) { s->contact_frac[i][0] = gx - (float)ac->mech.origin[0]; s->contact_frac[i][1] = gz - (float)ac->mech.origin[2]; }
                                /* the projection is in 3D (0x1000ba20): walking too the centre goes to the sphere's surface,
                                 * lifted by n.y x the penetration (or lowered: back on the ground), and the velocity n x
                                 * max(1, dv / 2) carries n.y up - a small hop when the other's centre is lower */
                                s->units[i].y = c[1] + n[1] * rp - ch;
                                s->units[i].ground = msim_ground(s, gx, gz, s->units[i].y + ch);
                                if (s->units[i].y < s->units[i].ground) s->units[i].y = s->units[i].ground;
                                s->units[i].vy = n[1] * bs;
                                spd = (n[0] * sinf(h) + n[2] * cosf(h)) * bs * 182.0f;   /* along the heading */
                                if (s->air_speed) s->air_speed[i] = spd;
                                if (s->across) s->across[i] = (n[0] * cosf(h) - n[2] * sinf(h)) * bs * 182.0f;   /* and across it */
                                m->speed = spd;   /* the one velocity (msim_step's drive) */
                                if (s->units[i].y <= s->units[i].ground + 1.0f) s->units[i].vy = 0;   /* on the ground */
                            }
                        }
                        nx = (float)ac->mech.origin[0]; nz = (float)ac->mech.origin[2];
                    } else if (s->bump_with) s->bump_with[i] = 0;
                }
                float dy_sub = imp3 ? vy3 * sdt * 182.0f : dt > 0.0f ? dy_frame * sdt / dt : 0.0f;   /* this move's share */
                if (!collide || msim_can_move(s, (float)ac->mech.origin[0], (float)ac->mech.origin[2], nx, nz, s->units[i].y + dy_done, dy_sub, s->centre_h[i], s->radius[i])) {
                    /* airborne too, in 3D (0x10019310: every move) */
                    dy_done += dy_sub;
                    /* the contact count (controller +0xa4, 0x1000b5e0) clears on a free move; a unit that does not move
                     * keeps it (and counts on) */
                    if ((int32_t)lrintf(nx) != ac->mech.origin[0] || (int32_t)lrintf(nz) != ac->mech.origin[2]) s->units[i].blocked = 0;
                    ac->mech.origin[0] = (int32_t)lrintf(nx);
                    ac->mech.origin[2] = (int32_t)lrintf(nz);
                } else {   /* walked into the world (engine 0x10019310 -> 0x1000b5e0): the move cut back to the touching
                            * point and the velocity reflected and cut to a quarter (msim_world_impact) - so pressing on, the
                            * speed stays under the damage threshold; unless harmless (a climbable face, the feet in the
                            * ground window: 0x10019c4e), collision damage at the attempted speed on every contact frame
                            * (0x10019d84 -> 0x1000c3c0 / 0x1000c1f0) and the object walked into takes its share */
                    float wn[3], bx = nx, bz = nz, sp3 = sqrtf(spd * spd + acr * acr) / 182.0f;
                    float sacr = s->across ? s->across[i] : 0.0f;
                    /* the attempted velocity is the frame's end one (0x10019310: v + a t before the move) */
                    float dyi = dy_sub, vyi = dy_sub == 0.0f ? 0.0f : imp3 ? vy3 : dt > 0.0f ? 2.0f * dy_frame / (dt * 182.0f) - s->units[i].vy : s->units[i].vy;
                    int imp = msim_world_impact3(s, (float)ac->mech.origin[0], (float)ac->mech.origin[2], &bx, &bz, s->units[i].y + dy_done, &dyi, s->centre_h[i], s->radius[i],
                                                 ac->mech.heading, &m->speed, &sacr, &vyi);
                    if (dy_sub != 0.0f) { imp3 = 1; vy3 = vyi; land3 = imp & 2; }   /* an airborne move: the 3D impact's (walking stays level) */
                    if (s->air_speed) s->air_speed[i] = m->speed;   /* one velocity (+0xf4..0xfc): the airborne momentum is the reflected one too */
                    dy_done += dyi;
                    if (s->across) s->across[i] = sacr;
                    wn[0] = g_block_n[0]; wn[1] = g_block_n[1]; wn[2] = g_block_n[2];   /* the hit's normal (the second try's when refused) */
                    ac->mech.origin[0] = (int32_t)lrintf(bx); ac->mech.origin[2] = (int32_t)lrintf(bz);
                    if (s->contact_frac) { s->contact_frac[i][0] = bx - (float)ac->mech.origin[0]; s->contact_frac[i][1] = bz - (float)ac->mech.origin[2]; }   /* a wall slide's sub-cm moves */
                    /* the contact the AI reads (+0xa4, 0x10020e00) counts whatever the Collision Damage setting: 0x1000b5e0
                     * adds one for every refused move (0x10010530 hit), a mech or a sphere in the way; a harmless one
                     * clears it */
                    s->units[i].blocked = !(imp & 2);
                    if (!(imp & 2)) {
                        if (s->collision_damage)   /* Combat Variables: a global switch in the engine */
                            combat_collision(&s->units[i], sp3, wn[1], atan2f(-wn[0], -wn[2]) * 57.29578f - ac->mech.heading, &s->rng);
                        msim_impact_damage(s, i, sp3);
                    }
                touched = 1;
                    if (getenv("MERCS_BLOCK_TRACE") && atoi(getenv("MERCS_BLOCK_TRACE")) == i)   /* TEST ONLY */
                        fprintf(stderr, "block %.2fs actor %d at %d,%d by %s n %.2f %.2f %.2f\n", s->now / 1000.0, i, ac->mech.origin[0], ac->mech.origin[2],
                                g_block_what ? g_block_what : "terrain", wn[0], wn[1], wn[2]);
                }
            }
            if (touched && s->contact_hold) s->contact_hold[i] = MSIM_CONTACT_HOLD;
            if (!cm) break;
            if (!touched && --s->contact_hold[i] <= 0) {   /* out of contact: the rest of the frame as one move */
                cm = 0; rest = s->contact_acc[i]; s->contact_acc[i] = 0;
                if (rest <= 1e-5f) break;
            }
        }
        if (fixed_unit(ac)) s->units[i].ground = s->units[i].y;   /* 0x100219e0: no translation, no gravity */
        else {
            float previous_ground = s->units[i].ground;
            s->units[i].ground = msim_ground(s, (float)ac->mech.origin[0], (float)ac->mech.origin[2], s->units[i].y + (s->centre_h ? s->centre_h[i] : 550.0f));
            float y3 = s->units[i].y + dy_done;
            /* DOS chooses vertical acceleration before moving (0x3122a),
             * then samples the ground at the endpoint for landing (0x3171c). */
            if (msim_dos_int)
                combat_jets_dos_motion(&s->units[i], m->jet, dt, &s->rng,
                                       dos_mech ? previous_ground : s->units[i].ground);
            else combat_jets(&s->units[i], m->jet, dt, &s->rng);
            if (imp3 && land3)   /* a harmless impact (a ground-like face, the feet in the window) lands it: 0x10019c4e sets
                                  * the feet's height over the ground to -1, so 0x10019e41 stands it on the ground with the
                                  * touch-down's sound and fall damage at the impact's vertical speed, vy 0 */
                combat_land(&s->units[i], vy3, &s->rng);
            else if (imp3) {   /* refused in 3D: where the impact left it, with the reflected vertical velocity */
                s->units[i].y = y3; s->units[i].vy = vy3; s->units[i].landed_vy = 0;
                if (s->units[i].y <= s->units[i].ground) combat_land(&s->units[i], vy3, &s->rng);
            }
            if (!s->units[i].destroyed) {
                const float pos[3] = {(float)ac->mech.origin[0], s->units[i].y, (float)ac->mech.origin[2]};
                msim_landing_sound(s, pos, s->units[i].landed_vy);
            }
        }
        if (!msim_dos_int) {
            if (m->jet) msim_jet_flames_at(s, &ac->mech, (float)ac->mech.origin[0], s->units[i].y, (float)ac->mech.origin[2], ac->mech.heading);
            msim_jet_audio(s, &ac->mech, &s->units[i], dt * COMBAT_TICKS_PER_S);
        }
        /* Mercs DOS0x318f8 / Win0x100204d6, single-player: after
         * ground/vertical integration class2 publishes bodyY=MGEO
         * centre, hence native baselineY=0. Keep the preceding
         * ground, velocity, landing and RNG updates in their order. */
        if (ac->unit_class == 2) s->units[i].y = 0.0f;
        else if (ac->unit_class == 8 && !s->units[i].body_detached)
            s->units[i].y = class8_altitude(previous_y, s->units[i].y,
                s->centre_h ? s->centre_h[i] : 550.0f, m->throttle,
                msim_dos_int ? &ac->mech.air_pitch : NULL);
        ac->mech.origin[1] = (int32_t)msim_draw_y(s, i);
    }
}

static void pose_actors(msim *s, float dt)
{
    int i;
    /* pose everyone: the gait code (engine 0x1000b3a0) asks for a sequence by the current throttle c[0x13] and the key
     * player (0x1000dec0, anim_player_step) walks the keys toward it - a stopping mech finishes its stride and comes to
     * the standing pose (the old code froze the keys mid-stride whenever the ground speed fell under 1 cm/s) */
    for (i = 0; i < s->actor_count; i++) {
        world_actor *ac = &s->actors[i];
        /* no walk animation (vehicles, turrets, dropships): the rest pose, placed at the unit's position and heading -
         * the model drawn and hit is where the unit is */
        if (s->armed[i]) msim_fall_step(s, i, &ac->mech, s->fx_delta_ticks);
        if (!ac->have_anim) { mech3d_pose(&ac->mech, NULL, 0); continue; }
        /* destroyed (state 4): the mech stands as it was struck (the engine's state 4 runs no gait; DOSBox shows the
         * self-destructed Mad Dog mid-stride - ASSUMPTIONS "Standing wrecks"); only the dead are held */
        if (s->armed[i] && s->units[i].destroyed) continue;
        int held = 0;
        if (s->anim_pl) {
            /* airborne - the feet more than the centre height c[0x33] over the ground (0x10019310 0x10019df2) - or the
             * jets firing with fuel left (0x1001a180 0x1001a688): object +0x80 bit 0 cleared every frame, so the key
             * player holds its key and pose, drops the frame's time and starts no key (no footstep) until it lands; the
             * gait request runs on (as the player's, tools/glview.c). Was: held whenever 1 cm off the ground (ASSUMED) */
            held = s->units[i].jet_on || s->units[i].y - s->units[i].ground > (s->centre_h ? s->centre_h[i] : 550.0f);
            if (held) anim_player_hold(&s->anim_pl[i]);
            /* 0x1000b3a0: c[0x13] over the stop level (1/64) by more than 1/2048 (1/32 of full: 0x3c840001) walks -
             * gait 1 under 1/4 of full, 2 under 3/4, else 3; sequence 0 (walk) below gait 3, 1 (run) at it, 2 (reverse)
             * while reversing (input +0x2f; the AI's throttle stays positive), the gait then at most 2; at or under it
             * the request is "stop" (-1, gait 0: 0x1000b350) */
            const ai_mind *m = s->minds ? &s->minds[i] : NULL;
            /* DOS 0x269b4 publishes the gait request after the preceding
             * physics pass. The animation sees that request this frame. */
            float fr = m ? fabsf(msim_dos_int ? m->dos_gait_throttle : m->thr_servo) : 0.0f;
            int req = -1, gait = 0, ev;
            int rate = ac->mech.anim_rate > 0 ? ac->mech.anim_rate : 70;   /* the TSK key time */
            if (m && fr > 1.0f / 32.0f) {
                gait = fr < 0.25f ? 1 : fr < 0.75f ? 2 : 3;
                req = gait == 3 ? 1 : 0;
                if (s->anim_pl[i].cur == 2 && gait > 2) gait = 2;
                if (m->reverse) req = 2;
            }
            /* DOS 0x22065 advances the keys by the change in the whole-tick clock. */
            float gait_ticks = msim_dos_int ? (float)s->fx_delta_ticks : dt * 182.0f;
            ev = anim_player_step(&ac->anim, &s->anim_pl[i], req, gait, rate, gait_ticks);
            if ((ev & ANIM_EV_STEP) && !s->units[i].destroyed) {
                /* DOS 0x26930 substitutes NONFOOT for the non-player ASND. */
                if (msim_dos_int) s->units[i].footstep_sound = MERCS_SOUND_FOOTSTEP_OTHER;
                else if (s->on_sound) {
                    const float pos[3] = {(float)ac->mech.origin[0], s->units[i].y, (float)ac->mech.origin[2]};
                    s->on_sound(s->shot_user, MERCS_SOUND_FOOTSTEP_OTHER, pos);
                }
            }
            /* a key flagged 0x10 (object +0x80 bit 1): the drive servo's T becomes 90.5 ticks for good (0x1001a180) */
            if ((ev & ANIM_EV_SLOW) && m && fabsf(m->speed) > 1.0f) s->minds[i].drive_slow = 1;
            ac->t = s->anim_pl[i].t;
        }
        if (getenv("MERCS_ANIM_TRACE") && i == atoi(getenv("MERCS_ANIM_TRACE")))   /* tests: one actor every step */
            fprintf(stderr, "anim %.2fs actor %d held %d vy %.2f fuel %.0f jet %d y %.0f ground %.0f throttle %.2f key %.2f (seq %d)\n", s->now / 1000.0, i, held, s->units[i].vy, s->units[i].jet_fuel, s->minds ? s->minds[i].jet : -1, s->units[i].y, s->units[i].ground, s->minds ? s->minds[i].thr_servo : 0.0f, ac->t, s->anim_pl ? s->anim_pl[i].cur : -1);
        ac->mech.pose_off = s->anim_pl && !getenv("MERCS_NO_POSE_OFF") ? s->anim_pl[i].off : NULL;   /* the carried offset (anim_player_step; TEST: MW2_NO_POSE_OFF) */
        mech3d_pose(&ac->mech, &ac->anim, ac->t);
    }
}

void msim_step(msim *s, int32_t dt_ms)
{
    if (dt_ms <= 0) return;   /* a sub-millisecond frame: its time is carried to the next one (glview sim_ms) */
    if (s->world_rebuild && s->world) { s->world_rebuild = 0; msim_set_world(s, s->world); }
    mtbl_world w;
    float dt = (float)dt_ms / 1000.0f;
    int i;
    w = (mtbl_world){.user = s, .targets = cb_targets, .finished = cb_finished,
                     .started = cb_started, .resolved = s->dos_end ? cb_dos_resolved : NULL};
    /* Preserve sub-tick time by taking the difference of the accumulated
     * clock across this frame. DOS timers and the FX interface use that delta. */
    s->fx_delta_ticks = msim_fx_ticks_for_step(s, dt_ms);
    s->now += dt_ms;
    const int32_t now_tick = msim_ticks_at(s->now);
    if (!msim_dos_int && s->paths && s->world) paths_step(s);
    if (s->player_vertical && !s->player_unit.body_detached) {   /* tools without their own player physics: stand the player on the terrain */
        int was_wreck = s->player_unit.destroyed && !s->player_unit.intact_out;
        s->player_unit.ground = msim_ground(s, s->player[0], s->player[2], s->player_unit.y + s->player_centre_h);
        if (msim_dos_int) {
            s->player_unit.offline = s->now - dt_ms < s->player_online_at && !getenv("MERCS_NO_STARTUP");
            combat_jets_dos_motion(&s->player_unit, s->player_jet_input, dt, &s->rng, s->player_unit.ground);
        } else combat_jets(&s->player_unit, 0, dt, &s->rng);
        if (msim_dos_int && !s->player_unit.destroyed) {
            const float pos[3] = {s->player[0], s->player_unit.y, s->player[2]};
            msim_landing_sound(s, pos, s->player_unit.landed_vy);
        }
        if (was_wreck && s->player_unit.landed_vy < -0x56276 / 65536.0f) msim_break_wreck(s, -1);
        if (s->pl_mech_ok) {
            s->pl_mech.origin[0] = (int32_t)s->player[0]; s->pl_mech.origin[2] = (int32_t)s->player[2];
            s->pl_mech.heading = s->player_facing;
            msim_fall_step(s, -1, &s->pl_mech, s->fx_delta_ticks);
        }
    }
    if (msim_dos_int) {
        /* DOS 0x1c6b6 runs every physics callback (0x2e4f4) before
         * 0x1c6c0 tests projectiles and 0x1c6cf runs the controllers. */
        for (i = 0; s->minds && s->ai_ok && i < s->actor_count; ++i) {
            if (!s->armed[i]) continue;
            if (s->units[i].destroyed) actor_wreck_motion(s, i, dt);
            else actor_motion_step(s, i, dt_ms, dt, NULL);
        }
        pose_actors(s, dt);
        collision_lods(s);
    }
    combat_step(s, dt);
    if (getenv("MERCS_TEST_FALLSIM")) {   /* TEST ONLY: units (the player -1, wrecks too) under every type 5 surface at their x, z,
                                         * every 0.25 s: "FALLSIM t= unit= skel [WRECK] x= z= y= vy= ground= floor=lo..hi" */
        static int32_t fl_t = -100000;
        int q, d4;
        if (s->now < fl_t || s->now - fl_t >= 250) {
            fl_t = s->now;
            for (q = -1; q < s->actor_count; q++) {
                const combat_unit *u = q < 0 ? &s->player_unit : &s->units[q];
                float x = q < 0 ? s->player[0] : (float)s->actors[q].mech.origin[0], z = q < 0 ? s->player[2] : (float)s->actors[q].mech.origin[2];
                float lo = 0, hi = 0, l2, h2;
                int nf = 0;
                if (q >= 0 && (!s->armed[q] || fixed_unit(&s->actors[q]))) continue;
                for (d4 = 0; d4 < 5; d4++)   /* (and 3 cm round it: a point in a quadtree seam has no polygon) */
                    if (test_floor(s, x + (d4 == 1 ? 3.0f : d4 == 2 ? -3.0f : 0.0f), z + (d4 == 3 ? 3.0f : d4 == 4 ? -3.0f : 0.0f), &l2, &h2)) {
                        if (!nf || l2 < lo) lo = l2;
                        if (!nf || h2 > hi) hi = h2;
                        nf++;
                    }
                if (nf && u->y < lo - 300.0f)
                    fprintf(stderr, "FALLSIM t=%.2f unit=%d %s%s x=%.0f z=%.0f y=%.0f vy=%.2f ground=%.0f floor=%.0f..%.0f\n", s->now / 1000.0, q,
                            q < 0 ? s->player_skel : s->actors[q].skel, u->destroyed ? " WRECK" : "", x, z, u->y, u->vy, u->ground, lo, hi);
            }
        }
    }
    wrecks(s, dt_ms);
    blow_offs(s);   /* locations destroyed since the last step: their parts fly */
    if (!msim_dos_int) debris_step(s, (float)dt_ms * 0.182f);
    /* Original main loop updates the singleton before the AI callback.
     * A nuclear order below therefore starts damage on the next step. */
    if (!msim_dos_int) {
        nuclear_step(s, s->fx_delta_ticks);
        unit_messages(s);
        if (s->minds && s->ai_ok && s->seen_node) {
            int batch = (int)(dt * 182.0f + 0.5f);
            for (int t = 0; t < s->logic.table_count; t++) {
                world_actor *l = group_leader(s, t);
                int li = l ? (int)(l - s->actors) : -1, cur = s->logic.current[t];
                if (li < 0 || (l->friendly && t == s->player_table) || !s->armed[li] || s->units[li].destroyed) continue;
                if (s->seen_node[li] != cur) continue;
                int instant = cur >= 0 && s->logic.tables[t].nodes[cur].kind == MTBL_K_INSTANT;
                int count = instant || batch < 1 ? 1 : batch;
                for (int k = 0; k < count; k++) node_assign(s, t, li);
            }
        }
        if (s->on_presentation) s->on_presentation(s->shot_user, s->fx_delta_ticks);
        mtbl_logic_step(&s->logic, s->now, &w);
        mission_end_step(s, s->now - dt_ms);
    }

    /* AI (src/ai.c): every unit runs its AIT programs; the group's mission order picks the
     * order program (mapping assumed: destroy -> DESTROY, reach -> RECON, leave -> LEAVE,
     * otherwise DEFEND), leader or follower version. */
    if (s->star_post && s->minds && s->engage && s->cmd) group_assign(s, s->player_table, -1, s->star_post - 2);   /* the player leads: its tick */
    s->star_post = 0;
    for (i = 0; s->minds && s->ai_ok && i < s->actor_count; i++) {
        if (!s->armed[i] || s->units[i].destroyed) ai_release_flank(&s->minds[i]);
    }
    for (i = 0; s->minds && s->ai_ok && i < s->actor_count; i++) {
        world_actor *ac = &s->actors[i];
        ai_mind *m = &s->minds[i];
        const int dos_turret = msim_dos_int && ac->unit_class == 3;
        const int dos_aim = (msim_dos_int && ac->unit_class == 1) || dos_aircraft(ac->unit_class) || dos_turret;
        const float prior_turn = m->turn, prior_throttle = m->throttle;
        const int prior_reverse = m->reverse, prior_jet = m->jet;
        ai_view v;
        int cur = (unsigned)ac->table < (unsigned)s->logic.table_count ? s->logic.current[ac->table] : -1;
        world_actor *l = group_leader(s, ac->table);
        float dx, dz;
        int enemy_who = -1, in_star = ac->friendly && ac->table == s->player_table && !s->player_unit.destroyed;
        if (!msim_dos_int) actor_wreck_motion(s, i, dt);
        if (!s->armed[i] || s->units[i].destroyed) continue;
        if (msim_dos_int && !dos_turret) dos_actor_weapons(s, i);   /* 0x3210a before 0x3216b */
        /* DOS 0x2b071 allocates an order during its leader's callback.
         * Later actors can consume it in this frame in unit index order. */
        if (msim_dos_int && l == ac && !in_star && s->seen_node && s->seen_node[i] == cur)
            node_assign(s, ac->table, i);
        if (l == ac && m->event_cond == 7) {   /* the leader's tick: its posted sighting (0x10011c50 -> 0x10014ba0) */
            group_assign(s, ac->table, i, m->event_who);
            m->event_cond = 0;
        }
        if (!msim_dos_int) publish_actor_order(s, i, cur, in_star);
        memset(&v, 0, sizeof v);
        v.now_tick = now_tick;
        v.delta_ticks = s->fx_delta_ticks;
        v.heading = ac->mech.heading;
        v.heat = s->units[i].heat;
        v.range_c = ac->ai_range[0]; v.range_a = ac->ai_range[1]; v.range_b = ac->ai_range[2];   /* GPS (engine 0x10012000) */
        v.skill = ac->ai_skill;
        v.twist_limit = s->twist_limit ? s->twist_limit[i] : 90.0f;
        v.self_x = (float)ac->mech.origin[0]; v.self_z = (float)ac->mech.origin[2];
        /* A player projectile records its victim on impact. DOS control-2
         * AI finds other attackers through its AIT rules (0x2b0c8). An
         * opponent selecting this unit as its target cannot wake it by itself. */
        if (s->ai_focus && s->ai_who && !(s->cmd && s->cmd[i]) && !(in_star ? cur >= 0 && s->logic.tables[ac->table].nodes[cur].lock == 2 : (m->lock_bits & 1))) {
            int self_al = ac->friendly ? 0 : ac->alliance, att = -2, q3;
            if (self_al != 0 && s->player_victim == i && !s->player_unit.destroyed) att = -1;
            for (q3 = 0; !msim_dos_int && q3 < s->actor_count && att == -2; q3++) {
                int al = s->actors[q3].friendly ? 0 : s->actors[q3].alliance;
                if (q3 != i && s->armed[q3] && !s->units[q3].destroyed && s->ai_who[q3] == i && al != self_al) att = q3;
            }
            if (att != -2 && s->ai_focus[i] != att) { s->ai_focus[i] = att; m->prev_state = m->state; m->state = AI_TARGET; m->target = 1; ai_wake(s, i); }
        }
        if (s->ai_focus && s->ai_focus[i] >= 0 && (!s->armed[s->ai_focus[i]] || s->units[s->ai_focus[i]].destroyed)) s->ai_focus[i] = -2;
        if (s->ai_focus && s->ai_focus[i] == -1 && s->player_unit.destroyed) s->ai_focus[i] = -2;
        {
            float ex = 0, ez = 0, ey = 0, ef = 0, eh = 0;
            int who = -1;
            v.has_enemy = pick_enemy(s, i, &ex, &ez, &ey, &ef, &eh, &who);
            enemy_who = v.has_enemy ? who : -1;
            v.enemy_is_player = v.has_enemy && who == -1;
            m->targets_player = v.enemy_is_player;
            v.enemy_x = ex; v.enemy_z = ez; v.enemy_heading = ef; v.enemy_height = ey - s->units[i].ground;   /* against my own height above my ground */
        }
        if (s->provoked && s->provoked[i] > 0) {   /* MW2_PROVOKE=1 only (a port option, off by default) */
            ai_mind *pm = &s->minds[i];
            v.provoked = 1; s->provoked[i] -= dt;
            /* turn on the attacker: the engine's provoked mechs take the attacker as their target and attack (0x10014110
             * marks the attacker attacking; 0x10012de0 picks it) - whatever their program was doing */
            if (pm->state != AI_TARGET && pm->state != AI_ATTACK) { pm->prev_state = pm->state; pm->state = AI_ATTACK; pm->target = 1; }
        }
        {   /* condition references and the manoeuvre tests (see ai.h) */
            int c7 = c7_pick(s, i, &v.c7_nearest);
            v.c7_ok = c7 != -2;
            m->post_who = c7;
            v.commanded = (s->cmd && s->cmd[i] != 0) || m->lock_bits;
            v.unit_led = !in_star;
            if (m->nav_ok) {
                float nx = m->nav_x - (float)ac->mech.origin[0], nz = m->nav_z - (float)ac->mech.origin[2];
                v.navref_ok = 1; v.navref_radius = 3000.0f;
                ai_horizontal_geometry(nx, nz, &v.navref_dist, &v.navref_bearing);
            }
            if (l && l != ac) {
                float lx = (float)l->mech.origin[0] - (float)ac->mech.origin[0], lz = (float)l->mech.origin[2] - (float)ac->mech.origin[2];
                v.leader_ok = 1; v.leader_dist = sqrtf(lx * lx + lz * lz);
            } else if (in_star) {
                float lx = s->player[0] - (float)ac->mech.origin[0], lz = s->player[2] - (float)ac->mech.origin[2];
                v.leader_ok = 1; v.leader_dist = sqrtf(lx * lx + lz * lz);
            }
            v.contact = (s->bump_with && s->bump_with[i] > 0) || s->units[i].blocked;   /* controller +0xa4 (cleared on landing on a unit) */
            v.out_of_weapons = combat_out_of_weapons(&s->units[i]);                  /* 0x10020880 */
            v.moving = ac->speed > 0 && !fixed_unit(ac);   /* controller +0x88: the top speed (0x10041410; 0 for turrets, 0x100219c9) */
        }
        v.can_jump = s->units[i].jets > 0 && !s->units[i].no_jump && s->units[i].jet_fuel > 5.0f;
        v.jet_fuel = s->units[i].jet_fuel;
        v.height = s->units[i].y - s->units[i].ground;   /* above the terrain (ai.h): y is absolute - on raised ground the
                                                          * jump manoeuvres never saw a landing */
        v.pilot_level = ac->ai_level < 1 ? 1 : ac->ai_level > 6 ? 6 : ac->ai_level;   /* Mercs DOS 0x37601: saturate 1..6 */
        v.unit_class = ac->unit_class;
        if (dos_aim && ac->ai_gps6 < sizeof dos_ai_fire_profile / sizeof dos_ai_fire_profile[0]) {
            v.dos_standoff_cm = dos_ai_fire_profile[ac->ai_gps6].standoff_cm;
            v.dos_lead_fire = dos_ai_fire_profile[ac->ai_gps6].lead;
            v.dos_standard_fire = !v.dos_lead_fire;
            v.dos_body_pitch = (float)ac->mech.air_pitch / 65536.0f;
        }
        v.charge_flee_threshold = ai_mercs_gps5_threshold(ac->ai_gps5, 0);
        v.weapon_range = combat_max_range(&s->units[i]);
        v.is_leader = ac->leader;
        ai_enemy_geometry(&v);
        /* elevation between the unit origins (the pitch demand, 0x100231a0 -> 0x100135d0) */
        v.enemy_elev = atan2f(v.enemy_height + s->units[i].ground - s->units[i].y, v.enemy_dist > 1.0f ? v.enemy_dist : 1.0f) * 180.0f / 3.14159265f;
        {   /* the player's star (engine: the player leads it; "my leader" 0x2201 = the player) and its orders */
            int star = in_star;
            int c = s->cmd ? s->cmd[i] : 0, t = s->cmd_target ? s->cmd_target[i] : -1;
            if (star && s->mate_target) {
                /* condition 6 (0x10013090): the mate's target is destroyed -> "Point N reports target destroyed"
                 * (message 5) for units the player leads. A commanded attacker then leaves its state through the
                 * exit hook 0x10013680: message 10 ("task complete") only if it was still closing (state 2), and
                 * either way it goes back to the formation (action 3 pop / the rule's state 5) - still commanded
                 * (+0x152 & 3 is never cleared there), so it picks no targets of its own until Engage at Will. */
                int mt = s->mate_target[i];
                if (command_target_destroyed(s, mt)) {
                    msim_order_message(s, star_point(s, i), 5);
                    if (c == MSIM_CMD_ATTACK && mt == t) {
                        if (m->state == AI_TARGET) msim_order_message(s, star_point(s, i), 10);
                        s->cmd[i] = c = MSIM_CMD_JOIN; s->cmd_target[i] = t = -1;
                        m->state = AI_FOLLOW; m->target = 0; m->tgt = -2; m->node_tgt = 0x20000;
                    } else if (!c && (m->state == AI_TARGET || m->state == AI_ATTACK)) { m->state = AI_FOLLOW; m->target = 0; }
                    s->mate_target[i] = -1;
                }
                if (c == MSIM_CMD_ATTACK && command_target_destroyed(s, t)) {   /* killed by someone else */
                    if (m->state == AI_TARGET) msim_order_message(s, star_point(s, i), 10);
                    s->cmd[i] = c = MSIM_CMD_JOIN; s->cmd_target[i] = t = -1;
                    m->state = AI_FOLLOW; m->target = 0; m->tgt = -2; m->node_tgt = 0x20000;
                }
                if (c == MSIM_CMD_DEFEND && command_target_destroyed(s, t) && s->defend_leg &&
                    s->defend_leg[i] < 4) {
                    /* the defended mech died before the first patrol point was reached: message 10 (exit hook, state 7,
                     * target flag 4) and back to the formation; after that the mate keeps patrolling the wreck */
                    msim_order_message(s, star_point(s, i), 10);
                    s->cmd[i] = c = MSIM_CMD_JOIN; s->cmd_target[i] = t = -1;
                    m->state = AI_FOLLOW; m->target = 0; m->tgt = -2; m->node_tgt = 0x20000;
                }
            }
            if (star && c) {
                /* a commanded mate keeps its task: the target choice is off (condition 7, 0x10012fd0, returns 0 while +0x152 & 3) */
                if (c == MSIM_CMD_ATTACK) {
                    float p[3], r;
                    v.has_enemy = task_pos(s, command_code(t), p, &r);
                    if (v.has_enemy) {
                        v.enemy_x = p[0]; v.enemy_z = p[2]; v.enemy_height = p[1] - s->units[i].ground;
                        v.enemy_heading = t >= 0 ? s->actors[t].mech.heading : 0;
                        enemy_who = t >= 0 ? t : -3;
                        if (m->state != AI_TARGET && m->state != AI_ATTACK) { m->state = AI_TARGET; m->target = 1; }
                    }
                } else v.has_enemy = 0;
                ai_enemy_geometry(&v);
            }
            if (star && (c == MSIM_CMD_DEFEND || c == MSIM_CMD_DISENGAGE)) {
                float tx = 0, tz = 0, r = 10000.0f;
                int ok = 0;
                if (c == MSIM_CMD_DEFEND && command_code(t) && s->defend_leg) {
                    /* engine 0x10013f00: four 30 m patrol points at x - R, z - R, x + R, z + R round the defended mech, R
                     * = its reference range (0x10013450: a unit 100 m); the goal is the first own point in the nav table;
                     * DEFLT state 7 re-enters on reaching it (cond 3, ref 0x2a; ref2 0x40 = the mech), every other point
                     * deleted and four more made round the mech's new position (guard_drop / guard_enter). No engagement:
                     * condition 7 is blocked while commanded and the group assignment skips commanded units */
                    if (m->guard_n == 0 && m->state == AI_PATROL) guard_enter(s, m, command_code(t));
                    if (m->guard_n > 0) { tx = m->guard[0][0]; tz = m->guard[0][1]; r = 3000.0f; ok = 1; }
                }
                if (c == MSIM_CMD_DISENGAGE) {
                    float p[3];
                    ok = task_pos(s, command_code(t), p, &r);
                    if (ok) { tx = p[0]; tz = p[2]; }
                }
                if (ok) {
                    dx = tx - (float)ac->mech.origin[0]; dz = tz - (float)ac->mech.origin[2];
                    v.has_goal = 1; v.goal_radius = r;
                    ai_horizontal_geometry(dx, dz, &v.goal_dist, &v.goal_bearing);
                }
            } else if (star && c != MSIM_CMD_ATTACK && c != MSIM_CMD_SHUTDOWN) {
                /* follow the player: the formation slot relative to the player's facing */
                float h = s->player_facing * 3.14159265f / 180.0f;
                float sx = s->player[0] + cosf(h) * ac->form_x + sinf(h) * ac->form_z;
                float sz = s->player[2] - sinf(h) * ac->form_x + cosf(h) * ac->form_z;
                dx = sx - (float)ac->mech.origin[0]; dz = sz - (float)ac->mech.origin[2];
                v.has_goal = 1; v.goal_radius = 3000.0f;   /* formation slots are 30 m nav points (0x1001cab0) */
                ai_horizontal_geometry(dx, dz, &v.goal_dist, &v.goal_bearing);
                if (m->state == AI_IDLE || m->state == AI_PATROL) m->state = AI_FOLLOW;
                l = NULL;                                  /* the leader is the player, not an actor */
            }
            if (star) goto star_done;
        }
        if (!ac->leader && l && l != ac) {
            /* follower: its formation slot behind the leader */
            float h = l->mech.heading * 3.14159265f / 180.0f;
            float sx = (float)l->mech.origin[0] + cosf(h) * ac->form_x + sinf(h) * ac->form_z;
            float sz = (float)l->mech.origin[2] - sinf(h) * ac->form_x + cosf(h) * ac->form_z;
            dx = sx - (float)ac->mech.origin[0]; dz = sz - (float)ac->mech.origin[2];
            v.has_goal = 1; v.goal_radius = 3000.0f;   /* formation slots are 30 m nav points (0x1001cab0) */
            ai_horizontal_geometry(dx, dz, &v.goal_dist, &v.goal_bearing);
            if (m->state == AI_IDLE || (m->state == AI_PATROL && !m->node_tgt)) m->state = AI_FOLLOW;   /* (a node's guard: kept) */
        } else if (cur >= 0) {
            const mtbl_node *n = &s->logic.tables[ac->table].nodes[cur];
            float tx, tz, r;
            if (strcasecmp(n->target, "UserStar") == 0 && !s->player_unit.destroyed) {
                /* attack order: the goal is the player */
                v.has_goal = 1; v.goal_radius = 10000.0f; v.goal_dist = v.enemy_dist; v.goal_bearing = v.enemy_bearing;
            } else if (target_pos(s, n->target, &tx, &tz, &r) == 0) {
                dx = tx - (float)ac->mech.origin[0]; dz = tz - (float)ac->mech.origin[2];
                v.has_goal = 1; v.goal_radius = r;
                ai_horizontal_geometry(dx, dz, &v.goal_dist, &v.goal_bearing);
            }
        }
        if (m->node_tgt && (m->state == AI_PATROL || (m->state == AI_GODIRECT && !m->to_navref && !m->target))) {
            /* a node task's goal +0x14c (0x10014ba0): patrol (kind 4) heads for its first own 30 m point (0x10013f00), go to
             * (0x100) for the target itself within 0x10013450's range (a nav point's radius, else 100 m) - the movement of
             * states 6-8 (0x100130f0: throttle 0x100134c0 by that range, steering 0x10013600) */
            float p[3], r = 3000.0f;
            int ok = 0;
            if (m->state == AI_PATROL && m->guard_n > 0) { p[0] = m->guard[0][0]; p[2] = m->guard[0][1]; ok = 1; }
            else if (m->state == AI_GODIRECT) ok = task_pos(s, m->node_tgt, p, &r);
            if (ok) {
                dx = p[0] - (float)ac->mech.origin[0]; dz = p[2] - (float)ac->mech.origin[2];
                v.has_goal = 1; v.goal_radius = r;
                ai_horizontal_geometry(dx, dz, &v.goal_dist, &v.goal_bearing);
            }
        }
    star_done:
        if (v.has_enemy && enemy_who >= -1)
            v.flank_slots = enemy_who == -1 ? s->player_flank_slots : s->minds[enemy_who].incoming_flank_slots;
        if ((v.dos_standard_fire || v.dos_lead_fire) && v.has_enemy) {
            /* DOS's cached firing elevation is measured from the body
             * center (0x350fc / 0x354cf), including for a fixed target point. */
            float center = s->centre_h ? s->centre_h[i] : 550.0f;
            float delta[3] = {v.enemy_x - v.self_x,
                v.enemy_height + s->units[i].ground - s->units[i].y - center, v.enemy_z - v.self_z};
            int moving_target = enemy_who >= -1 && msim_lock_delta(s, i, enemy_who, delta);
            v.enemy_elev = (float)bwd_angle_atan2((int32_t)delta[1], (int32_t)v.enemy_dist) / 65536.0f;
            if (v.dos_lead_fire) dos_lead_aim(s, i, moving_target ? enemy_who : -2, delta, &v);
        }
        v.speed_kmh = fabsf(m->speed) * 0.036f;   /* actual speed */
        if (s->powered_down && s->powered_down[i] && m->state == AI_REST) {
            /* A unit resting under a hold node (state 10) keeps its senses: its rules run, so a sighting is posted to
             * its leader, whose group assignment (DOS 0x2dc1c: members in any state but 2 / 3, powered down included)
             * wakes the member it picks. Until its state changes it stays powered down - no movement or fire. DOSBox
             * IVA3SCN1: the Mongoose (table 3: start -> hold, nothing after) heads for the player from the first
             * seconds, 345 m off; the port's sat powered down for the whole mission, as every held star did. */
            ai_step(&s->ai, m, &v, dt);
            if (m->state != AI_REST && m->state != AI_SHUTDOWN) ai_wake(s, i);
            else { m->throttle = 0; m->turn = 0; m->wants_fire = 0; m->jet = 0; m->jet_forward = 0; m->jet_back = 0; m->jet_side = 0; }
        }
        else if (s->powered_down && s->powered_down[i]) { m->throttle = 0; m->turn = 0; m->wants_fire = 0; }   /* shut down: no rules run */
        else {
            ai_step(&s->ai, m, &v, dt);
            if (m->entered) {   /* 0x10013e00: the exit (0x10013680 cases 5 / 7 -> 0x10013e90) and the entry (0x10013790 case 7
                                 * -> 0x10013f00 round the target +0x14e: a node's guard target, a Defend order's mech) */
                int c = s->cmd ? s->cmd[i] : 0, t = s->cmd_target ? s->cmd_target[i] : -1;
                if (m->entered_from == AI_FOLLOW || m->entered_from == AI_PATROL) guard_drop(m);
                if (m->state == AI_PATROL) {
                    if (in_star && c == MSIM_CMD_DEFEND && command_code(t)) {
                        if (m->entered_from == AI_PATROL && s->defend_leg) s->defend_leg[i] |= 4;   /* a patrol point reached */
                        guard_enter(s, m, command_code(t));
                    }
                    else if (!in_star && m->node_tgt) guard_enter(s, m, m->node_tgt);
                }
            }
        }
        if (msim_dos_int && !s->units[i].offline && !s->units[i].shutdown && !fixed_unit(ac) &&
            !(s->powered_down && s->powered_down[i])) {
            if (m->rule_fired) m->jet = prior_jet;
            else if (m->state == AI_AVOID || m->state == AI_TARGET ||
                     (m->state >= AI_FLEE && m->state <= AI_REST)) {
                const float center = s->centre_h ? s->centre_h[i] : 550.0f;
                m->jet = dos_landing_jet(&s->units[i], s->units[i].y + center, prior_jet);
            }
        }
        if (getenv("MERCS_TEST_HOLD_ACTOR") && atoi(getenv("MERCS_TEST_HOLD_ACTOR")) == i) {   /* TEST hook: this unit stands still
                                                                                               * (no walking, turning, jets, dodges or fire) */
            m->throttle = 0; m->turn = 0; m->jet = 0; m->jet_forward = 0; m->jet_back = 0; m->jet_side = 0; m->wants_fire = 0; m->reverse = 0;
        }
        if (s->sd_at && m->self_destruct) {
            /* input +0x43 (manoeuvre 6's charge ended within 20 m, 0x1001fb90). 3D editions (0x1001a180): taken only with
             * the mech up (controller state 2) and cleared: state 7 with a deadline 0x16a ticks on - no fire meanwhile
             * (0x100437a0 runs in state 2 only; it has no weapons left anyway), the AI and the legs carry on; then
             * 0x100174f0(c, 0). The DOS game (0x27785 -> 0x265f0; its charge 0x2d4a0) destroys it at once. No message
             * or sound for an AI unit (message 4 is the player's) */
            int up = !s->units[i].shutdown && !(s->online_at && s->now < s->online_at[i]);
            if (s->log && (s->sd_at_once || (up && !s->sd_at[i]))) {
                char line[128];
                snprintf(line, sizeof line, "%6.1fs %s (%s) self-destruct (input +0x43)", (double)s->now / 1000.0, ac->name, ac->group);
                s->log(s->log_user, line);
            }
            if (s->sd_at_once) { m->self_destruct = 0; self_destruct(s, i); }
            else if (up) { m->self_destruct = 0; if (!s->sd_at[i]) s->sd_at[i] = s->now + 0x16a * 1000 / 182; }
        }
        if (s->sd_at && s->sd_at[i] && s->now > s->sd_at[i]) { s->sd_at[i] = 0; self_destruct(s, i); }
        if (s->ai_who) s->ai_who[i] = m->state == AI_ATTACK && v.has_enemy ? enemy_who : -2;
        if (s->cmd && s->cmd[i] == MSIM_CMD_SHUTDOWN) {
            m->state = AI_SHUTDOWN; m->throttle = 0; m->turn = 0; m->wants_fire = 0; m->target = 0;
            ai_release_flank(m);
        }
        if (msim_dos_int) {
            if (s->avoid_turn && s->avoid_side && !m->rule_fired && !s->units[i].offline && !s->units[i].shutdown &&
                (m->state == AI_TARGET || (m->state >= AI_FLEE && m->state <= AI_GODIRECT))) {
                float bearing = m->state == AI_TARGET ? v.enemy_bearing : v.has_goal ? v.goal_bearing : ac->mech.heading;
                if (m->state == AI_GODIRECT && m->to_navref && v.navref_ok) bearing = v.navref_bearing;
                dos_avoid_obstacles(s, i, m, bearing, prior_turn, prior_throttle, prior_reverse);
            }
            /* DOS 0x3210a consumes the previous input, then 0x3216b runs
             * the AI and sets the fire input for the next controller pass. */
            float from[3] = {v.self_x, s->units[i].y + s->height[i] * 0.7f, v.self_z};
            float aim_y = v.enemy_height + s->units[i].ground;
            if (enemy_who == -1) aim_y += fallback_player_combat_height * 0.55f;
            else if (enemy_who >= 0) aim_y += s->height[enemy_who] * 0.55f;
            const float aim[3] = {v.enemy_x, aim_y, v.enemy_z};
            ai_fire_input(s, i, v.has_enemy, enemy_who, v.enemy_dist, from, aim);
            if (dos_turret && !s->units[i].offline) dos_actor_weapons(s, i);   /* 0x3a572 before 0x3a588 */
            if (dos_aircraft(ac->unit_class))
                ac->mech.air_roll = dos_aircraft_roll(ac->mech.air_roll, m->turn);
            dos_footstep(s, i);
            dos_jet_controller(s, &s->units[i], m->jet, &ac->mech);
            combat_tick_heat(&s->units[i], dt, (float)s->fx_delta_ticks);
            if (s->units[i].offline || s->units[i].shutdown) {
                /* DOS 0x32a92 clears throttle on the powered-down callback.
                 * Mech and aircraft steering survive for the next AI pass at 0x2c308,
                 * and the aim servos keep their inputs until physics resumes. */
                m->throttle = 0;
                if (ac->unit_class != 1 && !dos_aircraft(ac->unit_class))
                    m->turn = m->twist_demand = m->pitch_demand = 0;
                m->jet = m->jet_forward = m->jet_back = m->jet_side = m->wants_fire = 0;
                s->units[i].ai_trigger = 0;
            }
            if (s->online_at && s->units[i].restarted) {
                s->online_at[i] = startup_online_at(s, startup_delay(s));
                unit_startup_sound(s, i);
            }
        }
        /* action 4 (0x100141e0 -> 0x10014270): (condition, the pick) to the leader - itself when it leads - if it has none
         * pending; the player's star posts to the player (its assignment runs at the top of the next step) */
        if (m->post_cond && in_star) { if (!s->star_post) s->star_post = m->post_who + 2; }
        else if (m->post_cond) {
            ai_mind *lm = l ? &s->minds[l - s->actors] : m;
            if (lm->event_cond == 0) { lm->event_cond = m->post_cond; lm->event_who = m->post_who; }
        }
        if (m->c7_fired && (m->state == AI_TARGET || m->state == AI_ATTACK)) m->tgt = m->post_who;   /* ref2 0x25: the pick */
        if (m->state != AI_TARGET && m->state != AI_ATTACK && !(m->state == AI_GODIRECT && m->target)) m->tgt = -2;
        if (in_star && s->mate_target && (m->state == AI_TARGET || m->state == AI_ATTACK))
            s->mate_target[i] = s->cmd && s->cmd[i] == MSIM_CMD_ATTACK ? s->cmd_target[i] : enemy_who;
        m->post_cond = 0;
        /* DOS turrets advance state 3 -> 0 on one callback and roll the
         * deadline on the next, even under a shutdown order (0x3a716,
         * 0x3a6c9). The AI state and the turret's controller are separate. */
        if (dos_turret && s->units[i].dos_turret_reset) {
            s->units[i].dos_turret_reset = 0;
        } else if (s->online_at && s->online_at[i] == INFINITY &&
                   (dos_turret || !(s->powered_down && s->powered_down[i]))) {
            s->online_at[i] = startup_online_at(s, startup_delay(s));
            unit_startup_sound(s, i);
        }
        if (!msim_dos_int) actor_motion_step(s, i, dt_ms, dt, &v);
        if (getenv("MERCS_TEST_LEG") && s->now >= atoi(getenv("MERCS_TEST_LEG")) && s->armed[i] && !s->units[i].loc_gone[7]) {   /* tests: the left leg shot off */
            int q; for (q = 0; q < 80 && !s->units[i].loc_gone[7]; q++) combat_hit(&s->units[i], 11, 8, 180.0f, &s->rng);
        }
        if (getenv("MERCS_AI_TRACE") && i == atoi(getenv("MERCS_AI_TRACE")) && (s->now / dt_ms) % 10 == 0) {   /* tests: one AI every 10 steps */
            fprintf(stderr, "ai %.2fs actor %d at %d,%d y %.0f immobile %d heading %.1f turn %.0f avoid %.0f/%d goal %.1f\n", s->now / 1000.0, i, ac->mech.origin[0], ac->mech.origin[2], s->units[i].y, s->units[i].immobile,
                    ac->mech.heading, m->turn, s->avoid_turn ? s->avoid_turn[i] : 0.0f, s->avoid_side ? s->avoid_side[i] : 0, v.has_goal ? v.goal_bearing : -999.0f);
            fprintf(stderr, "ai %.2fs actor %d %s man %d (prev %d) thr %.2f%s speed %.0f twist %.1f->%.1f pitch %.1f->%.1f lock %#x tgt %d fire %d heat %.1f\n",
                    s->now / 1000.0, i, ai_state_name(m->state), m->man, m->prev_man, m->throttle, m->reverse ? " REV" : "", m->speed,
                    m->twist, m->twist_demand, m->pitch, m->pitch_demand, m->lock, m->tgt, m->wants_fire, s->units[i].heat);
        }
    }

    if (!msim_dos_int) pose_actors(s, dt);
    if (msim_dos_int) {
        /* DOS runs the unit callbacks first (0x1c6cf), presents the queued
         * palette changes, then evaluates and publishes the MTBL orders
         * (0x1c732). The publishes take effect at the next callback. */
        ammo_booms(s);
        unit_messages(s);
        debris_step(s, (float)s->fx_delta_ticks);   /* DOS 0x1c6d4, after unit controllers */
        if (s->dos_particles && s->fx_delta_ticks > 0) {
            mercs_particles_step(s->dos_particles, now_tick);   /* 0x1c6d9 */
            if (s->dos_particles->weather.kind) {
                float fallback[3];
                const float *camera = dos_view_origin(s, fallback);
                const int32_t eye[3] = {(int32_t)camera[0], (int32_t)camera[1], (int32_t)camera[2]};
                mercs_particles_emit_weather(s->dos_particles, eye, s->dos_particle_far, s->fx_delta_ticks);   /* 0x1c6de */
            }
        }
        /* BET4's moving box retains its previous position for projectiles,
         * the SAM controllers and falling debris. MTBL sees the new position. */
        if (s->paths && s->world) paths_step(s);
        if (s->on_presentation) s->on_presentation(s->shot_user, s->fx_delta_ticks);
        mtbl_logic_step(&s->logic, s->now, &w);
        mission_end_step(s, s->now - dt_ms);
        for (i = 0; s->minds && s->ai_ok && i < s->actor_count; i++) {
            const world_actor *ac = &s->actors[i];
            if (!s->armed[i] || s->units[i].destroyed) continue;
            int cur = (unsigned)ac->table < (unsigned)s->logic.table_count ? s->logic.current[ac->table] : -1;
            int in_star = ac->friendly && ac->table == s->player_table && !s->player_unit.destroyed;
            publish_actor_order(s, i, cur, in_star);
        }
    }
    if (!msim_dos_int) {
        collision_lods(s);   /* the representations the next step's hit tests meet */
        area_damage(s, s->fx_delta_ticks);
        if (s->on_effect_tick) s->on_effect_tick(s->shot_user, s->fx_delta_ticks);
    }
}

void msim_free(msim *s)
{
    free(s->dos_particles);
    s->dos_particles = NULL;
    free(s->dos_fx_world);
    free(s->dos_fx_defs);
    s->dos_fx_world = NULL;
    s->dos_fx_defs = NULL;
    free(s->units);
    free(s->armed);
    free(s->height);
    free(s->wreck_until); s->wreck_until = NULL;
    free(s->msg_seen); s->msg_seen = NULL;
    free(s->twist_limit);
    free(s->minds);
    free(s->cmd); free(s->online_at); free(s->radius); free(s->fly_seen); free(s->centre_h); free(s->ai_focus); free(s->ai_who); free(s->powered_down); free(s->seen_node); free(s->sd_at); free(s->cmd_target); free(s->engage); free(s->mate_target); free(s->defend_leg);
    free(s->bld);
    free(s->inspected);
    free(s->ai_lock);
    free(s->provoked);
    free(s->anim_pl);
    free(s->bump_with);
    free(s->aim); s->aim = NULL;
    free(s->contact_frac); s->contact_frac = NULL;
    free(s->contact_acc); s->contact_acc = NULL;
    free(s->across); s->across = NULL;
    free(s->contact_hold); s->contact_hold = NULL;
    s->minds = NULL;
    free(s->air_speed); s->air_speed = NULL;
    free(s->obstacle_part); s->obstacle_part = NULL; s->world = NULL;
    world3d_paths_free(s->paths); s->paths = NULL;
    terrain_release(s->terrain); s->terrain = NULL;
    free(s->clist_seq); s->clist_seq = NULL; s->clist_seq_n = 0;
    free(s->obstacles); free(s->avoid_turn); free(s->avoid_thr); free(s->avoid_next); free(s->avoid_side); free(s->avoid_len);
    s->obstacles = NULL; s->avoid_turn = s->avoid_thr = s->avoid_next = s->avoid_len = NULL; s->avoid_side = NULL;
    s->twist_limit = NULL;
    if (s->pl_mech_ok) mech3d_free(&s->pl_mech);
    if (s->pl_pit_ok) mech3d_free(&s->pl_pit);
    if (s->col_lod) {
        int k, r;
        for (k = 0; k < s->actor_count; k++) for (r = 0; r < 3; r++) if (s->col_lod_ok[k][r] == 1) mech3d_free(&s->col_lod[k][r]);
    }
    free(s->col_lod); s->col_lod = NULL; free(s->col_lod_ok); s->col_lod_ok = NULL; free(s->col_repr); s->col_repr = NULL;
    s->pl_pit_ok = 0;
    s->units = NULL;
    s->armed = NULL;
    s->height = NULL;
    s->pl_mech_ok = 0;
}

int msim_nearest_enemy(const msim *s, float *distance)
{
    int i, best = -1;
    float bd = combat_max_range(&s->player_unit);
    for (i = 0; i < s->actor_count; i++) {
        float dx, dz, d;
        if (!s->armed[i] || s->units[i].destroyed || s->units[i].weapon_count == 0 || s->actors[i].friendly) continue;
        dx = (float)s->actors[i].mech.origin[0] - s->player[0];
        dz = (float)s->actors[i].mech.origin[2] - s->player[2];
        d = sqrtf(dx * dx + dz * dz);
        if (d <= bd) { bd = d; best = i; }
    }
    if (distance) *distance = bd;
    return best;
}

/* world position of a vertex of a posed part */
static void part_vertex(const mech3d_part *p, const wtb_vertex *v, float out[3])
{
    if (p->has_rot) {
        const float *R = p->rot;
        out[0] = R[0] * v->x + R[1] * v->y + R[2] * v->z + (float)p->pos[0];
        out[1] = R[3] * v->x + R[4] * v->y + R[5] * v->z + (float)(p->pos[1] - p->lift);
        out[2] = R[6] * v->x + R[7] * v->y + R[8] * v->z + (float)p->pos[2];
    } else {
        float c = cosf(p->yaw * 3.14159265f / 180.0f), sn = sinf(p->yaw * 3.14159265f / 180.0f);
        out[0] = c * v->x + sn * v->z + (float)p->pos[0];
        out[1] = (float)v->y + (float)(p->pos[1] - p->lift);   /* (the drawing lift left out: DOSBox BET2 stands at 0.00 m) */
        out[2] = -sn * v->x + c * v->z + (float)p->pos[2];
    }
}

/* segment o + t*d, t in [0,1] against triangle (Moller-Trumbore); returns t or -1 */
static float seg_tri(const float o[3], const float d[3], const float a[3], const float b[3], const float c[3])
{
    float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
    float pv[3] = {d[1] * e2[2] - d[2] * e2[1], d[2] * e2[0] - d[0] * e2[2], d[0] * e2[1] - d[1] * e2[0]};
    float det = e1[0] * pv[0] + e1[1] * pv[1] + e1[2] * pv[2], inv, tv[3], u, v, qv[3], t;
    if (fabsf(det) < 1e-6f) return -1;
    inv = 1.0f / det;
    tv[0] = o[0] - a[0]; tv[1] = o[1] - a[1]; tv[2] = o[2] - a[2];
    u = (tv[0] * pv[0] + tv[1] * pv[1] + tv[2] * pv[2]) * inv;
    if (u < 0 || u > 1) return -1;
    qv[0] = tv[1] * e1[2] - tv[2] * e1[1]; qv[1] = tv[2] * e1[0] - tv[0] * e1[2]; qv[2] = tv[0] * e1[1] - tv[1] * e1[0];
    v = (d[0] * qv[0] + d[1] * qv[1] + d[2] * qv[2]) * inv;
    if (v < 0 || u + v > 1) return -1;
    t = (e2[0] * qv[0] + e2[1] * qv[1] + e2[2] * qv[2]) * inv;
    return (t >= 0 && t <= 1) ? t : -1;
}

/* nearest part of `m` hit by the segment; returns its OBJL group (0 if none hit) and t */
static int seg_mech(const mech3d *m, const float o[3], const float d[3], float *tbest)
{
    int i, k, j, group = 0;
    *tbest = 2;
    for (i = 0; i < m->part_count; i++) {
        const mech3d_part *p = &m->parts[i];
        const wtb_object *ob;
        if (p->model.object_count < 1) continue;
        ob = &p->model.objects[0];
        for (k = 0; k < ob->poly_count; k++) {
            const wtb_poly *q = &ob->polys[k];
            float A[3], B[3], C[3], t;
            if (q->n < 3) continue;
            part_vertex(p, &ob->verts[q->idx[0]], A);
            for (j = 1; j + 1 < q->n; j++) {
                part_vertex(p, &ob->verts[q->idx[j]], B);
                part_vertex(p, &ob->verts[q->idx[j + 1]], C);
                t = seg_tri(o, d, A, B, C);
                if (t >= 0 && t < *tbest) { *tbest = t; group = p->group > 0 ? p->group : 3; }
            }
        }
    }
    return *tbest <= 1 ? group : 0;
}


/* the volley's muzzle flashes at the weapon (engine 0x10043aa8: the weapon table's two muzzle types) */
static void muzzle(msim *s, int weapon, const float from[3], const mech3d *m, int slot, float heading)
{
    int k;
    if (!s->on_effect) return;
    /* the flash takes the mount node's world orientation (0x10045cc0 -> 0x10045d00 -> 0x10044a70) */
    if (m) { mech3d_mount_rot(m, slot, heading, s->fx_rot); s->fx_rot_ok = 1; }
    for (k = 0; k < 2; k++) {
        int t = fx_muzzle(weapon, k);
        if (t >= 0) s->on_effect(s->shot_user, t, from);
    }
    s->fx_rot_ok = 0;
}

/* Mercs +0x28 guidance and +0x4c minimum lock range. Both Clan and IS
 * weapon IDs use the runtime table, not the base game's 31-entry arrays. */
int msim_weapon_guided(int w) { return w >= 0 && w < SIM_WEAPON_COUNT && sim_weapons[w].guided; }

/* the player's collision pieces: the cockpit set while the view is the cockpit (see msim_init), else the full model */
static mech3d *player_hull(msim *s) { return s->pl_pit_ok && s->player_cockpit ? &s->pl_pit : &s->pl_mech; }
/* an actor's pieces in the collision list: those of the representation it is drawn at (3Dfx 0x100267d0 picks it each frame,
 * 0x10026330 -> 0x10026430 swaps the node objects: 0x10029a00 takes the old pieces out of the list, 0x1000db80 /
 * 0x1000ffd0(6) puts the new ones in; DOS 0x37580 -> 0x37060 -> 0x37190 alike) */
int msim_unit_repr(const msim *s, int k)
{
    return s->col_repr && k >= 0 && k < s->actor_count ? s->col_repr[k] : 0;
}
const mech3d *msim_unit_hull(const msim *s, int k)
{
    int r = msim_unit_repr(s, k);
    return r > 0 && s->col_lod && s->col_lod_ok[k][r - 1] == 1 ? &s->col_lod[k][r - 1] : &s->actors[k].mech;
}
/* each step, after the posing: every actor's representation by the camera (cam_eye / cam_a0; unset, the player's eye at
 * the 640 reference 2.0) - 3Dfx 0x100267d0: destroyed (+0x14 bit 2) 1; else the slant distance from the camera (0x1001d970)
 * against cam_a0 x 3600 / 8500 / 22500 (0x10247694..9c): 0 / 1 / 2 / 3. DOS 0x37580 (msim_dos_int): the same thresholds
 * (camera +0xb8 = zoom x half-width / (quality x 160), 0x3f1c1, 16.16) but at most one unit at 0 and few at 1: pass 1
 * keeps the nearest by LEVEL distance (0x2ab60's second length) as a running minimum from t0 - each new lowest moves the
 * earlier ones down (n1 -> n2 -> n3); pass 2: n1 with slant d < t0 -> 0; n2, or n3 with d < t1 -> 1; with n2 or n3 unset,
 * d < t1 while fewer than 3 have 1 -> 1; else 2, or 3 from t2. The player (in the cockpit 4, player_hull) is not one of
 * them here: outside the cockpit the port keeps its full model (the chase camera is nearer than t0) */
static void collision_lods(msim *s)
{
    float cam[3], a0 = s->cam_ok && s->cam_a0 > 0 ? s->cam_a0 : 2.0f;
    int k, n = s->actor_count, n1 = -1, n2 = -1, n3 = -1, cnt = 0;
    float hmin = a0 * 3600.0f;
    if (!s->col_repr || n <= 0) return;
    if (s->cam_ok) memcpy(cam, s->cam_eye, sizeof cam);
    else if (s->player_eye_ok) memcpy(cam, s->player_eye, sizeof cam);
    else { cam[0] = s->player[0]; cam[1] = s->player_unit.y + s->player_centre_h; cam[2] = s->player[2]; }
    for (k = 0; k < n; k++) {
        const world_actor *ac = &s->actors[k];
        float dx = (float)ac->mech.origin[0] - cam[0], dy = s->units[k].y - cam[1], dz = (float)ac->mech.origin[2] - cam[2];
        float d = sqrtf(dx * dx + dy * dy + dz * dz), h = sqrtf(dx * dx + dz * dz);
        int r;
        if (s->armed[k] && s->units[k].destroyed && !s->units[k].intact_out) { s->col_repr[k] = 1; continue; }   /* +0x14 bit 2 */
        if (s->no_col_lod) { s->col_repr[k] = 0; continue; }
        if (!msim_dos_int) r = d < a0 * 3600.0f ? 0 : d < a0 * 8500.0f ? 1 : d < a0 * 22500.0f ? 2 : 3;
        else {
            r = -2;
            if (h < hmin) { hmin = h; n3 = n2; n2 = n1; n1 = k; }
        }
        s->col_repr[k] = (unsigned char)(r < 0 ? 0xfe : r);
    }
    if (msim_dos_int && !s->no_col_lod) {
        int32_t t0 = (int32_t)(a0 * 3600.0f), t1 = (int32_t)(a0 * 8500.0f), t2 = (int32_t)(a0 * 22500.0f);
        for (k = 0; k < n; k++) {
            const world_actor *ac = &s->actors[k];
            float dx = (float)ac->mech.origin[0] - cam[0], dy = s->units[k].y - cam[1], dz = (float)ac->mech.origin[2] - cam[2];
            int32_t d = (int32_t)sqrtf(dx * dx + dy * dy + dz * dz);
            int r;
            if (s->col_repr[k] != 0xfe) continue;
            if (k == n1 && d < t0) r = 0;
            else if (k == n2 || (k == n3 && d < t1)) { r = 1; cnt++; }
            else if ((n2 < 0 || n3 < 0) && d < t1 && cnt < 3) { r = 1; cnt++; }
            else r = d >= t2 ? 3 : 2;
            s->col_repr[k] = (unsigned char)r;
        }
    }
    for (k = 0; k < n && s->col_lod; k++) {   /* load (once) and pose the representation in use, on the full skeleton */
        world_actor *ac = &s->actors[k];
        int r = s->col_repr[k];
        while (r > 0) {
            if (!s->col_lod_ok[k][r - 1] && s->arch) {
                mech3d *m = &s->col_lod[k][r - 1];
                s->col_lod_ok[k][r - 1] = mech3d_load(s->arch, ac->skel, r, m) == 0 && m->part_count > 0 ? 1 : 2;
                if (s->col_lod_ok[k][r - 1] == 1) mech3d_use_skeleton(m, &ac->mech);
                else mech3d_free(m);
            }
            if (s->col_lod_ok[k][r - 1] == 1) break;
            r--;
        }
        s->col_repr[k] = (unsigned char)r;
        if (r > 0) {
            mech3d *m = &s->col_lod[k][r - 1];
            mech3d_copy_pose(m,&ac->mech);
            mech3d_pose(m, (const anim_set *)ac->mech.pose_anim, ac->mech.pose_t);
        }
    }
}
/* the engine's tick clock (DAT_1024ab44) */
static int32_t sim_ticks(const msim *s) { return (int32_t)((int64_t)s->now * 182 / 1000); }
/* 0x1003b740: an integer servo step - the 32-bit product (imul), divided toward zero (idiv), snapped to the target
 * when the step reaches or passes it */
static int32_t iservo_step(msim_iservo *v, int32_t now)
{
    int32_t d = v->target - v->value, st;
    if (d != 0) {
        st = (int32_t)((uint32_t)(now - v->t) * (uint32_t)d) / (v->tau > 0 ? v->tau : 1);
        if ((d > 0 && st >= d) || (d < 0 && st <= d)) v->value = v->target;
        else v->value += st;
    }
    v->t = now;
    return v->value;
}
/* 0x10044810: one aim range update. The +0xa8 servo first (its value +0xb0, the hit range, back toward 50000 with tau
 * 20 s); then the aim ray: a unit struck (object class 0x300) sets +0xb0 to the distance, 2000 at the least
 * (0x10248598; nothing struck, or something else nearer: +0xb0 keeps its value); the +0x98 servo (value +0xa0) then
 * follows +0xb0 with tau 0.2 s. Both set up at 50000 (0x10018a20 -> 0x1003b700: tau = seconds x 181). Returns +0xa0. */
static float aim_range_step(msim *s, msim_aim *a, int hit, float dist)
{
    int32_t now = sim_ticks(s);
    if (!a->ok) {
        a->range.t = a->conv.t = 0;   /* set up with the unit at the mission's start (0x10018a20) */
        a->range.target = a->range.value = a->conv.target = a->conv.value = 50000;
        a->range.tau = 3620; a->conv.tau = 36;
        a->ok = 1;
    }
    iservo_step(&a->range, now);
    if (hit) a->range.value = dist <= 2000.0f ? 2000 : (int32_t)dist;   /* _ftol */
    a->conv.target = a->range.value;
    return (float)iservo_step(&a->conv, now);
}
static int shot_objects(msim *s, const float o[3], const float dv[3], float *tb, int *part);
static int shot_terrain(msim *s, const float o[3], const float dv[3], float *tb, int *part);
static int shot_thing(const msim *s, int part);
/* Turret and DropShip models can have collision pieces far from the unit
 * origin. They need the posed piece tests even when the origin is off-ray. */
static int has_offset_hull(const world_actor *actor)
{
    return actor->unit_class == 3 || actor->unit_class == 8;
}

/* the aim ray (0x10044950 -> 0x100103e0): 150000 cm from the eye along dir, the nearest thing it enters - a mech's
 * pieces (the shots' own test, their type 6 spheres, in 1 m legs within the mech's bounding sphere; the shooter's own skipped), a world
 * object, the ground. Returns 1 with the distance when that is a unit (mechs, or a thing's object: class 0x200), 0 when
 * nothing, the ground or another object is nearer. */
static int aim_ray(msim *s, int self, const float from[3], const float dir[3], float *dist)
{
    float best = 150000.0f, tb = 2.0f;
    int q, hit = 0, part = -1, hitq = -1, hitb = -1;
    for (q = -1; q < s->actor_count; q++) {
        float c[3], t, px, py, pz, rr, t0, t1, h;
        mech3d *mq;
        if (q == self) continue;
        if (q < 0) {
            if (!s->pl_mech_ok || s->player_unit.destroyed) continue;
            mq = player_hull(s);
            c[0] = s->player[0] - from[0]; c[1] = s->player_unit.y + (s->player_centre_h > 0 ? s->player_centre_h : 475.0f) - from[1]; c[2] = s->player[2] - from[2];
            rr = s->player_radius > 1200.0f ? s->player_radius : 1200.0f;
        } else {
            if (!s->armed[q] || s->units[q].destroyed) continue;
            mq = (mech3d *)msim_unit_hull(s, q);
            if (has_offset_hull(&s->actors[q])) {
                float dv[3] = {dir[0] * best, dir[1] * best, dir[2] * best}, fraction;
                int group;
                if (mech3d_hull_hit(mq, from, dv, mech3d_fly_mask(s->units[q].loc_gone), &fraction, &group) &&
                    fraction < 1.0f) {
                    best *= fraction; hit = 1; hitq = q;
                }
                continue;
            }
            c[0] = (float)mq->origin[0] - from[0];
            c[1] = s->units[q].y + (s->centre_h ? s->centre_h[q] : s->height[q] * 0.5f) - from[1];
            c[2] = (float)mq->origin[2] - from[2];
            rr = s->radius ? s->radius[q] : 450.0f;
            rr = rr > s->height[q] * 0.75f ? rr : s->height[q] * 0.75f;   /* the whole mech inside */
        }
        t = c[0] * dir[0] + c[1] * dir[1] + c[2] * dir[2];
        px = c[0] - dir[0] * t; py = c[1] - dir[1] * t; pz = c[2] - dir[2] * t;
        if (t <= 0 || px * px + py * py + pz * pz > rr * rr) continue;
        h = sqrtf(rr * rr - (px * px + py * py + pz * pz));
        t0 = t - h > 0 ? t - h : 0; t1 = t + h;
        for (; t0 < t1 && t0 < best; t0 += 100.0f) {   /* 1 m legs (mech3d_hull_hit: the pieces' sphere entries) */
            float o2[3] = {from[0] + dir[0] * t0, from[1] + dir[1] * t0, from[2] + dir[2] * t0}, d2[3] = {dir[0] * 100.0f, dir[1] * 100.0f, dir[2] * 100.0f}, ft;
            int lg;
            if (mech3d_hull_hit(mq, o2, d2, mech3d_fly_mask(q < 0 ? s->player_unit.loc_gone : s->units[q].loc_gone), &ft, &lg)) { best = t0 + ft * 100.0f; hit = 1; hitq = q; break; }
        }
    }
    {   /* world objects nearer: a thing's object (0x200) is a unit struck, anything else stops the ray */
        float dv[3] = {dir[0] * best, dir[1] * best, dir[2] * best};
        if (s->world && s->terrain && shot_objects(s, from, dv, &tb, &part) && tb < 1.0f) {
            hitb = shot_thing(s, part);
            hit = hitb >= 0; hitq = -1;
            best *= tb;
        }
    }
    if (hit && los_blocked(s, from[0], from[1], from[2], from[0] + dir[0] * best, from[1] + dir[1] * best, from[2] + dir[2] * best)) hit = 0;   /* the ground nearer */
    if (hit && self == -1 && !(hitq < 0 && hitb < 0)) {   /* the player's: the unit struck becomes the reticle's (0x1004489f) */
        s->reticle_actor = hitq >= 0 ? hitq : -1;
        s->reticle_bld = hitq >= 0 ? -1 : hitb;
    }
    *dist = best;
    return hit;
}

static void dos_normalize_projectile(int32_t v[3])
{
    int64_t sum = 0, largest = 0;
    for (int axis = 0; axis < 3; ++axis) {
        int64_t magnitude = llabs((long long)v[axis]);
        sum += magnitude;
        if (magnitude > largest) largest = magnitude;
    }
    /* DOS 0x4ecb0 divides by the largest component plus a quarter
     * of each remaining component. The result is signed Q16. */
    int64_t length = (sum + 3 * largest) >> 2;
    if (length > 0)
        for (int axis = 0; axis < 3; ++axis)
            v[axis] = (int32_t)((int64_t)v[axis] * 65536 / length);
}

static int32_t dos_q16_product(int32_t value, int32_t q16)
{
    return (int32_t)(((int64_t)value * q16 + 32768) >> 16);
}

static void dos_projectile_launch(msim *s, msim_shot *sh, int kind, int speed,
                                  const float from[3], const float to[3])
{
    /* Twice the original DOS pool model's radius, recorded from the
     * objects prebound by type. 0x677e6 exempts both flamers (kind 8). */
    static const int16_t advance_by_kind[] = {
        1320, 1320, 1320, 378, 378, 1194, 720, 282, 0, 610, 1106, 0, 506
    };
    int32_t direction[3], pos[3];
    int advance = (unsigned)kind < sizeof advance_by_kind / sizeof *advance_by_kind ? advance_by_kind[kind] : 0;
    for (int axis = 0; axis < 3; ++axis) {
        pos[axis] = (int32_t)from[axis];
        direction[axis] = (int32_t)to[axis] - pos[axis];
    }
    dos_normalize_projectile(direction);
    if (kind == 3 || kind == 4 || kind == 9 || kind == 10 || kind == 12) {
        /* DOS 0x676ff adds rounded offsets along both projectile axes. */
        int offset = (int)mission_roll(s, 200) - 100;
        int32_t across[3] = {-direction[2], 0, direction[0]};
        dos_normalize_projectile(across);
        const int32_t up[3] = {
            dos_q16_product(direction[1], across[2]),
            dos_q16_product(direction[0], across[2]) + dos_q16_product(direction[2], across[0]),
            -dos_q16_product(direction[1], across[0]),
        };
        for (int axis = 0; axis < 3; ++axis)
            pos[axis] += dos_q16_product(offset, across[axis]) + dos_q16_product(offset, up[axis]);
    }
    for (int axis = 0; axis < 3; ++axis) pos[axis] += dos_q16_product(advance, direction[axis]);
    sh->x = (float)pos[0]; sh->y = (float)pos[1]; sh->z = (float)pos[2];
    sh->vx = (float)(speed * direction[0]) / 65536.0f;
    sh->vy = (float)(speed * direction[1]) / 65536.0f;
    sh->vz = (float)(speed * direction[2]) / 65536.0f;
}

static void projectile_particle(msim *s, int kind, const float pos[3], const float move[3])
{
    if (s->dos_particles) {
        float fallback[3];
        const float *camera = dos_view_origin(s, fallback);
        const int32_t from[3] = {(int32_t)pos[0], (int32_t)pos[1], (int32_t)pos[2]};
        const int32_t step[3] = {(int32_t)move[0], (int32_t)move[1], (int32_t)move[2]};
        const int32_t eye[3] = {(int32_t)camera[0], (int32_t)camera[1], (int32_t)camera[2]};
        if (mercs_particles_emit(s->dos_particles, kind, from, step, msim_ticks_at(s->now), eye, s->dos_particle_far) < 0) return;
    }
    if (s->on_particle) s->on_particle(s->shot_user, kind, pos, move);
}

static msim_shot *spawn_shot_h(msim *s, int weapon, int owner, const float from[3], const float to[3], float scatter, int homing)
{
    const float sp = combat_weapon_speed(weapon);
    const int kind = combat_weapon_kind(weapon);
    int slot = 0, index = s->shot_count;
    if (sp <= 0 || (!msim_dos_int && s->shot_count >= MSIM_MAX_SHOTS)) return NULL;
    /* DOS 0x664cc counts the attempt before searching for a free slot. A
     * saturated kind still spends the round and runs the weapon callback. */
    {
        mercs_car_record car;
        memcpy(car.bytes, s->career, sizeof car.bytes);
        mercs_car_count_shot(&car, owner == -1, stats_same_star(s, owner));
        memcpy(s->career, car.bytes, sizeof s->career);
    }
    if (s->shot_count >= MSIM_MAX_SHOTS) return NULL;
    if (msim_dos_int && s->dos_shot_kind_count) {
        /* 0x665e8 takes the first free slot of this kind. Keep the active
         * list in slot order for the sweep at 0x63f4c and AMS scans. */
        index = 0;
        for (slot = 1; slot <= s->dos_shot_kind_count; ++slot) {
            if (s->dos_shot_kinds[slot - 1] != kind) continue;
            while (index < s->shot_count && s->shots[index].dos_slot < slot) ++index;
            if (index == s->shot_count || s->shots[index].dos_slot != slot) break;
        }
        if (slot > s->dos_shot_kind_count) return NULL;
        memmove(&s->shots[index + 1], &s->shots[index], (size_t)(s->shot_count - index) * sizeof s->shots[0]);
    }
    msim_shot *sh = &s->shots[index];
    s->shot_count++;
    sh->dos_slot = slot;
    if (msim_dos_int && scatter == 0) {
        dos_projectile_launch(s, sh, kind, (int)sp, from, to);
    } else {
        float d[3];
        for (int i = 0; i < 3; ++i)
            d[i] = to[i] - from[i] + (frand_ms(&s->rng) - 0.5f) * 2.0f * scatter;
        const float len = fmaxf(1.0f, sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]));
        sh->x = from[0]; sh->y = from[1]; sh->z = from[2];
        sh->vx = d[0] / len * sp; sh->vy = d[1] / len * sp; sh->vz = d[2] / len * sp;
        /* 0x10044ac0 (from 0x10043f14): a missile (table +0 type 3 / 4) leaves rand(200) - 100 cm off the mount along the
         * level perpendicular p = (-dz, 0, dx) / |(dx, dz)| of its unit direction d, plus the same amount along the
         * engine's (d x p) with its y as written: (dy pz, dx pz + dz px, -dy px) - its flight line unchanged */
        if (kind == 3 || kind == 4 || kind == 9 || kind == 10 || kind == 12) {
            float ux = d[0] / len, uy = d[1] / len, uz = d[2] / len, hl = sqrtf(ux * ux + uz * uz);
            /* Mercs DOS 0x676ff draws one offset per missile from the
             * same table as weapon selection and critical damage. */
            float off = (float)((int)mission_roll(s, 200) - 100);
            if (hl > 0) {
                float px = -uz / hl, pz = ux / hl;
                sh->x += off * (px + uy * pz);
                sh->y += off * (ux * pz + uz * px);
                sh->z += off * (pz - uy * px);
            }
        }
    }
    sh->life = (float)combat_weapon_life(weapon);
    sh->weapon = weapon;
    sh->owner = owner;
    sh->ax = sh->az = 0;
    sh->ay = -(float)combat_weapon_drop(weapon) * 0.0296f * s->planet.gravity_g;   /* 0x10043cc0: +0x28 x gravity */
    sh->homing = msim_weapon_guided(weapon) ? homing : -2;   /* 0x100437a0: the mech's target when guided and locked */
    sh->age = 0;
    sh->prox = 0;
    sh->ams_distance = -1;
    sh->first = 0;
    sh->id = ++s->shot_serial;
    /* 0x10044xxx: DAT_1025a69c, kept only for a missile (types 3 / 4) - the F10 ordnance and F9 weapon cameras follow it.
     * It had been set by every shot, so a laser or autocannon fired after the missiles (one trigger, or a group) left the
     * last shot a non-missile and F10 did nothing (GitHub report) */
    if (owner == -1 && weapon >= 0 && weapon < SIM_WEAPON_COUNT && (sim_weapons[weapon].type == 3 || sim_weapons[weapon].type == 4)) s->player_last_shot = sh->id;
    if ((s->dos_particles || s->on_particle) && kind == 5) {
        /* DOS66458 ->2a0d4; dedicated3dfx1000beef ->100427a0:
         * launch position plus TWO initial velocity vectors, not frame dt. */
        float p[3] = {sh->x + 2 * sh->vx, sh->y + 2 * sh->vy, sh->z + 2 * sh->vz};
        float d[3] = {sh->vx, sh->vy, sh->vz};
        projectile_particle(s, MERCS_PARTICLE_BALLISTIC, p, d);
    }
    return sh;
}

static void weapon_shot_event(msim *s, int weapon, int owner, int first, const float from[3])
{
    s->shot_sound_variant = -1;
    /* DOS 0x662e7..0x663b1 draws the first successful launch's sound
     * rate before the next mount launches. AMS reports each admitted shot. */
    if (s->dos_rng.seeded && first && combat_weapon_sound(weapon) > 0) {
        const int cockpit = s->sound_listener_ok ? s->sound_listener_cockpit : s->player_cockpit;
        if (owner < 0 && cockpit) {
            s->shot_sound_variant = (int)mission_roll(s, 10);
        } else {
            const float pos[3] = {
                owner < 0 ? s->player[0] : (float)s->actors[owner].mech.origin[0],
                owner < 0 ? s->player_unit.y + s->player_centre_h :
                            s->units[owner].y + (s->centre_h ? s->centre_h[owner] : 550.0f),
                owner < 0 ? s->player[2] : (float)s->actors[owner].mech.origin[2],
            };
            s->shot_sound_variant = dos_positional_rate(s, pos, 1);
        }
    }
    if (s->on_shot) s->on_shot(s->shot_user, weapon, owner, first, from[0], from[2]);
}

int msim_capture_career(const msim *s, mercs_car_record *out)
{
    mercs_car_record staged;
    int i;
    if (!s || !out) return -1;
    memcpy(staged.bytes, s->career, sizeof staged.bytes);
    /* A return can follow the last damage update without another simulation
     * frame. Include unrecorded confirmed losses in this immutable snapshot,
     * with no guessed killer credit. Already-applied events are not repeated. */
    if (s->actor_count < 0 || (s->actor_count && (!s->actors || !s->units))) return -1;
    for (i = -1; i < s->actor_count; i++) {
        const combat_unit *u = i == -1 ? &s->player_unit : &s->units[i];
        int counted = i == -1 ? s->player_counted : s->msg_seen && (s->msg_seen[i] & 4);
        mercs_car_unit_loss event;
        if (!u->destroyed || counted || (i == -1 && s->debug_invulnerable)) continue;
        stats_loss_context(s, i, -2, u->ejected ? 5 : 4, &event);
        if (mercs_car_count_unit_loss(&staged, &event)) return -1;
    }
    *out = staged;
    return 0;
}

int msim_write_career(const msim *s, const char *path)
{
    mercs_car_record record;
    uint8_t bytes[MERCS_CAR_BYTES];
    size_t size;
    FILE *f;
    int failed;
    if (msim_capture_career(s, &record) || mercs_car_encode(&record, bytes, sizeof bytes, &size)) return -1;
    f = fopen(path, "wb");
    if (!f) return -1;
    failed = fwrite(bytes, 1, size, f) != size;
    if (fclose(f)) failed = 1;
    return failed ? -1 : 0;
}

static int order_attacks_player(const msim *s, int i)
{
    int cur = s->actors[i].table < s->logic.table_count ? s->logic.current[s->actors[i].table] : -1;
    const mtbl_node *n;
    if (cur < 0) return 0;
    n = &s->logic.tables[s->actors[i].table].nodes[cur];
    return (n->kind == MTBL_K_DESTROY1 || n->kind == MTBL_K_DESTROY2) && strcasecmp(n->target, "UserStar") == 0;
}

/* world part q is the intact object of a destroyed thing: its object entry carries 0x200 (0x10025180: +0xc |= 0xa00),
 * which 0x10025310 (DOS 0x362d0) never brings back - only hidden entries WITHOUT 0x200 are created again under a
 * shown parent */
static int part_destroyed(const msim *s, int q)
{
    int b;
    for (b = 0; b < s->bld_count; b++) if (s->bld[b].intact == q && s->bld[b].hp <= 0) return 1;
    return 0;
}

/* the swap of a destroyed object (engine 0x10025180): its thing is flagged destroyed (+0 |= 4, what the objective
 * nodes test, 0x10009a50), the intact object and its children hidden, the destroyed variant shown */
static void building_swap(msim *s, int b)
{
    struct msim_building *bd = &s->bld[b];
    mech3d_part *pi, *pd;
    bd->hp = 0;
    bd->flags |= 4;
    pi = (mech3d_part *)&s->world->parts[bd->intact];
    pd = bd->destroyed >= 0 ? (mech3d_part *)&s->world->parts[bd->destroyed] : NULL;
    /* a carried object (path task): its tasks end, and the destroyed variant takes its current world matrix
     * (0x10025180: 0x1000fce0 -> 0x1000fcc0) - placed before its debris children are launched below */
    if (s->paths) world3d_paths_destroyed(s->paths, (mech3d *)s->world, bd->intact, bd->destroyed);
    pi->hidden = 1;
    {   /* the intact object's own children go with it (0x10025310) */
        int q, changed = 1;
        while (changed) {
            changed = 0;
            for (q = 0; q < s->world->part_count; q++) {
                mech3d_part *c = (mech3d_part *)&s->world->parts[q];
                int j;
                if (c->hidden || c->parent_obj < 0 || strcmp(c->rec, pi->rec) != 0) continue;
                for (j = 0; j < s->world->part_count; j++)
                    if (s->world->parts[j].obj_index == c->parent_obj && strcmp(s->world->parts[j].rec, c->rec) == 0) {
                        if (s->world->parts[j].hidden && s->world->parts[j].gt_debris != 2 && (j == bd->intact || &s->world->parts[j] != pd)) {
                            if (j == bd->intact || s->world->parts[j].hidden) { c->hidden = 1; changed = 1; }
                        }
                        break;
                    }
            }
        }
    }
    if (pd) {   /* the destroyed variant appears (0x10025450) with its children (0x10025310): GT 0x8000 ones fly off as debris -
                 * only with CHUNKY EXPLOSIONS on and room in the 128-piece pool (0x100254ad) - the rest just show */
        int q, changed = 1;
        int32_t now = (int32_t)((int64_t)s->now * 182 / 1000);
        pd->hidden = 0;
        if (s->clist_seq && bd->destroyed < s->clist_seq_n) s->clist_seq[bd->destroyed] = ++s->clist_next;   /* created now: the
                                                                         * head of the collision list (0x10025450 -> 0x1000dc60) */
        while (changed) {
            changed = 0;
            for (q = 0; q < s->world->part_count; q++) {
                mech3d_part *c = (mech3d_part *)&s->world->parts[q];
                int j, parent_shown = 0;
                if (!c->hidden || c->parent_obj < 0 || strcmp(c->rec, pd->rec) != 0 || c->gt_debris == 2 || (c->sparse && world3d_density_low)) continue;
                /* 0x10025310: an entry flagged 0x200 - a destroyed thing's intact object, this one too - stays gone,
                 * even under a parent still standing (ORANARE1's pump-station tanks S_BPUMPE hang on S_BPUMPB) */
                if (part_destroyed(s, q)) continue;
                for (j = 0; j < s->world->part_count; j++)
                    if (s->world->parts[j].obj_index == c->parent_obj && strcmp(s->world->parts[j].rec, c->rec) == 0) {
                        parent_shown = !s->world->parts[j].hidden || s->world->parts[j].gt_debris == 2;
                        break;
                    }
                /* (under a dummy node of the variant's subtree, which draws nothing: shown with the variant) */
                if (j == s->world->part_count && c->gt_wait == pd->obj_index + 1) parent_shown = 1;
                if (!parent_shown || j == bd->intact) continue;
                if (c->gt_debris) {
                    c->gt_debris = 2;   /* spent: launched (or dropped) once */
                    if (s->chunky && s->debris_count < MSIM_MAX_DEBRIS && debris_model_eligible(c, 0)) {
                        msim_debris *dd = new_debris(s);
                        int k;
                        if (!dd) continue;
                        dd->kind = 3; dd->actor = -2; dd->part = q;
                        dd->destructible = 1; dd->health_q16 = 0x100000;
                        debris_capture_rotation(dd, c);
                        for (k = 0; k < 3; k++) dd->p[k] = (float)c->pos[k];
                        dd->v[0] = gauss(&s->rng) * 5.5f;
                        dd->v[1] = (gauss(&s->rng) + 1.0f) * 5.5f;
                        dd->v[2] = gauss(&s->rng) * 5.5f;
                        for (k = 0; k < 3; k++) { dd->ang[k] = 0; dd->spin[k] = gauss(&s->rng) * 0.5f; }
                        dd->until = now + fx_debris_duration();
                    }
                } else {
                    c->hidden = 0;
                    if (s->clist_seq && q < s->clist_seq_n) s->clist_seq[q] = ++s->clist_next;
                }
                changed = 1;
            }
        }
    }
}

/* engine 0x10046c20: hit points minus the damage; at 0 an explosion at the object (0x10045c30) and the swap to its
 * destroyed variant (0x10046a90 -> 0x10025290 -> 0x10025180). The swap marks the object entry destroyed (+0xc |= 0x200)
 * and 0x10025310 then runs 0x10025180 on every object whose PARENT entry carries 0x200: a structure placed as the child
 * of another (YELLARE6: the chemical plant's Exhaust-Transferal, Exhaust-Piping and Coolant-Piping hang on the
 * Processor) is destroyed with it - its thing flagged destroyed (no explosion, no hit points taken, no kill credit),
 * its destroyed variant shown. Objects without a thing only hide (0x800). */
static void building_damage(msim *s, int b, float dmg, int owner, const float at[3])
{
    struct msim_building *bd = &s->bld[b];
    mech3d_part *pi;
    char line[96];
    if (getenv("MERCS_DAMAGE_LOG"))   /* TEST ONLY: who damages which structure */
        printf("damage structure %s by %s %.3f\n", bd->name, owner < 0 ? (owner == -1 ? "player" : "none") : s->actors[owner].group, (double)dmg);
    int changed = 1;
    (void)owner;
    if (bd->hp <= 0 || (bd->flags & 4)) return;
    if (getenv("MERCS_BLD_TRACE")) fprintf(stderr, "bld hit %s (%s) %.1f -> hp %d at %.0f,%.0f,%.0f by %d\n", bd->name, bd->sub, (double)dmg, bd->hp - (int)dmg, at ? (double)at[0] : 0.0, at ? (double)at[1] : 0.0, at ? (double)at[2] : 0.0, owner);
    /* Win0x1004bd53: class0xb0 things are destroyed by ANY dispatched hit,
     * including an area callback whose whole-point damage rounded to zero. */
    if ((bd->type & 0xf0) == 0xb0) bd->hp = 0;
    else bd->hp -= (int)dmg;
    if (bd->hp > 0) return;
    {
        mercs_car_record car;
        memcpy(car.bytes, s->career, sizeof car.bytes);
        mercs_car_count_thing_loss(&car, (uint16_t)bd->flags, (uint8_t)bd->side,
                                   owner == -1, stats_same_star(s, owner));
        memcpy(s->career, car.bytes, sizeof s->career);
    }
    building_swap(s, b);
    pi = (mech3d_part *)&s->world->parts[bd->intact];
    while (changed) {   /* 0x10025310: children of destroyed entries */
        int c;
        changed = 0;
        for (c = 0; c < s->bld_count; c++) {
            const mech3d_part *ci = &s->world->parts[s->bld[c].intact];
            int p;
            if (s->bld[c].hp <= 0 || ci->parent_obj < 0) continue;
            for (p = 0; p < s->bld_count; p++) {
                const mech3d_part *pp = &s->world->parts[s->bld[p].intact];
                if (p == c || s->bld[p].hp > 0 || pp->obj_index != ci->parent_obj || strcmp(pp->rec, ci->rec) != 0) continue;
                building_swap(s, c);
                snprintf(line, sizeof line, "%6.1fs %s (%s) destroyed with %s", s->now / 1000.0, s->bld[c].name, s->bld[c].sub, s->bld[p].sub);
                if (s->log) s->log(s->log_user, line);
                changed = 1;
                break;
            }
        }
    }
    {   /* at the impact point (0x10046c20): class 0xb0 things one explosion 0x0d, everything else effect 3 and a debris
         * chunk (0x20b -> 0x10045d00 case 0xb -> 0x10046d40) */
        float p[3] = {at ? at[0] : (float)pi->pos[0], at ? at[1] : (float)pi->pos[1] + 200.0f, at ? at[2] : (float)pi->pos[2]};
        if ((bd->type & 0xf0) == 0xb0) effect_source(s, 0x0d, p, 0, owner, -2, -1);
        else { effect_source(s, 3, p, 1, owner, -2, -1); spawn_debris(s, 4, p); }   /* 0x20b: four additional chunks */
    }
    s->buildings_destroyed++;
    s->world_dirty = 1;
    s->world_rebuild = 1;                        /* the collision surfaces without it: rebuilt once per step */
    snprintf(line, sizeof line, "%6.1fs %s (%s) destroyed", s->now / 1000.0, bd->name, bd->sub);
    if (s->log) s->log(s->log_user, line);
    if (getenv("MERCS_BLD_TRACE")) {   /* TEST ONLY: what of the record stands after the swap (model/OBJ index) */
        int q;
        fprintf(stderr, "bld shown %s after %d:", pi->rec, b);
        for (q = 0; q < s->world->part_count; q++)
            if (!s->world->parts[q].hidden && strcmp(s->world->parts[q].rec, pi->rec) == 0) fprintf(stderr, " %s/%d", s->world->parts[q].model_name, s->world->parts[q].obj_index);
        fprintf(stderr, "\n");
    }
}

int msim_aim_thing(const msim *s, float yaw_deg, float cone_deg, float *distance)
{
    int b, best = -1;
    float bd = 1e30f;
    for (b = 0; b < s->bld_count; b++) {
        const struct msim_building *g = &s->bld[b];
        float cx = (g->mn[0] + g->mx[0]) * 0.5f - s->player[0], cz = (g->mn[2] + g->mx[2]) * 0.5f - s->player[2];
        float d = sqrtf(cx * cx + cz * cz), off = atan2f(cx, cz) * 180.0f / 3.14159265f - yaw_deg;
        if (g->hp <= 0 || (s->world && s->world->parts[g->intact].hidden)) continue;
        while (off > 180) off -= 360;
        while (off < -180) off += 360;
        if (fabsf(off) > cone_deg || d > 182000.0f) continue;
        if (d < bd) { bd = d; best = b; }
    }
    if (distance) *distance = bd;
    return best;
}

/* DOS MW2.EXE: at the load every thing record's +0x10 = its object's model +0x40 (0x4fd5f..0x4fdad: thing +4 -> 0x36790
 * -> +0x6c -> +0x40), the model's bounding radius from 0x37f60: the centre of the vertex box ((min + max) >> 1, integers),
 * the farthest vertex from it, its square root truncated (0x38086 fsqrt, 0x5c3c2 frndint with RC = chop, fistpl) - of the
 * vertices as loaded (OBJ scale applied, 0x4fef0); cm */
static int thing_model_radius(const mech3d_part *p)
{
    const wtb_object *o;
    int32_t mn[3], mx[3], c[3];
    double best = 0;
    int v, j;
    if (p->model.object_count < 1 || p->model.objects[0].vert_count < 1) return 0;
    o = &p->model.objects[0];
    mn[0] = mx[0] = o->verts[0].x; mn[1] = mx[1] = o->verts[0].y; mn[2] = mx[2] = o->verts[0].z;
    for (v = 1; v < o->vert_count; v++) {
        const int32_t q[3] = {o->verts[v].x, o->verts[v].y, o->verts[v].z};
        for (j = 0; j < 3; j++) { if (q[j] < mn[j]) mn[j] = q[j]; if (q[j] > mx[j]) mx[j] = q[j]; }
    }
    for (j = 0; j < 3; j++) c[j] = (mn[j] + mx[j]) >> 1;
    for (v = 0; v < o->vert_count; v++) {
        double dx = (double)(o->verts[v].x - c[0]), dy = (double)(o->verts[v].y - c[1]), dz = (double)(o->verts[v].z - c[2]);
        if (dx * dx + dy * dy + dz * dz > best) best = dx * dx + dy * dy + dz * dz;
    }
    return (int)sqrt(best);
}

int msim_inspect(msim *s, int actor, int thing)
{
    float dx, dz, r;
    /* engine 0x1001d510 (DOS 0x2a7xx): the horizontal distance (+0xc0, 0x1001d970) against the radius + 200 m; 1 inspected,
     * 2 out of range, 3 inspected before */
    if (actor >= 0 && actor < s->actor_count) {
        if (!s->inspected) return 0;
        if (s->inspected[actor]) return 3;                                 /* inspected before (DAT_1024c8ac = 3) */
        dx = (float)s->actors[actor].mech.origin[0] - s->player[0]; dz = (float)s->actors[actor].mech.origin[2] - s->player[2];
        r = (s->radius ? s->radius[actor] : 450.0f) + 20000.0f;           /* the unit's radius +0xe8 (MGEO int[6]) + 200 m (0x102474d0) */
        if (dx * dx + dz * dz >= r * r) return 2;                          /* inspected only while distance < radius + 200 m */
        s->inspected[actor] = 1;
        return 1;
    }
    if (thing >= 0 && thing < s->bld_count) {
        struct msim_building *g = &s->bld[thing];
        if (g->inspected) return 3;
        dx = (g->mn[0] + g->mx[0]) * 0.5f - s->player[0]; dz = (g->mn[2] + g->mx[2]) * 0.5f - s->player[2];
        r = 20000.0f;   /* the thing record's +0x10 + 200 m: the 3Dfx DLL never sets +0x10 (0; the loader 0x1003eb5c and the clear
                         * 0x10018920 leave it), so 200 m from its point; DOS sets it to the model's bounding radius (0x4fdad) */
        if (msim_dos_int && s->world && g->intact >= 0 && g->intact < s->world->part_count)
            r += (float)thing_model_radius(&s->world->parts[g->intact]);   /* DOS 0x2a8d2: +0x10 + 0x4e20 against +0xc0 */
        if (getenv("MERCS_STATE_DUMP")) printf("INSPECT_THING d=%.0f r=%.0f\n", (double)sqrtf(dx * dx + dz * dz), (double)r);   /* TEST hook (tests/sequences) */
        if (dx * dx + dz * dz >= r * r) return 2;   /* DOS 0x2a8e3: out of range when radius + 200 m <= the distance */
        g->inspected = 1;
        return 1;
    }
    return 0;
}

void msim_damage_building(msim *s, int b, float dmg) { float p[3] = {0, 0, 0}; if (b >= 0 && b < s->bld_count) building_damage(s, b, dmg, -1, p); }

/* a 50 m sidestep (0x10020ac0 -> 0x100204e0 probes, 0x100103e0): clear when the probe hits nothing - world or unit */
static int probe_engine(const msim *s, int self, const float p0[3], const float p1[3], int *climb, float *ox, float *oz);
struct side_ctx { const msim *s; int i; };
static int side_free(void *ctx, int side)
{
    const struct side_ctx *c = ctx;
    const world_actor *ac = &c->s->actors[c->i];
    float h = (ac->mech.heading + 90.0f * (float)side) * 3.14159265f / 180.0f, ox, oz;
    float yc = c->s->units[c->i].y + (c->s->centre_h ? c->s->centre_h[c->i] : 550.0f);
    float p0[3] = {(float)ac->mech.origin[0], yc, (float)ac->mech.origin[2]}, p1[3] = {p0[0] + sinf(h) * 5000.0f, yc, p0[2] + cosf(h) * 5000.0f};
    int climb;
    return !probe_engine(c->s, c->i, p0, p1, &climb, &ox, &oz);
}
/* a guided launch at AI mech t by a shooter of pilot level lv (the player 1): engine 0x10020ac0 */
static void missile_warning(msim *s, int t, int lv)
{
    ai_view v;
    struct side_ctx c;
    if (!s->minds || !s->ai_ok || t < 0 || t >= s->actor_count || !s->armed[t] || s->units[t].destroyed) return;
    memset(&v, 0, sizeof v);
    v.can_jump = s->units[t].jets > 0 && !s->units[t].no_jump && s->units[t].jet_fuel > 5.0f;
    v.heat = s->units[t].heat;
    v.pilot_level = s->actors[t].ai_level < 1 ? 1 : s->actors[t].ai_level > 6 ? 6 : s->actors[t].ai_level;
    v.unit_class = s->actors[t].unit_class;
    v.charge_flee_threshold = ai_mercs_gps5_threshold(s->actors[t].ai_gps5, 0);
    c.s = s; c.i = t;
    if (msim_dos_int) ai_missile_response(&s->minds[t], &v, side_free, &c);
    else ai_missile_warning(&s->minds[t], &v, lv, side_free, &c);
}

static void dos_triggered_weapons(msim *s, int actor, uint32_t started)
{
    if (!started || (actor >= 0 && s->actors[actor].ai_level > 2)) return;
    const combat_unit *u = actor < 0 ? &s->player_unit : &s->units[actor];
    /* 0x3942c checks the shooter's pilot flag then consumes a roll on
     * each admitted mount, before testing the weapon kind or target. */
    for (int slot = 0; slot < u->weapon_count; ++slot) {
        if (!(started & (1u << slot)) || mission_roll(s, 3) == 0) continue;
        int w = u->weapons[slot].weapon, target = -2;
        if (!msim_weapon_guided(w) && w != 21) continue;
        if (actor < 0) {
            float delta[3];
            target = s->player_lock_target;
            if (target < 0 || !msim_lock_delta(s, actor, target, delta)) continue;
            float yaw = atan2f(delta[0], delta[2]) * 180.0f / 3.14159265f;
            float pitch = atan2f(delta[1], hypotf(delta[0], delta[2])) * 180.0f / 3.14159265f;
            if (fabsf(wrap180(yaw - s->player_aim_yaw)) >= 15.0f ||
                fabsf(pitch - s->player_controller_pitch) >= 3.0f) continue;
        } else {
            float x, z, y, f, h;
            if (!pick_enemy(s, actor, &x, &z, &y, &f, &h, &target)) continue;
        }
        missile_warning(s, target, 1);
    }
}

static int shot_objects(msim *s, const float o[3], const float dv[3], float *tb, int *part);
static int shot_thing(const msim *s, int part);
/* the units a shot's step o..o+dv enters (0x10044f60 -> 0x100103e0): the player and actors near the segment, the
 * shooter's own skipped (+0x14). A unit's pieces stay in the collision list when it is destroyed (only blown-off ones
 * leave, 0x100156f0 -> 0x10015be0): a standing wreck stops shots (no damage). The nearest piece entered nearer than
 * *tbest (a fraction of dv) sets *tbest, *unit and *group (its location, 0 none) */
static void shot_units_part(msim *s, int owner, const float o[3], const float dv[3], float *tbest, int *unit, int *group, int *node)
{
    int i, g, part;
    float t;
    for (i = -1; i < s->actor_count; i++) {
        const mech3d *m;
        float cx, cz, ex, ez, lx, lz, len2, u, px, pz;
        if (i == owner) continue;
        if (i == -1) { if (!s->pl_mech_ok || s->player_unit.destroyed) continue; m = player_hull(s); }
        else { if (!s->armed[i] || s->units[i].body_detached) continue; m = msim_unit_hull(s, i); }
        if (i < 0 || !has_offset_hull(&s->actors[i])) {
            cx = (float)m->origin[0]; cz = (float)m->origin[2];
            /* coarse: horizontal distance from the segment to the unit < 20 m */
            ex = dv[0]; ez = dv[2]; lx = cx - o[0]; lz = cz - o[2];
            len2 = ex * ex + ez * ez;
            u = len2 > 0 ? (lx * ex + lz * ez) / len2 : 0;
            if (u < 0) u = 0;
            if (u > 1) u = 1;
            px = o[0] + ex * u - cx; pz = o[2] + ez * u - cz;
            if (px * px + pz * pz > 2000.0f * 2000.0f) continue;
        }
        /* engine 0x100103e0: the pieces' spheres (type 6, no test of their own), the nearest entry; the piece's
         * location (+0x16) takes the damage */
        if (mech3d_hull_hit_part((mech3d *)m, o, dv, mech3d_fly_mask(i < 0 ? s->player_unit.loc_gone : s->units[i].loc_gone), &t, &g, &part) && t < *tbest) {
            *tbest = t; *unit = i; *group = g;
            if (node) *node = part >= 0 && part < m->part_count ? m->parts[part].node : -1;
        }
    }
}
static void shot_units(msim *s, int owner, const float o[3], const float dv[3], float *tbest, int *unit, int *group)
{
    shot_units_part(s, owner, o, dv, tbest, unit, group, NULL);
}

static int piece_sphere(const mech3d_part *p, float sph[4]);
static int shot_part(const mech3d_part *bp, const float *sp, const float *bx,
                     const float o[3], const float dv[3], float len, float *tt);
static int shot_debris(msim *s, const float o[3], const float dv[3], float *best, int *index)
{
    float len = sqrtf(dv[0] * dv[0] + dv[1] * dv[1] + dv[2] * dv[2]);
    int i, found = 0;
    if (len <= 0) return 0;
    for (i = 0; i < s->debris_count; i++) {
        const msim_debris *d = &s->debris[i];
        const mech3d_part *source;
        mech3d_part p;
        float sphere[4], box[6], t;
        if (!d->destructible || !(source = debris_source_part(s, d))) continue;
        p = *source;
        msim_debris_transform(d, &p);
        if (d->kind == 2) p.coll = 6; /* original unit pieces retain their sphere collision type */
        if (p.coll < 0 || p.coll > 9 || p.coll == 4 || p.coll == 5 ||
            !piece_sphere(&p, sphere) || part_box(&p, box, box + 3) != 0) continue;
        if (shot_part(&p, sphere, box, o, dv, len, &t) && t < *best) {
            *best = t; *index = i; found = 1;
        }
    }
    return found;
}
/* Legacy native unit-only chord test, retained for ai_fire_clear's
 * no-program, missing-eye and zero-horizontal-range fallback. The normal
 * Mercs pre-fire gate below merges world and unit hits along the posed eye
 * ray; it has no pilot-level bypass. */
static int los_unit_first(msim *s, int self, int who, float x0, float y0, float z0, float x1, float y1, float z1)
{
    float o[3] = {x0, y0, z0}, dv[3] = {x1 - x0, y1 - y0, z1 - z0}, t = 1.0f;
    int unit = -2, group = 0;
    shot_units(s, self, o, dv, &t, &unit, &group);
    return unit != -2 && unit != who;
}
int msim_test_fire_line(msim *s, int k)   /* TEST ONLY: the actual pre-fire predicate, aimed at the player */
{
    float from[3], target[3];
    int reason = 0;
    if (k < 0 || k >= s->actor_count || !s->armed[k]) return -2;
    from[0] = (float)s->actors[k].mech.origin[0];
    from[1] = s->units[k].y + s->height[k] * 0.7f;
    from[2] = (float)s->actors[k].mech.origin[2];
    target[0] = s->player[0]; target[1] = s->player_unit.y + 950.0f * 0.55f; target[2] = s->player[2];
    return ai_fire_clear(s, k, -1, from, target, &reason) ? 1 : reason;
}
int msim_test_shot(msim *s, const float o[3], const float dv[3], int *unit, int *group, float *t)   /* TEST ONLY */
{
    *t = 2.0f; *unit = -2; *group = 0;
    shot_units(s, -2, o, dv, t, unit, group);
    return *unit != -2;
}
struct ams_context { msim *sim; int actor; };
static int32_t shot_q16(float value)
{
    double q = (double)value * 65536.0;
    if (q >= INT32_MAX) return INT32_MAX;
    if (q <= INT32_MIN) return INT32_MIN;
    return (int32_t)q;
}
static unsigned ams_random(void *opaque, unsigned bound)
{
    struct ams_context *c = opaque;
    return mission_roll(c->sim, bound);
}
static int ams_delta(const msim *s, int actor, const msim_shot *shot, int32_t d[3], int32_t v[3])
{
    int side = actor < 0 ? s->player_alliance : s->actors[actor].alliance;
    int enemy = shot->owner == -1 ? side != s->player_alliance : shot->owner >= 0 && shot->owner < s->actor_count && side != s->actors[shot->owner].alliance;
    float x = actor < 0 ? s->player[0] : (float)s->actors[actor].mech.origin[0];
    float y = actor < 0 ? s->player_unit.y + s->player_centre_h : s->units[actor].y + (s->centre_h ? s->centre_h[actor] : 550.0f);
    float z = actor < 0 ? s->player[2] : (float)s->actors[actor].mech.origin[2];
    d[0] = (int32_t)x - (int32_t)shot->x; d[1] = (int32_t)y - (int32_t)shot->y; d[2] = (int32_t)z - (int32_t)shot->z;
    v[0] = shot_q16(shot->vx); v[1] = shot_q16(shot->vy); v[2] = shot_q16(shot->vz);
    return enemy;
}
static void ams_release(void *opaque, int slot, int result)
{
    struct ams_context *c = opaque;
    msim *s = c->sim;
    combat_unit *u = c->actor < 0 ? &s->player_unit : &s->units[c->actor];
    const mech3d *m = c->actor < 0 ? (s->pl_shown_ok ? &s->pl_shown : &s->pl_mech) : &s->actors[c->actor].mech;
    combat_weapon *w = &u->weapons[slot];
    int k;
    mercs_car_record car;
    memcpy(car.bytes, s->career, sizeof car.bytes);
    mercs_car_count_shot(&car, c->actor == -1, stats_same_star(s, c->actor));
    memcpy(s->career, car.bytes, sizeof s->career);
    for (k = 0; k < s->shot_count; k++) {
        msim_shot *shot = &s->shots[k];
        int32_t delta[3], velocity[3];
        int enemy = ams_delta(s, c->actor, shot, delta, velocity);
        if (combat_ams_intercept(combat_weapon_kind(shot->weapon), enemy, shot->life > 0, delta, velocity,
                                 &shot->ams_distance, ams_random, opaque)) {
            /* Verified original quirk: the interceptor and guidance both
             * set0x8000. A homing shot therefore takes the original forced-
             * target impact path; an unguided shot bursts at its position. */
            shot->prox = 1;
        }
    }
    if (result) {
        float p[3] = {(float)m->origin[0], u->y, (float)m->origin[2]}, mount[3];
        float heading = c->actor < 0 ? s->player_facing : m->heading;
        int loc = mech3d_mount_slot(w->location);
        const float *from = mech3d_mount_world(m, loc, p, heading, mount) == 0 ? mount : p;
        s->shot_loc = w->location;
        weapon_shot_event(s, w->weapon, c->actor, 1, from);
        if (c->actor >= 0 || !s->no_player_muzzle) muzzle(s, w->weapon, from, from == mount ? m : NULL, loc, heading);
    }
}
static void ams_update(msim *s, float ticks)
{
    int actor, slot, k;
    for (actor = -1; actor < s->actor_count; actor++) {
        combat_unit *u = actor < 0 ? &s->player_unit : &s->units[actor];
        struct ams_context c = {s, actor};
        if (u->destroyed || (actor < 0 ? !s->pl_mech_ok : !s->armed[actor])) continue;
        for (slot = 0; slot < u->weapon_count; slot++) if (combat_weapon_ams(u->weapons[slot].weapon)) {
            int incoming = 0;
            if (u->weapons[slot].state == CW_READY) for (k = 0; k < s->shot_count; k++) {
                const msim_shot *shot = &s->shots[k];
                int32_t d[3], v[3];
                int enemy = ams_delta(s, actor, shot, d, v);
                if (combat_ams_threat(combat_weapon_kind(shot->weapon), enemy, shot->life > 0, d, v)) { incoming = 1; break; }
            }
            combat_ams_step(u, slot, ticks, incoming, ams_random, &c, ams_release);
        }
    }
}
static void projectiles_step(msim *s, float movement_ticks);

static void dos_jet_controller(msim *s, combat_unit *u, int jet, const mech3d *m)
{
    combat_jets_dos_fuel(u, jet, s->fx_delta_ticks);
    if (m && u->jet_on) {
        msim_jet_flames_at(s, m, (float)m->origin[0], u->y, (float)m->origin[2], m->heading);
        msim_jet_audio(s, m, u, (float)s->fx_delta_ticks);
    }
}

static void dos_player_masc(msim *s)
{
    combat_unit *u = &s->player_unit;
    const int32_t now = msim_ticks_at(s->now);
    /* DOS 0x328b6–0x32986 checks the original gait key, even if
     * speed is zero, and skips the branch while the jet input is active. */
    if (!s->player_masc || !s->player_masc_gait || u->destroyed ||
        (s->player_jet_input && !u->offline && !u->shutdown && !u->no_jump && u->jets > 0 && u->jet_fuel >= 0) ||
        now - s->player_masc_roll_at <= 182) return;
    s->player_masc_roll_at = now;
    if (mission_roll(s, 60) != 12 || u->invulnerable || u->offline || u->shutdown) return;
    s->player_masc = 0;
    if (!u->no_heat) {
        const float extra = (float)((int32_t)(u->heat_mark * 65536.0f) >> 2) / 65536.0f;
        u->heat += extra;
        u->heat_mark += extra;
    }
    if (s->on_sound) s->on_sound(s->shot_user, MERCS_SOUND_MASC_FAILED, NULL);
}

static void combat_actor_fire(msim *s, int i, float ticks)
{
    int w;
    const float pl_h = fallback_player_combat_height;
    const float lock_period = combat_lock_acquire_ticks();
    float dx, dz, from[3], to[3], ex = 0, ez = 0, ey = 0, ef = 0, eh = 0, aim_h;
    int who = -2, has_enemy;
    ai_mind *m = s->minds && s->ai_ok ? &s->minds[i] : NULL;
    if (!s->armed[i] || s->units[i].destroyed) return;
    has_enemy = pick_enemy(s, i, &ex, &ez, &ey, &ef, &eh, &who);
    (void)ef;
    aim_h = who == -1 ? s->player_unit.y + pl_h * 0.55f : ey + eh * 0.55f;   /* (a task's nav point / thing: its point) */
    dx = ex - (float)s->actors[i].mech.origin[0];
    dz = ez - (float)s->actors[i].mech.origin[2];
    from[0] = (float)s->actors[i].mech.origin[0]; from[1] = s->units[i].y + s->height[i] * 0.7f; from[2] = (float)s->actors[i].mech.origin[2];
    if (has_enemy && m) {   /* Mercs lock: DOS0x670ac / Win0x100639ad, selected weapon = combat_unit.ai_sel.
                * guided, origin distance (3D) in the weapon's window (+0x3c < d <= +0x40), within 16 degrees of the aim
                * (bearing off heading + lagged twist; pitch + elevation): 0x8000 on target; 0x40 + the profile's acquisition timer
                * when first on, counted down by dt, locked (0x80) at <= 0. Off target: 0x8000 / 0x80 cleared and the
                * timer counts back UP by dt, 0x40 cleared at the profile duration. No guided weapon selected: all cleared. */
        int sw = s->units[i].ai_sel, wid = sw >= 0 && sw < s->units[i].weapon_count ? s->units[i].weapons[sw].weapon : -1;
        /* a node task's target (who -3): a thing (kind 0x400) locks at its object's position (0x1001d2d0 ->
         * 0x100257a0); a nav point (kind 0x100) never does (0x10044560 tests +0xdc & 0x1100) */
        int nt = who == -3 ? m->node_tgt >> 16 : 0;
        float lock_delta[3] = {0, 0, 0};
        int lock_target = who == -3 && nt == 4 ? MSIM_TGT_THING(m->node_tgt & 0xffff) : who;
        if (!msim_lock_delta(s, i, lock_target, lock_delta)) wid = -1;
        if (!mercs_motion_forced_lock(s->actors[i].gps_control,
                mercs_motion_enemy_fire_chance(msim_dos_int, s->actors[i].ai_gps6), (unsigned)m->lock)) {
        m->lock &= ~0x80;
        if (wid >= 0 && msim_weapon_guided(wid)) {
            float lx = lock_delta[0], dy = lock_delta[1], lz = lock_delta[2];
            float d3 = sqrtf(lx * lx + lz * lz + dy * dy), on = 0;
            if (d3 > (float)sim_weapons[wid].field3c && d3 <= combat_weapon_range(wid)) {
                float yaw = wrap180(atan2f(lx, lz) * 180.0f / 3.14159265f - s->actors[i].mech.heading - m->twist);
                float el = atan2f(dy, sqrtf(lx * lx + lz * lz)) * 180.0f / 3.14159265f;
                on = fabsf(yaw) < 16.0f && fabsf(m->pitch - el) < 16.0f;
            }
            if ((who == -1 && s->player_unit.narc_beacon) || (who >= 0 && who < s->actor_count && s->units[who].narc_beacon)) {
                /* Mercs Win0x100639ad: a NARC-marked unit bypasses both
                 * ordinary aim/range gates and the acquisition timer. */
                m->lock_ticks = 0; m->lock |= 0x80c0;
            } else if (on) {
                m->lock |= 0x8000;
                if (!(m->lock & 0x40)) { m->lock |= 0x40; m->lock_ticks = lock_period; }
                else if (m->lock_ticks < 1.0f) { m->lock_ticks = 0; m->lock |= 0x80; }
                else m->lock_ticks -= ticks;
            } else {
                m->lock &= ~(0x8000 | 0x80);
                if (m->lock & 0x40) { m->lock_ticks += ticks; if (m->lock_ticks >= lock_period) m->lock &= ~0x40; }
            }
        } else m->lock = 0;
        }
    }
    if (m && !msim_dos_int)
        ai_fire_input(s, i, has_enemy, who, sqrtf(dx * dx + dz * dz), from, (const float[3]){ex, aim_h, ez});
    if (!m && has_enemy && who == -1 && order_attacks_player(s, i) &&
        ai_fire_clear(s, i, who, from, (const float[3]){ex, aim_h, ez}, NULL)) {
        int fw;
        /* homing only if locked when triggered (0x100437a0 / 0x100443a0): the volley latches the target in its slot */
        s->units[i].lock_target = !m || !(m->lock & 0x80) ? -2 : who >= -1 ? who
                                : who == -3 && (m->node_tgt >> 16) == 4 ? MSIM_TGT_THING(m->node_tgt & 0xffff) : -2;
        fw = combat_ai_fire(&s->units[i], sqrtf(dx * dx + dz * dz), mission_roll, s);   /* one weapon per decision (0x100232b0) */
        /* Mercs 0x100234a9: only an accepted guided fire decision rolls
         * the authored warning chance; ENEMYFIR is92 at volume100. */
        if (fw >= 0 && msim_weapon_guided(s->units[i].weapons[fw].weapon))
            msim_enemy_fire_notice(s, i, who);
    }
    {   /* engine 0x100448e0: the shot follows the shooter's aim line (no random scatter): the legs' heading + the
         * LAGGED torso twist (clamped to MGEO) and the lagged pitch, from the aim origin; aimed at the ray's point at
         * the target's distance (no AI programs; with them the aim ray below, per projectile) */
        float lim = s->twist_limit ? s->twist_limit[i] : 90.0f, rel, yaw, pit, d3;
        float tx = ex - from[0], ty = aim_h - from[1], tz = ez - from[2];
        if (m) rel = m->twist;
        else if (has_enemy) {   /* no AI programs: straight at the target within the twist limit */
            rel = wrap180(atan2f(dx, dz) * 180.0f / 3.14159265f - s->actors[i].mech.heading);
            if (lim < 360.0f) { if (rel > lim) rel = lim; if (rel < -lim) rel = -lim; }
        } else rel = 0.0f;
        yaw = (s->actors[i].mech.heading + rel) * 3.14159265f / 180.0f;
        pit = m ? m->pitch * 3.14159265f / 180.0f : has_enemy ? atan2f(ty, sqrtf(tx * tx + tz * tz)) : 0.0f;
        d3 = has_enemy ? sqrtf(tx * tx + ty * ty + tz * tz) : 50000.0f;
        to[0] = from[0] + sinf(yaw) * cosf(pit) * d3; to[1] = from[1] + sinf(pit) * d3; to[2] = from[2] + cosf(yaw) * cosf(pit) * d3;
    }
    {
        int first = 0;
        int loc = -1, hom = -2;
        /* The controller emits an already-triggered volley from its
         * aim even if the AI's target disappeared (DOS 0x66214). */
        while ((w = combat_next_projectile_h(&s->units[i], &first, &loc, &hom)) >= 0) {
            /* from the weapon's mount (POFO slot by its location), else the body point */
            float o[3] = {(float)s->actors[i].mech.origin[0], s->units[i].y, (float)s->actors[i].mech.origin[2]}, mf[3];
            const float *src = mech3d_mount_world(&s->actors[i].mech, mech3d_mount_slot(loc), o, s->actors[i].mech.heading, mf) == 0 ? mf : from;
            if (m && s->aim) {
                /* every projectile as it leaves (0x10043cc0 -> 0x10044810, AI units only): the aim ray from the EYE
                 * (unit +0x44, the EYEO node as posed: walk, lagged twist; no torso sway, mech3d.c) along the eye
                 * object's world yaw and the controller's lagged pitch (0x100449d0: +0x20 -> +0x1c replaces the
                 * eye's own pitch) sets the aim range (aim_range_step); the shot heads from its mount for the
                 * point at that range on the ray (0x100448e0) - so it lands where the eye ray meets the target, not
                 * on the target's centre */
                const mech3d *am = &s->actors[i].mech;
                float eye[3], dir[3], ey2, pr = m->pitch * 3.14159265f / 180.0f, dist, r;
                int hit;
                if (am->eye_ok) {
                    eye[0] = o[0] + am->eye_pos[0] - am->mount_from[0];
                    eye[1] = o[1] + am->eye_pos[1] - am->mount_from[1];
                    eye[2] = o[2] + am->eye_pos[2] - am->mount_from[2];
                    ey2 = atan2f(am->eye_rot[2], am->eye_rot[8]);
                } else {
                    memcpy(eye, from, sizeof eye);
                    ey2 = (am->heading + m->twist) * 3.14159265f / 180.0f;
                }
                dir[0] = sinf(ey2) * cosf(pr); dir[1] = sinf(pr); dir[2] = cosf(ey2) * cosf(pr);
                hit = aim_ray(s, i, eye, dir, &dist);
                r = aim_range_step(s, &s->aim[i], hit, dist);
                to[0] = eye[0] + dir[0] * r; to[1] = eye[1] + dir[1] * r; to[2] = eye[2] + dir[2] * r;
                if (getenv("MERCS_AI_AIM_TRACE"))   /* TEST ONLY */
                    fprintf(stderr, "aiaim %.2f actor %d w %d hit %d dist %.0f range %d conv %.0f eye %.0f %.0f %.0f yaw %.2f body %.2f pitch %.2f\n",
                            s->now / 1000.0, i, w, hit, dist, s->aim[i].range.value, r, eye[0], eye[1], eye[2], ey2 * 180.0f / 3.14159265f,
                            wrap180(am->heading + m->twist), m->pitch);
            }
            {
                msim_shot *shot = spawn_shot_h(s, w, i, src, to, 0.0f, hom);
                if (shot) {
                    shot->first = first;
                    shot->life -= combat_last_age;   /* 0x10043cc0: +0x4c - slot +0x10 */
                }
            }
            if (!msim_dos_int && has_enemy && who >= 0 && (msim_weapon_guided(w) || w == 0x15)) {   /* the target dodges (0x10020ac0 from 0x1004397b) */
                int lv = s->actors[i].ai_level < 1 ? 1 : s->actors[i].ai_level > 6 ? 6 : s->actors[i].ai_level;
                missile_warning(s, who, lv);
            }
            weapon_shot_event(s, w, i, first, src);
            if (first) muzzle(s, w, src, src == mf ? &s->actors[i].mech : NULL, mech3d_mount_slot(loc), s->actors[i].mech.heading);
        }
    }
}

static void combat_player_fire(msim *s, float ticks)
{
    int w;
    const float pl_h = fallback_player_combat_height;
    const float lock_period = combat_lock_acquire_ticks();
    /* Mercs DOS0x670ac / Win0x100639ad, per tick for the selected weapon: a guided weapon, a selected target within
     * the weapon's range window (+0x3c .. +0x40) and within 16 degrees of the torso's aim both ways: on target (0x8000);
     * held for the profile duration (DOS364, Windows362 ticks) -> locked (0x80); brief breaks retain progress */
    {
        int e = s->player_lock_target, sw = s->player_sel_w, wid = -1, in = 0;
        s->player_lock &= ~0x80;
        if (sw >= 0 && sw < s->player_unit.weapon_count) wid = s->player_unit.weapons[sw].weapon;
        float tp[3];
        /* a thing (kind 0x400) locks like a unit - 0x10044560 refuses only no target and kinds 0x100 (a nav point) /
         * 0x1000. The cached thing point is measured from the player's current body center, just like a unit. */
        int th = MSIM_IS_THING(e) && !s->player_unit.destroyed && thing_point(s, MSIM_THING_OF(e), tp);
        if (wid >= 0 && msim_weapon_guided(wid) && (th || (e >= 0 && e < s->actor_count && s->armed[e] && !s->units[e].destroyed && !s->player_unit.destroyed))) {
            float lock_delta[3] = {0, 0, 0};
            int lock_valid = msim_lock_delta(s, -1, e, lock_delta);
            float dx = lock_delta[0], dy = lock_delta[1], dz = lock_delta[2];
            float d = sqrtf(dx * dx + dz * dz + dy * dy), yaw, pit;
            if (lock_valid && d > (float)sim_weapons[wid].field3c && d <= combat_weapon_range(wid)) {
                yaw = atan2f(dx, dz) * 180.0f / 3.14159265f - s->player_aim_yaw;
                while (yaw > 180.0f) yaw -= 360.0f;
                while (yaw < -180.0f) yaw += 360.0f;
                pit = atan2f(dy, sqrtf(dx * dx + dz * dz)) * 180.0f / 3.14159265f - s->player_aim_pitch;
                in = fabsf(yaw) < 16.0f && fabsf(pit) < 16.0f;
            }
        }
        if (wid >= 0 && msim_weapon_guided(wid) && e >= 0 && e < s->actor_count && s->armed[e] &&
            !s->units[e].destroyed && !s->player_unit.destroyed && s->units[e].narc_beacon) {
            s->player_lock_ticks = 0; s->player_lock |= 0x80c0;
        } else if (in) {
            s->player_lock |= 0x8000;
            if (!(s->player_lock & 0x40)) { s->player_lock |= 0x40; s->player_lock_ticks = lock_period; }
            else if (s->player_lock_ticks < 1.0f) { s->player_lock_ticks = 0; s->player_lock |= 0x80; }
            else s->player_lock_ticks -= ticks;
        } else if (wid >= 0 && msim_weapon_guided(wid) && (e >= 0 || MSIM_IS_THING(e))) {
            /* off target / out of the window (0x10044560): 0x8000 and 0x80 cleared, the timer counts back up by dt and
             * 0x40 goes at the profile duration - so a brief break resumes where it was */
            s->player_lock &= ~(0x8000 | 0x80);
            if (s->player_lock & 0x40) { s->player_lock_ticks += ticks; if (s->player_lock_ticks >= lock_period) s->player_lock &= ~0x40; }
        } else s->player_lock = 0;   /* no guided weapon or no target: everything cleared */
    }
    /* the player fires at the crosshair target, or with none along the aim line (engine 0x100448e0: shots follow the
     * aim line; the trigger needs no target) */
    if (!s->player_unit.destroyed) {
        float d;
        int e = s->player_target >= 0 ? s->player_target : (s->player_aim_free ? -1 : msim_nearest_enemy(s, &d));
        int tgt_ok = e >= 0 && e < s->actor_count && s->armed[e] && !s->units[e].destroyed;
        if (tgt_ok || s->player_aim_free) {
            float ay = s->player_aim_yaw * 3.14159265f / 180.0f, ap = s->player_aim_pitch * 3.14159265f / 180.0f;
            float dx = tgt_ok ? (float)s->actors[e].mech.origin[0] - s->player[0] : sinf(ay) * cosf(ap) * 100000.0f;
            float dz = tgt_ok ? (float)s->actors[e].mech.origin[2] - s->player[2] : cosf(ay) * cosf(ap) * 100000.0f;
            float from[3] = {s->player[0], s->player_unit.y + pl_h * 0.7f, s->player[2]};
            float to[3];
            if (s->player_aim_free) {
                /* engine 0x10043cc0 -> 0x100448e0: every projectile as it leaves, toward a point on the CURRENT aim line
                 * (the torso's heading and tilt - the reticle) at the convergence range: the ray's hit on a mech (flags
                 * 0x300) no nearer than 2000 (0x10044810, threshold 0x10248598), else the ray's 150000 (0x10044999).
                 * So a volley still leaving while the reticle moves fans out after it (LRMs raised mid-volley arc up). */
                /* the ray starts at the EYE (0x10044950: the unit's +0x44 object, the camera's - plus the controller's
                 * +0xc4 offset, which the camera adds too, 0x1002e15e), so its line is the reticle's: the body point
                 * (6.65 m) put every converged shot 1.5-3 m under the reticle on a mech (user report). The hit range
                 * (0x10044810 -> 0x100103e0) is where the ray first enters a mech, here its parts' hulls (the shots' own
                 * test), found within the mech's bounding sphere */
                float dir[3] = {sinf(ay) * cosf(ap), sinf(ap), cosf(ay) * cosf(ap)}, best = 150000.0f;
                int hit = 0;
                if (s->player_eye_ok && !getenv("MERCS_AIM_BODY")) memcpy(from, s->player_eye, sizeof from);   /* TEST ONLY: MW2_AIM_BODY the old ray */
                /* every frame for the player (0x10019310 -> 0x1001a021): the ray's hit range (aim_ray) through the
                 * servos (aim_range_step): with nothing struck the range drifts back toward 50000 (tau 20 s) and the
                 * convergence follows the range with tau 0.2 s */
                hit = aim_ray(s, -1, from, dir, &best);
#ifdef MERCS_OPENXR
                s->player_sight_cm = best;
#endif
                best = aim_range_step(s, &s->player_aim, hit, best);
                s->player_conv = best;
                to[0] = from[0] + dir[0] * best; to[1] = from[1] + dir[1] * best; to[2] = from[2] + dir[2] * best;
            }
            else if (tgt_ok) { to[0] = (float)s->actors[e].mech.origin[0]; to[1] = s->units[e].y + s->height[e] * 0.55f; to[2] = (float)s->actors[e].mech.origin[2]; }
            else { to[0] = from[0] + dx; to[1] = from[1] + sinf(ap) * 100000.0f; to[2] = from[2] + dz; }
            /* a volley triggered now latches the target if locked (0x100437a0 / 0x10044440: slot +0x18 / +0x1c from the
             * mech's +0xdc when the controller's 0x80 is set) - its later missiles home even if the lock breaks */
            s->player_unit.lock_target = (s->player_lock & 0x80) ? s->player_lock_target : -2;
            if (s->player_attacks && !msim_dos_int) combat_trigger_mask(&s->player_unit, tgt_ok ? sqrtf(dx * dx + dz * dz) : 0.0f, s->player_fire_mask ? s->player_fire_mask : 0xFFFFFFFFu);
            {
                int first = 0;
                int loc = -1, hom = -2;
                while ((w = combat_next_projectile_h(&s->player_unit, &first, &loc, &hom)) >= 0) {
                    float o[3] = {s->player[0], s->player_unit.y, s->player[2]}, mf[3];
                    const float *src = (s->pl_shown_ok && mech3d_mount_world(&s->pl_shown, mech3d_mount_slot(loc), o, s->player_facing, mf) == 0) ||
                                       (s->pl_mech_ok && mech3d_mount_world(&s->pl_mech, mech3d_mount_slot(loc), o, s->player_facing, mf) == 0) ? mf : from;
                    if (getenv("MERCS_MUZZLE_TRACE")) {   /* tests: each player shot's start in the mech's frame (right, up, forward) */
                        float hh = s->player_facing * 3.14159265f / 180.0f, dx2 = src[0] - s->player[0], dz2 = src[2] - s->player[2];
                        fprintf(stderr, "muzzle w %d loc %d slot %d: right %.0f up %.0f fwd %.0f (%s) eye %.0f %.0f %.0f to %.0f %.0f %.0f\n", w, loc, mech3d_mount_slot(loc), dx2 * cosf(hh) - dz2 * sinf(hh), src[1] - s->player_unit.y, dx2 * sinf(hh) + dz2 * cosf(hh), src == from ? "body" : "mount", from[0], from[1], from[2], to[0], to[1], to[2]);
                    }
                    msim_shot *ns = spawn_shot_h(s, w, -1, src, to, 0.0f, hom);
                    if (ns) {
                        ns->first = first;
                        ns->life -= combat_last_age;   /* 0x10043cc0: +0x4c - slot +0x10 */
                        /* TEST ONLY: the aim line at launch. */
                        float ay2 = s->player_aim_yaw * 3.14159265f / 180.0f, ap2 = s->player_aim_pitch * 3.14159265f / 180.0f;
                        memcpy(ns->aim_o, s->player_eye_ok ? s->player_eye : from, sizeof ns->aim_o);
                        ns->aim_d[0] = sinf(ay2) * cosf(ap2); ns->aim_d[1] = sinf(ap2); ns->aim_d[2] = cosf(ay2) * cosf(ap2);
                    }
                    if (!msim_dos_int && tgt_ok && (msim_weapon_guided(w) || w == 0x15)) {
                        /* 0x10020ac0 (from 0x1004397b): the player (level 1) launching at its target - in its view: within
                         * 15 degrees of the aim - warns it */
                        float off = wrap180(atan2f(dx, dz) * 180.0f / 3.14159265f - s->player_aim_yaw);
                        if (fabsf(off) < 15.0f) missile_warning(s, e, 1);
                    }
                    s->shot_loc = loc;
                    weapon_shot_event(s, w, -1, first, src);
                    if (first && !s->no_player_muzzle)
                        muzzle(s, w, src, src != mf ? NULL : s->pl_shown_ok && (s->pl_shown.mount_ok & (1u << mech3d_mount_slot(loc))) ? &s->pl_shown : s->pl_mech_ok ? &s->pl_mech : NULL, mech3d_mount_slot(loc), s->player_facing);
                }
            }
        } else {
            while (combat_next_projectile(&s->player_unit) >= 0) {}
        }
    }
}

static void combat_step(msim *s, float dt)
{
    int i;
    const float movement_ticks = dt * COMBAT_TICKS_PER_S;
    /* DOS heat (0x2edbb), volleys (0x661f8), and lock (0x673c5)
     * read the same whole-tick delta from the mission clock. */
    const float ticks = msim_dos_int ? (float)s->fx_delta_ticks : movement_ticks;

    /* the player's collision model follows the player */
    if (s->pl_mech_ok) {
        s->pl_mech.origin[0] = (int32_t)s->player[0];
        s->pl_mech.origin[1] = (int32_t)s->player_unit.y;
        s->pl_mech.origin[2] = (int32_t)s->player[2];
        s->pl_mech.heading = s->player_facing;
        s->pl_mech.twist = s->player_twist;
        mech3d_set_aim(&s->pl_mech,s->player_controller_pitch,s->player_aim.ok?s->player_aim.conv.value:50000);
        s->pl_mech.fall_active = s->player_unit.fall_active;
        s->pl_mech.fall_pitch = s->player_unit.fall_angle;
        s->pl_mech.fall_center = (int32_t)s->player_centre_h;
        mech3d_pose(&s->pl_mech, NULL, 0);
        if (s->pl_pit_ok) {
            mech3d_copy_pose(&s->pl_pit,&s->pl_mech);
            mech3d_pose(&s->pl_pit, NULL, 0);
        }
    }
    if (msim_dos_int) {
        /* DOS main loop 0x1c6c0/0x1c6c5: existing projectiles and their
         * effects advance before a controller can launch another shot. */
        projectiles_step(s, ticks);
        nuclear_step(s, s->fx_delta_ticks);
        area_damage(s, s->fx_delta_ticks);
        dos_expire_chunks(s, s->fx_delta_ticks);
        if (s->dos_fx_world) fx_update(s->dos_fx_world, s->fx_delta_ticks);
        if (s->on_effect_tick) s->on_effect_tick(s->shot_user, s->fx_delta_ticks);
    }
    /* the fire routine (0x100437a0) runs from the controller only in state 2: not while starting up (states 0 / 1,
     * 0x1001a180 / 0x10021a50) or powered down - a queued volley waits, nothing is triggered */
    const int32_t controller_time = msim_dos_int ? s->now - (int32_t)lrintf(dt * 1000.0f) : s->now;
    /* DOS initializes the player's deadline in the first controller pass,
     * after landing and other ground sounds have drawn their rates. */
    if (s->player_online_at == INFINITY && !s->player_unit.destroyed) start_player_powerup(s);
    s->player_unit.offline = controller_time < s->player_online_at && !getenv("MERCS_NO_STARTUP");   /* the front end's test hook */
    /* The DOS state-1 callback marks first startup complete even though
     * its state-2 weapon controller will first run on the following frame. */
    if ((s->now >= s->player_online_at || !s->player_unit.offline) && !s->player_unit.shutdown)
        combat_damage_live = 1;
    for (i = 0; i < s->actor_count; i++) {
        if (s->online_at && s->online_at[i] == INFINITY && !(s->minds && s->ai_ok) && s->armed[i] &&
            !(s->powered_down && s->powered_down[i])) {
            s->online_at[i] = startup_online_at(s, startup_delay(s));
            unit_startup_sound(s, i);
        }
        s->units[i].offline = actor_controller_offline(s, i, controller_time);
    }
    if (msim_dos_int) {
        /* DOS 0x3210a checks the trigger before recycling slots and
         * before updating the selected weapon's lock (0x323d4). */
        s->player_unit.lock_target = (s->player_lock & 0x80) ? s->player_lock_target : -2;
        uint32_t mask = s->player_attacks ? (s->player_fire_mask ? s->player_fire_mask : UINT32_MAX) : 0;
        dos_triggered_weapons(s, -1, combat_player_trigger_dos(&s->player_unit, s->player_sel_w, mask));
        combat_tick_weapons(&s->player_unit, ticks);
        combat_player_fire(s, ticks);
        dos_footstep(s, -1);
        dos_jet_controller(s, &s->player_unit, s->player_jet_input, s->pl_mech_ok ? &s->pl_mech : NULL);
        dos_player_masc(s);
        combat_tick_heat(&s->player_unit, dt, ticks);
    } else combat_tick_elapsed(&s->player_unit, dt, ticks);
    for (i = 0; i < s->actor_count; i++) if (s->armed[i]) {
        /* 0x1001a180: the weapon step (0x100437a0) runs before the AI (0x10011c50) - it sees the trigger the AI left
         * last frame */
        if (msim_dos_int && s->minds && s->ai_ok) continue;
        if (s->minds && s->ai_ok) combat_ai_trigger(&s->units[i]);
        if (msim_dos_int) {
            dos_footstep(s, i);
            dos_jet_controller(s, &s->units[i], 0, &s->actors[i].mech);
        }
        combat_tick_elapsed(&s->units[i], dt, ticks);
    }
    ams_update(s, ticks);
    ammo_booms(s);
    /* A restart after overheating runs the same startup as power-on. */
    if (s->player_unit.restarted) {
        unsigned d = start_player_powerup(s);
        s->player_unit.seq_ticks = -(float)d;   /* state 0 sets c[0x23] to the online time (0x1001ab71): the overheat timer counts from it */
    }
    for (i = 0; s->online_at && i < s->actor_count; i++)
        if (s->armed[i] && s->units[i].restarted && !(msim_dos_int && s->minds && s->ai_ok)) {
            s->online_at[i] = startup_online_at(s, startup_delay(s));
            unit_startup_sound(s, i);   /* state 0 again (0x10015f50 -> 0x1001ab71) */
        }

    if (!msim_dos_int || !(s->minds && s->ai_ok))
        for (i = 0; i < s->actor_count; ++i) combat_actor_fire(s, i, ticks);
    if (!msim_dos_int) {
        combat_player_fire(s, ticks);
        projectiles_step(s, movement_ticks);
    }
}

/* DOS 0x64029–0x64087 retains Q16 velocity and applies the arithmetic
 * shift to the displacement before adding it to the integer position. */
static int32_t dos_projectile_axis(int32_t velocity, int32_t acceleration, int ticks, int32_t *next_velocity)
{
    int32_t change = (int32_t)((uint32_t)acceleration * (uint32_t)ticks);
    int32_t average = (int32_t)((uint32_t)velocity + (uint32_t)(change >> 1));
    *next_velocity = (int32_t)((uint32_t)velocity + (uint32_t)change);
    return (int32_t)(((int64_t)average * ticks) >> 16);
}

/* DOS 0x26158 and 0x24ea8 project a box impact by an integer distance
 * along a Q16 direction. The resulting point feeds the effect proximity
 * check, so a one-centimeter difference can change later random draws. */
static void dos_projectile_box_point(const mech3d_part *part, const float start[3],
                                     const float delta[3], float contact[3])
{
    float lower[3], upper[3];
    if (part->coll < 0 || part->coll > 1 || part_box(part, lower, upper) != 0) return;

    int32_t direction[3] = {(int32_t)delta[0], (int32_t)delta[1], (int32_t)delta[2]};
    int32_t length = fx_near_distance(direction[0], direction[1], direction[2]);
    if (length <= 0) return;
    if (length > 3000) {   /* 0x640ee uses the Euclidean direction for longer steps. */
        const double x = direction[0], y = direction[1], z = direction[2];
        const double exact_length = sqrt(x * x + y * y + z * z);
        const double scale = 65536.0 / exact_length;
        for (int axis = 0; axis < 3; ++axis) direction[axis] = (int32_t)(direction[axis] * scale);
        length = (int32_t)(exact_length + 0.5);
    } else dos_normalize_projectile(direction);

    int32_t distance = 0;
    for (int axis = 0; axis < 3; ++axis) {
        if (!direction[axis]) continue;
        const int64_t bound = (int32_t)(direction[axis] > 0 ? lower[axis] : upper[axis]);
        const int64_t entry = (bound - (int32_t)start[axis]) * 65536 / direction[axis];
        if (entry > length) return;
        if (entry > distance) distance = (int32_t)entry;
    }
    for (int axis = 0; axis < 3; ++axis)
        contact[axis] = start[axis] + (float)dos_q16_product(distance, direction[axis]);
}

static void projectiles_step(msim *s, float movement_ticks)
{
    char line[200];
    for (int k = 0; k < s->shot_count; k++) {
        msim_shot *sh = &s->shots[k];
        /* DOS 0x63f4c ages the shot by the whole frame. 0x63fa8 then
         * tests that frame's segment before rejecting an expired shot. */
        float total = msim_dos_int ? movement_ticks : fminf(movement_ticks, sh->life);
        float step, o[3], dv[3];
        const float particle_start[3] = {sh->x, sh->y, sh->z};
        const float guide_velocity[3] = {sh->vx, sh->vy, sh->vz};
        float tbest = 2;
        int hit_unit = -2, hit_group = 0, hit_node = -1, gone = 0, sub, nsub = msim_dos_int ? 1 : (int)ceilf(total);
        if (nsub < 1) nsub = 1;
        step = total / (float)nsub;

        for (sub = 0; sub < nsub && hit_unit == -2; sub++) {
            o[0] = sh->x; o[1] = sh->y; o[2] = sh->z;
            if (sh->prox && sh->homing == -2) {
                /* Mercs0x10049c45: AMS-flagged unguided projectiles have an
                 * impact with no unit/object classification. */
                projectile_impact(s, sh, o, 0, -2, -1);
                gone = 1; sh->life = 0; break;
            }
            if (sh->prox && sh->homing != -2) {
                /* 0x10044f60: a projectile flagged by the guidance (+0x38 & 0x8000) skips the collision test and hits its
                 * target where it is (the unit's own object, 0x1000f760: its root part's location) */
                int tg = sh->homing;
                float tq[3];
                if (MSIM_IS_THING(tg) && thing_point(s, MSIM_THING_OF(tg), tq)) {
                    /* a thing (+0x34 == 0x400): its object (0x10025780) takes the hit there - a thing's object (+2 flags
                     * 0x200) the damage (0x10046c20) at the projectile's point */
                    float hp3[3] = {sh->x, sh->y, sh->z};
                    projectile_impact(s, sh, hp3, FX_HIT_STRUCT, -2, -1);
                    building_damage(s, MSIM_THING_OF(tg), combat_weapon_damage(sh->weapon), sh->owner, hp3);
                    gone = 1;
                    sh->life = 0; sh->y = -1.0f;
                    break;
                }
                if (!MSIM_IS_THING(tg) && !(tg == -1 ? !s->pl_mech_ok : (tg < 0 || tg >= s->actor_count || !s->armed[tg]))) {
                    const mech3d *tm = tg == -1 ? &s->pl_mech : &s->actors[tg].mech;
                    hit_unit = tg; hit_group = tm->part_count > 0 && tm->parts[0].group > 0 ? tm->parts[0].group : 3; tbest = 0;
                    hit_node = tm->part_count > 0 ? tm->parts[0].node : -1;
                    dv[0] = dv[1] = dv[2] = 0;
                    break;
                }
                projectile_impact(s, sh, o, 0, -2, -1);
                gone = 1; sh->life = 0; break;
            }
            sh->age += step;
            /* 0x10044f60: p += v dt + a dt^2 / 2; v += a dt */
            const float acceleration[3] = {sh->ax, sh->ay, sh->az};
            float next_velocity[3];
            for (int axis = 0; axis < 3; ++axis) {
                if (msim_dos_int) {
                    int32_t velocity;
                    dv[axis] = (float)dos_projectile_axis(shot_q16(guide_velocity[axis]),
                        shot_q16(acceleration[axis]), (int)step, &velocity);
                    next_velocity[axis] = (float)velocity / 65536.0f;
                } else {
                    const float velocity = axis == 0 ? sh->vx : axis == 1 ? sh->vy : sh->vz;
                    dv[axis] = velocity * step + 0.5f * acceleration[axis] * step * step;
                    next_velocity[axis] = velocity + acceleration[axis] * step;
                }
            }
            shot_units_part(s, sh->owner, o, dv, &tbest, &hit_unit, &hit_group, &hit_node);
            {
                /* world objects (engine 0x10044f60 -> 0x100103e0): the NEAREST object of the collision list the step
                 * crosses - the bounding sphere first (0x10029db0), then the type's segment test (0x10010650, table
                 * 0x1024b3a8): 0 / 1 the world box (0x1000d310, a slab test - a pipe or a tank is hit anywhere in its box),
                 * 2 / 7 the faces (0x1000d7b0), 3 / 6 / 8 / 9 nothing more (no entry: 0x100107b0 - the sphere's crossing
                 * is the hit; the GOLD shield dome, the TNJ3 target spheres). A thing's object (+2 flags 0x200) takes the
                 * damage (0x10046c20); any other just stops the shot (0x400: an impact). Hidden objects (destroyed, or
                 * a destroyed object's children) are out of the list (0x10025730) */
                int part = -1, debris = -1;
                float tb = 2.0f;
                if (s->world && s->terrain) {
                    shot_objects(s, o, dv, &tb, &part);
                    /* Mercs DOS0x237d8 / retail Win0x10014768 also dispatch
                     * type5 terrain segments. Keep the existing non-terrain
                     * and aim-ray paths unchanged; merge terrain only here. */
                    shot_terrain(s, o, dv, &tb, &part);
                }
                shot_debris(s, o, dv, &tb, &debris);
                if ((part >= 0 || debris >= 0) && tb < tbest) {   /* one list: an object entered nearer than a
                                                                         * unit's piece wins */
                    hit_unit = -2;
                    float hp3[3] = {o[0] + dv[0] * tb, o[1] + dv[1] * tb, o[2] + dv[2] * tb};
                    int b2 = debris < 0 ? shot_thing(s, part) : -1;
                    if (msim_dos_int && b2 >= 0) dos_projectile_box_point(&s->world->parts[part], o, dv, hp3);
                    projectile_segment_impact(s, sh, hp3, o, dv, debris >= 0 ? 0 : b2 >= 0 ? FX_HIT_STRUCT : FX_HIT_GROUND, -2, -1);
                    if (debris >= 0) debris_damage(s, debris, (int32_t)((uint32_t)combat_weapon_damage(sh->weapon) << 16));
                    if (b2 >= 0) building_damage(s, b2, combat_weapon_damage(sh->weapon), sh->owner, hp3);
                    if (debris < 0 && sh->owner == -1 && sh->homing != -2 && getenv("MERCS_MISSILE_TRACE"))   /* TEST ONLY: a guided shot's end */
                        fprintf(stderr, "mhit %.3f object %s %.0f %.0f %.0f\n", s->now / 1000.0, s->world->parts[part].model_name, hp3[0], hp3[1], hp3[2]);
                    gone = 1;
                }
                if (gone) { sh->life = 0; sh->y = -1.0f; break; }
            }
            if (hit_unit == -2) {
                sh->x += dv[0]; sh->y += dv[1]; sh->z += dv[2];
                sh->vx = next_velocity[0]; sh->vy = next_velocity[1]; sh->vz = next_velocity[2];
                sh->life -= step;
                if (sh->life > 0 && sh->homing != -2 && sh->age > 0 && sub == nsub - 1) {
                    /* guidance (0x10045910, from 0x10044f60 after the move, with the velocity the move used): the
                     * acceleration (+0x14..+0x1c) BECOMES unit(target - p) - unit(v) - no gravity while guided - aimed at
                     * the target OBJECT's position (+0x50..+0x58; DOS 0x50d50 the same). The object's height is NOT the
                     * feet: the move 0x10019310 stores object y (0x10019fad) = ground (+0x74) + controller +0xcc (0x10019db8), the
                     * MGEO int[0] centre height (loader 0x100400b0; the altitude tape 0x100222e0 subtracts it back) - so the
                     * volley steers at the mech's centre (Mad Dog 5 m up), not its feet; within 100 cm (0x102485c4) it is
                     * flagged to hit it next tick. Speed is not held: turning costs speed. A target gone (unit flags 2 /
                     * 4): acceleration 0 and +0x34 = 0 - it flies on straight, gravity no longer applied */
                    int tg = sh->homing;
                    float tx, ty, tz;
                    float tq[3];
                    int th = MSIM_IS_THING(tg) && thing_point(s, MSIM_THING_OF(tg), tq);   /* +0x34 == 0x400: 0x100257a0, the
                                                                                             * thing's object position; flag 4 (destroyed) -> lost */
                    if (MSIM_IS_THING(tg) ? !th : tg == -1 ? s->player_unit.destroyed : (tg < 0 || tg >= s->actor_count || !s->armed[tg] || s->units[tg].destroyed)) {
                        sh->homing = -2; sh->ax = sh->ay = sh->az = 0;
                    } else {
                        if (th) { tx = tq[0]; ty = tq[1]; tz = tq[2]; }
                        else if (tg == -1) { tx = s->player[0]; ty = s->player_unit.y + s->player_centre_h; tz = s->player[2]; }
                        else { tx = (float)s->actors[tg].mech.origin[0]; ty = s->units[tg].y + (s->centre_h ? s->centre_h[tg] : 550.0f); tz = (float)s->actors[tg].mech.origin[2]; }
                        tx -= sh->x; ty -= sh->y; tz -= sh->z;
                        if (!msim_dos_int) {
                            float maximum = fmaxf(fabsf(tx), fmaxf(fabsf(ty), fabsf(tz)));
                            float distance = maximum + (fabsf(tx) + fabsf(ty) + fabsf(tz) - maximum) * 0.25f;
                            if (distance <= 100.0f) sh->prox = 1;
                        }
                        {
                            int32_t delta[3] = {(int32_t)tx, (int32_t)ty, (int32_t)tz};
                            int32_t velocity[3] = {shot_q16(guide_velocity[0]), shot_q16(guide_velocity[1]), shot_q16(guide_velocity[2])};
                            int32_t acceleration[3] = {shot_q16(sh->ax), shot_q16(sh->ay), shot_q16(sh->az)};
                            /* Original0x10049c45 computes new guidance once,
                             * after the frame's move, from its entry velocity.
                             * Native collision subdivision must not multiply
                             * the steering updates within that same frame. */
                            int near = combat_guidance(delta, velocity, acceleration, s->fx_delta_ticks,
                                                       sh->weapon == 32, combat_heat_dos);
                            if (msim_dos_int && near) sh->prox = 1;
                            sh->ax = acceleration[0] / 65536.0f; sh->ay = acceleration[1] / 65536.0f; sh->az = acceleration[2] / 65536.0f;
                        }
                    }
                }
                /* DOS0x63fa8 / retail Win0x10049c45 use the support
                 * fallback only below world zero, after a missed segment.
                 * A positive shot must not borrow the unit-support +10m
                 * window. Titanium's captured branch additionally requires
                 * nextY < support-25cm; projection still uses support itself.
                 * Collision precedes final-life retirement. */
                if (sh->y < 0.0f) {
                    float gy = msim_ground(s, sh->x, sh->z, sh->y);
                    if (sh->y < gy - combat_projectile_ground_margin()) {
                        {
                            float gp[3] = {sh->x, sh->y, sh->z};
                            /* DOS0x25038 / Win0x100267af: project on the
                             * original line, without clamping to the step.
                             * A horizontal line leaves the next point as is. */
                            if (dv[1] != 0.0f) {
                                float fraction = (gy - o[1]) / dv[1];
                                gp[0] = o[0] + dv[0] * fraction;
                                gp[1] = gy;
                                gp[2] = o[2] + dv[2] * fraction;
                            }
                            projectile_impact(s, sh, gp, FX_HIT_GROUND, -2, -1);
                            if (sh->owner == -1) aim_trace(s, sh, "ground", gp);   /* TEST ONLY */
                            if (sh->owner == -1 && sh->homing != -2 && getenv("MERCS_MISSILE_TRACE"))   /* TEST ONLY: a guided shot's end */
                                fprintf(stderr, "mhit %.3f ground %.0f %.0f %.0f\n", s->now / 1000.0, gp[0], gp[1], gp[2]);
                        }
                        gone = 1; sh->life = 0;
                        break;
                    }
                }
                if (sh->life <= 0) break;
            }
        }
        if (hit_unit != -2) {
            combat_unit *tu = hit_unit == -1 ? &s->player_unit : &s->units[hit_unit];
            float th = hit_unit == -1 ? s->player_facing : s->actors[hit_unit].mech.heading;
            float dir = atan2f(sh->vx, sh->vz) * 180.0f / 3.14159265f;
            int gone_before[8], li;
            int was = tu->destroyed, dealt;
            memcpy(gone_before, tu->loc_gone, sizeof gone_before);
            if (hit_unit == -1 && getenv("MERCS_TEST_PLHIT_GROUP")) hit_group = atoi(getenv("MERCS_TEST_PLHIT_GROUP"));   /* TEST ONLY: the location struck */
            if (hit_unit == -1 && getenv("MERCS_AI_AIM_TRACE")) {   /* TEST ONLY: where the player was struck (right, up, forward of the player) */
                float hx = o[0] + dv[0] * tbest - s->player[0], hz = o[2] + dv[2] * tbest - s->player[2], fh = s->player_facing * 3.14159265f / 180.0f;
                fprintf(stderr, "plhit %.2f from %d w %d group %d right %.0f up %.0f fwd %.0f\n", s->now / 1000.0, sh->owner, sh->weapon, hit_group,
                        hx * cosf(fh) - hz * sinf(fh), o[1] + dv[1] * tbest - s->player_unit.y, hx * sinf(fh) + hz * cosf(fh));
            }
            dealt = combat_hit(tu, sh->weapon, hit_group, th - dir, &s->rng);
            if ((sh->weapon == 28 || sh->weapon == 61) && s->on_message) {
                /* Retail message records36/37: original text and SNDS IDs. */
                if (sh->owner == -1) s->on_message(s->message_user, "Narc Lock Aquired", 601);
                else if (hit_unit == -1) s->on_message(s->message_user, "Enemy has acquired Narc beacon lock", 602);
            }
            (void)gone_before; (void)li;   /* the blown-off parts: blow_offs, each step */
            s->hits++;
            {
                mercs_car_record car;
                uint8_t alliance = (uint8_t)(hit_unit == -1 ? s->player_alliance : s->actors[hit_unit].alliance);
                memcpy(car.bytes, s->career, sizeof car.bytes);
                mercs_car_count_unit_hit(&car, alliance, sh->owner == -1,
                                         stats_same_star(s, sh->owner), hit_unit == -1,
                                         stats_same_star(s, hit_unit));
                memcpy(s->career, car.bytes, sizeof s->career);
                if (!was && tu->destroyed)
                    msim_record_unit_loss(s, hit_unit, sh->owner, tu->ejected ? 5 : 4);
            }
            if (hit_unit >= 0) {   /* career counters (MW2CAR.CFG) */
                if (sh->owner == -1) s->player_victim = hit_unit;   /* 0x10014110 */
                if (s->provoked && !s->actors[hit_unit].friendly) {
                    /* engine 0x10014110: the attacker's record says "attacking <victim>" (state 3, target); the victim's
                     * group sees it through its target choice (0x10012de0 counts enemies attacking a member) and
                     * turns on the attacker - here every armed member of the hit mech's group is provoked for 30 s */
                    int j;
                    /* a port addition (requested): the engine has no such reaction (0x10014110 records attackers only on
                     * the player's record) - off by default (the original); MW2_PROVOKE=1 turns it on */
                    for (j = 0; j < s->actor_count && getenv("MERCS_PROVOKE"); j++) {
                        float gx = (float)(s->actors[j].mech.origin[0] - s->actors[hit_unit].mech.origin[0]);
                        float gz = (float)(s->actors[j].mech.origin[2] - s->actors[hit_unit].mech.origin[2]);
                        if (s->armed[j] && !s->units[j].destroyed && !s->actors[j].friendly &&
                            (strcasecmp(s->actors[j].group, s->actors[hit_unit].group) == 0 || gx * gx + gz * gz < 60000.0f * 60000.0f))
                            s->provoked[j] = 30.0f;   /* its group, and any enemy mech within 600 m that saw it (ASSUMED radius) */
                    }
                }
            }
            {   /* Impact physics runs in headless simulation too. */
                float hp[3] = {o[0] + dv[0] * tbest, o[1] + dv[1] * tbest, o[2] + dv[2] * tbest};
                /* the flags (0x100453xx): 0x100 any unit; for the player still alive after the hit (+0x14 & 2 clear) 0x4000,
                 * and 0x2000 only when the part struck is in location 1-4 (head, right / centre / left torso: the hit
                 * part's +0x16) - an arm or a leg hit shows the plain unit effect */
                int ph = hit_unit == -1 && !tu->destroyed && hit_group >= 1 && hit_group <= 4;
                int flags = FX_HIT_UNIT | (ph ? FX_HIT_PLAYER : 0) | (combat_weapon_kind(sh->weapon) == 7 ? FX_HIT_GAUSS : 0);
                int ft = fx_impact_type(combat_weapon_visual(sh->weapon), flags);
                s->fx_player_hit = hit_unit == -1 && !tu->destroyed;   /* flag 0x4000 */
                if (sh->prox) projectile_impact(s, sh, hp, flags, hit_unit, hit_node);
                else projectile_segment_impact(s, sh, hp, o, dv, flags, hit_unit, hit_node);
                s->fx_player_hit = 0;
                if (sh->owner == -1) aim_trace(s, sh, "unit", hp);   /* TEST ONLY */
                if (sh->owner == -1 && sh->homing != -2 && getenv("MERCS_MISSILE_TRACE"))   /* TEST ONLY: a guided shot's end */
                    fprintf(stderr, "mhit %.3f unit %d group %d prox %d up %.0f\n", s->now / 1000.0, hit_unit, hit_group, tbest == 0,
                            hp[1] - (hit_unit == -1 ? s->player_unit.y : s->units[hit_unit].y));
                if (getenv("MERCS_FX_TRACE") && hit_unit == -1) fprintf(stderr, "plfx %.2f group %d type %d\n", s->now / 1000.0, hit_group, ft);   /* TEST ONLY */
                (void)was;   /* the death explosion comes from the death sequence (wrecks) */
            }
            if (s->log) {
                static const char *LOC[9] = {"?", "head", "right torso", "centre torso", "left torso", "right arm", "left arm", "right leg", "left leg"};
                if (hit_unit == -1)
                    snprintf(line, sizeof line, "%6.1fs %s hits the player's %s for %d (player %d left)%s", (double)s->now / 1000.0,
                             sh->owner == -1 ? "player" : s->actors[sh->owner].name, LOC[hit_group], dealt, combat_health(tu), tu->destroyed ? " - PLAYER DESTROYED" : "");
                else
                    snprintf(line, sizeof line, "%6.1fs %s hits %s (%s) %s for %d (%d left)%s", (double)s->now / 1000.0,
                             sh->owner == -1 ? "player" : s->actors[sh->owner].name, s->actors[hit_unit].name, s->actors[hit_unit].group,
                             LOC[hit_group], dealt, combat_health(tu), tu->destroyed ? " - DESTROYED" : "");
                s->log(s->log_user, line);
            }
            gone = 1;
        } else if (sh->life <= 0) { gone = 1; s->misses++; if (getenv("MERCS_BLD_TRACE") && sh->owner == -1) fprintf(stderr, "miss w %d at %.0f,%.0f,%.0f life %.1f\n", sh->weapon, sh->x, sh->y, sh->z, sh->life); }
        if (!gone && (s->dos_particles || s->on_particle)) {
            int kind = combat_weapon_kind(sh->weapon);
            /* DOS63fa8 and dedicated3dfx10052654: only surviving missile
             * kinds3/4/9/10/12, once after this frame's collision and move.
             * Keep the actual swept frame segment, including guided turns. */
            if (kind == 3 || kind == 4 || kind == 9 || kind == 10 || kind == 12) {
                float move[3] = {sh->x - particle_start[0], sh->y - particle_start[1], sh->z - particle_start[2]};
                projectile_particle(s, MERCS_PARTICLE_MISSILE, particle_start, move);
            }
        }
        if (gone) {
            --s->shot_count;
            if (msim_dos_int)
                memmove(&s->shots[k], &s->shots[k + 1], (size_t)(s->shot_count - k) * sizeof *sh);
            else s->shots[k] = s->shots[s->shot_count];
            k--;
        }
    }
}

int msim_aim_target(const msim *s, float aim_yaw, float cone, float *distance)
{
    int i, best = -1;
    /* a narrow cone (TARGET_AT_RETICLE, 5 degrees) reaches any distance; the wide one (the reticle's on-target test)
     * stops at weapon range */
    float range = cone <= 5.0f ? 1e9f : combat_max_range(&s->player_unit), bestoff = cone;
    for (i = 0; i < s->actor_count; i++) {
        float dx, dz, d, off;
        if (!s->armed[i] || s->units[i].destroyed || s->units[i].weapon_count == 0 || s->actors[i].friendly) continue;
        dx = (float)s->actors[i].mech.origin[0] - s->player[0];
        dz = (float)s->actors[i].mech.origin[2] - s->player[2];
        d = sqrtf(dx * dx + dz * dz);
        if (d > range || d < 1) continue;
        off = fabsf(wrap180(atan2f(dx, dz) * 180.0f / 3.14159265f - aim_yaw));
        if (off <= bestoff) { bestoff = off; best = i; if (distance) *distance = d; }
    }
    return best;
}


/* ---------------- terrain (collision types 0 and 5) ---------------- */
struct cobj; struct cpoly; struct qnode;
typedef struct { float minx, maxx, minz, maxz, top; } box_t;
typedef struct { int *idx; int n, cap; } cell_t;
typedef struct {
    box_t *wall; int nwall;    /* type 1: XZ boxes, no height limit (engine 0x1000d520) */
    float x0, z0, cs; int gw, gh;
    int nsolid;                /* fixed objects of collision types 0, 1, 2, 5, 7 */
    /* The legacy object-segment grid contains collision types0-3 and6-9.
     * Projectiles separately merge type5 terrain from co/ccell/qt_seg below;
     * type4 and negative types never hit. Store part, world box and bounding
     * sphere (vertex-box centre to farthest vertex), per50m cell. */
    int *obj; float (*obj_box)[6]; float (*obj_sph)[4]; int nobj;
    cell_t *ocell;
    int *thing_of;             /* per world part: the bld entry it is the intact object of, -1 */
    int *stamp; int stamp_now; int nparts;
    /* parts carried / animated by object tasks (`moving`): the same collision list in the engine - each object's collision
     * entry takes its new world matrix whenever the node moves (0x1000fbe0 -> 0x10029c10) - so they block walking,
     * carry the ground (type 0 tops) and the avoidance probes where they are now: part, world box (refreshed each step) */
    int *mov; float (*mov_box)[6]; int nmov;
    /* the engine's collision list (clist_build): entries in the engine's list order (clist_seq), the faces of types 2 / 5 / 7, the type 5
     * quadtrees, the fixed entries per 50 m cell */
    struct cobj *co; int nco;
    struct cpoly *cp; int ncp, capcp;
    struct qnode *qn; int nqn, capqn;
    int *qidx; int nqidx, capqidx;
    cell_t *ccell;
} terrain_t;

static void cell_add(cell_t *c, int v)
{
    if (c->n == c->cap) { c->cap = c->cap ? c->cap * 2 : 8; c->idx = realloc(c->idx, (size_t)c->cap * sizeof *c->idx); }
    c->idx[c->n++] = v;
}

static void terrain_free(terrain_t *t)
{
    int i;
    if (!t) return;
    for (i = 0; t->ocell && i < t->gw * t->gh; i++) free(t->ocell[i].idx);
    free(t->wall);
    free(t->obj); free(t->obj_box); free(t->obj_sph); free(t->ocell); free(t->thing_of); free(t->stamp);
    for (i = 0; t->ccell && i < t->gw * t->gh; i++) free(t->ccell[i].idx);
    free(t->ccell); free(t->co); free(t->cp); free(t->qn); free(t->qidx);
    free(t->mov); free(t->mov_box); free(t);
}

static void terrain_release(void *t) { terrain_free((terrain_t *)t); }

static void clist_build(terrain_t *t, const mech3d *w, const int *seq, int nseq);
static terrain_t *terrain_build(const mech3d *w, const int *seq, int nseq)
{
    terrain_t *t = calloc(1, sizeof *t);
    int i, k, j, capw = 0;
    float minx = 1e30f, maxx = -1e30f, minz = 1e30f, maxz = -1e30f;
    if (!t) return NULL;
    for (i = 0; i < w->part_count; i++) {
        const mech3d_part *p = &w->parts[i];
        const wtb_object *o;
        float bmn[3] = {1e30f, 1e30f, 1e30f}, bmx[3] = {-1e30f, -1e30f, -1e30f};
        if ((p->coll != 0 && p->coll != 1 && p->coll != 2 && p->coll != 5 && p->coll != 7) || p->model.object_count < 1 || p->hidden || p->moving) continue;
        o = &p->model.objects[0];
        for (k = 0; k < o->vert_count; k++) {
            float q[3];
            part_vertex(p, &o->verts[k], q);
            for (j = 0; j < 3; j++) { if (q[j] < bmn[j]) bmn[j] = q[j]; if (q[j] > bmx[j]) bmx[j] = q[j]; }
        }
        if (bmn[0] > bmx[0]) continue;
        t->nsolid++;   /* counted: the collision list's fixed entries (clist_build) */
        if (p->coll == 1) {   /* engine type 1 (0x1000d520): an XZ box (msim_wall_at, tools) */
            if (t->nwall == capw) { capw = capw ? capw * 2 : 64; t->wall = realloc(t->wall, (size_t)capw * sizeof *t->wall); }
            t->wall[t->nwall].minx = bmn[0]; t->wall[t->nwall].maxx = bmx[0]; t->wall[t->nwall].minz = bmn[2]; t->wall[t->nwall].maxz = bmx[2];
            t->wall[t->nwall].top = bmx[1];
            t->nwall++;
        }
        if (bmn[0] < minx) minx = bmn[0];
        if (bmx[0] > maxx) maxx = bmx[0];
        if (bmn[2] < minz) minz = bmn[2];
        if (bmx[2] > maxz) maxz = bmx[2];
    }
    for (i = 0; i < w->part_count; i++) {   /* the projectiles' objects */
        const mech3d_part *p = &w->parts[i];
        const wtb_object *o;
        float bmn[3] = {1e30f, 1e30f, 1e30f}, bmx[3] = {-1e30f, -1e30f, -1e30f}, c[3], r2 = 0;
        if (p->coll < 0 || p->coll > 9 || p->coll == 4 || p->coll == 5 || p->model.object_count < 1 || p->hidden || p->moving) continue;
        o = &p->model.objects[0];
        if (o->vert_count < 1) continue;
        for (k = 0; k < o->vert_count; k++) {
            float q[3];
            part_vertex(p, &o->verts[k], q);
            for (j = 0; j < 3; j++) { if (q[j] < bmn[j]) bmn[j] = q[j]; if (q[j] > bmx[j]) bmx[j] = q[j]; }
        }
        for (j = 0; j < 3; j++) c[j] = (bmn[j] + bmx[j]) * 0.5f;
        for (k = 0; k < o->vert_count; k++) {
            float q[3], d2;
            part_vertex(p, &o->verts[k], q);
            d2 = (q[0] - c[0]) * (q[0] - c[0]) + (q[1] - c[1]) * (q[1] - c[1]) + (q[2] - c[2]) * (q[2] - c[2]);
            if (d2 > r2) r2 = d2;
        }
        t->obj = realloc(t->obj, (size_t)(t->nobj + 1) * sizeof *t->obj);
        t->obj_box = realloc(t->obj_box, (size_t)(t->nobj + 1) * sizeof *t->obj_box);
        t->obj_sph = realloc(t->obj_sph, (size_t)(t->nobj + 1) * sizeof *t->obj_sph);
        if (!t->obj || !t->obj_box || !t->obj_sph) { terrain_free(t); return NULL; }
        t->obj[t->nobj] = i;
        for (j = 0; j < 3; j++) { t->obj_box[t->nobj][j] = bmn[j]; t->obj_box[t->nobj][3 + j] = bmx[j]; t->obj_sph[t->nobj][j] = c[j]; }
        t->obj_sph[t->nobj][3] = sqrtf(r2);
        t->nobj++;
        if (bmn[0] < minx) minx = bmn[0];
        if (bmx[0] > maxx) maxx = bmx[0];
        if (bmn[2] < minz) minz = bmn[2];
        if (bmx[2] > maxz) maxz = bmx[2];
    }
    for (i = 0; i < w->part_count; i++) {   /* the moving parts in the collision list (boxes filled by mov_refresh) */
        const mech3d_part *p = &w->parts[i];
        float bmn[3], bmx[3];
        if (!p->moving || p->coll < 0 || p->coll > 9 || p->coll == 4 || p->model.object_count < 1 || p->model.objects[0].vert_count < 1) continue;
        if (!(t->mov = realloc(t->mov, (size_t)(t->nmov + 1) * sizeof *t->mov))
            || !(t->mov_box = realloc(t->mov_box, (size_t)(t->nmov + 1) * sizeof *t->mov_box))) { terrain_free(t); return NULL; }
        t->mov[t->nmov++] = i;
        if (part_box(p, bmn, bmx) == 0) {
            if (bmn[0] < minx) minx = bmn[0];
            if (bmx[0] > maxx) maxx = bmx[0];
            if (bmn[2] < minz) minz = bmn[2];
            if (bmx[2] > maxz) maxz = bmx[2];
        }
    }
    t->nparts = w->part_count;
    if (!t->nwall && !t->nsolid && !t->nobj && !t->nmov) { terrain_free(t); return NULL; }
    t->cs = 5000.0f;
    t->x0 = minx; t->z0 = minz;
    if (!(maxx >= minx) || !(maxz >= minz) || maxx - minx > 4.0e8f || maxz - minz > 4.0e8f) { terrain_free(t); return NULL; }
    t->gw = (int)((maxx - minx) / t->cs) + 1; t->gh = (int)((maxz - minz) / t->cs) + 1;
    if (t->gw > 4096) t->gw = 4096;
    if (t->gh > 4096) t->gh = 4096;
    t->ocell = calloc((size_t)t->gw * (size_t)t->gh, sizeof *t->ocell);
    t->stamp = calloc((size_t)(w->part_count > 0 ? w->part_count : 1), sizeof *t->stamp);
    if (!t->ocell || !t->stamp) { terrain_free(t); return NULL; }
    for (i = 0; i < t->nobj; i++) {   /* each object in the cells its sphere's square covers */
        const float *sp = t->obj_sph[i];
        int cx0 = (int)((sp[0] - sp[3] - t->x0) / t->cs), cx1 = (int)((sp[0] + sp[3] - t->x0) / t->cs);
        int cz0 = (int)((sp[2] - sp[3] - t->z0) / t->cs), cz1 = (int)((sp[2] + sp[3] - t->z0) / t->cs), cx, cz;
        if (cx0 < 0) cx0 = 0;
        if (cz0 < 0) cz0 = 0;
        if (cx1 >= t->gw) cx1 = t->gw - 1;
        if (cz1 >= t->gh) cz1 = t->gh - 1;
        for (cz = cz0; cz <= cz1; cz++)
            for (cx = cx0; cx <= cx1; cx++) cell_add(&t->ocell[cz * t->gw + cx], i);
    }
    clist_build(t, w, seq, nseq);
    return t;
}


/* ---------------- the engine's collision list (0x1024b320): walking, the ground and the AI probes ----------------
 * Every world object of collision type 0-3 or 5-9 is one entry, in the engine's order - the last created first (msim
 * clist_seq: 0x1000db80 / 0x1000dc60 insert at the head) - the moving ones where they are now: a moving object keeps its
 * place, 0x1000fbe0 -> 0x10029c10 only re-centres its sphere (+0x34..0x3c from the matrix) and bumps its version +0x48.
 * Per type (table 0x1024b3a8: point test / segment test / ground): 0 the world box (0x1000d1b0 / 0x1000d310 / its top
 * 0x1000d1f0), 1 the box (0x1000d520 / 0x1000d310 / none), 2 and 7 the faces (0x1000d6b0 / 0x1000d7b0 / none), 4 nothing
 * (0x1000d580 / 0x1000d590), 5 the polygon terrain through a quadtree (0x1000d640 / 0x1000d680 -> 0x1000ccf0 /
 * 0x1000d690 -> 0x1000cf80), 3, 6, 8, 9 the bounding sphere (no entries: 0x100107b0). A face is the polygon with the
 * Mercs normal (DOS 0x45988 / Windows 0x1001cfba, from its vertices as built;
 * see eng_poly_normal) and its first vertex. */
typedef struct cpoly { float v[WTB_MAX_POLY_VERTS][3]; int n; float nrm[3]; float mn[3], mx[3]; } cpoly_t;
typedef struct qnode { int32_t r[6]; int ch[4]; int np, p0; } qnode_t;   /* integer cm: x0 x1 y0 y1 z0 z1; np > 0: a leaf */
typedef struct cobj { int part, type, moving; float box[6], sph[4], lsph[4]; int p0, np, root; } cobj_t;

/* Original Mercs DOS 0x45988 / 0x48003, retail Windows 0x1001cfba /
 * 0x1001b971: recompute each polygon's Q29 normal from its already scaled
 * model vertices, then apply the existing native world rotation. The shared
 * constructor selects by the cross product's bit index, not its float area:
 * a large ice-sheet polygon must not overflow an int area and keep (1,0,0).
 * Native collision consumers still use float normals and world transforms. */
static int eng_poly_normal(const mech3d_part *wp, const wtb_poly *pg, float nw[3])
{
    const wtb_object *o = &wp->model.objects[0];
    int32_t fixed[3];
    float n[3];
    int j;
    if (pg->n < 3 || wtb_mercs_normal_q29(o, pg, fixed) != 0) return 0;
    for (j = 0; j < 3; j++) n[j] = (float)((double)fixed[j] / 536870912.0);
    if (wp->has_rot) {
        const float *R = wp->rot;
        for (j = 0; j < 3; j++) nw[j] = R[3 * j] * n[0] + R[3 * j + 1] * n[1] + R[3 * j + 2] * n[2];
    } else {
        float c = cosf(wp->yaw * 3.14159265f / 180.0f), sn = sinf(wp->yaw * 3.14159265f / 180.0f);
        nw[0] = c * n[0] + sn * n[2]; nw[1] = n[1]; nw[2] = -sn * n[0] + c * n[2];
    }
    return 1;
}

/* a part's polygons as engine faces (world vertices, normal, extent) */
static void cpoly_fill(cpoly_t *c, const mech3d_part *wp, const wtb_poly *pg, const float nrm[3])
{
    int j, a;
    c->n = pg->n > WTB_MAX_POLY_VERTS ? WTB_MAX_POLY_VERTS : pg->n;
    for (a = 0; a < 3; a++) { c->mn[a] = 3.4e38f; c->mx[a] = -3.4e38f; c->nrm[a] = nrm[a]; }
    for (j = 0; j < c->n; j++) {
        part_vertex(wp, &wp->model.objects[0].verts[pg->idx[j]], c->v[j]);
        for (a = 0; a < 3; a++) { if (c->v[j][a] < c->mn[a]) c->mn[a] = c->v[j][a]; if (c->v[j][a] > c->mx[a]) c->mx[a] = c->v[j][a]; }
    }
}

/* point in polygon on two axes (0x10010a90 x / z, 0x100110d0 y / z, 0x10010db0 x / y) */
static int cpoly_in(const cpoly_t *p, int a, int b, float x, float y)
{
    int i, j, c = 0;
    for (i = 0, j = p->n - 1; i < p->n; j = i++) {
        const float *P = p->v[i], *Q = p->v[j];
        if ((P[b] > y) != (Q[b] > y) && x < (Q[a] - P[a]) * (y - P[b]) / (Q[b] - P[b]) + P[a]) c = !c;
    }
    return c;
}

/* The original transformed vertices are integer cm (DOS 0x47c58 / retail
 * Windows 0x1001b550): Q29 dot products round to nearest, with half ties toward
 * +infinity. Keep the quadtree in that domain, even though the native posed
 * geometry is floating point. This quantization does not recover precision
 * already lost in a native pose matrix. Nonrepresentable geometry cannot
 * produce an original int32 quadtree; refuse it before a float-to-int cast. */
static int qt_bounds(const float in[6], int32_t out[6])
{
    int k;
    for (k = 0; k < 6; k++) {
        double v = floor((double)in[k] + 0.5);
        if (!isfinite(v) || v < -2147483648.0 || v > 2147483647.0) return 0;
        out[k] = (int32_t)v;
    }
    return 1;
}

/* DOS 0x24458 / retail Windows 0x10025417: 32-bit ADD, then SAR 1.
 * The unsigned sum deliberately wraps; widening first would change the
 * original overflow cases, and C's signed division would truncate negative
 * odd sums instead of rounding them down. */
static int32_t qt_midpoint(int32_t lo, int32_t hi)
{
    uint32_t bits = (uint32_t)lo + (uint32_t)hi;
    int64_t half = (int64_t)(bits >> 1);
    if (bits & UINT32_C(0x80000000)) half -= INT64_C(2147483648);
    return (int32_t)half;
}

/* the quadtree of a type 5 object (0x1000c550 / 0x1000c640): the root is the vertex box and always splits; a child takes
 * the lower half of its parent's x / z range [lo, mid] or the upper [mid + 1, hi] (bits 0 / 1 of its index), exists only
 * when both ranges are non-empty, and is a leaf of the polygons whose extent touches its rectangle (in polygon order,
 * their y range; none: y 0 - 0) unless more than 25 do: then it splits again (y range from its children) */
static int qt_new(terrain_t *t)
{
    if (t->nqn == t->capqn) {
        qnode_t *q = realloc(t->qn, (size_t)(t->capqn ? t->capqn * 2 : 256) * sizeof *q);
        if (!q) return -1;
        t->qn = q; t->capqn = t->capqn ? t->capqn * 2 : 256;
    }
    memset(&t->qn[t->nqn], 0, sizeof t->qn[0]);
    t->qn[t->nqn].ch[0] = t->qn[t->nqn].ch[1] = t->qn[t->nqn].ch[2] = t->qn[t->nqn].ch[3] = -1;
    return t->nqn++;
}
static int qt_child(terrain_t *t, const cobj_t *o, int parent, int b)
{
    int32_t r[6], ylo = INT32_MAX, yhi = -INT32_MAX, pr[6], mx, mz;
    int k, cnt = 0, list[25], ni, c;
    memcpy(pr, t->qn[parent].r, sizeof pr);
    mx = qt_midpoint(pr[0], pr[1]); mz = qt_midpoint(pr[4], pr[5]);
    if (!(b & 1)) { r[0] = pr[0]; r[1] = mx; } else { r[1] = pr[1]; r[0] = mx + 1; }
    if (!(b & 2)) { r[4] = pr[4]; r[5] = mz; } else { r[5] = pr[5]; r[4] = mz + 1; }
    if (!(r[0] < r[1] && r[4] < r[5])) return -1;
    for (k = 0; k < o->np; k++) {
        const cpoly_t *p = &t->cp[o->p0 + k];
        float extent[6] = {p->mn[0], p->mx[0], p->mn[1], p->mx[1], p->mn[2], p->mx[2]};
        int32_t box[6];
        if (!qt_bounds(extent, box)) continue;
        if (!(box[0] <= r[1] && r[0] <= box[1] && box[4] <= r[5] && r[4] <= box[5])) continue;
        if (++cnt > 25) break;
        list[cnt - 1] = k;
        if (box[2] < ylo) ylo = box[2];
        if (box[3] > yhi) yhi = box[3];
    }
    if ((ni = qt_new(t)) < 0) return -1;
    t->qn[ni].r[0] = r[0]; t->qn[ni].r[1] = r[1]; t->qn[ni].r[4] = r[4]; t->qn[ni].r[5] = r[5];
    if (cnt > 25) {
        ylo = INT32_MAX; yhi = -INT32_MAX;
        for (c = 0; c < 4; c++) {
            int ch = qt_child(t, o, ni, c);
            t->qn[ni].ch[c] = ch;
            if (ch < 0) continue;
            if (t->qn[ch].r[3] > yhi) yhi = t->qn[ch].r[3];
            if (t->qn[ch].r[2] < ylo) ylo = t->qn[ch].r[2];
        }
        if (ylo == INT32_MAX) ylo = yhi = 0;
        t->qn[ni].r[2] = ylo; t->qn[ni].r[3] = yhi;
        return ni;
    }
    if (cnt == 0) ylo = yhi = 0;
    t->qn[ni].r[2] = ylo; t->qn[ni].r[3] = yhi;
    if (t->nqidx + cnt > t->capqidx) {
        int nc = t->capqidx ? t->capqidx * 2 : 1024, *q;
        while (nc < t->nqidx + cnt) nc *= 2;
        if (!(q = realloc(t->qidx, (size_t)nc * sizeof *q))) return ni;
        t->qidx = q; t->capqidx = nc;
    }
    t->qn[ni].p0 = t->nqidx; t->qn[ni].np = cnt;
    for (k = 0; k < cnt; k++) t->qidx[t->nqidx++] = o->p0 + list[k];
    return ni;
}

static void clist_build(terrain_t *t, const mech3d *w, const int *seq, int nseq)
{
    int i, k, j;
    t->co = calloc((size_t)(w->part_count > 0 ? w->part_count : 1), sizeof *t->co);
    if (!t->co) return;
    for (i = 0; i < w->part_count; i++) {
        const mech3d_part *p = &w->parts[i];
        const wtb_object *o;
        cobj_t *c;
        float bmn[3] = {3.4e38f, 3.4e38f, 3.4e38f}, bmx[3] = {-3.4e38f, -3.4e38f, -3.4e38f}, lmn[3] = {3.4e38f, 3.4e38f, 3.4e38f}, lmx[3] = {-3.4e38f, -3.4e38f, -3.4e38f}, r2 = 0, l2 = 0;
        if (p->coll < 0 || p->coll > 9 || p->coll == 4 || p->hidden || p->model.object_count < 1 || p->model.objects[0].vert_count < 1) continue;
        o = &p->model.objects[0];
        c = &t->co[t->nco];
        memset(c, 0, sizeof *c);
        c->part = i; c->type = p->coll; c->moving = p->moving; c->root = -1;
        for (k = 0; k < o->vert_count; k++) {
            float q[3], lq[3] = {(float)o->verts[k].x, (float)o->verts[k].y, (float)o->verts[k].z};
            part_vertex(p, &o->verts[k], q);
            for (j = 0; j < 3; j++) {
                if (q[j] < bmn[j]) bmn[j] = q[j];
                if (q[j] > bmx[j]) bmx[j] = q[j];
                if (lq[j] < lmn[j]) lmn[j] = lq[j];
                if (lq[j] > lmx[j]) lmx[j] = lq[j];
            }
        }
        for (j = 0; j < 3; j++) { c->box[2 * j] = bmn[j]; c->box[2 * j + 1] = bmx[j]; c->sph[j] = (bmn[j] + bmx[j]) * 0.5f; c->lsph[j] = (lmn[j] + lmx[j]) * 0.5f; }
        for (k = 0; k < o->vert_count; k++) {   /* the bounding sphere (+0x34 / +0x40): the box centre, the farthest vertex */
            float q[3], d2 = 0, e2 = 0, lq[3] = {(float)o->verts[k].x, (float)o->verts[k].y, (float)o->verts[k].z};
            part_vertex(p, &o->verts[k], q);
            for (j = 0; j < 3; j++) { d2 += (q[j] - c->sph[j]) * (q[j] - c->sph[j]); e2 += (lq[j] - c->lsph[j]) * (lq[j] - c->lsph[j]); }
            if (d2 > r2) r2 = d2;
            if (e2 > l2) l2 = e2;
        }
        c->sph[3] = sqrtf(r2); c->lsph[3] = sqrtf(l2);
        if (!c->moving && (c->type == 2 || c->type == 5 || c->type == 7)) {
            c->p0 = t->ncp;
            for (k = 0; k < o->poly_count; k++) {
                const wtb_poly *pg = &o->polys[k];
                float nrm[3];
                if (pg->n < 3 || !eng_poly_normal(p, pg, nrm)) continue;
                if (t->ncp == t->capcp) {
                    cpoly_t *q = realloc(t->cp, (size_t)(t->capcp ? t->capcp * 2 : 1024) * sizeof *q);
                    if (!q) break;
                    t->cp = q; t->capcp = t->capcp ? t->capcp * 2 : 1024;
                }
                cpoly_fill(&t->cp[t->ncp++], p, pg, nrm);
            }
            c->np = t->ncp - c->p0;
        }
        t->nco++;
    }
    if (seq && nseq == w->part_count) {   /* list order: the last created first (msim clist_seq; ties keep world order) */
        int a, b;
        for (a = 1; a < t->nco; a++) {
            cobj_t q = t->co[a];
            int sq = seq[q.part];
            for (b = a; b > 0 && seq[t->co[b - 1].part] < sq; b--) t->co[b] = t->co[b - 1];
            t->co[b] = q;
        }
    }
    for (i = 0; i < t->nco; i++) {   /* the type 5 quadtrees (after the polygon array stops moving) */
        cobj_t *c = &t->co[i];
        int r, b;
        int32_t bounds[6];
        if (c->type != 5 || c->moving) continue;
        if (!qt_bounds(c->box, bounds)) continue;
        if ((r = qt_new(t)) < 0) break;
        memcpy(t->qn[r].r, bounds, sizeof bounds);
        c->root = r;
        for (b = 0; b < 4; b++) { int ch = qt_child(t, c, r, b); t->qn[r].ch[b] = ch; }
    }
    t->ccell = calloc((size_t)t->gw * (size_t)t->gh, sizeof *t->ccell);
    for (i = 0; t->ccell && i < t->nco; i++) {   /* each fixed entry in the cells its box covers (in list order) */
        const cobj_t *c = &t->co[i];
        int cx0, cx1, cz0, cz1, cx, cz;
        if (c->moving) continue;
        cx0 = (int)((c->box[0] - t->x0) / t->cs); cx1 = (int)((c->box[1] - t->x0) / t->cs);
        cz0 = (int)((c->box[4] - t->z0) / t->cs); cz1 = (int)((c->box[5] - t->z0) / t->cs);
        if (cx0 < 0) cx0 = 0;
        if (cz0 < 0) cz0 = 0;
        if (cx1 >= t->gw) cx1 = t->gw - 1;
        if (cz1 >= t->gh) cz1 = t->gh - 1;
        for (cz = cz0; cz <= cz1; cz++)
            for (cx = cx0; cx <= cx1; cx++) cell_add(&t->ccell[cz * t->gw + cx], i);
    }
}

/* a moving entry where it is now: its world box (terrain_t mov_box) and bounding sphere */
static int cobj_now(const msim *s, const cobj_t *c, float box[6], float sph[4])
{
    const terrain_t *t = (const terrain_t *)s->terrain;
    const mech3d_part *p;
    int k;
    if (!c->moving) { memcpy(box, c->box, sizeof c->box); memcpy(sph, c->sph, sizeof c->sph); return 1; }
    if (!s->world || c->part >= s->world->part_count) return 0;
    p = &s->world->parts[c->part];
    if (p->hidden) return 0;
    for (k = 0; k < t->nmov; k++) if (t->mov[k] == c->part) break;
    if (k == t->nmov || t->mov_box[k][0] < -1e29f) return 0;
    box[0] = t->mov_box[k][0]; box[1] = t->mov_box[k][3]; box[2] = t->mov_box[k][1];
    box[3] = t->mov_box[k][4]; box[4] = t->mov_box[k][2]; box[5] = t->mov_box[k][5];
    {
        wtb_vertex v;
        memset(&v, 0, sizeof v);
        v.x = (int32_t)lrintf(c->lsph[0]); v.y = (int32_t)lrintf(c->lsph[1]); v.z = (int32_t)lrintf(c->lsph[2]);
        part_vertex(p, &v, sph);
        sph[3] = c->lsph[3];
    }
    return 1;
}

/* the list entries that may hold point / segment (x0, z0) - (x1, z1): the fixed ones of the cells it crosses and the
 * moving ones, in list order; returns the count (out has room for n) */
static int clist_near(const msim *s, float x0, float z0, float x1, float z1, int *out, int n)
{
    terrain_t *t = (terrain_t *)s->terrain;
    int cnt = 0, cx0, cx1, cz0, cz1, cx, cz, k, a, b;
    if (!t || !t->co) return 0;
    if (x1 < x0) { float q = x0; x0 = x1; x1 = q; }
    if (z1 < z0) { float q = z0; z0 = z1; z1 = q; }
    t->stamp_now++;
    if (t->ccell) {
        cx0 = (int)floorf((x0 - t->x0) / t->cs); cx1 = (int)floorf((x1 - t->x0) / t->cs);
        cz0 = (int)floorf((z0 - t->z0) / t->cs); cz1 = (int)floorf((z1 - t->z0) / t->cs);
        if (cx0 < 0) cx0 = 0;
        if (cz0 < 0) cz0 = 0;
        if (cx1 >= t->gw) cx1 = t->gw - 1;
        if (cz1 >= t->gh) cz1 = t->gh - 1;
        for (cz = cz0; cz <= cz1; cz++)
            for (cx = cx0; cx <= cx1; cx++) {
                const cell_t *c = &t->ccell[cz * t->gw + cx];
                for (k = 0; k < c->n; k++) {
                    int ci = c->idx[k], pi = t->co[ci].part;
                    if (t->stamp[pi] == t->stamp_now) continue;
                    t->stamp[pi] = t->stamp_now;
                    if (cnt < n) out[cnt++] = ci;
                }
            }
    }
    for (k = 0; k < t->nco; k++)   /* the moving ones, and every sphere (its reach can pass its box) */
        if ((t->co[k].moving || t->co[k].type == 6) && t->stamp[t->co[k].part] != t->stamp_now && cnt < n) {
            t->stamp[t->co[k].part] = t->stamp_now;
            out[cnt++] = k;
        }
    for (a = 1; a < cnt; a++)   /* list order */
        for (b = a; b > 0 && out[b - 1] > out[b]; b--) { int q = out[b]; out[b] = out[b - 1]; out[b - 1] = q; }
    return cnt;
}

/* engine 0x1000cf80 on a type 5 object's quadtree: inside the root rectangle, the first polygon (in polygon order) of
 * the leaf with a normal y above 0 (the float's bits as an int > 0) that holds (x, z) gives the height on its plane through
 * its first vertex (0x1000fff0); none gives 0. Original ground queries use integer cm, so the adjacent inclusive
 * children leave no integer gap. Native fractional contact-response queries remain floating point and can still lie
 * strictly between an integer midpoint and midpoint+1; that is a native-domain limitation, not an original hole. */
static int qt_ground(const terrain_t *t, int ni, float x, float z, float *h, const float **nrm)
{
    const qnode_t *q;
    int k;
    if (ni < 0) return 0;
    q = &t->qn[ni];
    if (x < q->r[0] || x > q->r[1] || z < q->r[4] || z > q->r[5]) return 0;
    if (q->np > 0) {
        for (k = 0; k < q->np; k++) {
            const cpoly_t *p = &t->cp[t->qidx[q->p0 + k]];
            if (p->nrm[1] > 0.0f && cpoly_in(p, 0, 2, x, z)) {
                *h = p->v[0][1] - ((x - p->v[0][0]) * p->nrm[0] + (z - p->v[0][2]) * p->nrm[2]) / p->nrm[1];
                *nrm = p->nrm;
                return 1;
            }
        }
        *h = 0.0f; *nrm = NULL;
        return 1;
    }
    for (k = 0; k < 4; k++) if (qt_ground(t, q->ch[k], x, z, h, nrm)) return 1;
    *h = 0.0f; *nrm = NULL;
    return 1;
}

/* ---- segments (0x1000ae00: start, end, end - start, the unit direction, the length) ---- */
typedef struct { float p[3], e[3], d[3], u[3], len; } eseg_t;
static void eseg_set(eseg_t *g, const float p[3], const float e[3])
{
    int a;
    for (a = 0; a < 3; a++) { g->p[a] = p[a]; g->e[a] = e[a]; g->d[a] = e[a] - p[a]; }
    g->len = sqrtf(g->d[0] * g->d[0] + g->d[1] * g->d[1] + g->d[2] * g->d[2]);
    for (a = 0; a < 3; a++) g->u[a] = g->len > 0 ? g->d[a] / g->len : 0.0f;
}
static void eseg_len(eseg_t *g, float L)   /* 0x1000b060 / 0x1000b160: the end moved to length L along the direction */
{
    int a;
    g->len = L;
    for (a = 0; a < 3; a++) { g->e[a] = g->p[a] + g->u[a] * L; g->d[a] = g->e[a] - g->p[a]; }
}

/* the slab test (0x1000b230 per axis; 0x1000d310 / 0x1000ccf0): the latest entry (x, then y, then z on a tie), the
 * earliest exit; an entry before the start counts as 0 (a segment starting inside the box hits it at once); the exit
 * no later than the length. *axis: the entry's axis */
static int eseg_slab(const eseg_t *g, const float b[6], float *tin, int *axis)
{
    float tn = -3.4e38f, tx = 3.4e38f;
    int a, ax = 0;
    for (a = 0; a < 3; a++) {
        float lo = b[2 * a], hi = b[2 * a + 1], en, ex;
        if (fabsf(g->u[a]) < 1e-7f) {
            if (g->p[a] < lo || g->p[a] > hi) return 0;
            en = -3.4e38f; ex = 3.4e38f;
        } else {
            en = (lo - g->p[a]) / g->u[a]; ex = (hi - g->p[a]) / g->u[a];
            if (ex < en) { float q = en; en = ex; ex = q; }
        }
        if (a == 0) { tn = en; tx = ex; }
        else { if (tn < en) { tn = en; ax = a; } if (ex < tx) tx = ex; }
    }
    if (tx < tn) return 0;
    if (tn < 0) tn = 0;
    if (g->len < tx) tx = g->len;
    if (tx < tn) return 0;
    *tin = tn; *axis = ax;
    return 1;
}

/* a face (0x10010830): crossed from its front (direction . normal < 0, the start more than 1e-7 in front of it) within
 * the segment's present length, the crossing inside the polygon (projected on the plane of the normal's largest
 * component, 0x100109e0); the segment then ends there */
static int eseg_poly(const cpoly_t *p, eseg_t *g, float n[3])
{
    float dn = p->nrm[0] * g->u[0] + p->nrm[1] * g->u[1] + p->nrm[2] * g->u[2], f, t, Q[3];
    if (!(dn < 0.0f) || p->n < 3) return 0;
    f = p->nrm[0] * (g->p[0] - p->v[0][0]) + p->nrm[1] * (g->p[1] - p->v[0][1]) + p->nrm[2] * (g->p[2] - p->v[0][2]);
    if (f < 1e-7f) return 0;
    t = -(f / dn);
    if (!(t >= 1e-7f) || t > g->len) return 0;
    Q[0] = g->p[0] + g->u[0] * t; Q[1] = g->p[1] + g->u[1] * t; Q[2] = g->p[2] + g->u[2] * t;
    {
        float ax = fabsf(p->nrm[0]), ay = fabsf(p->nrm[1]), az = fabsf(p->nrm[2]);
        int in = ax < ay && az < ay ? cpoly_in(p, 0, 2, Q[0], Q[2]) : az < ax ? cpoly_in(p, 1, 2, Q[1], Q[2]) : cpoly_in(p, 0, 1, Q[0], Q[1]);
        if (!in) return 0;
    }
    eseg_len(g, t);
    n[0] = p->nrm[0]; n[1] = p->nrm[1]; n[2] = p->nrm[2];
    return 1;
}

/* a type 5 quadtree (0x1000ccf0 / 0x1000ced0): node boxes by the slab test; a leaf - its first polygon crossed; an inner
 * node - the nearest of its children's hits (each tried with the whole segment). The normal left is the last face
 * crossed (the engine's DAT_1024b408), not necessarily the nearest */
static int qt_seg(const terrain_t *t, int ni, eseg_t *g, float n[3])
{
    const qnode_t *q;
    float tn, bounds[6];
    int ax, k;
    if (ni < 0) return 0;
    q = &t->qn[ni];
    for (k = 0; k < 6; k++) bounds[k] = (float)q->r[k];
    if (!eseg_slab(g, bounds, &tn, &ax)) return 0;
    if (q->np > 0) {
        for (k = 0; k < q->np; k++) if (eseg_poly(&t->cp[t->qidx[q->p0 + k]], g, n)) return 1;
        return 0;
    }
    {
        float best = 3.4e38f;
        eseg_t keep = *g;
        for (k = 0; k < 4; k++) {
            eseg_t gc = *g;
            if (qt_seg(t, q->ch[k], &gc, n) && gc.len < best) { best = gc.len; keep = gc; }
        }
        if (best < 2147483648.0f) { *g = keep; return 1; }
        return 0;
    }
}

/* 0x10029db0: the bounding sphere's entry along the segment - 10 when the start is inside, 3.4e38 when it misses or
 * lies past the end, 0 when the projection is shorter than the radius */
static float eseg_sphere(const float sp[4], const eseg_t *g)
{
    float v[3] = {sp[0] - g->p[0], sp[1] - g->p[1], sp[2] - g->p[2]}, c2, b, tp, e;
    if (!(sp[3] >= 1e-7f)) return 3.4e38f;
    c2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2] - sp[3] * sp[3];
    if (c2 < 0) return 10.0f;
    b = v[0] * g->d[0] + v[1] * g->d[1] + v[2] * g->d[2];
    if (b < 0) return 3.4e38f;
    tp = b / g->len;
    if (tp * tp - c2 < 0) return 3.4e38f;
    e = tp - sp[3];
    if (e < 0) return 0.0f;
    if (g->len <= e) return 3.4e38f;
    return e;
}

/* one entry against the segment (0x10010650 with its type's segment test); the segment ends at the hit, n the hit's
 * normal (DAT_1024b408..410) */
static int cobj_seg(const msim *s, const cobj_t *c, const float box[6], const float sph[4], float ent, eseg_t *g, float n[3])
{
    const terrain_t *t = (const terrain_t *)s->terrain;
    if (!(g->len > 0.0f)) return 1;
    switch (c->type) {
    case 0: case 1: {   /* 0x1000d310: the box; the normal on the entry axis against the move */
        float tn;
        int ax;
        if (!eseg_slab(g, box, &tn, &ax)) return 0;
        eseg_len(g, tn);
        n[0] = n[1] = n[2] = 0;
        n[ax] = g->d[ax] > 0.0f ? -1.0f : 1.0f;   /* end - start after the cut (so +1 for a hit at the start itself) */
        return 1;
    }
    case 2: case 7: {   /* 0x1000d7b0: the first face crossed, in polygon order */
        int k;
        if (c->moving) {   /* where the path task has it now */
            const mech3d_part *p = &s->world->parts[c->part];
            const wtb_object *o = &p->model.objects[0];
            for (k = 0; k < o->poly_count; k++) {
                cpoly_t cp;
                float nrm[3];
                if (o->polys[k].n < 3 || !eng_poly_normal(p, &o->polys[k], nrm)) continue;
                cpoly_fill(&cp, p, &o->polys[k], nrm);
                if (eseg_poly(&cp, g, n)) return 1;
            }
            return 0;
        }
        for (k = 0; k < c->np; k++) if (eseg_poly(&t->cp[c->p0 + k], g, n)) return 1;
        return 0;
    }
    case 5:   /* 0x1000d680 -> 0x1000ccf0 */
        return c->root >= 0 && qt_seg(t, c->root, g, n);
    default: {   /* 3, 6, 8, 9: 0x100107b0 - the sphere: hit at its entry (the end stays when the entry is 0), the normal
                  * from its centre to the start (entry 10: the start inside) or to the end */
        const float *q;
        float l;
        if (ent > 0.0f) eseg_len(g, ent);
        q = ent == 10.0f ? g->p : g->e;
        n[0] = q[0] - sph[0]; n[1] = q[1] - sph[1]; n[2] = q[2] - sph[2];
        l = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (l > 0) { n[0] /= l; n[1] /= l; n[2] /= l; }
        return 1;
    }
    }
}

/* The DOS probe's broad phase (MW2.EXE 0x1c3f0 -> 0x3a745, integer cm): an entry whose bounding sphere holds the start
 * is a candidate (entry 10); otherwise the dot product of (centre - start) with the segment is summed as 64-bit products
 * dx*sx + dy*sy, then + dz*sz with add / adc, and a carry out of that last add (jae 0x3a7de) rejects the entry as an
 * "overflow". The products are signed, so the carry is set whenever the two partial sums differ in sign and the total is
 * >= 0, or both are negative: a thing ahead is seen only when its centre lies ahead in x AND in z of the probe's own
 * direction (or a component is 0) - the rest only once the start is inside their sphere, i.e. at contact. DOSBox TNJ4
 * (the 100 m step-0 probe called from the kph readout): 0 all the way to S_1BQDAS, 1 only at contact; with the jae
 * patched to jmp the probe sees things from range everywhere (and the autopilot wanders off course). Returns 1 when the
 * DOS code rejects the entry */
static int dos_broad_reject(const float sph[4], const float p0[3], const float p1[3])
{
    double dx = (double)sph[0] - p0[0], dy = (double)sph[1] - p0[1], dz = (double)sph[2] - p0[2], r = sph[3];
    double a, b;
    if (dx * dx + dy * dy + dz * dz < r * r) return 0;   /* inside: 10 */
    a = dx * ((double)p1[0] - p0[0]) + dy * ((double)p1[1] - p0[1]);
    b = dz * ((double)p1[2] - p0[2]);
    return (a < 0 && b < 0) || ((a < 0) != (b < 0) && a + b >= 0);
}

/* the list against a segment. walk = 1: a unit's move (0x10010530) - type 6 left out (0x1000be60 takes those), every
 * entry whose sphere is entered before the hit found so far is tested with the whole segment and its hit replaces the
 * one found so far even when farther; walk = 0: a probe (0x100103e0) - the nearest hit; walk = 2: the same probe with the
 * DOS broad phase. *t: the hit's length along the segment, *ci: the
 * entry */
static int clist_seg(const msim *s, const float p0[3], const float p1[3], int walk, float *t, float n[3], int *ci)
{
    const terrain_t *tt = (const terrain_t *)s->terrain;
    eseg_t g0;
    int cand[4096], nc, k, hit = -1;
    float best = 3.4e38f;
    if (!tt || !tt->co) return 0;
    eseg_set(&g0, p0, p1);
    if (!(g0.len > 0.0f)) return 0;
    nc = clist_near(s, p0[0], p0[2], p1[0], p1[2], cand, 4096);
    for (k = 0; k < nc; k++) {
        const cobj_t *c = &tt->co[cand[k]];
        float box[6], sph[4], e, nn[3] = {0, 1, 0};
        eseg_t g;
        if (walk == 1 && c->type == 6) continue;
        if (!cobj_now(s, c, box, sph)) continue;
        if (tt->thing_of && c->part < tt->nparts && tt->thing_of[c->part] >= 0 && s->bld[tt->thing_of[c->part]].hp <= 0) continue;
        if (walk == 2 && dos_broad_reject(sph, p0, p1)) continue;
        e = eseg_sphere(sph, &g0);
        if (!(e < best)) continue;
        g = g0;
        if (!cobj_seg(s, c, box, sph, e, &g, nn)) continue;
        if (walk != 1 && !(g.len < best)) continue;
        best = g.len; hit = cand[k];
        n[0] = nn[0]; n[1] = nn[1]; n[2] = nn[2];
    }
    if (hit < 0) return 0;
    *t = best; *ci = hit;
    return 1;
}


/* Mercs DOS0x36eb0 / Win0x1004c350. Select the
 * actual task identity, including a command which precedes node_tgt in
 * pick_enemy. Nav points do not own a collision entry. */
static int ai_fire_target(const msim *s, int self, int who)
{
    int code;
    if (who >= -1) return who;
    if (who != -3) return -2;
    if (s->cmd && s->cmd_target && s->cmd[self] == MSIM_CMD_ATTACK)
        code = command_code(s->cmd_target[self]);
    else if (s->minds) code = s->minds[self].node_tgt;
    else return -2;
    return (code >> 16) == 4 ? MSIM_TGT_THING(code & 0xffff) : -2;
}

static int ai_fire_clear(msim *s, int self, int who, const float from[3], const float target[3], int *reason)
{
    const mech3d *eye_model = &s->actors[self].mech;
    const ai_mind *mind = s->minds && s->ai_ok ? &s->minds[self] : NULL;
    float dx = target[0] - (float)eye_model->origin[0], dz = target[2] - (float)eye_model->origin[2];
    float range, bearing, ray_length, direction_len, eye[3], end[3], dv[3], normal[3], distance;
    float nearest = 3.4e38f;
    int32_t qdir[3];
    int k, ci, owner = -2, hit = 0, selected = ai_fire_target(s, self, who);
    ai_horizontal_geometry(dx, dz, &range, &bearing);
    /* Preserve the existing no-program/no-eye/zero-horizontal-range path.
     * Original zero-length queries take a distinct point service, whose
     * geometry/exclusion semantics are outside this bounded experiment. */
    if (reason) *reason = 0;
    if (!mind || !eye_model->eye_ok || !(range > 0) || mech3d_aim_direction(eye_model, mind->pitch, qdir) != 0) {
        if (los_blocked(s, from[0], from[1], from[2], target[0], target[1], target[2])) {
            if (reason) *reason = -1;
            return 0;
        }
        return !los_unit_first(s, self, who, from[0], from[1], from[2], target[0], target[1], target[2]);
    }
    /* Argument2=1: the original's body+twist front half-plane, inclusive. */
    if (fabsf(wrap180(bearing - eye_model->heading - mind->twist)) > 90.0f) {
        if (reason) *reason = -3;
        return 0;
    }
    direction_len = sqrtf((float)qdir[0] * (float)qdir[0] + (float)qdir[1] * (float)qdir[1] + (float)qdir[2] * (float)qdir[2]);
    if (!(direction_len > 0)) { if (reason) *reason = -3; return 0; }
    for (k = 0; k < 3; k++) {
        float current_origin = k == 1 ? s->units[self].y : (float)eye_model->origin[k];
        eye[k] = current_origin + eye_model->eye_pos[k] - eye_model->mount_from[k];
        /* 0x36f10 scales the existing Q16 aim basis by the cached
         * horizontal range and rounds each component to centimeters. */
        dv[k] = msim_dos_int ? (float)dos_q16_product((int32_t)range, qdir[k]) :
                              (float)qdir[k] * range / direction_len;
        end[k] = eye[k] + dv[k];
    }
    ray_length = msim_dos_int ? sqrtf(dv[0] * dv[0] + dv[1] * dv[1] + dv[2] * dv[2]) : range;
    if (!(ray_length > 0)) return 1;
    /* One nearest result across world and posed unit hulls, not a world
     * veto followed by a separate unit veto. clist_seg includes terrain
     * type5 and the current moving-world geometry. Native float hit tests
     * are reused; this does not establish fixed-point terrain parity. */
    if (clist_seg(s, eye, end, msim_dos_int ? 2 : 0, &distance, normal, &ci)) {
        const terrain_t *tt = (const terrain_t *)s->terrain;
        /* Direct native GT mapping only. Original recursive creation-order
         * ownership is not retained by this loader and is not reconstructed
         * from ancestor/bld indices. See tests/fixtures/ai-fire-los/. */
        int thing = shot_thing(s, tt->co[ci].part);
        nearest = distance; hit = 1; owner = thing >= 0 ? MSIM_TGT_THING(thing) : -2;
        if (reason) *reason = -1;
    }
    for (k = -1; k < s->actor_count; k++) {
        const mech3d *hull;
        const combat_unit *unit;
        float fraction;
        int group;
        if (k == self) continue;
        if (k < 0) { if (!s->pl_mech_ok || s->player_unit.body_detached) continue; hull = player_hull(s); unit = &s->player_unit; }
        else { if (s->units[k].body_detached) continue; hull = msim_unit_hull(s, k); unit = &s->units[k]; }
        /* Standing wrecks and units with no remaining weapon still own
         * collision pieces. Hidden/blown-off pieces are excluded by the
         * existing hull test. No live pose or AI state is advanced here. */
        if (hull && mech3d_hull_hit((mech3d *)hull, eye, dv, mech3d_fly_mask(unit->loc_gone), &fraction, &group) &&
            fraction * ray_length < nearest) {
            nearest = fraction * ray_length; hit = 1; owner = k;
            if (reason) *reason = 0;
        }
    }
    {   /* Registered detached pieces are retyped0x50 by original
         * Win0x1007c066 and are ordinary blockers, not the former owner. */
        float fraction = nearest < 3.4e38f ? nearest / ray_length : 2.0f;
        int debris = -1;
        if (shot_debris(s, eye, dv, &fraction, &debris)) {
            hit = 1; owner = -2;
            if (reason) *reason = -1;
        }
    }
    /* Original equal hits retain collision-list order. These split native
     * inventories do not encode global unit/world insertion order: exact
     * cross-class ties remain explicitly outside this correction's proof. */
    return !hit || (selected != -2 && owner == selected);
}

/* engine 0x1000be60: before the move's segment, the unit's new centre against the type 6 entries (spheres - vehicles,
 * dropships, towers): closer than the two radii (the unit's +0xe8 and the sphere's +0x40) it is set on the sphere's
 * surface along the line from its centre (no direction: +z), the first such in list order. (Class 0x50 spheres are
 * knocked away instead, 0x10015230 / 0x10015920, and do not stop it - no world object has class 0x50.) */
static int sphere_push(const msim *s, const float c[3], float R, float out[3], float n[3], int *ci)
{
    const terrain_t *t = (const terrain_t *)s->terrain;
    int k;
    if (!t || !t->co) return 0;
    for (k = 0; k < t->nco; k++) {
        const cobj_t *o = &t->co[k];
        float box[6], sph[4], d[3], dl, rr;
        if (o->type != 6 || !cobj_now(s, o, box, sph)) continue;
        if (t->thing_of && o->part < t->nparts && t->thing_of[o->part] >= 0 && s->bld[t->thing_of[o->part]].hp <= 0) continue;
        d[0] = c[0] - sph[0]; d[1] = c[1] - sph[1]; d[2] = c[2] - sph[2];
        dl = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]); rr = R + sph[3];
        if (!(dl < rr)) continue;
        if ((s->world->parts[o->part].objtype & 0xf0) == 0x50) return 0;
        if (dl < 1e-7f) { n[0] = 0; n[1] = 0; n[2] = 1.0f; }
        else { n[0] = d[0] / dl; n[1] = d[1] / dl; n[2] = d[2] / dl; }
        out[0] = sph[0] + n[0] * rr; out[1] = sph[1] + n[1] * rr; out[2] = sph[2] + n[2] * rr;
        *ci = k;
        return 1;
    }
    return 0;
}

/* the servo 0x1003b7e0: value += elapsed ticks x (target - value) / T, never past the target (snaps within 1e-7 of it) */
static float drive_servo(float cur, float tgt, float T, float ticks)
{
    float d = tgt - cur, inc = ticks * d / T;
    if (fabsf(d) < 1e-7f || fabsf(inc) >= fabsf(d)) return tgt;
    return cur + inc;
}
/* The engine's throttle-to-speed chain (traced session 12; was a DOS-fitted ramp). Every mech, player and AI alike:
 *  - 0x1001a180: throttle target c[0x12] = 1/64 + input +8 x c[0x2c] (stop 1/64, full 2/64; 1/64 + 1/512 turning on the
 *    spot); state != 2 (starting / shut down): c[0x12] = 1/64 and the drive c[10] = 0;
 *  - servo +0x44 (init 0x100190d0: 1/64, T = 0.2 s x 181 = 36.2 ticks, the same for every mech; stepped once a frame in
 *    0x100190d0 by 0x1003b7e0): c[0x13] follows c[0x12];
 *  - drive c[10] = (c[0x13] - 1/64) x c[0x22] (walk MP x 105.49 cm/tick at full), 0 below 1/2048 over the stop level
 *    (1/32 of full), x -0.5 in the reverse sequence (+0x84 == 2, input +0x2f), x 1.5 with MASC (top passed in);
 *  - servo +0x24 (T 36.2 ticks at init, 0x100190d0 / reset 0x10018a20): c[0xb] follows c[10]; 0x1001a180 sets its T to
 *    90.5 ticks (DOS 0x5b) while the mech's animation key carries flag 0x10 (object +0x80 bit 2, set on entering such a
 *    key, 0x1000dec0 area; Timber Wolf walk keys 6 / 9, run 16 / 19) and nothing sets it back: the first acceleration of
 *    a mission is quick, later ones slower;
 *  - 0x10019310 grounded: the velocity c[0x3d] / c[0x3f] approaches heading x c[0xb] by (target - v) / max(45, frame
 *    ticks) per tick, i.e. v += min(ticks, 45) / 45 x (target - v) per frame (DOS 0x26bxx the same, / 0x2d).
 * DOSBox (YELLSCN1, Timber Wolf from rest, FULL preset; 14-tick frames, ZMBV capture): 10 / 25 / 46 / 64 / 73 / 81 / 85 / 88
 * kph at 0.26 / 0.39 / 0.56 / 0.71 / 0.84 / 1.0 / 1.19 / 1.36 s after the throttle bar moved, top 90 - the port with this
 * rule at 30 fps: 14 / 27 / 50 / 63 / 72 / 80 / 86 / 88 (T 90.5 throughout would reach only ~64 at 1 s). The velocity is
 * kept along the heading
 * (the engine's vector lags the heading by the same 45-tick rule in a turn - not modelled). */
int msim_dos_int = 0;
/* The DOS edition's throttle servo (MW2.EXE 0x49b80, set up by 0x49b40 from 0x266e0): the same rule in integers - c[0x13]
 * in 16.16 with the stop level 0x400 and full 0x400 over it (the units here: 1/1024 of full), tau = chop(0.2 x 182) = 36
 * (0x49b49 x 182.0 at 0x9342c, 0x5c3c2 chop), step = (frame ticks x (target - value)) / 36 by imul / idiv (toward zero),
 * snapped to the target when it reaches it. The truncation stalls the servo once frame ticks x |diff| < 36: it stops short
 * of the target by a frame-rate dependent amount (frames of 14+ ticks 2 units or less, 6-7 ticks (30 fps) 5, 3 ticks 11).
 * The port normalises it to the 30 fps reference: no step while 6 x |diff| < 36 (|diff| 5 or less), and at least one
 * unit otherwise (higher frame rates). DOSBox YELLSCN1 (Timber Wolf, start heading 158, from STOP): presets 3 / 7 / 9 read
 * 30 / 70 / 90 kph at 1024x768 (~5 fps), 28 / 69 / 90 in MCGA at cycles 40000 (~30 fps) - 339 - 5 = 334 and 791 - 5 =
 * 786 units through the readout's estimate (0x32085) give 28 / 69 */
static float dos_thr_servo(float cur, float tgt, float ticks)
{
    long v = lrintf(cur * 1024.0f), t = lrintf(tgt * 1024.0f), d = t - v, st;
    if (6 * labs(d) < 36) return cur;   /* stalled (at 30 fps: |diff| <= 5) */
    st = (long)(ticks * (float)d) / 36;
    if (st == 0) st = d > 0 ? 1 : -1;
    if (labs(st) >= labs(d)) return (float)t / 1024.0f;
    return (float)(v + st) / 1024.0f;
}
void msim_drive_step(float *thr, float *spd, float *vel, float thr_target, float rev, float top, int drive, int slow, float ticks)
{
    float c10;
    if (!drive) thr_target = 0;
    /* DOS: tau 36 / 0x5b = 91 ticks (0x266e0 chop(0.2 x 182), 0x27f.. 0x5b); the 3Dfx DLL 36.2 / 90.5 (x 181) */
    *thr = msim_dos_int ? dos_thr_servo(*thr, thr_target, ticks) : drive_servo(*thr, thr_target, 36.2f, ticks);
    c10 = (!drive || fabsf(*thr) < 1.0f / 32.0f) ? 0.0f : *thr * top * (*thr < 0 ? 0.5f : 1.0f) * rev;
    *spd = drive_servo(*spd, c10, slow ? (msim_dos_int ? 91.0f : 90.5f) : (msim_dos_int ? 36.0f : 36.2f), ticks);
    *vel += (*spd - *vel) * (ticks < 45.0f ? ticks / 45.0f : 1.0f);
}
/* DOS MW2.EXE keeps c[0x22] as an integer (cm/tick per 1/65536 of throttle over the stop level 0x400): walk MP x
 * 0x697e98 (105.49 in 16.16) rounded (0x4cd46), then (c22 << 16) / the gravity ratio 0x957b4, truncated (0x26973); the
 * ratio is (0x957b0 << 16) / 0x794 (0x14f67), 0x957b0 = PLNT g (16.16) x 0x794 (0.0296) rounded (PLNT handler). Full
 * throttle (0x400 over the stop level) = c22 / 64 cm/tick. Timber Wolf (5 MP) on YELL (0.9 g): 527 -> 585 = 9.1406
 * cm/tick (the 3Dfx DLL's floats: 9.1575). No clamp either way (low gravity speeds mechs up): DOSBox ORANSCN1 (0.6 g)
 * FULL at heading 180 - Timber Wolf (5 MP) 133 kph, Nova NVA00STD (6 MP) 160; Nova THROTTLE_8 124, THROTTLE_7 106 */
float msim_top_speed(int walk_mp, float gravity_g)
{
    int64_t g16 = (int64_t)lrintf(gravity_g * 65536.0f), grav = (g16 * 0x794 + 0x8000) >> 16;
    int64_t ratio = grav > 0 ? (grav << 16) / 0x794 : 65536, c22 = ((int64_t)walk_mp * 0x697e98 + 0x8000) >> 16;
    if (ratio <= 0) ratio = 65536;
    c22 = (c22 << 16) / ratio;
    return (float)c22 / 64.0f * 182.0f;
}
/* DOS 0x4684c: THROTTLE_STOP .. _FULL (actions 0x1a + n) set the input +8 to n x 113 (16.16), so FULL is 1017 / 1024 of
 * the 0x400 full scale - 0.68 % short; the 3Dfx DLL (0x10038133) uses n / 576 exactly. DOSBox YELLSCN1 confirms the DOS
 * value: the Timber Wolf's FULL top reads 90 / 84 / 82 / 91 kph at headings 158 / 142 / 128 / 193 degrees, which only
 * 1017 x 585 / 65536 = 9.078 cm/tick (59.5 km/h) gives through the readout's estimate (60 km/h gives 91 / 84 / 84 / 91) */
float msim_throttle_preset(int n) { return (float)(n * 113) / 1024.0f; }
/* The directional jets' drag (DOS 0x26ba2..0x26cxx; 3Dfx 0x100194fa..0x10019618 the same in floats): L = c[0x22] x 0x1400 /
 * 2 (2.5 x the top walking speed, 16.16), L2 = L^2 >> 16 rounded, k = ((T - ((T << 16) / L) / 3) << 16) / (L2 - (3 L >> 2)),
 * B = ((T - (k L2 >> 16 rounded)) << 16) / L, all truncating; drag = (k S >> 16 + B) S >> 16 - so the terminal speed is
 * ~L as in the floats, but k is a few units (Nova on ORAN: k = 3 for the floats' 3.85, B = +33 for -1.6), which slows
 * the middle of the climb: DOSBox ORANSCN1 Nova, backward jets from rest, 144 / 207 / 267 kph at 0.92 / 1.42 / 1.92 s -
 * the integers give 149 / 215 / 267, the floats 154 / 223 / 277 */
void msim_jet_drag(float thrust, float top_cm_s, float *k, float *B)
{
    int64_t T = lrintf(thrust * 65536.0f), c22 = lrintf(top_cm_s * 64.0f / 182.0f), L = c22 * 0x1400 / 2, L2, TL, u58, den, ki, u12;
    *k = *B = 0;
    if (T < 1 || L < 1) return;
    L2 = ((L * L) >> 16) + (((L * L) >> 15) & 1);
    TL = (T << 16) / L;
    u58 = T - TL / 3;
    den = L2 - ((L * 3) >> 2);
    if (den == 0) return;
    ki = (u58 << 16) / den;
    u12 = T - (((ki * L2) >> 16) + (((ki * L2) >> 15) & 1));
    *k = (float)ki / 65536.0f;
    *B = (float)((u12 * 65536) / L) / 65536.0f;
}
float msim_ground(const msim *s, float x, float z, float y) { return msim_ground_n(s, x, z, y, NULL); }
float msim_draw_y(const msim *s, int i)
{
    if (i < 0 || i >= s->actor_count) return 0.0f;
    return s->units[i].y;
}

int msim_wall_at(const msim *s, float x, float z, float n[3])
{
    const terrain_t *t = s ? (const terrain_t *)s->terrain : NULL;
    int k;
    if (!t) return 0;
    for (k = 0; k < t->nwall; k++) {
        const box_t *b = &t->wall[k];
        if (x < b->minx || x > b->maxx || z < b->minz || z > b->maxz) continue;
        if (n) {   /* the face nearest the point: its outward normal */
            float dl = x - b->minx, dr = b->maxx - x, dn = z - b->minz, df = b->maxz - z, m = fminf(fminf(dl, dr), fminf(dn, df));
            n[0] = m == dl ? -1.0f : m == dr ? 1.0f : 0.0f; n[1] = 0; n[2] = m == dn ? -1.0f : m == df ? 1.0f : 0.0f;
        }
        return 1;
    }
    return 0;
}

/* the projectile segment o..o+dv against the world objects (see combat_step): the nearest hit's fraction and part */
/* one collision-list object against the step o..o+dv (0x100103e0): its bounding sphere sp, world box bx; *tt the hit */
static int shot_one(msim *s, int pi, const float *sp, const float *bx, const float o[3], const float dv[3], float len, float *tt)
{
    const terrain_t *t = (const terrain_t *)s->terrain;
    const mech3d_part *bp = &s->world->parts[pi];
    if (bp->hidden) return 0;
    if (t && t->thing_of && pi < t->nparts && t->thing_of[pi] >= 0 && s->bld[t->thing_of[pi]].hp <= 0) return 0;
    return shot_part(bp, sp, bx, o, dv, len, tt);
}

static int shot_part(const mech3d_part *bp, const float *sp, const float *bx,
                     const float o[3], const float dv[3], float len, float *tt)
{
    float cxs, cys, czs, c2, pr, ent, t0 = 0.0f, t1 = 1.0f;
    int j, out = 0;
    if (bp->hidden) return 0;
    /* 0x10029db0: inside -> 10 cm, else (projection - radius), past the step's end -> no hit */
    cxs = sp[0] - o[0]; cys = sp[1] - o[1]; czs = sp[2] - o[2];
    c2 = cxs * cxs + cys * cys + czs * czs - sp[3] * sp[3];
    if (sp[3] < 1e-7f) return 0;
    if (c2 < 0) ent = 10.0f;
    else {
        pr = (cxs * dv[0] + cys * dv[1] + czs * dv[2]) / len;
        if (pr < 0 || pr * pr - c2 < 0) return 0;
        ent = pr - sp[3];
        if (ent < 0) ent = 0;
        if (ent >= len) return 0;
    }
    if (bp->coll == 3 || bp->coll == 6 || bp->coll == 8 || bp->coll == 9) { *tt = ent / len < 1.0f ? ent / len : 1.0f; return 1; }
    for (j = 0; j < 3 && !out; j++) {   /* the world box */
        if (fabsf(dv[j]) < 1e-6f) { if (o[j] < bx[j] || o[j] > bx[3 + j]) out = 1; continue; }
        {
            float ta = (bx[j] - o[j]) / dv[j], tc = (bx[3 + j] - o[j]) / dv[j];
            if (ta > tc) { float tq = ta; ta = tc; tc = tq; }
            if (ta > t0) t0 = ta;
            if (tc < t1) t1 = tc;
            if (t0 > t1) out = 1;
        }
    }
    if (out) return 0;
    if (bp->coll == 0 || bp->coll == 1) { *tt = t0; return 1; }
    {
        mech3d one;
        memset(&one, 0, sizeof one);
        one.parts = (mech3d_part *)bp;
        one.part_count = 1;
        return seg_mech(&one, o, dv, tt);
    }
}

static int shot_objects(msim *s, const float o[3], const float dv[3], float *tb, int *part)
{
    terrain_t *t = (terrain_t *)s->terrain;
    float len = sqrtf(dv[0] * dv[0] + dv[1] * dv[1] + dv[2] * dv[2]), lo[2], hi[2];
    int cx0, cx1, cz0, cz1, cx, cz, found = 0;
    if (!s->world || len <= 0) return 0;
    if (s->paths) {   /* carried parts (path tasks): their sphere and box as they are now */
        int q;
        for (q = 0; q < s->world->part_count; q++) {
            const mech3d_part *p = &s->world->parts[q];
            float bx[6], sp[4], r2 = 0, tt;
            int k, j;
            if (!p->moving || p->hidden || p->coll < 0 || p->coll > 9 || p->coll == 4 || p->coll == 5) continue;
            if (part_box(p, bx, bx + 3) != 0) continue;
            for (j = 0; j < 3; j++) sp[j] = (bx[j] + bx[3 + j]) * 0.5f;
            if ((sp[0] - o[0]) * (sp[0] - o[0]) + (sp[2] - o[2]) * (sp[2] - o[2]) > (len + 30000.0f) * (len + 30000.0f)) continue;
            for (k = 0; k < p->model.objects[0].vert_count; k++) {
                float w[3], d2;
                part_vertex(p, &p->model.objects[0].verts[k], w);
                d2 = (w[0] - sp[0]) * (w[0] - sp[0]) + (w[1] - sp[1]) * (w[1] - sp[1]) + (w[2] - sp[2]) * (w[2] - sp[2]);
                if (d2 > r2) r2 = d2;
            }
            sp[3] = sqrtf(r2);
            if (shot_one(s, q, sp, bx, o, dv, len, &tt) && tt < *tb) { *tb = tt; *part = q; found = 1; }
        }
    }
    if (!t || !t->ocell) return found;
    if (++t->stamp_now == 0x7fffffff) { memset(t->stamp, 0, (size_t)(t->nparts > 0 ? t->nparts : 1) * sizeof *t->stamp); t->stamp_now = 1; }
    lo[0] = fminf(o[0], o[0] + dv[0]); hi[0] = fmaxf(o[0], o[0] + dv[0]);
    lo[1] = fminf(o[2], o[2] + dv[2]); hi[1] = fmaxf(o[2], o[2] + dv[2]);
    cx0 = (int)floorf((lo[0] - t->x0) / t->cs); cx1 = (int)floorf((hi[0] - t->x0) / t->cs);
    cz0 = (int)floorf((lo[1] - t->z0) / t->cs); cz1 = (int)floorf((hi[1] - t->z0) / t->cs);
    if (cx1 < 0 || cz1 < 0 || cx0 >= t->gw || cz0 >= t->gh) return found;
    if (cx0 < 0) cx0 = 0;
    if (cz0 < 0) cz0 = 0;
    if (cx1 >= t->gw) cx1 = t->gw - 1;
    if (cz1 >= t->gh) cz1 = t->gh - 1;
    for (cz = cz0; cz <= cz1; cz++)
        for (cx = cx0; cx <= cx1; cx++) {
            const cell_t *c = &t->ocell[cz * t->gw + cx];
            int k;
            for (k = 0; k < c->n; k++) {
                int oi = c->idx[k], pi = t->obj[oi];
                float tt;
                if (t->stamp[pi] == t->stamp_now) continue;
                t->stamp[pi] = t->stamp_now;
                if (shot_one(s, pi, t->obj_sph[oi], t->obj_box[oi], o, dv, len, &tt) && tt < *tb) { *tb = tt; *part = pi; found = 1; }
            }
        }
    return found;
}
/* Add only type5 terrain to the projectile consumer's nearest hit.
 * Reuse the collision-list broad phase and quadtree/face intersection. The
 * existing shot_objects ordering, other types and aim convergence stay intact. */
static int shot_terrain(msim *s, const float o[3], const float dv[3], float *tb, int *part)
{
    const terrain_t *t = (const terrain_t *)s->terrain;
    eseg_t original;
    float end[3], best;
    int candidates[4096], count, k, found = -1;
    if (!t || !t->co || !s->world) return 0;
    for (k = 0; k < 3; k++) end[k] = o[k] + dv[k];
    eseg_set(&original, o, end);
    if (!(original.len > 0.0f)) return 0;
    best = 3.4e38f;
    count = clist_near(s, o[0], o[2], end[0], end[2], candidates, 4096);
    for (k = 0; k < count; k++) {
        const cobj_t *c = &t->co[candidates[k]];
        float box[6], sphere[4], entry, normal[3];
        eseg_t segment;
        if (c->type != 5 || s->world->parts[c->part].hidden) continue;
        if (!cobj_now(s, c, box, sphere)) continue;
        if (t->thing_of && c->part < t->nparts && t->thing_of[c->part] >= 0 && s->bld[t->thing_of[c->part]].hp <= 0) continue;
        entry = eseg_sphere(sphere, &original);
        if (!(entry < best)) continue;
        segment = original;
        if (!cobj_seg(s, c, box, sphere, entry, &segment, normal) || !(segment.len < best)) continue;
        best = segment.len; found = c->part;
    }
    /* An inside sphere has the engine's 10cm sentinel entry. Do not use a
     * short step or another class's hit as the initial terrain-only bound. */
    if (found < 0 || !(best / original.len < *tb)) return 0;
    *tb = best / original.len; *part = found;
    return 1;
}

static int shot_thing(const msim *s, int part)
{
    const terrain_t *t = (const terrain_t *)s->terrain;
    return t && t->thing_of && part >= 0 && part < t->nparts ? t->thing_of[part] : -1;
}

/* the moving parts' world boxes now (terrain_t mov), and their avoidance footprints (msim_set_world adds them last) */
static void mov_refresh(msim *s)
{
    terrain_t *t = (terrain_t *)s->terrain;
    int k;
    if (!s->world) return;
    for (k = 0; t && k < t->nmov; k++) {
        float *b = t->mov_box[k];
        int pi = t->mov[k];
        if (pi >= s->world->part_count || s->world->parts[pi].hidden || part_box(&s->world->parts[pi], b, b + 3) != 0) {
            b[0] = b[1] = b[2] = b[3] = b[4] = b[5] = -1e30f;   /* gone: a point far away, never hit */
        }
    }
    for (k = 0; s->obstacles && s->obstacle_part && k < s->obstacle_count; k++) {
        float mn[3], mx[3];
        int pi = s->obstacle_part[k];
        if (pi < 0 || pi >= s->world->part_count || !s->world->parts[pi].moving) continue;
        if (s->world->parts[pi].hidden || part_box(&s->world->parts[pi], mn, mx) != 0) mn[0] = mn[2] = mx[0] = mx[2] = -1e30f;
        s->obstacles[k][0] = mn[0]; s->obstacles[k][1] = mx[0]; s->obstacles[k][2] = mn[2]; s->obstacles[k][3] = mx[2];
    }
}

int msim_can_step(const msim *s, float x0, float z0, float x, float z, float y)
{
    return msim_can_step_hr(s, x0, z0, x, z, y, 550.0f, 545.0f);
}
/* the normal of the surface that refused the last msim_can_step_hr step (the engine's hit normal DAT_1024b420..428,
 * which 0x1000c1f0 takes for the collision damage: normal y over cos 45 -> the legs, else a side by direction) */
static int refuse(const float n[3]) { g_block_n[0] = n[0]; g_block_n[1] = n[1]; g_block_n[2] = n[2]; return 0; }
/* H = the mech's centre height above its feet (MGEO int[0]), R = its contact radius (int[6]) */
/* unit k's contact sphere (centre q, radius *r2) and velocity ov (cm/tick); 0 when it has none (destroyed) */
static int unit_sphere(const msim *s, int k, float q[3], float *r2, float ov[3])
{
    if (k < 0) {
        if (s->player_unit.body_detached || (s->player_unit_flags & 0x4000)) return 0;
        q[0] = s->player[0]; q[1] = s->player_unit.y + s->player_centre_h; q[2] = s->player[2]; *r2 = s->player_radius;
        ov[0] = s->player_vel[0]; ov[1] = s->player_vel[1]; ov[2] = s->player_vel[2];
    } else {
        int air;
        float sp, hh;
        if (!s->armed[k] || s->units[k].body_detached || (s->actors[k].unit_flags & 0x4000)) return 0;
        q[0] = (float)s->actors[k].mech.origin[0]; q[1] = s->units[k].y + (s->centre_h ? s->centre_h[k] : 550.0f);
        q[2] = (float)s->actors[k].mech.origin[2]; *r2 = s->radius ? s->radius[k] : 450.0f;
        air = s->units[k].y > s->units[k].ground + 1.0f;
        sp = (air && s->air_speed ? s->air_speed[k] : s->minds ? s->minds[k].speed : 0.0f) / 182.0f;
        hh = s->actors[k].mech.heading * 3.14159265f / 180.0f;
        ov[0] = sinf(hh) * sp; ov[1] = air ? s->units[k].vy : 0.0f; ov[2] = cosf(hh) * sp;
    }
    return 1;
}
/* the normal from q to p (unit), the engine's (0, 0, 1) for coincident centres (0x1000ba20). (DOS, MW2.EXE 0x200d0, takes
 * every length here - the contact distance, this normal's divisor, the bounce and damage speeds, the wall-impact speed
 * 0x1fca0 and the sphere push 0x20570 - as the approximation max + (mid + min) / 4; modelled alone, without DOS's whole-cm
 * positions, it made TNJ1's slide 10.5 s against DOSBox's 8 s (the true length: 8 s), so every edition keeps the 3D
 * editions' true length, 0x10030330) */
static void contact_normal(const float p[3], const float q[3], float d, float n[3])
{
    if (d > 1e-3f) { n[0] = (p[0] - q[0]) / d; n[1] = (p[1] - q[1]) / d; n[2] = (p[2] - q[2]) / d; }
    else { n[0] = 0; n[1] = 0; n[2] = 1.0f; }
}
int msim_unit_contact(msim *s, int self, const float p0[3], const float p1[3], float n[3], float c[3], float *rr, float ov[3])
{
    float r1 = self >= 0 ? (s->radius ? s->radius[self] : 450.0f) : s->player_radius, best = 1e30f;
    int k, hit = -2;
    for (k = -1; k < s->actor_count; k++) {
        float q[3], r2, d1, d0, rs, v[3];
        if (k == self || !unit_sphere(s, k, q, &r2, v)) continue;
        rs = r1 + r2;
        d1 = sqrtf((p1[0] - q[0]) * (p1[0] - q[0]) + (p1[1] - q[1]) * (p1[1] - q[1]) + (p1[2] - q[2]) * (p1[2] - q[2]));
        /* Original DOS0x284fc / Win0x1007f35b: entering a state4 body
         * breaks it apart and returns no collision response. This occurs
         * before the live-unit closing/response calculation. */
        if (d1 < rs && msim_break_wreck(s, k)) return -2;
        d0 = sqrtf((p0[0] - q[0]) * (p0[0] - q[0]) + (p0[1] - q[1]) * (p0[1] - q[1]) + (p0[2] - q[2]) * (p0[2] - q[2]));
        if (d1 < rs && d1 < d0 && d1 < best) {
            best = d1; hit = k; *rr = rs;
            c[0] = q[0]; c[1] = q[1]; c[2] = q[2];
            contact_normal(p1, q, d1, n);
            ov[0] = v[0]; ov[1] = v[1]; ov[2] = v[2];
        }
    }
    return hit;
}
int msim_unit_inside(msim *s, int self, int other, const float p1[3], float n[3], float c[3], float *rr, float ov[3])
{
    float r1 = self >= 0 ? (s->radius ? s->radius[self] : 450.0f) : s->player_radius, q[3], r2, d;
    if (other == self || other < -1 || other >= s->actor_count || !unit_sphere(s, other, q, &r2, ov)) return 0;
    /* This is the retained reciprocal-contact path. Its original state4
     * branch precedes distance re-evaluation, even after separation. */
    if (msim_break_wreck(s, other)) return 0;
    d = sqrtf((p1[0] - q[0]) * (p1[0] - q[0]) + (p1[1] - q[1]) * (p1[1] - q[1]) + (p1[2] - q[2]) * (p1[2] - q[2]));
    if (d >= r1 + r2) return 0;   /* 0x1000ba20: dist >= r1 + r2 -> no contact */
    *rr = r1 + r2; c[0] = q[0]; c[1] = q[1]; c[2] = q[2];
    contact_normal(p1, q, d, n);
    return 1;
}

/* 0x10030330 (3D) / DOS 0x200d0: the length estimate (4 max + mid + min) / 4 - x87 extended in the DLL, >> 2 in DOS */
static long double approx_len3(float a, float b, float c)
{
    float x = fabsf(a), y = fabsf(b), z = fabsf(c), t;
    if (x < z) { t = x; x = z; z = t; }
    if (x < y) { t = x; x = y; y = t; }
    return ((long double)x * 4.0L + (long double)z + (long double)y) * 0.25L;
}
static int32_t approx_len3_dos(int32_t a, int32_t b, int32_t c)
{
    int32_t x = a < 0 ? -a : a, y = b < 0 ? -b : b, z = c < 0 ? -c : c, t;
    if (x < y) { t = x; x = y; y = t; }
    if (x < z) { t = x; x = z; z = t; }
    return (x * 4 + y + z) >> 2;
}
int msim_contact_retest(const float p0[3], const float p1[3], const float q[3], float rr)
{
    int k;
    if (msim_dos_int) {
        /* DOS 0x200d0 on whole cm: n = d << 16 / est (idiv, toward 0); the end = q + (n x R) >> 16 rounded at bit 15; the
         * second try (DOS 0x26990) tests the same end: est(end - q) < R refuses it */
        int32_t d[3], e[3], R = (int32_t)lrintf(rr), L;
        for (k = 0; k < 3; k++) d[k] = (int32_t)lrintf(p1[k]) - (int32_t)lrintf(q[k]);
        L = approx_len3_dos(d[0], d[1], d[2]);
        for (k = 0; k < 3; k++) {
            int64_t n16 = L == 0 ? (k == 2 ? 0x10000 : 0) : ((int64_t)d[k] * 65536) / L, pr = n16 * R;
            e[k] = (int32_t)(pr >> 16) + (int32_t)((pr >> 15) & 1);
        }
        return approx_len3_dos(e[0], e[1], e[2]) < R;
    } else {
        /* 0x1000ba20 in floats: n = d / est(d) (float), the end = n x R + q (float); 0x1000b5e0 rebuilds the second try's
         * end as old + (end - old) (0x1000b5e0: local_78 = delta + old), and 0x1000ba20 refuses it when est(end - q) < R */
        float d[3], n[3], e[3], L;
        for (k = 0; k < 3; k++) d[k] = p1[k] - q[k];
        L = (float)approx_len3(d[0], d[1], d[2]);
        for (k = 0; k < 3; k++) {
            float t, end, dl;
            n[k] = L <= 1e-7f ? (k == 2 ? 1.0f : 0.0f) : (float)((long double)d[k] / (long double)L);
            t = n[k] * rr; end = t + q[k]; dl = end - p0[k]; end = dl + p0[k];
            e[k] = end - q[k];
        }
        return approx_len3(e[0], e[1], e[2]) < (long double)rr;
    }
}

void msim_block_normal(float n[3]) { n[0] = g_block_n[0]; n[1] = g_block_n[1]; n[2] = g_block_n[2]; }
const char *msim_block_what(void) { return g_block_what; }
int msim_world_impact(const msim *s, float x0, float z0, float *x, float *z, float y, float H, float R, const float n_in[3],
                      float heading_deg, float *speed, float *across)
{
    float dy = 0.0f, vy = 0.0f;
    (void)n_in;
    return msim_world_impact3(s, x0, z0, x, z, y, &dy, H, R, heading_deg, speed, across, &vy);
}

int msim_world_impact3(const msim *s, float x0, float z0, float *x, float *z, float y, float *dy, float H, float R,
                       float heading_deg, float *speed, float *across, float *vy)
{
    /* engine 0x1000b5e0, the world hit (0x10010530): the move's segment (centre to centre, extended R ahead) ends at the
     * hit; the touching point is that hit less R along the move - behind the start when the hit is nearer than R
     * (0x1000b060(hit - extension)); d = the move's unit direction, r = d - 2 (d . n) n its reflection by the hit normal
     * (DAT_1024b420..428, 0x10247140 2.0); the position = the touching point + r x the untravelled distance x 0.25
     * (0x10247148) when any is left, the velocity +0xf4..0xfc = r x |attempted velocity +0x100..0x108| x -0.25
     * (0x10247144) - a vector (its part across the heading returned in *across). A type 6 sphere (0x1000be60) instead
     * sets the unit on its surface with the velocity n x |v| x 0.25 x 0.5 (x -0.5 above 8 cm/tick, 0x10247150..158).
     * 0x10019310 then tries the move from where the unit stood to that position again (second 0x1000b5e0 call,
     * 0x10019a61; its own result discarded): refused, the velocity is doubled (0x102473d4) and the unit keeps the new
     * position when the object hit is the same as the first time (0x10019a6a; a terrain piece is an object), else it
     * stays where it stood (0x10019a76). Returns bit 0: it stayed; bit 1: harmless - the normal left (the second try's
     * when refused) has y above cos 45 (0x3f350481) and the feet are within 10 m above / 100 m below the ground there
     * (0x10019c30): no damage, no sound, the contact count cleared (0x10019c4e) */
    /* In 3D (the move's dy: airborne, 0x10019310 passes the vertical part with the horizontal): the segment, the touching
     * point (hit - the extension, msim_can_move), the reflection and the untravelled part are the 3D ones, the attempted
     * velocity |(vh, vy)|; *dy returns the vertical move made, *vy the new vertical velocity (cm/tick: the reflected one's
     * y; the engine's +0xf8). */
    float dx = *x - x0, dz = *z - z0, len = sqrtf(dx * dx + *dy * *dy + dz * dz), n[3], bx, by, bz, v, hh, vel[3], g, ext;
    int kind, id1, ret = 0, k;
    if (msim_can_move(s, x0, z0, *x, *z, y, *dy, H, R)) return 0;
    kind = g_hit_kind; id1 = g_block_id; ext = g_hit_ext;
    memcpy(n, g_block_n, sizeof n);
    g_impact_part = id1;
    memcpy(g_impact_at, g_hit_at, sizeof g_impact_at);
    hh = heading_deg * 3.14159265f / 180.0f;
    v = (across ? sqrtf(*speed * *speed + *across * *across) : fabsf(*speed)) / 182.0f;   /* |the attempted velocity|, cm/tick */
    v = sqrtf(v * v + *vy * *vy);
    if (kind == 2) {
        float m = v * 0.25f, kk = m > 8.0f ? -0.5f : 0.5f;
        bx = g_push[0]; by = *dy == 0.0f ? y : g_push[1] - H; bz = g_push[2];   /* walking: level (as before) */
        for (k = 0; k < 3; k++) vel[k] = n[k] * m * kk;
    } else {
        float ux = dx / len, uy = *dy / len, uz = dz / len, dn = ux * n[0] + uy * n[1] + uz * n[2], r[3], tch = g_hit_t - ext, u = len - tch;
        r[0] = ux - 2.0f * dn * n[0]; r[1] = uy - 2.0f * dn * n[1]; r[2] = uz - 2.0f * dn * n[2];
        bx = x0 + ux * tch; by = y + uy * tch; bz = z0 + uz * tch;
        if (u > 0.0f) {
            bx += r[0] * u * 0.25f; bz += r[2] * u * 0.25f;
            if (*dy != 0.0f) by += r[1] * u * 0.25f;   /* walking stays level (the port's walking move has no y part) */
        }
        for (k = 0; k < 3; k++) vel[k] = r[k] * v * -0.25f;
    }
    if (!msim_can_move(s, x0, z0, bx, bz, y, by - y, H, R)) {   /* the second try (0x10019a61: new - old, in 3D) */
        for (k = 0; k < 3; k++) vel[k] *= 2.0f;
        if (g_block_id != id1) { bx = x0; by = y; bz = z0; ret |= 1; }
    } else memcpy(g_block_n, n, sizeof n);
    *x = bx; *z = bz; *dy = by - y; *vy = vel[1];
    *speed = (vel[0] * sinf(hh) + vel[2] * cosf(hh)) * 182.0f;
    if (across) *across = (vel[0] * cosf(hh) - vel[2] * sinf(hh)) * 182.0f;
    g = by - msim_ground(s, bx, bz, by + H);   /* the feet over the ground there (0x10010080 at the centre) */
    if (g_block_n[1] > 0.70710677f && g < 1000.0f && g > -10000.0f) ret |= 2;
    return ret;
}

/* collision damage to the object walked into (engine 0x1000c3c0, the impact of a unit that touched no unit): its thing
 * takes (|v| - 3.0694) x 0.050123 x 3 (0x1024715c..164) at the object's centre (0x10046c20) whatever the Collision
 * Damage setting (the unit's own share is that setting's, 0x1000c1f0); the class 0xb0 branch before it (0x1000c3cb:
 * 50 to each leg, an explosion at the object, destroyed) runs only with DAT_1024ffcc set - the network game (SimMain's
 * session argument, 0x10008a8d; switch /N) */
void msim_impact_damage(msim *s, int owner, float speed)
{
    const terrain_t *t = (const terrain_t *)s->terrain;
    int pi = g_impact_part;
    if (!(speed > 3.0693676f) || !t || !t->thing_of || pi < 0 || pi >= t->nparts || t->thing_of[pi] < 0) return;
    building_damage(s, t->thing_of[pi], (speed - 3.0693676f) * 0.050123077f * 3.0f, owner, g_impact_at);
}
/* the object of the last impact is destructible (its thing; Mercs impact sound 217 MECBLDC1, else 250 MECMTNHD:
 * 0x10019cf8 tests the object's +3 bit 1) */
int msim_impact_destructible(const msim *s)
{
    const terrain_t *t = (const terrain_t *)s->terrain;
    int pi = g_impact_part;
    return t && t->thing_of && pi >= 0 && pi < t->nparts && t->thing_of[pi] >= 0;
}

int msim_can_step_hr(const msim *s, float x0, float z0, float x, float z, float y, float H, float R)
{
    return msim_can_move(s, x0, z0, x, z, y, 0.0f, H, R);
}

int msim_can_move(const msim *s, float x0, float z0, float x, float z, float y, float dy, float H, float R)
{
    /* engine 0x1000b5e0 (DOS MW2.EXE 0x280d0, from the unit move 0x30c5d) for a unit's move (x0, y + H, z0) -> (x, y + dy + H, z), its centre: the new
     * centre against the type 6 spheres (0x1000be60), then the segment from the old centre to the new one extended along
     * the move by (1 - |u.y|) x R + |u.y| x H (0x1000b7b9, u its unit direction; walking: R) against the collision list
     * (0x10010530): types 0 and 1 by their world box (a box below or above the centre's height is not touched; one the
     * centre starts inside stops it at once), 2 / 7 / 5 by the faces it crosses from the front - the terrain too: any
     * face crossed refuses the move, a climbable one (normal y above cos 45) only spares the damage (msim_world_impact).
     * dy: the frame's vertical move (airborne: falling, jumping - 0x10019310 passes the whole (v + a t / 2) t; walking
     * 0). A move of nothing tests nothing. */
    float p0[3] = {x0, y + H, z0}, p1[3] = {x, y + dy + H, z}, dx = x - x0, dz = z - z0, dl = sqrtf(dx * dx + dy * dy + dz * dz), t, n[3], ext;
    const terrain_t *tt = (const terrain_t *)s->terrain;
    int ci;
    g_block_what = NULL;
    g_block_id = -1;
    g_hit_kind = 0;
    if (!tt || !tt->co) return 1;
    if (sphere_push(s, p1, R, g_push, n, &ci)) {
        g_hit_kind = 2; g_block_id = tt->co[ci].part; g_block_what = s->world->parts[g_block_id].model_name;
        { float box[6]; cobj_now(s, &tt->co[ci], box, g_hit_at); }
        return refuse(n);
    }
    if (!(dl > 0.0f)) return 1;
    ext = (1.0f - fabsf(dy / dl)) * R + fabsf(dy / dl) * H;
    p1[0] += dx / dl * ext; p1[1] += dy / dl * ext; p1[2] += dz / dl * ext;
    g_hit_ext = ext;
    if (clist_seg(s, p0, p1, 1, &t, n, &ci)) {
        g_hit_kind = 1; g_hit_t = t; g_block_id = tt->co[ci].part; g_block_what = s->world->parts[g_block_id].model_name;
        { float box[6]; cobj_now(s, &tt->co[ci], box, g_hit_at); }
        return refuse(n);
    }
    return 1;
}

static float ground_query(const msim *s, float x, float z, float y, float *nout, int fixed_only);
float msim_ground_n(const msim *s, float x, float z, float y, float *nout) { return ground_query(s, x, z, y, nout, 0); }
float msim_ground_fixed(const msim *s, float x, float z, float y) { return ground_query(s, x, z, y, NULL, 1); }
static float ground_query(const msim *s, float x, float z, float y, float *nout, int fixed_only)
{
    /* Mercs retail Windows 0x100142b4 over the collision list: type 5 terrain and type 0 box tops; the highest surface
     * within 10 m of y (y < h + 10 m and h - 10 m < y) wins, else (while none is within) the highest below y, else 0.
     * Mercs 0x1001f531 asks with the unit's CENTRE height (object +0x54 = the feet + controller[0x100]). Keep this
     * runtime window: choosing the highest terrain at any height would break bridges, falling and jump jets. */
    const terrain_t *t = s ? (const terrain_t *)s->terrain : NULL;
    static const float UP[3] = {0, 1, 0};
    float win = -3.4e38f, below = -3.4e38f;
    const float *nwin = UP, *nbelow = UP;
    int cand[4096], nc, k;
    if (nout) memcpy(nout, UP, sizeof UP);
    if (!t || !t->co) return 0.0f;
    nc = clist_near(s, x, z, x, z, cand, 4096);
    for (k = 0; k < nc; k++) {
        const cobj_t *c = &t->co[cand[k]];
        const float *ny = UP;
        float h, box[6], sph[4];
        if (c->type == 5) {
            const float *pn = NULL;
            if (c->moving || !qt_ground(t, c->root, x, z, &h, &pn)) continue;
            if (pn) ny = pn;
        } else if (c->type == 0) {
            if ((fixed_only && c->moving) || !cobj_now(s, c, box, sph) || x < box[0] || x > box[1] || z < box[4] || z > box[5]) continue;
            h = box[3];
        } else continue;
        if (win == -3.4e38f && h < y && h > below) { below = h; nbelow = ny; }
        if (y < h + 1000.0f && h - 1000.0f < y && h > win) { win = h; nwin = ny; }
    }
    if (win > -3.4e38f) { if (nout) memcpy(nout, nwin, sizeof UP); return win; }
    if (below > -3.4e38f) { if (nout) memcpy(nout, nbelow, sizeof UP); return below; }
    return 0.0f;
}

/* Native mission-load adaptation, not an original-executable parity claim.
 * TRA1's Thug starts at NAVP y=0 with its 632 cm centre below a 1712.6 cm hill;
 * the original Mercs runtime query above cannot see that surface. Resolve an
 * already buried spawn once, before any movement. Prefer the lowest upward
 * terrain face that the unchanged runtime query can support; keep the lowest
 * face when no supported candidate exists. This retains roads under bridges
 * while rejecting unreachable interior faces in a single terrain object.
 * An elevated spawn keeps its authored height. Runtime queries and later world
 * rebuilds do not perform this recovery. See tests/fixtures/pose-contact/README.md. */
static int spawn_terrain_floor(const msim *s, float x, float z, float y, float center, float *floor)
{
    const terrain_t *t = s ? (const terrain_t *)s->terrain : NULL;
    float lowest = 3.4e38f, supported = 3.4e38f;
    int cand[4096], nc, i, j;
    if (!t || !t->co) return 0;
    nc = clist_near(s, x, z, x, z, cand, 4096);
    for (i = 0; i < nc; i++) {
        const cobj_t *c = &t->co[cand[i]];
        if (c->type != 5 || c->moving) continue;
        for (j = 0; j < c->np; j++) {
            const cpoly_t *p = &t->cp[c->p0 + j];
            float h;
            if (!(p->nrm[1] > 0) || !cpoly_in(p, 0, 2, x, z)) continue;
            h = p->v[0][1] - ((x - p->v[0][0]) * p->nrm[0] + (z - p->v[0][2]) * p->nrm[2]) / p->nrm[1];
            if (h < lowest) lowest = h;
            /* A type5 model can contain overlapping hull/deck faces. Its
             * original quadtree exposes only the first containing face.
             * GRA5's TL1WREKA has a lower face at ~20 m that runtime contact
             * cannot select, beneath its ~169 m deck. A buried actor placed
             * on that lower face immediately falls through it. Prefer the
             * lowest candidate the unchanged center-height query supports.
             * This still accepts a road at the implicit zero ground plane. */
            if (h < supported && fabsf(msim_ground(s,x,z,h+center)-h) <= 1.0f) supported = h;
        }
    }
    if (lowest == 3.4e38f) return 0;
    /* Preserve all authored elevated starts. Only an already buried spawn
     * can use the supportable alternative, and never during world rebuilds. */
    *floor = y < lowest && supported != 3.4e38f ? supported : lowest;
    return 1;
}

static int spawn_ground_class(int unit_class)
{
    /* Mobile ground controllers only; authored turret/door/aircraft placement stays. */
    return unit_class == 1 || unit_class == 2 || unit_class == 4 || unit_class == 6;
}

static void settle_spawn_ground(msim *s)
{
    float floor;
    int i;
    /* The DOS player can start below a high terrain face and move out
     * on the implicit ground plane, as in MCC2's insertion. Only settle
     * onto a face the original ground query can see from the spawn. */
    if (spawn_ground_class(s->player_unit_class) &&
        spawn_terrain_floor(s, s->player[0], s->player[2], s->player_unit.y, s->player_centre_h, &floor) &&
        s->player_unit.y < floor &&
        (!msim_dos_int || fabsf(msim_ground(s, s->player[0], s->player[2],
                                          s->player_unit.y + s->player_centre_h) - floor) <= 1.0f)) {
        s->player_unit.y = s->player_unit.ground = floor;
        s->player_unit.vy = 0;
    }
    /* An elevated player start is not moved down: the mech drops from it while the mission fades in from black, as DOS
     * does - DOSBox, a generated Instant Action scene (RAN0SCN1, the RMG's "Dustoff Site" 100 m up): the Alt readout runs
     * 123 -> 0 m over about 3 s of the opening fade, the cockpit coming up as the mech lands. The port had stood such
     * starts on the surface (12 retail missions too: GRA4 40 m, IVA3 30 m, SOL5 45 m, SPA1/2 12 m), read from DOSBox
     * frames taken once the HUD was up - by then the drop is over. From those heights the landing is below the
     * fall-damage speed (16.154 cm/tick); from 100 m the legs take the engine's fall damage */
    for (i = 0; s->actors && s->units && i < s->actor_count; i++) {
        world_actor *a = &s->actors[i];
        /* Class2 actors publish an absolute MGEO body altitude after
         * physics; their initial root baseline stays as authored. */
        if (a->unit_class == 2 || !spawn_ground_class(a->unit_class) ||
            !spawn_terrain_floor(s, (float)a->mech.origin[0], (float)a->mech.origin[2],
                                 s->units[i].y, s->centre_h?s->centre_h[i]:(float)a->mech.centre_h, &floor) ||
            s->units[i].y >= floor) continue;
        s->units[i].y = s->units[i].ground = floor;
        s->units[i].vy = 0;
        a->mech.origin[1] = (int32_t)lrintf(floor);
        mech3d_pose(&a->mech, a->have_anim ? &a->anim : NULL, a->t);
    }
}

/* TEST ONLY (MW2_TEST_FALLSIM): the lowest and highest type 5 surface at (x, z) (holes / seams left out); 0 when none */
static int test_floor(const msim *s, float x, float z, float *lo, float *hi)
{
    const terrain_t *t = s ? (const terrain_t *)s->terrain : NULL;
    int cand[4096], nc, k, n = 0;
    *lo = 3.4e38f; *hi = -3.4e38f;
    if (!t || !t->co) return 0;
    nc = clist_near(s, x, z, x, z, cand, 4096);
    for (k = 0; k < nc; k++) {
        const cobj_t *c = &t->co[cand[k]];
        const float *pn = NULL;
        float h;
        if (c->type != 5 || c->moving || !qt_ground(t, c->root, x, z, &h, &pn) || !pn) continue;
        if (h < *lo) *lo = h;
        if (h > *hi) *hi = h;
        n++;
    }
    return n;
}

static void part_vertex(const mech3d_part *p, const wtb_vertex *v, float out[3]);
static void buildings_init(msim *s, const mech3d *w)
{
    int i, k, q;
    int team_all[64];   /* the scene's STAR entries {u32 team, u32 alliance, name[16]} (0x10042d40: DAT_101e0170[team] = alliance) */
    free(s->bld); s->bld = NULL; s->bld_count = 0;
    if (!s->arch) return;
    memset(team_all, 0, sizeof team_all);
    {
        prj_record r;
        bwd_chunk *c;
        int n;
        if (s->scene[0] && prj_read_named(s->arch, "BWD", s->scene, &r) == PRJ_OK) {
            n = bwd_chunks(r.data, r.size, NULL, 0);
            if (n > 0 && (c = calloc((size_t)n, sizeof *c))) {
                bwd_chunks(r.data, r.size, c, n);
                for (k = 0; k < n; k++)
                    if (strcmp(c[k].tag, "STAR") == 0)
                        for (q = 0; (size_t)(q + 1) * 24 <= c[k].size; q++) {
                            const uint8_t *e = c[k].data + q * 24;
                            uint32_t tm = (uint32_t)e[0] | (uint32_t)e[1] << 8 | (uint32_t)e[2] << 16 | (uint32_t)e[3] << 24;
                            if (tm < 64) team_all[tm] = (int)((uint32_t)e[4] | (uint32_t)e[5] << 8 | (uint32_t)e[6] << 16 | (uint32_t)e[7] << 24);
                        }
                free(c);
            }
            prj_record_free(&r);
        }
    }
    for (i = 0; i < w->part_count; i++) {
        prj_record r;
        bwd_chunk *c;
        int n, seen = 0, affl = -1;   /* 0x1003de10: an AFFL chunk sets the team of the GT records after it (-1 none) */
        if (!w->parts[i].rec[0]) continue;
        for (k = 0; k < i && !seen; k++) if (strcmp(w->parts[k].rec, w->parts[i].rec) == 0) seen = 1;
        if (seen || prj_read_named(s->arch, "BWD", w->parts[i].rec, &r) != PRJ_OK) continue;
        n = bwd_chunks(r.data, r.size, NULL, 0);
        if (n > 0 && (c = calloc((size_t)n, sizeof *c))) {
            bwd_chunks(r.data, r.size, c, n);
            for (k = 0; k < n; k++) {
                const uint8_t *d = c[k].data;
                int a, b, hp, ia = -1, ib = -1;
                if (strcmp(c[k].tag, "AFFL") == 0 && c[k].size >= 4) { affl = (int32_t)((uint32_t)d[0] | (uint32_t)d[1] << 8 | (uint32_t)d[2] << 16 | (uint32_t)d[3] << 24); continue; }
                if (strcmp(c[k].tag, "GT") != 0 || c[k].size < 68) continue;
                a = (int16_t)(d[0] | d[1] << 8); b = (int16_t)(d[2] | d[3] << 8); hp = (int16_t)(d[16] | d[17] << 8);
                if (((d[20] | d[21] << 8) & 0x8000) && (d[18] & 0xf0) != 0x70)   /* a debris node (0x10025450 / 0x10015530) */
                    for (q = 0; q < w->part_count; q++)
                        if (w->parts[q].obj_index == a && strcmp(w->parts[q].rec, w->parts[i].rec) == 0) w->parts[q].gt_debris = 1;
                /* 0x10046c20 takes no damage at 0 hit points or with flag 0x0004 (+20, the runtime "destroyed" bit);
                 * flag 0x0400 (dropships, gunships, spheres) is only a type selector, not tested there */
                /* things that take no damage (0 hit points, or flag 4) stay when they have a class: the objective nodes
                 * attach them (0x1003ff60) - an indestructible protect target never fails, a scan target is inspected */
                if ((hp <= 0 || (d[20] & 0x04)) && !(d[18] | d[19])) continue;
                for (q = 0; q < w->part_count; q++)
                    if (strcmp(w->parts[q].rec, w->parts[i].rec) == 0) {
                        if (w->parts[q].obj_index == a) ia = q;
                        if (w->parts[q].obj_index == b) ib = q;
                    }
                if (ia < 0) continue;
                {
                    struct msim_building *g = realloc(s->bld, (size_t)(s->bld_count + 1) * sizeof *g);
                    if (!g) break;
                    s->bld = g;
                    g = &s->bld[s->bld_count++];
                    g->intact = ia; g->destroyed = ib; g->hp = (hp <= 0 || (d[20] & 0x04)) ? 0x7fffffff : hp; g->inspected = 0;
                    g->type = d[18] | d[19] << 8;   /* +18: the thing's class bits (0x1003ddf0 widens them) */
                    g->flags = d[20] | d[21] << 8;   /* +20: the thing record's flags word (0x1003eb97): targeting 0x400 / 0x800 / 0x1000 (0x1001d2d0) */
                    g->side = affl < 0 || affl >= 64 ? 2 : team_all[affl];   /* 0x10019060: no team -> 2, else the team's alliance */
                    {   /* broad phase: the intact model's world box */
                        const mech3d_part *pp = &w->parts[ia];
                        int v, j;
                        for (j = 0; j < 3; j++) { g->mn[j] = 1e30f; g->mx[j] = -1e30f; }
                        if (pp->model.object_count > 0)
                            for (v = 0; v < pp->model.objects[0].vert_count; v++) {
                                float q3[3];
                                part_vertex(pp, &pp->model.objects[0].verts[v], q3);
                                for (j = 0; j < 3; j++) { if (q3[j] < g->mn[j]) g->mn[j] = q3[j]; if (q3[j] > g->mx[j]) g->mx[j] = q3[j]; }
                            }
                    }
                    snprintf(g->name, sizeof g->name, "%.22s", (const char *)d + 24);
                    snprintf(g->sub, sizeof g->sub, "%.22s", (const char *)d + 46);
                }
            }
            free(c);
        }
        prj_record_free(&r);
    }
}

/* the engine's collision-list insertion order (msim clist_seq): the loader 0x1003de10 handles a record's chunks in
 * order and an INCL (0x10042c60) loads the included record there and then (depth first); an OBJ outside any BLK..ENDB
 * block is created at once (0x10043270 -> 0x1000db80 / 0x1000ffd0 -> 0x1000dc60: the entry goes to the HEAD of the
 * list), one inside a block (BLK 0x10024ba0 sets the block DAT_1024dac8) is only registered in the thing table
 * (0x10024aa0) and created after the load, table entry by entry (0x10008ccf -> 0x10024fe0 -> 0x10025450 - the destroyed
 * variants, flagged 0x800, wait for their swap). So the list runs from the last object created to the first. */
static void corder_visit(const bwd_mission *m, const char *name, int *done, int *depth, int pass, int *seq, const mech3d *w, int *out)
{
    int r, k;
    for (r = 0; r < m->record_count; r++) if (strcasecmp(m->records[r].name, name) == 0) break;
    if (r == m->record_count || done[r] == pass) return;
    done[r] = pass;
    for (k = 0; k < m->records[r].chunk_count; k++) {
        const bwd_chunk *c = &m->records[r].chunks[k];
        if (strcmp(c->tag, "BLK") == 0) (*depth)++;
        else if (strcmp(c->tag, "ENDB") == 0) { if (*depth > 0) (*depth)--; }
        else if (strcmp(c->tag, "INCL") == 0) {
            uint16_t id;
            char nm[11];
            if (bwd_incl(c, &id, nm) == 0) corder_visit(m, nm, done, depth, pass, seq, w, out);
        } else if (strcmp(c->tag, "OBJ") == 0) {
            bwd_obj o;
            int q;
            if (bwd_obj_decode(c, &o) != 0 || (*depth > 0) != (pass == 2)) continue;
            ++*seq;
            for (q = 0; q < w->part_count; q++)
                if (w->parts[q].obj_index == o.index && strcasecmp(w->parts[q].rec, m->records[r].name) == 0 && !out[q]) out[q] = *seq;
        }
    }
}
static void clist_order(msim *s, const mech3d *w)
{
    bwd_mission m;
    int *done, depth, pass, seq = 0;
    free(s->clist_seq);
    s->clist_seq = calloc((size_t)(w->part_count > 0 ? w->part_count : 1), sizeof *s->clist_seq);
    s->clist_seq_n = s->clist_seq ? w->part_count : 0;
    s->clist_next = 0;
    if (!s->clist_seq || !s->arch || !s->scene[0] || bwd_mission_load(s->arch, s->scene, &m) != 0) return;
    if ((done = calloc((size_t)(m.record_count > 0 ? m.record_count : 1), sizeof *done))) {
        for (pass = 1; pass <= 2; pass++) { depth = 0; corder_visit(&m, s->scene, done, &depth, pass, &seq, w, s->clist_seq); }   /* outside, then inside blocks */
        free(done);
    }
    s->clist_next = seq;
    if (getenv("MERCS_CLIST_TRACE")) {   /* TEST ONLY: the insertion order found */
        int q, z = 0;
        for (q = 0; q < w->part_count; q++) z += s->clist_seq[q] == 0;
        fprintf(stderr, "clist order %s: %d parts, %d objects seen, %d parts unplaced\n", s->scene, w->part_count, seq, z);
    }
    bwd_mission_free(&m);
}

void msim_set_world(msim *s, const mech3d *world)
{
    const int first_world = s->world == NULL;
    if (s->world != world || s->clist_seq_n != world->part_count) clist_order(s, world);
    if (s->world != world) {
        /* path tasks first: the carried parts are flagged `moving` and kept out of the static lists below */
        world3d_paths_free(s->paths);
        s->paths = s->arch && s->scene[0] ? world3d_paths_load(s->arch, s->scene, (mech3d *)world) : NULL;
        buildings_init(s, world);
    }
    terrain_free((terrain_t *)s->terrain);
    s->terrain = terrain_build(world, s->clist_seq, s->clist_seq_n);
    if (getenv("MERCS_CLIST_TRACE") && s->terrain && ((terrain_t *)s->terrain)->nco > 0) {   /* TEST ONLY: the list's head */
        const terrain_t *tt = (const terrain_t *)s->terrain;
        int q;
        fprintf(stderr, "clist head at %.2fs:", s->now / 1000.0);
        for (q = 0; q < tt->nco && q < 3; q++)
            fprintf(stderr, " %s(%s/%d seq %d)", world->parts[tt->co[q].part].model_name, world->parts[tt->co[q].part].rec, world->parts[tt->co[q].part].obj_index,
                    s->clist_seq && tt->co[q].part < s->clist_seq_n ? s->clist_seq[tt->co[q].part] : -1);
        fprintf(stderr, " of %d\n", tt->nco);
    }
    int i, k;
    if (s->terrain) {
        terrain_t *tt = (terrain_t *)s->terrain;
        tt->thing_of = malloc((size_t)(world->part_count > 0 ? world->part_count : 1) * sizeof *tt->thing_of);
        for (i = 0; tt->thing_of && i < world->part_count; i++) tt->thing_of[i] = -1;
        for (i = 0; tt->thing_of && i < s->bld_count; i++) if (s->bld[i].intact >= 0 && s->bld[i].intact < world->part_count) tt->thing_of[s->bld[i].intact] = i;
    }
    free(s->obstacles);
    free(s->obstacle_part);
    s->world = world;
    if (first_world) {
        settle_spawn_ground(s);
        if (msim_dos_int) {
            /* The first DOS motion callback can fall from an authored
             * elevated start. Seed its support cache without moving it. */
            for (i = 0; s->actors && s->units && i < s->actor_count; ++i) {
                const world_actor *ac = &s->actors[i];
                if (ac->unit_class != 1) continue;
                const float center = s->centre_h ? s->centre_h[i] : 550.0f;
                combat_unit *u = &s->units[i];
                u->ground = msim_ground(s, (float)ac->mech.origin[0], (float)ac->mech.origin[2], u->y + center);
            }
        }
    }
    s->obstacles = calloc((size_t)(world->part_count ? world->part_count : 1), sizeof *s->obstacles);
    s->obstacle_part = calloc((size_t)(world->part_count ? world->part_count : 1), sizeof *s->obstacle_part);
    s->obstacle_count = 0;
    if (!s->obstacles || !s->obstacle_part) return;
    for (i = 0; i < world->part_count; i++) {
        const mech3d_part *p = &world->parts[i];
        const wtb_object *o;
        float mn[2] = {1e30f, 1e30f}, mx[2] = {-1e30f, -1e30f}, top = -1e30f;
        if (p->model.object_count < 1 || p->hidden || p->moving) continue;   /* carried parts: not a fixed footprint */
        o = &p->model.objects[0];
        for (k = 0; k < o->vert_count; k++) {
            float w[3];
            part_vertex(p, &o->verts[k], w);
            if (w[0] < mn[0]) mn[0] = w[0];
            if (w[0] > mx[0]) mx[0] = w[0];
            if (w[2] < mn[1]) mn[1] = w[2];
            if (w[2] > mx[1]) mx[1] = w[2];
            if (w[1] > top) top = w[1];
        }
        /* candidates: anything reaching probe height (2 m), excluding terrain-sized objects (> 300 m) */
        if (top < 200.0f || mx[0] - mn[0] > 30000.0f || mx[1] - mn[1] > 30000.0f) continue;
        s->obstacle_part[s->obstacle_count] = i;
        s->obstacles[s->obstacle_count][0] = mn[0]; s->obstacles[s->obstacle_count][1] = mx[0];
        s->obstacles[s->obstacle_count][2] = mn[1]; s->obstacles[s->obstacle_count][3] = mx[1];
        s->obstacle_count++;
    }
    for (i = 0; i < world->part_count; i++) {   /* moving parts in the collision list: footprints refreshed every step */
        const mech3d_part *p = &world->parts[i];
        if (!p->moving || p->hidden || p->model.object_count < 1 || p->coll < 0 || p->coll > 9 || p->coll == 4 || p->coll == 5) continue;
        s->obstacle_part[s->obstacle_count] = i;
        s->obstacles[s->obstacle_count][0] = s->obstacles[s->obstacle_count][1] = -1e30f;
        s->obstacles[s->obstacle_count][2] = s->obstacles[s->obstacle_count][3] = -1e30f;
        s->obstacle_count++;
    }
    mov_refresh(s);
}


/* engine 0x100201c0: probe ahead at 0, 26.6, 45, 63.4 degrees toward the avoid side; each blocked
 * probe adds 204.8 turn; deflecting drops throttle to 1/4; re-checked every 90 / 181 ticks */
/* One probe (0x100204e0 -> 0x100103e0): a ray at the unit's centre height (object +0x54) from its centre - or, for the
 * check back toward the goal, from its side R - 1 cm out (0x100204e0 param 6) - against the whole collision list: the
 * NEAREST hit of the world entries (the terrain pieces too, whatever their size; type 6 spheres too) and the other
 * units' pieces (spheres; the unit's own skipped).
 * Returns 0 none, 1 an entry, 2 a unit; *climb: 0x100204b0 - an entry whose type has a ground handler (0 / 5, column 2
 * of 0x1024b3a8, 0x100102c0) hit on a face with normal y above 0.766 (0x3f441892), or of class 0x50; (*ox, *oz) the
 * thing's centre (its bounding sphere +0x34 / the unit), which 0x10020670 turns away from */
/* a unit piece's bounding sphere in the world as posed (0x10029c10: the model's centre +0x28 - its vertex box's middle -
 * through the world matrix, the radius +0x40 the farthest vertex from it); 0 for a part without vertices */
static int piece_sphere(const mech3d_part *p, float sph[4])
{
    const wtb_object *o;
    float mn[3] = {3.4e38f, 3.4e38f, 3.4e38f}, mx[3] = {-3.4e38f, -3.4e38f, -3.4e38f}, r2 = 0;
    wtb_vertex c;
    int k, j;
    if (p->model.object_count < 1 || (o = &p->model.objects[0])->vert_count < 1) return 0;
    for (k = 0; k < o->vert_count; k++) {
        const float v[3] = {(float)o->verts[k].x, (float)o->verts[k].y, (float)o->verts[k].z};
        for (j = 0; j < 3; j++) { if (v[j] < mn[j]) mn[j] = v[j]; if (v[j] > mx[j]) mx[j] = v[j]; }
    }
    for (k = 0; k < o->vert_count; k++) {
        float dx = (float)o->verts[k].x - (mn[0] + mx[0]) * 0.5f, dy = (float)o->verts[k].y - (mn[1] + mx[1]) * 0.5f, dz = (float)o->verts[k].z - (mn[2] + mx[2]) * 0.5f;
        if (dx * dx + dy * dy + dz * dz > r2) r2 = dx * dx + dy * dy + dz * dz;
    }
    memset(&c, 0, sizeof c);
    c.x = (int32_t)lrintf((mn[0] + mx[0]) * 0.5f); c.y = (int32_t)lrintf((mn[1] + mx[1]) * 0.5f); c.z = (int32_t)lrintf((mn[2] + mx[2]) * 0.5f);
    part_vertex(p, &c, sph);
    sph[3] = sqrtf(r2);
    return 1;
}

static int probe_engine_ex(const msim *s, int self, const float p0[3], const float p1[3], int dos, int *climb, float *ox, float *oz);
static int probe_engine(const msim *s, int self, const float p0[3], const float p1[3], int *climb, float *ox, float *oz)
{
    return probe_engine_ex(s, self, p0, p1, 0, climb, ox, oz);
}

/* dos: the DOS broad phase (dos_broad_reject) for the world entries and the units' pieces */
static int probe_engine_ex(const msim *s, int self, const float p0[3], const float p1[3], int dos, int *climb, float *ox, float *oz)
{
    const terrain_t *t = (const terrain_t *)s->terrain;
    float tt = 3.4e38f, n[3] = {0, 1, 0}, dx = p1[0] - p0[0], dz = p1[2] - p0[2], l2 = dx * dx + dz * dz, len = sqrtf(l2);
    int ci, hit = 0, k;
    *climb = 0;
    if (t && clist_seg(s, p0, p1, dos ? 2 : 0, &tt, n, &ci)) {
        const cobj_t *c = &t->co[ci];
        float box[6], sph[4];
        hit = 1;
        *climb = ((c->type == 0 || c->type == 5) && n[1] > 0.7660444f) || (s->world->parts[c->part].objtype & 0xf0) == 0x50;
        cobj_now(s, c, box, sph);
        *ox = sph[0]; *oz = sph[2];
    }
    if (len > 0) {   /* the units: their collision pieces in the same list - each piece a type 6 sphere (the unit's LOD objects,
                      * 0x10026430 -> 0x1000ffd0(6); DUMMY nodes, class 0x70, are left out), the probe's own unit skipped by
                      * its id (object +0x14); a sphere entered nearer wins (0x10029db0 -> 0x100107b0: a start inside hits at
                      * 10 cm). Destroyed units keep their pieces (only blown-off parts leave, 0x100156f0 -> 0x10015be0) */
        eseg_t g0;
        eseg_set(&g0, p0, p1);
        for (k = -1; k < s->actor_count; k++) {
            const mech3d *mq;
            int q;
            if (k == self) continue;
            if (k < 0) { if (!s->pl_mech_ok) continue; mq = s->pl_pit_ok && s->player_cockpit ? &s->pl_pit : &s->pl_mech; }
            else mq = msim_unit_hull(s, k);
            for (q = 0; q < mq->part_count; q++) {
                const mech3d_part *pp = &mq->parts[q];
                float sph[4], e, hl;
                if (pp->hidden || !pp->objl || !piece_sphere(pp, sph)) continue;   /* no OBJL entry: out of the list (mech3d.h) */
                if (dos && dos_broad_reject(sph, p0, p1)) continue;
                e = eseg_sphere(sph, &g0);
                hl = e > 0.0f ? e : g0.len;   /* 0x100107b0: the end stays when the entry is 0 */
                if (!(e < tt) || !(hl < tt)) continue;
                tt = hl;
                hit = 2; *climb = 0; *ox = sph[0]; *oz = sph[2];
                if (getenv("MERCS_PROBE_TRACE")) fprintf(stderr, "probe %.2fs actor %d: unit %d piece %s r %.0f at %.0f of %.0f\n", s->now / 1000.0, self, k, pp->model_name, sph[3], hl, g0.len);   /* TEST ONLY */
            }
        }
    }
    return hit;
}

int msim_test_probe(const msim *s, const float p0[3], const float p1[3], float *ox, float *oz)   /* TEST ONLY */
{
    int climb;
    return probe_engine(s, -2, p0, p1, &climb, ox, oz);
}

static void dos_avoid_probe_points(const bwd_transform *basis, int length, int step, int side, int radius,
                                   float from[3], float to[3])
{
    /* 0x38ee4 divides each component by the corresponding table entry.
     * The wall probe offsets only its start, toward the obstacle. */
    static const int right_divisor[4] = {0, 2, 1, 1}, forward_divisor[4] = {1, 1, 1, 2};
    int32_t end[3] = {step ? side * (length / right_divisor[step]) : 0, 0, length / forward_divisor[step]};
    int32_t start[3] = {radius > 0 ? side * (radius - 1) : 0, 0, 0};
    bwd_transform_point(basis, start);
    bwd_transform_point(basis, end);
    for (int axis = 0; axis < 3; ++axis) { from[axis] = (float)start[axis]; to[axis] = (float)end[axis]; }
}

static void dos_avoid_obstacles(msim *s, int actor, ai_mind *m, float bearing,
                                float prior_turn, float prior_throttle, int prior_reverse)
{
    const world_actor *ac = &s->actors[actor];
    const combat_unit *unit = &s->units[actor];
    const int32_t tick = msim_ticks_at(s->now);
    int side = s->avoid_side[actor];
    if (unit->immobile || fixed_unit(ac) || prior_reverse || (!side && !prior_throttle)) return;
    if (tick < m->dos_avoid_at) {
        /* 0x38b85 skips nav steering while the previous obstacle is
         * latched. It holds whatever inputs the last callback left. */
        if (side) { m->turn = prior_turn; m->throttle = prior_throttle; }
        return;
    }
    bwd_transform basis;
    const int32_t heading = (int32_t)lrintf(ac->mech.heading * 65536.0f);
    bwd_transform_torso(&basis, 0, heading);
    basis.m[9] = ac->mech.origin[0];
    basis.m[10] = (int32_t)(unit->y + (s->centre_h ? s->centre_h[actor] : 550.0f));
    basis.m[11] = ac->mech.origin[2];
    if (!side) {
        const float across = s->across ? s->across[actor] : 0.0f;
        const double q = 1.0 / (8192.0 * 182.0);
        const int vx = (int)fabs(((double)basis.m[2] * m->speed + (double)basis.m[0] * across) * q);
        const int vz = (int)fabs(((double)basis.m[8] * m->speed + (double)basis.m[6] * across) * q);
        int magnitude = vx > vz ? vx + vz / 4 : vz + vx / 4;
        int factor = (int)((int64_t)magnitude * 65536 / 500000);
        if (ac->unit_class != 1) factor /= 2;
        m->dos_avoid_factor = factor < 19660 ? 19660 : factor;
    }
    const int length = (int)((int64_t)m->dos_avoid_factor * 5000 >> 16);
    int step, turn = 0;
    for (step = 0; step < 4; ++step) {
        float from[3], to[3], ox, oz;
        int climb;
        dos_avoid_probe_points(&basis, length, step, side, 0, from, to);
        int hit = probe_engine_ex(s, actor, from, to, 1, &climb, &ox, &oz);
        if (!hit) {
            if (step == 0 && fabsf(wrap180(bearing - ac->mech.heading)) <= 1.0f) side = 0;
            if (step == 0 && side) {
                const int radius = s->radius ? (int)s->radius[actor] : 450;
                dos_avoid_probe_points(&basis, length, 1, -side, radius, from, to);
                if (probe_engine_ex(s, actor, from, to, 1, &climb, &ox, &oz) && !climb) turn = side * 26843545;
            }
            break;
        }
        if (climb) break;
        if (!side) {
            const int32_t obstacle = bwd_angle_atan2((int32_t)ox - basis.m[9], (int32_t)oz - basis.m[11]);
            side = wrap180((float)(obstacle - heading) / 65536.0f) < 0 ? 1 : -1;
        }
        turn += side * 13421772;
    }
    if (turn > 53687091) turn = 53687091;
    else if (turn < -53687091) turn = -53687091;
    s->avoid_side[actor] = side;
    m->dos_avoid_at = tick + (side ? 91 : 182);
    s->avoid_turn[actor] = (float)turn / 65536.0f;
    if (turn) {
        m->turn = ac->unit_class == 6 ? 0.0f : s->avoid_turn[actor];
        m->throttle = ac->unit_class == 6 ? 0.0f : step ? 0.25f : 1.0f;
    }
}

static void avoid_obstacles(msim *s, int i, ai_mind *m, float goal_bearing, float dt)
{
    static const float ANG[4] = {0.0f, 26.565f, 45.0f, 63.435f}, LEN[4] = {1.0f, 1.118f, 1.414f, 1.118f};
    world_actor *ac = &s->actors[i];
    float x = (float)ac->mech.origin[0], z = (float)ac->mech.origin[2], len, accum = 0;
    int step, side = s->avoid_side[i];
    if (m->throttle <= 0) { s->avoid_turn[i] = 0; return; }
    s->avoid_next[i] -= dt * 182.0f;
    if (s->avoid_next[i] > 0) {
        if (s->avoid_turn[i] != 0) { m->turn = s->avoid_turn[i]; m->throttle = s->avoid_thr[i]; }
        return;
    }
    if (side == 0) {
        /* the length factor +0x192, recomputed only while no side is set: the unit's VELOCITY (physics +0xf4 / +0xfc, cm/tick)
         * as (4 max + mid + min) / 4 (0x10030330) x 0.12987 (0x10247534), at least 0.3
         * (0x3e99999a) - not its top speed x throttle: a unit starting from rest probes 0.3 x 5000 cm = 15 m (the port's
         * 40 m probe from a standstill turned ORANSCN1's Trainer Maddog away from an object 37 m ahead into a wide loop
         * west; DOSBox: it turns tightly and heads off south-east) */
        float h = ac->mech.heading * 3.14159265f / 180.0f, a = s->across ? s->across[i] : 0.0f;
        float vx = fabsf((sinf(h) * m->speed + cosf(h) * a) / 182.0f), vz = fabsf((cosf(h) * m->speed - sinf(h) * a) / 182.0f);
        float f = ((vx > vz ? vx : vz) * 4.0f + (vx > vz ? vz : vx)) * 0.25f * 0.12987013f;
        if (ac->unit_class != 1) f *= 0.5f;   /* 0x100201c0: the unit record's class (+0) other than 1 - vehicles - probes half as far */
        s->avoid_len[i] = f < 0.3f ? 0.3f : f;
    }
    len = s->avoid_len[i] * 5000.0f;
    {
        float yc = s->units[i].y + (s->centre_h ? s->centre_h[i] : 550.0f), R = s->radius ? s->radius[i] : 450.0f;
        for (step = 0; step < 4; step++) {
            float a = (ac->mech.heading + (float)side * ANG[step]) * 3.14159265f / 180.0f, L = len * LEN[step];
            float p0[3] = {x, yc, z}, p1[3] = {x + sinf(a) * L, yc, z + cosf(a) * L}, ox = 0, oz = 0;
            int climb, hit = probe_engine(s, i, p0, p1, &climb, &ox, &oz);
            if (!hit) {
                if (step == 0 && fabsf(wrap180(goal_bearing - ac->mech.heading)) <= 1.0f) side = 0;
                if (step == 0 && side != 0) {
                    /* ahead is clear but the goal is still off to the other side: the engine probes 26.6 degrees back toward
                     * it from the unit's side (0x100201c0: 0x100204e0(-side, 1, ..): R - 1 cm out on that side) and, while
                     * that ray hits something not climbable, keeps turning away (+side x 409.6, 0x10247594) at full throttle -
                     * it follows the wall instead of steering straight back into it */
                    float bh = (ac->mech.heading - (float)side * ANG[1]) * 3.14159265f / 180.0f, Lb = len * LEN[1];
                    float hr = ac->mech.heading * 3.14159265f / 180.0f, off = (float)(-side) * (R - 1.0f);
                    float q0[3] = {x + cosf(hr) * off, yc, z - sinf(hr) * off}, q1[3];
                    int bclimb;
                    q1[0] = q0[0] + sinf(bh) * Lb; q1[1] = yc; q1[2] = q0[2] + cosf(bh) * Lb;
                    if (probe_engine(s, i, q0, q1, &bclimb, &ox, &oz) && !bclimb) accum += (float)side * 409.6f;
                }
                break;
            }
            if (climb) break;   /* 0x100204b0: a climbable / class 0x50 hit ends the scan - no turn, no wall follow */
            if (side == 0) {   /* 0x10020670: turn away from the thing hit (its centre: a terrain piece's too) */
                float ob = atan2f(ox - x, oz - z) * 180.0f / 3.14159265f;
                side = wrap180(ob - ac->mech.heading) < 0 ? 1 : -1;
            }
            accum += (float)side * 204.8f;
        }
    }
    s->avoid_side[i] = side;
    if (accum != 0) {
        if (accum > 819.2f) accum = 819.2f;
        if (accum < -819.2f) accum = -819.2f;
        s->avoid_turn[i] = accum;
        s->avoid_thr[i] = step != 0 ? 0.25f : 1.0f;   /* 0x100201c0: 1/256 (a quarter) when deflecting, else full (1/64) */
        if (ac->unit_class == 6) s->avoid_turn[i] = s->avoid_thr[i] = 0;   /* 0x100201c0: class 6 zeroes the output */
        m->turn = s->avoid_turn[i];
        m->throttle = s->avoid_thr[i];
    } else {
        s->avoid_turn[i] = 0;
    }
    s->avoid_next[i] = side == 0 ? 181.0f : 90.0f;
}

/* The player's autopilot obstacle avoidance: DOS 0x2db80 (from the autopilot 0x24ca0), the same scan as the AI's
 * (avoid_obstacles, 3Dfx 0x100201c0) with the player's differences - and the DOS probe's broad phase (dos_broad_reject):
 *  - checked every 10 ticks (DAT_0009581c + 10; AI 0x5b / 0xb6); between checks it returns "+0x182 != 0": the inputs it
 *    (or the nav steering) wrote last are held;
 *  - exits at once (0) when the unit cannot move (physics +0x88 == 0), or the throttle input is 0 with no side set, or the
 *    reverse input +0x2f is set;
 *  - the probe length factor +0x18c (recomputed only while no side is set): the velocity's size as the engine's
 *    (4 max + mid + min) / 4 of |+0xf4|, 0, |+0xfc| (16.16 cm/tick), << 16 / 500000 (0x7a120), a mech (class 1) not
 *    halved, at least 0x4ccc (0.3, the compare against 19660.8 at 0x90af4); the probe x 5000 cm (0x13880000);
 *  - probes 0 / 26.6 / 45 / 63.4 degrees toward the side (table 0x96374: local (x, z) = len / (0,1), (2,1), (1,1),
 *    (1,2) through the unit object's world matrix - DOSBox: the matrix is the player's own pose, translation = +0x50 /
 *    +0x58); a probe hit that is not climbable (0x1c2e0: a ground-type entry hit on a face with normal y >= 0xc41b, or
 *    class 0x50) sets the side away from the thing hit (0x2e060) and adds side x 204.8 (0x90afc x 0.25); a free step-0
 *    probe with the bearing error to the nav within 1 degree (0x230d0 < 0x10001) clears the side; with a side set and
 *    step 0 free, the wall follow: a probe 26.6 degrees back toward the goal from the unit's side R - 1 cm out
 *    (0x2df30 param 6) that hits something not climbable adds side x 409.6 (0x90b0c);
 *  - turn clamped to +-819.2 (0x3333333), throttle input 0x100 (a quarter of full) when a probe was blocked, else the
 *    saved +0x17a (the pilot's throttle) for the wall follow; input +0xc = turn.
 * Because of the DOS broad phase the probes see an object only at contact (its sphere holding the probe's start) unless
 * its centre lies ahead in both x and z: DOSBox TNJ4 the autopilot walks straight into S_1BQDAS, is pinned ~1-2 s, turns
 * away, follows the face and resumes toward the nav */
int msim_player_avoid(msim *s, float heading, float along, float across, float throttle, int reverse, int immobile,
                      float goal_err, float saved_thr, int *wrote, float *turn, float *thr)
{
    static const float ANG[4] = {0.0f, 26.565f, 45.0f, 63.435f}, LEN[4] = {1.0f, 1.118f, 1.414f, 1.118f};
    float now = (float)s->now * 0.182f, x = s->player[0], z = s->player[2], accum = 0, len;
    float yc = s->player_unit.y + s->player_centre_h, R = s->player_radius;
    int step, side = s->pav_side;
    *wrote = 0;
    if (!s->terrain || immobile || (side == 0 && throttle == 0) || reverse) return 0;
    if (now < s->pav_next) return s->pav_hit != 0;
    if (side == 0) {   /* 0x2dbea-0x2dc5e */
        float hr = heading * 3.14159265f / 180.0f;
        float vx = fabsf((along * sinf(hr) + across * cosf(hr)) / 182.0f), vz = fabsf((along * cosf(hr) - across * sinf(hr)) / 182.0f);
        float mx = vx > vz ? vx : vz, mn = vx > vz ? vz : vx;
        s->pav_len = (4.0f * mx + mn) / 4.0f * 65536.0f / 500000.0f;
        if (s->pav_len < 0.3f) s->pav_len = 0.3f;
    }
    len = s->pav_len * 5000.0f;
    for (step = 0; step < 4; step++) {
        float a = (heading + (float)side * ANG[step]) * 3.14159265f / 180.0f, L = len * LEN[step];
        float p0[3] = {x, yc, z}, p1[3] = {x + sinf(a) * L, yc, z + cosf(a) * L}, ox = 0, oz = 0;
        int climb, hit = probe_engine_ex(s, -1, p0, p1, 1, &climb, &ox, &oz);
        if (!hit) {
            if (step == 0) {
                if (fabsf(goal_err) <= 1.0f) { s->pav_hit = 0; side = 0; }   /* on course: the side cleared */
                if (side != 0) {   /* the wall follow: 26.6 degrees back toward the goal from the side R - 1 cm out */
                    float bh = (heading - (float)side * ANG[1]) * 3.14159265f / 180.0f, Lb = len * LEN[1];
                    float hr = heading * 3.14159265f / 180.0f, off = (float)(-side) * (R - 1.0f);
                    float q0[3] = {x + cosf(hr) * off, yc, z - sinf(hr) * off}, q1[3];
                    int bclimb;
                    q1[0] = q0[0] + sinf(bh) * Lb; q1[1] = yc; q1[2] = q0[2] + cosf(bh) * Lb;
                    if (probe_engine_ex(s, -1, q0, q1, 1, &bclimb, &ox, &oz) && !bclimb) accum += (float)side * 409.6f;
                }
            }
            break;
        }
        if (climb) break;   /* 0x2dce5 */
        if (side == 0) {   /* 0x2e060: away from the thing hit; +0x182 = it */
            float ob = atan2f(ox - x, oz - z) * 180.0f / 3.14159265f;
            side = wrap180(ob - heading) < 0 ? 1 : -1;
            s->pav_hit = 1;
        }
        accum += (float)side * 204.8f;
    }
    s->pav_side = side;
    if (accum != 0) {
        if (accum > 819.2f) accum = 819.2f;
        if (accum < -819.2f) accum = -819.2f;
        *wrote = 1; *turn = accum;
        *thr = step != 0 ? 0.25f : saved_thr;   /* 0x100 of the 0x400 full scale */
    }
    s->pav_next = now + 10.0f;
    if (getenv("MERCS_PAV_TRACE")) fprintf(stderr, "pav %.2fs side %d hit %d steps %d turn %.1f len %.0f\n", s->now / 1000.0, side, s->pav_hit, step, (double)accum, (double)len);   /* TEST ONLY */
    return accum != 0;
}

/* Legacy chord/world test retained for the no-eye fallback and other callers.
 * The ordinary posed AI pre-fire path uses ai_fire_clear above. */
static int los_blocked(const msim *s, float x0, float y0, float z0, float x1, float y1, float z1)
{
    int i;
    if (!s->world || !s->obstacle_part) return 0;
    for (i = 0; i < s->obstacle_count; i++) {
        const float *b = s->obstacles[i];
        float lo_x = x0 < x1 ? x0 : x1, hi_x = x0 > x1 ? x0 : x1, lo_z = z0 < z1 ? z0 : z1, hi_z = z0 > z1 ? z0 : z1;
        float o3[3] = {x0, y0, z0}, d3[3] = {x1 - x0, y1 - y0, z1 - z0}, t;
        mech3d one;
        if (b[1] < lo_x || b[0] > hi_x || b[3] < lo_z || b[2] > hi_z) continue;
        if (x0 >= b[0] && x0 <= b[1] && z0 >= b[2] && z0 <= b[3]) continue;
        memset(&one, 0, sizeof one);
        one.parts = (mech3d_part *)&s->world->parts[s->obstacle_part[i]];
        one.part_count = 1;
        if (seg_mech(&one, o3, d3, &t)) return 1;
    }
    return 0;
}

int msim_player_restart(msim *s)
{
    combat_unit *u = &s->player_unit;
    if (!u->shutdown || u->destroyed || (u->shutdown_pending && !u->override)) return 0;
    u->shutdown = 0; u->manual_down = 0;
    start_player_powerup(s);
    return 1;
}

void msim_end_now(msim *s)
{
    if (!s->ending) { s->ending = 1; s->player_lost = s->player_unit.destroyed; }
    s->over = 1;
    s->ended_at = s->now;
}

const char *msim_outcome_text(const msim *s)
{
    switch (s->outcome) {
    case 2: return "Mission successful";
    case 3: return "Mission failed";
    case 4: return "Mission time exceeded";
    default: return NULL;
    }
}

static int32_t result_seconds(int32_t ms)
{ return ms < 0 ? -1 : ms / 1000; }

int msim_capture_result_star(const msim *s, mercs_msn_star *out)
{
    mercs_msn_star staged;
    const mtbl_table *table;
    int i, t;
    if (!s || !out || s->player_table < 0 || s->player_table >= s->logic.table_count ||
        s->player_table >= MTBL_MAX_TABLES) return -1;
    t = s->player_table;
    table = &s->logic.tables[t];
    if (table->node_count < 0 || table->node_count > MERCS_MSN_ROWS ||
        s->logic.result[t] < 0 || s->logic.result[t] > 255) return -1;
    memset(&staged, 0, sizeof staged);
    staged.started_seconds = result_seconds(s->logic.start_time[t]);
    staged.resolved_seconds = result_seconds(s->logic.result_time[t]);
    staged.outcome = (uint8_t)s->logic.result[t];
    staged.node_count = (size_t)table->node_count;
    for (i = 0; i < table->node_count; i++) {
        const mtbl_node *node = &table->nodes[i];
        mercs_msn_node *to = &staged.nodes[i];
        size_t n;
        if (node->priority < 0 || node->priority > 255) return -1;
        to->visible = s->logic.shown[t][i] != 0;
        to->runtime_state = s->logic.state[t][i];
        to->priority = (uint8_t)node->priority;
        to->started_seconds = result_seconds(s->logic.started[t][i]);
        to->resolved_seconds = result_seconds(s->logic.ended[t][i]);
        /* DOS loader0x600b6..0x600e4: authored node +0x55=='M' becomes
         * runtime DWORD star+0x97. Preserve this proven loader projection. */
        to->objective_value = node->objective == 'M';
        for (n = 0; n < sizeof to->text && node->text[n]; n++) to->text[n] = node->text[n];
        if (to->visible && n == sizeof to->text) return -1;
    }
    *out = staged;
    return 0;
}

int msim_write_results(const msim *s, const char *path)
{
    mercs_msn_star star;
    uint8_t bytes[MERCS_MSN_BYTES];
    size_t size;
    FILE *f;
    int failed;
    if (msim_capture_result_star(s, &star) ||
        mercs_msn_encode_selected(&star, 1, 0, bytes, sizeof bytes, &size)) return -1;
    f = fopen(path, "wb");
    if (!f) return -1;
    failed = fwrite(bytes, 1, size, f) != size;
    if (fclose(f)) failed = 1;
    return failed ? -1 : 0;
}

int msim_enemy_fire_notice(msim *s, int actor, int target)
{
    int chance;
    if (!s || !s->actors || actor < 0 || actor >= s->actor_count) return 0;
    chance = mercs_motion_enemy_fire_chance(msim_dos_int, s->actors[actor].ai_gps6);
    /* Original 0x100234a9 draws once, even for a non-player target.
     * Its caller already established an accepted guided firing decision. */
    if ((int)mission_roll(s, 100) >= chance) return 0;
    if (s->minds) {
        ai_mind *m = &s->minds[actor];
        m->lock |= 0x80;
        if (s->units) s->units[actor].lock_target = target >= -1 ? target :
            target == -3 && (m->node_tgt >> 16) == 4 ? MSIM_TGT_THING(m->node_tgt & 0xffff) : -2;
    } else if (s->units) s->units[actor].lock_target = target >= -1 ? target : -2;
    if (target == -1 && s->on_sound) s->on_sound(s->shot_user, MERCS_SOUND_ENEMY_FIRE, NULL);
    return 1;
}

void msim_jet_audio(msim *s, const mech3d *m, const combat_unit *u, float elapsed_ticks)
{
    float origin[3], position[3];
    int q, found = 0, sound;
    if (!s || !m || !u || !u->jet_on) return;
    origin[0] = (float)m->origin[0]; origin[1] = u->y; origin[2] = (float)m->origin[2];
    /* Mercs 0x1006b47b / DOS0x33630: port7 replaces port6 when both
     * exist. The warning and the positional effect are mutually exclusive. */
    for (q = 6; q <= 7; q++)
        if (mech3d_mount_world(m, q, origin, m->heading, position) == 0) found = 1;
    sound = mercs_motion_jet_sound(combat_jet_refill_dos, u->human, found, u->jet_fuel, elapsed_ticks);
    if (sound < 0) return;
    if (combat_jet_refill_dos && sound != MERCS_SOUND_JET_FUEL) positional_sound(s, sound, position, 0);
    else if (s->on_sound) s->on_sound(s->shot_user, sound, sound == MERCS_SOUND_JET_FUEL ? NULL : position);
}

void msim_jet_flames_at(msim *s, const mech3d *m, float x, float y, float z, float heading)
{
    float o[3] = {x, y, z}, p[3];
    int q, n = 0;
    if (!s->on_effect) return;
    for (q = 6; q <= 7 && m; q++)
        if (mech3d_mount_world(m, q, o, heading, p) == 0) {
            mech3d_mount_rot(m, q, heading, s->fx_rot); s->fx_rot_ok = 1;   /* the jet node's orientation (0x1001bf90 -> 0x10045cc0) */
            s->on_effect(s->shot_user, FX_JET, p); n++;
            s->fx_rot_ok = 0;
        }
    if (!n) msim_jet_flames(s, x, y, z, heading);
}

void msim_jet_flames(msim *s, float x, float y, float z, float heading)
{
    /* engine 0x1001bf90: a flame at each of the two jet mounts every tick while jetting; the mounts
     * are taken as 1.2 m either side of the feet (port) */
    float h = heading * 3.14159265f / 180.0f, side;
    if (!s->on_effect) return;
    s->fx_rot[0] = cosf(h); s->fx_rot[1] = 0; s->fx_rot[2] = sinf(h);   /* the heading's yaw (no jet nodes here) */
    s->fx_rot[3] = 0; s->fx_rot[4] = 1; s->fx_rot[5] = 0;
    s->fx_rot[6] = -sinf(h); s->fx_rot[7] = 0; s->fx_rot[8] = cosf(h);
    s->fx_rot_ok = 1;
    for (side = -1; side <= 1; side += 2) {
        float p[3] = {x + cosf(h) * 120.0f * side, y + 50.0f, z - sinf(h) * 120.0f * side};
        s->on_effect(s->shot_user, FX_JET, p);
    }
    s->fx_rot_ok = 0;
}
