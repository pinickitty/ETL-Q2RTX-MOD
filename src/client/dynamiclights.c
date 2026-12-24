/*
Copyright (C) 2026 Matt Stewart

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program; if not, write to the Free Software Foundation, Inc.,
51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
*/

//
// dynamiclights.c -- the rerelease's dynamic_light entity
//
// 870 of these are placed across the 70 non-N64 maps and they are the actual
// lighting of the rerelease's levels - without them the maps are lit only by
// whatever emissive materials happen to exist, which is why they look dark.
//
// They are handled entirely on the client, out of the BSP entity lump, for two
// reasons: they are static (only 36 of the 870 even carry a targetname) and the
// path tracer already has exactly the light types they need. A dynamic_light is
// a spotlight when it targets an aim entity and a point light otherwise, which
// is V_AddSpotLight and V_AddSphereLight respectively. Nothing new is needed in
// the renderer and nothing goes over the wire.
//
// The keys, measured across every map rather than assumed:
//
//   shadowlightradius             99%  reach of the light, 256..2048
//   target                        87%  aim entity, an info_notnull 20-30 units
//                                      away - this is a DIRECTION marker, and
//                                      it is present on directional lights that
//                                      have no cone angle of their own
//   shadowlightintensity          87%  brightness multiplier, mostly 1..2
//   shadowlightconeangle          51%  full cone angle in degrees, 10..120
//   _color                        42%  linear rgb, already 0..1
//   shadowlightstyle               9%  classic light style index
//   volumetric_scale                -  NOT an id key, ours. How much this
//                                      light scatters into the fog relative
//                                      to how much it lights surfaces, i.e.
//                                      RTX Remix's per-light volumetric-
//                                      RadianceScale. Absent leaves the light
//                                      on the pt_fog_scale_dynamic default.
//   shadowlightresolution         51%  shadow map size - meaningless to a path
//                                      tracer, ignored
//   shadowlightstart/endfadedistance    a renderer LOD, ignored (see below)
//
// A Quake III Arena map's point lights (classname "light", cl.bsp->q3 only)
// join them the same way. Its compiler baked them into lightmaps the path
// tracer does not use, so here they are candidates for the light editor like
// any dynamic_light. Their keys:
//
//   light / _light     intensity, default 300 - q3map lights 7500 * this / d^2
//   _color             0..1
//   target             aim entity: a spotlight
//   radius             a spotlight's radius AT its target, default 64 - which
//                      with the distance to the target makes the cone
//
// A Doom 3 map's fill lights - its light entities that no glowing surface
// stands for (bsp_d3.c) - come in the same way, written as Quake III's: a
// light of radius r as "light" r^2 * 32 / 7500, so its reach here is r.
// Dormant, as the rest: lit by cl_dynamic_lights or the light editor.
//

#include "client.h"
#include "common/q3shader.h"
#include "format/bsp3.h"       // Q3_SURF_SKY: the map file read again for its lightmaps (CL_ETBakeFill)
#include <float.h>
#include <SDL_atomic.h>
#include <SDL_thread.h>     // cl_et_load_threads (et_parallel_for)

// cdynamiclight_t lives in client.h now, because the light editor adopts these
// and has to see them. Read the comment on the typedef there first.

static cdynamiclight_t  *cl_dynamiclights;
static int              cl_num_dynamiclights;

// Read-only-ish access for lightedit.c. It writes only the ov_* fields and
// `adopted`; everything else is this file's, parsed from the BSP.
int CL_NumDynamicLights(void)
{
    return cl_num_dynamiclights;
}

cdynamiclight_t *CL_GetDynamicLight(int index)
{
    if (index < 0 || index >= cl_num_dynamiclights)
        return NULL;

    return &cl_dynamiclights[index];
}

static cvar_t   *cl_dynamic_lights;
static cvar_t   *cl_dynamic_light_scale;
static cvar_t   *cl_dynamic_light_cone;
static cvar_t   *cl_dynamic_lights_exclude;

// Whether the current map is on the exclusion list. Recomputed on map load and
// whenever the list itself changes, so the cvar can be edited live.
static bool     cl_dynamiclights_excluded;

// the radius of the emitter itself, not of its reach; this is what softens the
// shadow edge. V_AddLight uses 10 for an ordinary point light, so do the same.
#define DLIGHT_EMITTER_RADIUS   10.0f

// A Quake 1 light's brightness on the light editor's scale per "light" squared:
// QuakeSpasm-RTX's sphere light (5.073e-4 x light^2) x 1/40 over lightedit's
// 2000 / (255 x 25), so the usual "light 300" is 3.64 - what tools/q1matdev.py
// writes, and what LE_Q1EntityLights gave the lights it copied. Emitter radius 4.
#define Q1_BRIGHT_PER_LIGHT2    4.0426e-5f
#define Q1_EMITTER_RADIUS       4.0f

/*
=================
CL_CheckDynamicLightExclusion

[rerelease] `cl_dynamic_lights 2` - the default - means "on, except on the maps
named in cl_dynamic_lights_exclude". mguhub is the reason it exists: it is the
one map whose own lighting reads better without the dynamic_light set. Mode 1
is unconditional, for A/B-ing an excluded map without editing the list.

The list is whitespace- or comma-separated SHORT map names, the same form
cl.mapname is in - "mguhub", not "maps/mguhub.bsp".
=================
*/
#define DLIGHT_EXCLUDE_SEPARATORS   " \t\r\n,;"

static void CL_CheckDynamicLightExclusion(void)
{
    const char *p;
    size_t      maplen;

    cl_dynamiclights_excluded = false;

    if (!cl_dynamic_lights_exclude || !cl.mapname[0])
        return;

    maplen = strlen(cl.mapname);

    for (p = cl_dynamic_lights_exclude->string; *p; ) {
        size_t len;

        p += strspn(p, DLIGHT_EXCLUDE_SEPARATORS);
        if (!*p)
            break;

        len = strcspn(p, DLIGHT_EXCLUDE_SEPARATORS);
        if (len == maplen && !Q_strncasecmp(p, cl.mapname, len)) {
            cl_dynamiclights_excluded = true;
            return;
        }

        p += len;
    }
}

/*
=================================================================

  entity lump parsing

  Only the handful of keys that matter are kept. The lump is walked
  twice: once to find the aim entities that dynamic_lights target,
  and once to build the lights themselves.

=================================================================
*/

typedef struct {
    char    classname[32];
    char    targetname[64];
    char    target[64];
    char    model[16];      // a brush entity's "*N" (CL_ETBakeFill puts its lightmaps where it stands)
    vec3_t  origin;
    vec3_t  color;
    float   radius;
    float   intensity;
    float   cone_angle;
    float   vol_scale;
    float   angle;
    float   q3_light;       // Quake III "light" - and Quake 1's
    float   q3_radius;      // Quake III spotlight radius at its target
    float   et_scale;       // Enemy Territory corona "scale" (the flare's size)
    int     style;
    int     q1_style;       // Quake 1 "style": 1-31 animate, 32+ the game switches
    int     spawnflags;
    int     d3light;        // a Doom 3 map's light ("_d3light", LIVE LIGHTS)
    bool    has_origin;
    bool    has_color;
    bool    has_cone;
    bool    has_angle;
    bool    q1_shadowlight; // Quake 1 "_shadowlight 1": KEX draws it as a real-time light
} entkeys_t;

// a light this file builds: a rerelease dynamic_light, or a Quake III light
/*
QUAKE 1's LIGHTS ARE MAP LIGHTS TOO (Matt, 2026-11-21, mg1: "a bunch of map
lights came over as light editor lights ... they should be those blacked or
dormant lights I can choose to override in the light editor like the quake 2
lights"). Two kinds:

  - KEX's real-time shadow lights: "dynamiclight" (no underscore - the Quake 1
    rerelease's own class, 7 on mg1/start, 19 on mg1/hub) or any light with
    "_shadowlight 1", keyed _shadowlightradius / _shadowlightintensity /
    _shadowlightconeangle / _shadowlightstyle - Quake II's dynamic_light keys
    with an underscore, read the same way. Before this nothing read them.
  - the lights Quake's light tool baked into lightmaps: light, light_fluoro,
    light_globe, light_torch_small_walltorch, mg1's light_candle... These used
    to be copied into the editor as placed lights on any map without a light
    file (LE_Q1EntityLights, light_q1_entities, now 0), which is what Matt saw.
    Now they are dormant here, brightness on the editor's own Quake 1 scale
    (q1_brightness), and "light replace" makes one a light of the file.

None of them emits unless cl_dynamic_lights is on, as for Quake II. A Quake 1
light the game switches does it through its style (32 and up), so switch_index
stays -1 and the style carries it, to a replacement too.
*/
static bool CL_IsQ1KexLight(const entkeys_t *ent)
{
    return !strcmp(ent->classname, "dynamiclight") || ent->q1_shadowlight;
}

/*
ENEMY TERRITORY's LAMPS (2026-12-09). Its compiler (q3map2 from 2.3.34) leaves
no "light" entity in the map - none in any of the 16 looked at - so the lights
that lit its lightmaps are gone. What mappers left standing on nearly every
lamp is a "corona", the flare sprite: a place and a colour ("_color", "scale"
for the flare's size), 40 to 233 a map on 14 of 16. And a few "dlight", a light
the map script switches or flickers ("_color", a style string). Both come in
here as a Quake III light would, dormant like the rest (cl_dynamic_lights; on
for ET maps in baseq2/maps/et.cfg):

  cl_et_corona_light   what a corona of scale 1 is as a Quake III "light"
                       value (reach = sqrt(7500 * light / 32)); 0 = none.
                       Scales with the corona's "scale", 0.5 to 3.
  cl_et_dlight_light   the same for a dlight; 0 = none
  cl_et_lamp_scale     brightness, times what a Quake III light of that value
                       gets here. 20: at 1 a lamp did not show at all beside
                       the sun and sky (etl_braundorf, etl_base); at 20 the
                       red lamps under braundorf's roof and the lamps in
                       etl_base's tunnel light what is near them. A starting
                       value - not yet compared with the game's own pictures.
  cl_et_lamp_radius    the emitter's size - a bulb, not a room

The owner's RTX Remix build of ET: Legacy did the same (tr_rmx.c: every
corona a sphere light of one fixed radiance, 150 x its colour, radius 6) and
it was accepted in play there. A corona that starts off (spawnflag 1) or a
dlight that does (spawnflag 2) is left out: nothing here switches them.
*/
static cvar_t   *cl_et_corona_light;
static cvar_t   *cl_et_dlight_light;
static cvar_t   *cl_et_lamp_scale;
static cvar_t   *cl_et_lamp_radius;
static cvar_t   *cl_et_corona_near;     // a corona this near a grid lamp is that lamp
static int      et_coronas_lit;         // coronas that light on a map with grid lamps

/* THE CORONAS AS THE GAME DRAWS THEM (2026-12-10; cl_et_corona_sprites, 0 =
   off - NOT YET ADOPTED, see HANDOVER.md). Enemy Territory draws every corona
   it can see as a wide, faint glow over the picture: gfx/misc/flare5.tga in
   the corona's colour, added, its half size on screen the view's width x
   (40 x scale / 640 + 8 / depth) - an eighth of the screen's width and more for
   the usual scale 2 (renderer/tr_flares.c RB_RenderFlare, r_flareSize 40;
   "flareshader" in scripts/_unsorted.shader). That glow is the warm haze
   round every lamp in the game's pictures, and without it a wall behind a
   lamp is half as bright as the game shows it (etl_warbell's hall: 64 51 36
   in the game, 19 15 12 here, and the lightmap alone gives 36 28 21). 14 of
   the 16 maps have 40 to 233 of them.
   Drawn here as the game does, over everything when the corona's own place
   can be seen from the eye: a flat sprite facing the eye, a little way along
   the line to the corona, of that size on screen (the sprite pass's RF_DECAL
   quad, refresh.h, adding its light). The value is how strong.
   MEASURED, etl_warbell's hall from limbo camera 3 (evidence/trial/km_l0.03,
   co0..co2): the game adds its glow in screen numbers - 30 levels right under
   a lamp, 7 to 13 at fifty pixels - and this adds light, which on a dim wall
   is far less at the glow's faint edge. With the image read as plain numbers
   (cl_et_corona_srgb 0) and 0.03 here, the line under the lamp reads 121 115
   74 55 44 35 29 against the game's 110 93 62 53 46 40 33; with the image
   read as sRGB only the core can be matched (0.05). Out of doors on a dark
   wall the same setting gives a street lamp a slightly wider glow than the
   game's (goldrush). Over the 16 maps' six cameras it moves no view's
   brightness by more than 0.02. With the game's own rules for which coronas
   show (below; 03:25) radar's hanging lamps have no glow, as in the game;
   battery's strip lamps (camera 4) still show four sharp stars where the
   game shows two faint glows - the strength that fits warbell's hall is too
   much there, so no one number is right yet. NOT DONE: the game's fade in
   and out (a corona pops here), anything judged in motion, the exact sum in
   screen numbers, the game's test that the corona is in the eye's PVS. To
   switch on: mapcvar cl_et_corona_sprites 0.03 in maps/et.cfg. */
#define MAX_ET_CORONAS  512
static struct {
    vec3_t  origin, color;
    float   scale;
} et_coronas[MAX_ET_CORONAS];
static int          et_num_coronas;
static qhandle_t    et_corona_image;
static cvar_t       *cl_et_corona_sprites;
static cvar_t       *cl_et_corona_far;      // cg_coronafardist

static void CL_AddETCoronaSprites(void)
{
    const float strength = cl_et_corona_sprites ? cl_et_corona_sprites->value : 0.0f;

    if (strength <= 0.0f || !et_num_coronas || !cl.bsp || !cl.bsp->et)
        return;
    if (!et_corona_image)
        et_corona_image = R_RegisterImage("/gfx/misc/flare5.tga", IT_SPRITE,
                                          Cvar_Get("cl_et_corona_srgb", "0", 0)->integer ? IF_SRGB : IF_NONE, NULL);
    if (!et_corona_image)
        return;

    const float tan_half = tanf(DEG2RAD(max(cl.refdef.fov_x, 10.0f)) * 0.5f);
    const float far_d = max(cl_et_corona_far->value, 64.0f);
    const float sprite_depth = 32.0f;       // how far along the view the sprite stands

    /* The eye. This runs before a camera that is not the player's is put in
       (levelshot.c's limbo cameras, the free camera - view.c, after
       CL_AddEntities): where the last frame was drawn from somewhere else,
       that is the eye, a frame late, which a camera standing still does not
       show. */
    vec3_t eye, eye_forward, eye_right, eye_up;
    if (DistanceSquared(cl.render_vieworg, cl.refdef.vieworg) > 64.0f * 64.0f) {
        VectorCopy(cl.render_vieworg, eye);
        AngleVectors(cl.render_viewangles, eye_forward, eye_right, eye_up);
    } else {
        VectorCopy(cl.refdef.vieworg, eye);
        VectorCopy(cl.v_forward, eye_forward);
        VectorCopy(cl.v_right, eye_right);
        VectorCopy(cl.v_up, eye_up);
    }
    /* Which of them the game draws (ET: Legacy cgame cg_draw.c
       CG_DrawClientCoronas, renderer tr_flares.c RB_AddFlare): within
       cg_coronafardist, inside the cone of half the view's width about its
       middle, its own place on the screen, and NOTHING solid on the line from
       the eye - a corona set inside its lamp's shade is never seen (radar's
       hanging lamps have no glow in the game). */
    const float cone = cosf(DEG2RAD(max(cl.refdef.fov_x, 10.0f)) * 0.5f);
    const float tan_half_y = tanf(DEG2RAD(max(cl.refdef.fov_y, 10.0f)) * 0.5f);

    for (int i = 0; i < et_num_coronas; i++) {
        vec3_t  to;
        trace_t tr;

        VectorSubtract(et_coronas[i].origin, eye, to);
        const float d = VectorNormalize(to);
        const float along = DotProduct(to, eye_forward);
        const float depth = d * along;
        if (d > far_d || depth < 16.0f || along <= cone)
            continue;
        if (fabsf(DotProduct(to, eye_right)) > along * tan_half || fabsf(DotProduct(to, eye_up)) > along * tan_half_y)
            continue;       // its own place is off the screen
        CM_BoxTrace(&tr, eye, et_coronas[i].origin, vec3_origin, vec3_origin, cl.bsp->nodes, MASK_SOLID);
        if (tr.fraction < 1.0f)
            continue;

        entity_t e;
        memset(&e, 0, sizeof(e));
        VectorMA(eye, sprite_depth / along, to, e.origin);
        VectorCopy(e.origin, e.oldorigin);
        e.flags = RF_FLARE | RF_DECAL;
        e.skinnum = DECAL_ADD;
        e.frame = et_corona_image;
        // half its size, of the view's width, taken to the sprite's depth
        e.scale = 2.0f * sprite_depth * tan_half * ((40.0f * et_coronas[i].scale) / 640.0f + 8.0f / depth);
        e.alpha = strength;
        // (the sprite pass's packing: red in the top byte - refresh.h r_quad_t)
        e.rgba.u8[3] = (byte)(min(max(et_coronas[i].color[0], 0.0f), 1.0f) * 255.0f);
        e.rgba.u8[2] = (byte)(min(max(et_coronas[i].color[1], 0.0f), 1.0f) * 255.0f);
        e.rgba.u8[1] = (byte)(min(max(et_coronas[i].color[2], 0.0f), 1.0f) * 255.0f);
        e.rgba.u8[0] = 255;
        // facing the eye: the quad's normal back along the line
        e.angles[YAW] = RAD2DEG(atan2f(-to[1], -to[0]));
        e.angles[PITCH] = RAD2DEG(asinf(min(max(to[2], -1.0f), 1.0f)));
        V_AddEntity(&e);
    }
}

static bool CL_IsETLamp(const entkeys_t *ent)
{
    return cl.bsp && cl.bsp->et && (!strcmp(ent->classname, "corona") || !strcmp(ent->classname, "dlight"));
}

