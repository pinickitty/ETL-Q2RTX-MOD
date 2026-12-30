/*
Copyright (C) 2026

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

/*
===============================================================================

ENEMY TERRITORY'S OWN GAME ON ITS MAPS (ET Step 4b, 2026-12-11)

An Enemy Territory map ("map et/oasis") is the world Quake II's renderer
path traces; with etl_game 1 ET: Legacy's own engine plays it as well, in
etlengine.dll (inc/etl/etlengine.h: ET: Legacy 2.86.2's engine, headless,
behind a plain-C API), with ET's game - eG (legacy_eg) and its bots by
default. Each frame:

- CL_ETL_Frame runs one engine frame (its server, its client game);
- CL_ETL_RenderView draws ET's view in place of ours: its camera, and every
  model its client game handed its renderer - movers and doors (the world's
  "*n" models where ET has them now), the guns and crates (MD3, and MDC
  through refresh/model_mdc.c), the players (MDM through
  refresh/model_mdm.c, posed by the bones ET's renderer built:
  entity_t.joints), with the .skin ET chose (R_ETSkinnedModel) - instead of
  the stand-ins our own server puts there (server/init.c
  et_entity_string).

The engine is loaded from <basedir>/etl_engine_dir/etlengine.dll and reads
the game from <basedir>/etmain, legacy and legacy_eg - the same folders
q2rtx reads ET's maps from - with its own config and logs in
<basedir>/etl_engine_dir/etlhome. Its network is off (net_enabled 0): a
devmap is a local game. Nothing of the user's own ET: Legacy install is
read or written.

What is not drawn yet, and counted (etl_show 1): beams, rail rings,
lightning, a model drawn whole with one shader (custom_shader: ET's
highlight and invisibility passes). Sprites, polys and rail cores are drawn
(etl_add_sprite, etl_add_poly, etl_add_rail). Keys and the mouse go to ET's game while it
plays (INPUT below); its HUD and menus are not drawn yet.

etl_script runs ET console commands at times after its map started, for
headless checks: "<seconds> <command>|<seconds> <command>..."; a command that
starts with '!' is ours instead (a screenshot of the frame then).

===============================================================================
*/

#include "client.h"
#include "common/latstats.h"   // cl_lat_stats (lat19)
#include "common/bsp.h"
#include "system/system.h"
#include "common/q3shader.h"
#include "format/bsp3.h"
#include "common/cpuprof.h"     // Sys_Microseconds (etl_decals_clip timing)
#include "etl/etlengine.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <netdb.h>
#include <unistd.h>
#include <fcntl.h>
#endif

extern int      r_numentities;                          // view.c

static cvar_t *etl_game;            // 1: ET's own game plays ET maps
static cvar_t *etl_engine_dir;      // the DLL's folder under the base dir
static cvar_t *etl_fs_game;         // ET's mod
static cvar_t *etl_bots;            // bots to fill the game with (Omni-Bot), 0 none
static cvar_t *etl_devmap;          // 1: devmap (cheats: setviewpos, noclip), 0: map
static cvar_t *etl_connect;         // a server to join (host:port): ET's network on, no local game
static cvar_t *etl_password;        // its join password (ET's "password")
static cvar_t *etl_favorites;       // servers put in ET's own browser's Favourites ("host:port host:port"), sys/etl_fav.c
static cvar_t *etl_password_file;   // a file whose first line is their join password: given to ET only joining one of them
static bool etl_fav_sent;           // etl_favorites told to this engine (etl_favorites_frame)
static cvar_t *etl_net_port;        // online: ET's client socket (0: 27990, as before; another number: that one - two games on one machine)
static cvar_t *etl_local_server;    // 1: a local bot game's server (ET's game + Omni-Bot) in a process of its own (OUR OWN LOCAL SERVER), 0: in ours
static cvar_t *etl_script_after_game;   // 1: etl_script's clock starts when ET's game first shows this map (its cgame is up), not at ours' start
static cvar_t *etl_fair_play;       // hold the map cfg's render cvars: 0 never, 1 without cheats (map, online), 2 always
static cvar_t *etl_fair_lock;       // 1: online, every picture cvar that could show more than stock held at its default (common/cmd.c Cmd_FairLock); built with CONFIG_ETL_FAIR_LOCK: always online, this is not read
static cvar_t *etl_script;          // timed commands, see above
static cvar_t *etl_fxlog;          // >0: log this frame's effect quads by shader (veil probe), counts down
static cvar_t *etl_fxlog_all;      // >0: etl_fxlog also lists every quad nearer than this (FXQ lines)
static cvar_t *pt_q3_effect_gl_order_cvar;   // the renderer's pt_q3_effect_gl_order: GL1 ORDER on
static cvar_t *etl_show;            // 1: a line a second of what was drawn and not
static cvar_t *etl_entities;        // 0: ET's camera only, our own entities
static cvar_t *etl_shader_clock;    // 1: Quake III shaders and deforms run on ET's game clock, 0 ours - see SHADER CLOCK
static cvar_t *etl_close_limbo;     // 1: the limbo menu is closed when it is all ET draws
static cvar_t *etl_input;           // 1: keys and the mouse go to ET's game while it plays
static cvar_t *etl_fx_soft_add;     // 1: ET's soft-added effects (the flamethrower's fire) laid in the game's numbers - see etl_stage_blend
static cvar_t *etl_fx_add_numbers;  // 1: ET's plain added effects (GL_ONE / GL_SRC_ALPHA GL_ONE: the tracer debris) laid in the game's numbers too - see ADDED IN THE NUMBERS
static cvar_t *etl_fx_soft_order;   // 1: ... laid at their place among the other effects, unfogged - see etl_stage_blend
static cvar_t *etl_fx_nofog;        // 1: an effect of a nofog shader left out of the map's fog where it covers the pixel most - see etl_stage_blend
static cvar_t *etl_fx_stages;       // 1: an effect shader's further plain stages drawn too (bullet / wood / metal marks), mipped; an added one only as a soft add in the game's numbers (etl_fx_soft_add, pt_q3_effect_numbers, the map's full light), else left out - see ALL ITS STAGES
static cvar_t *etl_fx_mip;          // 1: (etl_fx_stages) a mark and its stages mipped as GL1 mips them - see ALL ITS STAGES (review_day/fixes/mip27)
static cvar_t *etl_fx_preload;      // 1: effect shaders' pictures loaded when ET registers them (etl_fx_preload_new)
static cvar_t *etl_2d_preload;      // 1: 2D shaders' pictures loaded when ET registers them (etl_2d_preload_new)
static cvar_t *etl_model_preload;   // 1: the players' models and skins (HUD head too) loaded when ET registers them, 2: all its models and skins (etl_model_preload_new)
static cvar_t *etl_follow_wait;     // 1: after ours asked ET's game for a map, the map it is leaving is not followed (etl_follow_world)
static cvar_t *etl_load_hold;       // 1: ET's map load, the preloads and their textures inside ours' load (etl_load_hold_run)
static cvar_t *etl_world_match;     // 1: ET's scene drawn only while its world is ours' map (etl_world_ours; on with etl_load_hold too)
static cvar_t *etl_model_bodies;    // 1: the bodies made all at once behind the load, each .mdm fitted once (model_mdm.c), the pose kept
static cvar_t *etl_effects;         // 1: its sprites and polys (smoke, flames, marks) as quads
static cvar_t *etl_rain_width;      // a raindrop's least width on screen, pixels (etl_widen_drop)
static cvar_t *etl_rain;            // 1: rain on the maps with no weather of their own, 0 none (at once; ET's menu too) - see RAIN
static cvar_t *etl_smoke_cv;        // pt_q3_smoke_light, the renderer's: smoke in the light, offline only - see VOLUMETRIC SMOKE, THE SMOKE'S SWITCH
static cvar_t *etl_rain_skip;       // ... but never on these maps (the snow and desert ones), names with spaces between
static cvar_t *etl_rain_atmosphere; // the rain's drops, wind and gusts, as a map's "atmosphere" key - see RAIN
static cvar_t *etl_rain_alpha;      // a raindrop's opacity, times the game's at its base; 0 its tip's (etl_widen_drop)
static cvar_t *etl_sound;           // 1: ET's own sound, its mixer on its own audio device (read at start)
static cvar_t *etl_draw2d;          // 1: ET's own 2D (HUD, menus, console) over the image in place of ours
static cvar_t *etl_hud_models;      // 1: the HUD's and menus' own 3D views (the player's head) drawn in the 2D layer
static cvar_t *etl_hud_models_blend;  // 1: their blended layers too: the blood skin under 60 HP, the rank on the helmet
static cvar_t *etl_hud_models_exact;  // 1: their pixels where triangles pass through each other as a depth buffer leaves them
static cvar_t *etl_hud_models_rank;   // 1: the rank on the helmet as its shader says: mip levels, alphaFunc GE128 (not blended)
static cvar_t *etl_hud_models_filter; // 1: their textures read at the mip level GL1 takes (nearest level, no anisotropy)
static cvar_t *etl_show_2d;         // > 0: list the frame's 2D calls (shader, box, colour, view) once, then count down
static cvar_t *etl_2d_depth_equal;  // 1: every depthFunc equal picture cut to the compass mask, not only the next one
static cvar_t *etl_2d_stages;       // 1: a 2D shader's every stage drawn (blends, tcMods, rgbGen/alphaGen) - see ALL ITS STAGES
static cvar_t *etl_limbo_view;      // 1: a small world view (the limbo menu's objective camera) drawn in its own box - see THE LIMBO CAMERA
static cvar_t *etl_show_parts;      // > 0: list the main view's model entities (first person, or all with 2) once, then count down
static cvar_t *etl_model_custom_cutout;  // A MODEL WITH A SHADER OF ITS OWN: 1 = drawn when that shader is a plain cut-out (the rank on a helmet); 0 = left out
static cvar_t *etl_model_axes;      // A MODEL'S OWN AXES: 1 = squashed/scaled axes drawn as the game gave them; 0 = angles + one scale
static cvar_t *etl_rails;           // rail cores (railgun's crane cable), etl_add_rail; 0 = not drawn
static cvar_t *etl_coronas;         // ET's lamp coronas over the view, as GL1 adds them; strength 0..1 (0 off) - see CORONAS
static cvar_t *etl_coronas_numbers; // ... added in the picture's display numbers, this strength (1 the game's); 0 in light - see CORONAS
static cvar_t *etl_dlights;         // its dynamic lights (muzzle flashes, explosions): intensity per unit of radius, 0 none
static cvar_t *etl_dlights_hold;     // (debug) >0: the last frame's dlights kept on for this many ms after they go (measuring) - see FLASH LIGHT
static cvar_t *etl_dlights_carried;  // >0: a dlight this close to the eye is the player's own (no shadow of his gun or body) - see FLASH LIGHT
static cvar_t *etl_dlights_unbury;   // >0: a dlight inside solid put this far over the top it is under - see FLASH LIGHT
static cvar_t *etl_dlights_own_dist; // >0: the player's own flash (etl_dlights_carried) no farther than this from the eye - see FLASH LIGHT
static cvar_t *etl_dlights_linear;   // >0: a dlight as GL1 lays it (its light falls off linearly to its radius), this many times GL1's - see FLASH LIGHT
static cvar_t *etl_dlights_gl1;      // >0: a ball dlight laid exactly as GL1 lays it, in the screen's numbers and not traced, its intensity x this - see FLASH LIGHT, GL1
static cvar_t *etl_decals_ink;       // 1: a black-blend mark (a bullet hole) laid on the surface's albedo - see THE HOLE ON THE SURFACE (review_day/fixes/far29)
static cvar_t *etl_decals_ink_power; // (etl_decals_ink) the power its (1 - alpha) is made light with; 0: 2.2
static cvar_t *etl_decals_movers;    // 1: a mark on a brush model (a door, a lift) kept on it and moved with it - see MARKS ON MOVERS (review_day/fixes/ink31)
static cvar_t *etl_splash;           // 1: ET's flat splash (RT_SPLASH: a water impact's ripple rings) drawn - see THE RIPPLE ON THE WATER (review_day/fixes/glass33)
static cvar_t *etl_decals_clip;      // 1: a mark cut to the surfaces it is projected on, none on nomarks ones, as GL1 - see MARKS CUT TO THEIR SURFACES (review_day/fixes/glass33)
static cvar_t *etl_decals_clip_raw;  // (test) 1: etl_decals_clip's pieces as ff651445 made them - a quad for every cut triangle, none merged (clip35)
static cvar_t *etl_decals_burn_power; // >0: an ET darkening mark (GL_ZERO GL_ONE_MINUS_SRC_COLOR: the explosions' scorch) made light with this power, not 2.2 - see THE SCORCH'S STRENGTH (clip35)
static cvar_t *etl_decals_scene;     // 1: a decal for one scene only (the shadow blobs) kept apart from the marks, which then last their life - see MARKS LAST THEIR LIFE
static cvar_t *etl_decals_project;   // 1: a four-point decal (the players' shadow blobs) is put down where ET projects it - see ET's decals
static cvar_t *etl_dlights_log;      // (debug) >0: this many frames, every dlight the game hands over, logged - see FLASH LIGHT
static cvar_t *etl_dlights_gl1_smooth; // ... 1: worked at every pixel, not at a triangle's corners as GL1 does - see FLASH LIGHT, GL1
static cvar_t *etl_dlights_hybrid;   // with etl_dlights_gl1: 1 the GL1 dlight traced too, kept off the eye's own surface; 2 its shine kept there - see FLASH LIGHT, HYBRID
static cvar_t *etl_dlights_gl1_own;  // with etl_dlights_gl1 0: a ball dlight within this many units of the eye (the player's own muzzle flash) laid as GL1's - see FLASH LIGHT, THE OWN FLASH AS GL1
static cvar_t *etl_dlights_directed; // ... a light from a way (a thunder's flash) as the game lays it on every surface, this strength (1 the game's); 0 a ball light - see LIGHTNING

typedef enum {
    ETL_OFF,        // never started
    ETL_RUNNING,
    ETL_DEAD        // failed or stopped: not started again this run
} etl_state_t;

#define ETL_MODEL_CACHE     4096    // ET model handles
#define ETL_MAX_JOINTS      32768   // a frame's bones, all bodies
#define ETL_SKINNED_CACHE   1024
#define ETL_PICS            4096    // ET's 2D shaders' pictures
#define ETL_PICS_PRELOAD_SPARE 256  // of them, not filled ahead of time (etl_2d_preload_new)
#define ETL_STAGED          64      // of them, those drawn stage by stage (etl_2d_stages)
#define ETL_FX_SHADERS      1024    // shaders its effects drew with
#define ETL_FX_PRELOAD_SPARE 256    // of them, not filled ahead of time (etl_fx_preload_new)
#define ETL_MAX_QUADS       4096    // a frame's sprites and poly pieces
#define ETL_MAX_DECALS      1024    // marks kept (the oldest go first)
#define ETL_MAX_SCENE_DECALS 512    // a scene's decals for that scene only (etl_decals_scene)

// a 2D shader drawn stage by stage (etl_2d_stages: ALL ITS STAGES); named types, not
// __typeof__, which MSVC's C compiler does not take in every mode
typedef struct {
    qhandle_t   pic;            // 0: not drawn
    int         flags;          // R_2D_*
    bool        clamp;          // clampMap
    bool        black;          // GL_ZERO GL_ONE_MINUS_SRC_ALPHA: black by its alpha
    int         rgbgen, alphagen;
    vec3_t      rgb_const;
    float       alpha_const;
    q3wave_t    rgb_wave, alpha_wave;
    int         num_tcmods;
    q3tcmod_t   tcmods[Q3S_MAX_TCMODS];
} etl_stage2d_t;

typedef struct {
    int             num_stages;
    etl_stage2d_t   stages[Q3S_MAX_STAGES];
} etl_staged_t;

static struct {
    etl_state_t         state;
    bool                active;     // running on the map we have
    void                *library;
    const ete_export_t  *api;
    char                map[MAX_QPATH];
    char                following[MAX_QPATH];   // a map ET's game went to that ours is loading
    unsigned            following_since;
    unsigned            start_ms;   // cls.realtime at its map's start
    int                 script_next;    // etl_script items done
    unsigned            script_game_ms; // etl_script_after_game: cls.realtime when ET's game first showed this map (0: not yet)
    int                 world_serial;
    int                 fx_preloaded;   // ET's shader handles below this were looked at (etl_fx_preload_new)
    int                 pics_preloaded; // ... and for their 2D pictures (etl_2d_preload_new)
    int                 models_preloaded, skins_preloaded, ranks_preloaded; // ET's model, skin, shader handles below these (etl_model_preload_new)
    int                 cutouts_preloaded;  // ET's shader handles below this looked at for the rank meshes (etl_preload_rank_meshes)
    int                 pairs_waiting;  // bodies not made yet (etl_preload_pairs)
    bool                pairs_spread;   // ... made one a frame
    char                left_map[MAX_QPATH];    // the map ET was on when ours disconnected from it (etl_follow_wait)
    char                stale_world[MAX_QPATH]; // ... the one not to follow back to while ET leaves it
    unsigned            stale_since;
    bool                stale_noted;
    unsigned            draw_models, draw_models_us;    // etl_show: models first registered while drawing, this frame
    int                 hold_old_world; // etl_load_hold: ET's world_serial when ours asked it for the map (-1: any world will do)
    bool                hold_watch;     // ... ET's console read for a map it will not load (etl_print)
    bool                hold_server;    // ... its server started on the map
    char                hold_refused[128];  // ... and the line that said so
    bool                refused_menu;   // ... and its client went to its menu: the world its scene still names is not followed
    bool                world_other;    // etl_world_match: ET's scene is of another world than ours' map, not drawn
    bool                world_reload;   // online now: ours' map read again from the install, though ET's game is on it (CL_ETL_Frame)
    bool                world_reload_armed; // ... once the renderer's restart has loaded it (CL_ETL_MapLoaded): the two one after the other
    int                 world_other_frames;

    // ET model handle -> ours, per world (0 not tried, -1 none)
    int                 models[ETL_MODEL_CACHE];
    struct {
        int model, skin;
        int handle;
    }                   skinned[ETL_SKINNED_CACHE];
    int                 numskinned;

    // the last view of the world it drew: kept for frames that draw none
    bool                have_view;
    vec3_t              view_origin, view_angles;
    float               view_fov_y;
    unsigned            rain_shown;
    int                 view_rdflags;
    bool                have_clock;             // view_time is set (SHADER CLOCK)
    int                 view_time;              // its main view's time, ms
    int                 screen_w, screen_h;     // ET's screen: ours, when it started
    unsigned            limbo_since, limbo_closed;  // cls.realtime: only its limbo camera drawn since; closed at

    // its effects' shaders: the picture and how it is blended (0 none)
    struct {
        char        name[MAX_QPATH];
        qhandle_t   image;
        int         blend;          // DECAL_*
        int         rgbgen, alphagen;   // Q3RGB_*, Q3ALPHAGEN_* of its stage
        vec3_t      rgb_const;
        float       alpha_const;
        bool        rain;       // gfx/misc/raindrop: a drop's triangle kept a pixel wide (etl_add_poly)
        bool        rgb_entity, alpha_entity;   // rgbGen / alphaGen entity (else unstated: white, 1)
        bool        filter;     // with DECAL_DARKEN: blendfunc filter, a multiply (R_QUAD_FILTER)
        int         soft_add;   // GL_ONE (1) / GL_SRC_ALPHA (2) GL_ONE_MINUS_SRC_COLOR: a soft add (etl_fx_soft_add)
        int         plain_add;  // GL_ONE (1) / GL_SRC_ALPHA (2) GL_ONE: a plain add (etl_fx_add_numbers)
        bool        nofog;      // its shader is nofog (etl_fx_nofog)
        int         gl_sort;    // GL1's sort for it (tr_shader.c SS_*): stated, or what FinishShader gives (GL1 ORDER)
        int         handle;     // ET's shader handle (its creation order in GL1), 0 not seen
        int         stage;      // the stage of its shader drawn (-1: an implicit shader's picture)
        int         root_stage; // (etl_fx_stages) the stage the effect itself is drawn with (etl_fx_shader's)
        int         next_stage; // (etl_fx_stages) its next stage drawn as well: an fx; -1 none, -2 not looked at
        bool        brighten;   // (etl_fx_stages) GL_DST_COLOR GL_ONE: what is under it times 1 + its picture (R_QUAD_BRIGHTEN)
        bool        black;      // GL_ZERO GL_ONE_MINUS_SRC_ALPHA: black by its alpha (etl_decals_ink)
        bool        smoke;      // "smoke" in its name: smokepuff, smoketrail, blacksmokeanim.. (VOLUMETRIC SMOKE)
    }                   fx[ETL_FX_SHADERS];
    int                 numfx;
    struct {
        char            name[MAX_QPATH];
        qhandle_t       pic;            // 0: none (drawn as nothing), -1: a white fill
        int             flags;          // R_2D_ADDITIVE: its shader adds its light
        int             vertex;         // 1: its colour is the SetColor's, 2: its alpha (else tint's)
        float           tint[4];        // rgbGen / alphaGen const, else 1
        bool            depth_equal;    // its stage's depthFunc equal (etl_2d_depth_equal)
        int             staged;         // its stages in staged[] (etl_2d_stages), -1 none, -2 not looked at yet
    }                   pics[ETL_PICS];
    int                 numpics;
    // a 2D shader drawn stage by stage (etl_2d_stages: ALL ITS STAGES)
    etl_staged_t        staged[ETL_STAGED];
    int                 numstaged;
    qhandle_t           white_pic;      // a 1x1 white picture, for fills drawn as triangles
    int                 draw2d_total, draw2d_skipped;   // etl_show
    int                 coronas_drawn;                  // etl_show (CORONAS)
    int                 num_quads;
    int                 fx_dropped;     // etl_show: pieces with no picture or no room
    int                 quads_total;    // etl_show: quads drawn
    int                 lights_total;   // etl_show: lights added
    // this frame's lights from a way (LIGHTNING), as refdef_t.q3_lightning has them
    int                 num_lightning;
    vec4_t              lightning[MAX_Q3_LIGHTNING * 2];
    // ... and its ball dlights laid as GL1 lays them (FLASH LIGHT, GL1), for the models' light:
    // [0] place, radius; [1] colour, intensity (x etl_dlights_gl1)
    int                 num_gl1;
    vec4_t              gl1[32][2];
    bool                rain;           // ET's client game draws rain (THE WEATHER, pt_wet)
    int                 remap_serial;   // ete_scene_t.remap_serial last taken
    int                 num_remaps;     // ET's shader remaps in force
    int                 decal_serial;   // the scene whose decals were taken
    int                 decal_next, num_decals_kept;
    int                 num_scene_decals;   // etl_scene_decals in use (etl_decals_scene)

    // keys passed down and not yet let go (released when input goes elsewhere)
    byte                held[256];
    bool                any_held;

    // etl_show
    unsigned            show_time;
    unsigned            clip_shown;     // (clip35) etl_show: the cut marks' line, once a second
    unsigned            order_shown;    // cls.realtime: GL1 ORDER's last line
    int                 drawn, skipped_type[ETE_MODEL_MDX + 1], skipped_kind[ETE_ENT_PORTAL + 1];
    int                 skipped_shader, skipped_load, skipped_other, frames;
} etl;

// this frame's bodies' bones as entity_t.joints wants them: 3x4 row-major
static float etl_joints[ETL_MAX_JOINTS][12];
// this frame's sprites and polys (refdef_t quads)
static r_quad_t etl_quads[ETL_MAX_QUADS];
static short etl_quad_fx[ETL_MAX_QUADS];     // etl_fxlog: each quad's etl.fx
static byte etl_quad_rgba[ETL_MAX_QUADS][4];   // (etl_fx_stages) the colour each quad was made with
static float etl_quad_fade[ETL_MAX_QUADS];     // (etl_fx_stages) ... and its alpha's fade (a decal's)
static qhandle_t etl_flare_pic;       // gfx/misc/flare5.tga, the coronas' picture (CORONAS); -1 not found

/* the coronas' picture, registered once a map. Also called first thing by
   etl_2d_preload_new: ET's flareShader names the same file, and the renderer
   finds an image again by name and type alone, so the 2D picture registered
   first would leave the coronas without IF_BILERP (nearest: in blocks) */
static void etl_flare_register(void)
{
    if (etl_flare_pic)
        return;
    char found[MAX_QPATH], path[MAX_QPATH + 1];
    etl_flare_pic = -1;
    if (Q3Shader_ResolveImage("gfx/misc/flare5.tga", found, sizeof(found))) {
        Q_concat(path, sizeof(path), "/", found);
        // smoothed, as GL1 samples it: a 2D picture is read nearest by
        // default (pt_bilerp_pics 0), and a halo blown up to hundreds of
        // pixels came out in blocks
        etl_flare_pic = R_RegisterImage(path, IT_PIC, IF_SRGB | IF_BILERP, NULL);
        if (!etl_flare_pic)
            etl_flare_pic = -1;
    }
}
static void etl_coronas_reset(void);
static int etl_num_axes_seen;          // etl_show: models met with their own axes (etl_axes_note)

// its marks (projected decals), kept as long as ET keeps them
typedef struct {
    int         fx;             // etl.fx
    float       corner[4][3];   // r_quad_t's order
    byte        rgba[4];
    unsigned    fade_start, end;    // cls.realtime; end 0: this frame only
    int         bmodel;         // (etl_decals_movers) the inline model "*n" it lies on, 0: the world
    float       local[4][3];    // (etl_decals_movers) its corners in that model's own space
    int         nfrag;          // (etl_decals_clip) >= 0: cut to that many pieces (etl_frag_pool from frag_first), drawn as
                                // them while etl_decals_clip is on (0: nothing); -1: not cut. The square is kept too (live)
    unsigned    frag_first;
} etl_decal_t;
static etl_decal_t etl_decals[ETL_MAX_DECALS];
// (etl_decals_clip) a mark's pieces on the surfaces GL1 projects it on: quads of their own (s, t), its fade along
// the projection taken into alpha; kept in a ring of ETL_FRAG_POOL (a mark whose pieces were written over by newer
// ones is drawn as its square again), at most ETL_DECAL_FRAGS a mark (a 128-unit scorch over a curve)
#define ETL_DECAL_FRAGS     256
#define ETL_FRAG_POOL       16384
typedef struct {
    float       corner[4][3];   // r_quad_t's order (a fan's quad: 0, i, i+1, i+2)
    float       st[4][2];
    float       alpha;          // GL1's fade over the projection's back half, this piece's mean
    float       pd;             // (clip35) GL1's colour factor: the projection's cosine with the face (1: a scorch)
    float       normal[3];      // (clip35) its face's normal (in the brush model's space on one): seen from behind it is not drawn
    int         bmodel;         // 0: on the world; n: on brush model *n, the corners in its own space
} etl_decal_frag_t;
static etl_decal_frag_t etl_frag_pool[ETL_FRAG_POOL];
static unsigned etl_frag_head;                              // pieces ever written (the next goes at % ETL_FRAG_POOL)
static etl_decal_frag_t etl_clip_frags[ETL_DECAL_FRAGS];   // the mark being placed
static etl_decal_t etl_scene_decals[ETL_MAX_SCENE_DECALS];
static int etl_num_joints;

static ete_import_t etl_import;
static char etl_base_path[MAX_OSPATH], etl_home_path[MAX_OSPATH];

bool CL_ETL_Active(void)
{
    return etl.active && etl.state == ETL_RUNNING;
}

/*
===============================================================================

OUR OWN LOCAL SERVER (etl_local_server; perf43 plan A, fixes/srv45 + srv47, 2026-12-24)

A local bot game (etl_game 1 with etl_bots / etl_devmap, no etl_connect) runs
ET's server - its game code and Omni-Bot - on our main thread: ETE_Frame's
Com_Frame runs SV_Frame every 50 ms in series with our frame (perf43: 8.6-8.9
ms a tick at 24 bots, a longer frame 20 times a second). etl_local_server 1
starts that server as a process of its own instead: ET: Legacy's dedicated
server (etlded, built from the same 2.86.2 source as etlengine and installed
beside it in <basedir>/<etl_engine_dir>), on 127.0.0.1 at a port nobody holds,
with the same map, mod, bots, cheats (devmap), player slots and server
settings (the seta lines of ET's etconfig.cfg in etlhome, which the engine in
our process reads at its start), with a home of its own (etlhome_srv: its
session and XP files) and a random join and rcon password. ET's client in our
process joins it over 127.0.0.1, its own socket bound to 127.0.0.1.

STILL A LOCAL GAME FOR FAIR PLAY: CL_ETL_Online() stays false while
  - the server is the process we started (its pid; the binary in the
    install), running, and the only owner of UDP 127.0.0.1:<port> (/proc);
  - ET's client opened its socket on 127.0.0.1 only and joined nothing but
    127.0.0.1:<port> (its "Opening IP socket" / "resolved to" lines).
Anything else - a connect elsewhere, net_ip changed, the port shared with
another process, the server gone and not started again - is online from then
on (etl_net_open, fail closed, as before). Only loopback reaches either socket
and the server lets no one in without the password: no other human can be in
this game.

Ours going to another map stops the server and starts it on that map (as
"devmap" restarts ET's server in our process), and ET's client joins it
again; ET's game going to its next map by itself is followed as before
(etl_follow_world). Server items of etl_script and "etl" commands (map,
devmap, map_restart, timelimit, g_*, sv_*, bot, kick, ...) go to it by rcon,
each ';'-separated part on its own. Ours disconnecting or quitting stops it
(SIGTERM, SIGKILL after 3 s); should our process die, the kernel sends it
SIGTERM (PR_SET_PDEATHSIG). If it stops by itself it is started again on its
map (3 times at most) and joined; if it cannot be, the game is online from
then on (fail closed; ET's client has no server). If it cannot be started or
verified at a game's start, the game is played in our process as before.

ITS EDGES (fixes/srv47):
  - A network client can be timed out, one in our process cannot: a long
    stall of ours (a vid_restart with a cold shader cache, a slow load) past
    ET's sv_timeout (60 s) dropped ET's client to its menu with our game
    stuck. The server gets sv_timeout ETL_OWN_TIMEOUT on its command line,
    and should ET's client still fall out (no view of its game for
    ETL_OWN_REJOIN_MS of our frames while the server runs) it joins again
    (at most ETL_OWN_REJOINS times a map, 30 s apart).
  - Two games on one install: each server's settings and passwords go to a
    file of its own (etlhome_srv/<mod>/etl_own_<our pid>_<port>.cfg, 0600,
    "+exec" on its command line, removed when it stops; a dead game's left
    file is removed at the next start), and its log (2) to
    etlhome_srv/server_<port>.log. etconfig_server.cfg is not written.
  - The player's sv_protect (rcon limited to 10 then 1 a second, the rest
    dropped) is not copied: our rcon items must all arrive.

0 (default): ET's server in our process, as before. 1: its own process.
2: as 1, and its console kept in etlhome_srv/server_<port>.log (it names the
players' GUIDs: for tests). Read when ET's engine starts. Linux only so far
(Windows: CreateProcess + a kill-on-close job object, GetExtendedUdpTable
for the port's owner - not written; there 1 warns and plays in our process;
ETL_OWN_SERVER_OFF builds that path on Linux too, to test it).

===============================================================================
*/
#if defined(__linux__) && !defined(ETL_OWN_SERVER_OFF)
#define ETL_OWN_SERVER  1
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#else
#define ETL_OWN_SERVER  0
#endif

#define ETL_OWN_NAME        "etlded"
#define ETL_OWN_HOME        "etlhome_srv"
#define ETL_OWN_RESTARTS    3
#define ETL_OWN_TIMEOUT     "3600"  // s: its sv_timeout (ET's 60 s dropped ours in a long stall)
#define ETL_OWN_REJOIN_MS   15000   // ET's client with no view of its game this long (our frames' time) AT ITS MENU: joined again
#define ETL_OWN_REJOIN_ANY_MS 120000 // ... this long in any state (a connect that never ends): joined again
#define ETL_OWN_REJOINS     5       // at most, a map
#define ETL_OWN_CA_DISCONNECTED 1   // ET's connstate_t (q_shared.h): at its menu, talking to no server
#define ETL_OWN_INFO_HEAD   "--------- Client Information ---------"     // ET's clientinfo (cl_main.c CL_Clientinfo_f)
#define ETL_OWN_INFO_TAIL   "--------------------------------------"

static struct {
    bool        wanted;         // this engine plays local games on a server of ours (decided at its start)
    bool        up;             // one runs, verified
#if ETL_OWN_SERVER
    pid_t       pid;
#endif
    int         port;           // its UDP port on 127.0.0.1
    char        addr[32];       // "127.0.0.1:<port>"
    char        map[MAX_QPATH];
    char        password[40];   // its g_password (the token ET's client joins with)
    char        rcon[40];
    char        cfg[MAX_OSPATH];    // its settings file (passwords): removed when it stops
    unsigned    check_ms;
    int         restarts;
    // ET's client fallen out (ITS EDGES)
    unsigned    frame_ms, noview_ms, rejoin_ms;
    int         rejoins;
    // ET's client asked where it is (clientinfo; fixes/srv49 F4, F5): the answer off the console
    bool        info_wait, info_in;     // asked; its lines coming
    unsigned    info_ms;                // when asked
    int         info_lines;
    int         client_state;           // its "state: N" (-1: not known)
    bool        client_local;           // its "Server: localhost" (a server of its own in our process)
    bool        check_local;            // ET printed a server start: ask
    bool        check_asked;
} etl_own;

static bool etl_net_open;
static bool etl_own_start(const char *map);
static void etl_own_stop(const char *why);

#if ETL_OWN_SERVER
// 32 hex digits from the kernel's random source
static void etl_own_token(char *out, size_t size)
{
    unsigned char b[16];
    ssize_t n = -1;
    int f = open("/dev/urandom", O_RDONLY | O_CLOEXEC);

    if (f >= 0) {
        n = read(f, b, sizeof(b));
        close(f);
    }
    if (n != (ssize_t)sizeof(b)) {
        unsigned x = Sys_Milliseconds() ^ ((unsigned)getpid() * 2654435761u);
        for (int i = 0; i < 16; i++) {
            x = x * 1103515245u + 12345u;
            b[i] = x >> 16;
        }
    }
    out[0] = 0;
    for (int i = 0; i < 16 && (size_t)(i * 2 + 2) < size; i++)
        Q_snprintf(out + i * 2, size - i * 2, "%02x", b[i]);
}

// a UDP port on 127.0.0.1 that nobody holds now (the kernel's pick), 0 if none
static int etl_own_free_port(void)
{
    struct sockaddr_in a;
    socklen_t len = sizeof(a);
    int port = 0, s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);

    if (s < 0)
        return 0;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (!bind(s, (struct sockaddr *)&a, sizeof(a)) && !getsockname(s, (struct sockaddr *)&a, &len))
        port = ntohs(a.sin_port);
    close(s);
    return port;
}

/* Who holds UDP <port>: 1 = the process <pid> alone, one of its sockets on
   127.0.0.1; 0 = nobody yet; -1 = another process holds a socket on it (any
   address, IPv4 or IPv6), <pid> holds any OTHER socket, or <pid> is gone.
   The port's sockets are read first, then the process's own: a socket it
   opens in between is seen at the next look, never taken for another's.
   ITS ONLY SOCKET (srv45 REVIEW A5, fixes/srv47): ET's dedicated server on
   127.0.0.1 with IPv4 only holds one socket, the game's port (srv47 s2: one
   socket among its 31 descriptors); a program in etlded's place that also
   reaches out (a forwarder to a real server) needs a second one - and then
   the game is online (fail closed). */
static int etl_own_port_owner(pid_t pid, int port)
{
    unsigned long on_port[16];
    bool loopback[16];
    int nport = 0, result;
    char dir[64], path[96], link[64], line[512];
    DIR *d;
    struct dirent *e;

    for (int v6 = 0; v6 < 2; v6++) {
        FILE *f = fopen(v6 ? "/proc/net/udp6" : "/proc/net/udp", "r");
        if (!f) {
            if (!v6)
                return -1;
            continue;
        }
        if (!fgets(line, sizeof(line), f))
            line[0] = 0;    // the header
        while (fgets(line, sizeof(line), f)) {
            char local[64], remote[64];
            unsigned st;
            unsigned long ino;
            int sl;
            //  sl  local_address rem_address   st tx_queue:rx_queue tr:tm->when retrnsmt   uid  timeout inode
            if (sscanf(line, " %d: %63s %63s %x %*s %*s %*s %*s %*s %lu", &sl, local, remote, &st, &ino) != 5)
                continue;
            const char *colon = strrchr(local, ':');
            if (!colon || (int)strtoul(colon + 1, NULL, 16) != port)
                continue;
            if (nport == (int)q_countof(on_port)) {
                fclose(f);
                return -1;
            }
            loopback[nport] = !v6 && !strncmp(local, "0100007F:", 9);
            on_port[nport++] = ino;
        }
        fclose(f);
    }
    if (!nport)
        return 0;

    bool mine[16] = { false };
    int others = 0;     // its sockets not on the port
    Q_snprintf(dir, sizeof(dir), "/proc/%d/fd", (int)pid);
    if (!(d = opendir(dir)))
        return -1;
    while ((e = readdir(d))) {
        Q_snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        ssize_t n = readlink(path, link, sizeof(link) - 1);
        unsigned long ino;
        if (n > 0) {
            link[n] = 0;
            if (sscanf(link, "socket:[%lu]", &ino) == 1) {
                bool on = false;
                for (int i = 0; i < nport; i++)
                    if (on_port[i] == ino)
                        on = mine[i] = true;
                others += !on;
            }
        }
    }
    closedir(d);
    if (others)
        return -1;
    result = 0;
    for (int i = 0; i < nport; i++) {
        if (!mine[i])
            return -1;
        if (loopback[i])
            result = 1;
    }
    return result;
}

static bool etl_own_alive(void)
{
    if (etl_own.pid <= 0)
        return false;
    int status;
    pid_t r = waitpid(etl_own.pid, &status, WNOHANG);
    if (r == 0)
        return true;
    if (r == etl_own.pid) {
        if (WIFSIGNALED(status))
            Com_WPrintf("ET: our server (pid %d) stopped by signal %d\n", (int)etl_own.pid, WTERMSIG(status));
        else
            Com_WPrintf("ET: our server (pid %d) quit (exit %d)\n", (int)etl_own.pid, WEXITSTATUS(status));
    }
    etl_own.pid = 0;
    etl_own.up = false;
    return false;
}

/* The settings files of games that are gone (killed: no stop of ours ran)
   in <dir>: etl_own_<pid>_<port>.cfg whose pid is not running */
static void etl_own_clean_cfgs(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    char path[MAX_OSPATH];

    while (d && (e = readdir(d))) {
        int pid, port;
        if (sscanf(e->d_name, "etl_own_%d_%d.cfg", &pid, &port) != 2 || pid <= 0 || pid == (int)getpid())
            continue;
        if (kill(pid, 0) == 0 || errno != ESRCH)
            continue;   // (running, or another user's: not ours to judge)
        Q_snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        remove(path);
    }
    if (d)
        closedir(d);
}

/* Its settings: the seta lines of the config ET's engine in our process reads
   (etlhome/<mod>/etconfig.cfg; the server settings of a game played in our
   process come from it), minus what its command line sets and what is the
   client's alone, and its passwords - in a file of this game's own (two games
   on one install, ITS EDGES), exec'd from its command line after its own
   etconfig_server.cfg. Its name (in <mod>/) is put in <name>. */
static bool etl_own_config(const char *home_srv, int port, char *name, size_t name_size)
{
    // (its passwords here, not on its command line: /proc/<pid>/cmdline is any local user's to read)
    static const char *const skip[] = {
        "net_", "fs_", "omnibot_", "cl_", "cg_", "r_", "s_", "ui_", "in_", "m_", "vid_", "con_", "rconpassword",
        "g_password", "password", "sv_maxclients", "sv_pure", "sv_allowdownload", "sv_privatepassword", "dedicated",
        "logfile", "ttycon", "com_motd", "com_pidfile", "sv_master",
        "sv_protect",       // rcon limits (10, then 1 a second, the rest dropped): our items must all arrive
        "sv_timeout", "sv_zombietime"   // ITS EDGES: ours on the command line
    };
    char src[MAX_OSPATH], dir[MAX_OSPATH], line[MAX_STRING_CHARS];

    Q_snprintf(dir, sizeof(dir), "%s/%s", home_srv, etl_fs_game->string);
    mkdir(home_srv, 0700);
    mkdir(dir, 0700);
    etl_own_clean_cfgs(dir);
    Q_snprintf(name, name_size, "etl_own_%d_%d.cfg", (int)getpid(), port);
    Q_snprintf(src, sizeof(src), "%s/%s/etconfig.cfg", etl_home_path, etl_fs_game->string);
    Q_snprintf(etl_own.cfg, sizeof(etl_own.cfg), "%s/%s", dir, name);
    FILE *in = fopen(src, "rb"), *out = NULL;
    const int fd = open(etl_own.cfg, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd >= 0)
        fchmod(fd, 0600);
    if (fd >= 0 && !(out = fdopen(fd, "wb")))
        close(fd);
    if (!out) {
        Com_WPrintf("ET: cannot write %s\n", etl_own.cfg);
        etl_own.cfg[0] = 0;
        if (in)
            fclose(in);
        return false;
    }
    fprintf(out, "// written by q2rtx (client/etl.c, etl_local_server) from %s for one game; removed when it stops\n", src);
    while (in && fgets(line, sizeof(line), in)) {
        if (Q_strncasecmp(line, "seta ", 5))
            continue;
        const char *cvar = line + 5;
        bool keep = true;
        for (size_t i = 0; i < q_countof(skip) && keep; i++)
            keep = Q_strncasecmp(cvar, skip[i], strlen(skip[i])) != 0;
        if (!Q_strncasecmp(cvar, "com_", 4))
            keep = !Q_strncasecmp(cvar, "com_hunkMegs ", 13) || !Q_strncasecmp(cvar, "com_zoneMegs ", 13);
        if (keep && strchr(line, ';') == NULL)
            fputs(line, out);
    }
    // last: nothing above can change them
    fprintf(out, "set g_password \"%s\"\nset rconPassword \"%s\"\n", etl_own.password, etl_own.rcon);
    if (in)
        fclose(in);
    return fclose(out) == 0;
}

/* One server on <map>: started, and verified as ours on 127.0.0.1:<port>
   (the port a free one; ET takes the next one up when it is taken, then it is
   not ours and another is tried). Runs on the main thread only (etl_start,
   CL_ETL_MapLoaded, CL_ETL_Frame): PR_SET_PDEATHSIG fires when the THREAD
   that started the child exits, and the main thread lives as long as we do. */
static bool etl_own_spawn(const char *map)
{
    char exe[MAX_OSPATH], home_srv[MAX_OSPATH], omni[MAX_OSPATH], logpath[MAX_OSPATH], real_exe[MAX_OSPATH];
    char port[16], maxclients[16], cfg[64];

    Q_snprintf(exe, sizeof(exe), "%s/%s/" ETL_OWN_NAME, sys_basedir->string, etl_engine_dir->string);
    Q_snprintf(home_srv, sizeof(home_srv), "%s/%s/" ETL_OWN_HOME, sys_basedir->string, etl_engine_dir->string);
    Q_snprintf(omni, sizeof(omni), "%s/omni-bot", etl_home_path);
    if (access(exe, X_OK) || !realpath(exe, real_exe)) {
        Com_WPrintf("ET: no %s: the game's server runs in ours\n", exe);
        return false;
    }
    // (the child closes every descriptor of ours above 2: up to this, if close_range is not there)
    long max_fd = sysconf(_SC_OPEN_MAX);
    if (max_fd < 256 || max_fd > 65536)
        max_fd = 65536;

    for (int attempt = 0; attempt < 3; attempt++) {
        const int p = etl_own_free_port();
        if (!p)
            break;
        Q_snprintf(port, sizeof(port), "%d", p);
        Q_snprintf(maxclients, sizeof(maxclients), "%d", max(20, min(etl_bots->integer + 4, 64)));
        Q_snprintf(logpath, sizeof(logpath), "%s/server_%d.log", home_srv, p);
        etl_own_token(etl_own.password, sizeof(etl_own.password));
        etl_own_token(etl_own.rcon, sizeof(etl_own.rcon));
        if (!etl_own_config(home_srv, p, cfg, sizeof(cfg)))
            return false;
        const bool bots = etl_bots->integer > 0;
        const char *argv[72];
        int argc = 0;
#define ARG3(a, b, c)   (argv[argc++] = (a), argv[argc++] = (b), argv[argc++] = (c))
        argv[argc++] = real_exe;
        ARG3("+set", "dedicated", "1");     // LAN: no master server heartbeat (sv_main.c: only dedicated 2)
        ARG3("+set", "ttycon", "0");
        ARG3("+set", "com_ansiColor", "0");
        ARG3("+set", "net_enabled", "1");   // IPv4 only
        ARG3("+set", "net_ip", "127.0.0.1");
        ARG3("+set", "net_port", port);
        ARG3("+set", "fs_basepath", etl_base_path);
        ARG3("+set", "fs_homepath", home_srv);
        ARG3("+set", "fs_game", etl_fs_game->string);
        ARG3("+set", "sv_maxclients", maxclients);
        ARG3("+set", "sv_pure", "0");       // as our process's own server: ET's client reads its paks unchecked
        ARG3("+set", "sv_allowDownload", "0");
        ARG3("+set", "sv_timeout", ETL_OWN_TIMEOUT);    // ITS EDGES
        ARG3("+set", "logfile", "0");
        ARG3("+set", "omnibot_enable", bots ? "1" : "0");
        if (bots)
            ARG3("+set", "omnibot_path", omni);
#undef ARG3
        argv[argc++] = "+exec";
        argv[argc++] = cfg;
        argv[argc++] = etl_devmap->integer ? "+devmap" : "+map";
        argv[argc++] = map;
        argv[argc] = NULL;

        const int log = etl_local_server->integer >= 2;
        if (!log)
            remove(logpath);    // (an old test's log names GUIDs)
        const pid_t parent = getpid();
        pid_t pid = vfork();
        if (pid == 0) {
            // (a vfork child: system calls only, then exec)
            sigset_t all;
            prctl(PR_SET_PDEATHSIG, SIGTERM);
            if (getppid() != parent)
                _exit(127);
            sigemptyset(&all);
            sigprocmask(SIG_SETMASK, &all, NULL);
            signal(SIGPIPE, SIG_DFL);
            signal(SIGTTIN, SIG_DFL);
            signal(SIGTTOU, SIG_DFL);
            int fin = open("/dev/null", O_RDONLY);
            int fout = log ? open(logpath, O_WRONLY | O_CREAT | O_TRUNC, 0600) : open("/dev/null", O_WRONLY);
            if (fin >= 0)
                dup2(fin, 0);
            if (fout >= 0) {
                dup2(fout, 1);
                dup2(fout, 2);
            }
            // our sockets, the GPU's device files, the caches: all of them (Linux 5.9+), else one by one
#ifdef SYS_close_range
            if (syscall(SYS_close_range, 3u, ~0u, 0u) != 0)
#endif
                for (long fd = 3; fd < max_fd; fd++)
                    close((int)fd);
            if (chdir(home_srv))
                _exit(126);
            execv(real_exe, (char *const *)argv);
            _exit(127);
        }
        if (pid < 0) {
            Com_WPrintf("ET: cannot start %s: %s\n", exe, strerror(errno));
            remove(etl_own.cfg);
            etl_own.cfg[0] = 0;
            return false;
        }
        etl_own.pid = pid;
        etl_own.port = p;
        Q_snprintf(etl_own.addr, sizeof(etl_own.addr), "127.0.0.1:%d", p);

        // bound by it within 20 s (its NET_Init comes before the map's load)
        const unsigned t0 = Sys_Milliseconds();
        int owner = 0;
        // (vfork: by now it runs the binary - its /proc/<pid>/exe says which)
        char link[MAX_OSPATH], path[64];
        Q_snprintf(path, sizeof(path), "/proc/%d/exe", (int)pid);
        ssize_t n = readlink(path, link, sizeof(link) - 1);
        if (n > 0)
            link[n] = 0;
        if (n <= 0 || strcmp(link, real_exe)) {
            Com_WPrintf("ET: pid %d is not %s\n", (int)pid, real_exe);
            owner = -1;
        }
        while (!owner && Sys_Milliseconds() - t0 < 20000) {
            if (!etl_own_alive())
                break;
            if ((owner = etl_own_port_owner(pid, p)) != 0)
                break;
            Sys_Sleep(10);
        }
        if (owner == 1) {
            etl_own.up = true;
            etl_own.check_ms = Sys_Milliseconds();
            etl_own.rejoins = 0;
            etl_own.rejoin_ms = etl_own.noview_ms = 0;
            Q_strlcpy(etl_own.map, map, sizeof(etl_own.map));
            Com_Printf("ET: our own server: pid %d bound %s after %u ms (%s %s, %d bots%s%s)\n", (int)pid, etl_own.addr,
                       Sys_Milliseconds() - t0, etl_devmap->integer ? "devmap" : "map", map, bots ? etl_bots->integer : 0,
                       log ? ", log " : "", log ? logpath : "");
            return true;
        }
        Com_WPrintf("ET: our server did not hold %s (%s); %s\n", etl_own.addr,
                    etl_own.pid ? (owner < 0 ? "another process has it, or it holds another socket" : "not bound in 20 s") : "it quit",
                    attempt < 2 ? "another port" : "giving up");
        etl_own_stop(NULL);
    }
    return false;
}
#else
static int etl_own_free_port(void)
{
    return 0;
}
#endif  // ETL_OWN_SERVER

static bool etl_own_start(const char *map)
{
#if ETL_OWN_SERVER
    if (etl_own_spawn(map))
        return true;
#else
    (void)map;
    Com_WPrintf("ET: etl_local_server is not written for this system yet: the game's server runs in ours\n");
#endif
    return false;
}

// stopped: SIGTERM (ET's server says goodbye to its clients and quits), SIGKILL after 3 s
static void etl_own_stop(const char *why)
{
#if ETL_OWN_SERVER
    if (etl_own.pid > 0) {
        const pid_t pid = etl_own.pid;
        const unsigned t0 = Sys_Milliseconds();
        kill(pid, SIGTERM);
        while (Sys_Milliseconds() - t0 < 3000 && waitpid(pid, NULL, WNOHANG) == 0)
            Sys_Sleep(5);
        if (waitpid(pid, NULL, WNOHANG) == 0) {
            kill(pid, SIGKILL);
            waitpid(pid, NULL, 0);
        }
        if (why)
            Com_Printf("ET: our server (pid %d) stopped after %u ms (%s)\n", (int)pid, Sys_Milliseconds() - t0, why);
    }
    etl_own.pid = 0;
    if (etl_own.cfg[0]) {
        remove(etl_own.cfg);    // (its passwords)
        etl_own.cfg[0] = 0;
    }
#else
    (void)why;
#endif
    etl_own.up = false;
}

/* ET's client to our server: the address it may join, its password and the
   rcon it uses (also when not joined: rconAddress), then the join */
static void etl_own_join(void)
{
    char cmd[MAX_STRING_CHARS];

    Q_snprintf(cmd, sizeof(cmd), "set password %s; set rconPassword %s; set rconAddress %s; connect %s",
               etl_own.password, etl_own.rcon, etl_own.addr, etl_own.addr);
    etl.api->command(cmd);
    etl_own.noview_ms = 0;
    etl_own.info_ms = 0;
    etl_own.client_state = -1;
}

/* A command for ET's game server: in our process ET's console has it; on our
   own server it goes by rcon. ET's client and server share one console in our
   process, so etl_script and "etl" mix the two: the server's are known by
   name (its settings and commands a local game is driven with). */
static bool etl_own_server_command(const char *cmd)
{
    static const char *const words[] = {
        "map", "devmap", "spmap", "spdevmap", "map_restart", "nextmap", "timelimit", "bot", "kick", "clientkick",
        "kickall", "kickbots", "addbot", "fraglimit", "dumpuser", "status", "serverinfo", "systeminfo", "ref", "killserver"
    };
    // "set g_x 1", "seta sv_x 2", ...: the cvar decides (fixes/srv49 F5; srv47 REVIEW claim 4)
    static const char *const sets[] = { "set", "seta", "sets", "setu", "reset", "toggle" };
    char word[64];

    for (int pass = 0; pass < 2; pass++) {
        size_t n = 0;
        while (*cmd == ' ' || *cmd == '\t')
            cmd++;
        while (cmd[n] && cmd[n] != ' ' && cmd[n] != '\t' && cmd[n] != ';' && n < sizeof(word) - 1) {
            word[n] = cmd[n];
            n++;
        }
        word[n] = 0;
        cmd += n;
        if (!Q_strncasecmp(word, "g_", 2) || !Q_strncasecmp(word, "sv_", 3) || !Q_strncasecmp(word, "match_", 6) ||
            !Q_strncasecmp(word, "team_", 5) || !Q_strncasecmp(word, "omnibot", 7))
            return true;
        if (pass)
            return false;   // set <a client's cvar>
        for (size_t i = 0; i < q_countof(words); i++)
            if (!Q_stricmp(word, words[i]))
                return true;
        bool set = false;
        for (size_t i = 0; i < q_countof(sets); i++)
            set |= !Q_stricmp(word, sets[i]);
        if (!set)
            return false;
    }
    return false;
}

/* One command line for ET's game, ';' as its console splits it (not inside
   quotes): each part to the server or the client on its own - "cg_x 1; map
   oasis" in one piece went whole to ET's client, whose "map" started a server
   in OUR process beside our own (srv45 REVIEW M3) */
static void etl_command_to_game(const char *cmd)
{
    if (!etl_own.up) {
        etl.api->command(cmd);
        return;
    }
    char part[MAX_STRING_CHARS], buf[MAX_STRING_CHARS + 8];
    bool quoted = false;
    size_t n = 0;

    for (const char *s = cmd;; s++) {
        if (*s == '"')
            quoted = !quoted;
        if (*s && (quoted || *s != ';')) {
            if (n < sizeof(part) - 1)
                part[n++] = *s;
            continue;
        }
        part[n] = 0;
        const char *p = part;
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p) {
            if (etl_own_server_command(p)) {
                Q_snprintf(buf, sizeof(buf), "rcon %s", p);
                etl.api->command(buf);
            } else {
                etl.api->command(p);
            }
        }
        n = 0;
        if (!*s)
            break;
    }
}

/* Each second: still ours? It quit: started again on the map (and joined);
   it cannot be: online from now on (ET's client has no server of ours - fail
   closed, srv45 REVIEW A2); the port not its alone any more: online. */
static void etl_own_frame(void)
{
#if ETL_OWN_SERVER
    if (!etl_own.wanted || !etl_own.port || Sys_Milliseconds() - etl_own.check_ms < 1000)
        return;
    etl_own.check_ms = Sys_Milliseconds();
    if (!etl_own.pid) {
        if (!etl_own.up)
            return;
    } else if (etl_own_alive()) {
        if (etl_own_port_owner(etl_own.pid, etl_own.port) != 1 && !etl_net_open) {
            etl_net_open = true;
            Com_Printf("ET: %s is not our server's alone any more (or it holds another socket): playing online from now on (fair play)\n",
                       etl_own.addr);
        }
        return;
    }
    // it is gone
    etl_own_stop(NULL);
    if (etl.state == ETL_RUNNING && etl_own.restarts < ETL_OWN_RESTARTS && etl_own.map[0]) {
        etl_own.restarts++;
        if (etl_own_start(etl_own.map)) {
            Com_Printf("ET: our server started again (%d of %d)\n", etl_own.restarts, ETL_OWN_RESTARTS);
            etl_own_join();
            return;
        }
    }
    etl_own.port = 0;   // (no more checks)
    if (etl.state == ETL_RUNNING && !etl_net_open) {
        etl_net_open = true;
        Com_WPrintf("ET: our server is gone and was not started again (%d restarts): playing online from now on (fair play)\n",
                    etl_own.restarts);
    }
    if (etl.state == ETL_RUNNING) {
        // (srv47 REVIEW F6: not left on a frozen game - ET's client to its menu, and said so)
        etl.api->command("disconnect\n");
        /* (srv49 REVIEW G2) the online lock taken just above is the session's
           (cmd.c fair_locked): a new map does not lift it, so it is said here */
        Com_WPrintf("ET: the game's server is gone: start the map again (map et/%s) to play on; the picture "
                    "lock (fair play, as online) stays on until the game is restarted\n", etl_own.map);
    }
#endif
}

/* ET'S CLIENT ASKED WHERE IT IS (fixes/srv49): "clientinfo" prints its
   connection state ("state: N", connstate_t) and its server ("Server:
   localhost" = a server in our process), then its userinfo - which holds
   the join password - between two lines of dashes. The answer is taken out
   of ET's console text (etl_print): none of it is shown or logged. At most
   64 lines, 3 s: a lost tail cannot swallow ET's console for good. */
static void etl_own_ask_client(void)
{
    etl_own.info_wait = true;
    etl_own.info_in = false;
    etl_own.info_lines = 0;
    etl_own.info_ms = Sys_Milliseconds();
    etl_own.client_state = -1;
    etl_own.client_local = false;
    etl.api->command("clientinfo\n");
}

static bool etl_own_info_print(const char *buf)
{
    if (!etl_own.info_wait)
        return false;
    if (!etl_own.info_in) {
        if (strstr(buf, ETL_OWN_INFO_HEAD)) {
            etl_own.info_in = true;
            return true;
        }
        if (Sys_Milliseconds() - etl_own.info_ms > 3000)
            etl_own.info_wait = false;  // (no answer: state unknown)
        return false;
    }
    const char *v;
    if (etl_own.client_state < 0 && (v = strstr(buf, "state: ")))
        etl_own.client_state = atoi(v + 7);
    if (etl_own.info_lines == 1 && (v = strstr(buf, "Server: ")))     // (the line after state)
        etl_own.client_local = !Q_strncasecmp(v + 8, "localhost", 9) && (!v[17] || v[17] == '\n' || v[17] == '\r');
    if (strstr(buf, ETL_OWN_INFO_TAIL) || ++etl_own.info_lines > 64 || Sys_Milliseconds() - etl_own.info_ms > 3000)
        etl_own.info_wait = etl_own.info_in = false;
    return true;
}

/* ET's client fallen out of our server while it runs (ITS EDGES): no view of
   its game for ETL_OWN_REJOIN_MS of our frames - each frame counts at most
   0.25 s, so our own loads and stalls do not - and AT ITS MENU (its state
   CA_DISCONNECTED: a kick, a timeout; srv47 REVIEW F4: a load of ET's own
   longer than that, cold disk or a big map, is waited out), and it joins
   again; in any state after ETL_OWN_REJOIN_ANY_MS (a connect that never
   ends). And ET's client on a server in our process (a "map" that reached
   it inside an exec'd file or a vstr, F5): that server is stopped and ours
   joined again. Each frame ET's game runs, after its frame. */
static void etl_own_watch_join(void)
{
    const unsigned now = Sys_Milliseconds(), dt = now - etl_own.frame_ms;

    etl_own.frame_ms = now;
    if (etl_own.info_wait && now - etl_own.info_ms > 3000)
        etl_own.info_wait = etl_own.info_in = false;     // (no answer, or no line after it: state unknown)
    if (etl_own.check_local && !etl_own.info_wait) {
        // (ET printed a server start: one in our process, or an rcon answer of ours) - asked, then answered;
        // also while ours follows ET's game to that map (etl_follow_world): the server in our process goes either way
        if (!etl_own.check_asked) {
            etl_own_ask_client();
            etl_own.check_asked = true;
        } else {
            etl_own.check_local = etl_own.check_asked = false;
            if (etl_own.client_state >= 0 && etl_own.client_local) {
                const bool join = etl_own.up && !etl.following[0];
                Com_WPrintf("ET: a map command reached ET's client (an exec'd file or a vstr?) and started a server "
                            "in our process: stopped%s\n", join ? ", ours joined again" : "");
                etl.api->command("killserver\n");
                if (join)
                    etl_own_join();
                return;
            }
        }
    }
    if (!etl_own.up || etl.following[0]) {
        etl_own.noview_ms = 0;
        return;
    }
    const ete_scene_t *scene = etl.api->scene();
    if (scene && scene->num_views > 0) {
        etl_own.noview_ms = 0;
        return;
    }
    etl_own.noview_ms += min(dt, 250u);
    if (etl_own.noview_ms < ETL_OWN_REJOIN_MS || etl_own.rejoins >= ETL_OWN_REJOINS ||
        (etl_own.rejoin_ms && now - etl_own.rejoin_ms < 30000))
        return;
    if (etl_own.noview_ms < ETL_OWN_REJOIN_ANY_MS) {
        if (etl_own.info_wait || etl_own.check_local)
            return;
        // its state, asked every 2 s while it shows no view; joined again only at its menu
        if (!etl_own.info_ms || now - etl_own.info_ms >= 2000 || etl_own.client_state < 0) {
            if (!etl_own.info_ms || now - etl_own.info_ms >= 2000)
                etl_own_ask_client();
            return;
        }
        if (etl_own.client_state != ETL_OWN_CA_DISCONNECTED)
            return;
    }
    etl_own.rejoins++;
    etl_own.rejoin_ms = now;
    Com_WPrintf("ET: its game shows no view for %.1f s while our server runs (%s): joining it again (%d of %d)\n",
                etl_own.noview_ms / 1000.0f, etl_own.client_state == ETL_OWN_CA_DISCONNECTED ? "at its menu" : "not joined",
                etl_own.rejoins, ETL_OWN_REJOINS);
    etl_own_join();
}

/* ET's client lines about its network that a game on our own server makes:
   its socket on 127.0.0.1 (any port: it takes the next one up when one is
   held), and the join of our server's exact address - each the whole line
   after ET's time stamp (its console's "%8d " in front) */
static bool etl_own_line(const char *buf, const char *want, bool any_port)
{
    const char *at = strstr(buf, want);
    const size_t n = strlen(want);

    if (!at)
        return false;
    for (const char *s = buf; s < at; s++)
        if (*s != ' ' && (*s < '0' || *s > '9'))
            return false;
    at += n;
    if (any_port)
        while (*at >= '0' && *at <= '9')
            at++;
    return *at == '\n' || *at == '\r' || !*at;
}

static bool etl_own_expected(const char *buf)
{
    char want[96];

    if (!etl_own.up)
        return false;
    if (etl_own_line(buf, "Opening IP socket: 127.0.0.1:", true))
        return true;
    Q_snprintf(want, sizeof(want), "%s resolved to %s", etl_own.addr, etl_own.addr);
    return etl_own_line(buf, want, false);
}

/* ONLINE, FOR FAIR PLAY (common/cmd.c Cmd_FairLock): a server to join was given
   (etl_connect, ET's network on from its start), or ET's network opened later -
   started without one, its socket is closed (net_enabled 0), so "Opening IP
   socket" or a resolved server address in its console means the player turned
   it on (ET's console: net_enabled 1, net_restart, connect). Kept until the
   engine stops (it cannot start again): fail closed. A server's print that
   carries the words can only lock, never unlock. On our own local server
   (etl_local_server) the lines its game makes are expected: etl_own_expected. */
static void etl_net_watch(const char *buf)
{
    if (etl_net_open || etl.state != ETL_RUNNING)
        return;
    if ((strstr(buf, "Opening IP socket") || strstr(buf, "Opening IP6 socket") || strstr(buf, " resolved to ")) &&
        !etl_own_expected(buf)) {
        etl_net_open = true;
        if (!etl_connect->string[0])
            Com_Printf("ET: its network is open: playing online from now on (fair play)\n");
    }
}

bool CL_ETL_Online(void)
{
    return etl_connect->string[0] || etl_net_open;
}

/* THE STUCK-MAP WATCHDOG (etl_reconnect_watch; user's choice 2026-12-24 - lock43's
   open fault, mcr_d666on_1). Rarely, when a server changes map while ET's frames
   are held up (our renderer restarting, a long load), ET's own client stays on
   the old map: its scene keeps drawing that world while the server and its
   messages are on the new one (it prints the new map's objectives), so ours never
   follows and the player is left on a map the server no longer runs. Online, the
   server is asked for its map every etl_reconnect_poll seconds - one getinfo
   packet to it from a socket of our own (what a server browser sends; ET's own
   connection is not touched) - and when ET's scene shows views of another world
   than the server's map for etl_reconnect_after seconds of frames (frames only:
   time ours spends loading or restarting, when ET runs no frames, does not
   count), ET's console gets "reconnect", as a player would type: ET's client
   loads the server's map again, and ours follows it. Logged; at most 3 times for
   a server map, a minute apart, and ETL_RW_SESSION_MAX in a session. 1 = on
   (default); 0 = off. etl_reconnect_test <map> (testing): take the server's map
   to be <map>; "!<map>" (testing the caps, online49): and take ET's own
   serverinfo to name <map> too (the F3 check below then passes). Each "not
   reconnecting" line is printed once a stuck spell (online49; online47 review N5).

   WHOSE WORD (online47; files45 REVIEW F1-F3):
   - the socket is connect()ed to the server: the kernel hands it no other
     sender's packets; and an answer counts only if it carries the challenge this
     socket sends (random, made with the socket; getinfo's "challenge" key);
   - the server's address is ET's own line "<host> resolved to <ip:port>", taken
     only while ET is in no game (its launch line's connect, or one from its menu
     at no game). In a game such a line is ET's own only when it names the
     address watched already (ours' "reconnect"); any other - a print shaped
     like one, a connect from a game's menu to another server, an address that is
     not IPv4 ([v6]:port), "Bad server address" - DROPS the address: nothing is
     watched until ET's next connect at no game. Never the last server's map
     held against the next server's world (F2), never another host's word (F1);
   - before "reconnect", ET's own word too: its client's serverinfo
     (configstring 0, from ET's "configstrings", its lines kept off the console)
     must ALSO name another map than the world it draws. A server's answer that
     lags, is cached or is wrong alone never reconnects (F3); ET's serverinfo
     naming the world it draws: not reconnected, watched again from then. */
static cvar_t *etl_reconnect_watch;
static cvar_t *etl_reconnect_after;
static cvar_t *etl_reconnect_poll;
static cvar_t *etl_reconnect_test;

#define ETL_RW_SESSION_MAX  6       // reconnects in a session, whatever the maps

#ifdef _WIN32
typedef SOCKET etl_sock_t;
#define ETL_NO_SOCK INVALID_SOCKET
#define etl_sock_close closesocket
#else
typedef int etl_sock_t;
#define ETL_NO_SOCK (-1)
#define etl_sock_close close
#endif

static struct {
    etl_sock_t          sock;
    char                for_addr[128];      // the server address it was made for (and connected to)
    char                challenge[32];      // sent with each ask; an answer without it is not the server's
    unsigned            next_poll;          // cls.realtime
    unsigned            last_reply;
    char                server_map[MAX_QPATH];
    unsigned            replies;            // since server_map changed
    char                stuck_on[MAX_QPATH];    // ET's world while the server's map was another
    unsigned            stuck_ms;           // frame time so far that it was so
    unsigned            stuck_replies;      // server answers seen meanwhile
    unsigned            last_frame;
    unsigned            last_reconnect;
    int                 tries;
    char                tries_map[MAX_QPATH];
    int                 session_tries;      // ETL_RW_SESSION_MAX
    bool                session_noted;
    char                map_noted[MAX_QPATH];   // (N5) "3 for this map" said, for this server map
    char                f3_noted[MAX_QPATH];    // (N5) "ET's serverinfo agrees" said in this stuck spell (server map)
    // the server ET joined (ET's "resolved to" line, at no game)
    char                resolved[128];
    bool                addr_seen;          // a connect of ET's seen: resolved is its address, or "" (not known: not watched)
    bool                et_in_game;         // ET's scene drew a world view last frame
    // ET's own serverinfo, asked before a reconnect
    bool                cs_wait;            // "configstrings" sent: its lines off the console
    bool                cs_got;             // ... configstring 0 came
    bool                cs_answered;        // the answer (cs_map, "" = none) is in
    unsigned            cs_until;
    char                cs_map[MAX_QPATH];
} etl_rw = { .sock = ETL_NO_SOCK };

static void etl_rw_close(void)
{
    if (etl_rw.sock != ETL_NO_SOCK)
        etl_sock_close(etl_rw.sock);
    etl_rw.sock = ETL_NO_SOCK;
    etl_rw.for_addr[0] = 0;
    etl_rw.server_map[0] = 0;
    etl_rw.stuck_on[0] = 0;
    etl_rw.stuck_ms = etl_rw.stuck_replies = etl_rw.replies = 0;
    etl_rw.last_reply = 0;
    etl_rw.cs_answered = false;
    etl_rw.f3_noted[0] = 0;
}

// (info) "\key\value\key\value...": the value of (key) into (out); false if none or too long
static bool etl_info_value(const char *info, const char *key, char *out, size_t size)
{
    const size_t klen = strlen(key);

    while (*info == '\\') {
        const char *k = info + 1, *ke = strchr(k, '\\');
        if (!ke)
            return false;
        const char *v = ke + 1;
        const size_t vlen = strcspn(v, "\\\n\r");
        if ((size_t)(ke - k) == klen && !Q_strncasecmp(k, key, klen)) {
            if (vlen >= size)
                return false;
            memcpy(out, v, vlen);
            out[vlen] = 0;
            return true;
        }
        info = v + vlen;
    }
    return false;
}

// past ET's server-time stamp at a line's start ("       0 "), if there is one
static const char *etl_skip_stamp(const char *buf)
{
    const char *h = buf;
    while (*h == ' ')
        h++;
    const char *d = h;
    while (*h >= '0' && *h <= '9')
        h++;
    return h > d && *h == ' ' ? h + 1 : buf;
}

static void etl_rw_address(const char *addr, const char *why)
{
    if (!etl_rw.addr_seen || strcmp(etl_rw.resolved, addr)) {
        if (*addr)
            Com_Printf("etl_reconnect_watch: the server ET joins is %s (%s)\n", addr, why);
        else
            Com_Printf("etl_reconnect_watch: the server's map is not watched (%s): until ET's next connect at no game\n", why);
    }
    Q_strlcpy(etl_rw.resolved, addr, sizeof(etl_rw.resolved));
    etl_rw.addr_seen = true;
}

// ET's console: the address of the server it joins (above). Its line "<host> resolved
// to <addr>": a whole line, the host one word - never a chat line "<name>: <text>",
// nor a player's name with those words in "<name> entered the game"
static void etl_rw_print(const char *buf)
{
    const char *h = etl_skip_stamp(buf);

    if (!strncmp(h, "Bad server address", 18)) {
        etl_rw_address("", "ET's connect went to no address");
        return;
    }
    const char *r = strstr(h, " resolved to ");
    if (!r || r <= h)
        return;
    for (const char *s = h; s < r; s++)
        if (*s == ' ' || *s == '\n')
            return;
    r += 13;
    // the rest of the line one word: an address, if not a plain IPv4 one
    const size_t w = strcspn(r, " \t\r\n");
    if (r[w] && r[w] != '\n' && r[w] != '\r')
        return;
    char addr[128];
    const size_t n = strspn(r, "0123456789.:");
    if (!n || n != w || n >= sizeof(addr)) {
        etl_rw_address("", "ET joins an address that is not IPv4 and port");
        return;
    }
    memcpy(addr, r, n);
    addr[n] = 0;
    if (!etl_rw.et_in_game)
        etl_rw_address(addr, "ET's connect at no game");
    else if (etl_rw.addr_seen && etl_rw.resolved[0] && !strcmp(addr, etl_rw.resolved))
        ;   // (ET's reconnect: the same server)
    else
        etl_rw_address("", "a connect line in a game, to another address");
}

// ET's "configstrings" (asked before a reconnect): its "<n>: <string>" lines off the
// console (true); configstring 0, its client's serverinfo: its "mapname"
static bool etl_rw_cs_print(const char *buf)
{
    if (!etl_rw.cs_wait)
        return false;
    const char *p = etl_skip_stamp(buf);
    if (!strncmp(p, "Not connected to a server", 25)) {
        etl_rw.cs_map[0] = 0;
        etl_rw.cs_got = true;
        return true;
    }
    while (*p == ' ')
        p++;
    const char *d = p;
    while (*p >= '0' && *p <= '9')
        p++;
    if (p == d || p[0] != ':' || p[1] != ' ')
        return false;
    if (p - d == 1 && *d == '0' && !etl_rw.cs_got) {
        if (!etl_info_value(p + 2, "mapname", etl_rw.cs_map, sizeof(etl_rw.cs_map)))
            etl_rw.cs_map[0] = 0;
        etl_rw.cs_got = true;
    }
    return true;
}

// a socket connected to (addr) "<ip>[:port]": true when there is one. Numbers only -
// never a name looked up (a DNS wait in the frame): ET's own "resolved to" line gives them
static bool etl_rw_open(const char *addr)
{
    if (!strcmp(etl_rw.for_addr, addr))
        return etl_rw.sock != ETL_NO_SOCK;     // (tried once for this address)
    etl_rw_close();
    char host[128], port[16] = "27960";
    Q_strlcpy(host, addr, sizeof(host));
    char *colon = strrchr(host, ':');
    if (colon) {
        *colon = 0;
        Q_strlcpy(port, colon + 1, sizeof(port));
    }
    Q_strlcpy(etl_rw.for_addr, addr, sizeof(etl_rw.for_addr));
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;
    if (getaddrinfo(host, port, &hints, &res) || !res) {
        Com_WPrintf("etl_reconnect_watch: %s is not an IPv4 address and port: the server's map is not watched\n", addr);
        return false;
    }
    etl_sock_t s = socket(res->ai_family, SOCK_DGRAM, IPPROTO_UDP);
    if (s != ETL_NO_SOCK) {
#ifdef _WIN32
        u_long on = 1;
        ioctlsocket(s, FIONBIO, &on);
#else
        fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
        // (F1) the server's packets only: the kernel drops every other sender's
        if (connect(s, res->ai_addr, (socklen_t)res->ai_addrlen)) {
            Com_WPrintf("etl_reconnect_watch: no socket to %s: the server's map is not watched\n", addr);
            etl_sock_close(s);
            s = ETL_NO_SOCK;
        }
    }
    freeaddrinfo(res);
    etl_rw.sock = s;
    Q_snprintf(etl_rw.challenge, sizeof(etl_rw.challenge), "etlrw%08x%08x", Q_rand(), Q_rand() ^ Sys_Milliseconds());
    return s != ETL_NO_SOCK;
}

// the server's answers: its map (getinfo's "mapname"), from answers with our challenge only
static void etl_rw_read(void)
{
    char buf[2048], value[MAX_QPATH];
    for (int i = 0; i < 8; i++) {
        const int n = (int)recv(etl_rw.sock, buf, sizeof(buf) - 1, 0);
        if (n <= 0)
            return;
        buf[n] = 0;
        if (n < 18 || memcmp(buf, "\xff\xff\xff\xffinfoResponse\n", 17))
            continue;
        const char *info = buf + 17;
        if (!etl_info_value(info, "challenge", value, sizeof(value)) || strcmp(value, etl_rw.challenge))
            continue;   // (F1) not an answer to our ask
        char map[MAX_QPATH];
        if (!etl_info_value(info, "mapname", map, sizeof(map)) || !map[0])
            continue;
        if (Q_stricmp(map, etl_rw.server_map)) {
            Com_Printf("etl_reconnect_watch: the server (%s) is on %s\n", etl_rw.for_addr, map);
            Q_strlcpy(etl_rw.server_map, map, sizeof(etl_rw.server_map));
            etl_rw.replies = 0;
        }
        etl_rw.replies++;
        etl_rw.last_reply = cls.realtime;
        if (etl_rw.stuck_on[0])
            etl_rw.stuck_replies++;
    }
}

static float etl_rw_clip(float v, float lo, float hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

// the world ET's scene draws ("battery"), in a view of the world (not a HUD/menu model's); "" if none
static void etl_rw_world(const ete_scene_t *scene, char *world, size_t size)
{
    world[0] = 0;
    if (!scene || !scene->world || !scene->world[0])
        return;
    for (int i = 0; i < scene->num_views; i++) {
        if (scene->views[i].rdflags & ETE_RDF_NOWORLDMODEL)
            continue;
        const char *base = scene->world;
        if (!Q_strncasecmp(base, "maps/", 5))
            base += 5;
        COM_StripExtension(world, base, size);
        return;
    }
}

static void etl_rw_frame(void)
{
    const unsigned now = cls.realtime;
    const unsigned dt = min(now - etl_rw.last_frame, 250u);    // (a frame held up - a load, a restart - counts as a quarter second)
    etl_rw.last_frame = now;

    const ete_scene_t *scene = etl.state == ETL_RUNNING ? etl.api->scene() : NULL;
    char world[MAX_QPATH];
    etl_rw_world(scene, world, sizeof(world));
    etl_rw.et_in_game = world[0] != 0;      // (etl_rw_print: an address taken at no game only)

    // ET's serverinfo asked: its answer in (or none in 2 s)
    if (etl_rw.cs_wait && (etl_rw.cs_got || (int)(now - etl_rw.cs_until) >= 0)) {
        if (!etl_rw.cs_got)
            etl_rw.cs_map[0] = 0;
        etl_rw.cs_wait = false;
        etl_rw.cs_answered = true;
    }

    if (!etl_reconnect_watch->integer || etl.state != ETL_RUNNING || !CL_ETL_Online()) {
        if (etl_rw.sock != ETL_NO_SOCK)
            etl_rw_close();
        return;
    }
    if (!etl.active)
        return;     // (no game: ET at its menu, ours loading - nothing asked)
    // the server ET joined last (its own "resolved to" line at no game), else the launch line's
    const char *addr = etl_rw.addr_seen ? etl_rw.resolved : etl_connect->string;
    if (!*addr) {
        if (etl_rw.sock != ETL_NO_SOCK)
            etl_rw_close();
        return;     // (F2: not known - never the last server's)
    }
    if (!etl_rw_open(addr))
        return;

    const unsigned poll = (unsigned)(etl_rw_clip(etl_reconnect_poll->value, 1.0f, 60.0f) * 1000.0f);
    if ((int)(now - etl_rw.next_poll) >= 0) {
        char ask[64];
        const int len = Q_snprintf(ask, sizeof(ask), "\xff\xff\xff\xffgetinfo %s", etl_rw.challenge);
        send(etl_rw.sock, ask, len, 0);
        etl_rw.next_poll = now + poll;
    }
    etl_rw_read();

    const char *test = etl_reconnect_test->string;
    const bool test_cs = test[0] == '!';     // (testing the caps: ET's serverinfo taken to agree)
    const char *server_map = test[0] ? test + test_cs : etl_rw.server_map;
    // the server's word is fresh (two asks), ET draws a world, and they differ
    const bool fresh = etl_rw.last_reply && now - etl_rw.last_reply < 2 * poll + 1000;
    if (!fresh || !*server_map || !world[0] || !Q_stricmp(world, server_map)) {
        if (etl_rw.stuck_on[0] && fresh && world[0])
            Com_Printf("ET: its game is on the server's map %s again after %.1f s (etl_reconnect_watch)\n",
                       server_map, etl_rw.stuck_ms * 0.001f);
        etl_rw.stuck_on[0] = 0;
        etl_rw.stuck_ms = etl_rw.stuck_replies = 0;
        etl_rw.cs_answered = false;
        etl_rw.f3_noted[0] = 0;
        return;
    }
    if (Q_stricmp(etl_rw.stuck_on, world)) {
        Q_strlcpy(etl_rw.stuck_on, world, sizeof(etl_rw.stuck_on));
        etl_rw.stuck_ms = etl_rw.stuck_replies = 0;
        etl_rw.cs_answered = false;
        etl_rw.f3_noted[0] = 0;
        if (etl_show->integer || etl_reconnect_test->string[0])
            Com_Printf("ET: the server is on %s, its game still shows %s: watching (etl_reconnect_watch)\n", server_map, world);
        return;
    }
    etl_rw.stuck_ms += dt;
    const unsigned after = (unsigned)(etl_rw_clip(etl_reconnect_after->value, 5.0f, 600.0f) * 1000.0f);
    if (etl_rw.stuck_ms < after || etl_rw.stuck_replies < 2)
        return;
    if (Q_stricmp(etl_rw.tries_map, server_map)) {
        Q_strlcpy(etl_rw.tries_map, server_map, sizeof(etl_rw.tries_map));
        etl_rw.tries = 0;
        etl_rw.map_noted[0] = 0;
    }
    if (etl_rw.session_tries >= ETL_RW_SESSION_MAX) {
        if (!etl_rw.session_noted)
            Com_WPrintf("ET: the server is on %s but its game still shows %s: not reconnecting - %d reconnects this session already "
                        "(etl_reconnect_watch)\n", server_map, world, etl_rw.session_tries);
        etl_rw.session_noted = true;
        return;
    }
    if (etl_rw.tries >= 3) {
        if (Q_stricmp(etl_rw.map_noted, server_map)) {
            Com_WPrintf("ET: the server is on %s but its game still shows %s: not reconnecting - 3 reconnects for this map "
                        "already (etl_reconnect_watch)\n", server_map, world);
            Q_strlcpy(etl_rw.map_noted, server_map, sizeof(etl_rw.map_noted));
        }
        return;
    }
    if (etl_rw.last_reconnect && now - etl_rw.last_reconnect < 60000)
        return;
    // (F3) ET's own word: its client's serverinfo
    if (!etl_rw.cs_answered) {
        if (!etl_rw.cs_wait) {
            etl_rw.cs_wait = true;
            etl_rw.cs_got = false;
            etl_rw.cs_until = now + 2000;
            etl.api->command("configstrings\n");
        }
        return;
    }
    etl_rw.cs_answered = false;
    if (test_cs)
        Q_strlcpy(etl_rw.cs_map, server_map, sizeof(etl_rw.cs_map));
    if (!etl_rw.cs_map[0] || !Q_stricmp(etl_rw.cs_map, world)) {
        // (N5) once a stuck spell, not every etl_reconnect_after seconds for ever
        if (Q_stricmp(etl_rw.f3_noted, server_map)) {
            Com_Printf("ET: the server says %s but ET's own serverinfo %s%s, the world it draws: not reconnecting; watched again "
                       "(etl_reconnect_watch; said once while this lasts)\n", server_map,
                       etl_rw.cs_map[0] ? "names " : "gave no map", etl_rw.cs_map[0] ? world : "");
            Q_strlcpy(etl_rw.f3_noted, server_map, sizeof(etl_rw.f3_noted));
        }
        etl_rw.stuck_ms = etl_rw.stuck_replies = 0;
        return;
    }
    etl_rw.tries++;
    etl_rw.session_tries++;
    etl_rw.last_reconnect = now;
    Com_Printf("ET: STUCK - the server is on %s but its game still shows %s after %.1f s (ET's serverinfo: %s): reconnecting "
               "(etl_reconnect_watch, try %d, %d this session)\n",
               server_map, world, etl_rw.stuck_ms * 0.001f, etl_rw.cs_map, etl_rw.tries, etl_rw.session_tries);
    etl.api->command("reconnect\n");
    etl_rw.stuck_on[0] = 0;
    etl_rw.stuck_ms = etl_rw.stuck_replies = 0;
}

#ifndef ETL_FAIR_LOCK_ONLINE
#define ETL_FAIR_LOCK_ONLINE 0
#endif

// online, the picture lock: built in (CONFIG_ETL_FAIR_LOCK) always, else the player's etl_fair_lock 1
static bool etl_fair_lock_wanted(void)
{
    if (!CL_ETL_Online())
        return false;
#if ETL_FAIR_LOCK_ONLINE
    return true;
#else
    return etl_fair_lock->integer > 0;
#endif
}

static bool etl_paks_print(const char *buf);
static void etl_clear_models(void);

static void etl_print(const char *text)
{
    char    buf[MAXPRINTMSG];
    size_t  o = 0;

    // ET's colour codes: ^ and any one character
    for (const char *s = text; *s && o < sizeof(buf) - 1; s++) {
        if (s[0] == '^' && s[1]) {
            s++;
            continue;
        }
        buf[o++] = *s;
    }
    buf[o] = 0;
    if (etl_paks_print(buf))
        return;     // fs_et_home_mod: the answer to our question about the server's paks
    if (etl_rw_cs_print(buf))
        return;     // etl_reconnect_watch: ET's serverinfo, asked before a reconnect
    if (etl_own_info_print(buf))
        return;     // etl_local_server: ET's client's state and server, asked (its userinfo holds the join password)
    if (etl_own.up && strstr(buf, "----- Server Initialization ----"))
        etl_own.check_local = true;     // (in our process? asked after ET's frame: etl_own_watch_join)
    /* (online47; vps45 fix 3) ET's console text in our console and log, NOT in the
       notify lines at the screen's top: ET's own game draws what of it a player is
       to see (its kill feed, chat, objective lines) - echoed there it came twice, in
       the console's big letters over the HUD. Our own lines (the lock's refusals,
       "following it", warnings) still show there. */
    Con_SkipNotify(true);
    Com_Printf("ET: %s", buf);
    Con_SkipNotify(false);
    etl_net_watch(buf);
    etl_rw_print(buf);

    /* etl_load_hold: ET will not load the map ours asked for - its map command found
       no such file (sv_ccmds.c SV_Map_f: "Can't find map maps/<map>.bsp"), or, once its
       server has started on the map ("Server: <map>", sv_init.c), the load was dropped
       (common.c Com_Error: "ERROR: <why>"). Not its own "disconnect" (ours' map change
       sends it first; cl_main.c: "ERROR: Disconnected from server"), nor a drop before
       the map command ran: the command is still to run then. */
    if (etl.hold_watch && !etl.hold_refused[0]) {
        const size_t n = strlen(etl.map);
        const char *why = NULL, *sv = Q_stristr(buf, "Server: ");
        char want[MAX_QPATH + 32];
        if (sv && !Q_strncasecmp(sv + 8, etl.map, n) && (!sv[8 + n] || sv[8 + n] == '\n' || sv[8 + n] == '\r'))
            etl.hold_server = true;
        Q_snprintf(want, sizeof(want), "Can't find map maps/%s.bsp", etl.map);
        why = Q_stristr(buf, want);
        if (!why && etl.hold_server && (why = strstr(buf, "ERROR: ")) &&
            ((why != buf && why[-1] != '\n') || !strncmp(why + 7, "Disconnected from server", 24)))
            why = NULL;
        if (why)
            Q_strlcpy(etl.hold_refused, why, min(strcspn(why, "\n") + 1, sizeof(etl.hold_refused)));
    }
}

/* THE SERVER'S PAKS FROM ET'S HOME (fs_et_home_mod 1; common/files.c
   FS_ETAddHomeMod; fixes/egplay38, eg39). A pure server names the paks its
   clients must have in its systeminfo; ET's client keeps that list in the
   cvar sv_referencedPakNames ("legacy_eg/legacy_v2.86.2_eG_v1.0.7.1 etmain/
   pak0 ...", cl_parse.c CL_SystemInfoChanged) and downloads what it lacks
   from it into its home. Only the mod's entries of THAT list go on our path -
   not every pk3 another server once left in ET's home folder. The API has no
   cvar read, so ET is asked as its console is: "print sv_referencedPakNames"
   once its client says "Connected to a pure server." (each gamestate, and
   again after a download, which restarts ET's file system and asks the server
   for a new one) and at each world it loads online; the answer is taken out
   of ET's console text (etl_print, not shown) and the paks it names that ET's
   home holds go on the path (files.c, as downloaded paks: they add, never
   replace a stock shader) with their new shader scripts. A world ET's game
   loads - the first after a join that downloaded the pk3 - finds them there
   before any of its models is made: the load hold (etl_load_hold_run) waits
   the few frames the answer takes; while playing, an answer that adds a pak
   later drops the models made so far (etl_clear_models), so they are made
   again from it. */
#define ETL_PAKS_QUERY  "print sv_referencedPakNames\n"
#define ETL_PAKS_ANSWER "\"sv_referencedPakNames\" is: \""
static struct {
    bool        ask;            // ask ET for the list after this frame
    bool        wait;           // asked: the answer is in ET's console text
    bool        fresh;          // an answer came: its paks onto the path
    int         swallow;        // the rest of the answer's line, off the console
    unsigned    asked_ms;
    char        names[MAX_STRING_CHARS * 4];
} etl_paks;

static bool etl_paks_wanted(void)
{
    return etl_connect && etl_connect->string[0] && Cvar_VariableInteger("fs_et_home_mod") > 0;
}

// the list's paks that are in ET's home onto the path; whether any went on
static bool etl_home_paks(void)
{
    if (!etl_paks.names[0] || FS_ETAddHomeMod(etl_paks.names) <= 0)
        return false;
    Q3Shader_AddModScripts();
    return true;
}

// after an ET frame: the question sent, an answer used
static void etl_paks_poll(void)
{
    if (etl_paks.wait && Sys_Milliseconds() - etl_paks.asked_ms > 5000)
        etl_paks.wait = false;      // no answer (an engine with no "print"?): asked again when due
    if (etl_paks.ask && !etl_paks.wait && etl.api && etl.state == ETL_RUNNING) {
        etl_paks.ask = false;
        etl_paks.wait = true;
        etl_paks.asked_ms = Sys_Milliseconds();
        etl.api->command(ETL_PAKS_QUERY);
    }
    if (etl_paks.fresh) {
        etl_paks.fresh = false;
        if (etl_home_paks())
            etl_clear_models();     // the ones made from the paths before, made again
    }
}

// ET's console text: the answer taken (true: not shown), a pure server's list noted
static bool etl_paks_print(const char *buf)
{
    if (etl_paks.swallow > 0) {
        // Cvar_Print's tail: the line's end, a ", the default" / " default:..." part
        etl_paks.swallow--;
        if (!strcmp(buf, "\n") || !strncmp(buf, ", the default", 13) || !strncmp(buf, " default:", 9)) {
            if (strchr(buf, '\n'))
                etl_paks.swallow = 0;
            return true;
        }
        etl_paks.swallow = 0;
    }
    if (etl_paks.wait) {
        const char *v = strstr(buf, ETL_PAKS_ANSWER);
        if (v) {
            v += strlen(ETL_PAKS_ANSWER);
            const size_t len = min(strcspn(v, "\""), sizeof(etl_paks.names) - 1);
            memcpy(etl_paks.names, v, len);
            etl_paks.names[len] = 0;
            etl_paks.wait = false;
            etl_paks.fresh = true;
            etl_paks.swallow = strchr(v + len, '\n') ? 0 : 3;
            if (etl_show->integer)
                Com_Printf("ET: the server's paks: %s\n", etl_paks.names);
            return true;
        }
        if (strstr(buf, "Cvar sv_referencedPakNames does not exist")) {
            etl_paks.names[0] = 0;
            etl_paks.wait = false;
            return true;
        }
    }
    if (strstr(buf, "Connected to a pure server.") && etl_paks_wanted())
        etl_paks.ask = true;
    return false;
}

static void etl_clear_models(void)
{
    memset(etl.models, 0, sizeof(etl.models));
    etl.numskinned = 0;
    etl_num_axes_seen = 0;
    etl.numfx = 0;
    etl.fx_preloaded = 0;
    etl.pics_preloaded = 0;
    etl.models_preloaded = etl.skins_preloaded = etl.ranks_preloaded = etl.cutouts_preloaded = 0;
    etl.pairs_waiting = 0;
    etl.pairs_spread = false;
    etl.numpics = 0;
    etl.numstaged = 0;
    etl_flare_pic = 0;
    etl_coronas_reset();
    etl.white_pic = 0;
    etl.num_decals_kept = etl.decal_next = 0;
    etl.num_scene_decals = 0;
    etl.remap_serial = -1;
    etl.num_remaps = 0;
    R_ETShaderRemaps(0, NULL, NULL);
}

/* ET's SHADER REMAPS (its RemapShader: a map script swaps a model's shader -
   goldrush's tank turret for its damaged one). When they change, the models
   are asked for again: an MD3 or MDC through R_ETSkinnedModel, which makes
   it a model of its own with its surfaces' shaders swapped (refresh/models.c
   MOD_ETRemapShader). The world's surfaces are swapped by the renderer's
   material table (R_ETWorldRemaps; vkpt material.c MAT_ETWorldRemaps). */
static void etl_take_remaps(const ete_scene_t *scene)
{
    const char *from[256], *to[256];
    int n = 0;

    if (!scene || scene->remap_serial == etl.remap_serial)
        return;
    etl.remap_serial = scene->remap_serial;
    for (int i = 0; i < scene->num_remaps && n < (int)q_countof(from); i++, n++) {
        from[n] = scene->remaps[i].old_name;
        to[n] = scene->remaps[i].new_name;
        if (etl_show->integer > 1)
            Com_Printf("ET: shader remap %s -> %s\n", from[n], to[n]);
    }
    R_ETShaderRemaps(n, from, to);
    etl.num_remaps = n;
    memset(etl.models, 0, sizeof(etl.models));
    etl.numskinned = 0;
}

static void etl_stop(const char *why)
{
    if (etl.state != ETL_RUNNING) {
        etl_own_stop(why);
        return;
    }
    Com_Printf("ET: stopping the engine (%s)\n", why);
    etl.api->shutdown();
    // the DLL stays loaded: an engine that has shut down cannot start again
    // (etlengine.h), and it is not loaded twice
    etl.state = ETL_DEAD;
    etl.active = false;
    etl_net_open = false;
    etl_rw_close();
    // (after its client: it said goodbye to our server)
    etl_own_stop(why);
}

/* THE BOTS ASKED FOR (etl_bots): Omni-Bot fills the game to its own cfg's
   MinBots and MaxBots (6), and reads them again at every level restart (the
   end of the warm-up). "bot minbots / maxbots" on ET's console did not take
   (sent before Omni-Bot is loaded, and forgotten at the restart), so the two
   are written into the cfg in our own ET home (etl_engine_dir/etlhome/omni-bot,
   never the player's ET: Legacy folders) before the engine starts. 24 bots
   then joined goldrush (Step 7, 2026-12-11; sv_maxclients made room). */
static void etl_omni_bot_counts(const char *omni, int bots)
{
    char path[MAX_OSPATH], line[256];
    char *out = NULL;
    size_t len = 0, cap = 0;
    bool changed = false;

    if (Q_snprintf(path, sizeof(path), "%s/et/user/omni-bot.cfg", omni) >= sizeof(path))
        return;
    FILE *f = fopen(path, "rb");
    if (!f)
        return;
    while (fgets(line, sizeof(line), f)) {
        char want[64] = "";
        if (!Q_strncasecmp(line, "MinBots", 7) || !Q_strncasecmp(line, "MaxBots", 7)) {
            Q_snprintf(want, sizeof(want), "%.7s%*s= %d\r\n", line, 24, "", bots);
            if (strcmp(line, want))
                changed = true;
        }
        const char *text = *want ? want : line;
        const size_t n = strlen(text);
        if (len + n + 1 > cap) {
            cap = max(cap * 2, len + n + 1024);
            out = Z_Realloc(out, cap);
        }
        memcpy(out + len, text, n + 1);
        len += n;
    }
    fclose(f);
    if (changed && (f = fopen(path, "wb"))) {
        fwrite(out, 1, len, f);
        fclose(f);
        Com_Printf("ET: Omni-Bot set to fill the game to %d bots (%s)\n", bots, path);
    }
    Z_Free(out);
}

/* RAIN (2026-12-19): ET's client game rains where a map's worldspawn has an
   "atmosphere" key (radar). etlengine adds radar's rain to the maps with none
   (src/etl/sys/etl_capture.c ETE_GetEntityToken), when ET's console has
   etl_rain and the map is not in etl_rain_skip as it loads. Ours are said
   to it under the same names: on its command line, and again whenever one
   changes. etl_rain switches the added rain at once (2026-12-27): 0 hides its
   drops and its weather, 1 shows them; ET's options menu has it too ("Rain
   (RTX):", etl_rain_choice_frame). Its rain is cg_atmosphericEffects', as
   radar's: 0 none (realshot.sh's test pictures). */
#define ETL_RAIN_SKIP_DEFAULT   "etl_frostbite etl_ice fueldump railgun etl_warbell et_village " \
                                "oasis capuzzo goldrush et_mor teuthonia_final"

/* etl_rain_skip as ET's command line and console can take it in quotes: no
   quotes, no ';', no '+' (Com_ParseCommandLine cuts its line at every '+',
   in quotes too), never empty. No longer than ETL_RAIN_SKIP_MAX: the
   engine's whole command line is MAX_STRING_CHARS (etl_sys.c ETE_Init) and
   the map to load comes after this - a longer list would cut that off. */
#define ETL_RAIN_SKIP_MAX       400

static void etl_rain_skip_value(char *out, size_t size)
{
    size_t i, len;

    len = Q_strlcpy(out, etl_rain_skip->string, min(size, (size_t)ETL_RAIN_SKIP_MAX + 1));
    if (len > ETL_RAIN_SKIP_MAX) {
        // the cut name goes whole: half a name would be another map's
        for (i = strlen(out); i > 0 && out[i - 1] != ' ' && out[i - 1] != ','; i--)
            ;
        out[i] = 0;
        Com_WPrintf("etl_rain_skip is longer than %d letters, only this much of it is used: %s\n",
                    ETL_RAIN_SKIP_MAX, out);
    }
    for (i = 0; out[i]; i++)
        if (out[i] == '"' || out[i] == ';' || out[i] == '+' || out[i] == '\n' || out[i] == '\r')
            out[i] = ' ';
    if (!out[0])
        Q_strlcpy(out, " ", size);
}

/* etl_rain_atmosphere (2026-12-20): the rain's "atmosphere" value, its keys
   as etlengine reads them (src/etl/sys/etl_capture.c RAIN: D drops, W a
   drop's half-width, BV GV the wind, B C G the gusts' seconds, H). Given to
   ET as etl_rain_skip is, under the same rules (no quotes, ';' or '+'), and
   no longer than the client game reads (ETE_RAIN_ATMOSPHERE_MAX). Taken at
   the next map load. Its default is today's rain, ETE_RAIN_ATMOSPHERE; a
   value that does not start with "T=" is that default too. */
static void etl_rain_atmosphere_value(char *out, size_t size)
{
    size_t i;

    if (Q_strlcpy(out, etl_rain_atmosphere->string, min(size, (size_t)ETE_RAIN_ATMOSPHERE_MAX + 1)) >
        ETE_RAIN_ATMOSPHERE_MAX)
        Com_WPrintf("etl_rain_atmosphere is longer than %d letters, only this much of it is used: %s\n",
                    ETE_RAIN_ATMOSPHERE_MAX, out);
    for (i = 0; out[i]; i++)
        if (out[i] == '"' || out[i] == ';' || out[i] == '+' || out[i] == '\n' || out[i] == '\r')
            out[i] = ' ';
    if (Q_strncasecmp(out, "T=", 2))
        Q_strlcpy(out, ETE_RAIN_ATMOSPHERE, size);
}

static void etl_rain_push(cvar_t *self)
{
    char skip[MAX_STRING_CHARS], atm[ETE_RAIN_ATMOSPHERE_MAX + 1], cmd[MAX_STRING_CHARS * 2];

    (void)self;
    if (etl.state != ETL_RUNNING)
        return;     // etl_start gives them
    etl_rain_skip_value(skip, sizeof(skip));
    etl_rain_atmosphere_value(atm, sizeof(atm));
    Q_snprintf(cmd, sizeof(cmd), "set etl_rain %d; set etl_rain_skip \"%s\"; set etl_rain_atmosphere \"%s\"",
               etl_rain->integer ? 1 : 0, skip, atm);
    etl.api->command(cmd);
}

/* THE MENU'S SWITCH (2026-12-27): ET's options menu has "Rain (RTX):" on its
   VIEW page, under ET's own "Atmospheric Effects:" (the engine adds the line as
   it reads the menu: src/etl/sys/etl_menu.c), bound to the engine's etl_rain.
   Its value comes back in the scene (ete_scene_t.rain_choice, version 8) and
   becomes ours, which is archived: the config is written at once, so the
   choice is kept for the next start (offline and online alike) even if the
   game is killed. Only a change of the engine's value is taken - the frames
   before our own change (console, etl_rain_push) reached it are not one. An
   engine that lost its value (ET's cvar_restart) is told ours again.
   ONLINE A SERVER CAN SET IT TOO (2026-12-30): the mods' sv_cvar has the client
   game set any cvar it names, and an "sv_cvar etl_rain EQ 0" was taken for a
   click: rain off and saved, for offline play as well. So online a change is the
   player's only while ET's menu or console is up (ete_scene_t.menu_up), and the
   value the server gave, put back over his click in the next frame, never is.
   His last click is saved, as before. */
static void etl_rain_choice_frame(void)
{
    static int seen = -1, servers = -1, away;
    const ete_scene_t *scene = etl.api->scene();

    if (!scene)
        return;
    // (a value away from the server's for longer than its client game takes to put it back:
    // it has no such rule any more)
    away = servers >= 0 && scene->rain_choice != servers ? away + 1 : 0;
    if (!Cmd_FairLockOnline() || away > 30)
        servers = -1;
    if (!Cmd_FairLockOnline())
        ;
    else if (seen >= 0 && scene->rain_choice >= 0 && scene->rain_choice != seen &&
             scene->rain_choice != etl_rain->integer) {
        if (!scene->menu_up)
            servers = scene->rain_choice;
        if (scene->rain_choice == servers) {
            seen = scene->rain_choice;
            return;
        }
    }
    if (scene->rain_choice < 0) {
        if (seen >= 0)
            etl_rain_push(etl_rain);
        seen = -1;
        return;
    }
    if (seen >= 0 && scene->rain_choice != seen && scene->rain_choice != etl_rain->integer) {
        Com_Printf("ET: \"Rain (RTX):\" %s in its menu: etl_rain %d, saved\n",
                   scene->rain_choice ? "on" : "off", scene->rain_choice);
        Cvar_SetInteger(etl_rain, scene->rain_choice, FROM_CODE);
        CL_WriteConfig();
    }
    seen = scene->rain_choice;
}

/* THE SMOKE'S SWITCH (2026-12-29): "Lit smoke (RTX):" on the same page, under
   GEOLOCATION, bound to the engine's pt_q3_smoke_light - the name of ours, the
   renderer's (VOLUMETRIC SMOKE), so ET's console switches it too. Unlike the
   rain's it is for offline only, so ET's is told what ours is worth NOW, looked
   at every frame: ours offline (whoever set it: the console, the config), 0
   under the fair lock, ours again when the lock ends (CL_ETL_Disconnect, the
   next start; a server left in ET's console alone does not end it: etl_net_open).
   (No ->changed callback: the lock's own sets, FROM_CODE, make none.)
   A change made in ET (not one told by us) is the player's click. Offline it
   becomes ours as a set from a menu: the player's own value, which the lock
   knows as theirs, puts to 0 when they go online and gives back after; archived,
   the config written at once. Online ours is not even asked (Cvar_SetByVar would
   refuse each click with a line in the console): ET's goes back to 0, the menu
   says No again, one line a game says why, and the choice made offline stays
   where the lock keeps it (Cmd_GetFairLockSaved) and in the config. */
#define ETL_SMOKE_LATE  30      // frames ET's may differ from what it was told before it is told again

static struct {
    int     told;       // what ET's has from us, or had from the click we took; -1: tell it
    int     seen;       // ET's in the last scene, -1 none
    int     late;
    bool    said;       // (online) the line in the console
} etl_smoke_menu;

static void etl_smoke_choice_reset(void)
{
    memset(&etl_smoke_menu, 0, sizeof(etl_smoke_menu));
    etl_smoke_menu.told = etl_smoke_menu.seen = -1;
}

static void etl_smoke_choice_frame(void)
{
    const ete_scene_t *scene = etl.api->scene();
    const int theirs = scene ? scene->smoke_choice : -1;
    // under the lock, or it is to start (a frame after ET's network opened, at the first map); not in a
    // build without it with etl_fair_lock 0: there the console switches ours online too, so the menu does
    const bool online = Cmd_FairLockOnline();

    if (!online)
        etl_smoke_menu.said = false;
    if (theirs < 0) {
        if (etl_smoke_menu.seen >= 0)
            etl_smoke_menu.told = -1;   // it lost its cvars (cvar_restart)
    } else if (etl_smoke_menu.seen >= 0 && theirs != etl_smoke_menu.seen && theirs != etl_smoke_menu.told) {
        etl_smoke_menu.told = theirs;
        if (online) {
            if (!etl_smoke_menu.said)
                Com_Printf("ET: \"Lit smoke (RTX):\" is for offline play: not changed online, your own choice is kept\n");
            etl_smoke_menu.said = true;
        } else if (theirs != (etl_smoke_cv->value > 0.f)) {
            Cvar_SetByVar(etl_smoke_cv, theirs ? "1" : "0", FROM_MENU);
            if (theirs == (etl_smoke_cv->value > 0.f)) {    // (a map's cfg may hold it)
                Com_Printf("ET: \"Lit smoke (RTX):\" %s in its menu: pt_q3_smoke_light %d, saved\n",
                           theirs ? "on" : "off", theirs);
                CL_WriteConfig();
            }
        }
    }
    // told, but ET's is another still (a click in the very frame that took it, a start that dropped it): again
    if (theirs == etl_smoke_menu.told)
        etl_smoke_menu.late = 0;
    else if (++etl_smoke_menu.late > ETL_SMOKE_LATE)
        etl_smoke_menu.told = -1;
    etl_smoke_menu.seen = theirs;

    const int ours = !online && etl_smoke_cv->value > 0.f;
    if (ours != etl_smoke_menu.told) {
        etl.api->command(va("set pt_q3_smoke_light %d", ours));
        etl_smoke_menu.told = ours;
        etl_smoke_menu.late = 0;
    }
}

/* ONLINE, ET STARTS IN LEGACY (online47 + online49; vps45 fix 1, online47 review N1).
   A player's first ever online start, with an empty ET home: ET in etl_fs_game
   (legacy_eg) finds no pk3 of that mod to take its ui from ("FS_CL_ExtractFromPakFile:
   failed to read 'ui.mp.x86_64.so'"), and does not start at all. The same when a first
   join was cut off (quit, link lost) after the server's first pk3 and before the one
   holding the mod's ui: a pk3 is there, the ui is not. Stock's etl.x86_64 starts in
   legacy on EVERY join and lets the server switch it (its systeminfo's fs_game, after
   the download, if any). So does ours now, online, whenever etl_fs_game names another
   mod - whatever is in <ET home>/<mod>: ET takes its own ui from the install's legacy
   pk3, joins, downloads what is missing into <ET home>/<mod> and goes to the server's
   mod as stock does. fs_et_home_mod keys on etl_fs_game, not ET's fs_game, so the
   server's pk3s are drawn as before. Offline: etl_fs_game as given. */
static const char *etl_start_game(bool online)
{
    const char *mod = etl_fs_game->string;

    if (!online || !*mod || !Q_stricmp(mod, "legacy") || !Q_stricmp(mod, "etmain"))
        return mod;
    Com_Printf("ET: online: ET starts in legacy, as stock does, and the server switches it to %s (its pk3s downloaded "
               "into %s/%s if missing)\n", mod, etl_home_path, mod);
    return "legacy";
}

// why the engine did not start (etl_start false), for the screen online (CL_ETL_MapLoaded)
static char etl_start_why[MAX_STRING_CHARS];

static bool etl_start(const char *map)
{
    char    path[MAX_OSPATH], omni[MAX_OSPATH];
    void    *entry;

    Q_strlcpy(etl_start_why, "its engine stopped earlier in this session", sizeof(etl_start_why));
    if (etl.state == ETL_DEAD)
        return false;

    if (Q_snprintf(path, sizeof(path), "%s/%s/etlengine" LIBSUFFIX, sys_basedir->string,
                   etl_engine_dir->string) >= sizeof(path))
        return false;
    entry = Sys_LoadLibrary(path, ETE_GET_API_NAME, &etl.library);
    if (!entry) {
        Q_snprintf(etl_start_why, sizeof(etl_start_why), "cannot load %s", path);
        Com_EPrintf("ET: cannot load %s\n", path);
        etl.state = ETL_DEAD;
        return false;
    }

    Q_strlcpy(etl_base_path, sys_basedir->string, sizeof(etl_base_path));
    Q_snprintf(etl_home_path, sizeof(etl_home_path), "%s/%s/etlhome", sys_basedir->string, etl_engine_dir->string);
    Q_snprintf(omni, sizeof(omni), "%s/omni-bot", etl_home_path);
    /* ONLINE (etl_connect; Step 7): ET's network on, joining that server - its
       map, its bots. ET's socket is net_port 27990 and up, never 27960, which
       the player's own etl.exe holds. Not online: no socket at all, a devmap
       over the loopback. */
    const bool online = etl_connect->string[0] != 0;
    if (etl_bots->integer > 0 && !online)
        etl_omni_bot_counts(omni, etl_bots->integer);
    /* OUR OWN LOCAL SERVER (etl_local_server): a local game's server started
       first, ET's client joins it; not started or not ours: in our process */
    etl_own.wanted = !online && etl_local_server->integer > 0;
    etl_own.restarts = 0;
    if (etl_own.wanted && !etl_own_start(map))
        etl_own.wanted = false;
    const bool own = etl_own.wanted;

    memset(&etl_import, 0, sizeof(etl_import));
    etl_import.api_version = ETE_API_VERSION;
    etl_import.base_path = etl_base_path;
    etl_import.home_path = etl_home_path;
    etl_import.print = etl_print;

    etl.api = ((ete_get_api_t)entry)(&etl_import);
    if (!etl.api) {
        Q_snprintf(etl_start_why, sizeof(etl_start_why), "%s is not API version %d", path, ETE_API_VERSION);
        Com_EPrintf("ET: %s is not API version %d\n", path, ETE_API_VERSION);
        Sys_FreeLibrary(etl.library);
        etl.library = NULL;
        etl.state = ETL_DEAD;
        return false;
    }

    // its screen as ours, so its views have our shape
    char sw[16], sh[16];
    etl.screen_w = max(r_config.width, 320);
    etl.screen_h = max(r_config.height, 240);
    Q_snprintf(sw, sizeof(sw), "%d", etl.screen_w);
    Q_snprintf(sh, sizeof(sh), "%d", etl.screen_h);

    const bool bots = etl_bots->integer > 0 && !online;
    // room for the bots: ET's 20 players held 13 of 24 (Step 7, 2026-12-11)
    char maxclients[16];
    Q_snprintf(maxclients, sizeof(maxclients), "%d", max(20, min(etl_bots->integer + 4, 64)));
    char rain_skip[MAX_STRING_CHARS], rain_atm[ETE_RAIN_ATMOSPHERE_MAX + 1];
    etl_rain_skip_value(rain_skip, sizeof(rain_skip));
    etl_rain_atmosphere_value(rain_atm, sizeof(rain_atm));
    const char *argv[72];
    int argc = 0;
#define ARG3(a, b, c)   (argv[argc++] = (a), argv[argc++] = (b), argv[argc++] = (c))
    const char *et_game = etl_start_game(online);
    ARG3("+set", "fs_game", et_game);
    ARG3("+set", "s_initsound", etl_sound->integer ? "1" : "0");
    ARG3("+set", "net_enabled", online || own ? "1" : "0");
    char port[16];      // (argv's strings live until init below)
    if (own) {
        // its socket on 127.0.0.1 only, at a port nobody holds (two games on one machine)
        Q_snprintf(port, sizeof(port), "%d", etl_own_free_port());
        ARG3("+set", "net_ip", "127.0.0.1");
        ARG3("+set", "net_port", port);
        ARG3("+set", "com_motd", "0");
        ARG3("+set", "password", etl_own.password);
        ARG3("+set", "rconPassword", etl_own.rcon);
        ARG3("+set", "rconAddress", etl_own.addr);
    } else if (online) {
        Q_snprintf(port, sizeof(port), "%d", etl_net_port->integer > 0 && etl_net_port->integer < 65536 ? etl_net_port->integer : 27990);
        ARG3("+set", "net_port", port);
        ARG3("+set", "com_motd", "0");     // no message-of-the-day request to etlegacy.com
        if (etl_password->string[0])
            ARG3("+set", "password", etl_password->string);
    }
    ARG3("+set", "r_customwidth", sw);
    ARG3("+set", "r_customheight", sh);
    ARG3("+set", "omnibot_enable", bots ? "1" : "0");
    if (bots)
        ARG3("+set", "omnibot_path", omni);
    ARG3("+set", "sv_maxclients", maxclients);
    /* We pace the frames. Com_Frame sleeps until 1/com_maxfps has passed, and
       its default of 125 made a faster screen show the same ET frame twice
       (about 19 times a second at 144 Hz). 500 is the most ET accepts. */
    ARG3("+set", "com_maxfps", "500");
    ARG3("+set", "etl_rain", etl_rain->integer ? "1" : "0");     // RAIN
    ARG3("+set", "etl_rain_skip", rain_skip);
    if (strcmp(rain_atm, ETE_RAIN_ATMOSPHERE))
        ARG3("+set", "etl_rain_atmosphere", rain_atm);     // the default is the engine's own
#undef ARG3
    if (online || own) {
        argv[argc++] = "+connect";
        argv[argc++] = own ? etl_own.addr : etl_connect->string;
    } else {
        argv[argc++] = etl_devmap->integer ? "+devmap" : "+map";
        argv[argc++] = map;
    }

    if (own)
        Com_Printf("ET: starting the engine (%s), joining our own server on %s, map %s\n", et_game,
                   etl_own.addr, map);
    else if (online)
        Com_Printf("ET: starting the engine (%s), joining a server\n", et_game);
    else
        Com_Printf("ET: starting the engine (%s), map %s\n", et_game, map);
    int result = etl.api->init(argc, argv);
    if (result != ETE_RUNNING) {
        // (its first line, ET's colour codes out: the rest - "Make sure ^2ui.mp..." - stays in the console)
        size_t n = 0;
        for (const char *e = etl.api->error(); *e && *e != '\n' && *e != '\r' && n < sizeof(etl_start_why) - 1; e++) {
            if (e[0] == '^' && e[1]) {
                e++;
                continue;
            }
            etl_start_why[n++] = *e;
        }
        while (n && etl_start_why[n - 1] == ' ')
            n--;
        etl_start_why[n] = 0;
        if (!etl_start_why[0])
            Q_strlcpy(etl_start_why, "its engine stopped while starting", sizeof(etl_start_why));
        Com_EPrintf("ET: the engine did not start: %s\n", etl.api->error());
        etl.state = ETL_DEAD;
        etl_own_stop("ET's engine did not start");
        return false;
    }

    etl.state = ETL_RUNNING;
    etl_fav_sent = false;   // (the new engine: etl_favorites_frame tells it)
    etl_smoke_choice_reset();   // (... and etl_smoke_choice_frame)
    return true;
}

// its map's first moments: the bots, the limbo menu closed (a local client
// starts in it, the camera on the limbo panel)
static void etl_map_started(void)
{
    etl.start_ms = cls.realtime;
    etl.script_next = 0;
    etl.script_game_ms = 0;
    etl.have_view = false;
    etl.have_clock = false;
    etl.rain = false;
}

static qhandle_t etl_pic(int shader, const char *name, int *flags, int *index_out);
static void etl_load_hold_run(void);
static cvar_t *etl_restart_keep;    // 1: a renderer restart on the map ET plays keeps its view and asks for its 2D pictures at once - see below

/* THE SAME MAP LOADED AGAIN WHILE ET PLAYS IT (vid_restart; 2026-12-21).
   CL_RestartRefresh takes the renderer down and up and loads our world again
   (CL_PrepRefresh), which ends here; ET's engine is not told - its game, its
   clock and its menus carry on. Every handle here was the old renderer's and
   is dropped (etl_clear_models). But this also did what a map's START does:
   the view forgotten (have_view), and the first frame - CL_PrepRefresh's own
   SCR_UpdateScreen, right after this - was drawn from OUR camera with no ET
   model in it (no gun); and ET's 2D pictures were asked for again in that
   frame's 2D, after the frame's start had made the textures, so every one of
   them was the invalid texture: magenta squares where ET's menu, its logo and
   crosshair were, the last picture on screen until the next frame was shown
   (play check 2026-12-21, sess_on c_01-c_04: four shots, taken one a frame
   after the restart, all that frame). And its etl_script started over.

   etl_restart_keep 1 (default): the view, the clock of etl_script and the
   limbo timers are kept, and the 2D pictures ET drew last are asked for here,
   before that frame starts, so the frame makes their textures as it begins.
   0: as before. */
static void etl_reload_same_map(void)
{
    const ete_scene_t *scene = etl.api->scene();

    for (int i = 0; scene && i < scene->num_draw2d; i++) {
        int flags, index;
        etl_pic(scene->draw2d[i].shader, scene->draw2d[i].shader_name, &flags, &index);
    }
    etl.active = true;
}

static bool etl_clip_build(void);

void CL_ETL_MapLoaded(void)
{
    const char *name;
    const bool was_active = etl.active && etl.state == ETL_RUNNING;

    etl_clear_models();
    etl.active = false;
    // (online now, files from the install: the renderer has restarted; ours' map is read again next, etl_follow_world)
    if (etl.world_reload_armed) {
        etl.world_reload_armed = false;
        etl.world_reload = true;
    }
    /* (clip35) etl_decals_clip's grid of the world's faces made with the map (in its load), not at the map's
       first mark - that frame took 14-44 ms longer (glass33's review). Turned on later in play: at the next mark */
    if (etl_decals_clip->integer > 0 && cl.bsp && cl.bsp->q3 && cl.bsp->et)
        etl_clip_build();

    // our world loaded again under the map ET plays (vid_restart): not a new start
    if (was_active && etl_restart_keep->integer && !etl.following[0] && etl_game->integer &&
        cl.bsp && cl.bsp->et && !Q_strncasecmp(cl.mapname, "et/", 3) && !Q_stricmp(cl.mapname + 3, etl.map)) {
        etl_reload_same_map();
        return;
    }

    if (!cl.bsp || !cl.bsp->et || Q_strncasecmp(cl.mapname, "et/", 3)) {
        if (etl.state == ETL_RUNNING)
            etl.api->command("disconnect");
        etl_own_stop("not an ET map");
        return;
    }
    if (!etl_game->integer)
        return;

    name = cl.mapname + 3;
    // the map ET's game went to by itself (etl_follow_world): it is there
    if (etl.state == ETL_RUNNING && etl.following[0] && !Q_stricmp(name, etl.following)) {
        etl.following[0] = 0;
        Q_strlcpy(etl.map, name, sizeof(etl.map));
        if (etl_own.up) {
            Q_strlcpy(etl_own.map, name, sizeof(etl_own.map));     // (where it starts again, should it stop)
            etl_own.rejoins = 0;
        }
        etl.active = true;
        etl.have_view = false;
        etl.have_clock = false;
        etl.hold_old_world = -1;    // it is there already
        etl.refused_menu = false;
        if (etl_load_hold->integer > 0)
            etl_load_hold_run();
        return;
    }
    etl.following[0] = 0;
    etl.hold_old_world = -1;
    etl.refused_menu = false;
    if (etl.state == ETL_OFF || (etl.state == ETL_DEAD && etl_connect->string[0])) {
        if (!etl_start(name)) {
            /* ONLINE AND ET DID NOT START (online47; vps45 fix 2): ours played the
               map on as a Quake II level - a Quake II gun on the ET map, no word of
               why, the server never joined. Now the reason on the screen (client
               main.c CL_MapLoadFailed: the console down, the box in the middle) and
               ours back at no game; never that level. Offline: as before. */
            if (etl_connect->string[0]) {
                char map_name[MAX_QPATH + 8], why[MAX_STRING_CHARS + 128];
                Q_snprintf(map_name, sizeof(map_name), "et/%s", name);
                Q_snprintf(why, sizeof(why), "Enemy Territory did not start (%s), so %s is not joined", etl_start_why,
                           etl_connect->string);
                CL_MapLoadFailed(map_name, why, true);
                Com_Error(ERR_DROP, "ET did not start: %s", etl_start_why);
            }
            return;
        }
    } else if (etl.state == ETL_RUNNING) {
        // (online the server says the map: ours follows it, etl_follow_world)
        if (Q_stricmp(name, etl.map) && !etl_connect->string[0]) {
            char cmd[MAX_QPATH + 16];
            Q_snprintf(cmd, sizeof(cmd), "%s %s", etl_devmap->integer ? "devmap" : "map", name);
            // the world it has now is not the one asked for, even if it is this map (etl_hold_ready)
            const ete_scene_t *scene = etl.api->scene();
            etl.hold_old_world = scene ? scene->world_serial : -1;
            /* OUR OWN LOCAL SERVER: started on the new map (ET's devmap restarts its
               server in our process the same way) and joined again; if it will
               not start, the map is played in our process (devmap, as before) */
            if (etl_own.wanted) {
                etl_own_stop("ours goes to another map");
                etl_own.restarts = 0;
                if (etl_own_start(name))
                    etl_own_join();
                else
                    etl.api->command(cmd);
            } else {
                etl.api->command(cmd);
            }
            // the map ET's game is leaving, not to be followed back to (etl_follow_world)
            const char *old = etl.map[0] ? etl.map : etl.left_map;
            etl.stale_world[0] = 0;
            if (etl_follow_wait->integer > 0 && old[0] && Q_stricmp(old, name)) {
                Q_strlcpy(etl.stale_world, old, sizeof(etl.stale_world));
                etl.stale_since = cls.realtime;
                etl.stale_noted = false;
            }
        }
    } else {
        return;
    }

    Q_strlcpy(etl.map, name, sizeof(etl.map));
    etl.active = true;
    etl_map_started();
    if (etl_load_hold->integer > 0)
        etl_load_hold_run();
}

void CL_ETL_Disconnect(void)
{
    if (etl.following[0])
        return;     // ours is changing map to follow ET's game
    if (etl.state == ETL_RUNNING && etl.active)
        etl.api->command("disconnect");
    // (ET's "disconnect" ends the server in our process too)
    etl_own_stop("ours disconnected");
    etl.active = false;
    if (etl.map[0])
        Q_strlcpy(etl.left_map, etl.map, sizeof(etl.left_map));
    etl.map[0] = 0;
    etl_clear_models();
    Cmd_HoldMapCvars(false);    // (FAIR PLAY, CL_ETL_Frame)
    Cmd_FairLock(false);
}

void CL_ETL_Shutdown(void)
{
    etl_stop("Quake II is quitting");
}

static bool etl_hold_ready(const ete_scene_t *scene);

/* etl_script: the commands now due.
   AFTER ET'S GAME IS UP (etl_script_after_game 1; fixes/egplay38 d, eg39). The
   clock starts at ours' map start, and a local game's ET is on the map by then
   (the load hold). Online, a first join downloads the server's pk3 first and
   ET's cgame comes up seconds later: game.sh's "1 cg_atmosphericEffects 1"
   ran before it and ET said "unknown cmd cg_atmosphericEffects" (the cgame
   registers its cvars), so the setting was lost. 1 = the clock starts when ET's
   game first shows this map (its cgame up: a view of the world ours has); no
   item runs before. 0 = from ours' map start, as before. */
static void etl_run_script(void)
{
    const char *s = etl_script->string;
    unsigned start = etl.start_ms;
    int n = 0;

    if (etl_script_after_game->integer > 0 && *s) {
        if (!etl.script_game_ms) {
            if (!etl_hold_ready(etl.api->scene()))
                return;
            etl.script_game_ms = cls.realtime ? cls.realtime : 1;
            Com_Printf("ET: its game shows %s after %.1f s: etl_script's clock starts\n", etl.map,
                       (cls.realtime - etl.start_ms) * 0.001f);
        }
        start = etl.script_game_ms;
    }
    const float t = (cls.realtime - start) * 0.001f;

    while (*s) {
        char item[MAX_STRING_CHARS];
        const char *bar = strchr(s, '|');
        size_t len = bar ? (size_t)(bar - s) : strlen(s);

        if (len >= sizeof(item))
            len = sizeof(item) - 1;
        memcpy(item, s, len);
        item[len] = 0;
        s += bar ? len + 1 : len;

        char *cmd;
        const float at = strtof(item, &cmd);
        while (*cmd == ' ')
            cmd++;
        if (n++ < etl.script_next)
            continue;
        if (t < at)
            break;
        etl.script_next = n;
        if (!*cmd)
            continue;
        Com_Printf("ET: at %.1f s: %s\n", t, cmd);
        if (cmd[0] == '!') {
            Cbuf_AddText(&cmd_buffer, cmd + 1);
            Cbuf_AddText(&cmd_buffer, "\n");
        } else {
            etl_command_to_game(cmd);
        }
    }
}

static bool etl_has_input(void);
static void etl_release_keys(void);
static void etl_2d_preload_new(void);
static void etl_model_preload_new(void);
static bool etl_world_check(void);

/* ET's game went to another map by itself (the next one of its campaign or
   rotation, one picked in its menus): ours follows, and the engine is left
   as it is (CL_ETL_MapLoaded, CL_ETL_Disconnect).
   NOT BACK TO THE MAP IT IS LEAVING (etl_follow_wait 1; review_day/fixes/preload15,
   2026-12-22). A map change of ours ("map et/etl_warbell" on oasis) asks ET's game
   for the new map (CL_ETL_MapLoaded), but until ET's client has loaded it, the
   scene still names the world it had: oasis. That was taken for ET's game going
   to oasis by itself, and ours loaded oasis again, then etl_warbell once more
   when ET got there - THREE maps loaded for one change (fixes/play14 session.log
   SpawnServer warbell / oasis / warbell, goldrush / warbell / goldrush): the
   two extra loads cost 7.3 + 18.3 s on the change to etl_warbell there. 1 =
   the map ours asked ET to leave is not followed while ET's scene still names it
   (60 s at most), only a map other than that one. 0 = as before. */
static void etl_follow_world(void)
{
    const ete_scene_t *scene = etl.api->scene();
    char name[MAX_QPATH];

    if (etl.following[0] && cls.realtime - etl.following_since > 30000) {
        Com_EPrintf("ET: our map et/%s did not load; not following\n", etl.following);
        etl.following[0] = 0;
    }
    if (!scene || !scene->world || !scene->world[0] || etl.following[0] || !etl.map[0])
        return;
    /* etl_load_hold: after a load ET would not make (etl_load_hold_run) its client
       is at its menu, drawing no view, and its scene still names the map it had
       before. That was followed, and ours loaded that map again for nothing, then
       held for ET to be on it (fixes/hold19 base_refuse: 60 s more). Not while it
       draws no view (its world_serial is no guide: it changed after the drop,
       h3_refuse). A view of a world is followed as ever; any other time this is
       as before (h2 asked for a view always: the follow then came one frame
       later, on a frame that drew ET's new map in ours' old one - a crash on the
       campaign's next map, h2_campaign). */
    if (etl.refused_menu && scene->num_views < 1)
        return;
    const char *base = scene->world;
    if (!Q_strncasecmp(base, "maps/", 5))
        base += 5;
    COM_StripExtension(name, base, sizeof(name));
    if (!name[0])
        return;
    if (etl.stale_world[0]) {
        if (!Q_stricmp(name, etl.stale_world) && cls.realtime - etl.stale_since < 60000) {
            if (!etl.stale_noted)
                Com_Printf("ET: its game is still on %s, the map ours asked it to leave: not followed (etl_follow_wait)\n", name);
            etl.stale_noted = true;
            return;
        }
        if (etl_show->integer)
            Com_Printf("ET: its game is off %s after %u ms (now %s)\n", etl.stale_world, cls.realtime - etl.stale_since, name);
        etl.stale_world[0] = 0;
    }
    if (!Q_stricmp(name, etl.map) && !etl.world_reload)
        return;
    if (etl.world_reload)
        Com_Printf("ET: our map et/%s loaded again, from the install's files (online)\n", name);
    etl.world_reload = false;
    Com_Printf("ET: its game went to %s: following it\n", name);
    Q_strlcpy(etl.following, name, sizeof(etl.following));
    etl.following_since = cls.realtime;
    Cbuf_AddText(&cmd_buffer, va("map et/%s\n", name));
}

/* THE PLAYER'S OWN SERVERS IN ET'S SERVER BROWSER (etl_favorites; 2026-12-26).
   A test server that does not report to the master is not in the browser's
   Internet list; reached only by CONNECT TO IP. etl_favorites "host:port ..."
   puts each one in ET's own Favourites (its engine's LAN_AddServer: the list
   the browser shows and the profile's etl.db rows - every profile, no address
   twice), where ET's browser asks it for its name, map and players like any
   other. etl_password_file names a file whose first line is their join
   password; the engine reads it itself (never console text, never printed)
   and sets ET's "password" only while it connects to one of these addresses -
   connecting anywhere else that password is taken away. Sent to the engine
   once it runs, and again when either cvar changes (sys/etl_fav.c). An older
   engine without the command only prints "unknown command". "" = nothing. */
static void etl_favorites_frame(void)
{
    if (etl_fav_sent && !etl_favorites->modified && !etl_password_file->modified)
        return;
    const bool first = !etl_fav_sent;
    etl_fav_sent = true;
    etl_favorites->modified = qfalse;
    etl_password_file->modified = qfalse;
    if (first && !etl_favorites->string[0])
        return;     // (emptied later, the engine is told: it forgets the list and the password)
    if (strchr(etl_favorites->string, '"') || strchr(etl_password_file->string, '"')
        || strpbrk(etl_favorites->string, ";\n\r") || strpbrk(etl_password_file->string, ";\n\r")) {
        Com_WPrintf("ET: etl_favorites / etl_password_file cannot carry a quote, ';' or a line end: not sent\n");
        return;
    }
    etl.api->command(va("ete_favorites \"%s\" \"%s\"\n", etl_favorites->string, etl_password_file->string));
}

void CL_ETL_Frame(void)
{
    /* FAIR PLAY (common/cmd.c Cmd_HoldMapCvars; Step 7): a game without cheats -
       "map", and every online game - holds the render cvars maps/et.cfg sets,
       as a server holds the game's own by sv_cvar. devmap is for testing.
       Online whatever etl_fair_play and etl_devmap say: CL_ETL_Online, as the
       lock below - a server joined from ET's own console (etl_local_server 1:
       its network is on) sets no etl_connect, and that alone was asked here
       until 2026-12-29 (fixes/fairlock_late). While the lock is on
       Cmd_MapCvarHeld holds them by itself, from the map's load on. */
    Cmd_HoldMapCvars(CL_ETL_Active() && (CL_ETL_Online() || etl_fair_play->integer >= 2
        || (etl_fair_play->integer == 1 && !etl_devmap->integer)));
    /* and online only, the rest of the picture (common/cmd.c Cmd_FairLock): every
       picture cvar not named free held at its default; the player's own values back
       when the game is left (CL_ETL_Disconnect). It starts with the map's registration
       (Cmd_FairLockMapStart), before its cfgs, bake and lamps; here only if ET went
       online during a map ours loaded offline - that world is loaded once more, under
       the lock, so what was read at its load is the default too. Offline nothing changes. */
    cvar_player_depth = 0;  // (no cvar is being set here: common/cvar.c)
    /* ONLINE: THE INSTALL'S FILES ONLY (user 2026-12-24; common/files.c
       FS_SetOnlineInstall). Gone online during a session that had read files from
       outside the install (a texture, a script... in the home folder): what they
       made is read again - the shader scripts (Q3Shader_Forget), every map's file
       (BSP_Forget) and ours' map with it (etl.world_reload: followed again though
       ET's game is on it), and the renderer's pictures, materials, models and
       shaders (vid_restart). A session with none read pays nothing. */
    const unsigned stale = Cmd_FairLockFiles();
    bool restart = false;
    if (stale && FS_OnlineInstall()) {
        Com_Printf("etl_fair_lock: %u files were read from outside the install before going online: the shader scripts, "
                   "the map and the renderer's files are read again from the install\n", stale);
        Q3Shader_Forget();
        BSP_Forget();
        etl.world_reload_armed = etl.map[0] != 0;
        Cbuf_AddText(&cmd_buffer, "vid_restart\n");
        restart = true;
    }
    if (!etl_fair_lock_wanted()) {
        Cmd_FairLock(false);
    } else if (CL_ETL_Active() && !Cmd_FairLocked()) {
        Cmd_FairLock(true);
        if (!Cmd_FairLockMapLocked() && !restart) {
            Com_Printf("etl_fair_lock: online during a map loaded offline - loading it again under the lock\n");
            Cbuf_AddText(&cmd_buffer, "vid_restart\n");
        }
    }
    Cmd_FairLockFrame();
    etl_rw_frame();

    etl_own_frame();
    if (!CL_ETL_Active())
        return;

    etl_favorites_frame();
    etl_run_script();
    if (!etl_has_input())
        etl_release_keys();

    LAT_Mark(LAT_ETL0);
    int result = etl.api->frame();
    LAT_Mark(LAT_ETL1);
    if (result != ETE_RUNNING) {
        if (result == ETE_FATAL)
            Com_EPrintf("ET: the engine stopped: %s\n", etl.api->error());
        else
            Com_Printf("ET: the engine quit\n");
        etl.state = ETL_DEAD;
        etl.active = false;
        // its menu's Exit (or a fatal error): this map is over too - it
        // cannot be started again in this run (etlengine.h)
        if (etl_draw2d->integer)
            Cbuf_AddText(&cmd_buffer, "disconnect\n");
        return;
    }
    etl_paks_poll();
    etl_rain_choice_frame();
    etl_smoke_choice_frame();
    etl_follow_world();
    etl_own_watch_join();
    if (etl.draw_models && etl_show->integer)
        Com_Printf("ET: %u models asked for while drawing, %.1f ms\n", etl.draw_models, etl.draw_models_us / 1000.0);
    etl.draw_models = etl.draw_models_us = 0;
    // the 2D pictures of shaders ET registered in this frame, before our frame
    // starts (R_BeginFrame makes their textures): on the GPU when first drawn
    if (CL_ETL_Active()) {
        etl_2d_preload_new();
        etl_model_preload_new();
    }
}

/*
===============================================================================

INPUT (API version 3)

While ET's game plays and the game has the keys (no menu or console of ours),
every key and the mouse go down to it, as Doom 3's do (doom3.c): ET binds
them with its own config. Kept ours: Escape (our menu), the console key and
keys bound here to screenshot or pause. A held key is let go when the input
goes elsewhere.

===============================================================================
*/

static bool etl_has_input(void)
{
    return CL_ETL_Active() && etl.api->input && etl_input->integer &&
           cls.key_dest == KEY_GAME && cls.state == ca_active;
}

// our key as the interface's (etlengine.h ETE_K_*), 0 none
static int etl_key_code(unsigned key)
{
    if (key >= 'A' && key <= 'Z')
        return key + ('a' - 'A');
    if (key > K_SPACE && key < K_DEL)
        return key;
    switch (key) {
    case K_TAB:         return ETE_K_TAB;
    case K_ENTER:       return ETE_K_ENTER;
    case K_ESCAPE:      return ETE_K_ESCAPE;
    case K_SPACE:       return ETE_K_SPACE;
    case K_BACKSPACE:   return ETE_K_BACKSPACE;
    case K_PAUSE:       return ETE_K_PAUSE;
    case K_DEL:         return ETE_K_DEL;
    case K_UPARROW:     return ETE_K_UPARROW;
    case K_DOWNARROW:   return ETE_K_DOWNARROW;
    case K_LEFTARROW:   return ETE_K_LEFTARROW;
    case K_RIGHTARROW:  return ETE_K_RIGHTARROW;
    case K_ALT:         return ETE_K_ALT;
    case K_CTRL:        return ETE_K_CTRL;
    case K_SHIFT:       return ETE_K_SHIFT;
    case K_INS:         return ETE_K_INS;
    case K_PGDN:        return ETE_K_PGDN;
    case K_PGUP:        return ETE_K_PGUP;
    case K_HOME:        return ETE_K_HOME;
    case K_END:         return ETE_K_END;
    case K_CAPSLOCK:    return ETE_K_CAPSLOCK;
    case K_KP_HOME:     return ETE_K_KP_HOME;
    case K_KP_UPARROW:  return ETE_K_KP_UPARROW;
    case K_KP_PGUP:     return ETE_K_KP_PGUP;
    case K_KP_LEFTARROW: return ETE_K_KP_LEFTARROW;
    case K_KP_5:        return ETE_K_KP_5;
    case K_KP_RIGHTARROW: return ETE_K_KP_RIGHTARROW;
    case K_KP_END:      return ETE_K_KP_END;
    case K_KP_DOWNARROW: return ETE_K_KP_DOWNARROW;
    case K_KP_PGDN:     return ETE_K_KP_PGDN;
    case K_KP_ENTER:    return ETE_K_KP_ENTER;
    case K_KP_INS:      return ETE_K_KP_INS;
    case K_KP_DEL:      return ETE_K_KP_DEL;
    case K_KP_SLASH:    return ETE_K_KP_SLASH;
    case K_KP_MINUS:    return ETE_K_KP_MINUS;
    case K_KP_PLUS:     return ETE_K_KP_PLUS;
    case K_KP_MULTIPLY: return ETE_K_KP_STAR;
    case K_MOUSE1:      return ETE_K_MOUSE1;
    case K_MOUSE2:      return ETE_K_MOUSE2;
    case K_MOUSE3:      return ETE_K_MOUSE3;
    case K_MOUSE4:      return ETE_K_MOUSE4;
    case K_MOUSE5:      return ETE_K_MOUSE5;
    case K_MWHEELDOWN:  return ETE_K_MWHEELDOWN;
    case K_MWHEELUP:    return ETE_K_MWHEELUP;
    default:
        break;
    }
    if (key >= K_F1 && key <= K_F12)
        return ETE_K_F1 + (key - K_F1);
    return 0;
}

static void etl_send_key(unsigned key, bool down)
{
    // the system auto-repeats a held key: the game wants one press
    if (down == (bool)etl.held[key & 255])
        return;

    int code = etl_key_code(key);
    if (!code)
        return;
    ete_input_t in = { ETE_INPUT_KEY, code, down ? 1 : 0 };
    etl.api->input(&in);
    etl.held[key & 255] = down;
    if (down) {
        etl.any_held = true;
        /* a typed character too, for its menus, chat and console - as ET's own
           input sends them (sdl_input.c): a shifted key as the character it
           types (keys.c keyshift: ':' '_' '"' '?' '!', not ';' '-' '\'' '/' '1' -
           "Connect to IP" took 185.250.36.194:27974 as ...194;27974, which ET runs
           as two commands: a join to port 27960; soak52), Backspace as ^H (its
           edit fields and chat delete on that character, not on the key: they
           could not delete at all), Ctrl+letter as its control character (^V
           pastes, ^A/^E go to the start/end). */
        int typed = 0;
        if (code == ETE_K_BACKSPACE)
            typed = 'h' & 31;
        else if (code >= 'a' && code <= 'z' && Key_IsDown(K_CTRL))
            typed = code & 31;
        else if (code >= 32 && code < 127)
            typed = Key_IsDown(K_SHIFT) ? Key_ShiftChar(code) : code;
        if (typed) {
            ete_input_t ch = { ETE_INPUT_CHAR, typed };
            etl.api->input(&ch);
        }
    }
}

// let go of every key passed down (the input is going elsewhere)
static void etl_release_keys(void)
{
    if (!etl.any_held || etl.state != ETL_RUNNING || !etl.api->input)
        return;
    for (int k = 0; k < 256; k++) {
        if (!etl.held[k])
            continue;
        int code = etl_key_code(k);
        if (code) {
            ete_input_t in = { ETE_INPUT_KEY, code, 0 };
            etl.api->input(&in);
        }
        etl.held[k] = 0;
    }
    etl.any_held = false;
}

// a key while the game has the input (Key_Event): true if ET took it
bool CL_ETL_KeyEvent(unsigned key, bool down)
{
    if (!etl_has_input())
        return false;
    if (key >= K_LALT && key <= K_RSHIFT)   // the system sends K_SHIFT alongside
        return true;
    if (key == K_ESCAPE)
        return CL_ETL_Escape(down);    // its while its 2D is drawn

    const char *bind = Key_GetBindingForKey(key);
    if (bind && (!Q_strncasecmp(bind, "screenshot", 10) || !Q_strncasecmp(bind, "toggleconsole", 13) ||
                 !Q_stricmp(bind, "pause")))
        return false;

    LAT_Input('k');
    etl_send_key(key, down);
    return true;
}

// Escape, while ET draws its own 2D (its menus are then seen)
bool CL_ETL_Escape(bool down)
{
    if (!etl_has_input() || !etl_draw2d->integer)
        return false;
    etl_send_key(K_ESCAPE, down);
    return true;
}

// the mouse while the game has the input (CL_MouseMove): raw counts, ET
// applies its own sensitivity
bool CL_ETL_MouseMove(int dx, int dy)
{
    if (!etl_has_input())
        return false;
    if (dx || dy) {
        LAT_Input('m');
        ete_input_t in = { ETE_INPUT_MOUSE };
        in.dx = dx;
        in.dy = dy;
        etl.api->input(&in);
    }
    return true;
}

// for headless checks: "etl_key <key> <1|0>", "etl_mouse <dx> <dy>", as if
// pressed or moved (the same path as the real ones)
static void CL_ETL_Key_f(void)
{
    int key = Key_StringToKeynum(Cmd_Argv(1));
    if (Cmd_Argc() != 3 || key < 0) {
        Com_Printf("usage: etl_key <key> <1|0>\n");
        return;
    }
    if (!CL_ETL_KeyEvent(key, atoi(Cmd_Argv(2)) != 0))
        Com_Printf("ET's game does not have the input\n");
}

static void CL_ETL_Mouse_f(void)
{
    if (Cmd_Argc() != 3) {
        Com_Printf("usage: etl_mouse <dx> <dy>\n");
        return;
    }
    if (!CL_ETL_MouseMove(atoi(Cmd_Argv(1)), atoi(Cmd_Argv(2))))
        Com_Printf("ET's game does not have the input\n");
}

// a console command to ET's console: "etl <text>"
static void CL_ETL_f(void)
{
    if (etl.state != ETL_RUNNING) {
        Com_Printf("ET's engine is not running\n");
        return;
    }
    etl_command_to_game(Cmd_RawArgs());
}

/*
===============================================================================

ITS SCENE AS OURS

===============================================================================
*/

static void etl_axis_to_angles(const float axis[3][3], vec3_t angles)
{
    vec3_t f, l, u;

    VectorNormalize2(axis[0], f);
    VectorNormalize2(axis[1], l);
    VectorNormalize2(axis[2], u);
    angles[YAW] = RAD2DEG(atan2f(f[1], f[0]));
    float s = -f[2];
    clamp(s, -1.f, 1.f);
    angles[PITCH] = RAD2DEG(asinf(s));
    angles[ROLL] = RAD2DEG(atan2f(l[2], u[2]));
}

/* A MODEL'S OWN AXES. GL1 draws a model through its axes as the game gives
   them (R_RotateForEntity: the rows are the matrix; nonNormalizedAxes only
   changes its lighting and culling), so a squash in them is drawn. Ours made
   angles and one scale of them (the first row's length, and only with
   nonNormalizedAxes) - right for a turned or evenly scaled model, not for one
   squashed along one way: cg_weapons.c CG_AddViewWeapon shortens the Allied
   bazooka's view model to 0.8 along its forward ("so it has bigger distance
   to our crosshair"), and every part on its tags (tube, hands, sight;
   CG_PositionEntityOnTag multiplies the tag's axes by the parent's) inherits
   the squash WITHOUT the flag: we drew them a quarter longer, the tube reaching
   further up the view and nearer the eye than in the game. etl_model_axes 1
   hands such axes over whole (entity_t.has_axis); 0 = as before. */
static bool etl_axes_squashed(const float axis[3][3])
{
    for (int i = 0; i < 3; i++) {
        if (fabsf(DotProduct(axis[i], axis[i]) - 1.0f) > 2e-3f)
            return true;
        if (fabsf(DotProduct(axis[i], axis[(i + 1) % 3])) > 2e-3f)
            return true;
    }
    return false;
}

/* etl_show: each model met with such axes, once a map (and once more for each
   other shape of them): its rows' lengths, the largest dot of two rows, the
   determinant (< 0: mirrored), ET's nonNormalizedAxes flag - which models
   etl_model_axes 1 draws otherwise than 0. */
#define ETL_AXES_SEEN   128
static struct { char name[MAX_QPATH]; int key; } etl_axes_seen[ETL_AXES_SEEN];

static void etl_axes_note(const ete_entity_t *e)
{
    const float (*a)[3] = (const float (*)[3])e->axis;
    vec3_t c;
    float len[3], skew = 0.f;
    const char *name = e->model_name ? e->model_name : "?";

    for (int i = 0; i < 3; i++) {
        len[i] = sqrtf(DotProduct(a[i], a[i]));
        skew = max(skew, fabsf(DotProduct(a[i], a[(i + 1) % 3])));
    }
    CrossProduct(a[1], a[2], c);
    const float det = DotProduct(a[0], c);
    const int key = (int)(len[0] * 50.f + 0.5f) * 10000 + (int)(len[1] * 50.f + 0.5f) * 100
        + (int)(len[2] * 50.f + 0.5f) + (det < 0.f ? 5000000 : 0) + (e->scaled ? 10000000 : 0);
    for (int i = 0; i < etl_num_axes_seen; i++)
        if (etl_axes_seen[i].key == key && !strcmp(etl_axes_seen[i].name, name))
            return;
    if (etl_num_axes_seen >= ETL_AXES_SEEN)
        return;
    Q_strlcpy(etl_axes_seen[etl_num_axes_seen].name, name, MAX_QPATH);
    etl_axes_seen[etl_num_axes_seen++].key = key;
    Com_Printf("ET: own axes: %s, rows %.3f %.3f %.3f, skew %.3f, det %.3f, %s, renderfx 0x%x, %s\n",
               name, len[0], len[1], len[2], skew, det, e->scaled ? "scaled" : "not scaled", e->renderfx,
               etl_model_axes->integer ? "drawn through them" : "drawn as angles + one scale");
}

// (etl.models: what is kept for a model that did not load)
#define ETL_NO_MODEL    INT_MIN

// ET's model (and skin) as one of ours; 0 for none
// a model first asked for as it is drawn (etl_show: counted, its time on the line)
static qhandle_t etl_register_drawn(const char *name)
{
    const uint64_t t0 = Sys_Microseconds();
    const qhandle_t h = R_RegisterModel(name);
    etl.draw_models++;
    etl.draw_models_us += (unsigned)(Sys_Microseconds() - t0);
    return h;
}

static qhandle_t etl_model(const ete_entity_t *e)
{
    const char *name = e->model_name ? e->model_name : "";
    int *slot = NULL;

    if (!name[0] || e->model <= 0)
        return 0;

    if (e->custom_skin > 0 && e->skin_name && e->skin_name[0] && e->model_type != ETE_MODEL_BRUSH) {
        for (int i = 0; i < etl.numskinned; i++)
            if (etl.skinned[i].model == e->model && etl.skinned[i].skin == e->custom_skin)
                return etl.skinned[i].handle;
        char alias[MAX_QPATH];
        qhandle_t h = 0;
        // a body's bind pose is fitted from this pose of the game's (model_mdm.c)
        if (e->model_type == ETE_MODEL_MDM && e->num_bones > 0 && etl_num_joints >= e->num_bones)
            R_ETSetMDMPose(name, (const float (*)[12])etl_joints[etl_num_joints - e->num_bones], e->num_bones);
        if (R_ETSkinnedModel(name, e->skin_name, alias, sizeof(alias)))
            h = etl_register_drawn(alias);
        if (etl.numskinned < ETL_SKINNED_CACHE) {
            etl.skinned[etl.numskinned].model = e->model;
            etl.skinned[etl.numskinned].skin = e->custom_skin;
            etl.skinned[etl.numskinned].handle = h;
            etl.numskinned++;
        }
        if (etl_show->integer > 1)
            Com_Printf("ET: model %s (%d) skin %s (%d) -> %s\n", name, e->model, e->skin_name, e->custom_skin, h ? "drawn" : "not drawn");
        return h;
    }

    /* (A brush model's handle is below 0 - ~ its number, refresh.h - so a model
       that did not load is kept as ETL_NO_MODEL, not as -1: until 2026-12-17
       every one of ET's brush objects - the flak guns, doors, windows, the
       bridges - was taken for one that did not load from its second frame on,
       and drawn only in its first: erdenberg_ga's East Flak88 was not there.) */
    if (e->model < ETL_MODEL_CACHE) {
        slot = &etl.models[e->model];
        if (*slot)
            return *slot != ETL_NO_MODEL ? *slot : 0;
    }
    if (e->model_type == ETE_MODEL_MDM && e->num_bones > 0 && etl_num_joints >= e->num_bones)
        R_ETSetMDMPose(name, (const float (*)[12])etl_joints[etl_num_joints - e->num_bones], e->num_bones);
    qhandle_t h = 0;
    // under shader remaps, an MD3 or MDC as a model of its own (etl_take_remaps)
    if (etl.num_remaps && (e->model_type == ETE_MODEL_MD3 || e->model_type == ETE_MODEL_MDC)) {
        char alias[MAX_QPATH];
        if (R_ETSkinnedModel(name, "", alias, sizeof(alias)))
            h = etl_register_drawn(alias);
        if (etl_show->integer > 1)
            Com_Printf("ET: model %s under %d shader remaps: %s\n", name, etl.num_remaps, h ? alias : "as it is");
    }
    if (!h)
        h = etl_register_drawn(name);
    if (slot)
        *slot = h ? h : ETL_NO_MODEL;
    if (etl_show->integer > 1)
        Com_Printf("ET: model %s -> %s\n", name, h ? "drawn" : "not drawn");
    return h;
}

/* A MODEL'S OWN LIGHT, AS THE GAME GIVES IT (2026-12-11; Step 7 parity).
   Enemy Territory lights a model from the light grid, not from lightmaps
   (renderer tr_light.c R_SetupEntityLightingGrid, R_SetupEntityLighting;
   tr_shade_calc.c RB_CalcDiffuseColor): the eight points round its lighting
   origin, those in walls left out, their ambient and directed light and the
   way it comes; the ambient x r_ambientScale (0.5), and a player more than
   384 units off lifted by 128 x hilightIntensity (cg_players.c), anything
   else with RF_MINLIGHT by 32; then per vertex ambient + directed x how far
   it faces the way, up to 255. The grid's bytes are the compiler's, shifted
   up by r_mapOverBrightBits 2 - r_overBrightBits 0 (tr_bsp.c
   R_ColorShiftLightingBytes, a colour kept when it would clip). Shares of
   full light (255) here; the shader does the facing and the clip
   (asvgf_atrous.comp AN ENEMY TERRITORY MODEL'S OWN LIGHT) and shows the
   model at least that bright. Our traced light on a player came out under
   the game's (goldrush's square: 20 against 29 near, 14 against 31 far,
   where the hilight is whole). The dynamic lights the game adds are traced. */
static void etl_grid_shift(const byte *in, float *out)
{
    int c[3] = { in[0] << 2, in[1] << 2, in[2] << 2 };
    const int peak = max(c[0], max(c[1], c[2]));

    for (int i = 0; i < 3; i++)
        out[i] = (float)(peak > 255 ? c[i] * 255 / peak : c[i]);
}

/* the light grid at `at` as the game reads it (R_SetupEntityLightingGrid):
   ambient and directed light in the compiler's numbers shifted (0-255 a
   channel, before r_ambientScale) and the way it comes, unit; false where the
   map has no grid. CL_ETModelLight's, and the smoke's (VOLUMETRIC SMOKE). */
static bool etl_grid_light(const vec3_t at, vec3_t amb, vec3_t dir, vec3_t way)
{
    const bsp_t *bsp = cl.bsp;

    VectorClear(amb);
    VectorClear(dir);
    VectorSet(way, 0.f, 0.f, 1.f);
    if (!bsp || !bsp->q3_lightgrid)
        return false;

    const int *b = bsp->q3_lightgrid_bounds;
    int pos[3];
    float frac[3];
    for (int i = 0; i < 3; i++) {
        const float v = (at[i] - bsp->q3_lightgrid_origin[i]) / bsp->q3_lightgrid_size[i];
        pos[i] = (int)floorf(v);
        frac[i] = v - pos[i];
        pos[i] = max(0, min(pos[i], b[i] - 1));
    }

    VectorClear(way);
    float total = 0.f;
    for (int i = 0; i < 8; i++) {
        float factor = 1.f;
        int p[3];
        for (int j = 0; j < 3; j++) {
            if (i & (1 << j)) {
                factor *= frac[j];
                p[j] = pos[j] + 1;
            } else {
                factor *= 1.f - frac[j];
                p[j] = pos[j];
            }
        }
        // (the game steps past the grid's last point into the next row's bytes;
        // here such a point is left out)
        if (p[0] >= b[0] || p[1] >= b[1] || p[2] >= b[2])
            continue;
        const byte *g = bsp->q3_lightgrid + 8 * ((size_t)p[0] + (size_t)p[1] * b[0] + (size_t)p[2] * b[0] * b[1]);
        if (!(g[0] + g[1] + g[2]))
            continue;   // in a wall
        float a[3], d[3];
        etl_grid_shift(g, a);
        etl_grid_shift(g + 3, d);
        const float lat = g[7] * (2.0f * (float)M_PI / 256.0f), lng = g[6] * (2.0f * (float)M_PI / 256.0f);
        const vec3_t n = { cosf(lat) * sinf(lng), sinf(lat) * sinf(lng), cosf(lng) };
        total += factor;
        VectorMA(amb, factor, a, amb);
        VectorMA(dir, factor, d, dir);
        VectorMA(way, factor, n, way);
    }
    if (total > 0.f && total < 0.99f) {
        VectorScale(amb, 1.f / total, amb);
        VectorScale(dir, 1.f / total, dir);
    }
    if (VectorNormalize(way) <= 0.f)
        VectorSet(way, 0.f, 0.f, 1.f);
    return true;
}

bool CL_ETModelLight(const vec3_t at, float lift, entity_t *ent)
{
    vec3_t amb, dir, way;

    if (!etl_grid_light(at, amb, dir, way))
        return false;
    VectorScale(amb, 0.5f, amb);    // r_ambientScale
    for (int i = 0; i < 3; i++)
        amb[i] += lift;
    for (int i = 0; i < 3; i++) {
        ent->q3_ambient[i] = min(amb[i], 255.f) / 255.f;
        ent->q3_directed[i] = min(dir[i], 255.f) / 255.f;
    }
    VectorCopy(way, ent->q3_light_way);
    return true;
}

/* LIGHTNING (2026-12-18, etl_dlights_directed). A dlight entity with angles
   is a light from a way, not a place (g_misc.c SP_dlight, cgame cg_ents.c
   CG_AddLightstyle: REF_DIRECTED_DLIGHT, ETE_DLIGHT_DIRECTED here): its origin
   is the way the light comes from, a unit vector, its radius 256 for nothing,
   its intensity the style's letter x 1/14 (up to 1.8 at 'z'), ten letters a
   second. GL1 lays it on every surface of the world and of a brush model that
   is not the sky nor blended, unshadowed, inside and out, after the stages
   and under the fog, in the screen's numbers (tr_shade.c
   DynamicLightSinglePass): the surface's colour x (1 + m), m its colour x
   min(intensity x (n . way + 1/8), 1); and it adds intensity x 255 of its
   colour to a model's directed light, from its way (tr_light.c
   R_SetupEntityLighting). etl_warbell's thunder is five of them (lightning_01
   to 05: pitch -45, yaw 0 to 180; "zawkd", "szbwd", "swbgfda", played once),
   one every 14.7 s from world_clip in its script, the first at 14.55 s of
   level time; radar has nine, one of five of them once at its start. Taken as
   ball lights (below) each was a light a unit from the world's origin,
   lighting nothing that is seen, while the game's courtyard (warbell view 0)
   flashes from 14.65 to 15.0 s - the picture's numbers 1.40 times at the
   brightest, 1.09 to 1.12 at 14.75 s, where the stock picture caught it, and
   1.00 with r_dynamiclight 0 (review_day/fixes/b5_warbell). (Ours has the
   same flash 0.7 s later on ET's clock: its game spawns the map twice and
   the level starts again where the first left the clock.) Above 0: such a
   light is no ball light; the renderer lays it on the world's surfaces as
   the game does (refdef_t.q3_lightning, vkpt q3_compose.glsl THE GAME'S
   LIGHTNING) and a model with its own light (etl_model_light) has it in its
   directed light; the intensity x this (1 = the game's, at most 4). 0 = a
   ball light, as before. */
/* FLASH LIGHT, THE OWN FLASH AS GL1 (2026-12-23, review_day/fixes/core35;
   etl_dlights_gl1_own). The set MG42's pale flash core in stock is not the
   flash card (f_machinegun: animMap, blendfunc GL_ONE GL_ONE, no rgbGen - at
   most 183 153 95 of 255; two or three crossing cards stay yellow-orange): it
   is the muzzle flash's dlight (radius 320, intensity ~1.25-1.5), which GL1
   multiplies the floor and the dust's ground by (1 + it) in the screen's
   numbers, under the card - with r_dynamiclight 0 stock has no pale core at
   all (0.4 core px a flash frame, box L 54.5 where it is 75.9 with it; ours,
   card alone, 53.5-54.6). Our traced flash light lifts the box to 59.5 only.
   etl_dlights_gl1 lays EVERY dlight as GL1 (explosions, the flamethrower,
   others' flashes: still the user's choice). Above 0, with etl_dlights_gl1 0:
   only a ball dlight within this many units of the eye - the player's own gun's
   flash, as etl_dlights_carried tells it - goes to the renderer as GL1's (x1,
   not traced, a model's directed light gets it too); every other stays traced.
   0 = as before (one compare a light). */
static float etl_gl1_scale(const float *origin, const float *eye)
{
    if (etl_dlights_gl1->value > 0)
        return etl_dlights_gl1->value;
    if (etl_dlights_gl1_own->value > 0 && Distance(origin, eye) < etl_dlights_gl1_own->value)
        return 1.f;
    return 0.f;
}

static void etl_take_lightning(const ete_scene_t *scene, const ete_view_t *view)
{
    const float strength = min(etl_dlights_directed->value, 4.f);

    etl.num_lightning = 0;
    for (int i = 0; strength > 0.f && i < view->num_lights && etl.num_lightning < MAX_Q3_LIGHTNING; i++) {
        if (view->first_light + i >= scene->num_lights)
            break;
        const ete_light_t *l = &scene->lights[view->first_light + i];
        vec3_t way;
        VectorCopy(l->origin, way);
        // (the game drops a light with no radius, whatever its kind: tr_scene.c RE_AddLightToScene)
        if (!(l->flags & ETE_DLIGHT_DIRECTED) || l->radius <= 0.f || l->intensity <= 0.f || VectorNormalize(way) <= 0.f)
            continue;
        float *at = etl.lightning[etl.num_lightning * 2];
        VectorCopy(way, at);
        at[3] = l->intensity * strength;
        // (a light with a shader of its own lights no model: R_SetupEntityLighting)
        float *colour = etl.lightning[etl.num_lightning * 2 + 1];
        VectorCopy(l->color, colour);
        colour[3] = l->shader > 0 ? 0.f : 1.f;
        etl.num_lightning++;
        etl.lights_total++;
    }
    cl.refdef.num_q3_lightning = etl.num_lightning;
    memcpy(cl.refdef.q3_lightning, etl.lightning, sizeof(etl.lightning[0]) * 2 * etl.num_lightning);

    // the ball dlights GL1 adds to a model's directed light (FLASH LIGHT, GL1): not one
    // with a shader of its own (tr_light.c R_SetupEntityLighting)
    etl.num_gl1 = 0;
    for (int i = 0; etl_dlights->value > 0 && (etl_dlights_gl1->value > 0 || etl_dlights_gl1_own->value > 0)
         && i < view->num_lights && etl.num_gl1 < 32; i++) {
        if (view->first_light + i >= scene->num_lights)
            break;
        const ete_light_t *l = &scene->lights[view->first_light + i];
        if ((l->flags & ETE_DLIGHT_DIRECTED) || l->radius <= 0.f || l->intensity <= 0.f || l->shader > 0)
            continue;
        const float gl1 = etl_gl1_scale(l->origin, view->origin);   // (etl_dlights_gl1_own: the own flash alone)
        if (gl1 <= 0.f)
            continue;
        VectorCopy(l->origin, etl.gl1[etl.num_gl1][0]);
        etl.gl1[etl.num_gl1][0][3] = l->radius;
        VectorCopy(l->color, etl.gl1[etl.num_gl1][1]);
        etl.gl1[etl.num_gl1][1][3] = l->intensity * gl1;
        etl.num_gl1++;
    }
}

static bool etl_model_light(const ete_entity_t *e, entity_t *ent)
{
    if (e->model_type == ETE_MODEL_BRUSH)
        return false;
    if (!CL_ETModelLight((e->renderfx & ETE_RF_LIGHTING_ORIGIN) ? e->lighting_origin : e->origin,
                         e->hilight_intensity != 0.f ? 128.f * e->hilight_intensity : (e->renderfx & ETE_RF_MINLIGHT) ? 32.f : 0.f, ent))
        return false;

    // a light from a way, added to the directed light as the game adds it, the
    // way between the two by how much each has (LIGHTNING); and a ball dlight laid
    // as GL1 lays it (FLASH LIGHT, GL1): intensity x (radius - distance) of its
    // colour, from where it is (tr_light.c R_SetupEntityLighting)
    if (etl.num_lightning > 0 || etl.num_gl1 > 0) {
        vec3_t dir, way;
        VectorScale(ent->q3_directed, 255.f, dir);
        VectorScale(ent->q3_light_way, VectorLength(dir), way);
        for (int i = 0; i < etl.num_lightning; i++) {
            const float *at = etl.lightning[i * 2], *colour = etl.lightning[i * 2 + 1];
            if (colour[3] <= 0.f)
                continue;
            VectorMA(dir, at[3] * 255.f, colour, dir);
            VectorMA(way, at[3] * 255.f, at, way);
        }
        const float *lo = (e->renderfx & ETE_RF_LIGHTING_ORIGIN) ? e->lighting_origin : e->origin;
        for (int i = 0; i < etl.num_gl1; i++) {
            vec3_t to;
            VectorSubtract(etl.gl1[i][0], lo, to);
            const float d = etl.gl1[i][0][3] - VectorNormalize(to);
            if (d <= 0.f)
                continue;
            VectorMA(dir, etl.gl1[i][1][3] * d, etl.gl1[i][1], dir);
            VectorMA(way, etl.gl1[i][1][3] * d, to, way);
        }
        for (int i = 0; i < 3; i++)
            ent->q3_directed[i] = min(dir[i], 255.f) / 255.f;
        if (VectorNormalize(way) > 0.f)
            VectorCopy(way, ent->q3_light_way);
    }
    return true;
}

/* etl_show_parts: the main view's model entities as the game handed them -
   model, kind, renderfx, frame, the rows' lengths, the tag it hangs on, the
   custom shader and skin - once a frame while the cvar counts down (1: the
   first-person ones only, 2 and up: all). Which of a gun's parts reach us. */
static void etl_list_parts(const ete_scene_t *scene, const ete_view_t *view)
{
    const bool all = etl_show_parts->integer > 1;
    for (int i = 0; i < view->num_entities; i++) {
        const ete_entity_t *e = &scene->entities[view->first_entity + i];
        if (e->type != ETE_ENT_MODEL || (!all && !(e->renderfx & ETE_RF_FIRST_PERSON)))
            continue;
        Com_Printf("ET: part %d: %s type %d rfx 0x%x frame %d/%d rows %.3f %.3f %.3f at %.1f %.1f %.1f tag %s shader %s(%d) skin %s(%d)\n",
                   view->first_entity + i, e->model_name ? e->model_name : "?", e->model_type, e->renderfx, e->frame, e->old_frame,
                   VectorLength(e->axis[0]), VectorLength(e->axis[1]), VectorLength(e->axis[2]),
                   e->origin[0], e->origin[1], e->origin[2], e->tag_name ? e->tag_name : "",
                   e->shader_name ? e->shader_name : "", e->custom_shader, e->skin_name ? e->skin_name : "", e->custom_skin);
    }
    Com_Printf("ET: parts listed (%d entities in the view)\n", view->num_entities);
    Cvar_SetInteger(etl_show_parts, etl_show_parts->integer > 2 ? etl_show_parts->integer - 1 : 0, FROM_CODE);
}

/* A MODEL ET DRAWS WITH A SHADER OF ITS OWN (etl_model_custom_cutout;
   review_day/fixes/look47, 2026-12-25). The game can draw a model with one
   shader over all of it (refEntity_t customShader): a player's RANK on his
   helmet or cap is that - cg_players.c CG_Player, ACC_RANK: the rank mesh
   (models/players/temperate/common/rank_helmet.md3, rank_cap.md3) on the head's
   tag_mouth with customShader rankicons[rank][team][1] =
   models/players/temperate/common/arank<n> (Allied) / xrank<n> (Axis):
   polygonoffset, one stage, map rank<n>.tga, alphaFunc GE128, rgbGen
   lightingDiffuse. Every such model was left out here, so no player in the
   world wore his rank (vps45 review: three of three close views; stock shows
   it - information the other players have). 1 = such a model is drawn when
   its shader is a plain cut-out (one opaque, alpha-tested colour stage, not
   blended: what a rank is), as a model of its own whose every surface takes
   that shader (R_ETSkinnedModel "*<shader>"; the renderer lifts a
   polygonoffset one a hair off what it lies on: vkpt models.c A MODEL DRAWN
   WHOLE WITH A DECAL'S SHADER). Blended ones (the game's shells and glows
   over a model) stay left out. 0 = all left out, as before. It shows what
   stock shows, so it is on everywhere (held at 1 online). */
static qhandle_t etl_custom_model_for(int model, const char *model_name, int shader, const char *shader_name)
{
    if (!etl_model_custom_cutout->integer || !shader_name || !shader_name[0] || !model_name || !model_name[0] ||
        model <= 0 || shader <= 0)
        return 0;
    for (int i = 0; i < etl.numskinned; i++)
        if (etl.skinned[i].model == model && etl.skinned[i].skin == -shader)
            return etl.skinned[i].handle;
    qhandle_t h = 0;
    const q3shader_t *sh = Q3Shader_Find(shader_name);
    if (sh && sh->alpha_test && !sh->translucent && !sh->no_draw && !sh->sky && !sh->portal && sh->diffuse_stage >= 0) {
        char skin[MAX_QPATH + 1], alias[MAX_QPATH];
        if (Q_concat(skin, sizeof(skin), "*", shader_name) < sizeof(skin) &&
            R_ETSkinnedModel(model_name, skin, alias, sizeof(alias)))
            h = etl_register_drawn(alias);
    }
    if (etl.numskinned < ETL_SKINNED_CACHE) {
        etl.skinned[etl.numskinned].model = model;
        etl.skinned[etl.numskinned].skin = -shader;
        etl.skinned[etl.numskinned].handle = h;
        etl.numskinned++;
    }
    if (etl_show->integer > 1)
        Com_Printf("ET: model %s (%d) with its own shader %s (%d) -> %s\n", model_name, model, shader_name,
                   shader, h ? "drawn (a cut-out)" : "left out");
    return h;
}

static qhandle_t etl_custom_model(const ete_entity_t *e)
{
    if (e->model_type != ETE_MODEL_MD3 && e->model_type != ETE_MODEL_MDC)
        return 0;
    return etl_custom_model_for(e->model, e->model_name, e->custom_shader, e->shader_name);
}

static void etl_add_entity(const ete_scene_t *scene, const ete_entity_t *e, int index)
{
    entity_t ent;
    qhandle_t custom = 0;

    if (e->type != ETE_ENT_MODEL) {
        if (e->type >= 0 && e->type <= ETE_ENT_PORTAL)
            etl.skipped_kind[e->type]++;
        else
            etl.skipped_other++;
        return;
    }
    if (e->custom_shader > 0 && !(custom = etl_custom_model(e))) {
        etl.skipped_shader++;
        return;
    }
    // (etl_world_match) a brush model ours' world does not have
    if (e->model_type == ETE_MODEL_BRUSH && etl_world_check() && e->model_name && e->model_name[0] == '*' &&
        (!cl.bsp || atoi(e->model_name + 1) >= cl.bsp->nummodels)) {
        etl.skipped_other++;
        return;
    }
    // a body: its bones as the game posed them, model space
    const float *joints = NULL;
    switch (e->model_type) {
    case ETE_MODEL_BRUSH:
    case ETE_MODEL_MD3:
    case ETE_MODEL_MDC:
        break;
    case ETE_MODEL_MDM:
        if (e->num_bones < 1 || e->first_bone < 0 || e->first_bone + e->num_bones > scene->num_bones ||
            etl_num_joints + e->num_bones > ETL_MAX_JOINTS) {
            etl.skipped_type[ETE_MODEL_MDM]++;
            return;
        }
        for (int b = 0; b < e->num_bones; b++) {
            const ete_bone_t *bone = &scene->bones[e->first_bone + b];
            float *m = etl_joints[etl_num_joints + b];
            for (int i = 0; i < 3; i++) {
                m[i * 4 + 0] = bone->axis[i][0];
                m[i * 4 + 1] = bone->axis[i][1];
                m[i * 4 + 2] = bone->axis[i][2];
                m[i * 4 + 3] = bone->origin[i];
            }
        }
        etl_num_joints += e->num_bones;
        joints = etl_joints[etl_num_joints - e->num_bones];
        break;
    default:
        if (e->model_type >= 0 && e->model_type <= ETE_MODEL_MDX)
            etl.skipped_type[e->model_type]++;
        return;
    }

    memset(&ent, 0, sizeof(ent));
    ent.model = custom ? custom : etl_model(e);
    if (!ent.model) {
        etl.skipped_load++;
        return;
    }

    VectorCopy(e->origin, ent.origin);
    VectorCopy(e->origin, ent.oldorigin);
    etl_axis_to_angles(e->axis, ent.angles);
    ent.scale = e->scaled ? VectorLength(e->axis[0]) : 1.0f;
    const bool own_axes = etl_axes_squashed(e->axis);
    if (own_axes && etl_show->integer)
        etl_axes_note(e);
    if (etl_model_axes->integer && own_axes) {
        ent.has_axis = true;
        for (int i = 0; i < 3; i++)
            VectorCopy(e->axis[i], ent.axis[i]);
    }
    ent.frame = e->frame;
    ent.oldframe = e->old_frame;
    ent.backlerp = e->backlerp;
    ent.alpha = 1.0f;
    ent.id = index + 1;
    if (joints) {
        ent.joints = joints;
        ent.num_joints = e->num_bones;
        ent.frame = ent.oldframe = 0;
        ent.backlerp = 0;
    }

    if (e->renderfx & ETE_RF_THIRD_PERSON)
        ent.flags |= RF_VIEWERMODEL;
    if (e->renderfx & ETE_RF_FIRST_PERSON)
        ent.flags |= RF_WEAPONMODEL;
    if (e->renderfx & ETE_RF_DEPTHHACK)
        ent.flags |= RF_DEPTHHACK;
    if (e->renderfx & ETE_RF_MINLIGHT)
        ent.flags |= RF_MINLIGHT;
    // the light the game gives a model (A MODEL'S OWN LIGHT, above)
    ent.q3_model_light = etl_model_light(e, &ent);
    if (e->renderfx & ETE_RF_NOSHADOW)
        ent.flags |= RF_NOSHADOW;

    V_AddEntity(&ent);
    etl.drawn++;
}

// a view of the whole screen, not the limbo menu's camera on an objective
static bool etl_full_view(const ete_view_t *v)
{
    return v->width * 2 >= etl.screen_w && v->height * 2 >= etl.screen_h;
}

// the main view: the biggest of the world (the limbo menu's camera on an
// objective is a small one, drawn after it), not the sky portal's
static const ete_view_t *etl_main_view(const ete_scene_t *scene)
{
    const ete_view_t *best = NULL;

    for (int i = 0; i < scene->num_views; i++) {
        const ete_view_t *v = &scene->views[i];
        if (v->rdflags & (ETE_RDF_NOWORLDMODEL | ETE_RDF_SKYBOXPORTAL))
            continue;
        if (!best || v->width * v->height >= best->width * best->height)
            best = v;
    }
    return best;
}

/*
===============================================================================

EFFECTS

ET's sprites (smoke, flames, muzzle puffs) and polys (bullet marks, blood,
scorches, its smoke trails) are drawn as the path tracers' textured quads
(refdef_t quads), as Doom 3's particles are (doom3.c): one picture each, the
stage of its shader that carries the colour (or the glow), blended as that
stage is. Animated stages, tcMods and multi-stage looks are not followed.

===============================================================================
*/

/* A stage's blend as an effect is drawn (DECAL_*). q3shader's classes, and
   three of ET's that it leaves as "other":
   - GL_ONE GL_ONE_MINUS_SRC_COLOR, a soft add (the flamethrower's fire, 336
     stages in ET's scripts): added;
   - GL_ZERO GL_ONE_MINUS_SRC_COLOR, what is behind darkened by the picture's
     brightness (burn and bullet marks): DECAL_DARKEN, which is exactly that;
   - GL_ZERO GL_ONE_MINUS_SRC_ALPHA, darkened by its alpha (black smoke): a
     black blend, *black set.
   blendfunc filter (GL_DST_COLOR GL_ZERO) multiplies: DECAL_DARKEN with
   *filter set (R_QUAD_FILTER; R_2D_MULTIPLY in 2D).
   THE SOFT ADD IN THE GAME'S NUMBERS (2026-12-23, review_day/fixes/gl1_19;
   etl_fx_soft_add). GL1 lays the flamethrower's fire (flamethrowerFire1..,
   nozzleflame1.., blendFunc GL_ONE GL_ONE_MINUS_SRC_COLOR) as its picture s +
   (1 - s) x the screen, channel by channel, in the screen's numbers: a stack
   of orange cards whitens toward 1 - (1 - s1)(1 - s2).., soft-edged, and the
   lit wall shows through a dim card. Here an added card was a glow at the
   exposure added as light (vkpt pt_logic_sprite, the additive corona's way):
   hard-edged white-hot chunks, and the flash's light on the wall behind added
   in full under them. Goldrush, the flamethrower at the wall, 1.4-2.1 s into
   a burst, mean luma of the fire's box / the lower 2/3 (stock 190-194 /
   113-114 without dlights, 190-194 / 122 with): ours 198-202 / 117-120
   without, 202-207 / 128-131 with etl_dlights_gl1 1. 1: such a card
   (R_QUAD_SOFT_ADD; R_QUAD_SRC_ALPHA for GL_SRC_ALPHA) goes to the sprite pass
   as -ln(1 - s), s its picture's numbers x its colour; the ray sums them
   (update_payload_etsoft) and lays S = 1 - exp(-sum) over what is behind as
   S + (1 - S) x behind in the numbers of full light (et_soft_layer; one alpha
   a pixel, S's brightest channel: exact where the stack is white). Then
   188 / 111.5 without, 196 / 122.5 with GL1's dlights. Only on a map with the
   game's full light (pt_maxlight) and pt_q3_effect_numbers. 0 = as before. Live.
   ITS PLACE AND THE FOG (2026-12-23, review_day/fixes/fx21; etl_fx_soft_order,
   needs etl_fx_soft_add). The stack was laid in front of every other effect
   on the ray, whatever their depth, and the map's fog was laid over it with
   the rest of the effects at the depth of the one covering the pixel most
   (pt_fog_q3_effects). GL1 draws it at its place in the frame's drawing order
   (GL1 ORDER below; by depth with pt_q3_effect_gl_order 0) - smoke drawn after
   the fire covers it - and every soft-added shader of ET's is nofog
   (flamethrowerFire.., nozzleflame.., twiltb2.., explode1.. in
   scripts/_unsorted.shader): tr_shade.c turns the fog off for it, at any depth.
   1: the stack keeps the place of its front card (update_payload_etsoft_ordered)
   and is laid over the other effects in front of that place, under those
   behind it (a stack between the nearest and the farthest of them: in
   proportion, et_soft_compose), and where a soft card covers the pixel most
   the layer is left out of the map's fog (store_particle_motion). 0 = as
   before. Live.
   NOFOG (fx21; etl_fx_nofog). Not only the soft adds: most of ET's effect
   shaders are nofog - the black smoke over fire and explosions
   (blacksmokeanim..), the smoke bomb's smokepuff, the explosion's
   explode1anim.. - and GL1 draws them unfogged at any depth: railgun's fog, a
   fire 1500 units off, its black smoke ring black in stock, light grey here.
   1: a quad of a nofog shader (R_QUAD_NOFOG) that covers the pixel most leaves
   the pixel's effects out of the map's fog (path_tracer_rgen.h, the sprite
   any-hit: DOMINANT_NOFOG); a fogged card covering it most still fogs them
   all, as before (one fog depth a pixel). 0 = as before. Live. */
static int etl_stage_blend(const q3stage_t *stage, bool *black, bool *filter)
{
    *black = *filter = false;
    switch (stage->blend) {
    case Q3BLEND_ADD:       return DECAL_ADD;
    case Q3BLEND_FILTER:    *filter = true; return DECAL_DARKEN;
    case Q3BLEND_BLEND:     return DECAL_BLEND;
    default:                break;
    }
    if ((stage->src_blend == Q3BF_ONE || stage->src_blend == Q3BF_SRC_ALPHA) &&
        stage->dst_blend == Q3BF_ONE_MINUS_SRC_COLOR)
        return DECAL_ADD;
    if (stage->src_blend == Q3BF_ZERO && stage->dst_blend == Q3BF_ONE_MINUS_SRC_COLOR)
        return DECAL_DARKEN;
    if (stage->src_blend == Q3BF_ZERO && stage->dst_blend == Q3BF_ONE_MINUS_SRC_ALPHA)
        *black = true;
    return DECAL_BLEND;
}

// etl_fx_preload_new's console line: where its time went (microseconds)
static uint64_t etl_fx_time_find, etl_fx_time_resolve, etl_fx_time_register;

/* GL1 ORDER (2026-12-21, pt_q3_effect_gl_order; review_day/fixes/veil). ET's GL1
   draws the frame's blended effects in its shader sort order (tr_main.c
   R_SortDrawSurfs: the shader's sortedIndex - its sort, then the order the
   shaders were created in - not their distance): the panzerfaust's muzzle
   smoke (smokeParticle, cg_weapons.c: a puff every few frames at the muzzle,
   ~9 units from the eye, for a second) is created before the explosion's
   cards, so the explosion 400 units away is drawn OVER the smoke round the
   eye - a compact cream ball on the grey. By depth the smoke covers it.
   A shader's sort as tr_shader.c gives it: stated (q3shader's numbers; its
   "additive" 9 is the game's SS_BLEND1 10), else a polygonOffset one a decal
   (4), a blended one that does not write depth SS_BLEND0 (9), one that does
   seeThrough (5), else opaque (3). */
static int etl_gl_sort(const q3shader_t *sh)
{
    if (sh->sort)
        return sh->sort == 9 ? 10 : sh->sort;
    if (sh->polygon_offset)
        return 4;
    for (int k = 0; k < sh->num_stages; k++) {
        const q3stage_t *st = &sh->stages[k];
        if (st->blend != Q3BLEND_OPAQUE)
            return st->depth_write ? 5 : 9;
    }
    return 3;
}

// a shader's picture and blend, looked up once a world
static int etl_fx_shader(const char *name)
{
    if (!name || !*name)
        return -1;
    for (int i = 0; i < etl.numfx; i++)
        if (!Q_stricmp(etl.fx[i].name, name))
            return etl.fx[i].image ? i : -1;
    if (etl.numfx >= ETL_FX_SHADERS)
        return -1;

    const int index = etl.numfx++;
    Q_strlcpy(etl.fx[index].name, name, sizeof(etl.fx[index].name));
    etl.fx[index].image = 0;
    etl.fx[index].blend = DECAL_BLEND;
    etl.fx[index].soft_add = etl.fx[index].plain_add = 0;
    etl.fx[index].rgbgen = Q3RGB_DEFAULT;
    etl.fx[index].alphagen = Q3ALPHAGEN_DEFAULT;
    etl.fx[index].rain = etl.fx[index].filter = etl.fx[index].nofog = false;
    etl.fx[index].rgb_entity = etl.fx[index].alpha_entity = true;     // no script: the colour given
    etl.fx[index].gl_sort = 3;      // (an implicit shader's picture: opaque, as the game sorts it)
    etl.fx[index].handle = 0;
    etl.fx[index].stage = etl.fx[index].root_stage = -1;
    etl.fx[index].next_stage = -2;
    etl.fx[index].brighten = etl.fx[index].black = false;
    etl.fx[index].smoke = Q_stristr(name, "smoke") != NULL;

    char map[MAX_QPATH], path[MAX_QPATH + 1];
    uint64_t tq = Sys_Microseconds();
    const q3shader_t *sh = Q3Shader_Find(name);
    etl_fx_time_find += Sys_Microseconds() - tq;
    if (sh) {
        if (sh->no_draw || sh->fake_effect)
            return -1;
        int st = sh->diffuse_stage >= 0 ? sh->diffuse_stage : sh->emissive_stage;
        for (int k = 0; st < 0 && k < sh->num_stages; k++)
            if (!sh->stages[k].lightmap && !sh->stages[k].white && sh->stages[k].map[0])
                st = k;
        if (st < 0)
            return -1;
        const q3stage_t *stage = &sh->stages[st];
        etl.fx[index].stage = etl.fx[index].root_stage = st;
        Q_strlcpy(map, stage->map, sizeof(map));
        etl.fx[index].rgbgen = stage->rgbgen;
        etl.fx[index].alphagen = stage->alphagen;
        VectorCopy(stage->rgb_const, etl.fx[index].rgb_const);
        etl.fx[index].alpha_const = stage->alpha_const;
        etl.fx[index].rain = !Q_stricmp(name, "gfx/misc/raindrop");
        etl.fx[index].rgb_entity = stage->rgbgen_entity;
        etl.fx[index].alpha_entity = stage->alphagen_entity;
        bool black, filter;
        etl.fx[index].blend = etl_stage_blend(stage, &black, &filter);
        etl.fx[index].gl_sort = etl_gl_sort(sh);
        etl.fx[index].nofog = sh->no_fog;
        etl.fx[index].filter = filter;
        if (etl.fx[index].blend == DECAL_ADD && stage->dst_blend == Q3BF_ONE_MINUS_SRC_COLOR)
            etl.fx[index].soft_add = stage->src_blend == Q3BF_SRC_ALPHA ? 2 : 1;
        if (etl.fx[index].blend == DECAL_ADD && stage->dst_blend == Q3BF_ONE &&
            (stage->src_blend == Q3BF_ONE || stage->src_blend == Q3BF_SRC_ALPHA))
            etl.fx[index].plain_add = stage->src_blend == Q3BF_SRC_ALPHA ? 2 : 1;
        // (thin54) which effects etl_fx_add_gl1 reaches (once a shader a world; developer 1)
        if (etl.fx[index].plain_add)
            Com_DPrintf("etl_fx_add_gl1: %s is a plain add (%s GL_ONE)\n", name,
                        etl.fx[index].plain_add == 2 ? "GL_SRC_ALPHA" : "GL_ONE");
        etl.fx[index].black = black;
        if (black) {
            etl.fx[index].rgbgen = Q3RGB_CONST;
            VectorClear(etl.fx[index].rgb_const);
        }
    } else {
        Q_strlcpy(map, name, sizeof(map));     // an implicit shader: its own picture
    }

    char found[MAX_QPATH];
    tq = Sys_Microseconds();
    const bool resolved = Q3Shader_ResolveImage(map, found, sizeof(found)) ||
                          Q3Shader_ResolveImage(va("%s.tga", map), found, sizeof(found));
    etl_fx_time_resolve += Sys_Microseconds() - tq;
    if (!resolved) {
        if (etl_show->integer > 1)
            Com_Printf("ET: effect shader %s: no picture %s\n", name, map);
        return -1;
    }
    // the leading slash keeps R_RegisterImage from putting "pics/" in front
    Q_concat(path, sizeof(path), "/", found);
    tq = Sys_Microseconds();
    // IF_MIPPED_CLAMP: read through its mips where the quad asks (etl_fx_mip); at mip 0 elsewhere, as before
    etl.fx[index].image = R_RegisterImage(path, IT_SPRITE, IF_SRGB | IF_MIPPED_CLAMP, NULL);
    etl_fx_time_register += Sys_Microseconds() - tq;
    if (etl_show->integer > 1)
        Com_Printf("ET: effect shader %s -> %s, blend %d, image %d (fx %d)\n", name, found, etl.fx[index].blend,
                   etl.fx[index].image, index);
    return etl.fx[index].image ? index : -1;
}

/* EFFECT PICTURES AHEAD OF TIME (etl_fx_preload 1). An effect's picture used
   to be loaded the first time ET drew with its shader (etl_fx_shader). That is
   mid-frame: the renderer makes its GPU image at the NEXT frame's start, and a
   quad whose picture is not on the GPU yet is not drawn that frame (vkpt
   transparency.c quad_drawable - else the invalid texture's magenta square).
   A panzerfaust's explosion is five puffs on the same one of 23 pictures
   (explode1anim1..23), so on a session's FIRST explosion each step to a new
   picture dropped all five puffs for a frame: the explosion "vanished" once
   or more mid-life (fixes/vanish/INDEX.txt). ET's game registers all its
   effect shaders at its start (cg_particles.c, CG_RegisterGraphics) - their
   pictures are loaded here as soon as ET has them, before any frame draws
   with them, as GL1 loads them in trap_R_RegisterShader. Not the world's
   and models' (they are materials, loaded with the map) nor 2D's.
   COST (2026-12-21, fixes/preload/INDEX.txt): 110-160 ms on the CPU for the
   ~306 pictures (almost all of it R_RegisterImage: reading and decoding the
   small sprite TGAs; the shader and picture lookups 5-7 ms), then one batched
   upload at the next frame's start (13 ms for 180 of them). It runs at ET's
   cgame start, after the "Map load:" line's window. The 1 -> 6.5 s "first
   world frame" once blamed on it was three runs (et_village, etl_adlernest,
   etl_base, the first map of each of three parallel test slots) building the
   driver's pipelines again from a stale shader cache, minutes per slot (six
   more runs killed there) - before ET's game, and so this preload, even
   started; the other 25 maps' load was unchanged (1005 -> 976 ms). The cost
   is on the console line with etl_show 1. */
static bool etl_fx_preload_name(const char *name)
{
    static const char *const skip[] = {
        "textures/", "models/", "ui/", "gfx/2d/", "gfx/hud/", "gfx/limbo/", "gfx/loading/", "menu/",
        "levelshots/", "fonts/", "icons/", "simpleicons/", "console", "white", NULL
    };
    if (!name || !Q_isalpha(*name))
        return false;
    for (int i = 0; skip[i]; i++)
        if (!Q_strncasecmp(name, skip[i], strlen(skip[i])))
            return false;
    return true;
}

static void etl_fx_preload_new(void)
{
    if (!etl_fx_preload->integer || !etl.api->asset_count || !etl.api->asset_name)
        return;
    const int count = etl.api->asset_count(ETE_ASSET_SHADER);
    if (etl.fx_preloaded < 1)
        etl.fx_preloaded = 1;          // 0 is the renderer's default
    if (count <= etl.fx_preloaded)
        return;
    // room is kept for the shaders effects are first drawn with later (a full
    // table would leave those undrawn for the rest of the map)
    int loaded = 0, looked = 0;
    const uint64_t t0 = Sys_Microseconds();
    etl_fx_time_find = etl_fx_time_resolve = etl_fx_time_register = 0;
    for (int h = etl.fx_preloaded; h < count && etl.numfx < ETL_FX_SHADERS - ETL_FX_PRELOAD_SPARE; h++) {
        const char *name = etl.api->asset_name(ETE_ASSET_SHADER, h);
        if (!etl_fx_preload_name(name))
            continue;
        looked++;
        if (etl_fx_shader(name) >= 0)
            loaded++;
    }
    if (etl_show->integer > 1 || (etl_show->integer && looked))
        Com_Printf("ET: effect pictures ahead of time: shaders %d..%d, %d looked at, %d with a picture, "
                   "%.1f ms (shader find %.1f, picture search %.1f, image register %.1f)\n",
                   etl.fx_preloaded, count - 1, looked, loaded, (Sys_Microseconds() - t0) / 1000.0,
                   etl_fx_time_find / 1000.0, etl_fx_time_resolve / 1000.0, etl_fx_time_register / 1000.0);
    etl.fx_preloaded = count;
}

static void etl_2d_preload_new(void);

static r_quad_t *etl_new_quad(int fx, const unsigned char rgba[4])
{
    if (etl.num_quads >= ETL_MAX_QUADS) {
        etl.fx_dropped++;
        return NULL;
    }
    etl_quad_fx[etl.num_quads] = (short)fx;
    memcpy(etl_quad_rgba[etl.num_quads], rgba, 4);
    etl_quad_fade[etl.num_quads] = 1;
    r_quad_t *q = &etl_quads[etl.num_quads++];
    memset(q, 0, sizeof(*q));
    q->image = etl.fx[fx].image;
    q->blend = etl.fx[fx].blend;

    /* its colour as ET's renderer gives it (tr_shader.c, tr_shade.c): the
       entity's or vertex's for rgbGen vertex / entity, the stage's own for
       const, else white - an unstated rgbGen is identity, and ignores the
       vertex colour (the raindrops' is left as junk). Alpha: vertex / entity
       the vertex's, const its own; unstated, the vertex's only under rgbGen
       vertex, else 1 */
    const bool rgb_vertex = etl.fx[fx].rgbgen == Q3RGB_LIGHTING || etl.fx[fx].rgbgen == Q3RGB_ONE_MINUS_LIGHTING ||
                            (etl.fx[fx].rgbgen == Q3RGB_DEFAULT && etl.fx[fx].rgb_entity);
    byte c[4] = { rgba[0], rgba[1], rgba[2], rgba[3] };
    if (etl.fx[fx].rgbgen == Q3RGB_CONST) {
        for (int i = 0; i < 3; i++)
            c[i] = (byte)min(max((int)(etl.fx[fx].rgb_const[i] * 255), 0), 255);
    } else if (!rgb_vertex) {
        c[0] = c[1] = c[2] = 255;
    }
    float alpha = rgba[3] / 255.0f;
    switch (etl.fx[fx].alphagen) {
    case Q3ALPHAGEN_CONST:              alpha = etl.fx[fx].alpha_const; break;
    case Q3ALPHAGEN_ONE_MINUS_VERTEX:   alpha = 1 - alpha; break;
    case Q3ALPHAGEN_VERTEX:             break;
    case Q3ALPHAGEN_DEFAULT:
        if (!etl.fx[fx].alpha_entity && !rgb_vertex)
            alpha = 1;
        break;
    default:                            alpha = 1; break;
    }
    q->rgba = ((uint32_t)c[0] << 24) | ((uint32_t)c[1] << 16) | ((uint32_t)c[2] << 8) | 255;
    q->alpha = alpha;
    // a blended one (smoke, dust) is a colour over what is behind it at its
    // alpha, not a light - an added one (fire, a tracer) is
    if (q->blend == DECAL_BLEND)
        q->flags = R_QUAD_COLOR;
    else if (q->blend == DECAL_DARKEN && etl.fx[fx].filter)
        q->flags = R_QUAD_FILTER;
    else if (q->blend == DECAL_ADD && etl.fx[fx].soft_add && etl_fx_soft_add->integer > 0)
        q->flags = R_QUAD_SOFT_ADD | (etl.fx[fx].soft_add == 2 ? R_QUAD_SRC_ALPHA : 0) |
                   (etl_fx_soft_order->integer > 0 ? R_QUAD_SOFT_ORDER : 0);
    /* ADDED IN THE NUMBERS (2026-12-23, review_day/fixes/mgflash27; etl_fx_add_numbers,
       needs etl_fx_soft_add). A plain add of ET's (gfx/misc/tracer: blendFunc GL_ONE
       GL_ONE, no rgbGen - the bullet debris, cg_particles.c CG_ParticleBulletDebris,
       1-unit dots of tracer2.jpg's orange glow, 300-600 ms) went the renderer's
       corona way: its coverage its luminance, its light the picture's x 2000 x the
       adapted luminance - every texel of the glow over white, so each dot was a
       hard-edged white disc that read brighter and longer-lived than the game's dim
       orange specks (the set MG42's impacts 45 units ahead: ~55 a frame). GL1 adds
       the picture's numbers to the screen's. 1: laid as the soft add is (the picture's
       numbers x its colour, s + (1 - s) x the screen, in the numbers of full light;
       with pt_q3_effect_numbers and a map's full light, else as before), and at its
       place in GL1's order (etl_fx_soft_order): under the dust and smoke the game
       draws after it. It is GL1's add short by s x the screen (at most a quarter of
       full scale, where both are half). 0 = as before. */
    else if (q->blend == DECAL_ADD && etl.fx[fx].plain_add && etl_fx_add_numbers->integer > 0 && etl_fx_soft_add->integer > 0)
        q->flags = R_QUAD_SOFT_ADD | (etl.fx[fx].plain_add == 2 ? R_QUAD_SRC_ALPHA : 0) |
                   (etl_fx_soft_order->integer > 0 ? R_QUAD_SOFT_ORDER : 0);
    if (etl.fx[fx].nofog && etl_fx_nofog->integer > 0)
        q->flags |= R_QUAD_NOFOG;
    if (etl.fx[fx].brighten)
        q->flags = R_QUAD_FILTER | R_QUAD_BRIGHTEN;
    return q;
}

/* ALL ITS STAGES (2026-12-23, review_day/fixes/marks23; etl_fx_stages). An
   effect is drawn with ONE stage of its shader (etl_fx_shader). ET's bullet
   marks are two (pak0 and legacy_v2.86.2.pk3 scripts/gfx_damage.shader):
   gfx/damage/bullet_mrk, wood_mrk and metal_mrk draw their picture first
   GL_ZERO GL_ONE_MINUS_SRC_ALPHA - the wall darkened by its alpha, the hole,
   which is what was drawn here - then again, bullet_mrk GL_DST_COLOR GL_ONE
   (the wall times 1 + the picture: its splintered rim brighter than the wall)
   and wood_mrk / metal_mrk GL_SRC_ALPHA GL_ONE (the picture added: pale
   splinters, a bright ring). Only the dark smudge showed (survey21 item 2).
   1: each further stage of an effect's shader that is a plain picture (no
   animMap, video, tcMod, tcGen, wave or special alpha) is drawn too, as a
   copy of the quad with that stage's picture, colour and blend:
     GL_DST_COLOR GL_ONE        what is under it times 1 + its numbers - made
                                light, on the albedo of the surface right
                                behind it (R_QUAD_BRIGHTEN: the darkening
                                decals' multiply, past 1);
     GL_SRC_ALPHA / GL_ONE  GL_ONE   added in the game's numbers as a soft add
                                (etl_fx_soft_add's way, R_QUAD_SRC_ALPHA: s + (1
                                - s) x behind; GL1's s + behind is brighter by
                                s x behind - a mark's s is at most ~0.3; tried as a
                                glow at the exposure, as ET's other added
                                effects: metal_mrk's ring blew out white on a
                                lit girder - fixes/marks23 crops/variant_glow);
     others                     as etl_stage_blend classes them.
   Scanned (logs/scan*.txt): every shader of pak0-2, legacy_v2.86.2.pk3 and the
   21 installed map pk3s with two or more non-lightmap stages: of those the cgame
   draws as effects only bullet_mrk, wood_mrk and metal_mrk qualify;
   entityonfire2 (alphaGen normalzfade), grenadeexplosion / rocketexplosion
   (two animMaps), oilslick (tcGen environment) and wake (tcMods) keep their one
   stage. 0 = one stage, as before. Live (the stages are looked up the first
   time a quad of the shader is drawn with it on). */
static int etl_fx_stage_entry(int fx)
{
    if (etl.fx[fx].next_stage != -2)
        return etl.fx[fx].next_stage;
    etl.fx[fx].next_stage = -1;
    const char *hash = strchr(etl.fx[fx].name, '#');
    char base[MAX_QPATH];
    Q_strlcpy(base, etl.fx[fx].name, sizeof(base));
    if (hash)
        base[hash - etl.fx[fx].name] = 0;
    const q3shader_t *sh = Q3Shader_Find(base);
    if (!sh || etl.fx[fx].stage < 0)
        return -1;
    /* GL1 draws them all in order, first to last. Only the stages AFTER the one
       the effect is drawn with are added: a copy is drawn after its effect, so a
       stage before it would come out over it where GL1 has it under (none of the
       three marks has one: their picture is stage 0) - said once with etl_show */
    if (!hash && etl.fx[fx].root_stage > 0 && etl_show->integer)
        Com_Printf("ET: effect %s: its stages before stage %d not drawn (they would be laid over it)\n",
                   base, etl.fx[fx].root_stage);
    for (int k = hash ? etl.fx[fx].stage + 1 : etl.fx[fx].root_stage + 1; k < sh->num_stages; k++) {
        const q3stage_t *stage = &sh->stages[k];
        if (k == etl.fx[fx].root_stage || stage->lightmap || stage->white || !stage->map[0] || stage->num_frames ||
            stage->video || stage->num_tcmods || stage->tcgen != Q3TCGEN_BASE || stage->rgbgen_wave ||
            stage->rgbgen == Q3RGB_WAVE || stage->rgbgen == Q3RGB_ONE_MINUS_LIGHTING ||
            (stage->alphagen != Q3ALPHAGEN_DEFAULT && stage->alphagen != Q3ALPHAGEN_VERTEX &&
             stage->alphagen != Q3ALPHAGEN_CONST && stage->alphagen != Q3ALPHAGEN_ONE_MINUS_VERTEX) ||
            stage->blend == Q3BLEND_OPAQUE)
            continue;
        if (etl.numfx >= ETL_FX_SHADERS)
            return -1;
        char found[MAX_QPATH], path[MAX_QPATH + 1];
        if (!Q3Shader_ResolveImage(stage->map, found, sizeof(found)) &&
            !Q3Shader_ResolveImage(va("%s.tga", stage->map), found, sizeof(found)))
            continue;
        const int index = etl.numfx++;
        etl.fx[index] = etl.fx[fx];
        Q_snprintf(etl.fx[index].name, sizeof(etl.fx[index].name), "%s#%d", base, k);
        etl.fx[index].stage = k;
        etl.fx[index].next_stage = -2;
        etl.fx[index].rgbgen = stage->rgbgen;
        etl.fx[index].alphagen = stage->alphagen;
        VectorCopy(stage->rgb_const, etl.fx[index].rgb_const);
        etl.fx[index].alpha_const = stage->alpha_const;
        etl.fx[index].rgb_entity = stage->rgbgen_entity;
        etl.fx[index].alpha_entity = stage->alphagen_entity;
        etl.fx[index].soft_add = etl.fx[index].plain_add = 0;    // (a stage: etl_fx_add_numbers leaves it as it was)
        etl.fx[index].brighten = false;
        bool black, filter;
        if (stage->src_blend == Q3BF_DST_COLOR && stage->dst_blend == Q3BF_ONE) {
            etl.fx[index].blend = DECAL_DARKEN;
            filter = true;
            black = false;
            etl.fx[index].brighten = true;
        } else {
            etl.fx[index].blend = etl_stage_blend(stage, &black, &filter);
            if (etl.fx[index].blend == DECAL_ADD && (stage->dst_blend == Q3BF_ONE_MINUS_SRC_COLOR || stage->dst_blend == Q3BF_ONE))
                etl.fx[index].soft_add = stage->src_blend == Q3BF_SRC_ALPHA ? 2 : 1;
        }
        etl.fx[index].filter = filter;
        etl.fx[index].black = black;
        if (black) {
            etl.fx[index].rgbgen = Q3RGB_CONST;
            VectorClear(etl.fx[index].rgb_const);
        }
        Q_concat(path, sizeof(path), "/", found);
        etl.fx[index].image = R_RegisterImage(path, IT_SPRITE, IF_SRGB | IF_MIPPED_CLAMP, NULL);
        if (!etl.fx[index].image) {
            etl.numfx--;
            continue;
        }
        if (etl_show->integer)
            Com_Printf("ET: effect %s also stage %d: %s, blend %d%s%s (fx %d)\n", base, k, found, etl.fx[index].blend,
                       etl.fx[index].brighten ? ", brighten" : "", etl.fx[index].soft_add ? ", soft add" : "", index);
        etl.fx[fx].next_stage = index;
        return index;
    }
    return -1;
}

/* (etl_fx_stages) the frame's quads again for each further stage of their shader.
   READY TO SWITCH ON (2026-12-23, review_day/fixes/marks25):
   - an added stage (wood_mrk's splinters, metal_mrk's ring: GL_SRC_ALPHA GL_ONE) is
     drawn only the game's way, a soft add in the game's numbers - with etl_fx_soft_add,
     pt_q3_effect_numbers and the map's full light (pt_maxlight, checked in the shader:
     R_QUAD_STAGE). Else it is left out, not drawn as a glow at the exposure (the white
     blobs of marks23's dropped variant);
   - the effect and its stages are mipped as GL1 mips them (R_QUAD_MIP, with etl_fx_mip 1):
     read at full size at any distance, a far wood_mrk (150 units and more) showed single
     bright texels where the game shows their average. Close up and at ~95 units ours and
     the game's add the same, in a dark room and a lit one (marks25 INDEX).
     marks25's mip did nothing: an effect picture (IT_SPRITE) was read through the clamp
     sampler of 2D pictures and fonts, whose maxLod is 0. Effect pictures now carry
     IF_MIPPED_CLAMP (vkpt: its own clamp sampler with mips; their mips made of numbers
     as GL1's with pt_q3_mips_in_numbers), and the level is the screen's (the output
     height, not DLSS's render height) with pt_texture_lod_bias (review_day/fixes/mip27). */
static void etl_add_stage_quads(void)
{
    if (etl_fx_stages->integer <= 0)
        return;
    static cvar_t *effect_numbers;
    if (!effect_numbers)
        effect_numbers = Cvar_FindVar("pt_q3_effect_numbers");
    const bool soft_ok = etl_fx_soft_add->integer > 0 && effect_numbers && effect_numbers->value > 0;
    const int n = etl.num_quads;
    for (int i = 0; i < n; i++) {
        const int fx0 = etl_quad_fx[i];
        if (fx0 < 0 || fx0 >= etl.numfx)
            continue;
        bool chained = false;
        for (int fx = etl_fx_stage_entry(fx0); fx >= 0; fx = etl_fx_stage_entry(fx)) {
            // an added stage only the game's way (above)
            if (etl.fx[fx].blend == DECAL_ADD && (!etl.fx[fx].soft_add || !soft_ok))
                continue;
            if (etl.fx[fx0].handle)
                etl.fx[fx].handle = etl.fx[fx0].handle;
            r_quad_t *q = etl_new_quad(fx, etl_quad_rgba[i]);
            if (!q)
                return;
            const r_quad_t *o = &etl_quads[i];
            memcpy(q->corner, o->corner, sizeof(q->corner));
            memcpy(q->st, o->st, sizeof(q->st));
            q->flags |= (o->flags & (R_QUAD_ST | R_QUAD_CLAMP)) | (etl_fx_mip->integer > 0 ? R_QUAD_MIP : 0) | R_QUAD_STAGE;
            q->alpha *= etl_quad_fade[i];
            etl_quad_fade[etl.num_quads - 1] = etl_quad_fade[i];
            chained = true;
        }
        if (chained && etl_fx_mip->integer > 0)
            etl_quads[i].flags |= R_QUAD_MIP;
    }
}

// etl_fxlog (veil probe): this frame's quads by shader - how many, how near the eye, how many envelop it
static void etl_fxlog_frame(const ete_view_t *view)
{
    typedef struct { int n, env, near64; float amin, amax, asum_env, dmin, hmax; } acc_t;
    static acc_t acc[ETL_FX_SHADERS];
    memset(acc, 0, sizeof(acc));
    int shown = 0;
    Com_Printf("FXLOG view %d eye %.2f %.2f %.2f angles %.3f %.3f %.3f fov %.3f %.3f size %dx%d quads %d\n", view ? view->time : -1,
               etl.view_origin[0], etl.view_origin[1], etl.view_origin[2], etl.view_angles[0], etl.view_angles[1], etl.view_angles[2],
               cl.refdef.fov_x, cl.refdef.fov_y, cl.refdef.width, cl.refdef.height, etl.num_quads);
    for (int i = 0; i < etl.num_quads; i++) {
        const r_quad_t *q = &etl_quads[i];
        const int fx = etl_quad_fx[i];
        if (fx < 0 || fx >= ETL_FX_SHADERS)
            continue;
        vec3_t c = { 0, 0, 0 }, d;
        for (int k = 0; k < 4; k++)
            VectorAdd(c, q->corner[k], c);
        VectorScale(c, 0.25f, c);
        float h = 0;
        for (int k = 0; k < 4; k++) {
            VectorSubtract(q->corner[k], c, d);
            h = max(h, VectorLength(d));
        }
        VectorSubtract(c, etl.view_origin, d);
        const float dist = VectorLength(d);
        acc_t *a = &acc[fx];
        if (!a->n) { a->amin = 9; a->dmin = 1e9f; }
        a->n++;
        a->amin = min(a->amin, q->alpha); a->amax = max(a->amax, q->alpha);
        a->dmin = min(a->dmin, dist); a->hmax = max(a->hmax, h);
        if (dist < 64) a->near64++;
        // the eye inside the card's circle (a card facing the eye and wider than its distance fills the view)
        if (dist < h) { a->env++; a->asum_env += q->alpha; }
        if (etl_fxlog_all->integer && dist < etl_fxlog_all->value) {
            Com_Printf("FXQ %s %.4f %08x %d", etl.fx[fx].name, q->alpha, q->rgba, q->flags);
            for (int k = 0; k < 4; k++)
                Com_Printf(" %.2f %.2f %.2f %.3f %.3f", q->corner[k][0], q->corner[k][1], q->corner[k][2], q->st[k][0], q->st[k][1]);
            Com_Printf("\n");
        }
        if (dist < 1.5f * h && shown < 24 && etl_fxlog->integer >= 1) {
            shown++;
            vec3_t e1, e2, nrm, fwd, rt, up;
            AngleVectors(etl.view_angles, fwd, rt, up);
            VectorSubtract(q->corner[1], q->corner[0], e1);
            VectorSubtract(q->corner[2], q->corner[0], e2);
            CrossProduct(e1, e2, nrm);
            VectorNormalize(nrm);
            float dmin = 1e9f, dmax = -1e9f;
            for (int k = 0; k < 4; k++) {
                vec3_t o;
                VectorSubtract(q->corner[k], etl.view_origin, o);
                dmin = min(dmin, DotProduct(o, fwd)); dmax = max(dmax, DotProduct(o, fwd));
            }
            Com_Printf("FXLOG  near %s dist %.1f half %.1f alpha %.3f rgba %08x blend %d fwd/right/up %.1f %.1f %.1f depth %.1f..%.1f |n.f| %.2f\n",
                       etl.fx[fx].name, dist, h, q->alpha, q->rgba, q->blend, DotProduct(d, fwd), DotProduct(d, rt), DotProduct(d, up),
                       dmin, dmax, fabsf(DotProduct(nrm, fwd)));
        }
    }
    for (int fx = 0; fx < etl.numfx; fx++)
        if (acc[fx].n)
            Com_Printf("FXLOG  shader %-28s n %4d near64 %3d envelop %3d (alpha sum %.2f) alpha %.3f-%.3f dmin %.1f halfmax %.1f\n",
                       etl.fx[fx].name, acc[fx].n, acc[fx].near64, acc[fx].env, acc[fx].asum_env, acc[fx].amin, acc[fx].amax,
                       acc[fx].dmin, acc[fx].hmax);
}

// a sprite: a square facing the view, turned by its rotation
static void etl_add_sprite(const ete_view_t *view, const ete_entity_t *e)
{
    const int fx = etl_fx_shader(e->shader_name);
    if (fx < 0 || e->radius <= 0) {
        etl.fx_dropped++;
        return;
    }
    if (e->custom_shader > 0)
        etl.fx[fx].handle = e->custom_shader;
    r_quad_t *q = etl_new_quad(fx, e->shader_rgba);
    if (!q)
        return;

    // its half-width toward the view's left, and up, turned
    const float a = DEG2RAD(e->rotation), c = cosf(a) * e->radius, sn = sinf(a) * e->radius;
    vec3_t left, up;
    for (int i = 0; i < 3; i++) {
        left[i] = c * view->axis[1][i] - sn * view->axis[2][i];
        up[i] = c * view->axis[2][i] + sn * view->axis[1][i];
    }
    // corners as r_quad_t has them: the image's (0, 1), (0, 0), (1, 0), (1, 1)
    for (int i = 0; i < 3; i++) {
        q->corner[0][i] = e->origin[i] + left[i] - up[i];
        q->corner[1][i] = e->origin[i] + left[i] + up[i];
        q->corner[2][i] = e->origin[i] - left[i] + up[i];
        q->corner[3][i] = e->origin[i] - left[i] - up[i];
    }
}

/* THE RIPPLE ON THE WATER (etl_splash; 2026-12-23, review_day/fixes/glass33). A bullet into water leaves
   ET's spray and a ring of ripples (cg_weapons.c CG_WaterRipple: an RT_SPLASH entity, wakeAnim, growing and
   fading as an LE_SCALE_FADE). GL1 draws it as a flat square of its radius on the world's x-y plane at its
   origin (tr_surface.c RB_SurfaceSplash). Ours drew no RT_SPLASH at all (etl_show's "not drawn: splash"):
   etl_base's pool showed the spray only, no rings. 1: that square, a quarter unit over its origin (the water
   it lies on), its picture stretched as the shader's tcMod stretch says (wakeAnim: sin 0 1 0 .25, the rings
   growing; on ET's view clock - GL1 leaves the entity's shaderTime out), clamped as its clampmap. 0: not
   drawn, as before. */
static void etl_add_splash(const ete_view_t *view, const ete_entity_t *e)
{
    const int fx = etl_fx_shader(e->shader_name);
    if (fx < 0 || e->radius <= 0) {
        etl.fx_dropped++;
        return;
    }
    if (e->custom_shader > 0)
        etl.fx[fx].handle = e->custom_shader;
    r_quad_t *q = etl_new_quad(fx, e->shader_rgba);
    if (!q)
        return;
    // RB_AddQuadStamp(origin, left (-r, 0, 0), up (0, r, 0)): (s, t) (0, 0) at origin + left + up; as r_quad_t
    // has them, (0, 1) (0, 0) (1, 0) (1, 1)
    const float r = e->radius, x = e->origin[0], y = e->origin[1], z = e->origin[2] + 0.25f;
    VectorSet(q->corner[0], x - r, y - r, z);
    VectorSet(q->corner[1], x - r, y + r, z);
    VectorSet(q->corner[2], x + r, y + r, z);
    VectorSet(q->corner[3], x + r, y - r, z);
    static const float corner_st[4][2] = { { 0, 1 }, { 0, 0 }, { 1, 0 }, { 1, 1 } };
    float k = 1;
    const q3shader_t *sh = e->shader_name ? Q3Shader_Find(e->shader_name) : NULL;
    for (int m = 0; sh && sh->num_stages > 0 && m < sh->stages[0].num_tcmods; m++)
        if (sh->stages[0].tcmods[m].type == Q3TCMOD_STRETCH) {
            const float w = Q3Shader_EvalWave(&sh->stages[0].tcmods[m].wave, view->time * 0.001f);
            k = fabsf(w) > 1e-3f ? 1.0f / w : 1000.0f;
        }
    for (int c = 0; c < 4; c++)
        for (int a = 0; a < 2; a++)
            q->st[c][a] = min(max((corner_st[c][a] - 0.5f) * k + 0.5f, -8.0f), 8.0f);
    q->flags |= R_QUAD_ST | R_QUAD_CLAMP;
}

static void etl_quad_corner(r_quad_t *q, int k, const ete_poly_vert_t *v)
{
    VectorCopy(v->xyz, q->corner[k]);
    q->st[k][0] = v->st[0];
    q->st[k][1] = v->st[1];
}

/* A raindrop (cg_atmospheric.c: its tip, then its base's two ends, 2-4
   units apart): far thinner than a pixel past a few metres. A rasteriser
   still lights a faint line of pixels; the path tracer's sprites are hit by
   rays, which miss it. Its base is kept at least about a pixel wide at its
   distance, so the rain shows as streaks (never more than a stock client's
   nearest drops).
   Its opacity (etl_rain_alpha, 2026-12-20): the quad takes its first
   corner's alpha, the tip's (100 of 255 at most), for the whole drop, where
   the game's blends from the tip's to its base's (200 of 255), and the
   picture's own alpha (gfx/misc/raindrop.tga, at most 105 of 255) is all at
   the base end. Above 0: the base's alpha times etl_rain_alpha, for the
   whole drop: 1 the game's at its base (twice today's), more for heavier
   rain. Held to 2, which keeps the picture's alpha times it under 1. 0 = the
   tip's, as before. */
static void etl_widen_drop(r_quad_t *q, byte base_alpha)
{
    if (etl_rain_alpha->value > 0)
        q->alpha = min(etl_rain_alpha->value * base_alpha / 255.0f, 2.0f);

    vec3_t mid, half;
    VectorAdd(q->corner[1], q->corner[2], mid);
    VectorScale(mid, 0.5f, mid);
    VectorSubtract(q->corner[2], mid, half);
    const float len = VectorLength(half);
    const float dist = Distance(mid, etl.view_origin);
    const float fov = etl.view_fov_y > 1 && etl.view_fov_y < 179 ? etl.view_fov_y : 75.0f;
    const float pixel = 2.0f * dist * tanf(DEG2RAD(fov) * 0.5f) / max(r_config.height, 1);
    const float want = 0.5f * etl_rain_width->value * pixel;    // half a base
    if (len <= 0.0f || len >= want)
        return;
    VectorScale(half, want / len, half);
    VectorSubtract(mid, half, q->corner[1]);
    VectorAdd(mid, half, q->corner[2]);
    VectorCopy(q->corner[2], q->corner[3]);
    if (etl_show->integer > 2 && cls.realtime - etl.rain_shown >= 1000) {
        etl.rain_shown = cls.realtime;
        Com_Printf("ET: a raindrop %.0f away, base %.2f -> %.2f units, rgba %08x alpha %.2f\n", dist, 2 * len, 2 * want,
                   q->rgba, q->alpha);
    }
}

/* A RAIL CORE (2026-12-17): ET's beam strip - railgun's crane cable, a
   misc_beam (cg_ents.c CG_Beam_2), and the cgame's rail trails. Drawn as GL1
   draws it (tr_surface.c RB_SurfaceRailCore, DoRailCore): a strip from
   old_origin to origin, turned to face the eye along it, `frame` units to
   each side (1 when unset), its picture repeated every `radius` units (256
   when unset) along it. Until now every entity that was not a model was
   skipped, and the crane's cable was missing. In pieces of at most six
   repeats, as a quad's texture coordinates stay within 8 of 0; each piece at
   least a pixel wide at its distance, or the rays miss a far cable.
   It takes the map's fog at its own depth with the other effects
   (pt_fog_q3_effects, q3_compose.glsl q3_compose_fog_effects); without that it
   was a black line where the game's is fog grey. etl_rails 0 = not drawn. */
static void etl_add_rail(const ete_entity_t *e)
{
    const int fx = etl_fx_shader(e->shader_name);
    if (fx < 0) {
        etl.fx_dropped++;
        return;
    }
    if (e->custom_shader > 0)
        etl.fx[fx].handle = e->custom_shader;
    vec3_t dir, to_start, to_end, side;
    VectorSubtract(e->origin, e->old_origin, dir);
    const float len = VectorNormalize(dir);
    VectorSubtract(e->old_origin, etl.view_origin, to_start);
    VectorSubtract(e->origin, etl.view_origin, to_end);
    VectorNormalize(to_start);
    VectorNormalize(to_end);
    CrossProduct(to_start, to_end, side);
    if (len < 1.0f || VectorNormalize(side) < 1e-6f)
        return;     // no length, or seen end on

    const float half = e->frame > 0 ? (float)e->frame : 1.0f;
    const float tile = e->radius > 0 ? e->radius : 256.0f;
    const float repeats = len / tile;
    const int pieces = max(1, (int)ceilf(repeats / 6.0f));
    const float fov = etl.view_fov_y > 1 && etl.view_fov_y < 179 ? etl.view_fov_y : 75.0f;
    const float pixel_per_unit = 2.0f * tanf(DEG2RAD(fov) * 0.5f) / max(r_config.height, 1);

    for (int i = 0; i < pieces; i++) {
        r_quad_t *q = etl_new_quad(fx, e->shader_rgba);
        if (!q)
            return;
        const float f0 = (float)i / pieces, f1 = (float)(i + 1) / pieces;
        vec3_t p0, p1, mid;
        VectorMA(e->old_origin, len * f0, dir, p0);
        VectorMA(e->old_origin, len * f1, dir, p1);
        VectorAdd(p0, p1, mid);
        VectorScale(mid, 0.5f, mid);
        const float w = max(half, 0.5f * pixel_per_unit * Distance(mid, etl.view_origin));
        // corners as r_quad_t has them; s along the strip, t across it (DoRailCore)
        const float s0 = repeats * f0, s1 = repeats * f1, base = floorf(s0);
        for (int k = 0; k < 3; k++) {
            q->corner[0][k] = p0[k] - w * side[k];
            q->corner[1][k] = p0[k] + w * side[k];
            q->corner[2][k] = p1[k] + w * side[k];
            q->corner[3][k] = p1[k] - w * side[k];
        }
        q->st[0][0] = s0 - base; q->st[0][1] = 1;
        q->st[1][0] = s0 - base; q->st[1][1] = 0;
        q->st[2][0] = s1 - base; q->st[2][1] = 0;
        q->st[3][0] = s1 - base; q->st[3][1] = 1;
        q->flags |= R_QUAD_ST;
    }
}

/* A TRACER AS GL1 ADDS IT (etl_fx_add_gl1, 2026-12-25, review_day/fixes/thin52). The game's
   tracer (cg_weapons.c CG_DrawTracer, CG_AddMovingTracer: gfx/misc/tracer, blendFunc GL_ONE
   GL_ONE, tracer2.jpg, a round orange glow) is a poly 160 units long and 1.6 wide flying 4500
   units a second along itself. Side-on 450 units off over fueldump's snow the game showed a
   thin orange streak ~180 pixels long, red +56 along it and +135 at its middle, in a third
   of the frames; ours a faint short one (+24, +47). Two causes:
   - GL1 ADDS IT IN FULL: s + what is behind. Ours laid it as a soft add (etl_fx_add_numbers:
     s + (1 - s) x behind), short by s x behind - two thirds of a dim streak over the snow
     (~0.7). 1: a plain add's poly is marked (R_QUAD_PLAIN_ADD): vkpt compositing.comp
     q3_layer_in_numbers lets all of what is behind through, s + behind in the screen's
     numbers, clipped at full scale as GL1's screen is.
   - RAY RECONSTRUCTION'S EFFECTS LAYER KEPT LITTLE OF IT: RR's upscale is temporal, and a
     2-pixel line ~100 pixels further on each frame finds no history of itself (offline A/B:
     peak +32 in the layer, +86 with the effects in the colour). (tracer56) vkpt
     pt_q3_plain_after_rr: a pixel whose only effects are such polys is handed PAST RR and
     laid over its output (compositing.comp, tone_mapping_apply.comp), the picture read across
     the display pixel as GL1's anisotropic filter reads it; online side-on over snow red +55
     -> ~+90 at the middle of a whole tracer (stock +137), over the sky as stock.
   Polys of a plain-add shader only (the tracers, the bullet debris of the same shader).
   1 (alone): the add above. pt_q3_plain_after_rr above 0 marks them too, the mark being how
   the renderer tells them. 0 (and pt_q3_plain_after_rr 0) = as before. */
static cvar_t *etl_fx_add_gl1;

static bool etl_plain_add_marked(void)
{
    static cvar_t *after_rr;
    if (etl_fx_add_gl1 && etl_fx_add_gl1->integer > 0)
        return true;
    if (!after_rr)
        after_rr = Cvar_FindVar("pt_q3_plain_after_rr");   // the renderer's (vkpt global_ubo.h)
    return after_rr && after_rr->value > 0.0f;
}

static void etl_poly_gl1_add(r_quad_t *q, int fx)
{
    if (etl.fx[fx].plain_add && (q->flags & R_QUAD_SOFT_ADD) && q->blend == DECAL_ADD && etl_plain_add_marked())
        q->flags |= R_QUAD_PLAIN_ADD;
}

// a poly: a convex fan, or triangles, in quads of their own texture coordinates
static void etl_add_poly(const ete_scene_t *scene, const ete_poly_t *p)
{
    if (p->num_verts < 3 || p->first_vert < 0 || p->first_vert + p->num_verts > scene->num_poly_verts)
        return;
    const int fx = etl_fx_shader(p->shader_name);
    if (fx < 0) {
        etl.fx_dropped++;
        return;
    }
    if (p->shader > 0)
        etl.fx[fx].handle = p->shader;
    const ete_poly_vert_t *v = &scene->poly_verts[p->first_vert];

    if (p->num_indexes >= 3) {
        if (p->first_index < 0 || p->first_index + p->num_indexes > scene->num_poly_indexes)
            return;
        const int *ix = &scene->poly_indexes[p->first_index];
        for (int t = 0; t + 2 < p->num_indexes; t += 3) {
            if (ix[t] < 0 || ix[t] >= p->num_verts || ix[t + 1] < 0 || ix[t + 1] >= p->num_verts ||
                ix[t + 2] < 0 || ix[t + 2] >= p->num_verts)
                continue;
            r_quad_t *q = etl_new_quad(fx, v[ix[t]].rgba);
            if (!q)
                return;
            q->flags |= R_QUAD_ST;
            etl_quad_corner(q, 0, &v[ix[t]]);
            etl_quad_corner(q, 1, &v[ix[t + 1]]);
            etl_quad_corner(q, 2, &v[ix[t + 2]]);
            etl_quad_corner(q, 3, &v[ix[t + 2]]);
            if (etl.fx[fx].rain)
                etl_widen_drop(q, v[ix[t + 1]].rgba[3]);
            etl_poly_gl1_add(q, fx);
        }
        return;
    }
    // a fan: (0, i, i+1, i+2) are a convex quad of the same plane; a last
    // triangle repeats its corner
    for (int i = 1; i + 1 < p->num_verts; i += 2) {
        r_quad_t *q = etl_new_quad(fx, v[0].rgba);
        if (!q)
            return;
        q->flags |= R_QUAD_ST;
        etl_quad_corner(q, 0, &v[0]);
        etl_quad_corner(q, 1, &v[i]);
        etl_quad_corner(q, 2, &v[i + 1]);
        etl_quad_corner(q, 3, &v[i + 2 < p->num_verts ? i + 2 : i + 1]);
        etl_poly_gl1_add(q, fx);
    }
}

/* ET's decals. A bullet hole is a square on the surface it hit: drawn as it
   is. A scorch or blood (one point) is ET's box round the point, projected on
   every surface inside: here a square of its size on the nearest surface
   the box reaches (straight down first, as ET casts them). Raised a little off
   the surface. */
/* ... BUT A FOUR-POINT DECAL IS NOT ALWAYS ON ITS SURFACE (etl_decals_project;
   2026-12-22, review_day/fixes/light15). A player's shadow blob (cg_shadows 1:
   cg_players.c CG_PlayerShadow, CG_ImpactMark markShadowTorso / markShadowFoot)
   is a square of 18 or 10 round the torso or a foot, 18 units over the ground,
   with a projection (0 0 -1) 64 long: GL1 casts it down onto the floor
   (tr_decals.c RE_ProjectDecal). Drawn where its points are, the player's own
   torso blob hung in the air a few units under the eye, and whenever the eye
   dropped toward it - the landing after a jump or a setviewpos, a grenade's
   knockback - it covered the lower half of the view: goldrush, the floor's
   mean 45 -> 38 for half a second after a landing, 45 -> 22 for a frame or
   two after a near grenade (flash14's "dark frame"), and one level always
   (45.2 where cg_shadows 0 gives 46.2). 1: the square moved along its
   projection to the first solid its middle meets within its length (a bullet
   hole's is on its wall already and moves by nothing). 0: where its points are,
   as before. */
static int etl_decal_mover_hit(const ete_scene_t *scene, const vec3_t mid, const vec3_t way, float len, float *frac);
static void etl_decal_to_mover(const ete_scene_t *scene, int n, etl_decal_t *dec);
/* MARKS CUT TO THEIR SURFACES (etl_decals_clip; 2026-12-23, review_day/fixes/glass33). A mark was one
   square at ET's four points moved onto the first solid along its projection (or, for a scorch, a
   square on the nearest surface): drawn whole past the edge of the wall it hit and over surfaces the
   game keeps free of marks - supply's ceiling light panels (light_xlight_2500, surfaceparm nomarks: a
   shot at the fixture left a dark square over the glowing panel; review_day/fixes/ink31 crops/04b).
   GL1 projects a mark (tr_decals.c RE_ProjectDecal, R_ProjectDecalOntoSurface, ProjectDecalOntoWinding)
   onto every drawn surface its projector reaches - the square pushed along its projection for its
   depth (a scorch: the box round its point) - the world's and each brush model's in the scene,
   leaving out nomarks / noimpact / fog shaders and the faces turned away, and cuts it to each one's
   polygons; past the projection's middle it fades (2 x the distance left to its back over its depth;
   a scorch by its distance from the face's plane). 1: the same, on bsp->faces (a triangle each;
   foliage and turning cards left out, as GL1 leaves out its foliage): the world's found through a
   grid of 128-unit columns built once a map (~2 MB), a brush model's (a breakable pane, a door) in
   its own space while it is in the scene. The pieces are drawn as quads of their own (s, t) 0.25 off
   their face, the fade per piece (the back half in two slabs); a brush model's go where the model
   is, and not while it is not in the scene (GL1's decal is the model's). A mark whose pieces do not
   fit ETL_DECAL_FRAGS is drawn as before. Live: the square is kept beside the pieces, and 0 draws it
   as before. CPU only, when a mark is placed. */
#define ETL_CLIP_VERTS  16
#define ETL_CLIP_TAKES  1       // etl_clip.ok: a face a mark may lie on (drawn, its shader takes marks)
#define ETL_CLIP_WORLD  2       // ... and the world's (not a brush model's)
static struct {
    const bsp_t *bsp;
    unsigned    checksum;
    int         numfaces;
    float       x0, y0, cell;
    int         nx, ny;
    int         *start;         // nx * ny + 1: each column's first entry in list
    int         *list;          // the world's faces in each column
    byte        *ok;            // per face: ETL_CLIP_*
    int         *seen, stamp;   // per face: the query it was last met in
    int         faces_ok;
    unsigned    build_ms;
} etl_clip;

static const float *etl_face_vert(const mface_t *f, int k)
{
    const msurfedge_t *se = &f->firstsurfedge[k];
    return se->edge->v[se->vert]->point;
}

// a face GL1 would project a mark on: drawn (not sky, nodraw, a fog volume's), not nomarks / noimpact
static bool etl_clip_shader_takes_marks(const mtexinfo_t *ti)
{
    if (ti->c.flags & (SURF_SKY | SURF_NODRAW))
        return false;
    char name[MAX_QPATH];
    if (!strncmp(ti->name, "../", 3))
        Q_strlcpy(name, ti->name + 3, sizeof(name));
    else
        Q_concat(name, sizeof(name), "textures/", ti->name);
    const q3shader_t *sh = Q3Shader_Find(name);
    return !sh || (!(sh->surface_flags & (Q3_SURF_NOMARKS | Q3_SURF_NOIMPACT)) && !(sh->content_flags & Q3_CONTENTS_FOG));
}

static bool etl_clip_build(void)
{
    const bsp_t *bsp = cl.bsp;
    if (etl_clip.bsp == bsp && etl_clip.checksum == bsp->checksum && etl_clip.numfaces == bsp->numfaces)
        return etl_clip.start != NULL;
    Z_Free(etl_clip.start);
    Z_Free(etl_clip.list);
    Z_Free(etl_clip.ok);
    Z_Free(etl_clip.seen);
    memset(&etl_clip, 0, sizeof(etl_clip));
    etl_clip.bsp = bsp;
    etl_clip.checksum = bsp->checksum;
    etl_clip.numfaces = bsp->numfaces;
    if (bsp->numfaces <= 0 || !bsp->faces)
        return false;
    const unsigned t0 = Sys_Milliseconds();
    const int nf = bsp->numfaces;
    byte *ok = Z_Malloc(nf);
    memset(ok, ETL_CLIP_TAKES | ETL_CLIP_WORLD, nf);
    // the brush models' own faces are not the world's (bsp_q3.c: the world's are everything no model owns)
    for (int m = 1; m < bsp->nummodels; m++) {
        const mmodel_t *mm = &bsp->models[m];
        if (!mm->firstface)
            continue;
        const int first = (int)(mm->firstface - bsp->faces);
        for (int i = max(first, 0); i < first + mm->numfaces && i < nf; i++)
            ok[i] &= ~ETL_CLIP_WORLD;
    }
    byte *tex = Z_Mallocz(max(bsp->numtexinfo, 1));    // 0 not yet asked, 1 takes marks, 2 not
    float mins[2] = { 1e30f, 1e30f }, maxs[2] = { -1e30f, -1e30f };
    for (int i = 0; i < nf; i++) {
        const mface_t *f = &bsp->faces[i];
        const int ti = f->texinfo ? (int)(f->texinfo - bsp->texinfo) : -1;
        if (ti < 0 || ti >= bsp->numtexinfo || f->numsurfedges != 3 || !f->plane || f->q3_foliage || f->q3_turn) {
            ok[i] = 0;
            continue;
        }
        if (!tex[ti])
            tex[ti] = etl_clip_shader_takes_marks(f->texinfo) ? 1 : 2;
        if (tex[ti] != 1) {
            ok[i] = 0;
            continue;
        }
        if (!(ok[i] & ETL_CLIP_WORLD))
            continue;
        for (int k = 0; k < 3; k++)
            for (int a = 0; a < 2; a++) {
                mins[a] = min(mins[a], etl_face_vert(f, k)[a]);
                maxs[a] = max(maxs[a], etl_face_vert(f, k)[a]);
            }
        etl_clip.faces_ok++;
    }
    Z_Free(tex);
    if (!etl_clip.faces_ok) {
        Z_Free(ok);
        return false;
    }
    float cell = 128.0f;
    while ((maxs[0] - mins[0]) / cell > 1024 || (maxs[1] - mins[1]) / cell > 1024)
        cell *= 2;
    etl_clip.cell = cell;
    etl_clip.x0 = mins[0];
    etl_clip.y0 = mins[1];
    etl_clip.nx = (int)((maxs[0] - mins[0]) / cell) + 1;
    etl_clip.ny = (int)((maxs[1] - mins[1]) / cell) + 1;
    const int ncol = etl_clip.nx * etl_clip.ny;
    int *start = Z_Mallocz(sizeof(int) * (ncol + 1));
    for (int pass = 0; pass < 2; pass++) {
        int *fill = NULL;
        if (pass == 1) {
            for (int c = 0; c < ncol; c++)
                start[c + 1] += start[c];
            etl_clip.list = Z_Malloc(sizeof(int) * max(start[ncol], 1));
            fill = Z_Malloc(sizeof(int) * ncol);
            memcpy(fill, start, sizeof(int) * ncol);
        }
        for (int i = 0; i < nf; i++) {
            if (ok[i] != (ETL_CLIP_TAKES | ETL_CLIP_WORLD))
                continue;
            const mface_t *f = &bsp->faces[i];
            float lo[2] = { 1e30f, 1e30f }, hi[2] = { -1e30f, -1e30f };
            for (int k = 0; k < 3; k++)
                for (int a = 0; a < 2; a++) {
                    lo[a] = min(lo[a], etl_face_vert(f, k)[a]);
                    hi[a] = max(hi[a], etl_face_vert(f, k)[a]);
                }
            const int x0 = (int)((lo[0] - etl_clip.x0) / cell), x1 = (int)((hi[0] - etl_clip.x0) / cell);
            const int y0 = (int)((lo[1] - etl_clip.y0) / cell), y1 = (int)((hi[1] - etl_clip.y0) / cell);
            for (int y = max(y0, 0); y <= min(y1, etl_clip.ny - 1); y++)
                for (int x = max(x0, 0); x <= min(x1, etl_clip.nx - 1); x++) {
                    const int c = y * etl_clip.nx + x;
                    if (pass == 0)
                        start[c + 1]++;
                    else
                        etl_clip.list[fill[c]++] = i;
                }
        }
        Z_Free(fill);
    }
    etl_clip.start = start;
    etl_clip.ok = ok;
    etl_clip.seen = Z_Mallocz(sizeof(int) * nf);
    etl_clip.build_ms = Sys_Milliseconds() - t0;
    if (etl_show->integer > 0)
        Com_Printf("ET: marks cut to their surfaces: %d of %d faces of the world take marks, %d x %d columns of %.0f, %d entries, %u ms\n",
                   etl_clip.faces_ok, nf, etl_clip.nx, etl_clip.ny, cell, start[ncol], etl_clip.build_ms);
    return true;
}

// GL1's ChopWindingBehindPlane: the part of the winding behind the plane (distance <= 0), none if no point is behind
static int etl_clip_chop(int n, const float in[][3], float out[][3], const float plane[4])
{
    float dist[ETL_CLIP_VERTS + 1];
    int side[ETL_CLIP_VERTS + 1], front = 0, back = 0, m = 0;
    if (n >= ETL_CLIP_VERTS - 1)
        return 0;
    for (int i = 0; i < n; i++) {
        dist[i] = DotProduct(in[i], plane) - plane[3];
        side[i] = dist[i] > 0 ? 1 : dist[i] < 0 ? -1 : 0;
        front += side[i] > 0;
        back += side[i] < 0;
    }
    dist[n] = dist[0];
    side[n] = side[0];
    if (!back)
        return 0;
    if (!front) {
        memcpy(out, in, sizeof(float) * 3 * n);
        return n;
    }
    for (int i = 0; i < n; i++) {
        const float *p1 = in[i], *p2 = in[(i + 1) % n];
        if (side[i] <= 0) {
            VectorCopy(p1, out[m]);     // (a macro: m once, after)
            m++;
        }
        if (side[i + 1] == 0 || side[i + 1] == side[i])
            continue;
        const float d = dist[i] - dist[i + 1];
        const float k = d != 0 ? dist[i] / d : 0;
        for (int j = 0; j < 3; j++)
            out[m][j] = p1[j] + k * (p2[j] - p1[j]);
        m++;
    }
    return m;
}

typedef struct {
    float   planes[6][4];
    vec3_t  mins, maxs, center;
    float   radius;
    bool    omni;
    vec3_t  p;                  // unidirectional: the projection (unit) ...
    float   depth, back;        // ... its depth, and its back plane's distance along it
    vec3_t  o, ds, dt;          // (s, t) = (x - o) . ds, (x - o) . dt
    float   r;                  // omnidirectional: the box's half size
    int     bmodel;             // the space it is in: 0 the world's, n brush model *n's
} etl_projector_t;

/* GL1's projector of a mark (RE_ProjectDecal), from its points and projection - in the world's space, or a brush
   model's (the points and the projection already taken into it). false: it cannot be made */
static bool etl_projector_make(etl_projector_t *dp, int num_points, const float pts[4][3], const float proj[4])
{
    memset(dp, 0, sizeof(*dp));
    if (num_points == 4) {
        VectorCopy(proj, dp->p);
        if (VectorNormalize(dp->p) <= 0)
            return false;
        dp->depth = proj[3];
        vec3_t c = { 0, 0, 0 };
        for (int k = 0; k < 4; k++)
            VectorAdd(c, pts[k], c);
        VectorScale(c, 0.25f, c);
        // front (the points' plane, facing back along the projection) and back (its depth on)
        VectorNegate(dp->p, dp->planes[0]);
        dp->planes[0][3] = DotProduct(dp->planes[0], pts[0]);
        VectorCopy(dp->p, dp->planes[1]);
        dp->back = dp->planes[1][3] = DotProduct(dp->p, pts[0]) + dp->depth;
        // the sides: each edge drawn out along the projection, facing out
        for (int i = 0; i < 4; i++) {
            vec3_t e, n;
            VectorSubtract(pts[(i + 1) % 4], pts[i], e);
            CrossProduct(e, dp->p, n);
            if (VectorNormalize(n) <= 0)
                return false;
            if (DotProduct(n, c) - DotProduct(n, pts[i]) > 0)
                VectorNegate(n, n);
            VectorCopy(n, dp->planes[2 + i]);
            dp->planes[2 + i][3] = DotProduct(n, pts[i]);
        }
        ClearBounds(dp->mins, dp->maxs);
        for (int k = 0; k < 4; k++) {
            vec3_t e;
            AddPointToBounds(pts[k], dp->mins, dp->maxs);
            VectorMA(pts[k], dp->depth, dp->p, e);
            AddPointToBounds(e, dp->mins, dp->maxs);
        }
        // (s, t): ET's (0, 0) at point 0, (1, 0) at point 3, (0, 1) at point 1, along the projection unchanged
        vec3_t es, et;
        VectorSubtract(pts[3], pts[0], es);
        VectorSubtract(pts[1], pts[0], et);
        CrossProduct(et, dp->p, dp->ds);
        CrossProduct(dp->p, es, dp->dt);
        const float det = DotProduct(es, dp->ds);
        if (fabsf(det) < 1e-6f)
            return false;
        VectorScale(dp->ds, 1.0f / det, dp->ds);
        VectorScale(dp->dt, 1.0f / det, dp->dt);
        VectorCopy(pts[0], dp->o);
    } else if (num_points == 1) {
        dp->omni = true;
        dp->r = proj[3];
        static const float box[6][3] = { { 0, 0, 1 }, { 0, 0, -1 }, { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 } };
        for (int i = 0; i < 6; i++) {
            VectorCopy(box[i], dp->planes[i]);
            dp->planes[i][3] = DotProduct(box[i], pts[0]) + dp->r;
        }
        for (int a = 0; a < 3; a++) {
            dp->mins[a] = pts[0][a] - dp->r;
            dp->maxs[a] = pts[0][a] + dp->r;
        }
    } else {
        return false;
    }
    VectorAdd(dp->mins, dp->maxs, dp->center);
    VectorScale(dp->center, 0.5f, dp->center);
    vec3_t h;
    VectorSubtract(dp->maxs, dp->center, h);
    dp->radius = VectorLength(h);
    return true;
}

// one piece (a convex polygon on face normal n) as quads of a fan, 0.25 off the face; false: no room
static bool etl_clip_emit(const etl_projector_t *dp, int n, const float pts[][3], const float normal[3], float alpha, float pd, int axis, int *count)
{
    for (int i = 1; i + 1 < n; i += 2) {
        if (*count >= ETL_DECAL_FRAGS)
            return false;
        etl_decal_frag_t *fr = &etl_clip_frags[(*count)++];
        const int idx[4] = { 0, i, i + 1, i + 2 < n ? i + 2 : i + 1 };
        for (int k = 0; k < 4; k++) {
            const float *x = pts[idx[k]];
            float s, t;
            if (!dp->omni) {
                vec3_t rel;
                VectorSubtract(x, dp->o, rel);
                s = DotProduct(rel, dp->ds);
                t = DotProduct(rel, dp->dt);
            } else {
                // GL1's omnidirectional texture matrices: the plane of the face's main axis, from the box's corner
                // (centre - r, centre - r, centre + r), 1 / 2r a unit
                const float k2 = 0.5f / dp->r;
                const float cx = dp->center[0] - dp->r, cy = dp->center[1] - dp->r, cz = dp->center[2] + dp->r;
                if (axis == 0) {
                    s = (x[1] - cy) * k2;
                    t = (x[2] - cz) * k2;
                } else if (axis == 1) {
                    s = (x[0] - cx) * k2;
                    t = (x[2] - cz) * k2;
                } else {
                    s = (x[0] - cx) * k2;
                    t = (x[1] - cy) * k2;
                }
            }
            VectorMA(x, 0.25f, normal, fr->corner[k]);
            fr->st[k][0] = s;
            fr->st[k][1] = t;
        }
        fr->alpha = alpha;
        fr->pd = pd;
        VectorCopy(normal, fr->normal);
        fr->bmodel = dp->bmodel;
    }
    return true;
}

/* THE PIECES MERGED (2026-12-23, review_day/fixes/clip35). Each cut triangle was a piece of its own: a
   scorch (r 64-128) on supply's wall corner was 234-237 quads every frame of its life, against the frame's
   ETL_MAX_QUADS 4096 shared with the marks' further stages and every other mark, and the ring of
   ETL_FRAG_POOL (69 such scorches filled it). The pieces on one plane with one fade (a scorch's is its
   plane's distance; a hole's slab) are one polygon cut by the same planes: two of them are joined while
   what they make stays convex - their hull no bigger than the two (so a T-junction between them does not
   stop it), at most ETL_CLIP_VERTS corners - then drawn as the quads of its fan. Their (s, t) come from
   the corners, so nothing moves. Curves, meshes and terrain (a plane a triangle) keep their pieces.
   etl_decals_clip_raw 1: none joined, no share, the old square back when the ring wrote over its pieces,
   explosions kept off every face turned down - as ff651445 (a test). */
#define ETL_CLIP_POLYS  1024
typedef struct {
    float   v[ETL_CLIP_VERTS][3];
    int     n;
    float   normal[3], dist;
    float   alpha, pd;
    int     axis;
    int     proj;           // its projector in etl_clip_projs (0 the world's, then a brush model's each)
} etl_clip_poly_t;
static etl_clip_poly_t etl_clip_polys[ETL_CLIP_POLYS];
static int etl_clip_npolys;
#define ETL_CLIP_PROJS  64
static etl_projector_t etl_clip_projs[ETL_CLIP_PROJS];
static int etl_clip_nprojs;

static bool etl_clip_poly_add(int n, const float pts[][3], const float normal[3], float alpha, float pd, int axis)
{
    if (etl_clip_npolys >= ETL_CLIP_POLYS || n < 3 || n > ETL_CLIP_VERTS)
        return false;
    etl_clip_poly_t *p = &etl_clip_polys[etl_clip_npolys++];
    memcpy(p->v, pts, sizeof(float) * 3 * n);
    p->n = n;
    VectorCopy(normal, p->normal);
    p->dist = DotProduct(pts[0], normal);
    p->alpha = alpha;
    p->pd = pd;
    p->axis = axis;
    p->proj = etl_clip_nprojs - 1;
    return true;
}

// the corners of a polygon on normal n with its collinear and repeated ones left out: how many are left
static int etl_clip_simplify(int n, float v[][3], const float normal[3])
{
    for (bool again = true; again && n >= 3;) {
        again = false;
        for (int k = 0; k < n; k++) {
            const float *a = v[(k + n - 1) % n], *b = v[k], *c = v[(k + 1) % n];
            vec3_t e1, e2, x;
            VectorSubtract(b, a, e1);
            VectorSubtract(c, b, e2);
            CrossProduct(e1, e2, x);
            const float l1 = VectorLength(e1), l2 = VectorLength(e2);
            if (l1 < 0.02f || l2 < 0.02f || fabsf(DotProduct(x, normal)) < 1e-4f * l1 * l2) {
                memmove(v[k], v[k + 1], sizeof(float) * 3 * (n - 1 - k));
                n--;
                again = true;
                break;
            }
        }
    }
    return n;
}

// a polygon's area (corners on one plane)
static float etl_clip_area(int n, const float v[][3])
{
    vec3_t sum = { 0, 0, 0 };
    for (int k = 1; k + 1 < n; k++) {
        vec3_t e1, e2, x;
        VectorSubtract(v[k], v[0], e1);
        VectorSubtract(v[k + 1], v[0], e2);
        CrossProduct(e1, e2, x);
        VectorAdd(sum, x, sum);
    }
    return 0.5f * VectorLength(sum);
}

static int etl_clip_hull_cmp(const void *pa, const void *pb)
{
    const float *a = pa, *b = pb;
    return a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : a[1] < b[1] ? -1 : a[1] > b[1] ? 1 : 0;
}

/* polygon b joined onto a when what they make is convex - their convex hull no bigger than the two together (so they
   touch and leave no gap; a T-junction on their common edge does not matter): true and a is that hull, wound as a was */
static bool etl_clip_join(etl_clip_poly_t *a, const etl_clip_poly_t *b)
{
    const float area = etl_clip_area(a->n, (const float (*)[3])a->v) + etl_clip_area(b->n, (const float (*)[3])b->v);
    // the plane's own axes, from a's first corner
    vec3_t u, w;
    MakeNormalVectors(a->normal, u, w);
    float p[2 * ETL_CLIP_VERTS][5];     // u, w, and the corner
    int n = 0;
    for (int k = 0; k < a->n; k++, n++) {
        p[n][0] = DotProduct(a->v[k], u); p[n][1] = DotProduct(a->v[k], w);
        VectorCopy(a->v[k], &p[n][2]);
    }
    for (int k = 0; k < b->n; k++, n++) {
        p[n][0] = DotProduct(b->v[k], u); p[n][1] = DotProduct(b->v[k], w);
        VectorCopy(b->v[k], &p[n][2]);
    }
    qsort(p, n, sizeof(p[0]), etl_clip_hull_cmp);
    // Andrew's monotone chain (counter-clockwise in (u, w))
    int h[4 * ETL_CLIP_VERTS], m = 0;
#define ETL_HULL_TURN(o, x, y) ((p[x][0] - p[o][0]) * (p[y][1] - p[o][1]) - (p[x][1] - p[o][1]) * (p[y][0] - p[o][0]))
    for (int i = 0; i < n; i++) {
        while (m >= 2 && ETL_HULL_TURN(h[m - 2], h[m - 1], i) <= 1e-3f)
            m--;
        h[m++] = i;
    }
    for (int i = n - 2, lo = m + 1; i >= 0; i--) {
        while (m >= lo && ETL_HULL_TURN(h[m - 2], h[m - 1], i) <= 1e-3f)
            m--;
        h[m++] = i;
    }
#undef ETL_HULL_TURN
    m--;                    // the first again at the end
    if (m < 3 || m > ETL_CLIP_VERTS)
        return false;
    float out[ETL_CLIP_VERTS][3];
    for (int k = 0; k < m; k++)
        VectorCopy(&p[h[k]][2], out[k]);
    m = etl_clip_simplify(m, out, a->normal);
    if (m < 3)
        return false;
    const float hull = etl_clip_area(m, (const float (*)[3])out);
    if (hull > area * 1.002f + 0.05f)
        return false;       // a gap or a notch: not convex together
    // wound as a was (its corners turn about its normal one way)
    vec3_t e1, e2, x, y;
    VectorSubtract(a->v[1], a->v[0], e1);
    VectorSubtract(a->v[2], a->v[1], e2);
    CrossProduct(e1, e2, x);
    VectorSubtract(out[1], out[0], e1);
    VectorSubtract(out[2], out[1], e2);
    CrossProduct(e1, e2, y);
    if (DotProduct(x, a->normal) * DotProduct(y, a->normal) < 0)
        for (int k = 0; k < m / 2; k++) {
            vec3_t t;
            VectorCopy(out[k], t);
            VectorCopy(out[m - 1 - k], out[k]);
            VectorCopy(t, out[m - 1 - k]);
        }
    memcpy(a->v, out, sizeof(float) * 3 * m);
    a->n = m;
    return true;
}

/* A MARK'S SHARE OF THE FRAME (clip35). An explosion's scorch on a corner with grass tufts and rocks round it (misc_model
   meshes: a plane a triangle, nothing to join; GL1 puts the scorch on every one of their triangles that faces any way) was
   293 polygons, 236 joined, more than 256 quads: drawn as its old square. GL1 keeps 1024 pieces for the whole world and
   drops the oldest. Here a mark keeps at most ETL_DECAL_CAP quads, its biggest polygons first (area x fade): what is left
   out is the smallest slivers on the meshes. 20 such scorches with every hole in view stay inside ETL_MAX_QUADS. */
#define ETL_DECAL_CAP   96
static int etl_clip_dropped;        // the polygons left out of the mark being placed

static float etl_clip_poly_weight(const etl_clip_poly_t *a)
{
    return etl_clip_area(a->n, (const float (*)[3])a->v) * a->alpha;
}

static int etl_clip_poly_cmp(const void *pa, const void *pb)
{
    const float a = etl_clip_poly_weight(pa), b = etl_clip_poly_weight(pb);
    return a < b ? 1 : a > b ? -1 : 0;
}

// the collected polygons joined where they can be (not with etl_decals_clip_raw) and put down as pieces
static bool etl_clip_flush(int *count)
{
    const int n0 = etl_clip_npolys;
    if (etl_decals_clip_raw->integer <= 0) {
        for (int i = 0; i < etl_clip_npolys; i++) {
            etl_clip_poly_t *a = &etl_clip_polys[i];
            for (int j = i + 1; j < etl_clip_npolys; j++) {
                const etl_clip_poly_t *b = &etl_clip_polys[j];
                if (a->proj != b->proj || a->axis != b->axis || DotProduct(a->normal, b->normal) < 0.9999f || fabsf(a->dist - b->dist) > 0.05f ||
                    fabsf(a->alpha - b->alpha) > 0.004f || fabsf(a->pd - b->pd) > 0.004f || !etl_clip_join(a, b))
                    continue;
                etl_clip_polys[j] = etl_clip_polys[--etl_clip_npolys];
                j = i;          // a grew: every other one again
            }
        }
    }
    bool ok = true;
    if (etl_decals_clip_raw->integer <= 0) {
        // the mark's share: its biggest polygons while they fit
        int quads = *count;
        for (int i = 0; i < etl_clip_npolys; i++)
            quads += (etl_clip_polys[i].n - 1) / 2;
        if (quads > ETL_DECAL_CAP) {
            qsort(etl_clip_polys, etl_clip_npolys, sizeof(etl_clip_polys[0]), etl_clip_poly_cmp);
            quads = *count;
            int kept = 0;
            for (int i = 0; i < etl_clip_npolys; i++) {
                const int q = (etl_clip_polys[i].n - 1) / 2;
                if (quads + q > ETL_DECAL_CAP) {
                    etl_clip_dropped++;
                    continue;
                }
                quads += q;
                etl_clip_polys[kept++] = etl_clip_polys[i];
            }
            etl_clip_npolys = kept;
        }
    }
    for (int i = 0; i < etl_clip_npolys && ok; i++) {
        const etl_clip_poly_t *a = &etl_clip_polys[i];
        ok = etl_clip_emit(&etl_clip_projs[a->proj], a->n, (const float (*)[3])a->v, a->normal, a->alpha, a->pd, a->axis, count);
    }
    if (etl_show->integer > 2)
        Com_Printf("ET:   %d polygons joined into %d, %d pieces, %d left out (share)\n", n0, etl_clip_npolys, *count, etl_clip_dropped);
    etl_clip_npolys = 0;
    etl_clip_nprojs = 0;
    return ok;
}

typedef struct {
    int     met, nearby, facing, cut, planar;   // ('near' is a macro in <windows.h>)
} etl_clip_stats_t;

// the projector onto one face (in the projector's space): false when the pieces do not fit
static bool etl_clip_face(const etl_projector_t *dp, const mface_t *f, int *count, etl_clip_stats_t *st)
{
    float pts[2][ETL_CLIP_VERTS][3];
    st->met++;
    for (int a = 0; a < 3; a++) {
        float lo = 1e30f, hi = -1e30f;
        for (int k = 0; k < 3; k++) {
            lo = min(lo, etl_face_vert(f, k)[a]);
            hi = max(hi, etl_face_vert(f, k)[a]);
        }
        if (lo >= dp->maxs[a] || hi <= dp->mins[a])
            return true;
    }
    st->nearby++;
    const float *n = f->plane->normal;
    // the faces turned away (GL1: the projector's front plane against the face's) - for an explosion's
    // (omnidirectional: planes[0] faces up) only on a surface with a plane, as GL1 tests it there and not
    // on its triangles (a curve, a mesh, terrain take a scorch facing down as well)
    const float facing = DotProduct(dp->planes[0], n);
    if ((!dp->omni || f->q3_planar || etl_decals_clip_raw->integer > 0) && facing < -0.0001f)
        return true;
    const float pd = DotProduct(dp->center, n) - f->plane->dist;
    if (fabsf(pd) >= dp->radius)
        return true;
    st->facing++;
    int np = 3, pp = 0;
    for (int k = 0; k < 3; k++)
        VectorCopy(etl_face_vert(f, k), pts[0][k]);
    for (int i = 0; i < 6 && np >= 3; i++) {
        np = etl_clip_chop(np, (const float (*)[3])pts[pp], pts[!pp], dp->planes[i]);
        pp ^= 1;
    }
    if (np < 3)
        return true;
    st->cut++;
    st->planar += f->q3_planar;
    if (dp->omni) {
        const float alpha = 1.0f - fabsf(pd) / dp->radius;
        if (alpha <= 0)
            return true;
        const float an[3] = { fabsf(n[0]), fabsf(n[1]), fabsf(n[2]) };
        const int axis = an[2] >= an[0] && an[2] >= an[1] ? 2 : an[0] >= an[1] && an[0] >= an[2] ? 0 : 1;
        return etl_clip_poly_add(np, (const float (*)[3])pts[pp], n, alpha, 1.0f, axis);
    }
    /* GL1's fade: 2 x (distance to the back plane) / depth, at most 1 - whole in the front half;
       the back half in two slabs, each at its corners' mean */
    const float cuts[3] = { dp->back - 0.5f * dp->depth, dp->back - 0.25f * dp->depth, 1e30f };
    float lo_d = -1e30f;
    for (int s = 0; s < 3; s++) {
        // the slab lo_d < x . p <= cuts[s]
        float slab[2][ETL_CLIP_VERTS][3];
        float pl[4];
        int m = np, sp = 0;
        memcpy(slab[0], pts[pp], sizeof(float) * 3 * np);
        if (s < 2) {
            VectorCopy(dp->p, pl);
            pl[3] = cuts[s];
            m = etl_clip_chop(m, (const float (*)[3])slab[sp], slab[!sp], pl);
            sp ^= 1;
        }
        if (m >= 3 && s > 0) {
            VectorNegate(dp->p, pl);
            pl[3] = -lo_d;
            m = etl_clip_chop(m, (const float (*)[3])slab[sp], slab[!sp], pl);
            sp ^= 1;
        }
        lo_d = cuts[s];
        if (m < 3)
            continue;
        float alpha = 1;
        if (s > 0) {
            alpha = 0;
            for (int k = 0; k < m; k++)
                alpha += min(max(2.0f * (dp->back - DotProduct(slab[sp][k], dp->p)) / dp->depth, 0.0f), 1.0f);
            alpha /= m;
        }
        if (alpha <= 0)
            continue;
        if (!etl_clip_poly_add(m, (const float (*)[3])slab[sp], n, alpha, min(max(facing, 0.0f), 1.0f), 0))
            return false;
    }
    return true;
}

/* the mark's pieces into etl_clip_frags: how many (0: it lies on no surface that takes marks), -1 when
   they do not fit or it cannot be cut (drawn as before then) */
static int etl_decal_clip(const ete_scene_t *scene, const ete_decal_t *d)
{
    if (!cl.bsp || !cl.bsp->q3 || d->projection[3] <= 0 || !etl_clip_build())
        return -1;
    const uint64_t t0 = Sys_Microseconds();
    etl_clip_npolys = etl_clip_nprojs = 0;
    etl_projector_t dp;
    if (!etl_projector_make(&dp, d->num_points, d->points, d->projection))
        return -1;
    etl_clip_projs[etl_clip_nprojs++] = dp;

    const bsp_t *bsp = cl.bsp;
    int count = 0;
    etl_clip_stats_t st = { 0 };
    etl_clip_dropped = 0;
    if (++etl_clip.stamp == 0x7fffffff) {
        memset(etl_clip.seen, 0, sizeof(int) * etl_clip.numfaces);
        etl_clip.stamp = 1;
    }
    // the world's faces, through the grid
    const float cell = etl_clip.cell;
    const int x0 = max((int)floorf((dp.mins[0] - etl_clip.x0) / cell), 0), x1 = min((int)floorf((dp.maxs[0] - etl_clip.x0) / cell), etl_clip.nx - 1);
    const int y0 = max((int)floorf((dp.mins[1] - etl_clip.y0) / cell), 0), y1 = min((int)floorf((dp.maxs[1] - etl_clip.y0) / cell), etl_clip.ny - 1);
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
            const int c = y * etl_clip.nx + x;
            for (int e = etl_clip.start[c]; e < etl_clip.start[c + 1]; e++) {
                const int fi = etl_clip.list[e];
                if (etl_clip.seen[fi] == etl_clip.stamp)
                    continue;
                etl_clip.seen[fi] = etl_clip.stamp;
                if (!etl_clip_face(&dp, &bsp->faces[fi], &count, &st)) {
                    if (etl_show->integer > 1)
                        Com_Printf("ET: mark %s at %.0f %.0f %.0f: more than %d polygons, drawn as before\n", d->shader_name,
                                   d->points[0][0], d->points[0][1], d->points[0][2], ETL_CLIP_POLYS);
                    etl_clip_npolys = etl_clip_nprojs = 0;
                    return -1;
                }
            }
        }
    // each brush model in the scene (a breakable pane, a door): the projector taken into its space
    for (int i = 0; scene && i < scene->num_entities; i++) {
        const ete_entity_t *e = &scene->entities[i];
        if (e->type != ETE_ENT_MODEL || e->model_type != ETE_MODEL_BRUSH || !e->model_name || e->model_name[0] != '*')
            continue;
        const int mn = atoi(e->model_name + 1);
        if (mn <= 0 || mn >= bsp->nummodels || !bsp->models[mn].firstface || bsp->models[mn].numfaces <= 0)
            continue;
        const mmodel_t *m = &bsp->models[mn];
        float lp[4][3], lproj[4];
        const int np = d->num_points == 4 ? 4 : 1;
        for (int k = 0; k < np; k++) {
            vec3_t rel;
            VectorSubtract(d->points[k], e->origin, rel);
            for (int a = 0; a < 3; a++)
                lp[k][a] = DotProduct(rel, e->axis[a]);
        }
        for (int a = 0; a < 3; a++)
            lproj[a] = d->num_points == 4 ? DotProduct(d->projection, e->axis[a]) : d->projection[a];
        lproj[3] = d->projection[3];
        etl_projector_t mp;
        if (!etl_projector_make(&mp, d->num_points, (const float (*)[3])lp, lproj))
            continue;
        bool apart = false;
        for (int a = 0; a < 3; a++)
            if (mp.mins[a] >= m->maxs[a] + 1 || mp.maxs[a] <= m->mins[a] - 1)
                apart = true;
        if (apart)
            continue;
        mp.bmodel = mn;
        if (etl_clip_nprojs >= ETL_CLIP_PROJS)
            break;
        etl_clip_projs[etl_clip_nprojs++] = mp;
        const int first = (int)(m->firstface - bsp->faces);
        for (int fi = max(first, 0); fi < first + m->numfaces && fi < bsp->numfaces; fi++)
            if ((etl_clip.ok[fi] & ETL_CLIP_TAKES) && !etl_clip_face(&mp, &bsp->faces[fi], &count, &st)) {
                etl_clip_npolys = etl_clip_nprojs = 0;
                return -1;
            }
    }
    // all of them together: joined, the mark's share kept (its biggest), put down
    if (!etl_clip_flush(&count)) {
        if (etl_show->integer > 1)
            Com_Printf("ET: mark %s at %.0f %.0f %.0f: more than %d pieces, drawn as before\n", d->shader_name,
                       d->points[0][0], d->points[0][1], d->points[0][2], ETL_DECAL_FRAGS);
        return -1;
    }
    if (etl_show->integer > 1)
        Com_Printf("ET: mark %s (%d points, depth %.0f) at %.0f %.0f %.0f: %d faces met, %d near, %d facing it, %d cut (%d of a flat surface) -> %d pieces (%d smallest polygons left out), %u us\n",
                   d->shader_name, d->num_points, d->projection[3], d->points[0][0], d->points[0][1], d->points[0][2],
                   st.met, st.nearby, st.facing, st.cut, st.planar, count, etl_clip_dropped, (unsigned)(Sys_Microseconds() - t0));
    if (etl_show->integer > 2)
        for (int f = 0; f < count; f++)
            Com_Printf("ET:   piece %d on *%d alpha %.2f: (%.1f %.1f %.1f) (%.1f %.1f %.1f) (%.1f %.1f %.1f) (%.1f %.1f %.1f) st %.2f %.2f / %.2f %.2f\n",
                       f, etl_clip_frags[f].bmodel, etl_clip_frags[f].alpha,
                       etl_clip_frags[f].corner[0][0], etl_clip_frags[f].corner[0][1], etl_clip_frags[f].corner[0][2],
                       etl_clip_frags[f].corner[1][0], etl_clip_frags[f].corner[1][1], etl_clip_frags[f].corner[1][2],
                       etl_clip_frags[f].corner[2][0], etl_clip_frags[f].corner[2][1], etl_clip_frags[f].corner[2][2],
                       etl_clip_frags[f].corner[3][0], etl_clip_frags[f].corner[3][1], etl_clip_frags[f].corner[3][2],
                       etl_clip_frags[f].st[0][0], etl_clip_frags[f].st[0][1], etl_clip_frags[f].st[2][0], etl_clip_frags[f].st[2][1]);
    return count;
}

static bool etl_decal_place(const ete_scene_t *scene, const ete_decal_t *d, etl_decal_t *out)
{
    out->bmodel = 0;
    out->nfrag = -1;
    if (d->num_points == 4) {
        static const int order[4] = { 1, 0, 3, 2 };     // ET's st (0,0) (0,1) (1,1) (1,0) at 0..3
        vec3_t back;
        int mover = 0;
        VectorScale(d->projection, -0.25f, back);
        // (etl_decals_movers) a mark with a life onto a brush model met before the world
        if (etl_decals_movers->integer > 0 && cl.bsp && d->projection[3] > 0 && d->life_time > 0) {
            vec3_t mid, way, end;
            trace_t tr;
            VectorClear(mid);
            for (int k = 0; k < 4; k++)
                VectorAdd(mid, d->points[k], mid);
            VectorScale(mid, 0.25f, mid);
            VectorCopy(d->projection, way);
            if (VectorNormalize(way) > 0) {
                float frac = 1;
                VectorMA(mid, d->projection[3], way, end);
                CM_BoxTrace(&tr, mid, end, vec3_origin, vec3_origin, cl.bsp->nodes, MASK_SOLID);
                if (!tr.startsolid)
                    frac = tr.fraction;
                if ((mover = etl_decal_mover_hit(scene, mid, way, d->projection[3], &frac)) > 0)
                    VectorScale(way, frac * d->projection[3] - 0.25f, back);
            }
        }
        // (etl_decals_clip) a mark with a life cut to the world's surfaces it is projected on (0 pieces: on none that
        // takes marks, GL1 draws nothing); its square below as well
        if (etl_decals_clip->integer > 0 && d->life_time > 0)
            out->nfrag = etl_decal_clip(scene, d);
        if (!mover && etl_decals_project->integer > 0 && cl.bsp && d->projection[3] > 0) {
            vec3_t mid, way, end;
            trace_t tr;
            VectorClear(mid);
            for (int k = 0; k < 4; k++)
                VectorAdd(mid, d->points[k], mid);
            VectorScale(mid, 0.25f, mid);
            VectorCopy(d->projection, way);
            if (VectorNormalize(way) > 0) {
                VectorMA(mid, d->projection[3], way, end);
                CM_BoxTrace(&tr, mid, end, vec3_origin, vec3_origin, cl.bsp->nodes, MASK_SOLID);
                if (!tr.startsolid && tr.fraction < 1)
                    VectorScale(way, tr.fraction * d->projection[3] - 0.25f, back);
            }
        }
        for (int k = 0; k < 4; k++)
            VectorAdd(d->points[order[k]], back, out->corner[k]);
        if (mover)
            etl_decal_to_mover(scene, mover, out);
        return true;
    }
    if (!cl.bsp)
        return false;

    const float radius = d->projection[3];
    if (radius <= 0)
        return false;
    // (etl_decals_clip) a scorch or blood with a life: on every surface in its box, cut to each, as GL1
    if (etl_decals_clip->integer > 0 && d->life_time > 0 && d->num_points == 1) {
        out->nfrag = etl_decal_clip(scene, d);
        for (int k = 0; k < 4; k++)
            VectorCopy(d->points[0], out->corner[k]);       // (a point, if no square is found below)
    }
    static const vec3_t dirs[6] = { { 0, 0, -1 }, { 0, 0, 1 }, { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 } };
    trace_t best;
    best.fraction = 2;
    for (int i = 0; i < 6; i++) {
        // from a little behind the point: an explosion's lies on the floor
        // it hit, and a trace from there starts in it
        vec3_t start, end;
        trace_t tr;
        VectorMA(d->points[0], -4, dirs[i], start);
        VectorMA(d->points[0], radius, dirs[i], end);
        CM_BoxTrace(&tr, start, end, vec3_origin, vec3_origin, cl.bsp->nodes, MASK_SOLID);
        if (!tr.startsolid && tr.fraction < 1 && tr.fraction < best.fraction)
            best = tr;
    }
    if (best.fraction > 1)
        return out->nfrag > 0;

    vec3_t normal, right, up, at;
    VectorCopy(best.plane.normal, normal);
    MakeNormalVectors(normal, right, up);
    VectorMA(best.endpos, 0.25f, normal, at);
    for (int i = 0; i < 3; i++) {
        out->corner[0][i] = at[i] - right[i] * radius - up[i] * radius;
        out->corner[1][i] = at[i] - right[i] * radius + up[i] * radius;
        out->corner[2][i] = at[i] + right[i] * radius + up[i] * radius;
        out->corner[3][i] = at[i] + right[i] * radius - up[i] * radius;
    }
    return true;
}

/* MARKS ON MOVERS (etl_decals_movers; 2026-12-23, review_day/fixes/ink31). A bullet
   hole was a square at the four points ET handed over, moved along its projection
   onto the WORLD (etl_decals_project). GL1 projects it onto every surface its
   projector box reaches - a brush model's too (tr_world.c R_AddBrushModelSurfaces:
   the frame's projectors taken into the model's own space, R_ProjectDecalOntoSurface
   keeps the result on the model, bmodel->decals) - so a hole in a door lies on the
   door and goes with it. Supply's bunker door (*10): the shots stop ~17 units in front
   of its face (on its clip), GL1's projector (42-72 deep) puts the holes on the door,
   ours hung there in the air, and when the door swung open they stayed in the empty
   doorway (review_day/fixes/ink31 crops/05). 1: the projection also traced into each
   brush model of the scene (in its own space); if one is met before the world, the
   square is put on it, kept in
   its space and drawn where the model is each frame - not while the model is not in
   the scene (GL1's decal is the model's). 0: the world only, as before.
   Returns the brush model's number (0 none) and its fraction of the projection. */
static int etl_decal_mover_hit(const ete_scene_t *scene, const vec3_t mid, const vec3_t way, float len, float *frac)
{
    int best = 0;
    if (!scene || !cl.bsp || len <= 0)
        return 0;
    for (int i = 0; i < scene->num_entities; i++) {
        const ete_entity_t *e = &scene->entities[i];
        if (e->type != ETE_ENT_MODEL || e->model_type != ETE_MODEL_BRUSH || !e->model_name || e->model_name[0] != '*')
            continue;
        const int n = atoi(e->model_name + 1);
        if (n <= 0 || n >= cl.bsp->nummodels || !cl.bsp->models[n].headnode)
            continue;
        const mmodel_t *m = &cl.bsp->models[n];
        vec3_t rel, lm, lw, end;
        VectorSubtract(mid, e->origin, rel);
        for (int a = 0; a < 3; a++) {
            lm[a] = DotProduct(rel, e->axis[a]);
            lw[a] = DotProduct(way, e->axis[a]);
        }
        bool nearby = true;     // ('near' is a macro in <windows.h>)
        for (int a = 0; a < 3; a++)
            if (lm[a] < m->mins[a] - len - 1 || lm[a] > m->maxs[a] + len + 1)
                nearby = false;
        if (!nearby)
            continue;
        trace_t tr;
        VectorMA(lm, len, lw, end);
        CM_BoxTrace(&tr, lm, end, vec3_origin, vec3_origin, m->headnode, MASK_SOLID);
        if (tr.startsolid || tr.fraction >= *frac)
            continue;
        *frac = tr.fraction;
        best = n;
    }
    return best;
}

/* the corners of a mark on brush model n in its own space (etl_decals_movers) */
static void etl_decal_to_mover(const ete_scene_t *scene, int n, etl_decal_t *dec)
{
    char name[16];
    Q_snprintf(name, sizeof(name), "*%d", n);
    for (int i = 0; i < scene->num_entities; i++) {
        const ete_entity_t *e = &scene->entities[i];
        if (e->model_type != ETE_MODEL_BRUSH || !e->model_name || strcmp(e->model_name, name))
            continue;
        for (int k = 0; k < 4; k++) {
            vec3_t rel;
            VectorSubtract(dec->corner[k], e->origin, rel);
            for (int a = 0; a < 3; a++)
                dec->local[k][a] = DotProduct(rel, e->axis[a]);
        }
        dec->bmodel = n;
        if (etl_show->integer > 1)
            Com_Printf("ET: mark on brush model *%d at %.0f %.0f %.0f: moves with it\n", n, dec->corner[0][0], dec->corner[0][1], dec->corner[0][2]);
        return;
    }
}

/* MARKS LAST THEIR LIFE (etl_decals_scene; 2026-12-23, review_day/fixes/mip27). The
   players' shadow blobs (cg_shadows 1: CG_ImpactMark markShadowTorso / markShadowFoot,
   life -1) are decals for one scene: three a player every frame. They went into the
   same ring of 1024 as the marks, and pushed a bullet hole out of it after ~1024 / 3
   frames - supply, the player alone, 60 fps: a 20-second mark (cg_markTime) gone after
   ~4 s; with six players about one second. GL1 keeps it its 20 s (fixes/mip27: the
   stock shots 15 s after the shot still show it). 1: a decal for this scene only is
   kept apart (etl_scene_decals, emptied with the next scene's), the ring holds only
   the decals with a life. 0: one ring, as before. */
static void etl_take_decals(const ete_scene_t *scene)
{
    if (scene->serial == etl.decal_serial)
        return;
    etl.decal_serial = scene->serial;
    etl.num_scene_decals = 0;

    for (int i = 0; i < scene->num_decals; i++) {
        const ete_decal_t *d = &scene->decals[i];
        const int fx = etl_fx_shader(d->shader_name);
        if (fx >= 0 && d->shader > 0)
            etl.fx[fx].handle = d->shader;
        etl_decal_t dec;
        if (fx < 0 || !etl_decal_place(scene, d, &dec)) {
            etl.fx_dropped++;
            continue;
        }
        dec.fx = fx;
        if (etl_show->integer > 2)
            Com_Printf("ET: decal %s, %d points, fx %d image %d, life %d fade %d, at %.0f %.0f %.0f r %.0f -> %.0f %.0f %.0f / %.0f %.0f %.0f, rgba %.2f %.2f %.2f %.2f\n",
                       d->shader_name, d->num_points, fx, etl.fx[fx].image, d->life_time, d->fade_time,
                       d->points[0][0], d->points[0][1], d->points[0][2], d->projection[3],
                       dec.corner[0][0], dec.corner[0][1], dec.corner[0][2], dec.corner[2][0], dec.corner[2][1], dec.corner[2][2],
                       d->color[0], d->color[1], d->color[2], d->color[3]);
        for (int k = 0; k < 4; k++)
            dec.rgba[k] = (byte)min(max((int)(d->color[k] * 255), 0), 255);
        if (d->life_time > 0) {
            dec.end = cls.realtime + d->life_time;
            dec.fade_start = dec.end - min(max(d->fade_time, 0), d->life_time);
        } else {
            dec.end = dec.fade_start = 0;     // this scene only
            if (etl_decals_scene->integer > 0) {
                if (etl.num_scene_decals < ETL_MAX_SCENE_DECALS)
                    etl_scene_decals[etl.num_scene_decals++] = dec;
                else
                    etl.fx_dropped++;
                continue;
            }
        }
        dec.frag_first = etl_frag_head;     // (clip35) also for 0 pieces: unset, the ring test read junk and drew the square
        if (dec.nfrag > 0) {
            for (int f = 0; f < dec.nfrag; f++)
                etl_frag_pool[(etl_frag_head + f) % ETL_FRAG_POOL] = etl_clip_frags[f];
            etl_frag_head += dec.nfrag;
        }
        etl_decals[etl.decal_next] = dec;
        if (dec.nfrag > 0 && etl_show->integer > 1)
            Com_Printf("ET: mark %s cut to %d pieces\n", d->shader_name, dec.nfrag);
        etl.decal_next = (etl.decal_next + 1) % ETL_MAX_DECALS;
        etl.num_decals_kept = min(etl.num_decals_kept + 1, ETL_MAX_DECALS);
    }
}

/* (clip35) the scene's brush model entities by their model number, found once a frame: a mark's pieces on a brush
   model looked theirs up by name (snprintf + strcmp over the scene) for every piece every frame */
#define ETL_BM_LOOKUP 1024
static const ete_entity_t *etl_bm_ent[ETL_BM_LOOKUP];
static int etl_bm_stamp[ETL_BM_LOOKUP], etl_bm_frame;

static void etl_bm_index(const ete_scene_t *scene)
{
    if (++etl_bm_frame == 0x7fffffff) {
        memset(etl_bm_stamp, 0, sizeof(etl_bm_stamp));
        etl_bm_frame = 1;
    }
    for (int k = 0; k < scene->num_entities; k++) {
        const ete_entity_t *e = &scene->entities[k];
        if (e->model_type != ETE_MODEL_BRUSH || !e->model_name || e->model_name[0] != '*')
            continue;
        const int m = atoi(e->model_name + 1);
        char name[16];
        Q_snprintf(name, sizeof(name), "*%d", m);
        if (m > 0 && m < ETL_BM_LOOKUP && etl_bm_stamp[m] != etl_bm_frame && !strcmp(name, e->model_name)) {
            etl_bm_ent[m] = e;          // the first with that name, as the search by name found
            etl_bm_stamp[m] = etl_bm_frame;
        }
    }
}

static const ete_entity_t *etl_bm_find(const ete_scene_t *scene, int bmodel)
{
    if (bmodel > 0 && bmodel < ETL_BM_LOOKUP)
        return etl_bm_stamp[bmodel] == etl_bm_frame ? etl_bm_ent[bmodel] : NULL;
    char name[16];
    Q_snprintf(name, sizeof(name), "*%d", bmodel);
    for (int k = 0; k < scene->num_entities; k++)
        if (scene->entities[k].model_type == ETE_MODEL_BRUSH && scene->entities[k].model_name &&
            !strcmp(scene->entities[k].model_name, name))
            return &scene->entities[k];
    return NULL;
}

static void etl_add_decals(const ete_scene_t *scene)
{
    // (etl_decals_scene) this scene's own first - the newest - then the kept ones
    const int n = etl.num_scene_decals + etl.num_decals_kept;
    const bool clip = etl_decals_clip->integer > 0;
    if (clip)
        etl_bm_index(scene);
    int marks_drawn = 0, pieces_drawn = 0, quads0 = etl.num_quads, dropped = 0;
    for (int i = 0; i < n; i++) {
        etl_decal_t *d = i < etl.num_scene_decals ? &etl_scene_decals[i] :
            &etl_decals[(etl.decal_next - 1 - (i - etl.num_scene_decals) + ETL_MAX_DECALS) % ETL_MAX_DECALS];
        if (d->fx < 0)
            continue;
        const int fx = d->fx;
        float fade = 1;
        if (!d->end) {
            d->fx = -1;         // drawn once
        } else if (cls.realtime >= d->end) {
            d->fx = -1;
            continue;
        } else if (cls.realtime > d->fade_start) {
            fade = (float)(d->end - cls.realtime) / (float)max(d->end - d->fade_start, 1u);
        }
        // (etl_decals_clip) its pieces on the surfaces it was cut to, each its own (s, t) and fade
        const bool cut = clip && d->nfrag >= 0 && i >= etl.num_scene_decals &&
                         etl_frag_head - d->frag_first <= ETL_FRAG_POOL;
        /* (clip35) a cut mark whose pieces newer ones wrote over is gone, as GL1's oldest pieces go when its
           MAX_WORLD_DECALS are used up - not its old square again (uncut, unfaded) */
        if (clip && d->nfrag > 0 && !cut && i >= etl.num_scene_decals && etl_decals_clip_raw->integer <= 0)
            continue;
        if (cut && !d->nfrag)
            continue;
        // (etl_decals_movers) on a brush model: where the model is now, and not while it is not in the scene
        // (clip35: a cut mark's pieces each say where they lie - those on the world stay when the model goes)
        const ete_entity_t *mover = NULL;
        if (d->bmodel > 0 && !(cut && etl_decals_clip_raw->integer <= 0)) {
            if (clip) {
                mover = etl_bm_find(scene, d->bmodel);
            } else {
                char name[16];
                Q_snprintf(name, sizeof(name), "*%d", d->bmodel);
                for (int k = 0; k < scene->num_entities && !mover; k++)
                    if (scene->entities[k].model_type == ETE_MODEL_BRUSH && scene->entities[k].model_name &&
                        !strcmp(scene->entities[k].model_name, name))
                        mover = &scene->entities[k];
            }
            if (!mover)
                continue;
        }
        if (cut)
            marks_drawn++;
        const int pieces = cut ? d->nfrag : 1;
        for (int f = 0; f < pieces; f++) {
            const etl_decal_frag_t *fr = cut ? &etl_frag_pool[(d->frag_first + f) % ETL_FRAG_POOL] : NULL;
            // a piece on a brush model: where the model is now, and not while it is not in the scene
            const ete_entity_t *on = NULL;
            if (fr && fr->bmodel > 0) {
                on = etl_bm_find(scene, fr->bmodel);
                if (!on)
                    continue;
            }
            /* (clip35) A PIECE SEEN FROM BEHIND. GL1 draws a mark's polygons with its shader's culling - the mark
               shaders leave it at the default, the back faces culled - so a piece is seen only from the side its
               face looks to. Ours were seen from both: a panzerfaust under supply's grated floor (1665 -448 183)
               scorched the grate's upper face and the scorch showed from below through it, black over the light
               panel (centre 48 levels darker; the game: nothing). Not with etl_decals_clip_raw. */
            if (fr && etl_decals_clip_raw->integer <= 0) {
                vec3_t n, at, to;
                if (on) {
                    for (int a = 0; a < 3; a++) {
                        n[a] = fr->normal[0] * on->axis[0][a] + fr->normal[1] * on->axis[1][a] + fr->normal[2] * on->axis[2][a];
                        at[a] = on->origin[a] + fr->corner[0][0] * on->axis[0][a] + fr->corner[0][1] * on->axis[1][a] +
                                fr->corner[0][2] * on->axis[2][a];
                    }
                } else {
                    VectorCopy(fr->normal, n);
                    VectorCopy(fr->corner[0], at);
                }
                VectorSubtract(etl.view_origin, at, to);
                if (DotProduct(n, to) <= 0)
                    continue;
            }
            /* (clip35) a piece's colour as GL1 gives its vertices (ProjectDecalOntoWinding): the mark's x the
               projection's cosine with the face, and for a blended mark (glass_mrk's cracks: GL_SRC_ALPHA
               GL_ONE_MINUS_SRC_ALPHA, rgbGen vertex) x its fade as well, which GL1 puts in both - the fade in
               the alpha below is the rest. A shader that takes no vertex colour ignores it (etl_new_quad) */
            byte rgba[4] = { d->rgba[0], d->rgba[1], d->rgba[2], d->rgba[3] };
            if (fr && etl_decals_clip_raw->integer <= 0) {
                const float c = fr->pd * (etl.fx[fx].blend == DECAL_BLEND && !etl.fx[fx].black ? fr->alpha : 1.0f);
                for (int k = 0; k < 3; k++)
                    rgba[k] = (byte)min(max((int)(rgba[k] * c + 0.5f), 0), 255);
            }
            r_quad_t *q = etl_new_quad(fx, rgba);
            if (!q) {
                dropped = 1;
                break;
            }
            if (fr)
                pieces_drawn++;
            float piece_fade = fade;
            if (on) {
                for (int k = 0; k < 4; k++)
                    for (int a = 0; a < 3; a++)
                        q->corner[k][a] = on->origin[a] + fr->corner[k][0] * on->axis[0][a] +
                            fr->corner[k][1] * on->axis[1][a] + fr->corner[k][2] * on->axis[2][a];
                memcpy(q->st, fr->st, sizeof(q->st));
                q->flags |= R_QUAD_ST;
                piece_fade *= fr->alpha;
            } else if (fr) {
                memcpy(q->corner, fr->corner, sizeof(q->corner));
                memcpy(q->st, fr->st, sizeof(q->st));
                q->flags |= R_QUAD_ST;
                piece_fade *= fr->alpha;
            } else if (mover) {
                for (int k = 0; k < 4; k++)
                    for (int a = 0; a < 3; a++)
                        q->corner[k][a] = mover->origin[a] + d->local[k][0] * mover->axis[0][a] +
                            d->local[k][1] * mover->axis[1][a] + d->local[k][2] * mover->axis[2][a];
            } else
                memcpy(q->corner, d->corner, sizeof(q->corner));
            q->alpha *= piece_fade;
            /* THE HOLE ON THE SURFACE (2026-12-23, review_day/fixes/far29; etl_decals_ink).
               A bullet hole's first stage is GL_ZERO GL_ONE_MINUS_SRC_ALPHA (bullet_mrk,
               wood_mrk, metal_mrk): the wall's numbers times 1 - its picture's alpha. It went
               to the effects as a black colour at that alpha (R_QUAD_COLOR), and the effects
               are Ray Reconstruction's transparency layer, laid over its upscaled output: a
               hole 2-5 pixels across at 95-215 units came out soft and light - lit stone, the
               hole's darkening summed over its pixels (against the same view before the shot)
               kept 0.77 / 0.46 / 0.66 of its close-up's at 95 / 155 / 215 units, the game's
               0.95 / 0.90 / 0.95 (GL1's mips average its numbers); close up the same.
               1: such a mark (a decal with a life: not the players' blob shadows, a scene's
               only) is a multiply of the albedo of the surface it lies on, by
               (1 - picture alpha x alpha) made light - the darkening marks' way (pt_decal_filter,
               the alpha -1), part of the surface RR reconstructs with its albedo guide. 0 = as
               before. Live.
               etl_decals_ink_power: the power (1 - alpha) is raised to as the albedo's multiply
               (0: 2.2). The picture's numbers are not the albedo's: the lit wall goes to the
               screen through the tone curve, whose toe is steeper than 1/2.2 - with 2.2 a hole
               on lit stone was darker than the game's close up (half-dark texels 0.25 of the wall
               where the game leaves 0.47); 1.7 gives the close-up's summed darkening of the
               layer's way (exact in numbers there): 141-149 against 157, 2.2 201, 1.4 108. With
               etl_fx_mip 1 the far hole keeps 0.94 / 0.76 / 0.93 of it. Handed to the shader
               in the tint's red byte (x 50), which a black mark does not use. */
            if (etl_decals_ink->integer > 0 && d->end && etl.fx[fx].black && q->blend == DECAL_BLEND) {
                q->blend = DECAL_DARKEN;
                q->flags = (q->flags & ~R_QUAD_COLOR) | R_QUAD_INK;
                const float k = etl_decals_ink_power->value;
                q->rgba = ((uint32_t)(k > 0 ? min(max((int)(k * 50 + 0.5f), 1), 255) : 110) << 24) | 255;
            }
            /* THE SCORCH'S STRENGTH (2026-12-23, review_day/fixes/clip35; etl_decals_burn_power). An ET
               darkening mark (burn_med_mrk: GL_ZERO GL_ONE_MINUS_SRC_COLOR, rgbGen exactVertex - the
               explosions' scorch) takes the wall's numbers times 1 - its picture x its fade. Here it is a
               multiply of the albedo by (1 - that) to the power 2.2 (pt_decal_filter), and the lit wall goes
               to the screen through the tone curve, whose toe is steeper than 1/2.2 - the scorch came out
               darker than the game's, as the bullet hole did before etl_decals_ink_power (far29, ink31). >0:
               that power instead, handed to the shader in the tint's low byte (x 50; ordinary quads 255).
               0 = as before. Live. */
            if (etl_decals_burn_power->value > 0 && d->end && q->blend == DECAL_DARKEN && !(q->flags & (R_QUAD_FILTER | R_QUAD_INK)))
                q->rgba = (q->rgba & ~0xffu) | (uint32_t)min(max((int)(etl_decals_burn_power->value * 50 + 0.5f), 1), 254);
            etl_quad_fade[etl.num_quads - 1] = piece_fade;
        }
        if (dropped)
            break;
    }
    // (clip35) etl_show 1: once a second, what the cut marks cost this frame
    if (clip && etl_show->integer > 0 && cls.realtime - etl.clip_shown >= 1000) {
        etl.clip_shown = cls.realtime;
        Com_Printf("ET: marks %d kept, %d cut drawn as %d pieces, %d quads for marks this frame (of %d), ring %u, %s\n",
                   etl.num_decals_kept, marks_drawn, pieces_drawn, etl.num_quads - quads0, ETL_MAX_QUADS,
                   etl_frag_head, dropped ? "SOME LEFT OUT (no quads left)" : "none left out");
    }
}

/* THE LIMBO CAMERA INSIDE THE PLAYER'S OWN BODY (etl_limbo_view): the limbo view
   of the objective list's first page (the map's description) has no camera of
   its own - the game's camera stays where the player stands, inside their own
   body (goldrush: view 2004 -668 -372, the body's origin 2000 -664 -392, its head
   at -355), and in limbo the game draws that body (cg.renderingThirdPerson).
   GL1 culls a model's back faces, and from inside a closed body every face is
   one: it shows nothing of it. The path tracer's models have two sides - the
   box showed the inside of the trousers and the webbing, dark brown with streaks.
   true: e is a skeletal body (MDM) whose bones' box, 8 units wider all round,
   holds the view's origin - left out of that view. */
static bool etl_view_inside_body(const ete_scene_t *scene, const ete_entity_t *e, const ete_view_t *view)
{
    if (e->type != ETE_ENT_MODEL || e->model_type != ETE_MODEL_MDM || e->num_bones <= 0 || !scene->bones ||
        e->first_bone < 0 || e->first_bone + e->num_bones > scene->num_bones)
        return false;
    vec3_t mins = { 1e9f, 1e9f, 1e9f }, maxs = { -1e9f, -1e9f, -1e9f };
    for (int b = 0; b < e->num_bones; b++) {
        const ete_bone_t *bone = &scene->bones[e->first_bone + b];
        for (int i = 0; i < 3; i++) {
            const float w = e->origin[i] + bone->origin[0] * e->axis[0][i] + bone->origin[1] * e->axis[1][i] +
                            bone->origin[2] * e->axis[2][i];
            mins[i] = min(mins[i], w);
            maxs[i] = max(maxs[i], w);
        }
    }
    for (int i = 0; i < 3; i++)
        if (view->origin[i] < mins[i] - 8.0f || view->origin[i] > maxs[i] + 8.0f)
            return false;
    return true;
}

/* FLASH LIGHT (2026-12-22, review_day/fixes/flash14). The set (prone) MG42's and
   Browning's muzzle light lit the floor round the gun hardly at all, where GL1
   turns it orange (goldrush box luma idle 48 -> 70 on a flash frame), and
   etl_dlights x13 added ~3 levels (haze13 cause B). Measured with the light held
   on every frame (etl_dlights_hold), pt_dlss 0, flt_enable 0, the lightmap rules
   off (pt_q3_bake_fill 0, pt_q3_maxlight 0), floor beside the gun: no light
   42.9, the light as it was 42.8, lifted 43.9, lifted x13 44.5, x100 44.2. Not
   the history (the light was there every frame), not the list's frame (same
   frame), not an intensity clamp as such - three things:

   - IT IS IN NO LIST. cgame puts it at the first-person flash tag, which prone
     lies 4 units INSIDE the floor brush (its pull out of solid starts in the
     floor too); vkpt's add_dlights files a light by its leaf's cluster, and a
     point in solid has none (-1): dropped. The carried MG42's lies 108 units
     from the eye, 6 units behind the face of the wall it is fired at 100 units
     away - a face our collision does not have (its wall is 12 units further) -
     so it lights only the far side. GL1 lights a face by its distance to the
     light either side.
       etl_dlights_carried > 0: a light within this distance of the eye is the
     player's own (carried: no shadow of his gun or body, as Doom 3's flashes;
     pinned with pt_light_pin_carried). etl_dlights_own_dist > 0: the own light
     no farther than this from the eye, on its line. etl_dlights_unbury > 0:
     where the line from the eye to the own light meets a surface, the light is
     put this far off it along its normal (over the floor; on the eye's side if
     that is in solid); any other light in solid is traced up (48 at most) and
     put this far over the top it is under.
   - IT IS SELDOM DRAWN. Lifted, it is one entry in a long light list (a draw
     looks at one stratum of 8): ~0.5% of the floor's pixels picked it, each
     sample clipped, so its light came out the same at x1 and x100 - that is
     the "cap". pt_light_pin_carried 1 (vkpt) pins the carried light in every
     cluster: held, rules off, x1 linear floor 43 -> 51, x2 -> 57.
   - IT IS A SMALL BALL, NOT GL1'S LIGHT. GL1 adds 255 x intensity at the middle,
     less toward the radius (320), nothing beyond; a ball of 10 with 1/d^2 and an
     angle term gives the floor beside the muzzle almost nothing.
     etl_dlights_linear > 0: every ET dlight as GL1 lays it, this many times
     (a sphere light with a reach: light_sampling.h sphere_light_reach x 1/d^2 is
     linear in d), its leave under the lightmap ceiling falling off the same way
     (q3stages.c q3_flash .w, q3_compose.glsl q3_flash_leave).

   All 0 = as before. Live. */
static struct {
    int     num, time;
    vec3_t  origin[16];
    float   value[16], radius[16];
    vec3_t  color[16];
} etl_held;

static void etl_add_dlight(const float *origin, float value, float radius, const float *color, bool record)
{
    vec3_t lo;
    VectorCopy(origin, lo);
    if (record && etl_held.num < 16) {
        VectorCopy(origin, etl_held.origin[etl_held.num]);
        etl_held.value[etl_held.num] = value;
        etl_held.radius[etl_held.num] = radius;
        VectorCopy(color, etl_held.color[etl_held.num]);
        etl_held.num++;
        etl_held.time = cls.realtime;
    }
    /* FLASH LIGHT, GL1 (2026-12-22, review_day/fixes/light15; etl_dlights_gl1).
       GL1 (r_dynamiclight 1: tr_shade.c DynamicLightSinglePass) does not light
       with a dlight: at each corner of a surface it works intensity x (1 -
       |dx|/R)(1 - |dy|/R)(1 - |dz|/R) - no facing, no shadow, either side -
       at most 1, adds the colours x that (at most 1) and multiplies the
       finished surface by 1 + it (blend GL_DST_COLOR, GL_ONE). So a lit wall
       gains in proportion and a shadow stays a shadow, in the light's colour;
       the traced light (etl_dlights_linear) shaded by angle - the floor beside a
       set gun short, the wall it faces 2.3 to 3.7 times over - and was held to
       the lightmap ceiling, filling shadows and leaving lit parts as they were.
       Above 0: every ball dlight goes to the renderer as GL1's (V_SetLightGL1:
       the game's intensity x this, its radius, where the game put it), is not
       traced, and vkpt lays it as GL1 does on the world in the screen's numbers
       (q3stages.c q3_flash_upload, q3_compose.glsl q3_gl1_dlights, with THE
       GAME'S LIGHTNING); a model with its own light gets it in its directed
       light as R_SetupEntityLighting gives it (etl_model_light). At 1 goldrush,
       flash frames, ours / stock: set MG42 floor 71.2 / 75.5 (idle 48.0 / 51.5;
       with etl_decals_project 1 76.8 / 77.0 for the Browning, idle 51.3 / 51.7),
       the planter it faces 49.0 / 51.3, the carried MG42's wall lit part
       133.6 / 135.5 (+41 / +43), its shadow 85.4 / 84.5, colour 181,120,78 /
       185,122,78; a grenade 61.7 57.0 52.7 49.7 / 61.4 54.9 49.6 46.1 every
       0.15 s. No traced light: firing at a wall 63 fps where the traced one
       gives 53. At most eight at a time (the strongest at the eye; GL1 32). */
    /* FLASH LIGHT, HYBRID (2026-12-22, review_day/fixes/light17; etl_dlights_hybrid).
       GL1's light is stock's to the level and the colour on every surface, and
       flat: no shadow, nothing in a mirror or water. So the light goes on below
       as the traced light it was before etl_dlights_gl1 (etl_dlights, and the
       FLASH LIGHT cvars above if set), and is then marked GL1's at the game's
       place and radius (V_SetLightGL1). vkpt traces it only where it cannot
       multiply (no game's full light, pt_maxlight 0 - the flashes were gone with
       the lightmap rules off) - or, etl_dlights_hybrid 1, always, but off the
       eye's own surface and the bounce from it, where the multiply is its light
       (shader light_lists.h light_skip_gl1): a reflection keeps it; 2: the same,
       its shine on the eye's surface kept. Beside it, on the vkpt side
       (global_ubo.h): pt_q3_gl1_shadow its shadow on the multiply (one ray),
       pt_q3_gl1_fog the fog over a pixel lit by it, pt_q3_gl1_smoke the smoke. */
    const float gl1_scale = etl_gl1_scale(origin, cl.refdef.vieworg);   // (etl_dlights_gl1_own)
    const bool gl1 = gl1_scale > 0 && radius > 0;
    // the player's own flash (FLASH LIGHT): no farther than etl_dlights_own_dist
    // on its line from the eye, and off the first surface that line meets
    const bool own = etl_dlights_carried->value > 0 && Distance(lo, cl.refdef.vieworg) < etl_dlights_carried->value;
    if (own && etl_dlights_own_dist->value > 0) {
        vec3_t dir;
        VectorSubtract(lo, cl.refdef.vieworg, dir);
        const float len = VectorNormalize(dir);
        if (len > etl_dlights_own_dist->value)
            VectorMA(cl.refdef.vieworg, etl_dlights_own_dist->value, dir, lo);
    }
    if (etl_dlights_unbury->value > 0 && own && cl.bsp) {
        trace_t tr;
        CM_BoxTrace(&tr, cl.refdef.vieworg, lo, vec3_origin, vec3_origin, cl.bsp->nodes, MASK_SOLID);
        if (!tr.startsolid && tr.fraction < 1) {
            // off the surface along its normal (over a floor, out from a wall);
            // where that is in solid (a corner) on the eye's side of it instead
            vec3_t at;
            VectorMA(tr.endpos, min(etl_dlights_unbury->value, 32.f), tr.plane.normal, at);
            if (!(CM_PointContents(at, cl.bsp->nodes) & MASK_SOLID))
                VectorCopy(at, lo);
            else
                LerpVector(cl.refdef.vieworg, tr.endpos, 0.9f, lo);
        }
    }
    if (etl_dlights_unbury->value > 0 && cl.bsp && (CM_PointContents(lo, cl.bsp->nodes) & MASK_SOLID)) {
        vec3_t start, end;
        trace_t tr;
        VectorCopy(lo, start); start[2] += 48;
        VectorCopy(lo, end);
        CM_BoxTrace(&tr, start, end, vec3_origin, vec3_origin, cl.bsp->nodes, MASK_SOLID);
        if (!tr.startsolid && tr.fraction < 1)
            lo[2] = min(tr.endpos[2] + min(etl_dlights_unbury->value, 32.f), start[2]);
    }
    if (etl_dlights_linear->value > 0 && radius > 0) {
        /* GL1's dlight adds to the lightmap's light: at its middle 255 x its
           intensity (in the lightmap's 0..255), less toward its radius, nothing
           beyond. A sphere light with a reach R (dlight_t.reach, shader
           light_sampling.h sphere_light_reach: 6.75 x^2 (1 - x), x = d / R) times
           its own 1/d^2 is S 6.75 (1 - d/R) / R^2: linear, as GL1's. So S = P R^2 / 6.75
           for a peak P, in the sun's units (pt_q3_sun_scale) as the map's lamps
           are (dynamiclights.c: the grid lamps), radiance x 25 over the ball's
           pi r^2 (V_AddLight: a ball of 10). */
        float sun = Cvar_VariableValue("pt_q3_sun_scale");
        if (sun <= 0.0f)
            sun = 0.05f;
        const float peak = 255.0f * (value / radius) * etl_dlights_linear->value;
        const float strength = peak * radius * radius / 6.75f;
        V_AddLight(lo, strength * sun * 25.0f / ((float)M_PI * 10.0f * 10.0f), color[0], color[1], color[2]);
        V_SetLightReach(radius);
    } else
        V_AddLight(lo, value * etl_dlights->value, color[0], color[1], color[2]);
    if (own)
        V_SetLightCarried();
    if (gl1) {
        V_SetLightGL1(origin, value / radius * gl1_scale, radius, etl_dlights_gl1_smooth->integer > 0);
        if (etl_dlights_hybrid->integer > 0)
            V_SetLightGL1Hybrid(min(etl_dlights_hybrid->integer, 2));
    }
    etl.lights_total++;
}

/* ET'S SCENE ONLY IN ITS OWN WORLD (etl_world_match; review_day/fixes/hold21,
   2026-12-23). ET's scene was drawn whatever world it was of. When ET's game
   goes to a map by itself (its console's or menu's "devmap", the campaign's
   next map) ours follows it on ET's first frame there (etl_follow_world), and
   that frame - and every frame until ours' load starts - drew ET's new map's
   entities in ours' old world. Its brush models are numbers in ITS map ("*72"):
   in ours' world they are another model, or past its last one (no check in
   R_RegisterModel: vkpt process_bsp_entity reads past bsp_mesh_world.models).
   fixes/hold19 h2: the campaign's next map, battery's entities in oasis: a
   crash. hold21 base_m1b: oasis, a map ET refuses (its world oasis'), then
   "devmap fueldump" in ET's console: <result in INDEX>. 1 (or etl_load_hold 1)
   = while ET's world is not ours' map, nothing of its scene is drawn or taken
   (its view, entities, effects, lights, decals, preloads): ours' frame shows
   the last view it had, no model, until ours is on that map; and a brush model
   whose number ours' world does not have is not drawn (a loose map of ours
   that is not ET's). A name compare a frame, nothing else. 0 = as before. */
static bool etl_world_check(void)
{
    return etl_world_match->integer > 0 || etl_load_hold->integer > 0;
}

static bool etl_world_ours(const ete_scene_t *scene)
{
    char name[MAX_QPATH];
    const char *base = scene->world ? scene->world : "";

    if (!Q_strncasecmp(base, "maps/", 5))
        base += 5;
    COM_StripExtension(name, base, sizeof(name));
    return name[0] && etl.map[0] && !Q_stricmp(name, etl.map);
}

void CL_ETL_RenderView(void)
{
    if (!CL_ETL_Active())
        return;

    const ete_scene_t *scene = etl.api->scene();

    if (scene && scene->world_serial != etl.world_serial) {
        etl.world_serial = scene->world_serial;
        etl_home_paks();
        etl_clear_models();
        if (etl_paks_wanted())
            etl_paks.ask = true;    // the list again for this world (an answer adding a pak makes its models again)
    }
    // (etl_world_match) another world's scene: none of it
    if (scene && scene->num_views > 0 && etl_world_check() && !etl_world_ours(scene)) {
        if (!etl.world_other) {
            Com_Printf("ET: its scene is of %s, ours is on %s: not drawn (etl_world_match)\n",
                       scene->world && scene->world[0] ? scene->world : "no world", etl.map[0] ? etl.map : "no map");
            etl.world_other = true;
        }
        etl.world_other_frames++;
        scene = NULL;
        if (etl_entities->integer) {
            r_numentities = 0;
            etl_num_joints = 0;
            etl.num_quads = 0;
        }
    } else if (etl.world_other && scene && scene->num_views > 0) {
        Com_Printf("ET: its scene is of ours' map again after %d frames not drawn\n", etl.world_other_frames);
        etl.world_other = false;
        etl.world_other_frames = 0;
    }
    const ete_view_t *view = scene ? etl_main_view(scene) : NULL;
    // THE WEATHER (pt_wet, 2026-12-26): it rains where ET's client game draws rain
    // (ete_scene_t.weather: the map's own or the rain etl_rain adds, none while
    // cg_atmosphericEffects is 0); the last scene's while none is ours
    if (scene && etl.rain != (scene->weather == ETE_WEATHER_RAIN)) {
        etl.rain = !etl.rain;
        Com_Printf("ET: %s (pt_wet)\n", etl.rain ? "it rains: the world gets wet" : "no rain: the world dries");
    }
    cl.refdef.rain = etl.rain ? 1.f : 0.f;
    if (scene) {
        etl_fx_preload_new();
        etl_2d_preload_new();
        etl_model_preload_new();
    }

    // a local client can start in the limbo menu, which draws only its small
    // camera: closed (it is opened again by toggling) once it has been all
    // there is for a second, and not more than every 3 seconds
    // - unless its 2D is drawn, when the menu is seen and used
    if (view && !etl_full_view(view) && etl_close_limbo->integer && !etl_draw2d->integer) {
        if (!etl.limbo_since)
            etl.limbo_since = cls.realtime;
        if (cls.realtime - etl.limbo_since > 1000 && cls.realtime - etl.limbo_closed > 3000) {
            Com_Printf("ET: closing the limbo menu\n");
            etl.api->command("openlimbomenu");
            etl.limbo_closed = cls.realtime;
        }
    } else {
        etl.limbo_since = 0;
    }

    if (view) {
        etl.have_view = true;
        VectorCopy(view->origin, etl.view_origin);
        etl_axis_to_angles(view->axis, etl.view_angles);
        etl.view_fov_y = view->fov_y;
        etl.view_rdflags = view->rdflags;
    }
    if (!etl.have_view)
        return;
    if (!scene && etl.world_other) {
        // (etl_world_match) the last view ours had, of its own world
        VectorCopy(etl.view_origin, cl.refdef.vieworg);
        VectorCopy(etl.view_angles, cl.refdef.viewangles);
        AngleVectors(cl.refdef.viewangles, cl.v_forward, cl.v_right, cl.v_up);
        return;
    }

    VectorCopy(etl.view_origin, cl.refdef.vieworg);
    VectorCopy(etl.view_angles, cl.refdef.viewangles);
    AngleVectors(cl.refdef.viewangles, cl.v_forward, cl.v_right, cl.v_up);
    if (etl.view_fov_y > 1 && etl.view_fov_y < 179) {
        cl.refdef.fov_y = etl.view_fov_y;
        cl.refdef.fov_x = V_CalcFov(cl.refdef.fov_y, cl.refdef.height, cl.refdef.width);
    }

    /* THE LIMBO CAMERA (etl_limbo_view; review_day/fixes/console2, 2026-12-22). In
       the limbo menu ET's main view IS the objective camera: cgame moves the
       refdef to the objective's camera (cg_view.c CG_CalcViewValues: cgs.ccPortalPos,
       looking at cgs.ccPortalEnt) and shrinks it to the panel's small box
       (CG_CalcVrect: LIMBO_3D_X/Y/W/H, fov 60 widened as for the screen). GL1 draws
       it there, in that box's viewport. Here the view was taken - its place, its
       angles and its fov_y - but drawn over the WHOLE screen, fov_x widened to the
       screen's: the box showed only the small middle-right part of a view much
       wider than the game's (a dark wall on goldrush). 1 = a world view smaller
       than half the screen keeps its own box and fov: the refdef's x, y, width and
       height (Quake II RTX draws such a viewport through its projection, as the
       player setup's model is drawn) and the view's fov_x / fov_y. The rest of the
       screen is the menu's. 0 = the whole screen, as before. Live. */
    const bool limbo_view = view && etl_limbo_view && etl_limbo_view->integer > 0 && !etl_full_view(view) &&
        view->width > 0 && view->height > 0 && scene->screen_width > 0 && scene->screen_height > 0 &&
        view->fov_x > 1 && view->fov_x < 179 && view->fov_y > 1 && view->fov_y < 179;
    if (limbo_view) {
        const float sx = (float)r_config.width / scene->screen_width;
        const float sy = (float)r_config.height / scene->screen_height;
        cl.refdef.x = Q_rint(view->x * sx);
        cl.refdef.y = Q_rint(view->y * sy);
        cl.refdef.width = Q_rint((view->x + view->width) * sx) - cl.refdef.x;
        cl.refdef.height = Q_rint((view->y + view->height) * sy) - cl.refdef.y;
        /* the path tracers' viewport (vkpt main.c, viewport_proj's [13]) counts y up
           from the screen's bottom: measured here, ET's box at y 859 of 1080 came out
           at the top of the screen. Its y given that way; Quake II's own player
           setup view is left as it is. */
        if (CL_PathTraced())
            cl.refdef.y = r_config.height - cl.refdef.y - cl.refdef.height;
        cl.refdef.fov_x = view->fov_x;
        cl.refdef.fov_y = view->fov_y;
        if (etl_show->integer > 1 && cls.realtime - etl.show_time >= 1000)
            Com_Printf("ET: limbo view %d %d %d %d (ET's %d %d %d %d), fov %.1f %.1f\n", cl.refdef.x, cl.refdef.y,
                       cl.refdef.width, cl.refdef.height, view->x, view->y, view->width, view->height,
                       view->fov_x, view->fov_y);
    }

    if (!etl_entities->integer)
        return;

    // ET's models in place of ours (our particles and lights stay)
    r_numentities = 0;
    etl_num_joints = 0;
    etl.num_quads = 0;
    etl_take_remaps(scene);
    if (view) {
        etl_take_lightning(scene, view);    // (before the models: their light has it)
        if (etl_show_parts->integer)
            etl_list_parts(scene, view);
        for (int i = 0; i < view->num_entities; i++) {
            const ete_entity_t *e = &scene->entities[view->first_entity + i];
            if (e->type == ETE_ENT_SPRITE && etl_effects->integer)
                etl_add_sprite(view, e);
            else if (e->type == ETE_ENT_SPLASH && etl_effects->integer && etl_splash->integer > 0)
                etl_add_splash(view, e);
            else if (e->type == ETE_ENT_RAIL_CORE && etl_effects->integer && etl_rails->integer)   // (TAPER: GL1 draws no strip, only its debug axis)
                etl_add_rail(e);
            else if (limbo_view && etl_view_inside_body(scene, e, view)) {
                if (etl_show->integer > 1 && cls.realtime - etl.show_time >= 1000)
                    Com_Printf("ET: limbo view inside %s at %.0f %.0f %.0f: left out\n", e->model_name ? e->model_name : "",
                               e->origin[0], e->origin[1], e->origin[2]);
            } else
                etl_add_entity(scene, e, view->first_entity + i);
        }
        if (etl_effects->integer) {
            for (int i = 0; i < view->num_polys; i++)
                if (view->first_poly + i < scene->num_polys)
                    etl_add_poly(scene, &scene->polys[view->first_poly + i]);
            etl_take_decals(scene);
            etl_add_decals(scene);
            etl_add_stage_quads();
        }
        // its dynamic lights as ours, as GL1 takes them (a radius and an
        // intensity): a sphere light as bright as its radius says, as Doom 3's
        // muzzle flashes are (doom3.c d3_muzzle_light)
        int added = 0;
        for (int i = 0; etl_dlights->value > 0 && i < view->num_lights; i++) {
            if (view->first_light + i >= scene->num_lights)
                break;
            const ete_light_t *l = &scene->lights[view->first_light + i];
            if (l->radius <= 0 || l->intensity <= 0)
                continue;
            // (a light from a way is laid on every surface instead: LIGHTNING)
            if ((l->flags & ETE_DLIGHT_DIRECTED) && etl_dlights_directed->value > 0)
                continue;
            if (etl_dlights_log->integer > 0)
                Com_Printf("ET: dlight %d at %d (view %d): %.1f %.1f %.1f radius %.0f intensity %.3f colour %.2f %.2f %.2f flags %d shader %d\n",
                           i, cls.realtime, view->time, l->origin[0], l->origin[1], l->origin[2], l->radius, l->intensity,
                           l->color[0], l->color[1], l->color[2], l->flags, l->shader);
            if (added == 0)
                etl_held.num = 0;
            added++;
            etl_add_dlight(l->origin, l->radius * l->intensity, l->radius, l->color, true);
        }
        if (etl_dlights_log->integer > 0) {
            Com_Printf("ET: dlights at %d (view %d): %d\n", cls.realtime, view->time, view->num_lights);
            Cvar_SetInteger(etl_dlights_log, etl_dlights_log->integer - 1, FROM_CODE);
        }
        // (debug, etl_dlights_hold) the last lights again, while none come
        if (!added && etl_dlights_hold->integer > 0 && etl_dlights->value > 0 &&
            cls.realtime - etl_held.time < etl_dlights_hold->integer)
            for (int i = 0; i < etl_held.num; i++)
                etl_add_dlight(etl_held.origin[i], etl_held.value[i], etl_held.radius[i], etl_held.color[i], false);
        etl.quads_total += etl.num_quads;
        etl.frames++;
        if (etl_fxlog->integer > 0) {
            etl_fxlog_frame(view);
            Cvar_SetInteger(etl_fxlog, etl_fxlog->integer - 1, FROM_CODE);
        }
    }

    if (etl_show->integer && cls.realtime - etl.show_time >= 1000) {
        etl.show_time = cls.realtime;
        // both clocks (SHADER CLOCK)
        if (etl_show->integer > 1 && view)
            Com_Printf("ET: clock: its view %d ms, ours %d ms; shaders on %s\n", view->time, cl.time,
                       etl_shader_clock->integer ? "its" : "ours");
        if (etl_show->integer > 2 && scene) {
            for (int i = 0; i < scene->num_views; i++) {
                const ete_view_t *v = &scene->views[i];
                Com_Printf("ET: view %d%s: %dx%d at %d %d, origin %.0f %.0f %.0f, rdflags %#x, fov %.1f %.1f, %d entities\n",
                           i, v == view ? " (ours)" : "", v->width, v->height, v->x, v->y, v->origin[0], v->origin[1],
                           v->origin[2], v->rdflags, v->fov_x, v->fov_y, v->num_entities);
            }
        }
        if (etl_show->integer > 2 && scene && view) {
            for (int i = 0; i < view->num_entities; i++) {
                const ete_entity_t *e = &scene->entities[view->first_entity + i];
                if (e->type == ETE_ENT_SPRITE) {
                    Com_Printf("ET: a sprite: %s at %.0f %.0f %.0f, radius %.0f, rgba %d %d %d %d\n", e->shader_name,
                               e->origin[0], e->origin[1], e->origin[2], e->radius, e->shader_rgba[0],
                               e->shader_rgba[1], e->shader_rgba[2], e->shader_rgba[3]);
                    break;
                }
            }
        }
        const float f = etl.frames ? 1.0f / etl.frames : 0.f;
        Com_Printf("ET: a frame: %.1f effect quads, %.1f effects not drawn, %.1f lights, %.1f coronas\n",
                   etl.quads_total * f, etl.fx_dropped * f, etl.lights_total * f, etl.coronas_drawn * f);
        etl.quads_total = etl.fx_dropped = etl.lights_total = etl.coronas_drawn = 0;
        Com_Printf("ET: %d frames; a frame: %.1f drawn, not: mdm %.1f mds %.1f shader %.1f unloaded %.1f "
                   "sprite %.1f beam %.1f rail %.1f lightning %.1f splash %.1f portal %.1f other %.1f\n",
                   etl.frames, etl.drawn * f, etl.skipped_type[ETE_MODEL_MDM] * f, etl.skipped_type[ETE_MODEL_MDS] * f,
                   etl.skipped_shader * f, etl.skipped_load * f, etl.skipped_kind[ETE_ENT_SPRITE] * f,
                   etl.skipped_kind[ETE_ENT_BEAM] * f,
                   (etl.skipped_kind[ETE_ENT_RAIL_CORE] + etl.skipped_kind[ETE_ENT_RAIL_CORE_TAPER] +
                    etl.skipped_kind[ETE_ENT_RAIL_RINGS]) * f, etl.skipped_kind[ETE_ENT_LIGHTNING] * f,
                   etl.skipped_kind[ETE_ENT_SPLASH] * f, etl.skipped_kind[ETE_ENT_PORTAL] * f,
                   (etl.skipped_other + etl.skipped_kind[ETE_ENT_POLY]) * f);
        etl.frames = etl.drawn = etl.skipped_shader = etl.skipped_load = etl.skipped_other = 0;
        memset(etl.skipped_type, 0, sizeof(etl.skipped_type));
        memset(etl.skipped_kind, 0, sizeof(etl.skipped_kind));
    }
}

// V_RenderView, after the refdef is filled: ET's camera sees every area
// (ours follows Quake II's player, elsewhere) and is under water as ET says
/*
===============================================================================

ET's 2D (Step 5): what its client drew on the screen this frame - the
console, cgame's HUD and crosshair, the ui's menus - over the path-traced
image, in its own order, in place of Quake II's HUD. Its screen is ours
(r_customwidth/height follow r_config), so its pixels are ours, scaled if
they differ. A shader's picture is the one its first drawn stage maps (most
2D shaders have one stage); the white image and shader 0 are fills. Blends
other than an additive stage's are drawn as alpha blends.

===============================================================================
*/

/* The colour a 2D draw takes, as tr_shader.c / tr_shade.c give it: a picture
   with no script (LIGHTMAP_2D) and a stage with rgbGen / alphaGen vertex take
   the SetColor's; rgbGen / alphaGen const their constant; any other stage
   (rgbGen unstated: identity or identityLighting) draws its picture as it is,
   alpha 1 - the SetColor does not reach it. A wave is taken as 1. */
static void etl_pic_color(int index, const float in[4], float out[4])
{
    if (index < 0) {
        memcpy(out, in, sizeof(float) * 4);
        return;
    }
    const int vertex = etl.pics[index].vertex;
    for (int k = 0; k < 4; k++)
        out[k] = (vertex & (k < 3 ? 1 : 2)) ? in[k] : etl.pics[index].tint[k];
}

/* A 2D picture by its image name: a picture ET's renderer made in memory (its
   fonts' glyph pages), else the image file. 0 none. name: the shader, for
   etl_show's lines. */
static qhandle_t etl_2d_image(const char *map, const char *name, int flags)
{
    char found[MAX_QPATH], path[MAX_QPATH + 1];
    int width, height;
    const unsigned char *rgba;
    if (etl.api->image_pixels(map, &width, &height, &rgba)) {
        const size_t size = (size_t)width * height * 4;
        byte *pixels = Z_Malloc(size);
        memcpy(pixels, rgba, size);
        const qhandle_t pic = R_RegisterRawImage(va("**etl**/%s", map), width, height, pixels, IT_PIC,
                                                 IF_SRGB | IF_NO_MIPMAPS);
        if (!pic)
            Z_Free(pixels);
        if (etl_show->integer > 1)
            Com_Printf("ET: 2D shader %s -> ET's %dx%d picture, pic %d\n", name, width, height, pic);
        return pic;
    }
    if (!Q3Shader_ResolveImage(map, found, sizeof(found)) &&
        !Q3Shader_ResolveImage(va("%s.tga", map), found, sizeof(found))) {
        if (etl_show->integer > 1)
            Com_Printf("ET: 2D shader %s: no picture %s\n", name, map);
        return 0;
    }
    Q_concat(path, sizeof(path), "/", found);
    const qhandle_t pic = R_RegisterImage(path, IT_PIC, IF_SRGB, NULL);
    if (etl_show->integer > 1)
        Com_Printf("ET: 2D shader %s -> %s, pic %d%s\n", name, found, pic,
                   flags & R_2D_ADDITIVE ? ", adds" : flags & R_2D_MULTIPLY ? ", multiplies" : "");
    return pic;
}

/* ALL ITS STAGES (etl_2d_stages; review_day/fixes/console2, 2026-12-22). GL1 draws
   a 2D picture with its shader's every stage, each blended over the last as the
   stage says, its texture coordinates moved by its tcMods and its colour and
   alpha by its rgbGen / alphaGen, on the clock of the 2D (tr_backend.c
   RB_SetGL2D: ri.Milliseconds()). etl_pic draws only the first stage, still:
   the console's background (console-16bit: clouds; clouds again x (1 + what is
   there), GL_DST_COLOR GL_ONE; a lightning flash added; the colditz_mask vignette
   blended over all) came out as the bright first layer alone, and the main
   menu's (ui/assets/et_clouds), the end-of-match portraits and the logos the
   same. A shader with more than one drawn stage, or one that moves (a tcMod, a
   wave), is kept here stage by stage for etl_2d_stages 1. */
static int etl_2d_staged(const q3shader_t *sh, const char *name)
{
    int drawn = 0;
    bool moves = false;
    for (int k = 0; k < sh->num_stages; k++) {
        const q3stage_t *st = &sh->stages[k];
        if (st->lightmap || !st->map[0])
            continue;
        drawn++;
        moves |= st->num_tcmods > 0 || st->rgbgen == Q3RGB_WAVE || st->alphagen == Q3ALPHAGEN_WAVE;
    }
    if (drawn < 2 && !moves)
        return -1;
    if (etl.numstaged >= ETL_STAGED)
        return -1;

    const int si = etl.numstaged++;
    int n = 0;
    for (int k = 0; k < sh->num_stages && n < Q3S_MAX_STAGES; k++) {
        const q3stage_t *st = &sh->stages[k];
        if (st->lightmap || !st->map[0])
            continue;
        etl_stage2d_t *o = &etl.staged[si].stages[n++];
        memset(o, 0, sizeof(*o));
        const int src = st->src_blend, dst = st->dst_blend;
        if ((src == Q3BF_NONE && dst == Q3BF_NONE) || (src == Q3BF_ONE && dst == Q3BF_ZERO))
            o->flags = R_2D_OPAQUE;                         // replaces what is there
        else if (src == Q3BF_ONE && dst == Q3BF_ONE)
            o->flags = R_2D_ADDITIVE | R_2D_OPAQUE;         // its colour added, alpha aside
        else if (src == Q3BF_SRC_ALPHA && dst == Q3BF_ONE)
            o->flags = R_2D_ADDITIVE;                       // its colour x alpha added
        else if (src == Q3BF_DST_COLOR && dst == Q3BF_ONE)
            o->flags = R_2D_DST_COLOR;                      // behind x (1 + colour)
        else if ((src == Q3BF_DST_COLOR && dst == Q3BF_ZERO) || (src == Q3BF_ZERO && dst == Q3BF_SRC_COLOR))
            o->flags = R_2D_MULTIPLY;                       // filter: behind x its grey
        else if (src == Q3BF_ZERO && dst == Q3BF_ONE_MINUS_SRC_ALPHA)
            o->black = true;                                // black over by its alpha
        else if (st->blend == Q3BLEND_ADD)
            o->flags = R_2D_ADDITIVE;
        else if (st->blend == Q3BLEND_FILTER)
            o->flags = R_2D_MULTIPLY;
        // else blended by its alpha (GL_SRC_ALPHA GL_ONE_MINUS_SRC_ALPHA and the rest)
        o->clamp = st->clamp;
        o->rgbgen = st->rgbgen;
        VectorCopy(st->rgb_const, o->rgb_const);
        o->rgb_wave = st->rgb_wave;
        o->alphagen = st->alphagen;
        o->alpha_const = st->alpha_const;
        o->alpha_wave = st->alpha_wave;
        o->num_tcmods = min(st->num_tcmods, Q3S_MAX_TCMODS);
        memcpy(o->tcmods, st->tcmods, sizeof(o->tcmods[0]) * o->num_tcmods);
        o->pic = st->white ? -1 : etl_2d_image(st->map, name, o->flags);
    }
    etl.staged[si].num_stages = n;
    if (etl_show->integer > 1 || (etl_show_2d && etl_show_2d->integer > 0))
        Com_Printf("ET: 2D shader %s: %d stages, drawn stage by stage with etl_2d_stages\n", name, n);
    return si;
}

// *index: the cache entry, for etl_pic_color; -1 (the SetColor as it is) when none
static qhandle_t etl_pic(int shader, const char *name, int *flags, int *index_out)
{
    *flags = 0;
    *index_out = -1;
    if (shader <= 0 || !name || !*name || !Q_stricmp(name, "white") || !Q_stricmp(name, "*white"))
        return -1;
    for (int i = 0; i < etl.numpics; i++)
        if (!Q_stricmp(etl.pics[i].name, name)) {
            *flags = etl.pics[i].flags;
            *index_out = i;
            return etl.pics[i].pic;
        }
    if (etl.numpics >= ETL_PICS)
        return 0;

    const int index = etl.numpics++;
    *index_out = index;
    Q_strlcpy(etl.pics[index].name, name, sizeof(etl.pics[index].name));
    etl.pics[index].pic = 0;
    etl.pics[index].flags = 0;
    etl.pics[index].vertex = 3;
    etl.pics[index].depth_equal = false;
    etl.pics[index].staged = -2;            // looked at when first drawn with etl_2d_stages
    for (int k = 0; k < 4; k++)
        etl.pics[index].tint[k] = 1.0f;

    char map[MAX_QPATH];
    const q3shader_t *sh = Q3Shader_Find(name);
    Q_strlcpy(map, name, sizeof(map));      // an implicit shader: its own picture
    if (sh) {
        int st = -1;
        for (int k = 0; st < 0 && k < sh->num_stages; k++)
            if (!sh->stages[k].lightmap && sh->stages[k].map[0])
                st = k;
        if (st < 0)
            return 0;
        const q3stage_t *stage = &sh->stages[st];
        bool black, filter;
        etl.pics[index].depth_equal = stage->depth_equal;
        const int blend = etl_stage_blend(stage, &black, &filter);
        if (blend == DECAL_ADD)
            *flags = etl.pics[index].flags = R_2D_ADDITIVE;
        else if (blend == DECAL_DARKEN && filter)   // blendfunc filter: the binoculars' and scopes' masks
            *flags = etl.pics[index].flags = R_2D_MULTIPLY;
        else if (blend == DECAL_DARKEN)             // darkened by its brightness: 2D has no such blend,
            black = true;                           // black over by its alpha as before
        const bool rgb_vertex = stage->rgbgen == Q3RGB_LIGHTING;
        etl.pics[index].vertex = (rgb_vertex ? 1 : 0) |
            ((stage->alphagen == Q3ALPHAGEN_VERTEX || (stage->alphagen == Q3ALPHAGEN_DEFAULT && rgb_vertex)) ? 2 : 0);
        if (stage->rgbgen == Q3RGB_CONST)
            VectorCopy(stage->rgb_const, etl.pics[index].tint);
        if (black) {
            etl.pics[index].vertex &= ~1;
            VectorClear(etl.pics[index].tint);
        }
        if (stage->alphagen == Q3ALPHAGEN_CONST)
            etl.pics[index].tint[3] = stage->alpha_const;
        if (sh->stages[st].white)
            return etl.pics[index].pic = -1;
        Q_strlcpy(map, sh->stages[st].map, sizeof(map));
    }
    return etl.pics[index].pic = etl_2d_image(map, name, etl.pics[index].flags);
}

/* 2D PICTURES AHEAD OF TIME (etl_2d_preload 1; review_day/fixes/magenta,
   2026-12-22). A 2D picture used to be loaded the first time ET drew with its
   shader (etl_pic -> etl_2d_image). That is mid-frame, after the frame's start
   (R_BeginFrame: vkpt_textures_end_registration and the descriptor update), so
   in that frame its descriptor is still the invalid texture: a MAGENTA square
   for exactly one frame the first time on each map an icon is shown - the kill
   skull, a weapon's icon at the first switch, the name tag, the compass's
   icons, the team flag (fixes/play13 FOUND 1: goldrush gr_22/gr_23, oasis
   oa_post_19). GL1 uploads in trap_R_RegisterShader(NoMip), which ET's game
   and menus call at their start (CG_RegisterGraphics, the HUD's and limbo's
   assets) - so here every shader ET has registered that is not the world's
   or a model's (textures/, models/: materials, loaded with the map) gets its
   picture as soon as ET has it: its first stage's, as etl_pic picks it, and
   each drawn stage's (etl_2d_stages: the same images, found again by name when
   the picture is first drawn - the stage table itself is left for then). An
   effect's shader (sprites/, gfx/misc, ...) is taken as well: ET draws some of
   them as 2D too (the compass's sprites/escort, sprites/construct); its
   picture is a second, IT_PIC image of the same file. Room is kept in
   etl.pics for shaders first drawn later. Run right after ET's frame
   (CL_ETL_Frame), before ours starts, so the pictures' textures are made at
   that frame's start; again at the 3D view and the 2D (after a new world
   emptied the table: the images are found again, already there). The cost
   is on etl_show's line. 0: as before (on first draw). The renderer's etl_2d_wait_gpu is the net
   under it: a picture still not on the GPU is left out for its one frame. */
static bool etl_2d_preload_name(const char *name)
{
    static const char *const skip[] = { "textures/", "models/", "*", NULL };
    if (!name || !*name || !Q_stricmp(name, "white"))
        return false;
    for (int i = 0; skip[i]; i++)
        if (!Q_strncasecmp(name, skip[i], strlen(skip[i])))
            return false;
    return true;
}

static void etl_2d_preload_new(void)
{
    if (!etl_2d_preload || !etl_2d_preload->integer || !etl.api->asset_count || !etl.api->asset_name)
        return;
    // ET's game is on a map ours is still to load: what was registered now
    // would be freed at the end of that load (IMG_FreeUnused) - after it
    if (etl.following[0])
        return;
    const int count = etl.api->asset_count(ETE_ASSET_SHADER);
    if (etl.pics_preloaded < 1)
        etl.pics_preloaded = 1;        // 0 is the renderer's default
    if (count <= etl.pics_preloaded)
        return;
    int looked = 0, pics = 0, stages = 0;
    const int before = etl.numpics;
    const uint64_t t0 = Sys_Microseconds();
    etl_flare_register();
    int h;
    for (h = etl.pics_preloaded; h < count && etl.numpics < ETL_PICS - ETL_PICS_PRELOAD_SPARE; h++) {
        const char *name = etl.api->asset_name(ETE_ASSET_SHADER, h);
        if (!etl_2d_preload_name(name))
            continue;
        looked++;
        int flags, index;
        if (etl_pic(h, name, &flags, &index) > 0)
            pics++;
        // the other drawn stages' pictures (etl_2d_staged finds them again by name)
        const q3shader_t *sh = Q3Shader_Find(name);
        if (!sh)
            continue;
        int drawn = 0;
        for (int k = 0; k < sh->num_stages; k++)
            drawn += !sh->stages[k].lightmap && sh->stages[k].map[0];
        if (drawn < 2)
            continue;
        for (int k = 0, first = 1; k < sh->num_stages; k++) {
            const q3stage_t *st = &sh->stages[k];
            if (st->lightmap || !st->map[0])
                continue;
            if (first) {        // the one etl_pic took
                first = 0;
                continue;
            }
            if (!st->white && etl_2d_image(st->map, name, 0) > 0)
                stages++;
        }
    }
    if (etl_show->integer)
        Com_Printf("ET: 2D pictures ahead of time: shaders %d..%d, %d looked at, %d new, %d with a picture, "
                   "%d more stages, %.1f ms%s\n", etl.pics_preloaded, count - 1, looked, etl.numpics - before, pics,
                   stages, (Sys_Microseconds() - t0) / 1000.0, h < count ? " (table full)" : "");
    etl.pics_preloaded = count;     // a full table: the rest first drawn later, as before
}

/* MODELS AND SKINS AHEAD OF TIME (etl_model_preload; review_day/fixes/preload15,
   2026-12-22). A model ET's game draws was registered here the first time an
   entity showed it (etl_model -> R_RegisterModel, of the model with the .skin the
   game gave: R_ETSkinnedModel), its textures made at the next frame's start. ET's
   game registers every class's body, head, helmet and HUD head of both teams,
   and every weapon, at its start (cg_character.c CG_RegisterCharacter:
   trap_R_RegisterModel / trap_R_RegisterSkin; CG_RegisterWeapon), and GL1 loads
   their textures there. Ours did it at first sight, mid-game: the first follow of
   a class not yet seen on a map made 68 textures in 73 ms in one frame, its head
   and gun missing that frame (fixes/play14, goldrush), and the HUD head's skins -
   its class's face, the blood skins under 60 HP, eyes, helmet, inside.tga, the
   rank - were left out for a frame by etl_2d_wait_gpu the first time each was
   drawn (14 events in one session). Here, as soon as ET has them: every skin ET
   registered gets the textures of the shaders it names (each "surface,shader"
   line; the md3_ lines name models), loaded as a model's surface takes them
   (R_ETPreloadSkin: the same material the model then finds), and every MD3/MDC
   model ET registered is registered here too (its own surfaces' shaders; the
   model with a skin is still made when first drawn - a mesh read, its textures
   there already). An .mdm body is left to its first sight: its bind pose is
   fitted from the pose the game gives then (model_mdm.c). With etl_hud_models,
   the rank's pictures on the HUD helmet (arank<n> / xrank<n>, etl_hud_model_skin)
   are registered too, with the mip levels etl_hud_models_rank gives. 1 = the
   players' (models/players/: bodies' and heads' skins, helmets, caps, the HUD
   head and its blood skins, the ranks); 2 = every model and skin ET registered
   (weapons, map objects too). 0 = as before. Not while ours is loading a map ET
   went to (what is registered then is freed at that load's end). The cost is on
   etl_show's line. */
static qhandle_t etl_hud_model_skin(int shader, const char *name, bool mips, bool *alpha_test);

static bool etl_model_preload_wanted(const char *name, int level)
{
    if (!name || !Q_isalpha(*name))
        return false;           // a brush model ("*3"), none
    return level >= 2 || !Q_strncasecmp(name, "models/players/", 15);
}

// a .skin's shaders' textures; the number loaded
static int etl_preload_skin_file(const char *skin)
{
    char *text = NULL;
    int n = 0;

    if (FS_LoadFile(skin, (void **)&text) <= 0 || !text)
        return 0;
    for (const char *line = text; line && *line; ) {
        const char *eol = strchr(line, '\n');
        while (*line == ' ' || *line == '\t')
            line++;
        const char *comma = strchr(line, ',');
        if (comma && (!eol || comma < eol) && Q_strncasecmp(line, "md3_", 4) && line[0] != '/') {
            const char *v = comma + 1;
            size_t k = 0;
            char name[MAX_QPATH];
            while (*v == ' ' || *v == '\t' || *v == '"')
                v++;
            while (v[k] && v[k] != '\n' && v[k] != '\r' && v[k] != ' ' && v[k] != '\t' && v[k] != '"')
                k++;
            if (k > 0 && k < sizeof(name)) {
                memcpy(name, v, k);
                name[k] = 0;
                const char *ext = COM_FileExtension(name);
                if (Q_stricmp(ext, ".md3") && Q_stricmp(ext, ".mdc") && Q_stricmp(ext, ".mdm") &&
                    !Q_stristr(name, "nodraw") && R_ETPreloadSkin(name))
                    n++;
            }
        }
        line = eol ? eol + 1 : NULL;
    }
    FS_FreeFile(text);
    return n;
}

/* A model and a skin ET's game draws it with (cg_character.c, cg_weapons.c): the
   skin "<model>_<name>.skin" beside it (a body's .mdm and its class's skin, the
   helmet's, the cap's, the corpse's), the HUD head and every skin under
   models/players/hud/ (each class's face, the blood skins), a first-person part
   (v_*) and a skin in its folder (the team's: kar98_axis.skin). Others (the knife
   with knife_kbar's skin, the map's markers) are still made when first drawn. */
static bool etl_preload_pair(const char *model, const char *skin)
{
    char stem[MAX_QPATH];
    const size_t mlen = COM_StripExtension(stem, model, sizeof(stem));

    if (Q_stricmp(COM_FileExtension(skin), ".skin") || mlen >= sizeof(stem) - 1)
        return false;
    if (!Q_strncasecmp(skin, stem, mlen) && skin[mlen] == '_')
        return true;
    if (!Q_strncasecmp(model, "models/players/hud/", 19))
        return !Q_strncasecmp(skin, "models/players/hud/", 19);
    const char *base = COM_SkipPath(model);
    const size_t dir = base - model;
    return !Q_strncasecmp(base, "v_", 2) && dir > 0 && !Q_strncasecmp(skin, model, dir) && !strchr(skin + dir, '/');
}

/* Each such pair made as etl_model makes it (R_ETSkinnedModel), into its cache.
   An .mdm body is fitted to the pose the game gave a body (model_mdm.c A BODY NOT
   POSED YET): before the game has posed any (the run's first map, its first
   seconds), it waits; on the first map one body is then made per frame (each
   fit ~35 ms, so not all in one), on later maps all at the start. The number made. */
static int etl_preload_pairs(int num_models, int num_skins)
{
    int made = 0, waiting = 0, fits = 0;
    const bool pose = R_ETMDMPoseKnown();

    for (int h = 1; h < num_models && h < ETL_MODEL_CACHE; h++) {
        const char *name = etl.api->asset_name(ETE_ASSET_MODEL, h);
        if (!name || !Q_isalpha(*name))
            continue;
        const char *ext = COM_FileExtension(name);
        const bool mdm = !Q_stricmp(ext, ".mdm");
        if (!mdm && Q_stricmp(ext, ".md3") && Q_stricmp(ext, ".mdc"))
            continue;
        for (int k = 1; k < num_skins; k++) {
            const char *skin = etl.api->asset_name(ETE_ASSET_SKIN, k);
            if (!skin || !etl_preload_pair(name, skin))
                continue;
            int i;
            for (i = 0; i < etl.numskinned; i++)
                if (etl.skinned[i].model == h && etl.skinned[i].skin == k)
                    break;
            if (i < etl.numskinned || etl.numskinned >= ETL_SKINNED_CACHE)
                continue;
            if (mdm && (!pose || (etl.pairs_spread && fits > 0))) {
                waiting++;
                continue;
            }
            char alias[MAX_QPATH];
            qhandle_t m = 0;
            if (R_ETSkinnedModel(name, skin, alias, sizeof(alias)))
                m = R_RegisterModel(alias);
            etl.skinned[etl.numskinned].model = h;
            etl.skinned[etl.numskinned].skin = k;
            etl.skinned[etl.numskinned].handle = m;
            etl.numskinned++;
            made += m != 0;
            fits += mdm;
            if (etl_show->integer > 1)
                Com_Printf("ET: %s (%d) with %s (%d) ahead of time -> %s\n", name, h, skin, k, m ? alias : "not made");
        }
    }
    // the bodies still waiting for a pose, or one a frame
    etl.pairs_waiting = waiting;
    if (!pose && waiting)
        etl.pairs_spread = true;    // the game is to pose its first body on this map: from then one a frame
    return made;
}

static bool etl_is_rank_shader(const char *name)
{
    return name && !Q_strncasecmp(name, "models/players/", 15) &&
           (Q_stristr(name, "/common/arank") || Q_stristr(name, "/common/xrank"));
}

// every rank mesh (models/players/temperate/common/rank_*.md3) with every rank
// shader registered since the last call, made into etl_custom_model_for's cache
static int etl_preload_rank_meshes(int num_models, int num_shaders)
{
    int made = 0;
    if (etl_model_custom_cutout && etl_model_custom_cutout->integer)
        for (int h = etl.cutouts_preloaded; h < num_shaders; h++) {
            const char *name = etl.api->asset_name(ETE_ASSET_SHADER, h);
            if (!etl_is_rank_shader(name))
                continue;
            for (int m = 1; m < num_models; m++) {
                const char *mesh = etl.api->asset_name(ETE_ASSET_MODEL, m);
                if (mesh && Q_stristr(mesh, "players/temperate/common/rank_") && !Q_stricmp(COM_FileExtension(mesh), ".md3"))
                    made += etl_custom_model_for(m, mesh, h, name) != 0;
            }
        }
    etl.cutouts_preloaded = num_shaders;
    return made;
}

static void etl_model_preload_new(void)
{
    const int level = etl_model_preload ? etl_model_preload->integer : 0;

    if (level <= 0 || !etl.api->asset_count || !etl.api->asset_name || etl.following[0])
        return;
    const int num_models = etl.api->asset_count(ETE_ASSET_MODEL);
    const int num_skins = etl.api->asset_count(ETE_ASSET_SKIN);
    const int num_shaders = etl.api->asset_count(ETE_ASSET_SHADER);
    const bool ranks = etl_hud_models && etl_hud_models->integer > 0 &&
                       etl_hud_models_blend && etl_hud_models_blend->integer > 0;
    etl.models_preloaded = max(etl.models_preloaded, 1);    // 0 is the renderer's default
    etl.skins_preloaded = max(etl.skins_preloaded, 1);
    etl.ranks_preloaded = max(etl.ranks_preloaded, 1);
    etl.cutouts_preloaded = max(etl.cutouts_preloaded, 1);
    if (etl.pairs_waiting && level >= 2 && R_ETMDMPoseKnown()) {
        const uint64_t t0 = Sys_Microseconds();
        const int n = etl_preload_pairs(num_models, num_skins);
        if (etl_show->integer)
            Com_Printf("ET: bodies ahead of time: %d made, %.1f ms, %d still to make\n", n, (Sys_Microseconds() - t0) / 1000.0, etl.pairs_waiting);
    }
    if (num_models <= etl.models_preloaded && num_skins <= etl.skins_preloaded &&
        (!ranks || num_shaders <= etl.ranks_preloaded) && num_shaders <= etl.cutouts_preloaded)
        return;

    const uint64_t t0 = Sys_Microseconds();
    int models = 0, models_looked = 0, skins = 0, textures = 0, rank_pics = 0;
    for (int h = etl.models_preloaded; h < num_models; h++) {
        const char *name = etl.api->asset_name(ETE_ASSET_MODEL, h);
        if (!etl_model_preload_wanted(name, level))
            continue;
        const char *ext = COM_FileExtension(name);
        if (Q_stricmp(ext, ".md3") && Q_stricmp(ext, ".mdc"))
            continue;           // an .mdm body (its pose), an .mdx (bones only)
        models_looked++;
        if (R_RegisterModel(name))
            models++;
    }
    const uint64_t t1 = Sys_Microseconds();
    for (int h = etl.skins_preloaded; h < num_skins && R_ETPreloadSkin; h++) {
        const char *name = etl.api->asset_name(ETE_ASSET_SKIN, h);
        if (!etl_model_preload_wanted(name, level))
            continue;
        skins++;
        textures += etl_preload_skin_file(name);
    }
    const uint64_t t2 = Sys_Microseconds();
    // the models ET draws with a skin of its own choosing, made now into etl_model's cache
    const int bodies = level >= 2 ? etl_preload_pairs(num_models, num_skins) : 0;
    const uint64_t t3 = Sys_Microseconds();
    /* the rank meshes worn in the world (etl_custom_model_for) with every rank
       shader ET has: made now, whatever the HUD's switches (look49: they hung on
       etl_hud_models and etl_hud_models_blend). Made at first sight they work
       too (vkpt textures.c THE MASK OF AN IMAGE ALREADY UPLOADED); here they cost
       no frame. */
    const int rank_meshes = etl_preload_rank_meshes(num_models, num_shaders);
    if (ranks) {
        const bool mips = etl_hud_models_rank && etl_hud_models_rank->integer > 0;
        for (int h = etl.ranks_preloaded; h < num_shaders; h++) {
            const char *name = etl.api->asset_name(ETE_ASSET_SHADER, h);
            if (!etl_is_rank_shader(name))
                continue;
            bool alpha_test;
            if (etl_hud_model_skin(h, name, mips, &alpha_test) > 0)
                rank_pics++;
        }
        etl.ranks_preloaded = num_shaders;
    }
    if (etl_show->integer && rank_meshes)
        Com_Printf("ET: %d rank meshes ahead of time\n", rank_meshes);
    if (etl_show->integer && (models_looked || skins || bodies || rank_pics))
        Com_Printf("ET: models ahead of time (etl_model_preload %d): models %d..%d, %d looked at, %d registered, %.1f ms; "
                   "skins %d..%d, %d read, %d textures, %.1f ms; %d bodies, %.1f ms; %d rank pictures; %.1f ms in all\n",
                   level, etl.models_preloaded, num_models - 1, models_looked, models, (t1 - t0) / 1000.0,
                   etl.skins_preloaded, num_skins - 1, skins, textures, (t2 - t1) / 1000.0, bodies, (t3 - t2) / 1000.0,
                   rank_pics, (Sys_Microseconds() - t0) / 1000.0);
    etl.models_preloaded = num_models;
    etl.skins_preloaded = num_skins;
}

/* ET'S MAP LOAD INSIDE OURS (etl_load_hold; review_day/fixes/load17, 2026-12-22).
   Ours asks ET's game for the map at the end of its own load (CL_ETL_MapLoaded),
   and ET loaded it after: its server's map, its client's connect and cgame start
   (every class's models, skins and shaders registered), then the models, skins,
   2D and effect pictures ahead of time here (2.3-3.1 s), then their 850-980
   textures and the models' upload at the next frame's start (0.4 s and more) -
   all on the main thread, in frames of 1.3 s and 7.7 s, while the screen showed
   OUR stand-in camera's view of the map (a Quake II gun, no ET model) frozen for
   7.5 s (goldrush, fixes/load17 grabs). 1 = ours' load does it: ET's frames are
   run here until its client is on this map (its scene names the world and draws
   a view; ETL_HOLD_MAX_MS at most), the preloads run, the bodies are made (etl_model_bodies:
   for one the game poses here if no pose is known yet, at most 4 s of its game),
   and one frame of the load screen is drawn, whose start makes their textures
   and uploads the models. The map then appears with ET's view, playable. Nothing
   is left out: what ET registers later is still preloaded as before. On a
   renderer restart (vid_restart) it does not run. 0 = as before.
   ITS EDGES (review_day/fixes/hold19, 2026-12-22):
   - ET never gets there (a map ours has and ET's folders lack, one ET's engine
     drops while loading it): the wait was 60 s behind the load screen. Now ET's
     console is read while it waits: its "Can't find map" or a dropped load
     ("ERROR: ...") ends the wait at once, with a warning naming the line, and
     any other case ends it after ETL_HOLD_MAX_MS (ET needed 3.0-5.4 s in every
     load measured, fixes/load17). The map then plays as without the hold.
   - The same map again ("map et/goldrush" on goldrush, or any map change while
     ET's scene still names the map asked for): the scene ET drew last names the
     world and has a view before ET has even read the command, so the hold passed
     at once on the old scene. Now, when ours asks ET for the map, the world ET
     has then (its world_serial) is not taken: only one ET loaded after.
   - No pose known and no body drawn (a first session with no bots, all in limbo):
     with etl_model_bodies 1 every body now starts from its animation file
     (model_mdm.c THE START FROM THE BODY'S ANIMATIONS), so there is no wait for
     the game's pose; the 4 s wait is left only for when that file is not read. */
#define ETL_HOLD_MAX_MS     12000
static void etl_hold_screen(void)
{
    // a frame of the load screen as it is (CL_LoadState): its R_BeginFrame makes
    // the textures registered since and uploads the models (vkpt main.c)
    const unsigned held = cls.disable_screen;
    if (held) {
        cls.disable_screen = 0;
        SCR_BeginLoadingPlaque();       // the plaque's frame, the screen held again
        if (!cls.disable_screen) {
            SCR_UpdateScreen();
            cls.disable_screen = held;
        }
    } else {
        SCR_UpdateScreen();
    }
    VID_PumpEvents();
}

// ET's client is on our map: its scene names the world and has a view
static bool etl_hold_ready(const ete_scene_t *scene)
{
    char name[MAX_QPATH];

    if (!scene || !scene->world || !scene->world[0] || scene->num_views < 1)
        return false;
    const char *base = scene->world;
    if (!Q_strncasecmp(base, "maps/", 5))
        base += 5;
    COM_StripExtension(name, base, sizeof(name));
    if (etl.hold_old_world >= 0 && scene->world_serial == etl.hold_old_world)
        return false;   // the world it had when ours asked: not yet the one asked for
    return !Q_stricmp(name, etl.map) && etl.api->asset_count && etl.api->asset_count(ETE_ASSET_MODEL) > 1;
}

// a body in ET's scene: its pose handed to the renderer (model_mdm.c R_ETSetMDMPose)
static bool etl_hold_pose(const ete_scene_t *scene)
{
    static float joints[128][12];

    for (int i = 0; scene && i < scene->num_entities; i++) {
        const ete_entity_t *e = &scene->entities[i];
        if (e->model_type != ETE_MODEL_MDM || !e->model_name || !e->model_name[0] || e->num_bones < 1 ||
            e->num_bones > (int)q_countof(joints) || e->first_bone < 0 || e->first_bone + e->num_bones > scene->num_bones)
            continue;
        for (int b = 0; b < e->num_bones; b++) {
            const ete_bone_t *bone = &scene->bones[e->first_bone + b];
            for (int k = 0; k < 3; k++) {
                joints[b][k * 4 + 0] = bone->axis[k][0];
                joints[b][k * 4 + 1] = bone->axis[k][1];
                joints[b][k * 4 + 2] = bone->axis[k][2];
                joints[b][k * 4 + 3] = bone->origin[k];
            }
        }
        R_ETSetMDMPose(e->model_name, (const float (*)[12])joints, e->num_bones);
        if (etl_show->integer)
            Com_Printf("ET: load: %s posed by its game, the bodies' start\n", e->model_name);
        return true;
    }
    return false;
}

static void etl_load_hold_run(void)
{
    const unsigned t0 = Sys_Milliseconds();
    const ete_scene_t *scene = etl.api->scene();
    int frames = 0;
    bool ready = etl_hold_ready(scene);

    // ET's frames until its client is on this map, or it says it will not be
    etl.hold_refused[0] = 0;
    etl.hold_server = false;
    etl.hold_watch = true;
    while (!ready && !etl.hold_refused[0] && Sys_Milliseconds() - t0 < ETL_HOLD_MAX_MS) {
        if (etl.api->frame() != ETE_RUNNING) {
            Com_EPrintf("ET: the engine stopped while loading: %s\n", etl.api->error());
            etl.state = ETL_DEAD;
            etl.active = false;
            etl.hold_watch = false;
            return;
        }
        frames++;
        etl_paks_poll();
        scene = etl.api->scene();
        ready = etl_hold_ready(scene);
        if (!(frames & 63))
            etl_hold_screen();      // the load screen kept alive, the window's events taken
    }
    /* fs_et_home_mod: the server's paks list asked for while ET loaded (a join
       with nothing to download loads the world in the frame that brought the
       list): its answer before the world's models are made, a few frames */
    if (ready && etl_paks_wanted()) {
        if (scene->world_serial != etl.world_serial && !etl_paks.wait)
            etl_paks.ask = true;
        for (int i = 0; i < 20 && (etl_paks.ask || etl_paks.wait); i++) {
            etl_paks_poll();
            if (etl.api->frame() != ETE_RUNNING)
                break;
            frames++;
        }
        etl_paks_poll();
        scene = etl.api->scene();
    }
    const unsigned t1 = Sys_Milliseconds();
    etl.hold_watch = false;
    etl.hold_old_world = -1;
    Com_LoadMark("ET game load");
    if (!ready) {
        if (etl.hold_refused[0]) {
            Com_WPrintf("ET: its game will not load %s (\"%s\"), %u ms (%d frames); the map plays without it\n",
                        etl.map, etl.hold_refused, t1 - t0, frames);
            // still on a map (its view drawn): followed back at once, not after etl_follow_wait's
            // 60 s; at its menu: the world its scene still names is not followed (etl_follow_world)
            scene = etl.api->scene();
            /* at its menu (no view) too: the world its scene still names is kept
               out by refused_menu; the map ours asked it to leave is not stale any
               more - ET's menu starting that same map at once is followed on its
               first view, not after etl_follow_wait's 60 s (fixes/black23 M1b) */
            etl.stale_world[0] = 0;
            if (!scene || scene->num_views < 1)
                etl.refused_menu = true;
            /* map_fail_console 1 and a map ET refuses (mdc25: its first, "+map et/<x>"): ET at its
               menu, ours would play the map without it - a window with ET's menu and no
               word of why, and with a cold shader cache black for minutes first, as the
               next frame (precache.c, right after this) builds every ray-tracing
               pipeline. Dropped instead, before that frame: ours back at no game, the
               console down, the reason its last line (client main.c CL_MapFailFrame).
               (fixes/mdc25) ANY MAP OF THE SESSION, not only its first (2026-12-23,
               fixes/misc27): the first-map test (no map, none left) was lost with the
               first drop, which leaves the refused name as the map ours left - so a
               second refusal went back to ET's menu with no word of why. ET at its menu
               after a refusal is the same dead end whatever came before (black23 M1b's
               "ET's menu may start a map ours follows" needs ET drawn; with the reason
               up instead, the next "map" typed starts as from the console). */
            if (etl.refused_menu && Cvar_VariableInteger("map_fail_console") > 0) {
                char why[MAX_QPATH * 2 + 64];
                Q_snprintf(why, sizeof(why), "ET: %s", etl.hold_refused);
                CL_MapLoadFailed(va("et/%s", etl.map), why, true);
                Com_Error(ERR_DROP, "ET will not load %s: %s", etl.map, etl.hold_refused);
            }
        } else {
            Com_WPrintf("ET: its game is not on %s after %u ms (%d frames); its models are made as they come\n", etl.map, t1 - t0, frames);
        }
        return;
    }
    // its world as the next view finds it (CL_ETL_RenderView would clear all made below)
    if (scene->world_serial != etl.world_serial) {
        etl.world_serial = scene->world_serial;
        etl_home_paks();
        etl_clear_models();
    }
    etl_fx_preload_new();
    etl_2d_preload_new();
    etl_model_preload_new();
    const unsigned t2 = Sys_Milliseconds();
    Com_LoadMark("ET preload");

    // the bodies waiting for a pose: one the game gives here (its first seconds)
    int pose_frames = 0;
    if (etl.pairs_waiting && etl_model_bodies->integer > 0) {
        while (!R_ETMDMPoseKnown() && Sys_Milliseconds() - t2 < 4000) {
            if (etl.api->frame() != ETE_RUNNING)
                break;
            pose_frames++;
            if (etl_hold_pose(etl.api->scene()))
                break;
            if (!(pose_frames & 63))
                etl_hold_screen();
        }
        if (R_ETMDMPoseKnown()) {
            etl.pairs_spread = false;   // all now, behind the load screen
            etl_model_preload_new();
        }
    }
    const unsigned t3 = Sys_Milliseconds();
    Com_LoadMark("ET bodies");

    // their textures made and the models uploaded behind the load screen
    etl_hold_screen();
    Com_LoadMark("ET textures");
    if (etl_show->integer)
        Com_Printf("ET: load: its game on %s after %u ms (%d frames), preload %u ms, bodies %u ms (%d frames, %d still to make), "
                   "textures %u ms; %u ms in all\n", etl.map, t1 - t0, frames, t2 - t1, t3 - t2, pose_frames, etl.pairs_waiting,
                   Sys_Milliseconds() - t3, Sys_Milliseconds() - t0);
}

static uint32_t etl_pack_color(const float c[4])
{
    color_t color;
    for (int i = 0; i < 4; i++)
        color.u8[i] = (uint8_t)(max(0.0f, min(1.0f, c[i])) * 255.0f + 0.5f);
    return color.u32;
}

/* THE COMPASS MAP CUT ROUND. ET draws levelshots/automap_mask into the
   screen's alpha, then the map with a blend that keeps it only where the
   mask is. The 2D layer here has no destination alpha: the mask's box is
   kept instead (its inscribed circle), and the next picture is drawn as a
   fan of triangles over that circle, each corner's texture coordinates
   found from where it falls on the picture's quad. */
#define ETL_MASK_SIDES_CUT  64     // the circle's sides, cutting a quad to it (etl_2d_depth_equal)
static struct {
    bool    on;
    bool    drawn;      // a mask was drawn this frame (etl_2d_depth_equal)
    float   cx, cy, r;
} etl_mask;

// a quad (corners 0..3 round its edge, a parallelogram) with its texture
// coordinates as two triangles, or cut to etl_mask's circle
static void etl_quad2d(const float p[4][2], const float st[4][2], uint32_t color, qhandle_t pic, int flags)
{
    const uint32_t c[3] = { color, color, color };

    if (!etl_mask.on) {
        const float xy0[3][2] = { { p[0][0], p[0][1] }, { p[1][0], p[1][1] }, { p[2][0], p[2][1] } };
        const float st0[3][2] = { { st[0][0], st[0][1] }, { st[1][0], st[1][1] }, { st[2][0], st[2][1] } };
        const float xy1[3][2] = { { p[0][0], p[0][1] }, { p[2][0], p[2][1] }, { p[3][0], p[3][1] } };
        const float st1[3][2] = { { st[0][0], st[0][1] }, { st[2][0], st[2][1] }, { st[3][0], st[3][1] } };
        R_DrawTriangle2D(xy0, st0, c, pic, flags);
        R_DrawTriangle2D(xy1, st1, c, pic, flags);
        return;
    }

    /* etl_2d_depth_equal: the quad cut to the circle - the part of it inside -
       not the circle filled from it: an icon is smaller than the circle */
    if (etl_2d_depth_equal && etl_2d_depth_equal->integer > 0) {
        enum { MAXV = 4 + ETL_MASK_SIDES_CUT + 2 };
        float poly[2][MAXV][4];     // x y s t
        int n = 4, cur = 0;
        for (int k = 0; k < 4; k++) {
            poly[0][k][0] = p[k][0];
            poly[0][k][1] = p[k][1];
            poly[0][k][2] = st[k][0];
            poly[0][k][3] = st[k][1];
        }
        for (int e = 0; e < ETL_MASK_SIDES_CUT && n >= 3; e++) {
            const float a0 = e * (2.0f * M_PI / ETL_MASK_SIDES_CUT), a1 = (e + 1) * (2.0f * M_PI / ETL_MASK_SIDES_CUT);
            const float ax = etl_mask.cx + etl_mask.r * cosf(a0), ay = etl_mask.cy + etl_mask.r * sinf(a0);
            const float bx = etl_mask.cx + etl_mask.r * cosf(a1), by = etl_mask.cy + etl_mask.r * sinf(a1);
            // inside: the centre's side of the edge
            const float sc = (bx - ax) * (etl_mask.cy - ay) - (by - ay) * (etl_mask.cx - ax) > 0 ? 1.0f : -1.0f;
            int m = 0;
            for (int k = 0; k < n; k++) {
                const float *u = poly[cur][k], *w = poly[cur][(k + 1) % n];
                const float du = sc * ((bx - ax) * (u[1] - ay) - (by - ay) * (u[0] - ax));
                const float dw = sc * ((bx - ax) * (w[1] - ay) - (by - ay) * (w[0] - ax));
                if (du >= 0.0f && m < MAXV)
                    memcpy(poly[cur ^ 1][m++], u, sizeof(poly[0][0]));
                if ((du >= 0.0f) != (dw >= 0.0f) && m < MAXV) {
                    const float f = du / (du - dw);
                    for (int j = 0; j < 4; j++)
                        poly[cur ^ 1][m][j] = u[j] + (w[j] - u[j]) * f;
                    m++;
                }
            }
            n = m;
            cur ^= 1;
        }
        for (int k = 1; k + 1 < n; k++) {
            const float *a = poly[cur][0], *b = poly[cur][k], *d = poly[cur][k + 1];
            const float txy[3][2] = { { a[0], a[1] }, { b[0], b[1] }, { d[0], d[1] } };
            const float tst[3][2] = { { a[2], a[3] }, { b[2], b[3] }, { d[2], d[3] } };
            R_DrawTriangle2D(txy, tst, c, pic, flags);
        }
        return;
    }

    // p = p0 + u (p1 - p0) + v (p3 - p0)
    const float e1x = p[1][0] - p[0][0], e1y = p[1][1] - p[0][1];
    const float e2x = p[3][0] - p[0][0], e2y = p[3][1] - p[0][1];
    const float det = e1x * e2y - e1y * e2x;
    if (fabsf(det) < 1e-6f)
        return;
#define ETL_MASK_SIDES  48
    float xy[ETL_MASK_SIDES + 1][2], uv[ETL_MASK_SIDES + 1][2];
    for (int i = 0; i <= ETL_MASK_SIDES; i++) {
        float x = etl_mask.cx, y = etl_mask.cy;
        if (i < ETL_MASK_SIDES) {
            const float a = i * (2.0f * M_PI / ETL_MASK_SIDES);
            x += etl_mask.r * cosf(a);
            y += etl_mask.r * sinf(a);
        }
        const float dx = x - p[0][0], dy = y - p[0][1];
        const float u = (dx * e2y - dy * e2x) / det, v = (e1x * dy - e1y * dx) / det;
        xy[i][0] = x;
        xy[i][1] = y;
        uv[i][0] = st[0][0] + u * (st[1][0] - st[0][0]) + v * (st[3][0] - st[0][0]);
        uv[i][1] = st[0][1] + u * (st[1][1] - st[0][1]) + v * (st[3][1] - st[0][1]);
    }
    for (int i = 0; i < ETL_MASK_SIDES; i++) {
        const int j = (i + 1) % ETL_MASK_SIDES;
        const float txy[3][2] = { { xy[ETL_MASK_SIDES][0], xy[ETL_MASK_SIDES][1] }, { xy[i][0], xy[i][1] }, { xy[j][0], xy[j][1] } };
        const float tst[3][2] = { { uv[ETL_MASK_SIDES][0], uv[ETL_MASK_SIDES][1] }, { uv[i][0], uv[i][1] }, { uv[j][0], uv[j][1] } };
        R_DrawTriangle2D(txy, tst, c, pic, flags);
    }
}

// a 1x1 white picture, for fills drawn as triangles
static qhandle_t etl_white_pic(void)
{
    if (!etl.white_pic) {
        byte *white = Z_Malloc(4);
        memset(white, 255, 4);
        etl.white_pic = R_RegisterRawImage("**etl_white**", 1, 1, white, IT_PIC, IF_NO_MIPMAPS);
        if (!etl.white_pic)
            Z_Free(white);
    }
    return etl.white_pic;
}

// the polygon in[n] (x y s t) cut to the side of coordinate axis = v that
// keep_above says; the corners left in out (at most n + 1)
static int etl_cut_poly(const float (*in)[4], int n, int axis, float v, bool keep_above, float (*out)[4])
{
    int m = 0;
    for (int k = 0; k < n; k++) {
        const float *a = in[k], *b = in[(k + 1) % n];
        const float da = keep_above ? a[axis] - v : v - a[axis];
        const float db = keep_above ? b[axis] - v : v - b[axis];
        if (da >= 0.0f)
            memcpy(out[m++], a, sizeof(out[0]));
        if ((da >= 0.0f) != (db >= 0.0f)) {
            const float f = da / (da - db);
            for (int j = 0; j < 4; j++)
                out[m][j] = a[j] + (b[j] - a[j]) * f;
            m++;
        }
    }
    return m;
}

/* One stage of a 2D picture, its corners p (our pixels) and st (the stage's
   own, after its tcMods), as triangles. A clampMap stage: the quad cut where its
   texture coordinates cross 0 and 1 (into at most 9 pieces), each piece's
   corners clamped to 0..1 - exactly GL's clamp to the edge, as the coordinates
   run straight across each piece. */
static void etl_stage_quad(const float p[4][2], const float st[4][2], uint32_t color, qhandle_t pic, int flags, bool clamp)
{
    const uint32_t c[3] = { color, color, color };
    float quad[4][4];
    for (int k = 0; k < 4; k++) {
        quad[k][0] = p[k][0];
        quad[k][1] = p[k][1];
        quad[k][2] = st[k][0];
        quad[k][3] = st[k][1];
    }
    float sband[3][12][4], piece[12][4], tmp[12][4];
    int ns[3];
    if (!clamp) {
        memcpy(sband[0], quad, sizeof(quad));
        ns[0] = 4;
        ns[1] = ns[2] = 0;
    } else {
        ns[0] = etl_cut_poly((const float (*)[4])quad, 4, 2, 0.0f, false, sband[0]);
        int n = etl_cut_poly((const float (*)[4])quad, 4, 2, 0.0f, true, tmp);
        ns[1] = n >= 3 ? etl_cut_poly((const float (*)[4])tmp, n, 2, 1.0f, false, sband[1]) : 0;
        ns[2] = etl_cut_poly((const float (*)[4])quad, 4, 2, 1.0f, true, sband[2]);
    }
    for (int b = 0; b < 3; b++) {
        if (ns[b] < 3)
            continue;
        for (int tb = 0; tb < (clamp ? 3 : 1); tb++) {
            int n;
            if (!clamp) {
                memcpy(piece, sband[b], sizeof(float) * 4 * ns[b]);
                n = ns[b];
            } else if (tb == 0) {
                n = etl_cut_poly((const float (*)[4])sband[b], ns[b], 3, 0.0f, false, piece);
            } else if (tb == 1) {
                n = etl_cut_poly((const float (*)[4])sband[b], ns[b], 3, 0.0f, true, tmp);
                n = n >= 3 ? etl_cut_poly((const float (*)[4])tmp, n, 3, 1.0f, false, piece) : 0;
            } else {
                n = etl_cut_poly((const float (*)[4])sband[b], ns[b], 3, 1.0f, true, piece);
            }
            for (int k = 1; k + 1 < n; k++) {
                const int idx[3] = { 0, k, k + 1 };
                float xy[3][2], tst[3][2];
                for (int v = 0; v < 3; v++) {
                    xy[v][0] = piece[idx[v]][0];
                    xy[v][1] = piece[idx[v]][1];
                    tst[v][0] = clamp ? max(0.0f, min(1.0f, piece[idx[v]][2])) : piece[idx[v]][2];
                    tst[v][1] = clamp ? max(0.0f, min(1.0f, piece[idx[v]][3])) : piece[idx[v]][3];
                }
                R_DrawTriangle2D(xy, tst, c, pic, flags);
            }
        }
    }
}

/* A 2D picture drawn with all its shader's stages (etl_2d_stages, ALL ITS
   STAGES above), as GL1 draws a stretch pic (tr_shade.c RB_StageIteratorGeneric
   on the 2D's four corners): each stage's colour and alpha (rgbGen / alphaGen:
   identity 1, const, wave clamped to 0..1, vertex the SetColor's), its texture
   coordinates through its tcMods in order (scroll - only the fraction kept -,
   scale, rotate, stretch, transform, turb on the corners' screen places), and
   its blend. false: not such a picture, drawn the usual way. */
static bool etl_draw_staged(const ete_draw2d_t *d, int index, float sx, float sy)
{
    if (!etl_2d_stages || etl_2d_stages->integer <= 0 || !R_DrawTriangle2D || index < 0 || d->kind != ETE_2D_PIC)
        return false;
    if (etl.pics[index].staged == -2) {
        const q3shader_t *sh = Q3Shader_Find(etl.pics[index].name);
        etl.pics[index].staged = sh ? etl_2d_staged(sh, etl.pics[index].name) : -1;
    }
    if (etl.pics[index].staged < 0)
        return false;

    const float time = cls.realtime * 0.001f;   // the 2D's clock: GL1's ri.Milliseconds()
    const float ex[4] = { d->x, d->x + d->w, d->x + d->w, d->x };
    const float ey[4] = { d->y, d->y, d->y + d->h, d->y + d->h };
    float p[4][2];
    for (int k = 0; k < 4; k++) {
        p[k][0] = ex[k] * sx;
        p[k][1] = ey[k] * sy;
    }
    const etl_staged_t *S = &etl.staged[etl.pics[index].staged];
    for (int i = 0; i < S->num_stages; i++) {
        const etl_stage2d_t *o = &S->stages[i];
        qhandle_t pic = o->pic;
        if (pic < 0)
            pic = etl_white_pic();
        if (pic <= 0)
            continue;

        float c[4] = { 1, 1, 1, 1 };
        switch (o->rgbgen) {
        case Q3RGB_CONST:
            VectorCopy(o->rgb_const, c);
            break;
        case Q3RGB_WAVE:
            c[0] = c[1] = c[2] = max(0.0f, min(1.0f, Q3Shader_EvalWave(&o->rgb_wave, time)));
            break;
        case Q3RGB_LIGHTING:
            VectorCopy(d->color, c);
            break;
        case Q3RGB_ONE_MINUS_LIGHTING:
            for (int k = 0; k < 3; k++)
                c[k] = 1.0f - d->color[k];
            break;
        default:
            break;
        }
        switch (o->alphagen) {
        case Q3ALPHAGEN_CONST:
            c[3] = o->alpha_const;
            break;
        case Q3ALPHAGEN_WAVE:
            c[3] = max(0.0f, min(1.0f, Q3Shader_EvalWave(&o->alpha_wave, time)));
            break;
        case Q3ALPHAGEN_VERTEX:
            c[3] = d->color[3];
            break;
        case Q3ALPHAGEN_ONE_MINUS_VERTEX:
            c[3] = 1.0f - d->color[3];
            break;
        case Q3ALPHAGEN_DEFAULT:
            if (o->rgbgen == Q3RGB_LIGHTING)
                c[3] = d->color[3];
            break;
        default:
            break;
        }
        if (o->black)
            VectorClear(c);
        if (o->flags & R_2D_OPAQUE)
            c[3] = 1.0f;

        float st[4][2] = { { d->s1, d->t1 }, { d->s2, d->t1 }, { d->s2, d->t2 }, { d->s1, d->t2 } };
        for (int m = 0; m < o->num_tcmods; m++) {
            const q3tcmod_t *tm = &o->tcmods[m];
            float mat[6] = { 1, 0, 0, 1, 0, 0 };    // s' = s m0 + t m2 + m4, t' = s m1 + t m3 + m5
            switch (tm->type) {
            case Q3TCMOD_SCROLL: {
                float os = tm->v[0] * time, ot = tm->v[1] * time;
                os -= floorf(os);
                ot -= floorf(ot);
                mat[4] = os;
                mat[5] = ot;
                break;
            }
            case Q3TCMOD_SCALE:
                mat[0] = tm->v[0];
                mat[3] = tm->v[1];
                break;
            case Q3TCMOD_ROTATE: {
                const float a = DEG2RAD(-tm->v[0] * time), sn = sinf(a), cs = cosf(a);
                mat[0] = cs; mat[2] = -sn; mat[4] = 0.5f - 0.5f * cs + 0.5f * sn;
                mat[1] = sn; mat[3] = cs;  mat[5] = 0.5f - 0.5f * sn - 0.5f * cs;
                break;
            }
            case Q3TCMOD_STRETCH: {
                const float w = Q3Shader_EvalWave(&tm->wave, time);
                const float s = fabsf(w) > 1e-6f ? 1.0f / w : 1.0f;
                mat[0] = mat[3] = s;
                mat[4] = mat[5] = 0.5f - 0.5f * s;
                break;
            }
            case Q3TCMOD_TRANSFORM:
                memcpy(mat, tm->v, sizeof(mat));
                break;
            case Q3TCMOD_TURB: {
                const float now = tm->wave.phase + time * tm->wave.freq;
                for (int k = 0; k < 4; k++) {
                    st[k][0] += sinf((ex[k] * (1.0f / 128) * 0.125f + now) * 2.0f * M_PI) * tm->wave.amp;
                    st[k][1] += sinf((ey[k] * (1.0f / 128) * 0.125f + now) * 2.0f * M_PI) * tm->wave.amp;
                }
                continue;
            }
            default:
                continue;
            }
            for (int k = 0; k < 4; k++) {
                const float s = st[k][0], t = st[k][1];
                st[k][0] = s * mat[0] + t * mat[2] + mat[4];
                st[k][1] = s * mat[1] + t * mat[3] + mat[5];
            }
        }
        etl_stage_quad(p, (const float (*)[2])st, etl_pack_color(c), pic, o->flags, o->clamp);
    }
    return true;
}

/* A HUD MODEL'S OWN SHADER AS ITS SKIN (etl_hud_models_blend; review_day/fixes/head14,
   rank14). The rank on the HUD head's helmet is the rank model drawn with
   customShader models/players/temperate/common/arank<n> (Allied, picture
   rank<n>.tga) or xrank<n> (Axis, xrank<n>.tga) - cg_limbopanel.c CG_DrawPlayerHead,
   rankicons[rank][team][1]; legacy_models_players.shader: polygonoffset, one
   stage: map, alphaFunc GE128, rgbGen lightingDiffuse. (gfx/hud/ranks/xrank<n>,
   "nomipmaps", blended, rgbGen vertex, is the 2D icon's - [0] - and head14 took
   the head's from it by mistake.) head13 drew the picture as a 2D pic (IT_PIC,
   NEAREST with pt_bilerp_pics 0): a hard dark outline. head14 registered it as a
   model's skin (IT_SKIN: the models' filtered sampler) WITHOUT mip levels and
   blended it. With mips (etl_hud_models_rank 1, review_day/fixes/rank14) it is
   read as GL1 reads the stage, and *alpha_test says the stage has alphaFunc
   GE128 (drawn so, MODEL2D_SCENE_ALPHA_TEST). An image is found by name and type
   only: whoever registers rank<n>.tga first in a map (this, or a player's rank in
   the world, which has mips) sets whether it has mip levels - so etl_hud_models_rank
   is meant to be set before the map loads (et.cfg). The image's path is looked up
   once per shader name; the image is registered each time (a hash lookup), so a
   new map's registration keeps it. 0: no picture. */
static qhandle_t etl_hud_model_skin(int shader, const char *name, bool mips, bool *alpha_test)
{
    static struct { char name[MAX_QPATH]; char path[MAX_QPATH + 1]; bool alpha_ge128; } known[32];  // 20 ranks (etl_model_preload)
    static int num_known;
    *alpha_test = false;
    if (shader <= 0 || !name || !*name)
        return 0;
    int k;
    for (k = 0; k < num_known; k++)
        if (!Q_stricmp(known[k].name, name))
            break;
    if (k == num_known) {
        char map[MAX_QPATH], found[MAX_QPATH];
        bool ge128 = false;
        const q3shader_t *sh = Q3Shader_Find(name);
        Q_strlcpy(map, name, sizeof(map));      // an implicit shader: its own picture
        if (sh) {
            int st = -1;
            for (int i = 0; st < 0 && i < sh->num_stages; i++)
                if (!sh->stages[i].lightmap && sh->stages[i].map[0] && !sh->stages[i].white)
                    st = i;
            if (st < 0)
                return 0;
            Q_strlcpy(map, sh->stages[st].map, sizeof(map));
            ge128 = sh->stages[st].alpha_test && sh->stages[st].alpha_func == Q3ALPHA_GE128;
        }
        if (!Q3Shader_ResolveImage(map, found, sizeof(found)) &&
            !Q3Shader_ResolveImage(va("%s.tga", map), found, sizeof(found)))
            return 0;
        k = num_known < q_countof(known) ? num_known++ : q_countof(known) - 1;
        Q_strlcpy(known[k].name, name, sizeof(known[k].name));
        Q_concat(known[k].path, sizeof(known[k].path), "/", found);
        known[k].alpha_ge128 = ge128;
        if (etl_show->integer > 1)
            Com_Printf("ET: hud model shader %s -> skin %s%s\n", name, found, ge128 ? " (alphaFunc GE128)" : "");
    }
    *alpha_test = known[k].alpha_ge128;
    return R_RegisterImage(known[k].path, IT_SKIN, IF_SRGB | (mips ? 0 : IF_NO_MIPMAPS), NULL);
}

/* THE HUD'S OWN 3D VIEWS (etl_hud_models; review_day/fixes/hud2d, 2026-12-22). ET
   draws the player's head at the HUD's bottom left (cg_draw_hud.c
   CG_DrawPlayerStatusHead -> cg_limbopanel.c CG_DrawPlayerHead) as a 3D scene of its
   own: a view with no world (RDF_NOWORLDMODEL), fov 8 x 10, over the HUD's box, with
   the hud head model (character->hudhead, its skin, its talking/pain animation), the
   helmet on its tag_mouth and the rank on the helmet. The capture has those views
   and their models (etl_main_view passes them over), but nothing drew them: the
   HUD had no head. 1 = each such view's MD3/MDC models drawn, at the point of the 2D
   where the game rendered the view, by the renderer's model-in-2D as one scene
   (R_DrawModelScene2D: transformed, lit with ET's no-world light and resolved on
   the CPU as a depth buffer would; the view's camera as its own). A model drawn
   with a shader of its own (the rank's icon) is left out. 0 = not drawn, as
   before. Live. */
static void etl_draw_hud_view(const ete_scene_t *scene, const ete_view_t *v, float sx, float sy)
{
    if (!R_DrawModel2D || !(v->rdflags & ETE_RDF_NOWORLDMODEL) || v->width <= 0 || v->height <= 0)
        return;
    /* ONE SCENE (review_day/fixes/combo): GL1 draws the view's models with one depth
       buffer, so the helmet's inner liner is hidden by the face in front of it. Each
       model drawn on its own (R_DrawModel2D: sorted alone, the helmet after the head
       and wholly over it) laid that liner over the face. All of the view's models go
       to R_DrawModelScene2D together, which resolves what hides what as a depth
       buffer would, lit with ET's own light for a view with no world. */
    /* ITS BLENDED LAYERS (etl_hud_models_blend; review_day/fixes/head13): under 60 HP
       ET draws the head again with a blood skin (cg_draw_hud.c painshader:
       damagedskins/blood01-04, blendfunc blend), and with a rank the helmet carries
       its chevrons (the rank model with customShader models/players/temperate/
       common/arank<n> or xrank<n>: polygonoffset, alphaFunc GE128, rgbGen
       lightingDiffuse - see etl_hud_model_skin). Both were left out: a hurt head
       had no blood, a ranked one a bare helmet. 1 = both drawn over what they lie
       on (MODEL2D_SCENE_BLEND; the rank's picture as the model's skin,
       RF_TRANSLUCENT: hides nothing, blended). 0 = left out, as before. Live.
       EXACT (etl_hud_models_exact): the pixels where two of its triangles pass
       through each other (the "look up" idle tips the forehead into the brim)
       finished as a depth buffer leaves them (MODEL2D_SCENE_EXACT), and a
       two-sided skin's far side kept (the Allied chin strap, "cull disable": it was
       dotted; review_day/fixes/head14). 0 = the triangles' order alone, as
       before: a stepped edge there. Live.
       The rank's picture is a skin lit as the helmet (lightingDiffuse; head14: it
       was a NEAREST 2D pic at full light, hard-edged and 7-12% bright), without
       mip levels and blended. RANK AS ITS SHADER (etl_hud_models_rank 1;
       review_day/fixes/rank14): with its mip levels, and kept where its alpha is
       at least 128, not blended (MODEL2D_SCENE_ALPHA_TEST) - stock's chevrons.
       FILTER (etl_hud_models_filter; rank14): 1 = every texture of the view read
       at the mip level GL1 takes with ET's defaults (r_textureMode
       GL_LINEAR_MIPMAP_NEAREST, no anisotropy: MODEL2D_SCENE_GL1_MIP). The
       path tracer's sampler is anisotropic: it took the level from a strip's
       short side, and the Allied chin strap (a band seen edge-on, a narrow brown
       line in a black field of the helmet's inside.tga) stayed light brown where
       GL1's level, from the long side, is mostly that black. 0 = as before.
       Live. (Not followed: ET's default r_picmip 1, which loads stock's model
       pictures at half size - its softer chevrons and face.) CPU:
       etl_hud_models_cache (in the renderer, draw.c) keeps the resolved order
       between frames. */
    const bool blend = etl_hud_models_blend && etl_hud_models_blend->integer > 0;
    const bool rank_shader = etl_hud_models_rank && etl_hud_models_rank->integer > 0;
    const int filter = etl_hud_models_filter ? etl_hud_models_filter->integer : 0;
    int scene_flags = 0;
    entity_t ents[16];
    int num = 0;
    for (int k = 0; k < v->num_entities && num < q_countof(ents); k++) {
        const int idx = v->first_entity + k;
        if (idx < 0 || idx >= scene->num_entities)
            break;
        const ete_entity_t *e = &scene->entities[idx];
        if (e->type != ETE_ENT_MODEL || (e->custom_shader > 0 && !blend) ||
            (e->model_type != ETE_MODEL_MD3 && e->model_type != ETE_MODEL_MDC))
            continue;
        qhandle_t over = 0;
        if (e->custom_shader > 0) {
            bool alpha_test;
            over = etl_hud_model_skin(e->custom_shader, e->shader_name, rank_shader, &alpha_test);
            if (over <= 0)
                continue;
            if (rank_shader && alpha_test)
                scene_flags |= MODEL2D_SCENE_ALPHA_TEST;
        }
        const qhandle_t h = etl_model(e);
        if (!h)
            continue;
        entity_t *ent = &ents[num++];
        vec3_t d;
        memset(ent, 0, sizeof(*ent));
        ent->model = h;
        if (over > 0) {
            ent->skin = over;
            ent->flags |= RF_TRANSLUCENT;
        }
        // in the view's own camera: ahead +X, left +Y, up +Z (ET's axis rows)
        VectorSubtract(e->origin, v->origin, d);
        for (int i = 0; i < 3; i++)
            ent->origin[i] = DotProduct(d, v->axis[i]);
        VectorCopy(ent->origin, ent->oldorigin);
        ent->has_axis = true;
        for (int r = 0; r < 3; r++)
            for (int i = 0; i < 3; i++)
                ent->axis[r][i] = DotProduct(e->axis[r], v->axis[i]);
        ent->scale = 1.0f;
        ent->frame = e->frame;
        ent->oldframe = e->old_frame;
        ent->backlerp = e->backlerp;
        ent->alpha = 1.0f;
        if (e->renderfx & ETE_RF_MINLIGHT)
            ent->flags |= RF_MINLIGHT;
        if (etl_show->integer > 1)
            Com_Printf("ET: hud view %d %d %d %d fov %.1f %.1f: %s frame %d old %d lerp %.2f origin %.1f %.1f %.1f fwd %.2f %.2f %.2f rfx %#x\n",
                       v->x, v->y, v->width, v->height, v->fov_x, v->fov_y, e->model_name ? e->model_name : "",
                       e->frame, e->old_frame, e->backlerp, ent->origin[0], ent->origin[1], ent->origin[2],
                       ent->axis[0][0], ent->axis[0][1], ent->axis[0][2], e->renderfx);
    }
    if (!num)
        return;
    // cut to the view's box, as GL1's viewport cuts it (the head's neck runs below it)
    const clipRect_t box = { (int)floorf(v->x * sx), (int)ceilf((v->x + v->width) * sx),
                             (int)floorf(v->y * sy), (int)ceilf((v->y + v->height) * sy) };
    R_ClearColor();
    R_SetClipRect(&box);
    if (R_DrawModelScene2D)
        R_DrawModelScene2D(v->x * sx, v->y * sy, v->width * sx, v->height * sy, v->fov_x, v->fov_y,
                           ents, num, MODEL2D_SCENE_ET_LIGHT | (blend ? MODEL2D_SCENE_BLEND : 0) |
                           (etl_hud_models_exact && etl_hud_models_exact->integer > 0 ? MODEL2D_SCENE_EXACT : 0) |
                           scene_flags | (filter > 0 ? MODEL2D_SCENE_GL1_MIP : 0));
    else
        for (int k = 0; k < num; k++)
            R_DrawModel2D(v->x * sx, v->y * sy, v->width * sx, v->height * sy, v->fov_x, v->fov_y, &ents[k]);
    R_SetClipRect(NULL);
}

static void etl_set_color(const float c[4])
{
    color_t color;
    for (int i = 0; i < 4; i++)
        color.u8[i] = (uint8_t)(max(0.0f, min(1.0f, c[i])) * 255.0f + 0.5f);
    R_SetColor(color.u32);
}

// true: ET's 2D was drawn (Quake II's HUD is not)
bool CL_ETL_Draw2D(void)
{
    if (!CL_ETL_Active() || !etl_draw2d->integer)
        return false;
    const ete_scene_t *scene = etl.api->scene();
    if (!scene || scene->screen_width <= 0 || scene->screen_height <= 0)
        return true;

    etl_2d_preload_new();

    const float sx = (float)r_config.width / scene->screen_width;
    const float sy = (float)r_config.height / scene->screen_height;

    R_SetScale(1.0f);
    R_SetAlphaScale(1.0f);
    etl_mask.on = false;
    etl_mask.drawn = false;
    int hud_view = 0;   // etl_hud_models: the views drawn so far
    const bool hud_models = etl_hud_models && etl_hud_models->integer > 0 && scene->views;
    for (int i = 0; i < scene->num_draw2d; i++) {
        const ete_draw2d_t *d = &scene->draw2d[i];
        for (; hud_models && hud_view < d->view && hud_view < scene->num_views; hud_view++)
            etl_draw_hud_view(scene, &scene->views[hud_view], sx, sy);
        int flags, index;
        const qhandle_t pic = etl_pic(d->shader, d->shader_name, &flags, &index);
        float col[4], col2[4];
        etl_pic_color(index, d->color, col);
        etl_pic_color(index, d->color2, col2);
        /* THE COMPASS'S ICONS CUT TO ITS CIRCLE TOO (etl_2d_depth_equal; review_day/fixes/
           hud2d, 2026-12-22). GL1 draws the mask (alphaFunc GE128, opaque) into the
           depth buffer, and every picture whose shader says depthFunc equal shows only
           where the mask wrote: the map (levelshots/<map>_cc_automap) and every icon
           drawn on it - legacy.shader's gfx/limbo/cm_* (dynamite, constructions, flags,
           the tank), ui/assets/mp_* (team mates, ammo and health) - for the rest of the
           frame. Only the picture right after the mask was cut here; an icon near the
           compass's edge (the 72-unit dynamite of an objective) showed whole, over and
           outside the ring - an extra icon on the compass. 1 = a depthFunc equal
           picture is cut to the last mask drawn this frame (none drawn: as before).
           0 = only the next picture, as before. Live. */
        const bool mask = etl_mask.on || (etl_mask.drawn && index >= 0 && etl.pics[index].depth_equal &&
                                          etl_2d_depth_equal && etl_2d_depth_equal->integer > 0);

        etl.draw2d_total++;
        if (etl_show_2d && etl_show_2d->integer > 0)
            Com_Printf("ET: 2D %d kind %d view %d %s flags %d pic %d box %.1f %.1f %.1f %.1f st %.3f %.3f %.3f %.3f rgba %.2f %.2f %.2f %.2f\n",
                       i, d->kind, d->view, d->shader_name ? d->shader_name : "", flags, pic, d->x, d->y, d->w, d->h,
                       d->s1, d->t1, d->s2, d->t2, col[0], col[1], col[2], col[3]);
        etl_mask.on = false;
        // the compass map's round mask: kept for the next picture
        if (d->kind == ETE_2D_PIC && R_DrawTriangle2D && d->shader_name &&
            !Q_stricmp(d->shader_name, "levelshots/automap_mask")) {
            etl_mask.on = true;
            etl_mask.drawn = true;
            etl_mask.cx = (d->x + d->w * 0.5f) * sx;
            etl_mask.cy = (d->y + d->h * 0.5f) * sy;
            etl_mask.r = min(d->w * sx, d->h * sy) * 0.5f;
            continue;
        }
        if (!pic) {
            etl.draw2d_skipped++;
            continue;
        }
        // its shader's every stage (etl_2d_stages: ALL ITS STAGES), not under the compass's mask
        if (!mask && etl_draw_staged(d, index, sx, sy))
            continue;
        if (d->kind == ETE_2D_POLYS) {
            // a fan, each corner its own colour
            if (!R_DrawTriangle2D || pic < 0 || d->num_verts < 3 ||
                d->first_vert + d->num_verts > scene->num_draw2d_verts) {
                etl.draw2d_skipped++;
                continue;
            }
            const ete_poly_vert_t *v = &scene->draw2d_verts[d->first_vert];
            for (int k = 1; k + 1 < d->num_verts; k++) {
                const int idx[3] = { 0, k, k + 1 };
                float xy[3][2], st[3][2];
                uint32_t c[3];
                for (int n = 0; n < 3; n++) {
                    color_t cc;
                    xy[n][0] = v[idx[n]].xyz[0] * sx;
                    xy[n][1] = v[idx[n]].xyz[1] * sy;
                    st[n][0] = v[idx[n]].st[0];
                    st[n][1] = v[idx[n]].st[1];
                    memcpy(cc.u8, v[idx[n]].rgba, 4);
                    c[n] = cc.u32;
                }
                R_DrawTriangle2D(xy, st, c, pic, flags);
            }
            continue;
        }
        if (R_DrawTriangle2D && d->kind == ETE_2D_GRADIENT) {
            // its top corners the colour set, its bottom ones the gradient's
            // (tr_backend.c RB_StretchPicGradient; gradient_type is not used)
            qhandle_t g = pic;
            if (g < 0) {
                if (!etl.white_pic) {
                    byte *white = Z_Malloc(4);
                    memset(white, 255, 4);
                    etl.white_pic = R_RegisterRawImage("**etl_white**", 1, 1, white, IT_PIC, IF_NO_MIPMAPS);
                    if (!etl.white_pic)
                        Z_Free(white);
                }
                g = etl.white_pic;
            }
            if (g > 0) {
                const float x0 = d->x * sx, y0 = d->y * sy, x1 = (d->x + d->w) * sx, y1 = (d->y + d->h) * sy;
                const uint32_t top = etl_pack_color(col), bottom = etl_pack_color(col2);
                const float xy0[3][2] = { { x0, y0 }, { x1, y0 }, { x1, y1 } };
                const float st0[3][2] = { { d->s1, d->t1 }, { d->s2, d->t1 }, { d->s2, d->t2 } };
                const uint32_t c0[3] = { top, top, bottom };
                const float xy1[3][2] = { { x0, y0 }, { x1, y1 }, { x0, y1 } };
                const float st1[3][2] = { { d->s1, d->t1 }, { d->s2, d->t2 }, { d->s1, d->t2 } };
                const uint32_t c1[3] = { top, bottom, bottom };
                R_DrawTriangle2D(xy0, st0, c0, g, flags);
                R_DrawTriangle2D(xy1, st1, c1, g, flags);
                continue;
            }
        }
        // turned, cut round or added: as triangles
        if (R_DrawTriangle2D && pic > 0 && (d->kind == ETE_2D_ROTATED || mask || flags)) {
            // as ET's renderer lays it out (tr_backend.c RB_RotatedPic): a
            // square round the box's centre, its corners the box's
            // half-diagonal out at angle + 0, 1/4, 1/2, 3/4 of a turn
            float p[4][2];
            const float st[4][2] = { { d->s1, d->t1 }, { d->s2, d->t1 }, { d->s2, d->t2 }, { d->s1, d->t2 } };
            if (d->kind == ETE_2D_ROTATED) {
                const float hw = d->w * 0.5f, hh = d->h * 0.5f, r = sqrtf(hw * hw + hh * hh);
                for (int k = 0; k < 4; k++) {
                    const float a = (d->angle + k * 0.25f) * 2.0f * M_PI;
                    p[k][0] = (d->x + hw + cosf(a) * r) * sx;
                    p[k][1] = (d->y + hh + sinf(a) * r) * sy;
                }
            } else {
                p[0][0] = p[3][0] = d->x * sx;
                p[1][0] = p[2][0] = (d->x + d->w) * sx;
                p[0][1] = p[1][1] = d->y * sy;
                p[2][1] = p[3][1] = (d->y + d->h) * sy;
            }
            etl_mask.on = mask;
            etl_quad2d(p, st, etl_pack_color(col), pic, flags);
            etl_mask.on = false;
            continue;
        }
        etl_set_color(col);
        if (d->kind == ETE_2D_ROTATED) {
            // ET's square round the box's centre (ETE_2D_ROTATED): its first
            // corner, the picture's top left, at angle turns, so the picture
            // is turned 3/8 of a turn past that, clockwise on the screen
            const float cx = (d->x + d->w * 0.5f) * sx, cy = (d->y + d->h * 0.5f) * sy;
            const float side = sqrtf(d->w * d->w + d->h * d->h) * 0.70710678f;
            const float angle = d->angle * 2.0f * M_PI + 0.75f * M_PI;
            if (pic > 0)
                R_DrawRotatedPic(cx, cy, side * sx, side * sy, angle, pic);
            continue;
        }
        if (pic < 0) {
            color_t color;
            for (int k = 0; k < 4; k++)
                color.u8[k] = (uint8_t)(max(0.0f, min(1.0f, col[k])) * 255.0f + 0.5f);
            R_ClearColor();
            R_DrawFill32(Q_rint(d->x * sx), Q_rint(d->y * sy), Q_rint((d->x + d->w) * sx) - Q_rint(d->x * sx),
                         Q_rint((d->y + d->h) * sy) - Q_rint(d->y * sy), color.u32);
            continue;
        }
        R_DrawStretchSubPic(d->x * sx, d->y * sy, d->w * sx, d->h * sy, d->s1, d->t1, d->s2, d->t2, pic);
    }
    for (; hud_models && hud_view < scene->num_views; hud_view++)
        etl_draw_hud_view(scene, &scene->views[hud_view], sx, sy);
    if (etl_show_2d && etl_show_2d->integer > 0) {
        for (int v = 0; v < scene->num_views; v++)
            Com_Printf("ET: 2D view %d: %d %d %d %d rdflags %d, %d entities\n", v, scene->views[v].x, scene->views[v].y,
                       scene->views[v].width, scene->views[v].height, scene->views[v].rdflags, scene->views[v].num_entities);
        Cvar_SetInteger(etl_show_2d, etl_show_2d->integer - 1, FROM_CODE);
    }
    R_ClearColor();
    // what follows (Quake II RTX's menu, console, overlays) is not ET's 2D
    if (R_End2DGameLayer)
        R_End2DGameLayer();
    return true;
}

/*
CORONAS (2026-12-17). The soft glows the game puts on its lamps: the cgame
sends every corona entity in its PVS, within cg_coronafardist and passing its
trace (cg_draw.c), and GL1 adds each to the FINISHED picture, after the view
(tr_flares.c RB_RenderFlares): flare5.tga, GL_SRC_ALPHA GL_ONE, its colour the
corona's (overbright bits are 0 on the stock config), r_flareSize 40 x scale /
640 of the viewport plus 8 / depth across each way of its centre, fading in
over 0.2 s (r_flareFade 5) once the cgame calls it visible; one it calls
hidden is gone at once (RE_AddCoronaToScene drops it). The capture had them all
along (scene->coronas); nothing drew them.
A path-traced sprite was tried (dynamiclights.c cl_et_corona_sprites, off):
it adds light before exposure, so no one strength fits a dark hall and a
bright room. Drawn here instead, in the 2D layer over the tone-mapped
picture, as the game does, and whether its HUD is on or not (scr_draw2d 0 too:
a corona is part of the view, not of the HUD).
etl_coronas is a strength, 0..1 (0 none), 0.8 by default: GL1 adds the halo in
display values, our 2D layer adds it in light, which over a dark wall comes out
stronger than over a lit one. Measured on ten halos (supply v2/v4, warbell v3,
battery v4, goldrush v3; the glow's excess over its surroundings against
stock's, 2026-12-17): 1.31 times stock's at 1.0, 0.86 at 0.7, so 0.8 for the
mean; each lamp within about a fifth. The exact way is to add it where the
finished picture's display values can be read. Known limit: with DLSS frame generation the 2D
layer is laid again on the generated frames, so the halos stay where the last
real frame had them.
etl_coronas_numbers (2026-12-18, 0 by default) is that way: the halo added to the
display numbers of the 3D view under it (R_2D_ADD_NUMBERS, vkpt stretch_pic.frag),
flare5 x the corona's colour x the picture's alpha (0.224 all over) x the fade,
as GL1's numbers, at this strength (1 the game's; etl_coronas 0 still turns them
off). In light, the vertex colour and alpha raised to 2.4, the halo came out
up to 1.8 times the game's at its centre over black, and a seventh of it in the
glow round it over a lit wall: goldrush view 1's bank front with its three lamps
was 0.90 of stock's light. Worked out from pictures with and without coronas
(not yet from a build with this on): 0.97 the game's way, the whole view without
the tank's smoke 0.980 -> about 0.99-1.00; round 44 halos on ten maps the light
by each off stock's by 4-6% on average today, 2-3% the game's way. Where the
renderer has no view to read (HDR, the CRT, frame generation, D3D12) the same
numbers are added in light.
*/
#define ETL_CORONA_TRACK    256
static struct {
    int     id, added, fade_time;
    bool    used;
} etl_corona_track[ETL_CORONA_TRACK];
static int etl_corona_frame;

void CL_ETL_DrawCoronas(void)
{
    if (!CL_ETL_Active() || !etl_coronas || etl_coronas->value <= 0 || !R_DrawTriangle2D)
        return;
    // not over a level shot being taken, nor a view the renderer moved
    if (CL_LevelshotActive() || cl.render_view_moved)
        return;
    if (etl.world_other)    // (etl_world_match) its lamps are of another world
        return;
    const ete_scene_t *scene = etl.api->scene();
    const ete_view_t *view = scene ? etl_main_view(scene) : NULL;
    // the main view only: the limbo menu's small camera is drawn over the whole
    // screen here, and its coronas would land in ET's small box
    if (!view || !etl_full_view(view))
        return;
    if (cl.refdef.fov_x <= 0 || cl.refdef.fov_x >= 179 || cl.refdef.fov_y <= 0 || cl.refdef.fov_y >= 179)
        return;

    etl_flare_register();
    if (etl_flare_pic <= 0)
        return;

    /* Projected with the camera our picture was made with (cl.refdef: its
       field of view is recomputed for our aspect, the view drawn over the whole
       screen), not ET's own numbers - those put the halos off their lamps. */
    const float vw = (float)r_config.width, vh = (float)r_config.height;
    const float tx = tanf(DEG2RAD(cl.refdef.fov_x) * 0.5f), ty = tanf(DEG2RAD(cl.refdef.fov_y) * 0.5f);
    // GL1's near plane (r_znear 3, nearer with a wider view) and a linear
    // fog's end, where it cuts its far plane (tr_main.c)
    const float znear = cl.refdef.fov_x > 90 ? 3.0f / ((cl.refdef.fov_x - 90) * 0.09f + 1) : 3.0f;
    const float zfar = (view->fog.registered && view->fog.mode == 0x2601 && view->fog.end > 0) ? view->fog.end : 1e30f;
    // ET's time, as GL1 fades by (backEnd.refdef.time); it starts again on a new map
    const int now = view->time;
    const int frame = ++etl_corona_frame;
    // strength: a factor on the halo, 0..1, apart from the fade (CORONAS); with
    // etl_coronas_numbers the halo is added to the display numbers at its strength
    const float numbers = etl_coronas_numbers ? min(max(etl_coronas_numbers->value, 0.0f), 1.0f) : 0.0f;
    const float strength = numbers > 0.0f ? numbers : min(max(etl_coronas->value, 0.0f), 1.0f);
    const int blend = numbers > 0.0f ? R_2D_ADD_NUMBERS : R_2D_ADDITIVE;

    R_SetScale(1.0f);
    R_SetAlphaScale(1.0f);
    etl_mask.on = false;
    for (int i = 0; i < view->num_coronas; i++) {
        if (view->first_corona + i < 0 || view->first_corona + i >= scene->num_coronas)
            break;
        const ete_corona_t *c = &scene->coronas[view->first_corona + i];
        /* One the cgame calls hidden never reaches GL1's flares
           (RE_AddCoronaToScene returns at once, tr_scene.c), so it is gone the
           next frame, not faded out; its slot goes stale and it fades in again
           from nothing when it is next seen. */
        if (!c->visible)
            continue;
        vec3_t d;
        VectorSubtract(c->origin, view->origin, d);
        const float z = DotProduct(d, view->axis[0]);
        if (z <= znear || z >= zfar)
            continue;
        // off the view: GL1 neither draws nor keeps it, so it fades in anew
        const float nx = -DotProduct(d, view->axis[1]) / (z * tx);
        const float ny = DotProduct(d, view->axis[2]) / (z * ty);
        if (nx <= -1.0f || nx >= 1.0f || ny <= -1.0f || ny >= 1.0f)
            continue;

        // its fade in, kept by id as GL1 keeps its flares (RB_AddFlare, RB_TestFlare)
        int t = -1, free_slot = -1;
        for (int k = 0; k < ETL_CORONA_TRACK; k++) {
            if (etl_corona_track[k].used && etl_corona_track[k].id == c->id) {
                t = k;
                break;
            }
            if (free_slot < 0 && (!etl_corona_track[k].used || etl_corona_track[k].added < frame - 1))
                free_slot = k;
        }
        if (t < 0) {
            if (free_slot < 0)
                continue;
            t = free_slot;
            etl_corona_track[t].used = true;
            etl_corona_track[t].id = c->id;
            etl_corona_track[t].added = -1;
        }
        if (etl_corona_track[t].added != frame - 1 || etl_corona_track[t].fade_time > now)
            etl_corona_track[t].fade_time = now - 1;     // not seen last frame (or a new map's clock): from nothing
        etl_corona_track[t].added = frame;
        const float fade = min(max((now - etl_corona_track[t].fade_time) / 1000.0f * 5.0f, 0.0f), 1.0f);
        if (fade <= 0.0f)
            continue;

        const float px = (nx + 1.0f) * 0.5f * vw;
        const float py = (1.0f - ny) * 0.5f * vh;
        const float size = vw * (40.0f * c->scale / 640.0f + 8.0f / z);
        const float p[4][2] = { { px - size, py - size }, { px + size, py - size },
                                { px + size, py + size }, { px - size, py + size } };
        const float st[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
        const float col[4] = { c->color[0], c->color[1], c->color[2], fade * strength };
        etl_quad2d(p, st, etl_pack_color(col), etl_flare_pic, blend);
        etl.coronas_drawn++;
    }
    R_ClearColor();
}

// a new map: no corona is "seen last frame" any more
static void etl_coronas_reset(void)
{
    memset(etl_corona_track, 0, sizeof(etl_corona_track));
    etl_corona_frame += 2;
}

/* GL1 ORDER: each quad's place in GL1's drawing order (r_quad_t.order, 1 =
   drawn last, on top), when the renderer's pt_q3_effect_gl_order is on (default
   0): its shader's sort, then the shader's handle (GL1 hands them out in
   creation order). The renderer lays the effects over each other in that order instead of by distance
   (pt_q3_effect_gl_order, path_tracer_transparency.glsl); walls still hide
   what is behind them, as GL1's depth test does. Quads of one shader share
   a place (GL1 draws them in the order they came, all the same picture). */
static void etl_gl_order(void)
{
    static int keys[ETL_MAX_QUADS], uniq[ETL_MAX_QUADS];
    if (pt_q3_effect_gl_order_cvar->integer <= 0) {
        for (int i = 0; i < etl.num_quads; i++)
            etl_quads[i].order = 0;
        return;
    }
    int n = 0;
    for (int i = 0; i < etl.num_quads; i++) {
        const int fx = etl_quad_fx[i];
        keys[i] = (fx >= 0 && fx < etl.numfx) ? (etl.fx[fx].gl_sort << 20) | (etl.fx[fx].handle & 0xfffff) : 0;
        int k;
        for (k = 0; k < n && uniq[k] != keys[i]; k++)
            ;
        if (k == n)
            uniq[n++] = keys[i];
    }
    // ascending: the first drawn first
    for (int a = 1; a < n; a++)
        for (int b = a; b > 0 && uniq[b - 1] > uniq[b]; b--) {
            const int t = uniq[b]; uniq[b] = uniq[b - 1]; uniq[b - 1] = t;
        }
    for (int i = 0; i < etl.num_quads; i++) {
        int k = 0;
        while (k < n && uniq[k] != keys[i])
            k++;
        etl_quads[i].order = n - k;     // the last drawn 1
    }
    if (etl_fxlog->integer > 0 || (etl_show->integer > 2 && cls.realtime - etl.order_shown >= 1000)) {
        etl.order_shown = cls.realtime;
        for (int k = 0; k < n; k++)
            for (int i = 0; i < etl.num_quads; i++)
                if (keys[i] == uniq[k]) {
                    Com_Printf("ET: GL1 order %d (place %d): sort %d handle %d %s\n", k, n - k, keys[i] >> 20,
                               keys[i] & 0xfffff, etl.fx[etl_quad_fx[i]].name);
                    break;
                }
    }
}

/* VOLUMETRIC SMOKE, OFFLINE (2026-12-28, plan 11.3, review_day/fixes/smoke113; the renderer's
   pt_q3_smoke_light, 0 by default and held at 0 online like every pt_ cvar). ET's smoke - the smoke
   bomb's 512 puffs, the airstrike marker's and the artillery's, an explosion's and a rocket's trail,
   chimneys - is flat cards in one grey whatever the light: stock GL1 draws a blended shader with no
   light at all (smokepuff: rgbGen vertex, the cgame's colour, 0.35 for the smoke bomb). With the
   cvar on:
   - THE SMOKE TAKES THE LIGHT. Each puff of a blended smoke shader is lit as the game lights a model,
     from the light grid where it is (etl_grid_light: the sun's light where the bake had it, a room's
     lamps indoors, the dark of a night map): in the light of pt_q3_smoke_light_ref or more it has
     stock's own grey (its makers chose that for smoke in daylight), in less it is dimmer. That and the
     directed share of it go in the tint's spare low byte (255 = unlit, as every other quad); the
     renderer shades the cloud from them, lighter toward the light and darker on its far side
     (vkpt path_tracer_hit_shaders.h, pt_q3_smoke_contrast), and lays the light on the finished
     stack of cards, not card by card (path_tracer_transparency.glsl q3_smoke_relit).
   - IT BLOCKS LIGHT. The puffs - the black ones too (blacksmokeanim, GL_ZERO GL_ONE_MINUS_SRC_ALPHA),
     which take no light but hide it - spread trilinearly over a world-fixed grid of ETL_SMOKE_CELL
     cells (so a puff drifting over a cell's edge moves its weight smoothly); the MAX_Q3_SMOKE heaviest
     cells go to the renderer as soft spheres (density 1 - (d/R)^2, the same optical depth in all,
     pt_q3_smoke_density x the cards': -ln(1 - alpha x ETL_SMOKE_COVER)) through refdef_t.q3_smoke.
     The renderer dims the sun by them (vkpt global_ubo.h q3_smoke_transmittance): the traced sun,
     and the sun's share of a surface's lightmap (pt_q3_smoke_shadow) - a soft shadow under the cloud.
     The same spheres shade the puffs above.
   - A gun's flash or an explosion lights it (pt_q3_smoke_flash; the GL1 dlights, as pt_q3_gl1_smoke).
   The cards' alpha - how much they hide - is never touched: a lit cloud hides what stock's does, and
   online all of this is off (the stock look, the user's "smoke as stock"). */
#define ETL_SMOKE_CELL      160.f   // the shadow grid's cell, world units
#define ETL_SMOKE_SLOTS     1024    // its hash (a power of two)
#define ETL_SMOKE_CARDS     2048    // the most puffs looked at a frame
#define ETL_SMOKE_COVER     0.5f    // how much of its square a puff's picture covers, on average
#define ETL_SMOKE_RADIUS    0.35f   // ... and the radius of its round body, of the square's side

typedef struct {
    int     key[3];
    bool    used;
    float   mass, pos[3], spread;   // optical mass; mass x place, mass x (place^2 + puff radius^2), places from the cell's middle
} etl_smoke_cell_t;

static cvar_t *etl_smoke_ref_cv, *etl_smoke_density_cv;

static inline float etl_clampf(float v, float lo, float hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

/* a puff given as a polygon with the whole picture on it (the smoke bomb's: cg_effects.c CG_AddSmokeSprites)
   as the plain square it is: its corners in r_quad_t's order, no texture coordinates of its own - whose
   place in the sprite's data the renderer then has for the puff's middle and size (vkpt transparency.c) */
static void etl_smoke_square(r_quad_t *q)
{
    static const float corner_st[4][2] = { { 0, 1 }, { 0, 0 }, { 1, 0 }, { 1, 1 } };
    vec3_t c[4];
    int found = 0;

    if (!(q->flags & R_QUAD_ST))
        return;
    for (int k = 0; k < 4; k++)
        for (int n = 0; n < 4; n++)
            if (fabsf(q->st[n][0] - corner_st[k][0]) < 0.01f && fabsf(q->st[n][1] - corner_st[k][1]) < 0.01f) {
                VectorCopy(q->corner[n], c[k]);
                found++;
                break;
            }
    if (found < 4)
        return;
    memcpy(q->corner, c, sizeof(c));
    q->flags &= ~(R_QUAD_ST | R_QUAD_CLAMP);
}

static void etl_smoke_light(void)
{
    refdef_t *fd = &cl.refdef;
    static etl_smoke_cell_t cells[ETL_SMOKE_SLOTS];
    static struct { int quad; vec3_t c; float m; } cards[ETL_SMOKE_CARDS];
    static unsigned shown;

    fd->num_q3_smoke = 0;
    if (!etl_smoke_ref_cv)
        etl_smoke_ref_cv = Cvar_FindVar("pt_q3_smoke_light_ref");
    if (!etl_smoke_density_cv)
        etl_smoke_density_cv = Cvar_FindVar("pt_q3_smoke_density");
    if (etl_smoke_cv->value <= 0.f || Cmd_FairLocked() || !etl.num_quads)
        return;
    const uint64_t t0 = Sys_Microseconds();
    const float density = etl_smoke_density_cv ? max(etl_smoke_density_cv->value, 0.f) : 1.f;
    const float ref = etl_smoke_ref_cv && etl_smoke_ref_cv->value > 0.01f ? etl_smoke_ref_cv->value : 0.6f;

    // the puffs, spread over the grid's cells
    memset(cells, 0, sizeof(cells));
    int num_cards = 0, num_cells = 0;
    for (int i = 0; i < etl.num_quads && num_cards < ETL_SMOKE_CARDS; i++) {
        const int fx = etl_quad_fx[i];
        const r_quad_t *q = &etl_quads[i];
        if (fx < 0 || fx >= etl.numfx || !etl.fx[fx].smoke || (q->flags & R_QUAD_STAGE))
            continue;
        const bool lit = q->blend == DECAL_BLEND && (q->flags & R_QUAD_COLOR);
        if (!lit && !(q->blend == DECAL_DARKEN && etl.fx[fx].black))
            continue;
        vec3_t c = { 0, 0, 0 }, e1, e2;
        for (int k = 0; k < 4; k++)
            VectorAdd(c, q->corner[k], c);
        VectorScale(c, 0.25f, c);
        VectorSubtract(q->corner[1], q->corner[0], e1);
        VectorSubtract(q->corner[2], q->corner[1], e2);
        const float r = ETL_SMOKE_RADIUS * 0.5f * (VectorLength(e1) + VectorLength(e2));
        const float a = etl_clampf(q->alpha * ETL_SMOKE_COVER * density, 0.f, 0.95f);
        if (r < 1.f || a <= 0.002f)
            continue;
        // its optical depth through the middle, as a ball of it: the volume's sum of it
        const float m = -logf(1.f - a) * (2.f / 3.f) * (float)M_PI * r * r;
        cards[num_cards].quad = lit ? i : -1;
        VectorCopy(c, cards[num_cards].c);
        cards[num_cards].m = m;
        num_cards++;
        float g[3], f[3];
        int g0[3];
        for (int k = 0; k < 3; k++) {
            g[k] = c[k] / ETL_SMOKE_CELL - 0.5f;
            g0[k] = (int)floorf(g[k]);
            f[k] = g[k] - g0[k];
        }
        for (int n = 0; n < 8; n++) {
            int key[3];
            float w = 1.f;
            for (int k = 0; k < 3; k++) {
                key[k] = g0[k] + ((n >> k) & 1);
                w *= ((n >> k) & 1) ? f[k] : 1.f - f[k];
            }
            if (w <= 1e-4f)
                continue;
            unsigned h = ((unsigned)key[0] * 73856093u ^ (unsigned)key[1] * 19349663u ^ (unsigned)key[2] * 83492791u) & (ETL_SMOKE_SLOTS - 1);
            int tries = 0;
            while (cells[h].used && (cells[h].key[0] != key[0] || cells[h].key[1] != key[1] || cells[h].key[2] != key[2]) && tries < ETL_SMOKE_SLOTS) {
                h = (h + 1) & (ETL_SMOKE_SLOTS - 1);
                tries++;
            }
            if (tries >= ETL_SMOKE_SLOTS)
                continue;
            etl_smoke_cell_t *cell = &cells[h];
            if (!cell->used) {
                cell->used = true;
                VectorCopy(key, cell->key);
                num_cells++;
            }
            // (places from the cell's middle: world coordinates squared lose the spread in a float)
            vec3_t rel;
            for (int k = 0; k < 3; k++)
                rel[k] = c[k] - (key[k] + 0.5f) * ETL_SMOKE_CELL;
            const float wm = w * m;
            cell->mass += wm;
            VectorMA(cell->pos, wm, rel, cell->pos);
            cell->spread += wm * (DotProduct(rel, rel) + r * r);
        }
    }
    if (!num_cards)
        return;

    // the heaviest cells, as soft balls of the same mass
    float total = 0.f;
    vec3_t mid = { 0, 0, 0 };
    for (int k = 0; k < MAX_Q3_SMOKE; k++) {
        int best = -1;
        for (int h = 0; h < ETL_SMOKE_SLOTS; h++)
            if (cells[h].used && cells[h].mass > 0.f && (best < 0 || cells[h].mass > cells[best].mass))
                best = h;
        if (best < 0)
            break;
        etl_smoke_cell_t *cell = &cells[best];
        vec3_t rel, at;
        VectorScale(cell->pos, 1.f / cell->mass, rel);
        for (int i = 0; i < 3; i++)
            at[i] = rel[i] + (cell->key[i] + 0.5f) * ETL_SMOKE_CELL;
        // as wide as its puffs are spread round it (their places' and their own size's), at least most of a cell
        const float var = max(cell->spread / cell->mass - DotProduct(rel, rel), 0.f);
        const float R = etl_clampf(sqrtf(var), 0.75f * ETL_SMOKE_CELL, 2.5f * ETL_SMOKE_CELL);
        float *s = fd->q3_smoke[fd->num_q3_smoke];
        VectorCopy(at, s);
        s[3] = R;
        // the volume's sum of 1 - (d/R)^2 is 8 pi R^3 / 15
        fd->q3_smoke_sigma[fd->num_q3_smoke] = cell->mass / ((8.f / 15.f) * (float)M_PI * R * R * R);
        fd->num_q3_smoke++;
        total += cell->mass;
        VectorMA(mid, cell->mass, at, mid);
        cell->mass = 0.f;   // taken
    }
    // the box round them all, for the renderer's first test
    VectorScale(mid, 1.f / max(total, 1e-6f), mid);
    float reach = 0.f;
    for (int k = 0; k < fd->num_q3_smoke; k++)
        reach = max(reach, Distance(mid, fd->q3_smoke[k]) + fd->q3_smoke[k][3]);
    VectorCopy(mid, fd->q3_smoke_bound);
    fd->q3_smoke_bound[3] = reach;

    /* each lit puff's light: the grid's where it is, its directed part over a ball's lit half - in the
       tint's low byte as the root of its share of pt_q3_smoke_light_ref, at most 1 (5 bits:
       2^((n - 30) / 24), 0.42 to 1 in steps of 3%), and the directed share of it (3 bits: n / 7), by
       which the renderer shades the cloud point by point (path_tracer_hit_shaders.h). The way that
       light comes is the frame's one (q3_smoke_way): the puffs' grid ways weighted by their directed
       light - the sun's out of doors */
    float sum_f = 0.f, sum_k = 0.f, min_f = 1e9f, max_f = 0.f;
    int num_lit = 0;
    vec3_t way_sum = { 0, 0, 0 };
    for (int n = 0; n < num_cards; n++) {
        if (cards[n].quad < 0)
            continue;
        r_quad_t *q = &etl_quads[cards[n].quad];
        vec3_t amb, dir, way;
        etl_smoke_square(q);
        if (!etl_grid_light(cards[n].c, amb, dir, way)) {
            VectorSet(amb, 255.f, 255.f, 255.f);
            VectorClear(dir);
        }
        // as the game lights a model (r_ambientScale 0.5), the directed light over a ball's lit half
        const float amb_part = max(amb[0], max(amb[1], amb[2])) * 0.5f / 255.f;
        const float dir_part = 0.6f * max(dir[0], max(dir[1], dir[2])) / 255.f;
        const float light = amb_part + dir_part;
        const float f = etl_clampf(sqrtf(light / ref), 0.42f, 1.f);
        const float k = light > 1e-4f ? dir_part / light : 0.f;
        const int hi = max(0, min((int)floorf(30.f + 24.f * log2f(f) + 0.5f), 30));
        const int lo = max(0, min((int)floorf(k * 7.f + 0.5f), 7));
        q->rgba = (q->rgba & ~0xffu) | (uint32_t)max((hi << 3) | lo, 1);
        VectorMA(way_sum, dir_part, way, way_sum);
        sum_f += f;
        sum_k += k;
        min_f = min(min_f, f);
        max_f = max(max_f, f);
        num_lit++;
    }
    if (VectorNormalize(way_sum) <= 0.f)
        VectorSet(way_sum, 0.f, 0.f, 1.f);
    VectorCopy(way_sum, fd->q3_smoke_way);
    if (etl_show->integer > 1 && cls.realtime - shown >= 1000) {
        shown = cls.realtime;
        Com_Printf("ET: smoke light: %d puffs (%d lit: x%.2f mean, %.2f..%.2f, directed %.2f, way %.2f %.2f %.2f), %d cells, %d balls, "
                   "%.0f units round %.0f %.0f %.0f, %.2f ms\n",
                   num_cards, num_lit, num_lit ? sum_f / num_lit : 0.f, num_lit ? min_f : 0.f, max_f, num_lit ? sum_k / num_lit : 0.f,
                   way_sum[0], way_sum[1], way_sum[2], num_cells, fd->num_q3_smoke, reach, mid[0], mid[1], mid[2],
                   (Sys_Microseconds() - t0) / 1000.0);
    }
}

void CL_ETL_FixRefdef(void)
{
    if (!CL_ETL_Active() || !etl.have_view)
        return;
    cl.refdef.areabits = NULL;
    cl.refdef.rdflags = (cl.refdef.rdflags & ~RDF_UNDERWATER) |
                        ((etl.view_rdflags & ETE_RDF_UNDERWATER) ? RDF_UNDERWATER : 0);
    Vector4Clear(cl.refdef.blend);
    if (etl_entities->integer && etl.num_quads) {
        etl_gl_order();
        cl.refdef.num_quads = etl.num_quads;
        cl.refdef.quads = etl_quads;
        etl_smoke_light();
    }
}

/*
===============================================================================

SHADER CLOCK (etl_shader_clock, 2026-12-18; 0 by default)

A Quake III shader's waves and scrolls (rgbGen / alphaGen wave, tcMod scroll,
turb, rotate, stretch, animMap), its deformVertexes, the sky's clouds and a
portal camera's swing run on the renderer's clock. GL1 takes that from the
view the client game draws (cg_view.c refdef.time = cg.time; tr_scene.c
floatTime): ET's own game clock. Ours ran them on our client's
(refdef_t.time = cl.time, view.c), which starts with our map's load and is
not ET's, so at the same moment of ET's game - the test pictures are taken
at stock's (shottimes.sh) - battery's sea foam (rgbGen wave sin 0.2 0.1 0 0.2
and sin 0.15 0.1 0.1 0.15: 0.1 to 0.3 every 5 s) and pirates' (sin 0 0.3 0
0.09) stood at another phase than stock's: battery view 2 came out 1.087
times stock's light, 42% of its patches apart.

1: refdef_t.shader_time is the time of ET's main view this frame
(ete_view_t.time, the clock GL1 draws that scene at); 0: ours. Only what
animates a Quake III shader reads it (vkpt: vkpt_q3_upload and its motion
vectors, the program glows as lights, q3deform.c, vkpt_q3_sky_upload,
vkpt_q3_quad_upload, cameras.c's portals; here q3lamps.c, whose lamps move
with q3deform.c's). The rest keeps refdef_t.time: our own water, glass and
Quake 1/2 effects, the sun, the frame time the eye's adaptation, bloom and
the fog's history step by. ET's clock carries on from map to map
(sv_serverTimeReset 0) and jumps when its game starts one again; a jump of a
second or more is no motion to the stages' motion vectors (vertex_buffer.c),
as our own clock's are (main.c time_prev). Before ET's first view of a map
the clock is ours; a frame with no view of its keeps the last. Kept under a
day, as vkpt_q3_upload keeps its own: a float of a long-running server's
milliseconds would lose them.

Not followed, as before: a remap's time offset (remapShader's third word,
taken off the clock for that shader by GL1); an entity's shaderTime GL1
leaves out too (tr_backend.c).

===============================================================================
*/

float CL_ETL_ShaderTime(float ours)
{
    if (!etl_shader_clock || !etl_shader_clock->integer || !CL_ETL_Active())
        return ours;

    const ete_scene_t *scene = etl.api->scene();
    const ete_view_t *view = scene ? etl_main_view(scene) : NULL;
    if (view) {
        etl.view_time = view->time;
        etl.have_clock = true;
    }
    if (!etl.have_clock)
        return ours;

    int ms = etl.view_time % 86400000;
    if (ms < 0)
        ms += 86400000;
    return ms * 0.001f;
}

void CL_ETL_Init(void)
{
    etl_game = Cvar_Get("etl_game", "0", 0);
    etl_engine_dir = Cvar_Get("etl_engine_dir", "etlengine", CVAR_NOSET);
    etl_fs_game = Cvar_Get("etl_fs_game", "legacy_eg", 0);
    etl_bots = Cvar_Get("etl_bots", "6", 0);
    etl_devmap = Cvar_Get("etl_devmap", "1", 0);
    // (registered here so a map cfg can mapcvar it: view.c etl_eye_water_world, night43)
    Cvar_Get("etl_eye_water_world", "0", 0);
    etl_fair_play = Cvar_Get("etl_fair_play", "1", 0);
    etl_fair_lock = Cvar_Get("etl_fair_lock", "0", 0);
    Cmd_SetFairLockQuery(etl_fair_lock_wanted);
    etl_connect = Cvar_Get("etl_connect", "", 0);
    etl_reconnect_watch = Cvar_Get("etl_reconnect_watch", "1", 0);
    etl_reconnect_after = Cvar_Get("etl_reconnect_after", "20", 0);
    etl_reconnect_poll = Cvar_Get("etl_reconnect_poll", "5", 0);
    etl_reconnect_test = Cvar_Get("etl_reconnect_test", "", 0);
    etl_password = Cvar_Get("etl_password", "", CVAR_PRIVATE);
    etl_favorites = Cvar_Get("etl_favorites", "", 0);
    etl_password_file = Cvar_Get("etl_password_file", "", CVAR_PRIVATE);
    etl_net_port = Cvar_Get("etl_net_port", "0", 0);
    etl_local_server = Cvar_Get("etl_local_server", "0", 0);
    etl_script_after_game = Cvar_Get("etl_script_after_game", "0", 0);
    etl_script = Cvar_Get("etl_script", "", 0);
    etl_show = Cvar_Get("etl_show", "0", 0);
    etl_fxlog = Cvar_Get("etl_fxlog", "0", 0);
    pt_q3_effect_gl_order_cvar = Cvar_Get("pt_q3_effect_gl_order", "0", 0);
    etl_fxlog_all = Cvar_Get("etl_fxlog_all", "0", 0);
    etl_entities = Cvar_Get("etl_entities", "1", 0);
    etl_shader_clock = Cvar_Get("etl_shader_clock", "0", 0);
    etl_close_limbo = Cvar_Get("etl_close_limbo", "1", 0);
    etl_input = Cvar_Get("etl_input", "1", 0);
    etl_effects = Cvar_Get("etl_effects", "1", 0);
    etl_fx_preload = Cvar_Get("etl_fx_preload", "1", 0);
    etl_fx_soft_add = Cvar_Get("etl_fx_soft_add", "0", 0);
    etl_fx_add_numbers = Cvar_Get("etl_fx_add_numbers", "0", 0);
    etl_fx_add_gl1 = Cvar_Get("etl_fx_add_gl1", "0", 0);
    etl_fx_soft_order = Cvar_Get("etl_fx_soft_order", "0", 0);
    etl_fx_nofog = Cvar_Get("etl_fx_nofog", "0", 0);
    etl_fx_stages = Cvar_Get("etl_fx_stages", "0", 0);
    etl_fx_mip = Cvar_Get("etl_fx_mip", "0", 0);
    etl_2d_preload = Cvar_Get("etl_2d_preload", "0", 0);
    etl_model_preload = Cvar_Get("etl_model_preload", "0", 0);
    etl_follow_wait = Cvar_Get("etl_follow_wait", "0", 0);
    etl_load_hold = Cvar_Get("etl_load_hold", "0", 0);
    etl_world_match = Cvar_Get("etl_world_match", "0", 0);
    etl.hold_old_world = -1;
    etl_model_bodies = Cvar_Get("etl_model_bodies", "0", 0);
    etl_dlights = Cvar_Get("etl_dlights", "1.5", 0);
    etl_dlights_directed = Cvar_Get("etl_dlights_directed", "0", 0);
    etl_dlights_hold = Cvar_Get("etl_dlights_hold", "0", 0);
    etl_dlights_carried = Cvar_Get("etl_dlights_carried", "0", 0);
    etl_dlights_unbury = Cvar_Get("etl_dlights_unbury", "0", 0);
    etl_dlights_linear = Cvar_Get("etl_dlights_linear", "0", 0);
    etl_dlights_own_dist = Cvar_Get("etl_dlights_own_dist", "0", 0);
    etl_dlights_gl1 = Cvar_Get("etl_dlights_gl1", "0", 0);
    etl_dlights_gl1_smooth = Cvar_Get("etl_dlights_gl1_smooth", "0", 0);
    etl_dlights_hybrid = Cvar_Get("etl_dlights_hybrid", "0", 0);
    etl_dlights_gl1_own = Cvar_Get("etl_dlights_gl1_own", "0", 0);
    etl_dlights_log = Cvar_Get("etl_dlights_log", "0", 0);
    etl_decals_project = Cvar_Get("etl_decals_project", "0", 0);
    etl_decals_scene = Cvar_Get("etl_decals_scene", "0", 0);
    etl_decals_ink = Cvar_Get("etl_decals_ink", "0", 0);
    etl_decals_ink_power = Cvar_Get("etl_decals_ink_power", "0", 0);
    etl_decals_movers = Cvar_Get("etl_decals_movers", "0", 0);
    etl_decals_clip = Cvar_Get("etl_decals_clip", "0", 0);
    etl_decals_clip_raw = Cvar_Get("etl_decals_clip_raw", "0", 0);
    etl_decals_burn_power = Cvar_Get("etl_decals_burn_power", "0", 0);
    etl_splash = Cvar_Get("etl_splash", "0", 0);
    Cvar_Get("etl_mdc_signed", "0", 0);     // (refresh/model_mdc.c, read at a model's load) - here so maps/et.cfg's mapcvar finds it
    etl_draw2d = Cvar_Get("etl_draw2d", "1", 0);
    etl_hud_models = Cvar_Get("etl_hud_models", "0", 0);
    etl_hud_models_blend = Cvar_Get("etl_hud_models_blend", "0", 0);
    etl_hud_models_exact = Cvar_Get("etl_hud_models_exact", "0", 0);
    etl_hud_models_rank = Cvar_Get("etl_hud_models_rank", "0", 0);
    etl_hud_models_filter = Cvar_Get("etl_hud_models_filter", "0", 0);
    etl_show_2d = Cvar_Get("etl_show_2d", "0", 0);
    etl_2d_depth_equal = Cvar_Get("etl_2d_depth_equal", "0", 0);
    etl_2d_stages = Cvar_Get("etl_2d_stages", "0", 0);
    etl_limbo_view = Cvar_Get("etl_limbo_view", "0", 0);
    etl_restart_keep = Cvar_Get("etl_restart_keep", "1", 0);
    etl_coronas = Cvar_Get("etl_coronas", "0.8", 0);
    etl_coronas_numbers = Cvar_Get("etl_coronas_numbers", "0", 0);
    etl_rails = Cvar_Get("etl_rails", "1", 0);
    etl_model_axes = Cvar_Get("etl_model_axes", "0", 0);
    etl_model_custom_cutout = Cvar_Get("etl_model_custom_cutout", "1", 0);
    etl_show_parts = Cvar_Get("etl_show_parts", "0", 0);
    etl_sound = Cvar_Get("etl_sound", "1", 0);
    etl_rain_width = Cvar_Get("etl_rain_width", "2", 0);
    etl_rain = Cvar_Get("etl_rain", "1", CVAR_ARCHIVE);
    etl_rain->changed = etl_rain_push;
    // the renderer's (global_ubo.h, the same default; it registered it before this), made archived here:
    // ET's menu has it, and a value typed in the console is kept as one clicked there is
    etl_smoke_cv = Cvar_Get("pt_q3_smoke_light", "0", CVAR_ARCHIVE);
    etl_rain_skip = Cvar_Get("etl_rain_skip", ETL_RAIN_SKIP_DEFAULT, 0);
    etl_rain_skip->changed = etl_rain_push;
    etl_rain_atmosphere = Cvar_Get("etl_rain_atmosphere", ETE_RAIN_ATMOSPHERE, 0);
    etl_rain_atmosphere->changed = etl_rain_push;
    etl_rain_alpha = Cvar_Get("etl_rain_alpha", "1.5", 0);
    Cmd_AddCommand("etl", CL_ETL_f);
    Cmd_AddCommand("etl_key", CL_ETL_Key_f);
    Cmd_AddCommand("etl_mouse", CL_ETL_Mouse_f);
}
