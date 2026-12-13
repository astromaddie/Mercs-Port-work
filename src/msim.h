/*
 * msim.h - a mission running: the MTBL interpreter driving the spawned groups.
 *
 * Native mission scripting, units, combat, collision and effects. Mercenaries'
 * original engine is the behavioral authority. This implementation reuses
 * mature MW2 source where applicable; unverified inherited routines remain
 * provisional, as documented in ASSUMPTIONS.md and the engine comparison.
 */
#ifndef MW2_MSIM_H
#define MW2_MSIM_H

#include "ai.h"
#include "combat.h"
#include "fx.h"
#include "mech3d.h"
#include "mtbl.h"
#include "prj.h"
#include "mercsresult.h"
#include "mercssalvage.h"
#include "mercsparticles.h"

#define MSIM_MAX_NAVS 64

/* Mercs detached-object registry: DOS0x36d48 / Win0x1007ca5c. The
 * ordinary type11 chunks use the physics pool but have no damage record. */
#define MSIM_MAX_DEBRIS 128
typedef struct {
    int     kind;            /* 0 / 1: CHUNKER1 / CHUNKER2; 2: a blown-off part (actor, part); 3: a world debris node (world part) */
    int     actor, part;     /* kind 2: actor index (-1 = the player) and its part index */
    float   p[3], v[3];      /* cm, cm/tick */
    float   ang[3], spin[3]; /* degrees, degrees/tick */
    float   base_rot[9];     /* orientation captured when detached, never the live actor's later pose */
    int     base_rot_ok;
    int32_t health_q16;      /* registered parts start at16HP; exact zero survives */
    int     destructible;   /* original registered detached/model objects only, not generic chunks */
    int32_t until;           /* expiry tick, or remaining visible ticks for DOS chunks */
    int     moving;
    uint8_t dos_motion_slot; /* one-based DOS physics pool slot, zero for Windows */
    uint8_t dos_chunk_slot;  /* authored DOS XPLO11 model slot */
} msim_debris;

typedef struct {
    char  name[17];          /* the BWD record name (YELLNAV1): what MTBL orders refer to */
    char  label[22];         /* NAVP name ("Nav Epsilon"), 21 chars like the engine (0x1003ee80); "" = unnamed */
    int   shown;             /* NAVP +16 nonzero: a nav the player can reach / see (0x10009b80 tests it) */
    int   selectable;        /* the player can cycle to it: NAVP +16 nonzero and +22 == 0 (3dfx 0x1001cea0) */
    float x, y, z, radius;   /* y: the nav point's height (NAVP; the altitude tape's target marker) */
    unsigned cls;            /* NAVP +0x1a: the objective nodes attach it by this class (0x1003ff60) */
    int   visited;           /* the player has reached it (0x10009b80 flag 0x20: scan nodes) */
} msim_nav;

#define MSIM_MAX_SHOTS 768

/* a thing (structure, index into msim.bld) as a lock / homing target - the engine's target kind 0x400 (mech +0xdc,
 * missile slot +0x34): player_lock_target, combat_unit.lock_target, msim_shot.homing */
#define MSIM_TGT_THING(b)  (-1000 - (b))
#define MSIM_IS_THING(t)   ((t) <= -1000)
#define MSIM_THING_OF(t)   (-1000 - (t))
/* Command-only target selection. Nav points cannot acquire a missile lock. */
#define MSIM_TGT_NAV(n)    (-100 - (n))
#define MSIM_IS_NAV(t)     ((t) <= -100 && (t) > -1000)
#define MSIM_NAV_OF(t)     (-100 - (t))

typedef struct {
    float x, y, z, vx, vy, vz;   /* cm, cm per tick */
    float ax, ay, az;            /* acceleration, cm/tick^2 (+0x14..+0x1c): at launch (0, -drop flag x planet gravity, 0);
                                  * a guided missile's is replaced by the guidance each tick, gravity and all (0x10045910) */
    float life;                  /* ticks left */
    int   weapon, owner;         /* owner: actor index, -1 = the player */
    int   homing;                /* guided at this actor (-1 the player, -2 none, MSIM_TGT_THING(b) a thing): engine 0x10045910 */
    float age;                   /* ticks flown (guidance starts after the first, +0xc0) */
    int   prox;                  /* +0x38 bit 0x8000: guidance found it within 1 m of the target's position (0x10045910);
                                  * the next tick it hits the target there (0x10044f60) */
    int   ams_distance;          /* Mercs projectile+0x54: -1 untried,0 rejected,positive intercept distance cm. */
    unsigned id;                 /* serial number used by the ordnance camera */
    int   dos_slot;              /* one-based BTHG slot, zero for an unbound projectile */
    float aim_o[3], aim_d[3];    /* TEST ONLY: the player's aim line when it was fired (the eye, the reticle's direction) */
    int   first;                 /* drawing only: the first projectile of its weapon's volley (combat volley_start) - the
                                  * Titanium engine gives that one a light (mercsw 0x1006c470 / 0x1006cd6c) */
} msim_shot;

/* the engine's integer servo (0x1003b700 set-up, 0x1003b740 step): value += (now - t) x (target - value) / tau in ticks,
 * integer arithmetic, snapped to the target when the step would reach or pass it; t = now on every step */
typedef struct { int32_t t, target, value, tau; } msim_iservo;
/* a unit's aim range (0x10018a20 set-up, 0x10044810 step): range = unit +0xa8 servo (value +0xb0: the aim ray's hit
 * range, drifting back to 50000 with tau 20 s), conv = unit +0x98 servo (value +0xa0, target +0x9c = +0xb0, tau 0.2 s):
 * the shots converge on the aim ray at conv.value (0x100448e0) */
