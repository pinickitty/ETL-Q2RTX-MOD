/*
The interface between a host - Q2RTX, or the headless test host etlhost.exe -
and the ET: Legacy engine DLL (etlengine.dll: ET: Legacy 2.86.2's client and
server engine, as legacy_eg tag v2.86.2_eG_v1.0.7.1 has it, behind our own
platform layer, src/etl/sys/etl_sys.c).

Written fresh for Q2RTX. Plain C so either side can include it. Nothing here
comes from ET: Legacy: the engine and everything derived from it stays in the
ET DLLs (licence rule, the same as Doom 3's, user decision 2026-12-11; ET:
Legacy is GPLv3, Q2RTX GPLv2 - the boundary is this plain-C API between
separate binaries).

The engine runs on the host's thread: init, frame, command and shutdown are
called from one thread only.

VERSIONING: strict. ETE_GetAPI returns NULL unless import->api_version is
ETE_API_VERSION exactly. The structs are only ever appended to: a new version
adds fields at the end and says "version n:" beside them; nothing is removed,
reordered or retyped.
*/

#ifndef ETLENGINE_H
#define ETLENGINE_H

#ifdef __cplusplus
extern "C" {
#endif

// version 1 (3a): start, run, stop. version 2 (4a, 2026-12-11): the scene.
// version 3 (4b, 2026-12-11): keys and the mouse.
// version 4 (4b, 2026-12-11): projected decals (ete_scene_t.decals).
// version 5 (4b, 2026-12-11): the stock renderer's own counts (ete_scene_t.ref)
// version 6: the 2D calls. version 7 (2026-12-26): the weather (ete_scene_t.weather)
// version 8 (2026-12-27): the rain's switch as ET has it (ete_scene_t.rain_choice)
// version 9 (2026-12-29): the lit smoke's (ete_scene_t.smoke_choice)
// version 10 (2026-12-30): whether its menu or console is up (ete_scene_t.menu_up)
#define ETE_API_VERSION     10

// ete_scene_t.weather (version 7)
#define ETE_WEATHER_NONE    0
#define ETE_WEATHER_RAIN    1
#define ETE_WEATHER_SNOW    2

// THE RAIN'S "atmosphere" value (2026-12-20): what the engine adds to a map
// with no weather of its own (src/etl/sys/etl_capture.c RAIN), unless the
// host's etl_rain_atmosphere gives another (src/client/etl.c). Read by the
// client game's CG_EffectParse into 128 letters: ETE_RAIN_ATMOSPHERE_MAX.
#define ETE_RAIN_ATMOSPHERE     "T=RAIN,B=5 10,C=0.5,G=0.5 2,BV=50 50,GV=200 200,W=2 3,H=512,D=2000"
#define ETE_RAIN_ATMOSPHERE_MAX 127

typedef struct ete_import_s {
    int         api_version;        // ETE_API_VERSION
    // the folder holding etmain/ (and legacy/, legacy_eg/): fs_basepath
    const char  *base_path;
    // configs, logs, downloads; made if missing: fs_homepath. Never the
    // user's own ET: Legacy folders (Documents\ETLegacy)
    const char  *home_path;
    // console text, host thread
    void        (*print)(const char *text);
} ete_import_t;

// what frame() returns
#define ETE_RUNNING     0
#define ETE_QUIT        1           // the engine quit (the "quit" command)
#define ETE_FATAL       (-1)        // a fatal error: error() says it; the engine is dead

struct ete_scene_s;                 // version 2, below
struct ete_input_s;                 // version 3, below

typedef struct ete_export_s {
    int         api_version;        // ETE_API_VERSION

    // ET: Legacy's command line, e.g. "+set" "fs_game" "legacy" "+devmap" "oasis".
    // ETE_RUNNING, or ETE_QUIT / ETE_FATAL if the engine stopped while starting
    int         (*init)(int argc, const char **argv);
    // one engine frame (Com_Frame: input, server, client, sound, screen)
    int         (*frame)(void);
    // console text, appended to the command buffer
    void        (*command)(const char *text);
    // the fatal error's text, or ""
    const char  *(*error)(void);
    // writes the config and shuts the engine down; it cannot be started again
    void        (*shutdown)(void);

    // version 2:
    // the last frame's scene (ete_scene_t below), or NULL before the first
    // one. It and everything it points to stay as they are until the next
    // frame() or shutdown(); scene->serial says whether frame() made a new one
    const struct ete_scene_s *(*scene)(void);
    // registered assets: how many of a kind (ETE_ASSET_*) there are, and one's
    // name by handle (1 .. count-1; 0 is the renderer's default), or NULL.
    // Names stay valid until the next frame()
    int         (*asset_count)(int kind);
    const char  *(*asset_name)(int kind, int handle);
    // a model handle's kind: ETE_MODEL_*
    int         (*model_type)(int handle);

    // version 3:
    // a key, a character or a mouse move, as the engine's own input layer
    // would have queued it (ete_input_t below); used at the next frame()
    void        (*input)(const struct ete_input_s *in);

    // version 6:
    // a picture ET's renderer made in memory, not from a file - its fonts'
    // glyph pages, "fonts/<font>_<n>_<size>_scalable.tga", that 2D calls
    // draw text with: 1 and its size and RGBA pixels (kept until shutdown),
    // or 0 if no picture of that name was made
    int         (*image_pixels)(const char *name, int *width, int *height, const unsigned char **rgba);
} ete_export_t;

/* ---- version 3: input ----

Keys are ETE_K_* or, for the keys that type them, the lower-case ASCII
character (32..126). The engine binds them as ET does (its own config). */

#define ETE_INPUT_KEY       0       // key, down
#define ETE_INPUT_CHAR      1       // key = a typed character (for its menus and console)
#define ETE_INPUT_MOUSE     2       // dx, dy: raw counts

#define ETE_K_TAB           9
#define ETE_K_ENTER         13
#define ETE_K_ESCAPE        27
#define ETE_K_SPACE         32
#define ETE_K_BACKSPACE     127
#define ETE_K_FIRST_SPECIAL 256
enum {
    ETE_K_UPARROW = ETE_K_FIRST_SPECIAL, ETE_K_DOWNARROW, ETE_K_LEFTARROW, ETE_K_RIGHTARROW,
    ETE_K_ALT, ETE_K_CTRL, ETE_K_SHIFT, ETE_K_RALT, ETE_K_RCTRL, ETE_K_RSHIFT,
    ETE_K_INS, ETE_K_DEL, ETE_K_PGDN, ETE_K_PGUP, ETE_K_HOME, ETE_K_END,
    ETE_K_F1, ETE_K_F2, ETE_K_F3, ETE_K_F4, ETE_K_F5, ETE_K_F6, ETE_K_F7, ETE_K_F8, ETE_K_F9, ETE_K_F10,
    ETE_K_F11, ETE_K_F12,
    ETE_K_KP_HOME, ETE_K_KP_UPARROW, ETE_K_KP_PGUP, ETE_K_KP_LEFTARROW, ETE_K_KP_5, ETE_K_KP_RIGHTARROW,
    ETE_K_KP_END, ETE_K_KP_DOWNARROW, ETE_K_KP_PGDN, ETE_K_KP_ENTER, ETE_K_KP_INS, ETE_K_KP_DEL,
    ETE_K_KP_SLASH, ETE_K_KP_MINUS, ETE_K_KP_PLUS, ETE_K_KP_STAR,
    ETE_K_CAPSLOCK, ETE_K_PAUSE,
    ETE_K_MOUSE1, ETE_K_MOUSE2, ETE_K_MOUSE3, ETE_K_MOUSE4, ETE_K_MOUSE5,
    ETE_K_MWHEELDOWN, ETE_K_MWHEELUP,
    ETE_K_LAST
};

typedef struct ete_input_s {
    int         kind;               // ETE_INPUT_*
    int         key;
    int         down;               // ETE_INPUT_KEY: 1 pressed, 0 released
    int         dx, dy;             // ETE_INPUT_MOUSE
} ete_input_t;

/* ---- version 2: the scene ----

One scene per engine frame that drew: everything the client game handed the
renderer between the frame's start and end, as plain data. ET's client game
draws one or more views a frame - the main view, a sky portal view before it,
3D models on the HUD and in menus (no world) - and every entity, poly, light
and corona belongs to the view drawn after it was added (first_* / num_* in
the view). Positions are ET world units, axis rows are forward, left, up. */

// asset kinds (asset_count, asset_name)
#define ETE_ASSET_MODEL     0
#define ETE_ASSET_SHADER    1
#define ETE_ASSET_SKIN      2

// model kinds (model_type, ete_entity_t.model_type)
#define ETE_MODEL_BAD       0       // no model, or a handle the renderer does not know
#define ETE_MODEL_BRUSH     1       // the world's "*n" inline models: doors, script movers, the tank
#define ETE_MODEL_MD3       2
#define ETE_MODEL_MDS       3
#define ETE_MODEL_MDC       4       // compressed MD3
#define ETE_MODEL_MDM       5       // skeletal mesh: players; bones in ete_scene_t.bones
#define ETE_MODEL_MDX       6       // skeletal animation (frame_model etc.)

// entity kinds (ete_entity_t.type)
#define ETE_ENT_MODEL       0
#define ETE_ENT_POLY        1
#define ETE_ENT_SPRITE      2       // radius, rotation, custom_shader
#define ETE_ENT_SPLASH      3
#define ETE_ENT_BEAM        4       // origin to old_origin
#define ETE_ENT_RAIL_CORE   5
#define ETE_ENT_RAIL_CORE_TAPER 6
#define ETE_ENT_RAIL_RINGS  7
#define ETE_ENT_LIGHTNING   8
#define ETE_ENT_PORTAL      9       // a portal or mirror surface's camera: origin, old_origin, axis

// render flags the host needs (ete_entity_t.renderfx carries all of ET's)
#define ETE_RF_MINLIGHT     0x0001
#define ETE_RF_THIRD_PERSON 0x0002  // not drawn in the player's own view (their body)
#define ETE_RF_FIRST_PERSON 0x0004  // drawn in the player's own view only (view weapon)
#define ETE_RF_DEPTHHACK    0x0008  // the view weapon: drawn over the world
#define ETE_RF_NOSHADOW     0x0010
#define ETE_RF_LIGHTING_ORIGIN 0x0020

// view flags (ete_view_t.rdflags)
#define ETE_RDF_NOWORLDMODEL 0x0001 // a HUD or menu model view: no world
#define ETE_RDF_SKYBOXPORTAL 0x0008 // the sky portal's view
#define ETE_RDF_UNDERWATER  0x0010
#define ETE_RDF_SNOOPERVIEW 0x0040  // night vision

typedef struct ete_fog_s {
    int         mode;               // 0 none, else GL_LINEAR / GL_EXP as ET sets it
    int         start_time, finish_time;    // ms, a fog fading in
    float       color[4];
    float       start, end;
    int         end_is_far_plane;
    float       density;
    int         registered;         // this fog is set
    int         draw_sky;
    int         clear_screen;
} ete_fog_t;

typedef struct ete_view_s {
    int         x, y, width, height;    // on the 640x480-scaled screen the client set up
    float       fov_x, fov_y;           // degrees
    float       origin[3];
    float       axis[3][3];
    int         time;                   // ms, for shader animation
    int         rdflags;                // ETE_RDF_*
    unsigned char area_mask[32];        // a 1 bit hides that BSP area
    ete_fog_t   fog;
    int         first_entity, num_entities;
    int         first_poly, num_polys;
    int         first_light, num_lights;
    int         first_corona, num_coronas;
} ete_view_t;

typedef struct ete_entity_s {
    int         type;                   // ETE_ENT_*
    int         renderfx;               // ETE_RF_* and ET's other RF_ bits
    int         model;                  // model handle, 0 none
    int         model_type;             // ETE_MODEL_*
    const char  *model_name;            // "" for none; "*n" for the world's inline models

    float       origin[3];
    float       axis[3][3];
    int         scaled;                 // the axis rows are not unit length (a scale)
    float       old_origin[3];          // a beam's end
    float       lighting_origin[3];     // with ETE_RF_LIGHTING_ORIGIN
    float       shadow_plane;

    int         frame, old_frame;       // MD3/MDC frames; an MDM's leg animation frames
    float       backlerp;               // 0 = frame, 1 = old_frame

    // skeletal (MDM): the animations (MDX handles) and frames of legs and torso
    int         frame_model, old_frame_model;
    int         torso_frame, old_torso_frame;
    int         torso_frame_model, old_torso_frame_model;
    float       torso_backlerp;
    float       torso_axis[3][3];
    // the skeleton the renderer built from those: ete_scene_t.bones, in the
    // model's own space (before origin and axis), one per MDX bone
    int         first_bone, num_bones;

    int         skin_num;               // a model's built-in skin
    int         custom_skin;            // skin handle, 0 none
    const char  *skin_name;
    int         custom_shader;          // shader handle over the whole model, 0 none
    const char  *shader_name;
    unsigned char shader_rgba[4];
    float       shader_texcoord[2];
    float       shader_time;            // seconds, taken off the view's time

    float       radius, rotation;       // sprites
    float       fire_rise_dir[3];
    int         fade_start_time, fade_end_time;
    float       hilight_intensity;
    int         reflags;                // ET's REFLAG_ bits
    int         entity_num;             // as the client game set it (ET's leaves it 0)

    // the part another model holds by a tag (head, weapon, helmet, flag on its
    // pole): matched from the client game's tag queries; parent is an index
    // into ete_scene_t.entities, or -1 if the parent was not in the scene
    int         tag_parent;
    int         tag_parent_model;       // 0 when this entity was not put on a tag
    const char  *tag_name;              // "" when none
} ete_entity_t;

typedef struct ete_bone_s {
    float       axis[3][3];
    float       origin[3];
} ete_bone_t;

typedef struct ete_poly_vert_s {
    float       xyz[3];
    float       st[2];
    unsigned char rgba[4];
} ete_poly_vert_t;

typedef struct ete_poly_s {
    int         shader;
    const char  *shader_name;
    int         first_vert, num_verts;      // into ete_scene_t.poly_verts
    // 0: the verts are one convex polygon (a fan). Otherwise triangles, three
    // indexes each, into this poly's own verts (ete_scene_t.poly_indexes)
    int         first_index, num_indexes;
} ete_poly_t;

typedef struct ete_light_s {
    float       origin[3];
    float       radius, intensity;
    float       color[3];
    int         shader;
    int         flags;                  // ET's REF_*_DLIGHT bits
} ete_light_t;

// ET's REF_DIRECTED_DLIGHT (ete_light_t.flags): a light from a way, not a place -
// origin is the way it comes from, a unit vector, and the radius means nothing
#define ETE_DLIGHT_DIRECTED (1 << 29)

typedef struct ete_corona_s {
    float       origin[3];
    float       color[3];
    float       scale;
    int         id;
    int         visible;
} ete_corona_t;

// a fog call this frame, in order
#define ETE_FOG_SET         0       // SetFog: var = ET's fog slot (FOG_SKY, FOG_MAP, ...), arg1/arg2 its ints
#define ETE_FOG_GLOBAL      1       // SetGlobalFog: var = restore, arg1 = duration ms, value = depth for opaque
typedef struct ete_fog_call_s {
    int         kind;
    int         var, arg1, arg2;
    float       color[3];
    float       value;              // density, or the depth for opaque
} ete_fog_call_t;

// a shader the map script or the game replaced: draw new_name wherever
// old_name is. All of the level's that are still in force
typedef struct ete_remap_s {
    char        old_name[64];
    char        new_name[64];
    char        offset_time[16];
} ete_remap_t;

// version 4: a decal the client game projected this frame (its
// trap_R_ProjectDecal): bullet holes (4 points, a square on the surface hit:
// texture (0,0), (0,1), (1,1), (1,0) at points 0..3), scorches and blood (1
// point: a box of radius projection[3] round it, on every surface inside).
// projection[0..2] is the way it is cast, [3] how deep. ET keeps it for
// life_time ms, the last fade_time of them fading; 0: this frame only.
typedef struct ete_decal_s {
    int         shader;
    const char  *shader_name;
    int         num_points;             // 1 or 4 (others are not kept)
    float       points[4][3];
    float       projection[4];
    float       color[4];
    int         life_time, fade_time;
} ete_decal_t;

typedef struct ete_scene_s {
    int         serial;                 // +1 for every new scene
    int         world_serial;           // +1 when a world is loaded
    const char  *world;                 // "maps/oasis.bsp", "" before one
    float       sun_color[3];           // from the sky shader
    float       sun_dir[3];
    int         remap_serial;           // +1 whenever remaps changes

    int         num_views;
    const ete_view_t *views;
    int         num_entities;
    const ete_entity_t *entities;
    int         num_bones;
    const ete_bone_t *bones;
    int         num_polys;
    const ete_poly_t *polys;
    int         num_poly_verts;
    const ete_poly_vert_t *poly_verts;
    int         num_poly_indexes;
    const int   *poly_indexes;
    int         num_lights;
    const ete_light_t *lights;
    int         num_coronas;
    const ete_corona_t *coronas;
    int         num_fog_calls;
    const ete_fog_call_t *fog_calls;
    int         num_remaps;
    const ete_remap_t *remaps;

    // what did not fit this frame
    int         dropped_entities, dropped_polys, dropped_bones;

    // version 4
    int         num_decals;
    const ete_decal_t *decals;

    // version 5: what ET: Legacy's own GL1 renderer, which still gets every
    // call, counted in this frame - the stock client's figures, to check the
    // export against (a frame's entities over all views, polys from poly
    // calls and from poly buffers, dynamic lights, coronas, decal projectors)
    struct {
        int     entities, polys, poly_buffers, lights, coronas, decals;
    } ref;

    // version 6: the 2D calls (ete_draw2d_t), on a screen this size
    int         screen_width, screen_height;
    int         num_draw2d;
    const struct ete_draw2d_s *draw2d;
    int         num_draw2d_verts;
    const ete_poly_vert_t *draw2d_verts;
    int         dropped_draw2d;

    // version 7: the weather the client game draws now (ETE_WEATHER_*): the
    // world's "atmosphere" (its own, or the rain the engine adds: etl_capture.c
    // RAIN), NONE while cg_atmosphericEffects is 0 or the map has no tracemap
    // (no drops fall then). For the renderer's wet surfaces (pt_wet).
    int         weather;

    // version 8: the engine's etl_rain now - 0 or 1, or -1 if the host gave
    // none. The player switches it in ET's own options menu (OPTIONS -> VIEW,
    // "Rain (RTX):", which the engine adds: src/etl/sys/etl_menu.c); the host
    // takes it as its own (saved) etl_rain. 0 hides the rain the engine added
    // to this map at once, drops and weather; 1 shows it.
    int         rain_choice;

    // version 9: the engine's pt_q3_smoke_light now - 0 or 1 (anything above 0),
    // or -1 if the host gave none. The player switches it in ET's own options
    // menu (OPTIONS -> VIEW, "Lit smoke (RTX):", which the engine adds:
    // src/etl/sys/etl_menu.c). The engine does nothing with it: the lit smoke is
    // the host's, offline only; the host takes a change as its own (saved)
    // pt_q3_smoke_light, and online sets the engine's back to 0.
    int         smoke_choice;

    // version 10: 1 while ET's own menus or its console have the keys. A server can
    // set etl_rain too (the mods' sv_cvar, by the client game): only with this is a
    // change online the player's (client/etl.c etl_rain_choice_frame).
    int         menu_up;
} ete_scene_t;

// version 6: a 2D call of the frame (the client's console, cgame's HUD, the
// ui's menus), in the order made, in the client's screen pixels
// (ete_scene_t.screen_width x screen_height). color is the SetColor in force.
#define ETE_2D_PIC          0   // DrawStretchPic: x y w h, s1 t1 s2 t2
#define ETE_2D_ROTATED      1   // DrawRotatedPic: as ET's renderer draws it, a
                                // square round the box's centre, corners at
                                // angle (turns) + 0, 1/4, 1/2, 3/4 of a turn
                                // from it, the box's half-diagonal out
#define ETE_2D_GRADIENT     2   // DrawStretchPicGradient: color2, gradient_type
#define ETE_2D_POLYS        3   // Add2dPolys: num_verts in draw2d_verts (xyz[0..1] on screen)
typedef struct ete_draw2d_s {
    int         kind;                   // ETE_2D_*
    int         shader;                 // 0: white
    const char  *shader_name;
    float       x, y, w, h;
    float       s1, t1, s2, t2;
    float       angle;
    float       color[4];
    float       color2[4];
    int         gradient_type;
    int         first_vert, num_verts;
    int         view;                   // the views made before it (it is over views[0 .. view-1])
} ete_draw2d_t;

// etlengine.dll's one export; NULL if the api_version is not this one. The
// engine keeps the import pointer: it must live as long as the engine does.
typedef const ete_export_t *(*ete_get_api_t)(const ete_import_t *import);
#define ETE_GET_API_NAME    "ETE_GetAPI"

#ifdef __cplusplus
}
#endif

#endif // ETLENGINE_H