static bool CL_IsDynamicLightEntity(const entkeys_t *ent)
{
    if (!strcmp(ent->classname, "dynamic_light"))
        return true;
    if (CL_IsETLamp(ent))
        return true;
    if (cl.bsp && cl.bsp->q1)
        return CL_IsQ1KexLight(ent) ||
            (!Q_strncasecmp(ent->classname, "light", 5) && (!ent->classname[5] || ent->classname[5] == '_'));
    // Quake III's, and a Doom 3 map's fill lights (bsp_d3.c build_entity_string
    // writes them in these keys)
    return cl.bsp && (cl.bsp->q3 || cl.bsp->d3) && !strcmp(ent->classname, "light");
}

typedef struct {
    char    name[64];
    vec3_t  origin;
} namedent_t;

// advances (data) past one { ... } block, filling (out). returns false at the
// end of the lump or on anything malformed.
static bool CL_ParseEntityBlock(const char **data, entkeys_t *out)
{
    char key[64];
    const char *token;

    memset(out, 0, sizeof(*out));
    out->intensity = 1.0f;
    out->q3_light = 300.0f;     // q3map's default
    out->q3_radius = 64.0f;
    out->et_scale = 1.0f;
    // 0 is a real volumetric scale ("lights the room, makes no fog"), so the
    // memset above cannot stand in for "the map did not say"
    out->vol_scale = LIGHT_VOLUMETRIC_SCALE_UNSET;
    VectorSet(out->color, 1.0f, 1.0f, 1.0f);

    token = COM_Parse(data);
    if (!*data && !*token)
        return false;
    if (strcmp(token, "{"))
        return false;

    while (1) {
        token = COM_Parse(data);
        if (!*data && !*token)
            return false;       // unterminated block
        if (!strcmp(token, "}"))
            break;

        // Quake 1's KEX keys are Quake II's with an underscore in front
        if (!strncmp(token, "_shadowlight", 12))
            token++;
        Q_strlcpy(key, token, sizeof(key));

        token = COM_Parse(data);
        if (!*data && !*token)
            return false;

        if (!strcmp(key, "shadowlight"))
            out->q1_shadowlight = atoi(token) != 0;
        else if (!strcmp(key, "style"))
            out->q1_style = atoi(token);
        else if (!strcmp(key, "color") && cl.bsp && cl.bsp->q1) {
            if (sscanf(token, "%f %f %f", &out->color[0], &out->color[1], &out->color[2]) == 3)
                out->has_color = true;
        } else if (!strcmp(key, "classname"))
            Q_strlcpy(out->classname, token, sizeof(out->classname));
        else if (!strcmp(key, "targetname"))
            Q_strlcpy(out->targetname, token, sizeof(out->targetname));
        else if (!strcmp(key, "target"))
            Q_strlcpy(out->target, token, sizeof(out->target));
        else if (!strcmp(key, "model"))
            Q_strlcpy(out->model, token, sizeof(out->model));
        else if (!strcmp(key, "origin")) {
            if (sscanf(token, "%f %f %f", &out->origin[0], &out->origin[1], &out->origin[2]) == 3)
                out->has_origin = true;
        } else if (!strcmp(key, "_color")) {
            if (sscanf(token, "%f %f %f", &out->color[0], &out->color[1], &out->color[2]) == 3)
                out->has_color = true;
        } else if (!strcmp(key, "shadowlightradius"))
            out->radius = atof(token);
        else if (!strcmp(key, "shadowlightintensity"))
            out->intensity = atof(token);
        else if (!strcmp(key, "shadowlightconeangle")) {
            out->cone_angle = atof(token);
            out->has_cone = true;
        } else if (!strcmp(key, "shadowlightstyle"))
            out->style = atoi(token);
        else if (!strcmp(key, "volumetric_scale"))
            out->vol_scale = atof(token);
        else if (!strcmp(key, "spawnflags"))
            out->spawnflags = atoi(token);
        else if (!strcmp(key, "_d3light"))
            out->d3light = atoi(token);
        else if (!strcmp(key, "angle")) {
            out->angle = atof(token);
            out->has_angle = true;
        } else if (!strcmp(key, "light") || !strcmp(key, "_light"))
            out->q3_light = atof(token);
        else if (!strcmp(key, "radius"))
            out->q3_radius = atof(token);
        else if (!strcmp(key, "scale"))
            out->et_scale = atof(token);
    }

    return true;
}

/*
=================
CL_Q3LightKeys

A Quake III light as the dynamic_light keys the rest of this file reads. Its
reach is where q3map's 7500 * light / d^2 falls to 32 (of 255): light 300, the
default, reaches 265 units, much as a rerelease light of radius 265 does. A
starting point - the light editor is where it gets its real brightness.
=================
*/
static void CL_Q3LightKeys(entkeys_t *ent, const namedent_t *named, int num_named)
{
    float light = fabsf(ent->q3_light);

    ent->radius = sqrtf(7500.0f * light / 32.0f);
    ent->intensity = 1.0f;

    // a spotlight's cone: "radius" across at the distance of its target
    if (ent->target[0]) {
        for (int i = 0; i < num_named; i++) {
            vec3_t d;
            float dist;

            if (strcmp(named[i].name, ent->target))
                continue;
            VectorSubtract(named[i].origin, ent->origin, d);
            dist = VectorLength(d);
            if (dist > 0.0f) {
                ent->cone_angle = RAD2DEG(2.0f * atanf(max(ent->q3_radius, 1.0f) / dist));
                ent->has_cone = true;
            }
            break;
        }
    }
}

/*
ENEMY TERRITORY's LAMPS FROM ITS LIGHT GRID (2026-12-09). Nick, on the first
pictures with the sky's own light in: interiors far too dark beside the game's.
The mapper's lights are compiled out of an ET map (ENEMY TERRITORY's LAMPS
above), and a corona only says where a lamp's flare is drawn - not how bright
the lamp was, and most lights have no corona. What the compiler did leave is the
light grid (bsp_q3.c): every 64 x 64 x 128 units, how much directed light
arrives (0..255, the units of q3map_sun) and from which way. Around a lamp
those directions point at it and the light peaks beside it, so the lamps are
found again from the grid:

  * a grid point brighter than its 26 neighbours is next to a light;
  * the light is where its direction and its neighbours' meet (least squares
    over the rays). Rays that do not meet near by are the sun's or the sky's -
    parallel - and no lamp is made of them;
  * its strength is what it takes to give those points the light they have, by
    the inverse square: light x distance squared, the middle value of them;
  * a light found against the open sky is the sky itself coming through an
    opening, unless it is well over the light the open ground gets (a lamp on a
    pole, at night).

  cl_et_grid_lamps        1: on (and coronas give no light of their own - they
                          are these same lamps); 0: coronas as before
  cl_et_grid_lamp_scale   brightness, on the scale that makes a lamp give the
                          light the grid recorded (the sun's: pt_q3_sun_scale)
  cl_et_grid_lamp_min     the least directed light (0..255) a lamp is made for
  cl_et_grid_lamp_list    1: list a map's lamps as it loads

Limits: one lamp for each peak, so a row of lamps closer together than the
grid comes out as one; a surface that glows (a lit window, a strip light) comes
out as a point; at most ET_GRID_LAMPS_MAX, the strongest.

THE FALLOFF (found 2026-12-09; put right the same day: "THE FALLOFF: LINEAR,
WITH A REACH" below, dlight_t.reach). What was wrong: an Enemy Territory
"light" is LINEAR unless its "nonlinear" box is ticked (the game's entity
definition, g_misc.c; q3map2's wolf defaults): what it gives at a distance is
about its light value less the distance, and nothing at all beyond that. A lamp
here is a sphere light, which falls off with the square of the distance and
never ends, made as strong as the grid's points nearest it ask. So it is too
weak close by and lights everything beyond its real reach: etl_beach's 31 wall
lights (about 400 each, 384 apart) together lit the whole beach a third too
bright - ground 50 on screen where the game shows 37, and 37 with them off.
A lamp the grid's points agree is linear is now a light with a reach (shader
light_sampling.h sphere_light_reach). Not done: a linear light has no angle
term either unless its "angle" box is ticked - a wall side-on to it is lit as
one facing it - where a sphere light's falls with the cosine.
  cl_et_grid_lamp_linear  0: every lamp inverse square, as before
*/
#define ET_GRID_LAMPS_MAX   256
#define ET_GRID_LAMPS_FOUND 4096

typedef struct {
    vec3_t  origin, color;
    float   strength;       // the light arriving (0..255) x distance squared
    float   reach;          // a linear lamp's: its light less the distance, none beyond this; 0 = inverse square
} et_grid_lamp_t;

static cvar_t   *cl_et_grid_lamps;
static cvar_t   *cl_et_grid_lamp_scale;
static cvar_t   *cl_et_grid_lamp_min;

static et_grid_lamp_t   et_grid_lamps[ET_GRID_LAMPS_MAX];
static int              et_num_grid_lamps;

/*
THE MAP'S OWN LIGHTS (2026-12-16; cl_et_map_lights, 1 = on, read as a map loads).

Enemy Territory's compiler takes the "light" entities out of a map, and the
lamps above are guessed back from its light grid: 37 of goldrush's 916, 18 of
57 on erdenberg_ga, none of 145 on etl_beach. Where the map's source is known
its lights can be had as they are: maps/<map>.lights, a line a light, made from
the .map file (not in this repository: a map's lights are its maker's). They
then stand in the guessed lamps' place, and no corona makes a lamp.

    x y z  r g b  L <units> <fade> <angle>      linear: units - fade x distance
    x y z  r g b  Q <strength>                  strength / distance^2 x cosine
    x y z  r g b  S <strength> dx dy dz k D     the same, in q3map2's cone

In the compiler's units (64 = full light here, 255 in its files), with q3map2's
constants in them already: units 0.9375 x "light", strength 7500 x "light", k =
("radius" + 16) / D, D the distance to the target. Checked against the light
grids of seven released maps: 0.99 of what they hold, over 1450 points.

How bright: a sphere light of radius r gives 0.8 x colour x r^2 / distance^2
here (light_sampling.h: the solid angle over pi; light_lists.h: the mean root
of the cosine, 0.8) and a spot light 2 x colour / distance^2. The guessed lamps
above are worked out with pi for that 0.8, a quarter of what is meant; they
were tuned by eye as they are and are left alone.
Not done: a linear light has no cosine unless <angle> is 1; here it always has.
A light taken over in the light editor comes out far too dim: the editor holds
a brightness to 255 and knows neither a reach nor this cone.
*/
#define ET_MAP_LIGHTS_MAX   1536    // leaves room for flashes and placed lights under MAX_DLIGHTS

typedef struct {
    vec3_t  origin, color, dir;
    float   strength, reach, cone;
} et_map_light_t;

static cvar_t           *cl_et_map_lights;
static et_map_light_t   *et_map_lights;
static int              et_num_map_lights;

static void CL_ETLoadMapLights(void)
{
    char *buf, path[MAX_QPATH];
    int count = 1, bad = 0, kinds[3] = { 0 };

    Z_Free(et_map_lights);
    et_map_lights = NULL;
    et_num_map_lights = 0;
    if (!cl.bsp || !cl.bsp->et || cl_et_map_lights->integer <= 0)
        return;
    if (Q_concat(path, sizeof(path), "maps/", cl.mapname, ".lights") >= sizeof(path))
        return;
    FS_LoadFile(path, (void **)&buf);
    if (!buf)
        return;
    for (const char *s = buf; *s; s++)
        count += *s == '\n';
    count = min(count, ET_MAP_LIGHTS_MAX);
    et_map_lights = Z_Mallocz(sizeof(*et_map_lights) * count);

    for (char *s = buf, *next; s && *s; s = next) {
        et_map_light_t l;
        float a[6] = { 0 };
        char kind = 0;

        next = strchr(s, '\n');
        if (next)
            *next++ = 0;
        memset(&l, 0, sizeof(l));
        const int n = sscanf(s, "%f %f %f %f %f %f %c %f %f %f %f %f %f", &l.origin[0], &l.origin[1], &l.origin[2],
                             &l.color[0], &l.color[1], &l.color[2], &kind, &a[0], &a[1], &a[2], &a[3], &a[4], &a[5]);
        if (n <= 0)
            continue;       // a comment, a blank line
        bool fine = n >= 8 && a[0] > 0.0f && a[0] < 1e12f;
        for (int i = 0; i < 6; i++)
            fine = fine && isfinite(a[i]);
        for (int i = 0; i < 3; i++)
            fine = fine && fabsf(l.origin[i]) < 131072.0f && l.color[i] >= 0.0f && l.color[i] <= 1.0f;
        if (fine && kind == 'L' && n >= 9 && a[1] > 0.0f) {
            // (strength: what the shader's line of this reach makes units - fade x distance of - dlight_t.reach)
            l.reach = min(a[0] / a[1], 16384.0f);
            l.strength = a[1] * l.reach * l.reach * l.reach * (4.0f / 27.0f);
            kinds[0]++;
        } else if (fine && kind == 'Q') {
            l.strength = a[0];
            l.reach = -1.0f;    // none, with q3map2's nearest distance (dlight_t.reach)
            kinds[1]++;
        } else if (fine && kind == 'S' && n >= 12 && a[4] > 0.0f && a[4] < 1e6f) {
            VectorSet(l.dir, a[1], a[2], a[3]);
            fine = VectorNormalize(l.dir) > 0.0f;
            l.strength = a[0];
            l.cone = a[4];
            kinds[2] += fine;
        } else {
            fine = false;
        }
        if (!fine || et_num_map_lights >= count) {
            bad++;
            continue;
        }
        et_map_lights[et_num_map_lights++] = l;
    }
    FS_FreeFile(buf);
    if (et_num_map_lights)
        Com_Printf("Enemy Territory map: its own lights from %s, %d (%d linear, %d inverse square, %d spots), in place of those "
                   "guessed from the light grid\n", path, et_num_map_lights, kinds[0], kinds[1], kinds[2]);
    if (bad)
        Com_WPrintf("%s: %d lines not read\n", path, bad);
}

// the grid's point there; NULL outside the grid or in solid (all 0)
static const byte *et_grid_at(const bsp_t *bsp, int x, int y, int z)
{
    const int *b = bsp->q3_lightgrid_bounds;

    if (x < 0 || y < 0 || z < 0 || x >= b[0] || y >= b[1] || z >= b[2])
        return NULL;
    const byte *g = bsp->q3_lightgrid + 8 * ((size_t)x + (size_t)y * b[0] + (size_t)z * b[0] * b[1]);
    return (g[0] | g[1] | g[2] | g[3] | g[4] | g[5]) ? g : NULL;
}

static inline int et_grid_light(const byte *g)
{
    return max(g[3], max(g[4], g[5]));
}

// the way the light comes from (the game's R_SetupEntityLightingGrid)
static void et_grid_dir(const byte *g, vec3_t d)
{
    const float lat = g[7] * (2.0f * M_PI / 256.0f), lng = g[6] * (2.0f * M_PI / 256.0f);

    d[0] = cosf(lat) * sinf(lng);
    d[1] = sinf(lat) * sinf(lng);
    d[2] = cosf(lng);
}

// whether a ray from there ends on the sky, or leaves the map
static bool et_ray_sky(const vec3_t from, const vec3_t dir)
{
    trace_t tr;
    vec3_t end;

    VectorMA(from, 16384.0f, dir, end);
    CM_BoxTrace(&tr, from, end, vec3_origin, vec3_origin, cl.bsp->nodes, MASK_SOLID);
    if (tr.startsolid || tr.allsolid)
        return false;
    return tr.fraction >= 1.0f || (tr.surface && (tr.surface->flags & SURF_SKY));
}

// how far along a ray the sky is; -1 = it ends on something else
static float et_sky_dist(const vec3_t from, const vec3_t dir)
{
    trace_t tr;
    vec3_t end;

    VectorMA(from, 16384.0f, dir, end);
    CM_BoxTrace(&tr, from, end, vec3_origin, vec3_origin, cl.bsp->nodes, MASK_SOLID);
    if (tr.startsolid || tr.allsolid)
        return -1.0f;
    if (tr.fraction >= 1.0f || (tr.surface && (tr.surface->flags & SURF_SKY)))
        return tr.fraction * 16384.0f;
    return -1.0f;
}

static int et_grid_lamp_cmp(const void *a, const void *b)
{
    const float sa = ((const et_grid_lamp_t *)a)->strength, sb = ((const et_grid_lamp_t *)b)->strength;

    return sa < sb ? 1 : sa > sb ? -1 : 0;
}

static int et_float_cmp(const void *a, const void *b)
{
    const float fa = *(const float *)a, fb = *(const float *)b;

    return fa < fb ? -1 : fa > fb ? 1 : 0;
}

/* THE BAKE AS FILL LIGHT (refresh/vkpt/q3stages.c, the same heading). The
   light grid as three pictures for the renderer: the light the compiler
   added to every surface (the worldspawn's "ambient" and "_floodlight",
   bsp_q3.c; x cl_et_add_light), each point's directed light (x
   cl_et_fill_direct; twice the compiler's units, so 128 = full light) and
   the way the directed light comes from. A point out of doors gives no
   directed light: the sun's, the sky's and a yard lamp's are traced, and
   their shadows are sharper than a 64 unit grid. Points in a wall are empty;
   they take what the points next to them have, twice over, so a surface
   between a lit point and a wall is not darkened by the wall.
   (Not the grid's ambient light: on every map it is the same at every
   point, the worldspawn's "_mingridlight" - 48 to 64 on the game's own maps,
   25 on the remade ones - a floor for players, which no wall got. As fill
   it took the shadows out of oasis and goldrush.) */
static cvar_t *cl_et_fill_directed;

// A lamp's colour is in the compiler's numbers. Where the renderer puts the
// game's curve on the composed light (pt_q3_light_compose, q3stages.c) a
// light keeps its colour as light, so the colour goes through the curve here.
static void et_colour_as_light(vec3_t c)
{
    const float curve = Cvar_VariableValue("pt_q3_light_curve");
    const float peak = max(c[0], max(c[1], c[2]));

    if (curve <= 0.f || peak <= 0.f || Cvar_VariableValue("pt_q3_light_compose") <= 0.f)
        return;
    for (int i = 0; i < 3; i++)
        c[i] = powf(max(c[i], 0.f) / peak, curve) * peak;
}

/* Whether a grid point is out of doors: the sky is to be seen from it straight
   up, the way its light comes from, toward the map's sun, or one of twelve ways
   round the sky. Its directed light is then the sun's or the sky's (or a yard
   lamp's), all traced; its ambient light alone is fill. This asked only the
   way the light comes from, and a sunlit point by a wall, whose light comes
   from between the sun and straight up, was taken as lit by a lamp: the sun's
   light as fill, on every side of it - oasis's and goldrush's shadows went. */