typedef struct { msim_iservo range, conv; int ok; } msim_aim;

typedef struct {
    mtbl_logic   logic;
    world_actor *actors;
    int          actor_count;
    msim_nav     navs[MSIM_MAX_NAVS];
    int          nav_count;
    float        player[3];      /* the player's position (game units) */
    combat_unit *units;          /* one per actor (owned) */
    int         *armed;          /* actor has a loadout */
    combat_unit  player_unit;    /* the player's mech (TBR00STD unless set) */
    int          player_attacks; /* 1: the player fires (at player_target, or the nearest enemy in range) */
    int          player_jet_input; /* DOS controller input after player movement */
    int          player_masc, player_masc_gait; /* DOS switch and authored gait-key flag */
    int32_t      player_masc_roll_at; /* mission tick of the last malfunction roll */
    uint32_t     player_fire_mask; /* weapons that fire (bit i = weapon i); 0 = all */
    int          player_target;  /* actor index the player aims at, -1 = nearest */
    float        player_heading; /* the start point's facing (degrees) */
    float        player_facing;  /* the player's current heading (updated by the front end) */
    unsigned     rng;
    ai_dos_rng   dos_rng;
    msim_shot    shots[MSIM_MAX_SHOTS];
    int          shot_count;
    int16_t      dos_shot_kinds[255]; /* BTHG projectile kinds in allocation and impact order */
    int          dos_shot_kind_count;
    mech3d       pl_mech;        /* the player's collision model (Timber Wolf) */
    int          pl_mech_ok;
    float       *height;         /* per actor: model height (cm), for muzzle and aim points */
    int32_t     *wreck_until;    /* per actor (+1 for the player, last): the death sequence's end, ticks */
    float       *twist_limit;    /* per actor: MGEO +0x14 (deg); 361 = turrets turn freely */
    int          hits, misses;   /* projectile statistics */
    ai_library   ai;             /* the AIT programs */
    float      (*obstacles)[4];  /* building footprints: min x, max x, min z, max z (cm) - broad phase */
    int         *obstacle_part;  /* world part index for each footprint (faces tested) */
    const mech3d *world;         /* the mission's world (not owned; must outlive the sim) */
    int          obstacle_count;
    int          player_flank_slots[8]; /* attackers per slot around the player */
    float       *avoid_turn, *avoid_thr, *avoid_next;   /* per actor: held avoidance output */
    float       *avoid_len;      /* per actor: the avoidance probe's length factor (engine +0x192), kept while a side is set */
    float       *air_speed;      /* per actor: horizontal speed carried while airborne (cm/s) */
    int         *avoid_side;
    ai_mind     *minds;          /* per actor */
    int          ai_ok;
    combat_planet planet;        /* the mission's PLNT values */
    int          sound_range_m;  /* Original CLIM payload+4 signed meters; zero disables its range gate. */
    float        sound_listener[3];
    int          sound_listener_ok, sound_listener_cockpit;
    /* called for every projectile launched; first = the volley's first (weapon sound) */
    void       (*on_shot)(void *user, int weapon, int owner, int first, float x, float z);
    int          shot_loc;       /* during a player's on_shot (owner -1): the weapon's MEK location (slot +0x28) */
    int          shot_sound_variant; /* DOS playback-rate table index during on_shot, -1 when silent */
    /* weapon effects (fx.h): type and position (cm, game coordinates) - impacts on mechs and the
     * ground (engine 0x10045d00), and a mech's death explosion */
    void       (*on_effect)(void *user, int type, const float pos[3]);
    /* Optional indexed presentation. A palette request precedes nuclear
     * visual allocation; its refusal never cancels either damage channel. */
    void       (*on_palette)(void *user, int slot, int duration, int mode, int frame_ticks);
    /* Normal Mercs presentation boundary: after the leader callback and
     * before MTBL. The frontend steps then flushes its shared palette here. */
    void       (*on_presentation)(void *user, int frame_ticks);
    /* Once after simulation-created effects and area damage. Receives the same
     * integer delta used for creation and damage; redraws do not advance life. */
    void       (*on_effect_tick)(void *user, int frame_ticks);
    int        (*on_effect_retains)(void *user, int instance, unsigned generation);
    /* Original Mercs palette-particle producers: missile and debris smoke,
     * plus ballistic launches (DOS 0x63fa8/0x3684c/0x66458).
     * Visual observer only: it must not mutate simulation state or its RNG. */
    void       (*on_particle)(void *user, int kind, const float origin[3], const float delta[3]);
    mercs_particles *dos_particles; /* missile smoke draws from the DOS mission RNG */
    int32_t      dos_particle_far;
    fx_defs     *dos_fx_defs;      /* authored slots used by the headless effect pool */
    fx_world    *dos_fx_world;     /* created only when there is no effect frontend */
    int          fx_delta_ticks; /* integer difference of the retained 182-Hz clock; physics still uses float dt */
    int          fx_player_hit;   /* while on_effect runs for a hit on the player still alive: the effect type's flag 0x4000
                                   * (0x10045557) - its sound is not halved in the cockpit (0x1004643b) */
    float        fx_rot[9];       /* while fx_rot_ok: the orientation of the effect on_effect is starting - a muzzle flash's /
                                   * jet flame's mount node (0x10044a70: the node's world matrix copied to the effect object) */
    int          fx_rot_ok;
    int          fx_source_visual, fx_visual_valid; /* original visual before hit remapping, during on_effect */
    float        fx_light_point[3]; /* separate original E, only during on_effect; ordinary card/audio/area keep C */
    int          fx_light_point_valid;
    int          fx_instance;    /* optional visual pool identity supplied by on_effect, -1 without a display */
    unsigned     fx_generation;
    int          fx_attached, fx_attach_actor, fx_attach_node; /* current on_effect attachment context */
    int          fx_refused;      /* set by on_effect when the effect pool refused the effect (0x10045d00: a neighbour of the
                                  * type within 5 m, or no free slot) - then neither the effect nor its chunks */
    void       (*on_sound)(void *user, int sound, const float pos[3]);   /* a positional sound at pos (footsteps ...); -1 = the collision clang; pos NULL = a cockpit sound at volume 0x32 */
    void       (*on_rate_sound)(void *user, int sound, const float pos[3], unsigned rate_variant, int mirror);
    void       (*on_radio)(void *user, const char *sound);   /* a mission radio message (SNDS name), voice channel */
    /* the player's death sequence starts (controller case 4's first run, 0x1001a180: 0x1001be40 the death explosion), just
     * before its explosion: the front end moves the camera then, as the engine's player input 0x1001adf0 (state 4:
     * 0x1002df20, camera mode 1) runs before the unit updates in each frame (0x1000908e / 0x10009093) - unless the
     * death came inside the player's own update (combat_unit.down_in_update), whose case 4 runs at once */
    void       (*on_player_down)(void *user);
    anim_player *anim_pl;         /* per actor: the walk animation's key player (engine 0x1000dec0 / 0x1000b3a0) */
    int         *bump_with;       /* per actor: the mech it is in contact with (+2; 1 = the player), 0 none */
    float      (*contact_frac)[2];   /* per actor: the sub-cm part (x, z) of the last contact projection, added to the next move
                                  * (the engine's positions are floats / 16.16; integer cm lost the slow slide round a mech) */
    float       *across;          /* per actor: the ground velocity across the heading (cm/s, + right) a contact or a wall impact
                                     * left, easing off at 1/45 a tick (engine 0x10019310's one velocity vector) */
    float       *contact_acc;     /* per actor: in contact with a mech or a wall, the time (s) not yet run in 1/30 s moves */
    int         *contact_hold;    /* per actor: 1/30 s moves left in contact mode without a touch (msim_step) */
    int          no_player_muzzle;   /* the viewer's cockpit: the player's own flashes would fill the view */
    void        *shot_user;
    unsigned     player_class;   /* USERSTAR GPS +0x18: UserStar's class for the objective nodes */
    int          player_table;   /* explicit player GPS star index; result writer selects this star */
    unsigned     player_unit_flags; /* original GPS+0x1a runtime object flags */
    int          player_unit_class; /* skeleton GP+2, distinct from objective class */
    int          player_alliance;   /* selected STAR's raw alliance byte */
    char         player_skel[17], player_loadout[17];   /* from USERSTAR.BWD (shell), else Timber Wolf */
    int32_t      now;            /* ms */
    /* mission end (engine 0x10009f50 / 0x100374e0): the player's star (table 0) result or the player's
     * destruction starts a 1820-tick (10 s) end sequence, then the mission is over */
    int          outcome;        /* 0 running / none, 2 successful, 3 failed, 4 time exceeded */
    int          ending, over, player_lost;
    int          debug_invulnerable;   /* tests only: the player's destruction is ignored */
    int32_t      end_at, ended_at;   /* ms */
    /* ejection (player_unit.ejected / intact_out, combat.h): state 5 holds the end back 0x389 ticks - the controller
     * (0x1001adf0) sets the end flag DAT_1024c568 only then, the end sequence (0x100374e0) follows */
    int32_t      eject_at;       /* sim ms the player went out in state 5 (0 none) */
    int          player_counted; /* original bounded unit-loss statistics applied once */
    unsigned     shot_serial;    /* the last msim_shot id given */
    unsigned     player_last_shot;   /* id of the player's newest projectile (engine DAT_1025a69c when a missile) */
    void (*log)(void *user, const char *line);
    void        *log_user;
    int          player_vertical; /* 1: msim_step stands the player on the terrain (headless tools) */
    uint8_t      career[MERCS_CAR_BYTES]; /* complete DOS Mercs214-byte simulation record */
    int          music_track;
    int          chunky;       /* Combat Variables CHUNKY EXPLOSIONS (MW2SND.CFG +0x24): debris chunks; 0 = none (ASSUMED meaning) */
    int          collision_damage, difficulty;   /* Combat Variables (MW2DIF.CFG) */  /* the mission's CD track (MUSI -> MUS "trackNN" = "NN 0"), 0 = none */
    msim_debris  debris[MSIM_MAX_DEBRIS];
    int          debris_count;
    void        *terrain;        /* walkable surfaces from the world (types 0 and 5), see msim_ground */
    /* Lancemate orders (engine 0x10014390 / 0x10014290; the 3D edition's COMMAND COMPUTER, 0x10260950..) */
    prj_archive *arch;
    float       *online_at;      /* per actor: sim ms the mech comes online (start-up, engine 0x1001a180 state 0 -> 2) */
    float        player_online_at;
    unsigned     player_startup_sound_variant;   /* DOS MECTURX2 playback-rate table index */
    unsigned    *fly_seen;       /* [actor + 1] (0 the player): the blown-off locations already sent flying (blow_offs) */
    float       *radius;         /* per actor: contact radius, cm (MGEO int[6]; engine 0x1000ba20 touches at r1 + r2) */
    float        player_radius;
    float        player_vel[3];  /* the player's velocity, cm/tick (x, y, z; set by the front end): mech contacts use the
                                  * relative speed (engine 0x1000c160) */
    /* the player's autopilot obstacle avoidance (DOS 0x2db80 / 0x100201c0 on the player's unit record): +0x18a avoid side,
     * +0x182 the object the first blocked probe hit (nonzero: avoiding), +0x186 the next check (ticks), +0x18c the probe
     * length factor */
    int          pav_side, pav_hit;
    float        pav_next, pav_len;
    int          fx_light_ok;
    int         *ai_focus;       /* per actor: the attacker it turned on (0x10012520): -1 the player, -2 none */
    int         *ai_who;
    int         *powered_down;   /* per actor: shut down by a rest / hold node (states 10 / 11, mech +0xa0 |= 3) */
    int          sd_at_once;     /* the DOS rule for input +0x43 (self-destruct): destroyed at once (MW2.EXE 0x27785 ->
                                    0x265f0); else the 3D editions' state 7, 0x16a ticks first (0x1001a180) */
    int32_t     *sd_at;          /* per actor: the self-destruct's time (sim ms; 0 none) */
    /* the DOS end (MW2.EXE 0x16e80, set by the front end for the DOS look): the player's star resolved, the radio idle -
     * "Press any key to exit..." once more than 3 s (whole seconds, clock / 0xb6) have passed, any key then ends
     * (0x45d80), and the mission ends by itself past 0x14 s; else the 3D editions' CTRL-Q prompt and 0x71c ticks */
    int          dos_end, dos_prompted, dos_exiting, dos_exit_wait;   /* dos_exit_wait: the star resolved, waiting for the radio queue (0x1df08) */   /* dos_exiting: the player's mech gone - MW2.EXE 0x57918's quick exit */
    int32_t      dos_resolved_s;
    int         *seen_node;      /* per actor: the star's node last applied (0x10014520 runs on a change) */         /* per actor: whom it attacks (state 3), -1 the player, -2 none */    /* PLNT payload +0x38 == 0: explosions may take the scene light (0x1003de48 -> DAT_1025a6a8) */
    float       *centre_h;       /* per actor: centre above the feet, cm (MGEO int[0]: the climbable rise) */
    float        player_centre_h;
    int         *cmd;            /* per actor: commanded AI state (2 attack, 5 follow, 7 patrol, 8 godirect, 11 shutdown), 0 none */
    int         *cmd_target;     /* commanded actor, MSIM_TGT_THING / MSIM_TGT_NAV, -1 none */
    int         *engage;         /* per actor: engine +0x154 "engage at will" (0x100124a0: 0 in the player's star, 1 elsewhere) */
    int         *mate_target;    /* per actor: the enemy it was last fighting (engine condition 6, 0x10013090), -1 none */
    int         *defend_leg;     /* per actor: Defend patrol point 0-3 around the defended mech (0x10013f00), +4 once one is reached */
    int          star_post;      /* a starmate's sighting posted to the player (its leader): target actor + 2, 0 = none */
    int          player_victim;  /* the unit the player last hit (engine 0x10014110: the player's record "attacking" it), -1 */
    int          radio_busy;     /* set by the front end while mission radio is queued or playing (DAT_1024f6bc) */
    int32_t      end_flush_at;   /* the end sequence's radio flush time (0x10031640, 264 ticks in), ms */      /* a starmate posted a sighting to its leader, the player (0x100141e0), this step */
    int          player_nav;     /* the player's selected nav point (index into navs), -1 = none */
    int          star_formation; /* the player's star formation (0..5 echelon left .. wedge), -1 = as spawned */
    int          last_cmd[8];    /* per point (0 = all): the last command's menu index (0x10264468; 7 = "No Cmd") */
    void       (*on_message)(void *user, const char *text, int voice);   /* order acknowledgements (0x10031810) */
    int          pilot_voice[6]; /* Mercs group slots: GPS attribute7 selects one of33 original banks; -1 absent */
    unsigned char pilot_alternate[6]; /* per-slot check-in alternation (Mercs DOS0x52cb8) */
    unsigned char *msg_seen;     /* bit0 death announced; bit1 shutdown observed;
                                  * bit2 bounded original loss statistics applied */
    /* destructible world objects: GT chunks {i16 intact node, i16 destroyed node, .., +16 i16 hit points, +18 type,
     * +20 flags, +24 name[22], +46 sub-name[22]} (engine OBJ/GT handler 0x1003eb5c -> thing table 0x101e0280:
     * +0 flags, +8 hit points; damage 0x10046c20; destroyed: explosion 0x10045c30, swap 0x10046a90) */
    struct msim_building { int intact, destroyed, hp, type, inspected, side, flags; char name[23], sub[23]; float mn[3], mx[3]; } *bld;   /* side: alliance (AFFL team, 0x10019060; 2 none); flags: GT +20 (thing record +0) */
    int          bld_count;
    int          world_dirty;    /* a building changed: the front end re-uploads the world mesh */
    struct world3d_paths *paths; /* path tasks (PTBL): world parts flagged `moving`, placed every step (NULL: none) */
    char         scene[17];
    int          world_rebuild;  /* the collision surfaces are rebuilt at the next step */
    int          buildings_destroyed;
    uint8_t     *inspected;
    /* missile lock (engine 0x10044560): set by the front end - the selected weapon (player_unit slot) and the aim
     * (torso facing / pitch, degrees); kept here - player_lock: bit 0x8000 target in the 16-degree window and range,
     * 0x40 acquiring, 0x80 locked (after 0x16a ticks) */
    int          player_sel_w, player_lock_target;   /* -1: none; an actor, or MSIM_TGT_THING(b) a structure */
    int          player_aim_free;  /* 1: with no target the player fires along the aim (the front end; missionsim keeps the nearest enemy) */
    float        player_aim_yaw, player_aim_pitch;
    float        player_eye[3];    /* the aim ray's origin: the player's eye object (unit +0x44, the EYEO node - the camera's), */
#ifdef MERCS_OPENXR
    float        player_sight_cm;  /* unfiltered visual range before convergence smoothing */
#endif
    float        player_conv;      /* the convergence range the player's shots aim at (unit +0xa0; trace only) */
    int          reticle_actor, reticle_bld;   /* the unit the player's aim ray last struck (0x10044810 -> DAT_1025a664, kept
                                                * while the ray strikes nothing): an actor, or a thing (building); -1 none */
    msim_aim     player_aim;       /* the player's aim range servos (unit +0xa8 / +0x98) */
    /* Mercs area effects (retail Win 0x1004b4ef -> 0x1004b839): table-driven
     * damage/heat, geometric radius except expanding type35, lifetime. */
    struct msim_area {
        int type; float pos[3], r; int32_t duration, remaining;
        int owner, attached, actor, node;
        int instance; unsigned generation;
    } area[FX_LIVE];
    int          area_count, splash;
    float        fx_radius[FX_TYPES];
    msim_aim    *aim;              /* per actor: the same (stepped as each projectile leaves, 0x10043e2d) */
    int          player_eye_ok;    /* world cm, set by the front end each frame (0x10044950); 0: the body point pl_h x 0.7 */
    int          player_lock;
    float        player_lock_ticks;
    float       *ai_lock;         /* unused: the AI's missile lock is ai_mind.lock / lock_ticks (engine 0x10044560) */
    float       *provoked;        /* per actor: seconds left of "my group is under attack" (engine 0x10014110 / 0x10012de0) */         /* per actor: ticks its target has been held (AI lock, ASSUMED: the same 2 s) */
    mech3d       pl_pit;          /* the player's cockpit representation (repr 4 on the full skeleton): its collision */
    int          pl_pit_ok;        /* model while the view is the cockpit (player_cockpit) */
    int          player_cockpit;   /* 1: the camera is in the cockpit (mode 0; the front end sets it, default 1) */
    /* levels of detail in the collision list (3Dfx 0x100267d0 -> 0x10026330 -> 0x10026430, DOS 0x37580 -> 0x37060): a unit's
     * pieces are those of the representation it is DRAWN at - picked each frame by its distance from the camera - so shots,
     * probes and the aim ray meet that representation's spheres. cam_*: the render camera (the front end sets it each
     * frame; unset: the player's eye) and its LOD scale camera +0xa0 (2 x zoom / quality at the 640 reference) */
    float        cam_eye[3], cam_a0;
    int          cam_ok;
    unsigned char *col_repr;       /* per actor: the representation 0-3 in the collision list */
    mech3d     (*col_lod)[3];      /* per actor: representations 1-3 on the full skeleton, loaded when first needed */
    unsigned char (*col_lod_ok)[3];
    int          no_col_lod;       /* TEST ONLY (MW2_NO_COL_LOD): representation 0 for every unit, as before */
    float        player_twist;     /* the player's torso twist, degrees (the front end; poses the collision models) */
    float        player_controller_pitch; /* up-positive local aim servo; distinct from fallen world aim */
    mech3d       pl_shown;        /* the player's mech as drawn (posed with animation and twist): its mounts */
    int          pl_shown_ok;      /* per actor: inspected by the player's side */
    void        *message_user;
    /* the engine's collision list order (0x1000db80 / 0x1000dc60 put every entry at the HEAD of DAT_1024b320): per world
     * part its insertion number - the load's (record includes depth first, OBJ chunks in order; the BLK..ENDB objects
     * after the whole load, 0x10024fe0) or, for a destroyed variant, its swap's (0x10025180 -> 0x10025450); the list
     * runs from the highest. Filled by msim_set_world (clist_order) and building_swap */
    int         *clist_seq;
    int          clist_seq_n, clist_next;
    /* Mercs nuclear producer DOS0x65ba8 / Win0x1004c173 owns one
     * independent expanding damage area, not an ordinary effect-pool slot.
     * A new producer replaces this state before requesting its type22 visual. */
    struct {
        float pos[3];
        int32_t radius_cm, radius_cap_cm, remaining_ticks;
    } nuclear_wave;
    /* Titanium's wreck list (mercsw.dll 0x10059a10): a mech of the player's star
     * lost, or an enemy mech the player kills. Written as SALVAGE.MW2 with the
     * mission's return (mercs_bridge_publish). */
    mercs_salvage_wreck salvage[MERCS_SALVAGE_MAX_WRECKS];
    int          salvage_count;
} msim;

/* Mercs DOS0x2d408 / 0x2d23c. point0 addresses the player's group,1/2 the
 * lancemates,4 aircraft support (attack/join only; excluded from group orders).
 * target is an actor, MSIM_TGT_THING, MSIM_TGT_NAV (defend only), or -1 none.
 * Returns1 when the dispatch/acknowledgement ran, even if the AIT program
 * rejected every recipient;0 for no point or an invalid required target. */
enum { MSIM_CMD_ATTACK = 2, MSIM_CMD_ENGAGE = 3, MSIM_CMD_JOIN = 5, MSIM_CMD_DEFEND = 7, MSIM_CMD_DISENGAGE = 8,
       MSIM_CMD_SHUTDOWN = 11 };
int  msim_command(msim *s, int point, int order, int target);
/* DOS0x20ab0: normalize selection0 to the sole surviving lancemate, or keep0
 * when both are available. -1 means unavailable. select also plays check-in. */
int  msim_resolve_point(const msim *s, int requested);
int  msim_select_point(msim *s, int requested);
/* actor index of a lance point (1 = Point 2 ...), -1 if there is none or it is destroyed */
int  msim_point_actor(const msim *s, int point);
/* the COMMAND COMPUTER "Status:" index (engine 0x10064570: AI state + 1; 13 Destroyed), 0 = none */
int  msim_point_status(const msim *s, int point);
/* Change Formation (engine 0x10064540 -> 0x10018c70): 0 echelon left, 1 echelon right, 2 line abreast,
 * 3 line astern, 4 vee, 5 wedge (FORMATNS FTBL echelonl .. wedge). Returns 0 on success. */