static bool et_grid_sees_sky(const vec3_t p, const vec3_t way, const float *sun_dir)
{
    static const vec3_t up = { 0.f, 0.f, 1.f };

    if (et_ray_sky(p, up) || et_ray_sky(p, way) || (sun_dir && et_ray_sky(p, sun_dir)))
        return true;
    for (int i = 0; i < 12; i++) {
        const float a = (float)M_PI * (i / 4.f + ((i & 4) ? 0.125f : 0.f)), e = (i < 8) ? 0.785f : 0.35f;
        vec3_t d = { cosf(e) * cosf(a * (i < 8 ? 1.f : 2.f)), cosf(e) * sinf(a * (i < 8 ? 1.f : 2.f)), sinf(e) };
        if (et_ray_sky(p, d))
            return true;
    }
    return false;
}

/* THE FILL LIGHT ON SEVERAL THREADS (cl_et_load_threads, reload33 2026-12-23).
   The two fills below were the largest part of an ET map's first load after
   its pictures: etl_supply's 332 thousand grid points looked at with up to 15
   rays each (CL_ETGridFill, ~1.8 s) and 42 million lightmap samples gathered
   six ways (CL_ETBakeFill, ~1.8 s), all on the main thread. Both are made of
   independent pieces: a grid point's rays (a layer of points a piece) and the
   six ways of the bake, each into its own sums. With cl_et_load_threads n > 1
   they run on n threads made for the call, and give the same numbers: a
   point's rays are the same rays, traced with CM_PointTraceReentrant (the
   point case of CM_BoxTrace, without its file statics), and each way's sums
   are added in the same order as before. 0 or 1 = the main thread alone. */
static cvar_t *cl_et_load_threads;

typedef void (*et_job_fn)(void *ctx, int index);
typedef struct {
    et_job_fn       fn;
    void            *ctx;
    int             count;
    SDL_atomic_t    next;
} et_jobs_t;

static int SDLCALL et_job_thread(void *data)
{
    et_jobs_t *j = data;
    for (int i; (i = SDL_AtomicAdd(&j->next, 1)) < j->count; )
        j->fn(j->ctx, i);
    return 0;
}

static int et_load_threads(void)
{
    if (!cl_et_load_threads)
        cl_et_load_threads = Cvar_Get("cl_et_load_threads", "0", 0);
    return max(1, min(cl_et_load_threads->integer, 32));
}

// fn(ctx, 0 .. count - 1) on et_load_threads() threads, the main thread one of them
static void et_parallel_for(int count, et_job_fn fn, void *ctx)
{
    SDL_Thread *threads[32];
    et_jobs_t j = { fn, ctx, count };
    int made = 0;

    SDL_AtomicSet(&j.next, 0);
    for (int k = 1; k < min(et_load_threads(), count); k++)
        if ((threads[made] = SDL_CreateThread(et_job_thread, "et fill", &j)) != NULL)
            made++;
    et_job_thread(&j);
    for (int k = 0; k < made; k++)
        SDL_WaitThread(threads[k], NULL);
}

// et_ray_sky for any thread
static bool et_ray_sky_mt(const vec3_t from, const vec3_t dir)
{
    trace_t tr;
    vec3_t end;

    VectorMA(from, 16384.0f, dir, end);
    CM_PointTraceReentrant(&tr, from, end, cl.bsp->nodes, MASK_SOLID);
    if (tr.startsolid || tr.allsolid)
        return false;
    return tr.fraction >= 1.0f || (tr.surface && (tr.surface->flags & SURF_SKY));
}

// et_grid_sees_sky for any thread: the same rays in the same order
static bool et_grid_sees_sky_mt(const vec3_t p, const vec3_t way, const float *sun_dir)
{
    static const vec3_t up = { 0.f, 0.f, 1.f };

    if (et_ray_sky_mt(p, up) || et_ray_sky_mt(p, way) || (sun_dir && et_ray_sky_mt(p, sun_dir)))
        return true;
    for (int i = 0; i < 12; i++) {
        const float a = (float)M_PI * (i / 4.f + ((i & 4) ? 0.125f : 0.f)), e = (i < 8) ? 0.785f : 0.35f;
        vec3_t d = { cosf(e) * cosf(a * (i < 8 ? 1.f : 2.f)), cosf(e) * sinf(a * (i < 8 ? 1.f : 2.f)), sinf(e) };
        if (et_ray_sky_mt(p, d))
            return true;
    }
    return false;
}

// CL_ETGridFill's sky test of every lit point, a layer of the grid a job: 2 = sees the sky, 1 = does not
typedef struct {
    const bsp_t     *bsp;
    const float     *sun_dir;
    byte            *sees;
} et_grid_sky_job_t;

static void et_grid_sky_layer(void *ctx, int z)
{
    const et_grid_sky_job_t *j = ctx;
    const int *nb = j->bsp->q3_lightgrid_bounds;
    const float *org = j->bsp->q3_lightgrid_origin, *size = j->bsp->q3_lightgrid_size;
    size_t i = (size_t)z * nb[0] * nb[1];

    for (int y = 0; y < nb[1]; y++)
        for (int x = 0; x < nb[0]; x++, i++) {
            const byte *g = et_grid_at(j->bsp, x, y, z);
            vec3_t p, d;

            if (!g || !et_grid_light(g))
                continue;
            VectorSet(p, org[0] + x * size[0], org[1] + y * size[1], org[2] + z * size[2]);
            et_grid_dir(g, d);
            j->sees[i] = et_grid_sees_sky_mt(p, d, j->sun_dir) ? 2 : 1;
        }
}

/* The fill light's pictures as they were made, kept for a renderer restart
   (AFTER A RENDERER RESTART, below): the renderer frees its own copy with
   itself, and baking them again costs seconds (etl_warbell 7.6 s). A copy of
   each - etl_warbell's nine, 104 MB - is kept with the map, freed with its
   lights (CL_FreeDynamicLights) and when the map's are made again. */
#define ET_FILL_KEEP    9
static struct {
    char    name[32];
    int     w, h;
    byte    *px;
} et_fill_keep[ET_FILL_KEEP];
static int et_num_fill_keep;
typedef struct {
    bool    set;
    int     first, nb[3], layers_x;
    float   org[3], spacing[3];
} et_fill_set_t;
static et_fill_set_t et_fill_grid_keep, et_fill_bake_keep;
static cvar_t *cl_et_fill_restart;

static void et_fill_keep_free(void)
{
    for (int i = 0; i < et_num_fill_keep; i++)
        Z_Free(et_fill_keep[i].px);
    memset(et_fill_keep, 0, sizeof(et_fill_keep));
    et_num_fill_keep = 0;
    memset(&et_fill_grid_keep, 0, sizeof(et_fill_grid_keep));
    memset(&et_fill_bake_keep, 0, sizeof(et_fill_bake_keep));
}

// R_RegisterRawImage for a fill picture (it keeps px), with a copy kept here when cl_et_fill_restart is 1
static qhandle_t et_fill_image(const char *name, int w, int h, byte *px)
{
    if (!cl_et_fill_restart)
        cl_et_fill_restart = Cvar_Get("cl_et_fill_restart", "1", 0);
    if (cl_et_fill_restart->integer == 1 && et_num_fill_keep < ET_FILL_KEEP && strlen(name) < sizeof(et_fill_keep[0].name)) {
        const size_t size = (size_t)w * h * 4;
        Q_strlcpy(et_fill_keep[et_num_fill_keep].name, name, sizeof(et_fill_keep[0].name));
        et_fill_keep[et_num_fill_keep].w = w;
        et_fill_keep[et_num_fill_keep].h = h;
        et_fill_keep[et_num_fill_keep].px = Z_Malloc(size);
        memcpy(et_fill_keep[et_num_fill_keep].px, px, size);
        et_num_fill_keep++;
    }
    return R_RegisterRawImage(name, w, h, px, IT_SPRITE, IF_NO_MIPMAPS);
}

// what R_SetLightGridFill / R_SetLightBakeFill were given, its pictures the n kept last
static void et_fill_keep_set(bool bake, int n, const float *org, const float *spacing, const int *nb, int layers_x)
{
    et_fill_set_t *k = bake ? &et_fill_bake_keep : &et_fill_grid_keep;

    memset(k, 0, sizeof(*k));
    if (et_num_fill_keep < n)
        return;
    k->set = true;
    k->first = et_num_fill_keep - n;
    VectorCopy(org, k->org);
    VectorCopy(spacing, k->spacing);
    VectorCopy(nb, k->nb);
    k->layers_x = layers_x;
}

// the kept pictures given to the new renderer; false: none kept (cl_et_fill_restart was 0 at the map's load)
static bool et_fill_keep_restore(void)
{
    if (!et_fill_grid_keep.set)
        return false;
    for (int b = 0; b < 2; b++) {
        const et_fill_set_t *k = b ? &et_fill_bake_keep : &et_fill_grid_keep;
        const int n = b ? 6 : 3;
        qhandle_t images[6] = { 0 };

        if (!k->set)
            continue;
        for (int i = 0; i < n; i++) {
            const int at = k->first + i;
            const size_t size = (size_t)et_fill_keep[at].w * et_fill_keep[at].h * 4;
            byte *px = Z_Malloc(size);

            memcpy(px, et_fill_keep[at].px, size);
            images[i] = R_RegisterRawImage(et_fill_keep[at].name, et_fill_keep[at].w, et_fill_keep[at].h, px,
                                           IT_SPRITE, IF_NO_MIPMAPS);
            if (!images[i])
                Z_Free(px);
        }
        if (b)
            R_SetLightBakeFill(images, k->org, k->spacing, k->nb, k->layers_x);
        else
            R_SetLightGridFill(images, k->org, k->spacing, k->nb, k->layers_x);
    }
    return true;
}