int  msim_set_formation(msim *s, int formation);
/* Mercs pilot response selector: point0 both lancemates; 1/2 individual; 4 support.
 * phrase0 check-in,1 shutdown,2 attack,3 defend,4 join,5 disengage,6 kill,7 death. */
void msim_pilot_message(msim *s, int point, int phrase);
/* INSPECT_TARGET (engine action 0x12 -> input +0x3a, handled at 0x1001d5xx): the player's side inspects the target -
 * a mech (actor >= 0) or a structure (thing >= 0, index into bld) - when within its radius + 200 m; marks it for the
 * scan objectives (MTBL_K_SCAN). Returns 1 "Inspection successful", 2 "Target is beyond inspection radius", 0 nothing
 * (no target, or already inspected). */
int  msim_inspect(msim *s, int actor, int thing);   /* 1 inspected, 2 out of range, 3 inspected before, 0 no target */
/* the structure nearest the aim line within cone degrees (for TARGET_AT_RETICLE), -1 none */
int  msim_aim_thing(const msim *s, float yaw_deg, float cone_deg, float *distance);
/* the engine's weapon table +0x18: the weapon is guided (LRMs, Streak SRMs, Narc) */
int  msim_weapon_guided(int weapon);
/* Target minus source in cm, using current controller body centers. Source -1
 * is the player; target -1, actor indices and MSIM_TGT_THING are accepted.
 * Returns 1 for valid target geometry, 0 otherwise. Weapon/range/aim eligibility
 * remains the caller's responsibility. AI behavior3 can target class1 feet. */
int  msim_lock_delta(const msim *s, int source, int target, float delta[3]);
/* a thing's lock / homing point (engine 0x100257a0: its object's world position); 0 when gone */
int  msim_thing_point(const msim *s, int b, float p[3]);
/* Original type10 updates its position from the struck node every frame.
 * The node identity survives collision LOD switches and follows detached parts. */
int  msim_effect_attach_point(const msim *s, int actor, int node, float point[3]);
/* Original DOS0x29004 / Windows0x10080048: a state4 wreck breaks apart
 * on body contact, a world collision, or a hard landing. Returns1 once;
 * detached model pieces retain their own damage/expiry/attachment records. */
int  msim_break_wreck(msim *s, int actor);
/* its bounding sphere (0x10029890), for the target bracket (0x10022ea0); 0 when gone */
int  msim_thing_sphere(const msim *s, int b, float c[3], float *r);
/* tests: damage destructible object b (index into bld) */
void msim_damage_building(msim *s, int b, float dmg);
extern const char *const MSIM_STATUS_TEXT[14];   /* "None " .. "Destroyed " (0x102609e8) */
extern const char *const MSIM_FORMATION_TEXT[7]; /* "Echelon Left" .. "No Formation" (0x10260958) */

/* actors from world3d_actors(); the sim does not own them. */
int  msim_init(msim *s, prj_archive *a, const char *scene, world_actor *actors, int count);
/* FX-only integer clock boundary, also used before frontend-generated flames.
 * The surrounding simulation still advances by dt_ms / floating seconds. */