static void CL_ETGridFill(const bsp_t *bsp)
{
    static int serial;
    static const int next[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
    const int *nb = bsp->q3_lightgrid_bounds;
    const float *org = bsp->q3_lightgrid_origin, *size = bsp->q3_lightgrid_size;
    const size_t n = (size_t)nb[0] * nb[1] * nb[2];
    const int layers_x = max(1, (int)ceilf(sqrtf((float)nb[2])));
    const int layers_y = (nb[2] + layers_x - 1) / layers_x;
    const int W = layers_x * nb[0], H = layers_y * nb[1];

    if (!cl_et_fill_directed)
        cl_et_fill_directed = Cvar_Get("cl_et_fill_direct", "1", 0);
    if (!n || n > (8u << 20) || W > 4096 || H > 4096) {
        R_SetLightGridFill(NULL, NULL, NULL, NULL, 0);
        return;
    }

    // the light added to every surface, directed light, and the way the directed light comes from
    byte *fill[3], *copy = Z_Malloc(n * 4), *where = Z_Malloc(n);
    const float share = max(0.f, cl_et_fill_directed->value);
    const float add_scale = max(0.f, Cvar_Get("cl_et_add_light", "1", 0)->value);
    size_t i = 0;
    vec3_t sun_dir;
    bool have_sun = false;
    int indoors = 0, outdoors = 0;
    // the directed light of the points indoors lit from straight above
    int in_up_hist[256] = { 0 }, in_up = 0;

    for (int t = 0; t < bsp->numtexinfo && !have_sun; t++) {
        if (!(bsp->texinfo[t].c.flags & SURF_SKY))
            continue;
        const q3shader_t *sky = Q3Shader_Find(bsp->texinfo[t].name);
        if (!sky)
            sky = Q3Shader_Find(va("textures/%s", bsp->texinfo[t].name));
        if (sky && sky->has_sun && sky->sun_intensity > 0.f) {
            const float e = sky->sun_elevation * (float)M_PI / 180.f, a = sky->sun_degrees * (float)M_PI / 180.f;
            VectorSet(sun_dir, cosf(e) * cosf(a), cosf(e) * sinf(a), sinf(e));
            have_sun = true;
        }
    }

    for (int k = 0; k < 3; k++) {
        fill[k] = Z_Malloc(n * 4);
        memset(fill[k], 0, n * 4);
    }
    // each lit point: indoors (1) or out (2)
    memset(where, 0, n);
    // (with cl_et_load_threads, every point's answer first, on the threads)
    byte *sees = NULL;
    if (et_load_threads() > 1) {
        et_grid_sky_job_t job = { bsp, have_sun ? sun_dir : NULL, Z_Mallocz(n) };
        et_parallel_for(nb[2], et_grid_sky_layer, &job);
        sees = job.sees;
    }
    for (int z = 0; z < nb[2]; z++)
        for (int y = 0; y < nb[1]; y++)
            for (int x = 0; x < nb[0]; x++, i++) {
                const byte *g = et_grid_at(bsp, x, y, z);
                vec3_t p, d;

                if (!g || !et_grid_light(g))
                    continue;
                VectorSet(p, org[0] + x * size[0], org[1] + y * size[1], org[2] + z * size[2]);
                et_grid_dir(g, d);
                // (cl_et_fill_list "x,y,z,r": how each point within r of there is taken)
                {
                    float lx, ly, lz, lr;
                    if (sscanf(Cvar_Get("cl_et_fill_list", "", 0)->string, "%f%*[, ]%f%*[, ]%f%*[, ]%f", &lx, &ly, &lz, &lr) == 4
                        && fabsf(p[0] - lx) <= lr && fabsf(p[1] - ly) <= lr && fabsf(p[2] - lz) <= lr) {
                        static const vec3_t list_up = { 0.f, 0.f, 1.f };
                        int round = 0;
                        for (int r = 0; r < 12; r++) {
                            const float ra = (float)M_PI * (r / 4.f + ((r & 4) ? 0.125f : 0.f)), re = (r < 8) ? 0.785f : 0.35f;
                            vec3_t rd = { cosf(re) * cosf(ra * (r < 8 ? 1.f : 2.f)), cosf(re) * sinf(ra * (r < 8 ? 1.f : 2.f)), sinf(re) };
                            round += et_ray_sky(p, rd) ? 1 : 0;
                        }
                        Com_Printf("  fill point %6.0f %6.0f %6.0f light %3d (rgb %3d %3d %3d) from %5.2f %5.2f %5.2f: sky up %d, its way %d, sun %d, round %d of 12\n",
                                   p[0], p[1], p[2], et_grid_light(g), g[3], g[4], g[5], d[0], d[1], d[2],
                                   et_ray_sky(p, list_up), et_ray_sky(p, d), have_sun ? et_ray_sky(p, sun_dir) : -1, round);
                    }
                }
                if (sees ? sees[i] == 2 : et_grid_sees_sky(p, d, have_sun ? sun_dir : NULL)) {
                    where[i] = 2;
                    outdoors++;
                } else {
                    where[i] = 1;
                    indoors++;
                    if (d[2] > 0.97f) {
                        in_up_hist[et_grid_light(g)]++;
                        in_up++;
                    }
                }
            }

    /* THE FLOODLIGHT IN THE GRID. A floodlit map's compiler put the floodlight
       into the grid as light from straight above, the same everywhere - 37 at
       nine in ten of etl_base's indoor points, for a floodlight of 25. It is
       not a lamp's light, and it is added to every surface as it is (the
       first picture): taken out of each indoor point's directed light here,
       and out of the sky's share by the renderer (pt_q3_outdoor_flood). */
    int grid_flood = 0;
    if (bsp->q3_floodlight > 0.f) {
        int best = 0;
        for (int v = 2; v < 254; v++) {
            const int count = in_up_hist[v - 2] + in_up_hist[v - 1] + in_up_hist[v] + in_up_hist[v + 1] + in_up_hist[v + 2];
            if (count > best) {
                best = count;
                grid_flood = v;
            }
        }
        if (in_up < 50 || best * 5 < in_up)
            grid_flood = (int)min(1.5f * bsp->q3_floodlight, 255.f);
    }
    Cvar_Set("pt_q3_outdoor_flood", va("%d", grid_flood));

    i = 0;
    for (int z = 0; z < nb[2]; z++)
        for (int y = 0; y < nb[1]; y++)
            for (int x = 0; x < nb[0]; x++, i++) {
                const byte *g = et_grid_at(bsp, x, y, z);
                vec3_t d = { 0.f, 0.f, 1.f };
                float k = (where[i] == 1) ? share : 0.f;

                // (four times the compiler's units: it is a few tens at most)
                for (int c = 0; c < 3; c++)
                    fill[0][i * 4 + c] = (byte)min(255.f, bsp->q3_addlight[c] * add_scale * 4.f);
                fill[0][i * 4 + 3] = 255;
                if (!g)
                    continue;
                if (et_grid_light(g)) {
                    et_grid_dir(g, d);
                    if (k > 0.f && grid_flood > 0) {
                        const float peak = (float)et_grid_light(g);
                        vec3_t v;

                        VectorScale(d, peak, v);
                        v[2] -= (float)grid_flood;
                        const float left = VectorLength(v);
                        if (left < 4.f)
                            k = 0.f;
                        else {
                            k *= left / peak;
                            VectorScale(v, 1.f / left, d);
                        }
                    }
                }
                for (int c = 0; c < 3; c++) {
                    fill[1][i * 4 + c] = (byte)min(255.f, k * g[3 + c] * 2.f);
                    fill[2][i * 4 + c] = (byte)max(0.f, min(255.f, d[c] * 127.5f + 127.5f));
                }
                fill[1][i * 4 + 3] = fill[2][i * 4 + 3] = 255;
            }
    // (this point's light is the sun's or the sky's: the third picture's fourth
    // number - asvgf_atrous.comp WHERE THE LIGHTMAP HAS AN EDGE)
    byte *open = Z_Malloc(n * 2), *open_was = open + n;
    for (size_t o = 0; o < n; o++)
        open[o] = (where[o] == 2) ? 255 : 0;
    Z_Free(where);
    Z_Free(sees);

    // points in a wall take what the points next to them have, twice over
    for (int k = 0; k < 3; k++)
        for (int pass = 0; pass < 2; pass++) {
            memcpy(copy, fill[k], n * 4);
            memcpy(open_was, open, n);
            i = 0;
            for (int z = 0; z < nb[2]; z++)
                for (int y = 0; y < nb[1]; y++)
                    for (int x = 0; x < nb[0]; x++, i++) {
                        int sum[3] = { 0 }, sum_open = 0, found = 0;

                        if (copy[i * 4 + 3])
                            continue;
                        for (int s = 0; s < 6; s++) {
                            const int nx = x + next[s][0], ny = y + next[s][1], nz = z + next[s][2];
                            if (nx < 0 || ny < 0 || nz < 0 || nx >= nb[0] || ny >= nb[1] || nz >= nb[2])
                                continue;
                            const byte *o = copy + 4 * ((size_t)nx + (size_t)ny * nb[0] + (size_t)nz * nb[0] * nb[1]);
                            if (!o[3])
                                continue;
                            sum[0] += o[0];
                            sum[1] += o[1];
                            sum[2] += o[2];
                            sum_open += open_was[(size_t)nx + (size_t)ny * nb[0] + (size_t)nz * nb[0] * nb[1]];
                            found++;
                        }
                        if (found) {
                            fill[k][i * 4 + 0] = (byte)(sum[0] / found);
                            fill[k][i * 4 + 1] = (byte)(sum[1] / found);
                            fill[k][i * 4 + 2] = (byte)(sum[2] / found);
                            fill[k][i * 4 + 3] = 255;
                            if (k == 2)
                                open[i] = (byte)(sum_open / found);
                        }
                    }
        }
    Z_Free(copy);

    // the layers side by side (R_RegisterRawImage keeps the pixels)
    static const char *const what[3] = { "amb", "dir", "way" };
    qhandle_t images[3];

    serial++;
    for (int k = 0; k < 3; k++) {
        byte *px = Z_Malloc((size_t)W * H * 4);

        // (nothing known: no light, from above)
        for (size_t p = 0; p < (size_t)W * H; p++) {
            px[p * 4 + 0] = px[p * 4 + 1] = (k == 2) ? 127 : 0;
            px[p * 4 + 2] = (k == 2) ? 255 : 0;
            px[p * 4 + 3] = (k == 2) ? 0 : 255;
        }
        for (int z = 0; z < nb[2]; z++) {
            const int ox = (z % layers_x) * nb[0], oy = (z / layers_x) * nb[1];
            for (int y = 0; y < nb[1]; y++) {
                byte *row = px + 4 * ((size_t)ox + (size_t)(oy + y) * W);
                const byte *from = fill[k] + 4 * ((size_t)y * nb[0] + (size_t)z * nb[0] * nb[1]);
                for (int x = 0; x < nb[0]; x++)
                    if (from[x * 4 + 3]) {
                        memcpy(row + x * 4, from + x * 4, 3);
                        row[x * 4 + 3] = (k == 2) ? open[(size_t)x + (size_t)y * nb[0] + (size_t)z * nb[0] * nb[1]] : 255;
                    }
            }
        }
        Z_Free(fill[k]);
        images[k] = et_fill_image(va("**etfill%s%d**", what[k], serial), W, H, px);
    }
    Z_Free(open);
    R_SetLightGridFill(images, org, size, nb, layers_x);
    et_fill_keep_set(false, 3, org, size, nb, layers_x);
    Com_Printf("Enemy Territory map: its light grid as fill light, %d x %d x %d points in three %d x %d pictures, "
               "%d lit points indoors, %d out; light added to every surface %.0f %.0f %.0f of 64%s\n",
               nb[0], nb[1], nb[2], W, H, indoors, outdoors, bsp->q3_addlight[0], bsp->q3_addlight[1], bsp->q3_addlight[2],
               grid_flood ? va(" (its floodlight, %d in the grid)", grid_flood) : "");
}

/* THE LIGHTMAPS AS FILL LIGHT (2026-12-09, later; pt_q3_bake_fill, vkpt
   q3stages.c, shader asvgf_atrous.comp). The light grid is a point every 128
   units or so, in the air: what a wall or a floor had in the game is in the
   map's lightmaps, and the grid only says it roughly - goldrush's bank yard
   has walls the game shows at 0.45 of full light, lit by fill lights and
   bounced light no grid peak gives back, and radar's barracks floor had to
   be guessed from the points over and under it. So the lightmaps themselves,
   gathered into a volume: for every point of a grid (the light grid's, or
   finer - cl_et_bake_fill times as fine where the map is small enough) and
   each of the six ways a surface can face, the mean lightmap light of the
   surfaces there that face that way. Six pictures, laid out as the light
   grid's are; a picture's alpha says whether any surface was there. The map
   file is read again for it - the loader keeps no lightmap coordinates - and
   the lightmaps from where the game keeps them, maps/<map>/lm_NNNN.tga (all
   sixteen maps), or the file's own. A surface with no lightmap that the
   compiler lit at its corners - the models it built into the map: radar's
   bunks, the trees - goes in by those (the same numbers); the sky and
   surfaces the compiler did not light ("surfaceparm nolightmap") are left
   out.

   HOW FINE (later the same day). At the light grid's own spacing or half of
   it - 64 to 144 units, all the first limit of 1.5M points allowed - a lamp's
   pool of light on a wall is one or two points wide: radar's attic wall, at
   full light beside its lamp in the game, came out at 0.66 of it, and the
   floor between the pools too bright. So up to cl_et_bake_fill times as fine
   (4), while the volume stays under cl_et_bake_fill_points million points
   (8: at most 32MB a picture, six of them) - 32 to 72 units on the sixteen
   maps, about what a lightmap's own texels are. The six ways are gathered
   one at a time, so what is held while a map loads is one way's sums.

   AS FAR AS THE LIT SURFACES GO (2026-12-16). The light grid is only where
   the compiler put it: from the first whole step inside the world, or inside
   the mapper's own "lightgrid" brush, which is kept to where players walk.
   Surfaces past it found nothing here. pirates' road goes down to 348 where
   its grid begins at 384, and everything under 361 - half a point below the
   first - was a dark patch with a toothed edge; its cliffs and sea are
   outside too, 31 in a hundred of all its lit surface, venice's lowest
   floors 9, oasis 2.4, fueldump 1.8. So whole points are added on each side
   until the lit surfaces are inside. The points there were stay where they
   were. The fineness is chosen as before, without them, and may give way by
   half at the most if they take the volume over the limit by more than a
   quarter (pirates: 16 units to 21; no other of the 24 maps); past that they
   are left off, as it was. cl_et_bake_fill_all 0 = never added. */
static cvar_t *cl_et_bake_fill;
static cvar_t *cl_et_bake_fill_points;
static cvar_t *cl_et_bake_fill_all;

static inline int et_rdi(const byte *p)
{
    int v;
    memcpy(&v, p, 4);
    return LittleLong(v);
}

static inline float et_rdf(const byte *p)
{
    float v;
    memcpy(&v, p, 4);
    return LittleFloat(v);
}

// an uncompressed true-colour TGA as RGB, top row first; NULL if it is anything else
static byte *et_read_tga(const char *path, int *w, int *h)
{
    byte *data, *out = NULL;
    const int len = FS_LoadFile(path, (void **)&data);

    if (!data)
        return NULL;
    if (len > 18 && data[2] == 2 && (data[16] == 24 || data[16] == 32)) {
        const int idlen = data[0], step = data[16] / 8;
        const int W = data[12] | (data[13] << 8), H = data[14] | (data[15] << 8);

        if (W > 0 && H > 0 && W <= 4096 && H <= 4096 && (size_t)len >= 18 + idlen + (size_t)W * H * step) {
            const bool top = (data[17] & 0x20) != 0;

            out = Z_Malloc((size_t)W * H * 3);
            for (int y = 0; y < H; y++) {
                const byte *row = data + 18 + idlen + (size_t)(top ? y : H - 1 - y) * W * step;
                byte *to = out + (size_t)y * W * 3;
                for (int x = 0; x < W; x++) {
                    to[x * 3 + 0] = row[x * step + 2];
                    to[x * 3 + 1] = row[x * step + 1];
                    to[x * 3 + 2] = row[x * step + 0];
                }
            }
            *w = W;
            *h = H;
        }
    }
    FS_FreeFile(data);
    return out;
}

typedef struct {
    float   *acc;               // points x (r g b weight), of the way being gathered
    int     way;                // ... which is: +x -x +y -y +z -z
    size_t  n;
    int     nb[3];
    float   org[3], inv[3], step;
    const byte *lm;             // the surface's lightmap, RGB
    int     lm_w, lm_h;
    bool    two_sided;          // the surface's shader is "cull none": its lightmap is its back's too
    vec3_t  shift;              // what puts the surface where it stands: its brush entity's "origin" (cl_et_bake_movers)
    size_t  samples;
} et_bake_t;

/* BOTH SIDES OF A TWO-SIDED SURFACE (cl_et_bake_two_sided, 2026-12-10). The
   game draws a "cull none" surface's one lightmap on both its faces. railgun's
   camouflage net (textures/snow_sd/mesh_c03_snow, a curve facing up) has the
   sky's light in it, and from below, where limbo camera 2 sees it, the game
   shows that bright snow-white net. Gathered only for the way it faces, the
   underside found nothing in the picture for "down" and was lit by the trace
   alone - by what the ground throws back up: grey, and with the HD pack 2.6's
   white camouflage image the whole view went from 0.96 to 0.88 of the game's.
   So such a surface goes into the opposite way's picture as well. 0 = off. */
static cvar_t *cl_et_bake_two_sided;

// one triangle of a lightmapped surface (three drawverts of the file) into the volume
static void et_bake_triangle(et_bake_t *b, const byte *v0, const byte *v1, const byte *v2)
{
    const byte *v[3] = { v0, v1, v2 };
    vec3_t p[3], nm, e1, e2, geo;
    float st[3][2];

    VectorClear(nm);
    for (int i = 0; i < 3; i++) {
        for (int k = 0; k < 3; k++) {
            p[i][k] = et_rdf(v[i] + k * 4) + b->shift[k];
            nm[k] += et_rdf(v[i] + 28 + k * 4);
        }
        st[i][0] = et_rdf(v[i] + 20);
        st[i][1] = et_rdf(v[i] + 24);
    }
    VectorSubtract(p[1], p[0], e1);
    VectorSubtract(p[2], p[0], e2);
    CrossProduct(e1, e2, geo);
    const float area = 0.5f * VectorLength(geo);
    if (area < 0.5f)
        return;
    if (VectorNormalize(nm) < 0.01f)
        return;
    // its share of the way being gathered
    const int axis = b->way / 2;
    const float share = nm[axis] * nm[axis];
    if (share <= 1e-4f || (!b->two_sided && (nm[axis] < 0.f) != ((b->way & 1) != 0)))
        return;

    vec3_t e3;
    VectorSubtract(p[2], p[1], e3);
    const float longest = max(VectorLength(e1), max(VectorLength(e2), VectorLength(e3)));
    // (a quarter of a point's step apart. Held to 64 parts, as it was until 2026-12-17, a
    // triangle over 64 points long left points between its samples with no light known:
    // most of battery's and etl_bergen's lit area is such triangles)
    const int sub = max(1, (int)min(ceilf(longest / b->step), 1024.f));
    const float each = area / (float)(sub * sub);

    for (int i = 0; i < sub; i++)
        for (int j = 0; j < sub - i; j++)
            for (int half = 0; half < 2; half++) {
                if (half && i + j >= sub - 1)
                    break;
                const float u = (i + (half ? 2.f : 1.f) / 3.f) / sub, w = (j + (half ? 2.f : 1.f) / 3.f) / sub, t = 1.f - u - w;
                int g[3];
                bool inside = true;

                for (int k = 0; k < 3; k++) {
                    g[k] = (int)floorf((t * p[0][k] + u * p[1][k] + w * p[2][k] - b->org[k]) * b->inv[k] + 0.5f);
                    if (g[k] < 0 || g[k] >= b->nb[k])
                        inside = false;
                }
                if (!inside)
                    continue;
                byte corner[3];
                const byte *px = corner;
                if (b->lm) {
                    const int x = max(0, min(b->lm_w - 1, (int)((t * st[0][0] + u * st[1][0] + w * st[2][0]) * b->lm_w)));
                    const int y = max(0, min(b->lm_h - 1, (int)((t * st[0][1] + u * st[1][1] + w * st[2][1]) * b->lm_h)));
                    px = b->lm + ((size_t)y * b->lm_w + x) * 3;
                } else {
                    // lit at its corners
                    for (int k = 0; k < 3; k++)
                        corner[k] = (byte)(t * v[0][40 + k] + u * v[1][40 + k] + w * v[2][40 + k] + 0.5f);
                }
                // (the game shows a lightmap four times over and clips it at full by its brightest channel)
                const int peak = max(px[0], max(px[1], px[2]));
                const float scale = (peak > 64 ? 64.f / peak : 1.f) / 64.f;
                const size_t at = (size_t)g[0] + (size_t)g[1] * b->nb[0] + (size_t)g[2] * b->nb[0] * b->nb[1];

                const float wk = share * each;
                float *o = b->acc + at * 4;
                o[0] += px[0] * scale * wk;
                o[1] += px[1] * scale * wk;
                o[2] += px[2] * scale * wk;
                o[3] += wk;
                b->samples++;
            }
}

/* A CURVE WHERE IT IS DRAWN (cl_et_bake_curves, 2026-12-17). A curve went in
   by its control points, as a mesh of them - what the map file keeps of it.
   The game draws something else: each 3 x 3 piece of the net as the curved
   sheet through it (common bsp_q3.c tessellate_patch, as ET's own renderer),
   and the two can be far apart. et_mor's balcony ledge has corner pieces of
   textures/morocco/wall_orange (surfaces 628, 631, 634) whose nine points are
   seven on one corner and two others: the mesh of them is eight triangles of
   no area, so not one of the 4270 square units of ledge each draws went in;
   and the 8-unit strip of tobruk_wall_base7 along their rim (639, 630, 633)
   is drawn up to 40 units - two points of the volume - from its net, whose
   middle row is the corner the arc rounds off. Where nothing was gathered
   the trace alone lit the ledge, at 1.21 of the game's light against 0.88
   where the faces beside it had put their light in, with a hard step
   between. Of the 7278 lit curves on the 24 maps, 1490 had less than half
   of what they draw in their mesh (warbell 332, et_mor 297, goldrush 234,
   venice 163), and all the meshes together are 14 in a hundred larger than
   their curves: a mesh stands off a bent curve by half of how far its
   middle points stray.

   So each piece is cut as the renderer cuts it: into steps that keep the
   cut within a unit of the curve (a span whose middle point is d from
   halfway between its ends needs sqrt(d / 2) steps for that: bsp_q3.c
   span_steps), at most 16 a span, and every point of the cut is the curve's
   own - where it is, its place in the lightmap, its normal and its corner
   light, weighed as the game weighs them. Those triangles go in as a face's
   do, with all a face's rules (et_bake_triangle). The bounds of the lit
   surfaces (CL_ETBakeFill) stay those of the control points: a curve lies
   inside its net's. 0 = the control points, as before. */
static cvar_t *cl_et_bake_curves;

#define ET_BAKE_CURVE_STEPS     16      // the most a span is cut into
#define ET_BAKE_CURVE_ERROR     1.f     // how far, in units, the cut may stray from the curve

static inline void et_wrf(byte *p, float v)
{
    v = LittleFloat(v);
    memcpy(p, &v, 4);
}

// how far the middle one of three control points (a span of a curve) is from halfway between the other two
static float et_curve_bend(const byte *a, const byte *b, const byte *c)
{
    vec3_t d;

    for (int k = 0; k < 3; k++)
        d[k] = et_rdf(b + k * 4) - 0.5f * (et_rdf(a + k * 4) + et_rdf(c + k * 4));
    return VectorLength(d);
}

// the steps a span is cut into: the curve's own bend off its chord is half the middle point's
static int et_curve_steps(float bend)
{
    const float n = ceilf(sqrtf(max(bend, 0.f) * (0.5f / ET_BAKE_CURVE_ERROR)));

    return n < 1.f ? 1 : n >= (float)ET_BAKE_CURVE_STEPS ? ET_BAKE_CURVE_STEPS : (int)n;
}

/* One 3 x 3 piece of a curve, its first control point at `piece` and its
   rows `row` bytes apart, cut as it is drawn and gathered: the points of the
   cut are written as drawverts of the file (44 bytes: xyz, st, lightmap st,
   normal, colour), so that et_bake_triangle reads them as it reads a face's. */
static void et_bake_curve_piece(et_bake_t *b, const byte *piece, size_t row)
{
    byte grid[(ET_BAKE_CURVE_STEPS + 1) * (ET_BAKE_CURVE_STEPS + 1) * 44];
    float bend_u = 0.f, bend_v = 0.f;

    // (how finely is decided by the bend of the three rows one way and of the three columns the other)
    for (int i = 0; i < 3; i++) {
        const float u = et_curve_bend(piece + i * row, piece + i * row + 44, piece + i * row + 88);
        const float v = et_curve_bend(piece + i * 44, piece + i * 44 + row, piece + i * 44 + 2 * row);

        bend_u = max(bend_u, u);
        bend_v = max(bend_v, v);
    }
    const int nu = et_curve_steps(bend_u), nv = et_curve_steps(bend_v);
    const size_t down = (size_t)(nu + 1) * 44;

    for (int r = 0; r <= nv; r++) {
        const float t = (float)r / nv, wv[3] = { (1.f - t) * (1.f - t), 2.f * t * (1.f - t), t * t };

        for (int c = 0; c <= nu; c++) {
            const float s = (float)c / nu, wu[3] = { (1.f - s) * (1.f - s), 2.f * s * (1.f - s), s * s };
            float f[10] = { 0.f }, colour[4] = { 0.f };
            byte *out = grid + r * down + (size_t)c * 44;

            // the biquadratic Bezier of all ten numbers and the colour (the game's LerpDrawVert, all at once)
            for (int i = 0; i < 3; i++)
                for (int j = 0; j < 3; j++) {
                    const byte *cp = piece + i * row + j * 44;
                    const float w = wv[i] * wu[j];

                    for (int k = 0; k < 10; k++)
                        f[k] += w * et_rdf(cp + k * 4);
                    for (int k = 0; k < 4; k++)
                        colour[k] += w * cp[40 + k];
                }
            VectorNormalize(f + 7);
            for (int k = 0; k < 10; k++)
                et_wrf(out + k * 4, f[k]);
            for (int k = 0; k < 4; k++)
                out[40 + k] = (byte)(colour[k] + 0.5f);
        }
    }
    for (int r = 0; r < nv; r++)
        for (int c = 0; c < nu; c++) {
            const byte *q = grid + r * down + (size_t)c * 44;

            et_bake_triangle(b, q, q + 44, q + down);
            et_bake_triangle(b, q + 44, q + down + 44, q + down);
        }
}

#define ET_BAKE_MAX_LIGHTMAPS 256

// a surface of the file (104 bytes) with the compiler's light on it: 1 a flat face, 2 a curve, 3 triangles
static bool et_bake_lit(const byte *sf, const byte *shaders, int num_shaders, int num_verts)
{
    const int shader = et_rdi(sf), type = et_rdi(sf + 8), first_vert = et_rdi(sf + 12), nverts = et_rdi(sf + 16);

    if (type < 1 || type > 3 || et_rdi(sf + 28) >= ET_BAKE_MAX_LIGHTMAPS)
        return false;
    if (shader < 0 || shader >= num_shaders
        || (et_rdi(shaders + (size_t)shader * 72 + 64) & (Q3_SURF_SKY | Q3_SURF_NODRAW | Q3_SURF_NOLIGHTMAP)))
        return false;
    return first_vert >= 0 && nverts >= 3 && nverts <= num_verts && first_vert <= num_verts - nverts;
}

/* The volume's points at f to a step of the light grid, with the whole points
   added that bring lo..hi inside (none if lo is NULL); false if that is more
   than `most` points or than a picture holds. */
static bool et_bake_size(et_bake_t *b, const bsp_t *bsp, int f, const float *lo, const float *hi, double most, int *layers_x, int *W, int *H)
{
    double n = 1.0;

    for (int k = 0; k < 3; k++) {
        // (a fifth of a step off the light grid's points, and one more to cover the far
        // side: a floor or a wall built on the mapper's grid is then nowhere midway
        // between two points, where a hair's difference would put it with either)
        double points = (bsp->q3_lightgrid_bounds[k] - 1) * f + 2, before = 0.0;

        b->inv[k] = (float)f / max(bsp->q3_lightgrid_size[k], 1.f);
        b->org[k] = bsp->q3_lightgrid_origin[k] - 0.2f / b->inv[k];
        if (lo) {
            before = max(0.0, -floor((lo[k] - b->org[k]) * b->inv[k] + 0.5));
            points += before + max(0.0, floor((hi[k] - b->org[k]) * b->inv[k] + 0.5) - points + 1.0);
        }
        if (points > 8192.0)
            return false;
        b->org[k] -= (float)before / b->inv[k];
        b->nb[k] = (int)points;
        n *= points;
    }
    if (n < 1.0 || n > most)
        return false;
    b->n = (size_t)b->nb[0] * b->nb[1] * b->nb[2];
    *layers_x = max(1, (int)ceilf(sqrtf((float)b->nb[2])));
    *W = *layers_x * b->nb[0];
    *H = (b->nb[2] + *layers_x - 1) / *layers_x * b->nb[1];
    return *W <= 8192 && *H <= 8192;
}

/* THE BRUSH MOVERS WHERE THEY STAND (2026-12-17; cl_et_bake_movers, the
   review's finding 3). etl_adlernest's GEFAHR double door is two script_movers,
   brush models *59 and *75, whose entities stand at "origin" 1136 -3176 32 and
   1136 -3160 32. The compiler keeps a brush entity that has an origin about
   that origin - *59's surfaces are in the file at -80..-8, -156..8, -212..12 -
   and the game draws the model at its entity's place. The gathering took
   every surface where the file keeps it, so the door's lightmap (dark: about
   0.3 to 0.45 of full light, the walls round it near full) went into the volume
   beside the world's origin, where there is no door, and at the door the
   volume knew nothing: under a fiftieth known (q3_compose.glsl), so no least
   and no most light, and the door was lit by the trace alone, as brightly as
   the walls - 52 46 40 where the game shows 36 32 28, +44%. Brush entities
   get no model light either (etl.c etl_model_light), so nothing else held it.
   So a surface of model N > 0 is gathered at its place in the file plus the
   "origin" of the entity whose "model" is "*N". That is what the compiler did
   before it lit them (q3map2 light.c SetEntityOrigins: the origin added to
   the model's vertices, the angles not), so the light goes back where it was
   made. A model no entity names is never drawn, and is left out (none on the
   24 maps). Surfaces moved: 303 on adlernest, 704 on goldrush, 3340 on
   fueldump (2544 of them its bridges, built, destroyed and the last man
   standing's copies, all at one place), none on etl_ice or et_village,
   whose brush entities have no origin. Their light no longer stretches the
   volume toward the world's origin either: fueldump's goes from 350 x 250 x 108
   points to 350 x 236 x 96, oasis', radar's, pirates' and erdenberg's a
   little less; no map's spacing changes, and the points that stay are where
   they were.
   NOT DONE: a mover away from where it starts - an open door, a lift at the
   top, a truck that has driven off - keeps its starting light in the volume
   and finds what the world has where it went; and the world's surfaces in a
   cell with a mover's place share its light. The lightmap read per surface
   (the review's plan, entry 17) ends both. A mover the map turns when it
   spawns ("angles" on a script_mover or a pendulum; a door's "angle" is only
   the way it opens) goes in unturned, as the compiler lit it: pirates' buoy
   (a pendulum, "angles" 2 10 0) is the only one with lit surfaces.
     0  where the file keeps them, as before
     1  at their entities' places (the default)
     2  the same, and what the game does not draw when the map starts left
        out (et_bake_drawn_at_start): a constructible not yet built, the
        stages kept for one, a script_mover waiting for its script. 1 gathers
        them where they will stand, as the light of a constructible without an
        origin always was (etl_ice's guard tower), so the world's surfaces in
        their cells share it while nothing stands there yet; 2 leaves them to
        the trace alone once built. 2144 surfaces on fueldump, 408 on
        goldrush, 387 on venice, 171 on etl_ice. (What a map's script
        removes when it starts is not known here: fueldump's last man
        standing bridges stay in at 2.)
   Read when the map loads. */
static cvar_t *cl_et_bake_movers;

typedef struct {
    vec3_t  shift;              // its brush entity's "origin": added to the surface's vertices
    bool    left_out;           // not gathered: its model is named by no entity, or not drawn yet (2)
} et_bake_place_t;

// would Enemy Territory's game draw brush entity (ent) when the map starts? (etlegacy src/game)
static bool et_bake_drawn_at_start(const entkeys_t *ent)
{
    // a constructible's stage, kept for it and never drawn itself (g_mover.c SP_func_brushmodel)
    if (!strcmp(ent->classname, "func_brushmodel"))
        return false;
    // no model until it is built, unless spawnflag 1, CONSTRUCTIBLE_START_BUILT (g_mover.c SP_func_constructible)
    if (!strcmp(ent->classname, "func_constructible"))
        return (ent->spawnflags & 1) != 0;
    // spawnflag 1, TRIGGERSPAWN: unlinked until its script spawns it (g_script.c SP_script_mover)
    if (!strcmp(ent->classname, "script_mover"))
        return !(ent->spawnflags & 1);
    return true;
}

// where each surface of the file is gathered (lump 7, the models: 40 bytes, first surface at 24, count at 28)
static void et_bake_place_models(const bsp_t *bsp, const byte *file, const int *ofs, const int *len, int num_surfaces,
                                 et_bake_place_t *place)
{
    const int num_models = len[7] / 40;
    const char *data;
    entkeys_t ent;

    if (cl_et_bake_movers->integer <= 0 || !bsp->entitystring)
        return;
    // a model's surfaces are left out until an entity names it
    for (int m = 1; m < num_models; m++) {
        const int first = et_rdi(file + ofs[7] + (size_t)m * 40 + 24), count = et_rdi(file + ofs[7] + (size_t)m * 40 + 28);

        if (first < 0 || count < 0 || first > num_surfaces - count)
            continue;
        for (int s = first; s < first + count; s++)
            place[s].left_out = true;
    }
    // (an entity naming a model another already named moves it again, as the compiler's did)
    data = bsp->entitystring;
    while (CL_ParseEntityBlock(&data, &ent)) {
        const int m = ent.model[0] == '*' ? atoi(ent.model + 1) : 0;

        if (m <= 0 || m >= num_models)
            continue;
        const int first = et_rdi(file + ofs[7] + (size_t)m * 40 + 24), count = et_rdi(file + ofs[7] + (size_t)m * 40 + 28);
        const bool left_out = cl_et_bake_movers->integer >= 2 && !et_bake_drawn_at_start(&ent);

        if (first < 0 || count < 0 || first > num_surfaces - count)
            continue;
        for (int s = first; s < first + count; s++) {
            if (ent.has_origin)
                VectorCopy(ent.origin, place[s].shift);
            else
                VectorClear(place[s].shift);
            place[s].left_out = left_out;
        }
    }
}

/* One way of CL_ETBakeFill's six: every lit surface gathered into sums of its
   own, then made its picture. Reads the file and the lightmaps only, so the six
   can run at once (cl_et_load_threads). */
typedef struct {
    const et_bake_t     *b;             // the volume; each way gathers into its own copy
    const byte          *file;
    const int           *ofs;
    int                 num_shaders, num_verts, num_indexes, num_surfaces;
    const et_bake_place_t *place;
    const byte          **lms;
    const int           *lm_w, *lm_h;
    const bool          *two_sided_shader;
    int                 num_two_sided;
    bool                own_out;
    const bool          *own_skip;      // own_out: the surface lit at its own corners, left out (found on the main thread)
    float               least;
    int                 layers_x, W, H;
    struct {
        float           *acc;           // the way's sums, made by the caller (the zone is the main thread's)
        byte            *px;            // the way's picture, likewise; et_fill_image takes it
        size_t          known, samples;
        int             used, corners, curves;
    } way[6];
} et_bake_job_t;

static void et_bake_way(void *ctx, int d)
{
    et_bake_job_t *j = ctx;
    const byte *file = j->file;
    const int *ofs = j->ofs;
    et_bake_t b = *j->b;
    int used = 0, corners = 0, curves = 0;
    size_t known = 0;

    b.way = d;
    b.samples = 0;
    b.acc = j->way[d].acc;
    memset(b.acc, 0, b.n * 4 * sizeof(float));
    for (int s = 0; s < j->num_surfaces; s++) {
        const byte *sf = file + ofs[13] + (size_t)s * 104;
        const int shader = et_rdi(sf), type = et_rdi(sf + 8);
        const int first_vert = et_rdi(sf + 12), nverts = et_rdi(sf + 16), first_index = et_rdi(sf + 20), nindexes = et_rdi(sf + 24);
        const int lm = et_rdi(sf + 28);

        if (!et_bake_lit(sf, file + ofs[1], j->num_shaders, j->num_verts) || j->place[s].left_out)
            continue;

        if (lm < 0) {
            // (as bsp_q3.c chooses them: flat faces and triangle models, not curves or foliage)
            if (j->own_out && j->own_skip[s])
                continue;
            b.lm = NULL;
            corners++;
        } else {
            if (!j->lms[lm])
                continue;
            b.lm = j->lms[lm];
            b.lm_w = j->lm_w[lm];
            b.lm_h = j->lm_h[lm];
        }

        b.two_sided = shader < j->num_two_sided && j->two_sided_shader[shader];
        VectorCopy(j->place[s].shift, b.shift);
        const byte *verts = file + ofs[10] + (size_t)first_vert * 44;
        if (type == 2) {
            const int pw = et_rdi(sf + 96), ph = et_rdi(sf + 100);
            if (pw < 2 || ph < 2 || (int64_t)pw * ph > nverts)
                continue;
            if (cl_et_bake_curves->integer && pw >= 3 && ph >= 3 && (pw & 1) && (ph & 1)) {
                // a curve: where it is drawn, three by three control points at a time
                for (int y = 0; y + 2 < ph; y += 2)
                    for (int x = 0; x + 2 < pw; x += 2)
                        et_bake_curve_piece(&b, verts + ((size_t)y * pw + x) * 44, (size_t)pw * 44);
                curves++;
            } else {
                // a curve by its control points, as a mesh (cl_et_bake_curves 0, or a net the game does not draw)
                for (int y = 0; y + 1 < ph; y++)
                    for (int x = 0; x + 1 < pw; x++) {
                        const byte *q = verts + (size_t)(y * pw + x) * 44;
                        et_bake_triangle(&b, q, q + 44, q + (size_t)pw * 44);
                        et_bake_triangle(&b, q + 44, q + (size_t)(pw + 1) * 44, q + (size_t)pw * 44);
                    }
            }
        } else {
            if (first_index < 0 || nindexes < 3 || first_index > j->num_indexes - nindexes)
                continue;
            const byte *idx = file + ofs[11] + (size_t)first_index * 4;
            for (int t = 0; t + 2 < nindexes; t += 3) {
                const int i0 = et_rdi(idx + t * 4), i1 = et_rdi(idx + t * 4 + 4), i2 = et_rdi(idx + t * 4 + 8);
                if (i0 < 0 || i1 < 0 || i2 < 0 || i0 >= nverts || i1 >= nverts || i2 >= nverts)
                    continue;
                et_bake_triangle(&b, verts + (size_t)i0 * 44, verts + (size_t)i1 * 44, verts + (size_t)i2 * 44);
            }
        }
        used++;
    }

    const int W = j->W, H = j->H;
    byte *px = j->way[d].px;

    memset(px, 0, (size_t)W * H * 4);
    for (int z = 0; z < b.nb[2]; z++) {
        const int ox = (z % j->layers_x) * b.nb[0], oy = (z / j->layers_x) * b.nb[1];
        for (int y = 0; y < b.nb[1]; y++) {
            byte *row = px + 4 * ((size_t)ox + (size_t)(oy + y) * W);
            const float *from = b.acc + ((size_t)y * b.nb[0] + (size_t)z * b.nb[0] * b.nb[1]) * 4;
            for (int x = 0; x < b.nb[0]; x++) {
                if (from[x * 4 + 3] <= j->least)
                    continue;
                for (int c = 0; c < 3; c++)
                    row[x * 4 + c] = (byte)max(0.f, min(255.f, from[x * 4 + c] / from[x * 4 + 3] * 255.f + 0.5f));
                row[x * 4 + 3] = 255;
                known++;
            }
        }
    }
    j->way[d].known = known;
    j->way[d].samples = b.samples;
    j->way[d].used = used;
    j->way[d].corners = corners;
    j->way[d].curves = curves;
}

static void CL_ETBakeFill(const bsp_t *bsp)
{
    static int serial;
    et_bake_t b;
    int layers_x = 1, W = 0, H = 0;
    byte *file = NULL, *lms[ET_BAKE_MAX_LIGHTMAPS] = { NULL };
    int lm_w[ET_BAKE_MAX_LIGHTMAPS] = { 0 }, lm_h[ET_BAKE_MAX_LIGHTMAPS] = { 0 };
    bool lm_tried[ET_BAKE_MAX_LIGHTMAPS] = { false };

    R_SetLightBakeFill(NULL, NULL, NULL, NULL, 0);
    if (!cl_et_bake_fill) {
        cl_et_bake_fill = Cvar_Get("cl_et_bake_fill", "4", 0);
        cl_et_bake_fill_points = Cvar_Get("cl_et_bake_fill_points", "8", 0);
        cl_et_bake_fill_all = Cvar_Get("cl_et_bake_fill_all", "1", 0);
        cl_et_bake_two_sided = Cvar_Get("cl_et_bake_two_sided", "1", 0);
        cl_et_bake_movers = Cvar_Get("cl_et_bake_movers", "1", 0);
        cl_et_bake_curves = Cvar_Get("cl_et_bake_curves", "1", 0);
    }
    // the shaders of the file that are drawn on both faces (looked up once, not six times)
    bool two_sided_shader[4096] = { false };
    if (cl_et_bake_fill->integer <= 0)
        return;
    const size_t most = (size_t)(max(0.25f, min(cl_et_bake_fill_points->value, 32.f)) * 1e6f);

    const int filelen = FS_LoadFile(bsp->name, (void **)&file);
    if (!file)
        return;

    int ofs[17], len[17];
    bool ok = filelen >= 8 + 17 * 8;
    for (int i = 0; ok && i < 17; i++) {
        ofs[i] = et_rdi(file + 8 + i * 8);
        len[i] = et_rdi(file + 12 + i * 8);
        if (ofs[i] < 0 || len[i] < 0 || (size_t)ofs[i] + (size_t)len[i] > (size_t)filelen)
            ok = false;
    }
    if (!ok) {
        FS_FreeFile(file);
        return;
    }
    // lumps: 1 shaders (72 bytes), 7 models (40), 10 vertices (44), 11 indexes (4), 13 surfaces (104), 14 lightmaps (128 x 128 x 3)
    const int num_shaders = len[1] / 72, num_verts = len[10] / 44, num_indexes = len[11] / 4, num_surfaces = len[13] / 104;
    const int internal = len[14] / (128 * 128 * 3);

    // the brush models where their entities stand (cl_et_bake_movers)
    et_bake_place_t *place = Z_Mallocz((size_t)num_surfaces * sizeof(*place));
    et_bake_place_models(bsp, file, ofs, len, num_surfaces, place);
    int placed = 0, left = 0;

    // where the lit surfaces are
    vec3_t lo = { FLT_MAX, FLT_MAX, FLT_MAX }, hi = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
    for (int s = 0; s < num_surfaces; s++) {
        const byte *sf = file + ofs[13] + (size_t)s * 104;

        if (!et_bake_lit(sf, file + ofs[1], num_shaders, num_verts))
            continue;
        if (place[s].left_out) {
            left++;
            continue;
        }
        if (place[s].shift[0] || place[s].shift[1] || place[s].shift[2])
            placed++;
        const byte *v = file + ofs[10] + (size_t)et_rdi(sf + 12) * 44;
        for (int i = et_rdi(sf + 16); i > 0; i--, v += 44)
            for (int k = 0; k < 3; k++) {
                const float at = et_rdf(v + k * 4) + place[s].shift[k];

                if (fabsf(at) < 131072.f) { // (a number, and in a map)
                    lo[k] = min(lo[k], at);
                    hi[k] = max(hi[k], at);
                }
            }
    }

    // as fine as asked, while it is small enough ...
    memset(&b, 0, sizeof(b));
    int fine = max(1, min(cl_et_bake_fill->integer, 8));
    while (fine && !et_bake_size(&b, bsp, fine, NULL, NULL, (double)most, &layers_x, &W, &H))
        fine--;
    if (!fine) {
        Z_Free(place);
        FS_FreeFile(file);
        return;
    }
    // ... and with all the lit surfaces in it
    if (cl_et_bake_fill_all->integer && lo[0] <= hi[0] && lo[1] <= hi[1] && lo[2] <= hi[2]) {
        int f = fine;

        while (f * 2 >= fine && !et_bake_size(&b, bsp, f, lo, hi, most * 1.25, &layers_x, &W, &H))
            f--;
        if (f * 2 < fine)
            et_bake_size(&b, bsp, fine, NULL, NULL, (double)most, &layers_x, &W, &H);
    }
    b.step = 0.25f / max(b.inv[0], max(b.inv[1], b.inv[2]));

    if (cl_et_bake_two_sided->integer)
        for (int i = 0; i < num_shaders && i < (int)q_countof(two_sided_shader); i++) {
            char name[65];
            memcpy(name, file + ofs[1] + (size_t)i * 72, 64);
            name[64] = 0;
            const q3shader_t *sh = Q3Shader_Find(name);
            two_sided_shader[i] = sh && sh->cull == Q3CULL_NONE;
        }
    /* A CUT-OUT WITH A LIGHT OF ITS OWN, LEFT OUT (cl_et_bake_own, 2026-12-17; 0 =
       gathered as before). The renderer can light such a surface by its own
       corners' light (common bsp_q3.c A CUT-OUT'S OWN LIGHT, pt_q3_own_light), and
       then it needs none of this - but gathered here it is still mixed into the
       light of what faces its way in its cell: etl_beach's leaves
       (leaves_temperate1, 0.24 to 0.53 of full light) into the grassy rock under
       them (0.53 to 0.86). 1 = not gathered, for trying with pt_q3_own_light 1. */
    const bool own_out = Cvar_Get("cl_et_bake_own", "0", 0)->integer && Cvar_Get("map_et_own_light", "1", 0)->integer;
    char base[MAX_QPATH];
    Q_strlcpy(base, bsp->name, sizeof(base));
    char *dot = strrchr(base, '.');
    if (dot)
        *dot = 0;
    // (an Enemy Territory map's file is renamed as its pak loads, maps/<x>.bsp to
    // maps/et/<x>.bsp - common files.c; its lightmaps' folder is not)
    if (!Q_strncasecmp(base, "maps/et/", 8))
        memmove(base + 5, base + 8, strlen(base + 8) + 1);

    int used = 0, pictures = 0, corners = 0, curves = 0;
    // the layers side by side, as the light grid's are; a way with a fiftieth of a cell's face of surface counts
    const float least = 0.02f / (b.inv[0] * b.inv[1]);
    qhandle_t images[6];
    size_t known = 0;

    // the lightmaps of the lit surfaces, all read before the ways are gathered (the
    // same ones the first way read as it came to them)
    for (int s = 0; s < num_surfaces; s++) {
        const byte *sf = file + ofs[13] + (size_t)s * 104;
        const int lm = et_rdi(sf + 28);

        if (!et_bake_lit(sf, file + ofs[1], num_shaders, num_verts) || place[s].left_out || lm < 0 || lm_tried[lm])
            continue;
        lm_tried[lm] = true;
        if (lm < internal) {
            lms[lm] = Z_Malloc(128 * 128 * 3);
            memcpy(lms[lm], file + ofs[14] + (size_t)lm * 128 * 128 * 3, 128 * 128 * 3);
            lm_w[lm] = lm_h[lm] = 128;
        } else {
            lms[lm] = et_read_tga(va("%s/lm_%04d.tga", base, lm), &lm_w[lm], &lm_h[lm]);
        }
        if (lms[lm])
            pictures++;
    }

    et_bake_job_t job = {
        .b = &b, .file = file, .ofs = ofs, .num_shaders = num_shaders, .num_verts = num_verts, .num_indexes = num_indexes,
        .num_surfaces = num_surfaces, .place = place, .lms = (const byte **)lms, .lm_w = lm_w, .lm_h = lm_h,
        .two_sided_shader = two_sided_shader, .num_two_sided = (int)q_countof(two_sided_shader), .own_out = own_out,
        .least = least, .layers_x = layers_x, .W = W, .H = H
    };
    /* cl_et_bake_own: which surfaces are lit at their own corners, found here
       (Q3Shader_Find and the cvars are the main thread's) for every way - the
       six used to stay on one thread on such a map (load35, 2026-12-23) */
    bool *own_skip = NULL;
    if (own_out) {
        own_skip = Z_Mallocz(num_surfaces ? num_surfaces : 1);
        for (int s = 0; s < num_surfaces; s++) {
            const byte *sf = file + ofs[13] + (size_t)s * 104;
            const int shader = et_rdi(sf), type = et_rdi(sf + 8), lm = et_rdi(sf + 28);
            // (as bsp_q3.c chooses them: flat faces and triangle models, not curves or foliage)
            if (lm >= 0 || (type != 1 && type != 3) || shader < 0 || shader >= num_shaders)
                continue;
            if (!et_bake_lit(sf, file + ofs[1], num_shaders, num_verts) || place[s].left_out)
                continue;
            char name[65];
            memcpy(name, file + ofs[1] + (size_t)shader * 72, 64);
            name[64] = 0;
            own_skip[s] = BSP_Q3_OwnLight(Q3Shader_Find(name), lm);
        }
    }
    job.own_skip = own_skip;
    const bool threaded = et_load_threads() > 1;
    for (int d = 0; d < 6; d++) {
        // (one way at a time: one set of sums, as before)
        job.way[d].acc = (threaded || !d) ? Z_Malloc(b.n * 4 * sizeof(float)) : job.way[0].acc;
        job.way[d].px = Z_Malloc((size_t)W * H * 4);
    }
    if (threaded)
        et_parallel_for(6, et_bake_way, &job);
    else
        for (int d = 0; d < 6; d++)
            et_bake_way(&job, d);

    serial++;
    b.samples = 0;
    for (int d = 0; d < 6; d++) {
        if (threaded || !d)
            Z_Free(job.way[d].acc);
        b.samples += job.way[d].samples;
        known += job.way[d].known;
        images[d] = et_fill_image(va("**etbake%d_%d**", d, serial), W, H, job.way[d].px);
    }
    used = job.way[0].used;
    corners = job.way[0].corners;
    curves = job.way[0].curves;
    Z_Free(own_skip);
    Z_Free(place);
    FS_FreeFile(file);
    for (int i = 0; i < ET_BAKE_MAX_LIGHTMAPS; i++)
        if (lms[i])
            Z_Free(lms[i]);

    float spacing[3];
    for (int k = 0; k < 3; k++)
        spacing[k] = 1.f / b.inv[k];
    R_SetLightBakeFill(images, b.org, spacing, b.nb, layers_x);
    et_fill_keep_set(true, 6, b.org, spacing, b.nb, layers_x);
    Com_Printf("Enemy Territory map: its lightmaps as fill light, %d surfaces of %d lightmaps and %d lit at their corners "
               "(%d curves where they are drawn), %u places sampled, into %d x %d x %d points %.0f apart, six %d x %d pictures, "
               "%u point-ways known\n",
               used - corners, pictures, corners, curves, (unsigned)b.samples, b.nb[0], b.nb[1], b.nb[2], spacing[0], W, H,
               (unsigned)known);
    if (cl_et_bake_movers->integer > 0)
        Com_Printf("Enemy Territory map: brush models' lightmaps where their entities stand (cl_et_bake_movers %d), %d lit surfaces "
                   "moved there, %d left out\n", cl_et_bake_movers->integer, placed, left);
}

static void CL_ETGridLamps(void)
{
    const bsp_t *bsp = cl.bsp;

    et_num_grid_lamps = 0;
    // what the open ground gets, for the renderer's sun and sky (below): none known yet
    Cvar_Set("pt_q3_outdoor", "0");
    Cvar_Set("pt_q3_outdoor_sun", "0");
    Cvar_Set("pt_q3_outdoor_sky", "0");
    Cvar_Set("pt_q3_outdoor_sky_rgb", "");
    Cvar_Set("pt_q3_outdoor_flood", "0");
    R_SetLightGridFill(NULL, NULL, NULL, NULL, 0);
    R_SetLightBakeFill(NULL, NULL, NULL, NULL, 0);
    et_fill_keep_free();
    if (!bsp || !bsp->et || !bsp->q3_lightgrid)
        return;
    CL_ETGridFill(bsp);
    CL_ETBakeFill(bsp);

    const int *nb = bsp->q3_lightgrid_bounds;
    const float *org = bsp->q3_lightgrid_origin, *size = bsp->q3_lightgrid_size;
    const int vmin = max(1, cl_et_grid_lamp_min->integer);

    // the light the open ground gets: the directed light of points whose light
    // comes from the sky, three quarters of the way up them (one in 18 looked at)
    int hist[256] = { 0 }, open_points = 0, outdoor = 0;
    for (int z = 0; z < nb[2]; z += 2)
        for (int y = 0; y < nb[1]; y += 3)
            for (int x = 0; x < nb[0]; x += 3) {
                const byte *g = et_grid_at(bsp, x, y, z);
                vec3_t p, d;

                if (!g || !et_grid_light(g))
                    continue;
                VectorSet(p, org[0] + x * size[0], org[1] + y * size[1], org[2] + z * size[2]);
                et_grid_dir(g, d);
                if (et_ray_sky(p, d)) {
                    hist[et_grid_light(g)]++;
                    open_points++;
                }
            }
    for (int v = 0, acc = 0; v < 256 && open_points; v++) {
        acc += hist[v];
        if (acc * 4 >= open_points * 3) {
            outdoor = v;
            break;
        }
    }
    /* THE BAKE'S OWN MEASURE OF THE SUN AND SKY (2026-12-09). A grid point's
       directed light is in the compiler's units, 64 = full light: on the
       game's own maps it is the sun and the sky's light added as vectors,
       to within a few in a hundred of what their sky shaders say (goldrush
       81 against 81, railgun 109 against 109, battery 98 against 100). The
       remade etl_ maps were lit with more than their shaders say - etl_base
       43 against 6, etl_adlernest 56 against 19, etl_warbell 48 against 25 -
       and came out far too dark. The renderer scales its sun and sky to this
       (q3stages.c q3_outdoor_gain, pt_q3_outdoor_match). */
    Cvar_Set("pt_q3_outdoor", va("%d", outdoor));

    /* ... AND OF EACH ALONE. The sum does not say how the light is shared
       between the sun and the sky, which is what makes a shadow light or
       heavy. So the same points again, those with open sky straight above
       them, in two lots: the ones the sun reaches (a ray toward the sun of
       the map's sky shader finds sky) and the ones it does not, whose
       directed light is the sky's alone. Three quarters of the way up each
       lot, as above. The renderer takes the sky's light from the second and
       works the sun out of the first (q3stages.c, pt_q3_outdoor_match 2). */
    int sun_units = 0, sky_units = 0, sun_points = 0, sky_points = 0;
    // (the way to the sun)
    vec3_t sun_dir = { 0.f, 0.f, 1.f };
    bool have_sun = false;
    {
        static const vec3_t up = { 0.f, 0.f, 1.f };

        for (int i = 0; i < bsp->numtexinfo && !have_sun; i++) {
            if (!(bsp->texinfo[i].c.flags & SURF_SKY))
                continue;
            const q3shader_t *sky = Q3Shader_Find(bsp->texinfo[i].name);
            if (!sky)
                sky = Q3Shader_Find(va("textures/%s", bsp->texinfo[i].name));
            if (sky && sky->has_sun && sky->sun_intensity > 0.f) {
                const float e = sky->sun_elevation * (float)M_PI / 180.f, a = sky->sun_degrees * (float)M_PI / 180.f;
                VectorSet(sun_dir, cosf(e) * cosf(a), cosf(e) * sinf(a), sinf(e));
                have_sun = true;
            }
        }

        // (a point out of the sun counts only if its light comes from nearly
        // straight above, as a whole sky's does: goldrush's yards are full of
        // lamps, whose light comes from the side, and its sky measured 75
        // where its shader, and the game's picture, say 44)
        int hist_sun[256] = { 0 }, hist_sky[256] = { 0 };
        // (and the colour of the sky's light: those points' directed light)
        double sky_rgb[3] = { 0.0, 0.0, 0.0 };
        // (cl_et_grid_debug: the ambient light of each lot)
        int amb_sun[256] = { 0 }, amb_sky[256] = { 0 };
        for (int z = 0; z < nb[2]; z++)
            for (int y = 0; y < nb[1]; y += 2)
                for (int x = 0; x < nb[0]; x += 2) {
                    const byte *g = et_grid_at(bsp, x, y, z);
                    vec3_t p, d;

                    if (!g || !et_grid_light(g))
                        continue;
                    VectorSet(p, org[0] + x * size[0], org[1] + y * size[1], org[2] + z * size[2]);
                    if (!et_ray_sky(p, up))
                        continue;
                    et_grid_dir(g, d);
                    if (have_sun && et_ray_sky(p, sun_dir)) {
                        hist_sun[et_grid_light(g)]++;
                        amb_sun[max(g[0], max(g[1], g[2]))]++;
                        sun_points++;
                    } else if (d[2] > 0.85f) {
                        hist_sky[et_grid_light(g)]++;
                        amb_sky[max(g[0], max(g[1], g[2]))]++;
                        sky_points++;
                        for (int k = 0; k < 3; k++)
                            sky_rgb[k] += g[3 + k] / (double)et_grid_light(g);
                    }
                }
        for (int v = 0, acc = 0; v < 256 && sun_points; v++) {
            acc += hist_sun[v];
            if (acc * 4 >= sun_points * 3) {
                sun_units = v;
                break;
            }
        }
        for (int v = 0, acc = 0; v < 256 && sky_points; v++) {
            acc += hist_sky[v];
            if (acc * 4 >= sky_points * 3) {
                sky_units = v;
                break;
            }
        }
        // (cl_et_grid_debug: how each lot is spread, and its commonest value)
        if (Cvar_VariableValue("cl_et_grid_debug") > 0.f) {
            for (int lot = 0; lot < 4; lot++) {
                const int *h = (lot == 0) ? hist_sun : (lot == 1) ? hist_sky : (lot == 2) ? amb_sun : amb_sky, total = (lot & 1) ? sky_points : sun_points;
                int at[5] = { 0 }, mode = 0, best = -1;
                static const int pc[5] = { 10, 25, 50, 75, 90 };

                for (int k = 0; k < 5; k++)
                    for (int v = 0, acc = 0; v < 256 && total; v++) {
                        acc += h[v];
                        if (acc * 100 >= total * pc[k]) {
                            at[k] = v;
                            break;
                        }
                    }
                for (int v = 2; v < 254; v++) {
                    const int n = h[v - 2] + h[v - 1] + h[v] + h[v + 1] + h[v + 2];
                    if (n > best) {
                        best = n;
                        mode = v;
                    }
                }
                Com_Printf("  grid debug, %s: %d points, 10/25/50/75/90 in a hundred at %d %d %d %d %d, commonest %d (%d points within 2), at 255: %d\n",
                           (lot == 0) ? "in the sun" : (lot == 1) ? "out of the sun" : (lot == 2) ? "AMBIENT in the sun" : "AMBIENT out of the sun", total, at[0], at[1], at[2], at[3], at[4], mode, max(best, 0), h[255]);
            }
        }
        // too few points to go by: not known
        if (sun_points < 12)
            sun_units = 0;
        if (sky_points < 12)
            sky_units = 0;
        // (less the floodlight a floodlit map's grid has from above, CL_ETGridFill;
        // where that is most of it, what is left says nothing of the sky's colour)
        const float in_grid = Cvar_VariableValue("pt_q3_outdoor_flood");
        if (in_grid > 0.f && sky_units > 0)
            for (int k = 0; k < 3; k++)
                sky_rgb[k] = max(sky_rgb[k] / sky_points * sky_units - bsp->q3_flood_rgb[k] * in_grid, 0.0);
        if (sky_units > 0 && sky_units - in_grid >= 0.4f * sky_units) {
            const double peak = max(max(sky_rgb[0], max(sky_rgb[1], sky_rgb[2])), 1e-6);
            Cvar_Set("pt_q3_outdoor_sky_rgb", va("%.3f %.3f %.3f", sky_rgb[0] / peak, sky_rgb[1] / peak, sky_rgb[2] / peak));
            Com_Printf("Enemy Territory map: the colour of its sky's light in the bake %.2f %.2f %.2f\n",
                       sky_rgb[0] / peak, sky_rgb[1] / peak, sky_rgb[2] / peak);
        }
        Com_Printf("Enemy Territory map: the bake's own measure of the open ground's light, 64 = full: %d in the sun "
                   "(%d points), %d out of it (%d points), %d wherever its light is the sky's\n",
                   sun_units, sun_points, sky_units, sky_points, outdoor);
    }
    Cvar_Set("pt_q3_outdoor_sun", va("%d", sun_units));
    Cvar_Set("pt_q3_outdoor_sky", va("%d", sky_units));

    // (the measures above stand whoever makes the lamps)
    if (cl_et_grid_lamps->integer <= 0 || et_num_map_lights)
        return;

    et_grid_lamp_t *found = Z_Mallocz(sizeof(*found) * ET_GRID_LAMPS_FOUND);
    int num = 0, peaks = 0, apart = 0, sky = 0;

    for (int z = 0; z < nb[2]; z++)
        for (int y = 0; y < nb[1]; y++)
            for (int x = 0; x < nb[0] && num < ET_GRID_LAMPS_FOUND; x++) {
                const byte *g = et_grid_at(bsp, x, y, z);
                const int v = g ? et_grid_light(g) : 0;
                bool top = true;

                if (v < vmin)
                    continue;

                // brighter than all around it (of equals, the first)
                for (int k = 0; k < 27 && top; k++) {
                    const int dx = k % 3 - 1, dy = k / 3 % 3 - 1, dz = k / 9 - 1;
                    const byte *n = k == 13 ? NULL : et_grid_at(bsp, x + dx, y + dy, z + dz);

                    if (n && (et_grid_light(n) > v || (et_grid_light(n) == v && n < g)))
                        top = false;
                }
                if (!top)
                    continue;
                peaks++;

                // where the rays of this point and its neighbours meet
                double A[3][3] = { { 0 } }, rhs[3] = { 0 };
                vec3_t pts[27], dirs[27], p, d;
                int lights[27], rays = 0;

                VectorSet(p, org[0] + x * size[0], org[1] + y * size[1], org[2] + z * size[2]);
                et_grid_dir(g, d);
                for (int k = 0; k < 27; k++) {
                    const int dx = k % 3 - 1, dy = k / 3 % 3 - 1, dz = k / 9 - 1;
                    const byte *n = et_grid_at(bsp, x + dx, y + dy, z + dz);

                    if (!n || et_grid_light(n) * 20 < v * 7)
                        continue;
                    VectorSet(pts[rays], org[0] + (x + dx) * size[0], org[1] + (y + dy) * size[1],
                              org[2] + (z + dz) * size[2]);
                    et_grid_dir(n, dirs[rays]);
                    lights[rays] = et_grid_light(n);
                    for (int r = 0; r < 3; r++)
                        for (int c = 0; c < 3; c++) {
                            const double m = (r == c ? 1.0 : 0.0) - (double)dirs[rays][r] * dirs[rays][c];
                            A[r][c] += lights[rays] * m;
                            rhs[r] += lights[rays] * m * pts[rays][c];
                        }
                    rays++;
                }

                const double det =
                    A[0][0] * (A[1][1] * A[2][2] - A[1][2] * A[2][1]) -
                    A[0][1] * (A[1][0] * A[2][2] - A[1][2] * A[2][0]) +
                    A[0][2] * (A[1][0] * A[2][1] - A[1][1] * A[2][0]);
                const double third = (A[0][0] + A[1][1] + A[2][2]) / 3.0;

                // parallel rays: the sun's, the sky's
                if (rays < 4 || third <= 0.0 || det < 1e-3 * third * third * third) {
                    apart++;
                    continue;
                }

                vec3_t at, to;
                at[0] = (float)((rhs[0] * (A[1][1] * A[2][2] - A[1][2] * A[2][1]) -
                                 A[0][1] * (rhs[1] * A[2][2] - A[1][2] * rhs[2]) +
                                 A[0][2] * (rhs[1] * A[2][1] - A[1][1] * rhs[2])) / det);
                at[1] = (float)((A[0][0] * (rhs[1] * A[2][2] - A[1][2] * rhs[2]) -
                                 rhs[0] * (A[1][0] * A[2][2] - A[1][2] * A[2][0]) +
                                 A[0][2] * (A[1][0] * rhs[2] - rhs[1] * A[2][0])) / det);
                at[2] = (float)((A[0][0] * (A[1][1] * rhs[2] - rhs[1] * A[2][1]) -
                                 A[0][1] * (A[1][0] * rhs[2] - rhs[1] * A[2][0]) +
                                 rhs[0] * (A[1][0] * A[2][1] - A[1][1] * A[2][0])) / det);

                VectorSubtract(at, p, to);
                float dist = VectorNormalize(to);
                if (dist > 384.0f || (dist > 8.0f && DotProduct(to, d) <= 0.0f)) {
                    apart++;
                    continue;
                }
                if (dist <= 8.0f)
                    VectorCopy(d, to);

                // not through a wall: up to it, and a little back
                trace_t tr;
                CM_BoxTrace(&tr, p, at, vec3_origin, vec3_origin, bsp->nodes, MASK_SOLID);
                if (tr.startsolid || tr.allsolid) {
                    apart++;
                    continue;
                }
                if (tr.fraction < 1.0f) {
                    dist = max(0.0f, dist * tr.fraction - 8.0f);
                    VectorMA(p, dist, to, at);
                }

                // how many of the rays do point at it, and the strength each asks
                // for - by each of the two laws a light may have (THE FALLOFF)
                static const vec3_t lamp_up = { 0.f, 0.f, 1.f };
                float asks[27], lin[27], lin_least = 0.0f;
                int agree = 0, nlin = 0;
                for (int k = 0; k < rays; k++) {
                    vec3_t way;

                    VectorSubtract(at, pts[k], way);
                    const float far_k = VectorNormalize(way);
                    if (far_k < 8.0f || DotProduct(way, dirs[k]) > 0.85f) {
                        // the lamp's own part: less the sun's or the sky's there
                        float rest = 0.0f;
                        if (have_sun && sun_units > 0 && et_ray_sky(pts[k], sun_dir))
                            rest = (float)sun_units;
                        else if (sky_units > 0 && et_ray_sky(pts[k], lamp_up))
                            rest = (float)sky_units;
                        const float own = max(lights[k] - rest, 1.0f);

                        asks[agree++] = own * max(far_k, 16.0f) * max(far_k, 16.0f);
                        // (a point at 255 holds no more than 255: at least this)
                        if (lights[k] < 250)
                            lin[nlin++] = own + far_k;
                        else
                            lin_least = max(lin_least, own + far_k);
                    }
                }
                if (agree < 4 || agree * 3 < rays * 2) {
                    apart++;
                    continue;
                }

                // the sky through an opening, not a lamp
                if (v * 2 < outdoor * 3 + 32 && (et_ray_sky(p, to) || et_ray_sky(at, to))) {
                    sky++;
                    continue;
                }

                /* (cl_et_grid_lamp_list 1: each lamp as it is found. etl_beach's
                   31 lamps in its moon's colour, in rows 384 units apart along
                   its sea wall, are the map's own: lights of about 400 with the
                   LINEAR falloff that is Enemy Territory's default (light -
                   distance, nothing beyond: the grid 400 units from them has
                   the moon's light and no more). Here they fall off with the
                   square of the distance and never end - see the limits in the
                   comment above CL_ETGridLamps.) */
                if (Cvar_Get("cl_et_grid_lamp_list", "0", 0)->integer)
                    Com_Printf("  peak at %6.0f %6.0f %6.0f light %3d (rgb %3d %3d %3d) from %5.2f %5.2f %5.2f: lamp %4.0f away at %6.0f %6.0f %6.0f, sky %4.0f above it\n",
                               p[0], p[1], p[2], v, g[3], g[4], g[5], d[0], d[1], d[2], dist, at[0], at[1], at[2],
                               et_sky_dist(at, (const vec3_t) { 0.f, 0.f, 1.f }));

                qsort(asks, agree, sizeof(asks[0]), et_float_cmp);

                et_grid_lamp_t *lamp = &found[num++];
                VectorCopy(at, lamp->origin);
                for (int k = 0; k < 3; k++)
                    lamp->color[k] = g[3 + k] / (float)v;
                lamp->strength = min(asks[agree / 2], 255.0f * 384.0f * 384.0f);
                lamp->reach = 0.0f;

                /* THE FALLOFF: LINEAR, WITH A REACH (2026-12-09). An Enemy
                   Territory "light" is linear unless its "nonlinear" box is
                   ticked (the game's entity definition, g_misc.c; q3map2's wolf
                   defaults): light value less distance, nothing beyond. So each
                   point also says "light + distance", which is the same from
                   every point round a linear light, as light x distance^2 is
                   round the other kind. The lamp is the kind whose figure
                   varies less (linear on a tie, and where too few points are
                   under 255 to tell); a linear one gets its reach, and the
                   sphere light's strength it meets at two thirds of it
                   (dlight_t.reach). cl_et_grid_lamp_linear 0: none, as before. */
                /* (Which figure: the points that ask for MOST. A wall between a
                   point and the lamp only ever takes light away, so the points
                   that get less than the rest are the shadowed ones - the
                   middle of them all gave etl_beach's wall lights a reach of
                   287 where the point straight under one, 381 away, still has
                   36 of its light. The second highest, so one point that has
                   another lamp's light as well does not set it. And the kind:
                   by how far apart the three highest are.) */
                if (Cvar_Get("cl_et_grid_lamp_linear", "1", 0)->integer) {
                    float reach = 0.0f;

                    qsort(lin, nlin, sizeof(lin[0]), et_float_cmp);
                    if (nlin >= 3) {
                        const float var_lin = (lin[nlin - 1] - lin[nlin - 3]) / max(lin[nlin - 1], 1.0f);
                        const float var_sq = (asks[agree - 1] - asks[agree - 3]) / max(asks[agree - 1], 1.0f);
                        if (var_lin <= var_sq)
                            reach = max(lin[nlin - 2], lin_least);
                    } else {
                        reach = max(lin_least, nlin ? lin[nlin - 1] : 0.0f);
                    }
                    if (reach > 0.0f) {
                        reach = min(max(reach, 32.0f), 4096.0f);
                        lamp->reach = reach;
                        lamp->strength = reach * reach * reach * (4.0f / 27.0f);
                    }
                }
                if (Cvar_Get("cl_et_grid_lamp_list", "0", 0)->integer)
                    Com_Printf("    %s%s%.0f\n", lamp->reach > 0.0f ? "linear, reach " : "inverse square, light at 128 units ",
                               "", lamp->reach > 0.0f ? lamp->reach : lamp->strength / (128.0f * 128.0f));
            }

    // two within 64 units are one lamp found twice: the stronger stays
    qsort(found, num, sizeof(found[0]), et_grid_lamp_cmp);
    for (int i = 0; i < num && et_num_grid_lamps < ET_GRID_LAMPS_MAX; i++) {
        bool twice = false;

        for (int k = 0; k < et_num_grid_lamps && !twice; k++) {
            vec3_t gap;
            VectorSubtract(found[i].origin, et_grid_lamps[k].origin, gap);
            twice = VectorLength(gap) < 64.0f;
        }
        if (!twice)
            et_grid_lamps[et_num_grid_lamps++] = found[i];
    }
    Z_Free(found);

    // (cl_et_grid_lamp_list 1: each lamp, to see what a map's are)
    if (Cvar_Get("cl_et_grid_lamp_list", "0", 0)->integer) {
        const vec3_t up = { 0, 0, 1 };
        for (int i = 0; i < et_num_grid_lamps; i++) {
            const et_grid_lamp_t *l = &et_grid_lamps[i];
            Com_Printf("  grid lamp %2d at %6.0f %6.0f %6.0f  colour %.2f %.2f %.2f  %s %4.0f  %s\n",
                       i, l->origin[0], l->origin[1], l->origin[2], l->color[0], l->color[1], l->color[2],
                       l->reach > 0.0f ? "linear, reach" : "inverse square, light at 128 units",
                       l->reach > 0.0f ? l->reach : l->strength / (128.0f * 128.0f),
                       et_ray_sky(l->origin, up) ? "under the sky" : "under a roof");
        }
    }

    Com_Printf("Enemy Territory map: %d lamps found again in the light grid (%d x %d x %d points, %d peaks; "
               "%d the sun's or the sky's parallel light, %d the sky through an opening; open ground gets %d of 255)\n",
               et_num_grid_lamps, nb[0], nb[1], nb[2], peaks, apart, sky, outdoor);
}

/*
=================
CL_LoadDynamicLights

Called once per map, after the BSP is loaded.
=================
*/
void CL_LoadDynamicLights(void)
{
    const char  *data;
    entkeys_t   ent;
    namedent_t  *named = NULL;
    int         num_named = 0, max_named = 0;
    int         num_lights = 0, skipped_off = 0, unresolved = 0;
    int         num_switchable = 0;

    CL_FreeDynamicLights();

    // the Quake III skull lamps' spot lights come out of the map too
    CL_LoadQ3Lamps();

    // cl.mapname is set by now, so settle the cl_dynamic_lights 2 exclusion
    // for this map once here rather than per frame
    CL_CheckDynamicLightExclusion();
    if (cl_dynamic_lights_exclude)
        cl_dynamic_lights_exclude->modified = false;

    if (!cl.bsp || !cl.bsp->entitystring)
        return;

    // an Enemy Territory map's lamps, found again in its light grid
    CL_ETLoadMapLights();
    CL_ETGridLamps();
    num_lights = et_num_grid_lamps + et_num_map_lights;
    et_coronas_lit = 0;
    et_num_coronas = 0;
    et_corona_image = 0;

    // pass 1: count, so both arrays can be sized exactly
    data = cl.bsp->entitystring;
    while (CL_ParseEntityBlock(&data, &ent)) {
        if (ent.targetname[0] && ent.has_origin)
            max_named++;
        if (CL_IsDynamicLightEntity(&ent))
            num_lights++;
    }

    if (!num_lights)
        return;

    cl_dynamiclights = Z_Mallocz(sizeof(cdynamiclight_t) * num_lights);
    if (max_named)
        named = Z_Mallocz(sizeof(namedent_t) * max_named);

    // pass 2a: collect the aim entities
    data = cl.bsp->entitystring;
    while (CL_ParseEntityBlock(&data, &ent)) {
        if (ent.targetname[0] && ent.has_origin && num_named < max_named) {
            Q_strlcpy(named[num_named].name, ent.targetname, sizeof(named[num_named].name));
            VectorCopy(ent.origin, named[num_named].origin);
            num_named++;
        }
    }

    // pass 2b: build the lights
    data = cl.bsp->entitystring;
    while (CL_ParseEntityBlock(&data, &ent)) {
        cdynamiclight_t *dl;
        int             switch_index;

        if (!CL_IsDynamicLightEntity(&ent) || !ent.has_origin)
            continue;

        float q1_brightness = 0.0f, q1_light = 0.0f, q1_peak = 1.0f;
        float et_emitter = 0.0f;

        if (CL_IsETLamp(&ent)) {
            // Enemy Territory (ENEMY TERRITORY's LAMPS above)
            const bool corona = ent.classname[0] == 'c';
            float scale = ent.et_scale > 0.0f ? ent.et_scale : 1.0f;

            if (ent.spawnflags & (corona ? 1 : 2))
                continue;       // starts off
            // (as the game draws it: THE CORONAS AS THE GAME DRAWS THEM)
            if (corona && et_num_coronas < MAX_ET_CORONAS) {
                const bool black = ent.color[0] <= 0.0f && ent.color[1] <= 0.0f && ent.color[2] <= 0.0f;
                VectorCopy(ent.origin, et_coronas[et_num_coronas].origin);
                // (colour and scale wrap as the game's do: 8 and 10 bits - cgame cg_spawn.c SP_corona)
                for (int c = 0; c < 3; c++)
                    et_coronas[et_num_coronas].color[c] = black ? 1.0f : (float)((int)(ent.color[c] * 255.0f) & 255) / 255.0f;
                et_coronas[et_num_coronas].scale = (float)((int)(scale * 255.0f) & 0x3FF) / 255.0f;
                et_num_coronas++;
            }
            /* A corona is the same lamp as one the grid gave (CL_ETGridLamps) -
               where the grid gave one. It finds few on a map with a coarse grid
               (radar 7, railgun and oasis 2: 128 units a step), and a room it
               found none in was black - etl_supply's, radar's and railgun's huts
               from their limbo cameras (2026-12-09). So a corona with no grid
               lamp within cl_et_corona_near units lights as it did before there
               were grid lamps; 0 = none does when the grid found any. */
            if (corona && et_num_map_lights)
                continue;       // a flare only: its lamp is among the map's own lights
            if (corona && et_num_grid_lamps) {
                const float near_d = cl_et_corona_near->value;
                bool have = near_d <= 0.0f;

                for (int k = 0; k < et_num_grid_lamps && !have; k++)
                    have = Distance(et_grid_lamps[k].origin, ent.origin) < near_d;
                if (have)
                    continue;
                et_coronas_lit++;
            }
            clamp(scale, 0.5f, 3.0f);
            ent.q3_light = corona ? cl_et_corona_light->value * scale : cl_et_dlight_light->value;
            if (ent.q3_light <= 0.0f)
                continue;
            if (ent.color[0] <= 0.0f && ent.color[1] <= 0.0f && ent.color[2] <= 0.0f)
                VectorSet(ent.color, 1.0f, 1.0f, 1.0f);     // SP_corona, SP_dlight: black is white
            et_colour_as_light(ent.color);
            ent.target[0] = 0;
            ent.targetname[0] = 0;
            ent.style = 0;
            ent.has_cone = false;
            ent.d3light = 0;
            CL_Q3LightKeys(&ent, NULL, 0);
            ent.intensity = cl_et_lamp_scale->value;    // 0 or less: no light (the reach test below)
            et_emitter = max(cl_et_lamp_radius->value, 0.5f);
        } else if (cl.bsp->q1 && strcmp(ent.classname, "dynamic_light")) {
            // Quake 1 (CL_IsQ1KexLight): no CS_DYNAMICLIGHTS - a light the
            // game switches is switched through its style
            ent.targetname[0] = 0;
            if (!CL_IsQ1KexLight(&ent)) {
                // a baked light: tools/q1matdev.py's brightness_rgb, as
                // LE_Q1EntityLights had it - the colour at its peak, the peak
                // in the brightness, 0..255 or 0..1 alike; a negative light
                // (Quake's darkness) is no light here
                vec3_t c;
                VectorCopy(ent.color, c);
                if (c[0] > 1.5f || c[1] > 1.5f || c[2] > 1.5f)
                    VectorScale(c, 1.0f / 255.0f, c);
                q1_peak = max(c[0], max(c[1], c[2]));
                if (q1_peak <= 0.0f) {
                    VectorSet(c, 1.0f, 1.0f, 1.0f);
                    q1_peak = 1.0f;
                }
                VectorScale(c, 1.0f / q1_peak, ent.color);
                q1_light = ent.q3_light;
                q1_brightness = q1_light * q1_light * Q1_BRIGHT_PER_LIGHT2 * q1_peak;
                ent.radius = 1.0f;          // reach is in the brightness
                ent.intensity = q1_light > 0.0f ? 1.0f : 0.0f;
                ent.style = (ent.q1_style > 0 && ent.q1_style < MAX_LIGHTSTYLES) ? ent.q1_style : 0;
                ent.target[0] = 0;          // a point light, as its old import was
                ent.has_cone = false;
            } else if (!ent.style && ent.q1_style > 0 && ent.q1_style < MAX_LIGHTSTYLES) {
                ent.style = ent.q1_style;
            }
        } else if (strcmp(ent.classname, "dynamic_light")) {
            // Quake III: always on, never switched; its keys made into these
            CL_Q3LightKeys(&ent, named, num_named);
            ent.targetname[0] = 0;
        }

        // A light with a targetname is switched by a trigger, and spawnflag 1
        // means it starts off. The game owns that state and publishes it as
        // CS_DYNAMICLIGHTS; all this side has to do is agree on the bit index,
        // which is position among targetnamed dynamic_lights in lump order.
        // Counted BEFORE the reach test below so the two sides cannot drift.
        switch_index = -1;
        if (ent.targetname[0]) {
            if (num_switchable < MAX_SWITCHABLE_DLIGHTS)
                switch_index = num_switchable;
            num_switchable++;
            if (ent.spawnflags & 1)
                skipped_off++;
        }

        // a light with no reach contributes nothing
        if (ent.radius <= 0.0f || ent.intensity <= 0.0f)
            continue;

        dl = &cl_dynamiclights[cl_num_dynamiclights];
        VectorCopy(ent.origin, dl->origin);
        VectorCopy(ent.color, dl->color);
        dl->style = ent.style;
        dl->d3light = ent.d3light;
        dl->switch_index = switch_index;
        dl->vol_scale = ent.vol_scale;
        dl->q1_brightness = q1_brightness;
        dl->q1_light = q1_light;
        // the size the old import gave a Quake 1 light, so replacing one is
        // the light it was
        dl->emitter_radius = q1_brightness > 0.0f ? Q1_EMITTER_RADIUS : et_emitter;

        // the maps are consistent about writing _color in 0..1, but a stray
        // 0..255 value would be blindingly wrong rather than subtly wrong
        if (dl->color[0] > 1.5f || dl->color[1] > 1.5f || dl->color[2] > 1.5f)
            VectorScale(dl->color, 1.0f / 255.0f, dl->color);

        // A KEX shadow light falls off to nothing at shadowlightradius, while
        // these lights are physical and fall off with the inverse square. The
        // radius is therefore what sets how bright the emitter has to be, and
        // the product is scaled by a cvar because there is no exact conversion.
        dl->intensity = ent.intensity * ent.radius;

        // direction comes from the aim entity when there is one
        if (ent.target[0]) {
            for (int i = 0; i < num_named; i++) {
                if (strcmp(named[i].name, ent.target))
                    continue;

                VectorSubtract(named[i].origin, dl->origin, dl->direction);
                if (VectorNormalize(dl->direction) > 0.0f)
                    dl->is_spot = true;
                break;
            }
            if (!dl->is_spot)
                unresolved++;
        }

        // ...and otherwise from "angle", using Quake's two magic values
        if (!dl->is_spot && ent.has_cone && ent.has_angle) {
            if (ent.angle == -1.0f)
                VectorSet(dl->direction, 0.0f, 0.0f, 1.0f);
            else if (ent.angle == -2.0f)
                VectorSet(dl->direction, 0.0f, 0.0f, -1.0f);
            else
                VectorSet(dl->direction, cosf(DEG2RAD(ent.angle)), sinf(DEG2RAD(ent.angle)), 0.0f);
            dl->is_spot = true;
        }

        // 321 of the 765 targeted lights set no cone angle of their own, but
        // their aim entity is still placed deliberately, so they are spots
        // with an engine default rather than point lights.
        dl->cone_angle = ent.has_cone ? ent.cone_angle : 0.0f;

        // where it stood as the map started (CL_RideDynamicLights)
        VectorCopy(dl->origin, dl->spawn_origin);
        VectorCopy(dl->direction, dl->spawn_direction);

        cl_num_dynamiclights++;
    }

    Z_Free(named);

    // the lamps of an Enemy Territory map's light grid (CL_ETGridLamps): each
    // as bright as gives the grid's points the light they have - light x
    // distance squared, in the sun's units (pt_q3_sun_scale), as a sphere
    // light's radiance x 25 (add_dlights) / the frame's cl_dynamic_light_scale
    if (et_num_grid_lamps) {
        const float radius = max(cl_et_lamp_radius->value, 0.5f);
        float sun_scale = Cvar_VariableValue("pt_q3_sun_scale");
        const float frame_scale = max(cl_dynamic_light_scale->value, 0.01f);

        if (sun_scale <= 0.0f)
            sun_scale = 0.05f;
        for (int i = 0; i < et_num_grid_lamps; i++) {
            cdynamiclight_t *dl = &cl_dynamiclights[cl_num_dynamiclights++];

            VectorCopy(et_grid_lamps[i].origin, dl->origin);
            VectorCopy(et_grid_lamps[i].color, dl->color);
            et_colour_as_light(dl->color);
            dl->switch_index = -1;
            dl->vol_scale = LIGHT_VOLUMETRIC_SCALE_UNSET;
            dl->emitter_radius = radius;
            dl->reach = et_grid_lamps[i].reach;
            dl->intensity = et_grid_lamps[i].strength * sun_scale * 25.0f / ((float)M_PI * radius * radius)
                / frame_scale * max(0.0f, cl_et_grid_lamp_scale->value);
            VectorCopy(dl->origin, dl->spawn_origin);
        }
    }

    // the map's own lights (THE MAP'S OWN LIGHTS)
    if (et_num_map_lights) {
        float sun_scale = Cvar_VariableValue("pt_q3_sun_scale");

        if (sun_scale <= 0.0f)
            sun_scale = 0.05f;
        // (the frame multiplies by it as it is then; loaded with the lamps at 0, by its default)
        sun_scale /= cl_dynamic_light_scale->value >= 0.01f ? cl_dynamic_light_scale->value : 0.5f;
        for (int i = 0; i < et_num_map_lights; i++) {
            const et_map_light_t *l = &et_map_lights[i];
            cdynamiclight_t *dl = &cl_dynamiclights[cl_num_dynamiclights++];

            VectorCopy(l->origin, dl->origin);
            VectorCopy(l->origin, dl->spawn_origin);
            VectorCopy(l->color, dl->color);
            et_colour_as_light(dl->color);
            dl->switch_index = -1;
            dl->vol_scale = LIGHT_VOLUMETRIC_SCALE_UNSET;
            dl->emitter_radius = 1.0f;
            dl->reach = l->reach;
            if (l->cone > 0.0f) {
                dl->is_spot = true;
                dl->q3_cone = l->cone;
                dl->cone_angle = RAD2DEG(2.0f * atanf(l->cone));    // (for the light editor)
                VectorCopy(l->dir, dl->direction);
                VectorCopy(l->dir, dl->spawn_direction);
                dl->intensity = l->strength * sun_scale * (25.0f / 2.0f);
            } else {
                dl->intensity = l->strength * sun_scale * (25.0f / 0.8f);
            }
        }
    }

    if (cl.bsp->et)
        Com_Printf("Enemy Territory map: %d lamps in all (the map's own or the grid's, dlights, %d coronas with no grid lamp near)%s\n", cl_num_dynamiclights, et_coronas_lit,
                   cl_dynamic_lights->integer ? "" : " (dormant: cl_dynamic_lights is 0)");
    Com_DPrintf("%s: %d dynamic_light (%d switchable, %d off at spawn, %d unresolved targets)\n",
                cl.mapname, cl_num_dynamiclights, num_switchable, skipped_off, unresolved);
}

/* AFTER A RENDERER RESTART (vid_restart; 2026-12-21, cl_et_fill_restart).
   The fill light above is pictures the renderer holds ("**etfill..**",
   "**etbake..**"), made once a map at its load (CL_Begin -> here). A
   vid_restart takes the renderer down and up and loads the map's world again
   (CL_RestartRefresh -> CL_PrepRefresh), but CL_Begin's "lights and fog" step
   is not run again: the pictures were gone with the old renderer, and its
   q3_fill / q3_bake kept their numbers, which no picture of that name answers
   any more (q3stages.c q3_grid_fill_upload checks the name), so the grid and
   lightmap fill were off from then on - etl_warbell's view 0 went from mean 29
   to 21, as dark as "pt_q3_grid_fill 0" makes it. A map change made them again,
   so only vid_restart showed it.

   1 (default): the pictures kept at the map's load (et_fill_keep) are given to
   the new renderer - the same pictures, at once; made again as 2 if none were
   kept. 2: made again from the map file, as at the load (etl_warbell 7.6 s).
   0: as before (no fill until the next map; nothing kept at the next load).
   The lamps (cl_dynamiclights), the light editor's lights and the fog are the
   client's own and outlive the restart; the corona sprite's picture
   (et_corona_image) was the old renderer's and is asked for again. */
void CL_ETRestoreAfterRendererRestart(void)
{
    if (!cl_et_fill_restart)
        cl_et_fill_restart = Cvar_Get("cl_et_fill_restart", "1", 0);

    et_corona_image = 0;
    if (cl_et_fill_restart->integer <= 0 || !cl.bsp || !cl.bsp->et)
        return;

    const unsigned start = Sys_Milliseconds();
    R_SetLightGridFill(NULL, NULL, NULL, NULL, 0);
    R_SetLightBakeFill(NULL, NULL, NULL, NULL, 0);
    if (cl_et_fill_restart->integer == 1 && et_fill_keep_restore()) {
        Com_Printf("Enemy Territory map: its fill light given again to the restarted renderer, %d pictures kept, in %u ms "
                   "(cl_et_fill_restart 1)\n", et_num_fill_keep, Sys_Milliseconds() - start);
        return;
    }
    if (!cl.bsp->q3_lightgrid)
        return;
    et_fill_keep_free();
    CL_ETGridFill(cl.bsp);
    CL_ETBakeFill(cl.bsp);
    Com_Printf("Enemy Territory map: its fill light made again for the restarted renderer in %u ms (cl_et_fill_restart %d)\n",
               Sys_Milliseconds() - start, cl_et_fill_restart->integer);
}

void CL_FreeDynamicLights(void)
{
    et_fill_keep_free();
    Z_Free(cl_dynamiclights);
    cl_dynamiclights = NULL;
    cl_num_dynamiclights = 0;

    CL_FreeQ3Lamps();
}

/*
=================
CL_AddDynamicLightsToScene

Called every frame from CL_AddEntities. The renderer culls these by
cluster once they are in the light list, so there is no visibility
work to do here.
=================
*/
void CL_AddDynamicLightsToScene(void)
{
    float scale;
    bool emit_unadopted;

    // the analytic light types only exist in the path tracers
    if (!CL_PathTraced())
        return;

    // the Quake III skull lamps' spot lights (q3lamps.c)
    CL_AddQ3LampsToScene();

    // Enemy Territory's coronas as the game draws them
    CL_AddETCoronaSprites();

    if (!cl_num_dynamiclights)
        return;

    // mode 2: on everywhere except the maps in cl_dynamic_lights_exclude.
    // Re-read the list when it changes so it can be edited without a map
    // reload, which is the whole point of having it as a cvar.
    if (cl_dynamic_lights_exclude->modified) {
        cl_dynamic_lights_exclude->modified = false;
        CL_CheckDynamicLightExclusion();
    }

    scale = max(0.0f, cl_dynamic_light_scale->value);

    // A dynamic_light no longer lights the map just by existing. It emits ONLY
    // when cl_dynamic_lights is explicitly turned on, which now exists to A/B
    // against the map's intended lighting rather than as the normal path - the
    // normal path is replacing the ones you want in the light editor, and a
    // replacement is drawn by lightedit.c instead of this.
    emit_unadopted = cl_dynamic_lights->integer && scale > 0.0f;
    if (cl_dynamic_lights->integer >= 2 && cl_dynamiclights_excluded)
        emit_unadopted = false;

    if (!emit_unadopted)
        return;

    CL_RideDynamicLights();
    for (int i = 0; i < cl_num_dynamiclights; i++) {
        const cdynamiclight_t *dl = &cl_dynamiclights[i];
        // a Quake 1 light is on the light editor's scale (cdynamiclight_t)
        float intensity = dl->q1_brightness > 0.0f
            ? dl->q1_brightness / 255.0f * Cvar_VariableValue("light_scale")
            : dl->intensity * scale;

        // a replaced entity is dead for good - the light editor draws a real
        // light in its place, and emitting here too would double it
        if (dl->replaced)
            continue;

        if (!CL_DynamicLightSwitchedOn(dl))
            continue;

        if (dl->style)
            intensity *= CL_LightStyleValue(dl->style);

        // a Doom 3 light: as the game has it now (LIVE LIGHTS)
        vec3_t color;
        VectorCopy(dl->color, color);
        if (dl->d3light) {
            vec3_t rgb;
            CL_D3_LiveLight(dl->d3light, rgb);
            const float peak = max(rgb[0], max(rgb[1], rgb[2]));
            intensity *= peak;
            if (peak > 0.0f)
                for (int k = 0; k < 3; k++)
                    color[k] *= rgb[k] / peak;
        }

        if (intensity <= 0.0f)
            continue;

        if (dl->is_spot && dl->q3_cone > 0.0f) {
            V_AddSpotLightQ3(dl->origin, dl->direction, intensity, color[0], color[1], color[2], dl->q3_cone);
        } else if (dl->is_spot) {
            float cone = dl->cone_angle > 0.0f ? dl->cone_angle : cl_dynamic_light_cone->value;
            float half = max(1.0f, cone * 0.5f);

            // V_AddSpotLight takes half angles from the axis; the inner one
            // gives the cone a soft edge instead of a hard circle
            V_AddSpotLight(dl->origin, dl->direction, intensity,
                           color[0], color[1], color[2],
                           half, half * 0.75f);
        } else {
            V_AddSphereLight(dl->origin, intensity,
                             color[0], color[1], color[2],
                             dl->emitter_radius > 0.0f ? dl->emitter_radius : DLIGHT_EMITTER_RADIUS);
        }

        // retunes the light just added; the sentinel puts it back on the
        // pt_fog_scale_dynamic class default, which is the normal case
        V_SetLightVolumetricScale(dl->vol_scale);
        if (dl->reach != 0.0f && !dl->is_spot)
            V_SetLightReach(dl->reach);

        // a map light, not a flash: the fog keeps it on the long history
        V_MarkLightFixture();
    }
}

/*
=================
CL_RideDynamicLights

A Doom 3 light bound to something - a lift's lamp, a skull's fire - where
the game has it now (doom3.c LIGHTS THAT RIDE): its marker, its pick and
what a replacement inherits follow it. Every other light stays where it
was made. Cheap enough to run more than once a frame.
=================
*/
void CL_RideDynamicLights(void)
{
    for (int i = 0; i < cl_num_dynamiclights; i++) {
        cdynamiclight_t *dl = &cl_dynamiclights[i];
        if (!dl->d3light)
            continue;
        CL_D3_LightRide(dl->d3light, dl->spawn_origin, dl->origin, 0);
        if (CL_D3_LightRide(dl->d3light, dl->spawn_direction, dl->direction, RIDE_DIR))
            VectorNormalize(dl->direction);
    }
}

/*
=================
CL_DynamicLightSwitchedOn

Whether the game currently has this light lit. The bits arrive in
CS_DYNAMICLIGHTS, published by SP_dynamic_light, and the index is position among
targetnamed dynamic_lights in lump order. A light with no targetname is
always on.
=================
*/
bool CL_DynamicLightSwitchedOn(const cdynamiclight_t *dl)
{
    unsigned switched;

    if (dl->switch_index < 0)
        return true;

    switched = strtoul(cl.configstrings[CS_DYNAMICLIGHTS], NULL, 16);

    return (switched & (1u << dl->switch_index)) != 0;
}

void CL_InitDynamicLights(void)
{
    // Whether UNADOPTED dynamic_light entities light the map. This now
    // defaults OFF: a dynamic_light is a candidate for the light editor, not
    // lighting in its own right, so the cvar exists to A/B against the map's
    // intended lighting rather than as the normal path.
    //
    //   0  off - candidates only (the default)
    //   1  on everywhere
    //   2  on except on the maps in cl_dynamic_lights_exclude
    //
    // Replacement lights ignore this entirely; lightedit.c draws those.
    // NOTE this is CVAR_ARCHIVE, so the default alone changes nothing for an
    // existing install - the seta line in each q2config.cfg wins and both were
    // edited to 0 alongside this.
    cl_dynamic_lights = Cvar_Get("cl_dynamic_lights", "0", CVAR_ARCHIVE);

    // Maps that look better WITHOUT the dynamic_light set, for mode 2. Short
    // map names, separated by spaces or commas.
    cl_dynamic_lights_exclude = Cvar_Get("cl_dynamic_lights_exclude", "mguhub", CVAR_ARCHIVE);

    // Converts shadowlightintensity * shadowlightradius into the engine's
    // light units. There is no exact conversion - a KEX shadow light is
    // clamped to its radius and these are inverse-square - so this is the
    // knob to turn if the maps come out too bright or too dark.
    cl_dynamic_light_scale = Cvar_Get("cl_dynamic_light_scale", "0.5", CVAR_ARCHIVE);

    // Enemy Territory's coronas and dlights as lights (ENEMY TERRITORY's LAMPS
    // above); read as a map loads
    cl_et_corona_light = Cvar_Get("cl_et_corona_light", "300", CVAR_ARCHIVE);
    cl_et_dlight_light = Cvar_Get("cl_et_dlight_light", "300", CVAR_ARCHIVE);
    cl_et_lamp_scale = Cvar_Get("cl_et_lamp_scale", "20", CVAR_ARCHIVE);
    cl_et_lamp_radius = Cvar_Get("cl_et_lamp_radius", "4", CVAR_ARCHIVE);
    cl_et_corona_near = Cvar_Get("cl_et_corona_near", "256", CVAR_ARCHIVE);
    cl_et_corona_sprites = Cvar_Get("cl_et_corona_sprites", "0", 0);
    cl_et_corona_far = Cvar_Get("cl_et_corona_far", "1536", 0);
    // its lamps found again in the light grid (CL_ETGridLamps)
    cl_et_grid_lamps = Cvar_Get("cl_et_grid_lamps", "1", CVAR_ARCHIVE);
    // its own lights, where maps/<map>.lights has them (THE MAP'S OWN LIGHTS); 0 = the grid's lamps
    cl_et_map_lights = Cvar_Get("cl_et_map_lights", "1", CVAR_ARCHIVE);
    cl_et_grid_lamp_scale = Cvar_Get("cl_et_grid_lamp_scale", "1", CVAR_ARCHIVE);
    cl_et_grid_lamp_min = Cvar_Get("cl_et_grid_lamp_min", "24", CVAR_ARCHIVE);

    // Full cone angle, in degrees, for a light that aims at something but
    // sets no shadowlightconeangle of its own.
    cl_dynamic_light_cone = Cvar_Get("cl_dynamic_light_cone", "45", CVAR_ARCHIVE);

    CL_InitQ3Lamps();
}