int msim_fx_ticks_for_step(const msim *s, int32_t dt_ms);
/* Original severed-leg body after translation/jets. actor=-1 is player;
 * model is the currently posed source skeleton. Updates its body pitch,
 * world center/feet coordinates, shared collision height and impact sound. */
int msim_fall_step(msim *s, int actor, mech3d *model, int32_t frame_ticks);
/* Apply the same retained debris pose to rendering and collision geometry.
 * The caller supplies the original model (or its display-only replacement). */
void msim_debris_transform(const msim_debris *debris, mech3d_part *part);
void msim_step(msim *s, int32_t dt_ms);
/* STARTUP_MECH on a shut-down player (engine 0x1001b011: state 3 -> 0 when flag 4 is clear or overridden, "Powering
 * up..."): the mech is up again and the start-up runs - online 0x43e + rand(0x16a) ticks later (0x1001ab71). Returns 0
 * (nothing done) while a heat shutdown is still pending and not overridden. */
int  msim_player_restart(msim *s);
void msim_landing_sound(msim *s, const float pos[3], float vy);
/* Skip the end-sequence wait (the engine's key during the ending), or abort a running mission. */
void msim_end_now(msim *s);
/* the nuclear effect and its expanding area damage at actor a (cheat "itsdabooomb") */
void msim_nuke_actor(msim *s, int a);
/* "Mission successful" / "Mission failed" / "Mission time exceeded" / NULL (engine strings). */
const char *msim_outcome_text(const msim *s);
/* Snapshot the complete CAR and the explicitly selected player's runtime star.
 * Preserves unresolved -1 and resolution time rather than the exit/fade time.
 * Native counters and mission logic still have unaudited inherited producers;
 * these helpers establish the verified Mercs serialization boundary only. */
int  msim_capture_career(const msim *s, mercs_car_record *out);
/* A confirmed native loss, once per actor. -1 is the player; source -2 means
 * no credited actor. State5 is pre-conversion ejection; state7 self-destruct
 * preserves the original invulnerability exception. Returns1 when applied,
 * 0 for guarded/already-counted/not-destroyed, -1 for invalid context. */
int  msim_record_unit_loss(msim *s, int victim_actor, int source_actor,
                         int32_t controller_state);
int  msim_capture_result_star(const msim *s, mercs_msn_star *out);
/* Mercs DOS0x1e0bc: exact2516-byte MW2MSN.CFG. */
int  msim_write_results(const msim *s, const char *path);
/* Mercs DOS0x65a10 ->0x5ec04: exact214-byte MW2CAR.CFG, not the old80-byte writer. */
int  msim_write_career(const msim *s, const char *path);
void msim_free(msim *s);
/* obstacles for avoidance (engine 0x100201c0): rays are tested against the world's faces;
 * `world` must stay alive while the sim runs */
void msim_set_world(msim *s, const mech3d *world);
void msim_test_power(msim *s, int actor, int up);   /* TEST ONLY: power an actor down (0) / wake it (1) */
/* TEST ONLY: one AI avoidance probe (0x100204e0 -> 0x100103e0) from p0 to p1 for no unit: 0 nothing, 1 a world entry, 2 a
 * unit's piece; (ox, oz) the centre of what it hit */
/* The player's autopilot obstacle avoidance (DOS 0x2db80 from the autopilot 0x24ca0; 3Dfx 0x100201c0 from 0x10015c00) with
 * the DOS probe's broad phase (0x3a745, see probe_engine): heading (deg), the velocity (cm/s along / across the heading),
 * the throttle input (fraction of full), reverse (input +0x2f), immobile (physics +0x88 == 0), the bearing error to the
 * nav (deg, wrapped), the saved throttle (+0x17a). Returns 1 while the avoidance steers (the autopilot then skips its nav
 * steering 0x229e0); when it wrote new inputs this check *wrote = 1 with *turn (input +0xc, of 1024) and *thr (input +8,
 * fraction of full); between its checks (every 10 ticks) the inputs are held. */
int  msim_player_avoid(msim *s, float heading, float along, float across, float throttle, int reverse, int immobile,
                       float goal_err, float saved_thr, int *wrote, float *turn, float *thr);
int  msim_test_probe(const msim *s, const float p0[3], const float p1[3], float *ox, float *oz);
/* TEST ONLY: the units a shot step o..o+dv strikes (the shots' own test): 1 with the unit (-1 the player), the piece's
 * location (0 none) and the step fraction, 0 for none */
int  msim_test_shot(msim *s, const float o[3], const float dv[3], int *unit, int *group, float *t);
int  msim_test_fire_line(msim *s, int k);   /* TEST ONLY: actor k pre-fire at player: 1 clear, 0 unit, -1 world/debris, -2 invalid, -3 aim gate */
/* index of the nearest living armed enemy actor within the player's weapon range, -1 if none */
int  msim_nearest_enemy(const msim *s, float *distance);
/* Terrain height under (x, z) for something at height y (engine 0x10010080): over the world's type 5
 * polygon terrain (upward faces) and type 0 boxes (their tops), the highest surface within 10 m of y,
 * else the highest below y, else 0. */
float msim_ground(const msim *s, float x, float z, float y);
/* As msim_ground over the fixed surfaces only (no moving object: a DropShip in flight) - the external camera's floor */
float msim_ground_fixed(const msim *s, float x, float z, float y);
/* Actor placement baseline. mech3d_pose applies the controller's MGEO centre
 * once for flight classes; adding it here would separate the rendered hull
 * from weapon mounts, target points and the simulation's collision centre. */
float msim_draw_y(const msim *s, int i);
/* jump-jet flames for a unit jetting at (x, y, z) facing heading (via on_effect) */
void msim_jet_flames(msim *s, float x, float y, float z, float heading);
/* the same at the mech's jet mounts (POFO slots 6 / 7) when it has them */
void msim_jet_flames_at(msim *s, const mech3d *m, float x, float y, float z, float heading);
/* Original jet audio: the final live exhaust mount, or the player's strict
 * low-fuel crossing warning. No fabricated mount for a model lacking jets. */
void msim_jet_audio(msim *s, const mech3d *m, const combat_unit *u, float elapsed_ticks);
/* Accepted guided AI firing decision: original GPS6 roll and player-only
 * ENEMYFIR cue. Return1 when original0x100234a9 also sets forced lock0x80. */
int msim_enemy_fire_notice(msim *s, int actor, int target);
/* As msim_ground, also giving the chosen surface's normal (n[3]; up for boxes and the flat plane). */
float msim_ground_n(const msim *s, float x, float z, float y, float *n);
/* Locomotion (engine 0x10019310): a step from (x0, z0) to (x, z) at height y is refused when steep
 * ground (normal y < 0.707) within 1 m ahead rises more than the step height (1 m), when the ground is
 * outside the window (more than 10 m up / 100 m down), or inside a type 1 obstacle. */
int  msim_can_step(const msim *s, float x0, float z0, float x, float z, float y);
/* Mech-mech contact (engine 0x1000ba20): every unit is a sphere (MGEO radius, centred centre_h above the feet). A move of
 * unit `self` (-1 the player) from centre p0 to centre p1 touches another unit when the centres come closer than
 * r1 + r2 and closer than before. Returns the unit touched (-1 the player, else an actor; -2 none) with the contact normal
 * n (from its centre toward p1, unit length), its centre c, r1 + r2 (*rr) and its velocity ov (cm/tick).
 * An overlapping state4 wreck breaks apart and returns -2 without a bounce. */
int  msim_unit_contact(msim *s, int self, const float p0[3], const float p1[3], float n[3], float c[3], float *rr, float ov[3]);
int  msim_can_step_hr(const msim *s, float x0, float z0, float x, float z, float y, float H, float R);   /* H centre height, R contact radius (MGEO) */
/* the same in 3D: the move also rises / falls by dy (an airborne unit's frame, combat_jets_dy; engine 0x10019310 ->
 * 0x1000b5e0 tests the whole (x, y, z) segment, extended by (1 - |u.y|) R + |u.y| H) */
int  msim_can_move(const msim *s, float x0, float z0, float x, float z, float y, float dy, float H, float R);
/* Retained reciprocal contact with `other` (-1 the player), without the closing
 * rule. A state4 wreck breaks before the distance recheck, matching the original
 * reciprocal branch. A live/ejected body responds only while p1 is inside. */
int  msim_unit_inside(msim *s, int self, int other, const float p1[3], float n[3], float c[3], float *rr, float ov[3]);
/* The second try after a mech-mech contact (engine 0x10019310 -> 0x10019a61): the move from the old centre p0 to the end
 * projected onto the sphere (centre q, r1 + r2 = rr) of the move's end p1 is tested again; the end lies on the sphere, so
 * whether it is "inside" (refused: the velocity doubled, 0x102473d4) is decided by rounding - the engine's own arithmetic
 * emulated here (3D floats ~50 %, DOS whole cm ~12 %, msim_dos_int). 1: refused. */
int  msim_contact_retest(const float p0[3], const float p1[3], const float q[3], float rr);
/* the representation actor k is drawn and collided at (0-3; see col_repr) and its collision model, posed as the unit */
int  msim_unit_repr(const msim *s, int k);
const mech3d *msim_unit_hull(const msim *s, int k);
/* A move (x0, z0) -> (*x, *z) refused by msim_can_step_hr (engine 0x1000b5e0 on a world hit, then 0x10019310's second
 * try): the unit ends a quarter of the untravelled distance off the touching point (the hit less the look-ahead R,
 * behind the start when the hit is nearer than R) along the move reflected by the surface (a type 6 sphere: on its
 * surface); if the move there is refused too, it keeps that point when the same object refused it and stays where it
 * was when another did. The velocity (*speed cm/s along heading_deg, signed, and *across cm/s across it, + to the right;
 * across may be NULL: taken as 0 and dropped) becomes the reflected direction x |velocity| x -0.25 (x -0.5 when the
 * second move was refused). n is unused (the hit's own normal is taken). Returns bit 0 when it stayed, bit 1 when the
 * impact is harmless (a climbable face with the feet in the ground window: no damage, no sound, no contact). */
void msim_block_normal(float n[3]);   /* the normal of the surface that refused the last msim_can_step_hr move */
const char *msim_block_what(void);   /* TEST ONLY: the model name of what refused it */
int  msim_world_impact(const msim *s, float x0, float z0, float *x, float *z, float y, float H, float R, const float n[3],
                       float heading_deg, float *speed, float *across);
/* the same for a 3D move (msim_can_move): *dy the move's vertical part in, the vertical move made out; *vy the vertical
 * velocity (cm/tick) in (its share of |velocity|), the reflected one out */
int  msim_world_impact3(const msim *s, float x0, float z0, float *x, float *z, float y, float *dy, float H, float R,
                        float heading_deg, float *speed, float *across, float *vy);
/* Inside a type 1 obstacle's XZ box (walls, buildings: engine 0x1000d520, any height)? n = its face normal. */
int  msim_wall_at(const msim *s, float x, float z, float n[3]);
/* the last msim_world_impact's object takes the walking-impact damage (engine 0x1000c3c0 -> 0x10046c20) of a unit
 * moving at speed cm/tick (owner -1 the player, else the actor); does that object have a thing (sound 0xc8 / 0xe5)? */
void msim_impact_damage(msim *s, int owner, float speed);
int  msim_impact_destructible(const msim *s);
/* the living armed enemy closest to the aim direction (degrees, game yaw) within
 * `cone` degrees and weapon range; -1 if none */
int  msim_aim_target(const msim *s, float aim_yaw, float cone, float *distance);
/* the engine's throttle-to-speed chain (0x1001a180 / 0x100190d0), one frame of `ticks` (182 Hz): *thr = c[0x13] (fraction
 * of full, signed for the player's reverse) servoed toward thr_target; *spd = c[0xb] servoed toward the drive c[10];
 * *vel = the ground velocity along the heading (cm/s) approaching *spd. rev = -0.5 for an AI reversing (input +0x2f),
 * else 1; drive 0 = not up / immobile (c[10] cleared); slow: a walk key flagged 0x10 has run (servo T 90.5 ticks, else
 * 36.2). top = full-throttle speed, cm/s */
/* 1: the DOS edition's integer throttle servo (MW2.EXE 0x49b80: truncating, stalls 5 / 1024 of full short at 30 fps) and
 * servo taus 36 / 91; 0: the 3Dfx DLL's floats (36.2 / 90.5). The front end sets it by edition */
extern int msim_dos_int;
/* DOS 0x30cf6 and 0x30d01 step the torso and pitch in 16.16 degrees. */
float msim_dos_aim_servo(float value, float demand, int ticks, int time_constant);
void msim_drive_step(float *thr, float *spd, float *vel, float thr_target, float rev, float top, int drive, int slow, float ticks);
/* a mech's full-throttle speed c[0x22] / 64 (cm/s) on a planet of gravity_g, in DOS MW2.EXE's integer steps */
float msim_top_speed(int walk_mp, float gravity_g);
/* the player's throttle preset n (0 = STOP .. 9 = FULL) as a fraction of full: DOS n x 113 / 0x400 */
float msim_throttle_preset(int n);
/* the directional jets' drag coefficients in the DOS edition's integers (DOS 0x26ba2): thrust T (cm/tick^2) and top
 * walking speed (cm/s) in; drag per tick = S x (k S + B) for the drift speed S (cm/tick) */
void msim_jet_drag(float thrust, float top_cm_s, float *k, float *B);

#endif
