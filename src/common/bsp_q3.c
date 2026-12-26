/*
Copyright (C) 1999-2005 Id Software, Inc.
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
// bsp_q3.c -- a Quake III Arena map (IBSP 46) loaded as a Quake II bsp_t
//
// Everything downstream - the server's collision, the client's prediction,
// both path tracers - reads a bsp_t, so a Quake III map is TRANSCODED into one
// here rather than taught to every consumer. The two formats are close where
// it matters: the same node/leaf tree with the same child encoding, brushes
// made of outward-facing planes, clusters with a PVS. The differences, and
// what is done about each:
//
//  * Drawing. Quake III surfaces are triangle lists with a UV per vertex, and
//    curved "patches" given as bezier control grids. Every triangle becomes
//    one mface_t with its own plane and its own UV mapping (mface_t.uv_axis -
//    an exact affine map through its three corners), patches are tessellated
//    first. The world's triangles are cut at leaf boundaries, as a Quake II
//    compiler cuts faces, so each lies in one cluster (clip_world_to_leaves).
//    Vertices are welded and edges shared, so faces still connect for
//    material instances (bsp_mesh.c build_face_instance_hashes). Per-corner
//    normals and tangents go in basisvectors, so curves shade smooth.
//
//  * Contents. Quake III leaves have none; detail brushes do not split the
//    tree. Collision tests a leaf's brushes (mleaf_t.pointtest, cmodel.c).
//    The flags are renumbered - most Quake III bits above 0x20 mean something
//    else in Quake II.
//
//  * Curves collide in Quake III. Each tessellated facet of a solid patch
//    becomes a thin brush (a slab behind the facet, bevelled for box traces)
//    listed in every leaf it overlaps.
//
//  * Inline models have no nodes of their own: each gets one leaf listing its
//    brushes, used as its headnode, which Quake II allows.
//
//  * Vis is stored uncompressed and with no PHS; it is compressed and a PHS
//    built (the union of the PVS of everything visible).
//
//  * Areas: flattened to one. Quake III doors close area portals with no
//    "style" for the Quake II game to drive, so they would only ever be
//    shut. Leaf 0 is a solid leaf of our own, as Quake II code expects.
//
// Lightmaps and the light grid are not used: the path tracer lights everything
// itself. Fog volumes become boxes of real fog (build_fog_volumes, vkpt fog.c).
//

#include "shared/shared.h"
#include "common/bsp.h"
#include "common/common.h"
#include "common/cvar.h"
#include "common/files.h"
#include "common/math.h"
#include "common/utils.h"
#include "common/zone.h"
#include "common/q3shader.h"
#include "format/bsp3.h"
#include "system/hunk.h"

#include <float.h>

extern mtexinfo_t nulltexinfo;

static cvar_t *map_q3_curve_error;
static cvar_t *map_q3_curve_clip_error;
static cvar_t *map_q3_eye_liquid;

#define Q3_MAX_LIGHTMAP_PAGES   4096    // a lightmapNum past this is taken for none
#define Q3_CURVE_MAX_STEPS      24      // per bezier span, per direction
#define Q3_CURVE_MAX_CONTROL    129     // control points per patch side
#define Q3_FACET_THICKNESS      2.0f    // depth of a curve facet's collision slab
#define Q3_MAX_FACET_PLANES     32

/*
===============================================================================

SCRATCH

===============================================================================
*/

typedef struct {
    void    *data;
    int     count;
    int     alloc;
    size_t  elem;
} q3array_t;

static void *array_push(q3array_t *a)
{
    if (a->count == a->alloc) {
        a->alloc = a->alloc ? a->alloc * 2 : 1024;
        a->data = Z_Realloc(a->data, a->alloc * a->elem);
    }
    return (byte *)a->data + (size_t)(a->count++) * a->elem;
}

static void array_free(q3array_t *a)
{
    Z_Free(a->data);
    memset(a, 0, sizeof(*a));
}

#define ARRAY(type) { NULL, 0, 0, sizeof(type) }
#define ARRAY_AT(a, type, i) (((type *)(a).data)[i])

typedef struct {
    vec3_t  xyz;
    vec2_t  st;
    vec2_t  lm;         // where on its lightmap page, 0..1 (THE LIGHTMAP AT EACH FACE)
    vec3_t  normal;
    float   alpha;      // the drawvert's colour alpha, 0..1: alphaGen vertex
    float   light;      // how much of the light under it shows, 0..1 (A DECAL'S OWN LIGHT)
    float   own;        // 1 + the light the game shows here (0..1); 0 = none (A CUT-OUT'S OWN LIGHT)
    byte    tuft[3];    // a foliage tuft's own light, 1 + 0..254 a channel; 0 = none (A TUFT'S OWN LIGHT)
} q3vtx_t;

typedef struct {
    q3vtx_t v[3];
    int     lightmap;   // its lightmap page, -1 none (build_surfaces)
    int     surface;    // the file's surface it is of
    int     shader;
    byte    foliage;    // 1 + its place's number & 3 for a foliage mesh's (build_foliage), else 0: mface_t.q3_foliage
    // A CARD CUT IN PIECES STILL TURNS WHOLE: the quad of the world triangle this
    // is (a piece of), for deformVertexes autosprite2 - 1 it turns round
    // turn_pivot with its front along turn_front (radians), 2 it does not, 0 not
    // such a triangle (clip_world_to_leaves): mface_t.q3_turn
    byte    turn;
    vec3_t  turn_pivot;
    float   turn_front;
} q3tri_t;

// one collision brush made from a facet of a curve
typedef struct {
    int     firstplane, numplanes;  // into clipplanes
    int     shader;
    vec3_t  mins, maxs;
    vec3_t  pts[6];                 // its corners; the brush is exactly their hull
} q3clipbrush_t;

typedef struct {
    int     firsttri, numtris;      // render triangles
    int     firstclip, numclip;     // collision brushes
} q3surfrange_t;

typedef struct {
    // the file
    const byte              *buf;
    size_t                  filelen;
    const q3dheader_t       *header;

    const q3dshader_t       *shaders;       int numshaders;
    const q3dplane_t        *planes;        int numplanes;
    const q3dnode_t         *nodes;         int numnodes;
    const q3dleaf_t         *leafs;         int numleafs;
    const int32_t           *leafsurfaces;  int numleafsurfaces;
    const int32_t           *leafbrushes;   int numleafbrushes;
    const q3dmodel_t        *models;        int nummodels;
    const q3dbrush_t        *brushes;       int numbrushes;
    const q3dbrushside_t    *brushsides;    int numbrushsides;
    const q3drawvert_t      *verts;         int numverts;
    const int32_t           *indexes;       int numindexes;
    const q3dsurface_t      *surfaces;      int numsurfaces;
    const q3dfog_t          *fogs;          int numfogs;
    const byte              *vis;           int vislen;
    const char              *entities;      int entlen;

    // per shader
    int                     *surfflags;     // Quake II SURF_*
    int                     *surfvalue;
    int                     *contents;      // Quake II CONTENTS_*

    q3surfrange_t           *ranges;        // per surface
    byte                    *surfpane;      // per surface: 1 = A PANE BY THE GAME'S CORNER LIGHT, or NULL

    // how finely each curve span is cut (plan_patch_steps): per surface, the
    // index of its first span (u spans, then v spans) or -1, and the steps
    int                     *patchfirst;
    int                     numpatchspans;
    int                     *clipsteps;     // for collision
    int                     *drawsteps;     // for drawing

    q3array_t               clipplanes;     // cplane_t
    q3array_t               clipbrushes;    // q3clipbrush_t
#if USE_REF
    q3array_t               tris;           // q3tri_t
    q3array_t               tubes;          // float[8]: THIN TUBES
    int                     numfoliage;     // Enemy Territory: places a foliage mesh stands at
    int                     numtufts;       // ... of them lit by their own light (A TUFT'S OWN LIGHT)
    float                   *vertlight;     // per drawvert (A DECAL'S OWN LIGHT), or NULL
    float                   *vertown;       // per drawvert, as q3vtx_t.own (A CUT-OUT'S OWN LIGHT), or NULL
#endif

    // leaf brush lists, in final leaf order
    int                     numoutleafs;
    int                     *leaffirst, *leafcount;
    q3array_t               leafbrushlist;  // int, final brush index

    // vis
    int                     numclusters;
    int                     visrowsize;
    byte                    *viscompressed; // dvis_t, ready to copy
    int                     viscompressedlen;

#if USE_REF
    // welded geometry
    vec3_t                  *weldverts;     int numweldverts;
    int                     (*edges)[2];    int numedges;
    int                     *surfedgeedge;  // per surfedge: edge index
    byte                    *surfedgevert;  // per surfedge: 0 or 1
#endif
} q3load_t;

static void free_load(q3load_t *L)
{
    Z_Free(L->surfflags);
    Z_Free(L->surfvalue);
    Z_Free(L->contents);
    Z_Free(L->ranges);
    Z_Free(L->surfpane);
    Z_Free(L->patchfirst);
    Z_Free(L->clipsteps);
    Z_Free(L->drawsteps);
    array_free(&L->clipplanes);
    array_free(&L->clipbrushes);
#if USE_REF
    array_free(&L->tris);
    array_free(&L->tubes);
    Z_Free(L->weldverts);
    Z_Free(L->edges);
    Z_Free(L->surfedgeedge);
    Z_Free(L->surfedgevert);
    Z_Free(L->vertlight);
    Z_Free(L->vertown);
#endif
    Z_Free(L->leaffirst);
    Z_Free(L->leafcount);
    array_free(&L->leafbrushlist);
    Z_Free(L->viscompressed);
}

static const void *get_lump(q3load_t *L, int lump, size_t elem, int *count)
{
    uint32_t ofs = LittleLong(L->header->lumps[lump].fileofs);
    uint32_t len = LittleLong(L->header->lumps[lump].filelen);

    if ((uint64_t)ofs + len > L->filelen || (elem > 1 && len % elem) || (len && (ofs & 3))) {
        *count = -1;
        return NULL;
    }

    *count = elem ? (int)(len / elem) : (int)len;
    return L->buf + ofs;
}

/*
===============================================================================

FLAGS

===============================================================================
*/

static int translate_contents(int q3)
{
    int c = 0;

    if (q3 & Q3_CONTENTS_SOLID)         c |= CONTENTS_SOLID;
    if (q3 & Q3_CONTENTS_LAVA)          c |= CONTENTS_LAVA;
    if (q3 & Q3_CONTENTS_SLIME)         c |= CONTENTS_SLIME;
    if (q3 & Q3_CONTENTS_WATER)         c |= CONTENTS_WATER;
    if (q3 & Q3_CONTENTS_PLAYERCLIP)    c |= CONTENTS_PLAYERCLIP;
    if (q3 & Q3_CONTENTS_MONSTERCLIP)   c |= CONTENTS_MONSTERCLIP;
    if (q3 & Q3_CONTENTS_DETAIL)        c |= CONTENTS_DETAIL;
    if (q3 & Q3_CONTENTS_TRANSLUCENT)   c |= CONTENTS_TRANSLUCENT;
    if (q3 & Q3_CONTENTS_TRIGGER)       c |= CONTENTS_TRIGGER;  // jump pads' exact touch

    // dropped: FOG (volumes are not drawn as such), AREAPORTAL (areas are
    // flattened), TELEPORTER/JUMPPAD/CLUSTERPORTAL/DONOTENTER/BOTCLIP (Quake
    // III bot routing), NODROP (the client's void floor stands in for it,
    // CL_SetVoidFloor), STRUCTURAL, ORIGIN (never in a BSP)
    return c;
}

static void shader_texinfo_name(const char *shader, char *out, size_t size)
{
    char name[MAX_QPATH];

    Q_strlcpy(name, shader, sizeof(name));
    for (char *p = name; *p; p++)
        if (*p == '\\')
            *p = '/';

    char *dot = strrchr(name, '.');
    char *slash = strrchr(name, '/');
    if (dot && (!slash || dot > slash) &&
        (!Q_stricmp(dot, ".tga") || !Q_stricmp(dot, ".jpg") || !Q_stricmp(dot, ".png")))
        *dot = 0;

    // The renderers name a wall texture "textures/" + name + ".wal" and
    // normalize the path, so this names the shader itself either way.
    if (!Q_strncasecmp(name, "textures/", 9))
        Q_strlcpy(out, name + 9, size);
    else
        Q_concat(out, size, "../", name);
}

/* A LIQUID BY ITS STAGES (2026-12-10; map_et_liquid_stages, 1). Enemy
   Territory's water is a sheet like any other see-through surface: oasis's
   pool (textures/liquids_sd/siwa_water) is a dark teal image blended at about
   half, and ripple images added faintly over it - one of them stretched a
   hundred times across the pool, at 0.3. As the engine's own water it got no
   stage program, and its first added stage became the material's glow at full
   strength and at the surface's own scale: an opaque, purple tiled pattern
   where the game has smooth grey water with the bottom showing through. So in
   an Enemy Territory map a water or slime shader whose first stage blends is
   not the engine's water: it keeps its contents (swimming, the view under
   it), and is drawn stage by stage as glass or a decal is. A liquid whose
   first stage is opaque is not this one: lit by the lightmap it is drawn
   solid by its stages (A SOLID LIQUID BY ITS STAGES, below), unlit it stays
   the engine's water (etl_beach's sea, and its pt_water_density in
   maps/et/etl_beach.cfg); so does every Quake III map's.
   0 = all as the engine's water. */
static bool q3_liquid_map_is_et;

bool BSP_Q3_IsEnemyTerritory(void)
{
    return q3_liquid_map_is_et;
}

bool BSP_Q3_LiquidByStages(const q3shader_t *sh)
{
    return q3_liquid_map_is_et && sh && sh->translucent && !sh->no_draw &&
           (sh->content_flags & (Q3_CONTENTS_WATER | Q3_CONTENTS_SLIME)) &&
           Cvar_Get("map_et_liquid_stages", "1", 0)->integer;
}

/* A SOLID LIQUID BY ITS STAGES (2026-12-17; map_et_opaque_liquid_stages, 1 =
   on, Enemy Territory maps only, read at map load; 0 = the engine's water as
   before). etl_warbell's river (textures/etl_warbell/water, on the "river"
   script_mover, brush model *55) is not see-through in the game at all: an
   opaque blue image first (water_dark.tga, rgbGen identity, no blendFunc),
   foam blended over it by the map's vertex alpha, and the lightmap multiplied
   in - a dark blue river. Its first stage does not blend, so it was not A
   LIQUID BY ITS STAGES (above) but the engine's water, and plain water never
   shows its own picture, it only reflects and refracts (reflect_refract.rgen).
   The moat under it is deep and dark: a black channel with a faint mirror of
   the castle wall, 10,11,11 where the game shows 13,14,16 (the real-game
   review, finding 100; pictures/rg8). So a water or slime shader whose first
   stage covers what is behind it and which has the lightmap in its stages is
   drawn stage by stage as a wall is: kind REGULAR with its program
   (material.c, q3stages.c vkpt_q3_wants_program), lit by our light where the
   game multiplied its lightmap. It keeps its contents - swimming, the view
   under it - which the BSP's own flags give (translate_contents).

   One-sided, as the game draws it (no "cull none"): the camera's rays cull
   back faces, and neither a world face nor a brush model without a cut-out
   is traced two-sided (vertex_buffer.c: no CULL_DISABLE on their instances;
   bsp_mesh.c face_has_back turns no copy round for it). That matters twice
   here. From under the river the eye sees no river but its "water_inside"
   clone (q3map_cloneShader + q3map_invert: the same plane, facing down, an
   additive sheet the game shows from below), as in the game; and from above
   all there is of that clone is its back, so it does not add itself over the
   river. A cut-out in the same brush model would make all of it two-sided
   (bsp_mesh.c is_model_masked): there is none in warbell's.

   The lightmap is the line. etl_beach's sea (liquids/water_beach_nerve) is
   opaque first too, but nothing in its stages brings light in: drawn by its
   stages it would be shown as it is (q3stages.c SHOWN AS IT IS), a full-bright
   sheet where the game is close to us already. It stays the engine's water,
   with its pt_water_density. On the 24 maps only warbell's water (39 faces)
   and water_black (3) are this; both lose the engine water's reflection,
   refraction and caustics, which the game never had. Not a cut-out (its mask
   would make it, and its brush model, two-sided), not chrome (no program
   draws that: vkpt_q3_wants_program), not lava, not a sky or a portal.
   NOT TESTED in a game yet: the view from under the river (our sun's shadow
   rays do not cull, so the river now shades the moat, which q3map2 lit
   through it - surfaceparm trans), and the mover in motion. */
bool BSP_Q3_OpaqueLiquidByStages(const q3shader_t *sh)
{
    if (!q3_liquid_map_is_et || !sh || sh->translucent || sh->no_draw || sh->alpha_test ||
        sh->chrome || sh->sky || sh->portal || sh->diffuse_stage < 0)
        return false;
    if (!(sh->content_flags & (Q3_CONTENTS_WATER | Q3_CONTENTS_SLIME)) || (sh->content_flags & Q3_CONTENTS_LAVA))
        return false;

    bool lightmapped = false;
    for (int i = 0; i < sh->num_stages; i++)
        if (sh->stages[i].lightmap)
            lightmapped = true;

    return lightmapped && Cvar_Get("map_et_opaque_liquid_stages", "1", 0)->integer != 0;
}

/* A SURFACE BY ITS STAGES (2026-12-10 as A PANE BY ITS STAGES; map_et_glass_stages, 1 = on, Enemy
   Territory maps only; 0 = the old glass). Enemy Territory's window panes are one image
   blended over what is behind them by the image's own alpha
   (textures/sfx/tramglass2: common/dirtymirror2.tga, GL_SRC_ALPHA
   GL_ONE_MINUS_SRC_ALPHA, rgbGen vertex - a 44% grey film). With "glass" in
   the name the material was kind GLASS, and glass is tinted by its base
   image: etl_sp_delivery's control-room pane showed the room behind it at 8
   to 19 where the game shows 48 to 58. Drawn by its stages instead (the
   program's own alpha, per pixel), as the liquids above are. Not a cut-out
   (alphaFunc: the frame painted on a pane, material.c ALPHA GLASS), not a
   liquid. MEASURED over the 16 maps' six limbo cameras (evidence/trial/gs0
   to gs5): three views change, all toward the game - that pane (behind it 62
   to 66, the game 48 to 58; the view 0.95 -> 1.03) and etl_adlernest's hut
   windows, black before, now showing the rooms inside as the game does
   (cameras 0 and 1). NOT TESTED: a pane seen from inside a lit room at night,
   anything in motion.
   WIDENED 2026-12-17 from panes named "glass" to every such surface: one
   image blended over what is behind it by its own alpha (GL_SRC_ALPHA
   GL_ONE_MINUS_SRC_ALPHA, implicitBlend) is drawn as the game draws it
   whatever it is called. With no program it was see-through by a flat two
   thirds all over its square, its alpha left out: railgun's cabin windows lost
   their wooden cross (textures/miltary_wall/window_m03), its icicles were a
   pale sheet (textures/snow/alpha_ice2), and so were raid_final's posters,
   etl_sp_delivery's flags, cobwebs, haze and fog cards and pirates' shoreline -
   52 shaders on the 24 maps (pictures/rg1_cmp, the real-game review). Not a sky
   or a portal, which have their own ways. */
bool BSP_Q3_BlendByStages(const q3shader_t *sh)
{
    if (!q3_liquid_map_is_et || !sh || !sh->translucent || sh->no_draw || sh->alpha_test || sh->sky || sh->portal)
        return false;
    if (sh->content_flags & (Q3_CONTENTS_WATER | Q3_CONTENTS_SLIME | Q3_CONTENTS_LAVA))
        return false;
    if (sh->diffuse_stage < 0 || sh->stages[sh->diffuse_stage].blend != Q3BLEND_BLEND)
        return false;
    return Cvar_Get("map_et_glass_stages", "1", 0)->integer != 0;
}

/* A DECAL BY ITS STAGES (2026-12-10; map_et_decal_stages, 1 = on, Enemy
   Territory maps only; 0 = as before). A decal lying on a wall or floor
   (polygonOffset) whose one image is blended over it by the image's own alpha
   (GL_SRC_ALPHA GL_ONE_MINUS_SRC_ALPHA: textures/etl_decals/edelweiss, the
   "one" and "two" signs, the maps, implicitBlend decals such as
   textures/decals/trim_m01). With one image it had no stage program, so it was
   drawn see-through by a flat two thirds all over its square (translate_shaders
   SURF_TRANS66) - the image's alpha left out: etl_supply's doors wore a pale
   hexagon where the game shows the edelweiss on the wood (the user's review,
   2026-12-10). Drawn by its stages it covers by its alpha per pixel, as the
   panes above do. Not a darkening decal (BSP_Q3_DarkDecal), not an additive
   glow, not a cut-out. */
bool BSP_Q3_DecalByStages(const q3shader_t *sh)
{
    if (!q3_liquid_map_is_et || !sh || !sh->polygon_offset || !sh->translucent || sh->no_draw ||
        sh->alpha_test || sh->additive || sh->dark_cutout)
        return false;
    if (sh->content_flags & (Q3_CONTENTS_WATER | Q3_CONTENTS_SLIME | Q3_CONTENTS_LAVA))
        return false;
    if (sh->diffuse_stage < 0 || sh->stages[sh->diffuse_stage].blend != Q3BLEND_BLEND)
        return false;
    return Cvar_Get("map_et_decal_stages", "1", 0)->integer != 0;
}

/* A FILTER SHEET (2026-12-17; map_et_filter_multiply, 1 = on, Enemy Territory
   maps only; 0 = as before). A see-through shader of one image that only
   multiplies what is behind it by the image's colour - blendFunc filter
   (GL_DST_COLOR GL_ZERO), or GL_ZERO GL_SRC_COLOR, which is the same sum - and
   nothing else: no $lightmap, no second stage, nothing that moves. fueldump's
   frozen river is ice over a sheet of this over its bed:
   textures/fueldump/icelake_bottom, four units under the ice
   (textures/fueldump/icelake_top), is icelake3.tga under "blendfunc filter" -
   the riverbed and the snowy banks under the ice taken down to about two
   thirds, which is the dark river the game shows under the mottled snow. With
   one image and no alpha blend it had no stage program, so translate_shaders
   made it SURF_TRANS66, and seen through the ice - a world face behind a world
   face - the ray through it passed it whole (reflect_refract.rgen, the
   same-model rule): the riverbed showed at its full brightness and the river's
   mottling went flat (pictures/rg8, fueldump view 1: the river's spread 10
   where the game's is 18). Now it is a multiply, as the darkening decal below
   is (material.c A FILTER SHEET): the rays that cross it take its colour on
   what they reach. On the 24 maps this is that shader alone, on 4 faces
   (review_day/fixes/fix13_scan_filter.py); a grime or shadow overlay of this
   form on another map turns from a pale veil into the darkening the game
   draws. Not on Quake III maps, where none has been seen. */
bool BSP_Q3_FilterSheet(const q3shader_t *sh)
{
    if (!q3_liquid_map_is_et || !sh || !sh->translucent || sh->no_draw || sh->alpha_test || sh->sky ||
        sh->portal || sh->animated || sh->num_stages != 1)
        return false;
    if (sh->content_flags & (Q3_CONTENTS_WATER | Q3_CONTENTS_SLIME | Q3_CONTENTS_LAVA))
        return false;
    const q3stage_t *st = &sh->stages[0];
    if (st->lightmap || st->white || st->video || st->env_map || !st->map[0] || st->rgbgen_entity)
        return false;
    // the image's own colour: no rgbGen vertex, const or wave to multiply in with it
    if (st->rgbgen != Q3RGB_DEFAULT && st->rgbgen != Q3RGB_IDENTITY)
        return false;
    if (!((st->src_blend == Q3BF_DST_COLOR && st->dst_blend == Q3BF_ZERO) ||
          (st->src_blend == Q3BF_ZERO && st->dst_blend == Q3BF_SRC_COLOR)))
        return false;
    return Cvar_Get("map_et_filter_multiply", "1", 0)->integer != 0;
}

/* A DARKENING DECAL (2026-12-10; map_q3_decal_multiply, 1 = on, 0 = left out
   as before). A decal (polygonOffset) of one image that only darkens what is
   under it - blendFunc GL_ZERO GL_ONE_MINUS_SRC_COLOR, the q3shader.c
   dark_cutout form: fueldump's and etl_adlernest's tank tracks in the snow
   (textures/snow_sd/snow_track03*), fueldump's river edge. They were left out
   (the black cut-out drew them as black strokes). Now they are multiply decals
   as Doom 3's stains are (material.c apply_q3_shader, primary_rays.rgen
   skip_multiply_decals): the camera ray goes on through to the ground and
   multiplies its albedo by 1 - the image's colour (x rgbGen const). */
bool BSP_Q3_DarkDecal(const q3shader_t *sh)
{
    return sh && sh->polygon_offset && sh->dark_cutout && !sh->no_draw &&
           Cvar_Get("map_q3_decal_multiply", "1", 0)->integer != 0;
}

/* WHICH CUT-OUTS HAVE A LIGHT OF THEIR OWN (A CUT-OUT'S OWN LIGHT, below).
   One image cut out by its alpha (implicitMask, or a colour stage with
   alphaFunc), not blended, with the game's light on it from its corners: rgbGen
   vertex or exactVertex, or an implicit shader on a face the compiler lit at its
   corners (etlegacy tr_shader.c SetImplicitShaderStages: LIGHTMAP_BY_VERTEX -3
   and LIGHTMAP_WHITEIMAGE -2 take CGEN_EXACT_VERTEX; LIGHTMAP_NONE -1 is lit as a
   model is, by the light grid, and is left alone). Never by a surface flag:
   "surfaceparm pointlight" is on water, glass and flames as well, whose corner
   colours the game never shows. Not a liquid, not a sky; not one with a
   $lightmap stage (on a face with none the game draws that stage white); not one
   that reads its corners' alpha, which has the same place to travel in
   (bsp_mesh.c corner_fade).
   ... AND ONE WITH A LIGHTMAP OF ITS OWN AS WELL (map_et_own_light_lightmapped,
   2026-12-19, read as the map loads; 1 by default, 0 = left out, as before). The compiler
   gives a lightmap to every face that has no "nolightmap", whatever its shader
   draws, and a shader that has no $lightmap stage never shows it: the game draws
   rgbGen vertex by the corners' colours on any face (etlegacy tr_bsp.c
   ParseTriSurf, tr_shade.c CGEN_VERTEX). textures/metals_sd/grate_b is such a
   cut-out with a lightmap on etl_braundorf, etl_bergen, battery and etl_supply
   (68 faces; and etl_frostbite's textures/decals/oil_slick, 2); the renderer
   lit it by that lightmap (bsp_mesh.c THE LIGHTMAPS THEMSELVES), whose pool of
   lamplight in the middle of each 64 x 256 strip of etl_braundorf's floor is at
   full light where the game blends its corners' 0.45 to 0.80 across it: the
   floor grates of view 0 at 44 of 255 where the game shows 34, the view 1.031
   of the game's light; etl_bergen view 1's at 33 where it shows 21. 1 = such a
   face keeps its corners' light too, by the same rules; an implicit shader on a
   face with a lightmap draws the lightmap and is left as it is. (The map's file
   is read before its cfgs run - the server's and the client's loads come before
   the renderer's, which finds it loaded - so a mapcvar in maps/et.cfg is too
   late for the map it is read on: set it before the map starts, "+set" on the
   command line or in a config of the player's.) */
bool BSP_Q3_OwnLight(const q3shader_t *sh, int lightmapNum)
{
    if (!q3_liquid_map_is_et || !sh || !sh->alpha_test || sh->translucent || sh->additive ||
        sh->no_draw || sh->sky || sh->portal || sh->chrome || sh->fake_effect || sh->diffuse_stage < 0)
        return false;
    if (lightmapNum >= 0 && (sh->implicit || Cvar_Get("map_et_own_light_lightmapped", "1", 0)->integer <= 0))
        return false;
    if (sh->content_flags & (Q3_CONTENTS_WATER | Q3_CONTENTS_SLIME | Q3_CONTENTS_LAVA | Q3_CONTENTS_FOG))
        return false;
    for (int i = 0; i < sh->num_stages; i++) {
        const q3stage_t *st = &sh->stages[i];
        if (st->lightmap || st->alphagen == Q3ALPHAGEN_VERTEX || st->alphagen == Q3ALPHAGEN_ONE_MINUS_VERTEX)
            return false;
    }
    const q3stage_t *colour = &sh->stages[sh->diffuse_stage];
    if (sh->implicit == Q3IMPLICIT_MASK)
        return lightmapNum == -3 || lightmapNum == -2;
    return colour->rgbgen == Q3RGB_LIGHTING && !colour->rgbgen_diffuse;
}

/* ... AND AN OPAQUE FACE THE COMPILER LIT AT ITS CORNERS (map_et_own_light_opaque,
   2026-12-19, read as the map loads; 1 by default, 0 = left out, as before). The
   game draws a solid face with no lightmap the same way: its picture x its
   corners' colours (etlegacy tr_shader.c SetImplicitShaderStages:
   LIGHTMAP_BY_VERTEX -3 and LIGHTMAP_WHITEIMAGE -2 take CGEN_EXACT_VERTEX, an
   implicitMap or a script with no stages at all as much as an implicitMask), and
   the renderer lit it by the trace, held to the lightmaps gathered by place and
   facing (pt_q3_bake_fill) - the floor and walls round it, which its own shadow
   does not darken as it darkens its corners. radar's bunks (misc_model
   models/mapobjects/props_sd/bunks_sd.md3, bunk_sd1 to 3, implicitMap, -3) have
   0.49 to 0.80 of full light at their corners, and the aisle beside them 0.92
   to 1.00 in its lightmap: the mattresses of view 4 came out 1.11 to 1.17 of
   the game's light with every shine out, the view 1.030 with it. 1 = such a face
   of a triangle model (a misc_model, type 3) keeps its corners' light as a
   cut-out does; 2 = a flat face's too (type 1: one whose lightmap the compiler
   swapped for its corners' colours, -approx). No script at all is the game's
   implicit one. Not one that reads its corners' alpha, nor one with a $lightmap
   stage, as above.
   ... AND ONLY A SMALL ONE (map_et_own_light_opaque_size, read with it; 192 by
   default, 0 = any size). A triangle model's surface is taken only when the
   longest side of its bounds is no more than this many units: the fault is
   one of things about the size of the volume's cells (21 to 72 units) - a
   bunk (110 to 114), a chair, a barrel, a crate - which take in the light of
   the room beside them. A large model the volume does tell apart, and it
   keeps the traced sun's edge across it: battery's sea wall rocks (3591
   units), etl_bergen's cliffs (4193), oasis's tunnels (1634), the tree trunks
   (300 to 700) - and the terrain models of a sky room (capuzzo's mountains,
   models/mapobjects/capuzzo/sky_terrain, 85940; stiglitz_b1's), which have
   no script either and are not a room's furniture. Flat faces (2) are not
   measured: one is a brush's side, small where the compiler chose its corners
   for it.
   ... AND ONE WHOSE $lightmap STAGE THE GAME DRAWS BY ITS CORNERS
   (map_et_own_light_lightmap_stage, read with it; 1 by default, 0 = none, 2026-12-19). A
   shader with a $lightmap stage was left out above on the view that the game
   draws that stage white on a face with no lightmap. It does not: the stage's
   image is white, and its colour the corners' (etlegacy tr_shader.c ParseStage:
   "if shader stage references a lightmap, but no lightmap is present
   (vertex-approximated surfaces), then set cgen to vertex", CGEN_EXACT_VERTEX).
   So such a face is drawn as its picture x its corners' colours, as an
   implicitMap one is. etl_warbell's wall shields (misc_model
   models/mapobjects/etl_props/emblem4: envmap_slate, then emblem4.tga over it,
   then the $lightmap multiplied in; lightmap -3, corners 1 to 96 of 255, the
   oak leaves the brightest) were lit by the trace in their dark recess: view
   0's leaves 38 of 255 where the game shows 58; the game's picture x corner
   colours through its gamma gives 57 (review_day/fixes/b10_panes, gl1full.py).
   1 = a $lightmap stage multiplied in (blendFunc filter) counts as the corners'
   light, when the colour stage takes none of its own (rgbGen identity, or none
   stated). On the 28 maps that adds 258 small triangle-model surfaces at the
   default map_et_own_light_opaque 1: etl_warbell's shields, knights and
   candles, etl_braundorf's shield and candles, the Opel Blitz trucks' parts on
   etl_base and etl_frostbite, etl_bergen's xmetal_m02a pieces, bremen_final's
   vases (review_day/fixes/b10_panes/lmscan.txt); flat faces only under
   map_et_own_light_opaque 2. Cut-outs (BSP_Q3_OwnLight) are left as they are. */
static bool BSP_Q3_OwnLightOpaque(const q3shader_t *sh, int lightmapNum)
{
    if (!q3_liquid_map_is_et || (lightmapNum != -3 && lightmapNum != -2))
        return false;
    if (!sh)
        return true;
    if (sh->alpha_test || sh->translucent || sh->additive || sh->no_draw || sh->sky || sh->portal ||
        sh->chrome || sh->fake_effect || sh->diffuse_stage < 0)
        return false;
    if (sh->content_flags & (Q3_CONTENTS_WATER | Q3_CONTENTS_SLIME | Q3_CONTENTS_LAVA | Q3_CONTENTS_FOG))
        return false;
    const bool by_stage = Cvar_Get("map_et_own_light_lightmap_stage", "1", 0)->integer > 0;
    bool lightmap_stage = false;
    for (int i = 0; i < sh->num_stages; i++) {
        const q3stage_t *st = &sh->stages[i];
        if (st->alphagen == Q3ALPHAGEN_VERTEX || st->alphagen == Q3ALPHAGEN_ONE_MINUS_VERTEX)
            return false;
        if (st->lightmap) {
            // (map_et_own_light_lightmap_stage: one multiplied in, drawn by the corners)
            if (!by_stage || st->env_map || st->blend != Q3BLEND_FILTER)
                return false;
            lightmap_stage = true;
        }
    }
    const q3stage_t *colour = &sh->stages[sh->diffuse_stage];
    if (sh->implicit == Q3IMPLICIT_MAP)
        return true;
    if (lightmap_stage)
        return !sh->implicit && (colour->rgbgen == Q3RGB_DEFAULT || colour->rgbgen == Q3RGB_IDENTITY);
    return colour->rgbgen == Q3RGB_LIGHTING && !colour->rgbgen_diffuse;
}

static void translate_shaders(q3load_t *L)
{
    q3_liquid_map_is_et = LittleLong(L->header->version) == ET_BSPVERSION;
    L->surfflags = Z_Mallocz(sizeof(int) * max(L->numshaders, 1));
    L->surfvalue = Z_Mallocz(sizeof(int) * max(L->numshaders, 1));
    L->contents = Z_Mallocz(sizeof(int) * max(L->numshaders, 1));

    for (int i = 0; i < L->numshaders; i++) {
        const q3dshader_t *in = &L->shaders[i];
        int q3f = LittleLong(in->surfaceFlags);
        int q3c = LittleLong(in->contentFlags);
        int f = 0;

        if (q3f & Q3_SURF_SLICK)    f |= SURF_SLICK;
        if (q3f & Q3_SURF_SKY)      f |= SURF_SKY;
        if (q3f & Q3_SURF_NODRAW)   f |= SURF_NODRAW;
        if (q3c & Q3_CONTENTS_FOG)  f |= SURF_NODRAW;   // a fog volume's face

        L->contents[i] = translate_contents(q3c);

#if USE_REF
        char name[sizeof(in->shader) + 1];
        memcpy(name, in->shader, sizeof(in->shader));
        name[sizeof(in->shader)] = 0;

        const q3shader_t *sh = Q3Shader_Find(name);
        if (sh) {
            if (sh->no_draw && !(f & SURF_SKY))
                f |= SURF_NODRAW;

            // (not an Enemy Territory liquid drawn by its stages: a see-through
            // one is a blended sheet as the rest below are, a solid one gets no
            // flag at all and is a wall - A SOLID LIQUID BY ITS STAGES)
            if ((sh->content_flags & (Q3_CONTENTS_WATER | Q3_CONTENTS_SLIME)) &&
                !BSP_Q3_LiquidByStages(sh) && !BSP_Q3_OpaqueLiquidByStages(sh)) {
                f |= SURF_WARP | SURF_TRANS33;      // Quake II water and slime
            } else if (sh->content_flags & Q3_CONTENTS_LAVA) {
                f |= SURF_WARP;
            } else if (sh->translucent && !(f & SURF_SKY)) {
                // see-through: an additive effect reads as faint, a blended
                // surface as mostly there (bsp_mesh.c create_poly's alpha)
                f |= sh->additive ? SURF_TRANS33 : SURF_TRANS66;
            }

            if (sh->surface_light > 0 && !(f & SURF_SKY)) {
                f |= SURF_LIGHT;
                L->surfvalue[i] = (int)sh->surface_light;
            }
        }
#endif

        L->surfflags[i] = f;
    }
}

/*
===============================================================================

CURVES

===============================================================================
*/

static inline void bezier_weights(float t, float w[3])
{
    float s = 1.0f - t;
    w[0] = s * s;
    w[1] = 2.0f * s * t;
    w[2] = t * t;
}

static float span_deviation(const q3drawvert_t *a, const q3drawvert_t *b, const q3drawvert_t *c)
{
    vec3_t mid;
    VectorAdd(a->xyz, c->xyz, mid);
    VectorScale(mid, 0.5f, mid);
    VectorSubtract(b->xyz, mid, mid);
    return VectorLength(mid);
}

// Segments a quadratic span needs so the polyline stays within `tol` of the
// curve: a parabola's chord error falls with the square of the segment count,
// and the curve's own deviation from its chord is half the control point's.
static int span_steps(float deviation, float tol)
{
    if (tol < 0.01f)
        tol = 0.01f;
    int n = (int)ceilf(sqrtf(deviation * 0.5f / tol));
    return clamp(n, 1, Q3_CURVE_MAX_STEPS);
}

/*
CURVES THAT MEET ARE CUT THE SAME WAY ALONG THE EDGE THEY SHARE.

How finely a span is cut comes from how far the curve bends: the most any row of
the patch strays from its chord. Two patches that meet along an edge (an arch and
the strip that caps it, the halves of a pipe) each used to work that out from
their OWN rows. So one could cut the shared edge into 6 and the other into 4. The
edge then had points on one side that the other side lacked, and light came
through the slivers between them: the bright seams along curved edges (Matt,
2026-11-16).

So the whole map is planned first. Every span of every patch is a node. The two
patch edges a span ends on are looked up by their three control points, either
way round. Spans that meet across an edge are joined, and so is everything joined
to those. Each group takes the finest cut any member needs. A curve meeting a
flat brush face is not covered: a brush face has no curve to plan.
*/
typedef struct {
    int     key[9];     // the edge's three control points, in 1/8 units, one fixed way round
    int     node;       // the span it bounds
} q3edgekey_t;

static int edgekey_cmp(const void *a, const void *b)
{
    const int *ka = ((const q3edgekey_t *)a)->key, *kb = ((const q3edgekey_t *)b)->key;
    for (int i = 0; i < 9; i++)
        if (ka[i] != kb[i])
            return ka[i] < kb[i] ? -1 : 1;
    return 0;
}

// false for an edge pinched to a point (a cone's tip), which would join every
// patch that meets there
static bool edge_key(q3edgekey_t *k, const q3drawvert_t *a, const q3drawvert_t *b,
                     const q3drawvert_t *c, int node)
{
    const q3drawvert_t *p[3] = { a, b, c };
    int q[3][3];

    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            q[i][j] = (int)floorf(p[i]->xyz[j] * 8.0f + 0.5f);

    int order = 0;
    for (int j = 0; j < 3 && !order; j++)
        order = (q[0][j] > q[2][j]) - (q[0][j] < q[2][j]);
    if (!order)
        return false;

    for (int i = 0; i < 3; i++) {
        const int *src = q[order > 0 ? 2 - i : i];
        for (int j = 0; j < 3; j++)
            k->key[i * 3 + j] = src[j];
    }
    k->node = node;
    return true;
}

static int span_root(int *parent, int n)
{
    while (parent[n] != n) {
        parent[n] = parent[parent[n]];
        n = parent[n];
    }
    return n;
}

static bool validate_patch(const q3dsurface_t *s, int numverts);

static bool patch_surface(const q3load_t *L, int i)
{
    const q3dsurface_t *s = &L->surfaces[i];
    int shader = LittleLong(s->shaderNum);

    return LittleLong(s->surfaceType) == Q3_MST_PATCH &&
           shader >= 0 && shader < L->numshaders &&
           validate_patch(s, L->numverts);
}

// The steps of every patch span (L->patchfirst) at tolerance `tol`. Caller frees.
static int *plan_patch_steps(const q3load_t *L, float tol)
{
    int total = L->numpatchspans;
    int *steps = Z_Malloc(sizeof(int) * max(total, 1));
    int *parent = Z_Malloc(sizeof(int) * max(total, 1));
    int *finest = Z_Mallocz(sizeof(int) * max(total, 1));
    q3edgekey_t *keys = Z_Malloc(sizeof(q3edgekey_t) * max(total * 2, 1));
    int numkeys = 0;

    for (int i = 0; i < L->numsurfaces; i++) {
        int base = L->patchfirst[i];
        if (base < 0)
            continue;

        const q3dsurface_t *s = &L->surfaces[i];
        const q3drawvert_t *ctrl = L->verts + LittleLong(s->firstVert);
        int w = LittleLong(s->patchWidth), h = LittleLong(s->patchHeight);
        int uspans = (w - 1) / 2, vspans = (h - 1) / 2;

        for (int su = 0; su < uspans; su++) {
            int node = base + su;
            float dev = 0;
            for (int r = 0; r < h; r++) {
                const q3drawvert_t *row = ctrl + r * w + su * 2;
                dev = max(dev, span_deviation(&row[0], &row[1], &row[2]));
            }
            steps[node] = span_steps(dev, tol);
            parent[node] = node;

            // the patch's first and last rows are the edges this span cuts
            for (int e = 0; e < 2; e++) {
                const q3drawvert_t *row = ctrl + (e ? h - 1 : 0) * w + su * 2;
                if (edge_key(&keys[numkeys], &row[0], &row[1], &row[2], node))
                    numkeys++;
            }
        }

        for (int sv = 0; sv < vspans; sv++) {
            int node = base + uspans + sv;
            float dev = 0;
            for (int c = 0; c < w; c++) {
                const q3drawvert_t *col = ctrl + sv * 2 * w + c;
                dev = max(dev, span_deviation(&col[0], &col[w], &col[w * 2]));
            }
            steps[node] = span_steps(dev, tol);
            parent[node] = node;

            for (int e = 0; e < 2; e++) {
                const q3drawvert_t *col = ctrl + sv * 2 * w + (e ? w - 1 : 0);
                if (edge_key(&keys[numkeys], &col[0], &col[w], &col[w * 2], node))
                    numkeys++;
            }
        }
    }

    qsort(keys, numkeys, sizeof(keys[0]), edgekey_cmp);
    for (int k = 1; k < numkeys; k++) {
        if (edgekey_cmp(&keys[k - 1], &keys[k]))
            continue;
        int a = span_root(parent, keys[k - 1].node), b = span_root(parent, keys[k].node);
        if (a != b)
            parent[a] = b;
    }

    for (int n = 0; n < total; n++) {
        int r = span_root(parent, n);
        finest[r] = max(finest[r], steps[n]);
    }
    for (int n = 0; n < total; n++)
        steps[n] = finest[span_root(parent, n)];

    Z_Free(keys);
    Z_Free(finest);
    Z_Free(parent);
    return steps;
}

// The grid of points a patch tessellates to, each span cut as planned
// (plan_patch_steps); with `own`, each point's own light from its control
// points' colours (A CURVE LIT AT ITS CORNERS, build_patch). Caller frees.
static q3vtx_t *tessellate_patch(const q3drawvert_t *ctrl, int width, int height,
                                 const int *usteps, const int *vsteps, int *cols_p, int *rows_p, bool own)
{
    int uspans = (width - 1) / 2, vspans = (height - 1) / 2;
    int cols = 1, rows = 1;

    for (int su = 0; su < uspans; su++)
        cols += usteps[su];
    for (int sv = 0; sv < vspans; sv++)
        rows += vsteps[sv];

    // the span and parameter of every grid column and row
    int *colspan = Z_Malloc(sizeof(int) * (cols + rows));
    int *rowspan = colspan + cols;
    float *colt = Z_Malloc(sizeof(float) * (cols + rows));
    float *rowt = colt + cols;

    int k = 0;
    for (int su = 0; su < uspans; su++)
        for (int i = 0; i < usteps[su]; i++, k++) {
            colspan[k] = su;
            colt[k] = (float)i / usteps[su];
        }
    colspan[k] = uspans - 1;
    colt[k] = 1.0f;

    k = 0;
    for (int sv = 0; sv < vspans; sv++)
        for (int i = 0; i < vsteps[sv]; i++, k++) {
            rowspan[k] = sv;
            rowt[k] = (float)i / vsteps[sv];
        }
    rowspan[k] = vspans - 1;
    rowt[k] = 1.0f;

    q3vtx_t *grid = Z_Mallocz(sizeof(q3vtx_t) * cols * rows);

    for (int r = 0; r < rows; r++) {
        float wv[3];
        bezier_weights(rowt[r], wv);

        for (int c = 0; c < cols; c++) {
            float wu[3], peak = 0.0f;
            bezier_weights(colt[c], wu);

            q3vtx_t *out = &grid[r * cols + c];
            const q3drawvert_t *base = ctrl + rowspan[r] * 2 * width + colspan[c] * 2;

            for (int i = 0; i < 3; i++) {
                for (int j = 0; j < 3; j++) {
                    const q3drawvert_t *cp = base + i * width + j;
                    float w = wv[i] * wu[j];
                    VectorMA(out->xyz, w, cp->xyz, out->xyz);
                    out->st[0] += w * cp->st[0];
                    out->st[1] += w * cp->st[1];
                    out->lm[0] += w * cp->lightmap[0];
                    out->lm[1] += w * cp->lightmap[1];
                    VectorMA(out->normal, w, cp->normal, out->normal);
                    out->alpha += w * cp->color[3] * (1.0f / 255);
                    // (each control point held to full light first, as the game holds a
                    // corner's colour before it carries it across the curve)
                    peak += w * min(max(cp->color[0], max(cp->color[1], cp->color[2])), 64);
                }
            }
            VectorNormalize(out->normal);
            out->light = 1.0f;
            // (curves are not given their own light: A CUT-OUT'S OWN LIGHT - unless `own`,
            // 1 + the light, 64 of 255 full, as own_light_of has it)
            out->own = own ? 1.0f + min(max(peak, 0.0f), 64.0f) * (1.0f / 64) : 0.0f;
        }
    }

    Z_Free(colspan);
    Z_Free(colt);

    *cols_p = cols;
    *rows_p = rows;
    return grid;
}

// Orders (a, b, c) so the triangle faces the way its vertex normals do, in
// Quake's winding (front normal = cross(c - a, b - a)). False if degenerate.
static bool orient_triangle(const q3vtx_t **a, const q3vtx_t **b, const q3vtx_t **c)
{
    vec3_t e1, e2, n, vn;

    VectorSubtract((*b)->xyz, (*a)->xyz, e1);
    VectorSubtract((*c)->xyz, (*a)->xyz, e2);
    CrossProduct(e2, e1, n);

    if (VectorLength(n) < 0.001f)
        return false;

    VectorAdd((*a)->normal, (*b)->normal, vn);
    VectorAdd(vn, (*c)->normal, vn);
    if (DotProduct(vn, n) < 0) {
        const q3vtx_t *t = *b;
        *b = *c;
        *c = t;
    }
    return true;
}

/* THE BSP'S OWN WINDING (2026-12-17). The game draws and culls a face, a model
   soup or a foliage mesh by its index order and never looks at the vertex
   normals; orient_triangle above turned a triangle round whenever its normals
   pointed the other way. Many map models (.ase rocks, telephones, ivy...) have
   such normals on many faces - etl_bergen's distant island 146 of its 305
   triangles, up to 1360 triangles on etl_warbell - and primary and sky-portal
   rays cull back faces, so faces the game draws facing the eye vanished:
   bergen's island top showed the fogged sea through it, etl_ice's mountain a
   pink wedge of the portal's sky. Now the stored order is kept (it agrees with
   the plane normal on 46700 of 46710 planar triangles of etl_bergen), and a
   triangle whose normals point against it has them turned instead, for this
   copy of it, so it shades as the face that is drawn. Patches keep
   orient_triangle: their tessellation has no winding of its own.
   map_q3_keep_winding 0 = the old way, for A/B. */
static bool keep_winding(void)
{
    return Cvar_Get("map_q3_keep_winding", "1", 0)->integer != 0;
}

static bool face_triangle(q3vtx_t *v)
{
    vec3_t e1, e2, n, vn;

    VectorSubtract(v[1].xyz, v[0].xyz, e1);
    VectorSubtract(v[2].xyz, v[0].xyz, e2);
    CrossProduct(e2, e1, n);

    if (VectorLength(n) < 0.001f)
        return false;

    VectorAdd(v[0].normal, v[1].normal, vn);
    VectorAdd(vn, v[2].normal, vn);
    if (DotProduct(vn, n) < 0) {
        for (int k = 0; k < 3; k++)
            VectorInverse(v[k].normal);
    }
    return true;
}

static bool add_clip_plane(cplane_t *planes, int *count, const vec3_t normal, float dist)
{
    for (int i = 0; i < *count; i++) {
        if (DotProduct(planes[i].normal, normal) > 0.9999f && fabsf(planes[i].dist - dist) < 0.01f)
            return false;
    }
    if (*count >= Q3_MAX_FACET_PLANES)
        return false;

    cplane_t *p = &planes[(*count)++];
    memset(p, 0, sizeof(*p));
    VectorCopy(normal, p->normal);
    p->dist = dist;
    SetPlaneType(p);
    SetPlaneSignbits(p);
    return true;
}

static bool is_supporting(const vec3_t normal, float dist, const vec3_t *pts, int numpts)
{
    for (int i = 0; i < numpts; i++)
        if (DotProduct(pts[i], normal) > dist + 0.01f)
            return false;
    return true;
}

// A facet of a curve as a brush: the facet's own plane, a parallel one
// Q3_FACET_THICKNESS behind, its three edges, then the bevels that keep a box
// sweeping past an edge from catching on the plane's extension - the axial
// ones, and every edge crossed with every axis that supports the slab.
static void add_facet_brush(q3load_t *L, const vec3_t p0, const vec3_t p1, const vec3_t p2, int shader)
{
    const float *p[3] = { p0, p1, p2 };
    cplane_t planes[Q3_MAX_FACET_PLANES];
    vec3_t pts[6], n, e1, e2, tmp;
    int count = 0;

    VectorSubtract(p1, p0, e1);
    VectorSubtract(p2, p0, e2);
    CrossProduct(e2, e1, n);
    if (VectorNormalize(n) < 0.001f)
        return;

    float d = DotProduct(n, p0);

    for (int i = 0; i < 3; i++) {
        VectorCopy(p[i], pts[i]);
        VectorMA(p[i], -Q3_FACET_THICKNESS, n, pts[i + 3]);
    }

    add_clip_plane(planes, &count, n, d);
    VectorNegate(n, tmp);
    add_clip_plane(planes, &count, tmp, -(d - Q3_FACET_THICKNESS));

    for (int i = 0; i < 3; i++) {
        const float *a = p[i], *b = p[(i + 1) % 3], *c = p[(i + 2) % 3];
        vec3_t edge, en;
        VectorSubtract(b, a, edge);
        CrossProduct(edge, n, en);
        if (VectorNormalize(en) < 0.0001f)
            continue;
        VectorSubtract(c, a, tmp);
        if (DotProduct(en, tmp) > 0)
            VectorNegate(en, en);
        add_clip_plane(planes, &count, en, DotProduct(en, a));
    }

    // axial bevels
    for (int axis = 0; axis < 3; axis++) {
        for (int sign = -1; sign <= 1; sign += 2) {
            vec3_t an = { 0, 0, 0 };
            float best = -FLT_MAX;
            an[axis] = (float)sign;
            for (int i = 0; i < 6; i++)
                best = max(best, DotProduct(pts[i], an));
            add_clip_plane(planes, &count, an, best);
        }
    }

    // edge bevels: the three facet edges and the slab's depth direction, each
    // crossed with each axis, through a point of that edge
    for (int e = 0; e < 4; e++) {
        vec3_t dir;
        if (e < 3)
            VectorSubtract(p[(e + 1) % 3], p[e], dir);
        else
            VectorCopy(n, dir);

        for (int axis = 0; axis < 3; axis++) {
            vec3_t a = { 0, 0, 0 }, bn;
            a[axis] = 1;
            CrossProduct(dir, a, bn);
            if (VectorNormalize(bn) < 0.0001f)
                continue;

            for (int sign = 0; sign < 2; sign++) {
                if (sign)
                    VectorNegate(bn, bn);
                // through any facet corner the bevel can rest on
                for (int v = 0; v < 3; v++) {
                    if (e < 3 && v != e)
                        continue;
                    float bd = DotProduct(bn, p[v]);
                    if (is_supporting(bn, bd, (const vec3_t *)pts, 6))
                        add_clip_plane(planes, &count, bn, bd);
                }
            }
        }
    }

    q3clipbrush_t *brush = array_push(&L->clipbrushes);
    brush->firstplane = L->clipplanes.count;
    brush->numplanes = count;
    brush->shader = shader;
    ClearBounds(brush->mins, brush->maxs);
    for (int i = 0; i < 6; i++) {
        AddPointToBounds(pts[i], brush->mins, brush->maxs);
        VectorCopy(pts[i], brush->pts[i]);
    }

    for (int i = 0; i < count; i++)
        *(cplane_t *)array_push(&L->clipplanes) = planes[i];
}

static bool validate_patch(const q3dsurface_t *s, int numverts)
{
    int w = LittleLong(s->patchWidth), h = LittleLong(s->patchHeight);
    int nv = LittleLong(s->numVerts), fv = LittleLong(s->firstVert);

    if (w < 3 || h < 3 || !(w & 1) || !(h & 1))
        return false;
    if (w > Q3_CURVE_MAX_CONTROL || h > Q3_CURVE_MAX_CONTROL)
        return false;
    if (w * h != nv || fv < 0 || fv + nv > numverts)
        return false;
    return true;
}

#if USE_REF
static bool dark_decal_left_out(const q3load_t *L, int shader);

/* A CURVE LIT AT ITS CORNERS (map_et_own_light_curves, 2026-12-20, read as the
   map loads with map_et_own_light_opaque; 1 by default, 0 = none, as before). A
   patch the compiler lit at its control points (lightmap -3 or -2) is drawn by
   the game as its picture x those points' colours, carried across the curve as
   its points are (etlegacy tr_curve.c LerpDrawVert), and was lit here by the
   trace, held to the lightmaps gathered by place and facing - where that volume
   has an edge, with the traced sun's shadow. oasis view 0's arch: the curved
   stucco above it (textures/egypt_walls_sd/stucco07a and its trims, implicitMap,
   -3) showed a straight-edged wedge of traced shadow about 13% darker than the
   lightmapped wall beside it, where the game shows the wall even. 1 = an opaque
   curve that BSP_Q3_OwnLightOpaque would take as a flat face or a model keeps
   its points' light, as a triangle model does. */
static bool curve_own_light(const q3load_t *L, const q3dsurface_t *s, int shader)
{
    if (LittleLong(L->header->version) != ET_BSPVERSION || !Cvar_Get("map_et_own_light", "1", 0)->integer ||
        Cvar_Get("map_et_own_light_opaque", "1", 0)->integer <= 0 || Cvar_Get("map_et_own_light_curves", "1", 0)->integer <= 0)
        return false;
    if (shader < 0 || shader >= L->numshaders)
        return false;
    char name[sizeof(L->shaders[0].shader) + 1];
    memcpy(name, L->shaders[shader].shader, sizeof(L->shaders[shader].shader));
    name[sizeof(name) - 1] = 0;
    return BSP_Q3_OwnLightOpaque(Q3Shader_Find(name), LittleLong(s->lightmapNum));
}
#endif

#if USE_REF
static void note_thin_tube(q3load_t *L, int surfnum, const q3vtx_t *grid, int cols, int rows);
#endif

static void build_patch(q3load_t *L, int surfnum)
{
    const q3dsurface_t *s = &L->surfaces[surfnum];
    q3surfrange_t *range = &L->ranges[surfnum];
    int shader = LittleLong(s->shaderNum);
    const q3drawvert_t *ctrl = L->verts + LittleLong(s->firstVert);
    int width = LittleLong(s->patchWidth), height = LittleLong(s->patchHeight);
    int cols, rows;
    const int base = L->patchfirst[surfnum], uspans = (width - 1) / 2;

    // collision: solid, playerclip, liquids - whatever the shader's contents say
    bool solid = L->contents[shader] != 0 &&
                 !(LittleLong(L->shaders[shader].surfaceFlags) & Q3_SURF_NONSOLID);

    if (solid) {
        q3vtx_t *grid = tessellate_patch(ctrl, width, height, L->clipsteps + base,
                                         L->clipsteps + base + uspans, &cols, &rows, false);

        range->firstclip = L->clipbrushes.count;
        for (int r = 0; r < rows - 1; r++) {
            for (int c = 0; c < cols - 1; c++) {
                const q3vtx_t *q[4] = {
                    &grid[r * cols + c], &grid[r * cols + c + 1],
                    &grid[(r + 1) * cols + c + 1], &grid[(r + 1) * cols + c]
                };
                for (int t = 0; t < 2; t++) {
                    const q3vtx_t *a = q[0], *b = q[t + 1], *cc = q[t + 2];
                    if (orient_triangle(&a, &b, &cc))
                        add_facet_brush(L, a->xyz, b->xyz, cc->xyz, shader);
                }
            }
        }
        range->numclip = L->clipbrushes.count - range->firstclip;
        Z_Free(grid);
    }

#if USE_REF
    if (L->surfflags[shader] & SURF_NODRAW && !(L->surfflags[shader] & SURF_SKY))
        return;

    /* A darkening decal on a curve (2026-12-10): etl_adlernest's tyre tracks
       by the Allied spawn are patches of textures/snow_sd/snow_track03, the
       shader fueldump's flat tracks use. Faces of it are left out
       (build_trisurf: "BUT NOT ONE THAT ONLY DARKENS"), but patches were drawn,
       and as the black cut-out they came out as black blotches on the road
       where stock ET: Legacy shows faint marks. They are left out the same
       way, with the same switch, until there is a soft darkening to draw them
       with. */
    if (dark_decal_left_out(L, shader))
        return;

    q3vtx_t *grid = tessellate_patch(ctrl, width, height, L->drawsteps + base,
                                     L->drawsteps + base + uspans, &cols, &rows, curve_own_light(L, s, shader));
    note_thin_tube(L, surfnum, grid, cols, rows);

    /* A curved decal is lifted off what it lies on as a flat one is
       (build_trisurf, A DECAL LYING ON ITS WALL): fueldump's tank tracks are
       mostly patches of snow_track03 over the curved snow, and lying on it a
       ray found the snow and never the tracks (2026-12-10). */
    {
        char name[sizeof(L->shaders[shader].shader) + 1];
        memcpy(name, L->shaders[shader].shader, sizeof(L->shaders[shader].shader));
        name[sizeof(name) - 1] = 0;
        const q3shader_t *sh = Q3Shader_Find(name);
        if (sh && sh->polygon_offset) {
            float lift = max(0.f, min(Cvar_Get("map_q3_decal_lift", "0.3", 0)->value, 4.f));
            for (int k = 0; k < cols * rows && lift > 0.f; k++)
                VectorMA(grid[k].xyz, lift, grid[k].normal, grid[k].xyz);
        }
    }

    range->firsttri = L->tris.count;
    for (int r = 0; r < rows - 1; r++) {
        for (int c = 0; c < cols - 1; c++) {
            const q3vtx_t *q[4] = {
                &grid[r * cols + c], &grid[r * cols + c + 1],
                &grid[(r + 1) * cols + c + 1], &grid[(r + 1) * cols + c]
            };
            for (int t = 0; t < 2; t++) {
                const q3vtx_t *a = q[0], *b = q[t + 1], *cc = q[t + 2];
                if (!orient_triangle(&a, &b, &cc))
                    continue;
                q3tri_t *tri = array_push(&L->tris);
                tri->v[0] = *a;
                tri->v[1] = *b;
                tri->v[2] = *cc;
                tri->shader = shader;
                tri->foliage = 0;
                tri->turn = 0;
            }
        }
    }
    range->numtris = L->tris.count - range->firsttri;
    Z_Free(grid);
#endif
}

#if USE_REF
/* THIN TUBES (2026-12-25, review_day/fixes/thin52; vkpt main.c pt_thin_floor). oasis' cables
   from the pole to the roof are curved patches of textures/metal_misc/ametal_m03dm, 9 x 3
   control points: a ring 2 units across, drawn along the cable - real geometry, not a
   cut-out picture, so the far wire's floor (pt_mask_floor) never reaches them. Past ~1000
   units they are thinner than a pixel: the game draws a pixel whole where its centre falls
   on the cable (a bold dark line), ours sees it at a new place each frame and the average is
   a pale grey line. Noted here: a world patch whose every row (or every column) of its
   tessellated grid is a closed ring no wider than Q3_TUBE_RADIUS round its centre, as the
   segments between those centres - each p0, radius, p1 (vkpt main.c fill_thin_tubes,
   primary_rays.rgen thin_tube_snap) */
#define Q3_TUBE_RADIUS  3.0f

static void note_thin_tube(q3load_t *L, int surfnum, const q3vtx_t *grid, int cols, int rows)
{
    const int fs = LittleLong(L->models[0].firstSurface), ns = LittleLong(L->models[0].numSurfaces);
    if (surfnum < fs || surfnum >= fs + ns)
        return;     // a brush model's (a mover's) patch: not where the world is
    for (int dir = 0; dir < 2; dir++) {
        // dir 0: each row of the grid a ring (round its columns), the cable along the rows; 1: the other way
        const int nring = dir ? rows : cols, nalong = dir ? cols : rows;
        if (nring < 4 || nalong < 2 || nalong > 129)
            continue;
        vec3_t centre[129];
        float radius[129], widest = 0.f, length = 0.f;
        bool tube = true;
        for (int a = 0; a < nalong && tube; a++) {
            const q3vtx_t *first = dir ? &grid[a] : &grid[a * cols];
            const q3vtx_t *last = dir ? &grid[(nring - 1) * cols + a] : &grid[a * cols + nring - 1];
            if (Distance(first->xyz, last->xyz) > 0.05f) {
                tube = false;
                break;
            }
            VectorClear(centre[a]);
            for (int k = 0; k < nring - 1; k++)
                VectorAdd(centre[a], (dir ? &grid[k * cols + a] : &grid[a * cols + k])->xyz, centre[a]);
            VectorScale(centre[a], 1.f / (nring - 1), centre[a]);
            radius[a] = 0.f;
            for (int k = 0; k < nring - 1; k++)
                radius[a] = max(radius[a], Distance(centre[a], (dir ? &grid[k * cols + a] : &grid[a * cols + k])->xyz));
            if (radius[a] > Q3_TUBE_RADIUS || radius[a] < 0.05f)
                tube = false;
            widest = max(widest, radius[a]);
            if (a > 0)
                length += Distance(centre[a - 1], centre[a]);
        }
        // a cable, not a knob or a ring: at least four of its widths long
        if (!tube || length < 8.f * widest)
            continue;
        /* as few segments as keep to the axis within a quarter of its radius (a sagging cable
           of 16 rows is 2-4 of them): fewer for vkpt's per-frame list (MAX_THIN_TUBES) */
        for (int a = 0; a + 1 < nalong; ) {
            int b = a + 1;
            for (int c = b + 1; c < nalong; c++) {
                vec3_t ac, ak;
                VectorSubtract(centre[c], centre[a], ac);
                const float acl2 = DotProduct(ac, ac);
                bool straight = acl2 > 1e-4f;
                for (int k = a + 1; k < c && straight; k++) {
                    VectorSubtract(centre[k], centre[a], ak);
                    const float along = DotProduct(ak, ac) / acl2;
                    vec3_t off;
                    VectorMA(ak, -along, ac, off);
                    straight = VectorLength(off) <= 0.25f * widest;
                }
                if (!straight)
                    break;
                b = c;
            }
            if (Distance(centre[a], centre[b]) >= 0.01f) {
                float r = 0.f;
                for (int k = a; k <= b; k++)
                    r = max(r, radius[k]);
                float *t = array_push(&L->tubes);
                VectorCopy(centre[a], t);
                t[3] = r;
                VectorCopy(centre[b], t + 4);
                t[7] = 0.f;
            }
            a = b;
        }
        return;
    }
}

// a polygonOffset decal that only darkens what is under it, while decals are
// lifted (map_q3_decal_lift) and map_q3_decal_dark is 0: not drawn - see
// build_trisurf's "BUT NOT ONE THAT ONLY DARKENS"
static bool dark_decal_left_out(const q3load_t *L, int shader)
{
    char name[sizeof(L->shaders[shader].shader) + 1];

    memcpy(name, L->shaders[shader].shader, sizeof(L->shaders[shader].shader));
    name[sizeof(name) - 1] = 0;
    const q3shader_t *sh = Q3Shader_Find(name);
    return sh && sh->polygon_offset && sh->dark_cutout && !BSP_Q3_DarkDecal(sh) &&
           Cvar_Get("map_q3_decal_lift", "0.3", 0)->value > 0.f &&
           !Cvar_Get("map_q3_decal_dark", "0", 0)->integer;
}

static void vertex_from_draw(const q3drawvert_t *dv, q3vtx_t *out)
{
    VectorCopy(dv->xyz, out->xyz);
    out->st[0] = dv->st[0];
    out->st[1] = dv->st[1];
    out->lm[0] = dv->lightmap[0];
    out->lm[1] = dv->lightmap[1];
    VectorCopy(dv->normal, out->normal);
    out->alpha = dv->color[3] * (1.0f / 255);
    out->light = 1.0f;
    out->own = 0.0f;
    memset(out->tuft, 0, sizeof(out->tuft));
}

/*
A DECAL'S OWN LIGHT (2026-12-16; map_et_decal_light, 1 = on, Enemy Territory
maps only; 0 = as the wall it lies on).

A picture blended over a wall with "rgbGen vertex" (textures/etl_decals/
edelweiss, 11th, oak, the signs) has a lightmap, but its shader never draws it:
the game lights the picture with the light at its few corners alone, blended
across. Mostly that is the wall's light. Where a corner stands in a dark spot it
is not: etl_supply's edelweiss over the gate has 2 and 133 at its corners, 0.47
of full light over the picture where its lightmap has 0.87, and the game shows
it at 63 where the path tracer, lighting it as the wall, showed 90
(etl_adlernest 40 and 57, etl_bergen 41 and 59; the other ten looked at have
the two lights alike and matched).

So each corner is given the share of the light that the game shows there. The
corners' light over the lightmap AT the corner is no use: the lightmap is dark
there too, and the share 1. The share wanted is the one that, blended across the
picture and multiplied by the lightmap, comes nearest the corners' light blended
across: least squares over points spread on the surface's triangles, with a
little pull to the surface's one mean share for what the points do not settle.
The path tracer's own light, shadows and flashes then still play on it
(path_tracer_rgen.h q3_vertex_light). Never over 1.
*/
#define Q3_DECAL_LIGHT_VERTS    64
#define Q3_DECAL_LIGHT_STEPS    12
#define Q3_LIGHTMAP_SIZE        128

typedef struct {
    byte    *rgb;       // w x h x 3, top row first
    int     w, h;
    bool    tried;
} q3lightmap_t;

// a lightmap in a file of its own: an uncompressed TGA, as q3map2 writes them
static void read_lightmap_tga(const char *path, q3lightmap_t *lm)
{
    byte *data;
    const int len = FS_LoadFile(path, (void **)&data);

    if (!data)
        return;
    if (len > 18 && data[2] == 2 && (data[16] == 24 || data[16] == 32)) {
        const int idlen = data[0], step = data[16] / 8;
        const int w = data[12] | (data[13] << 8), h = data[14] | (data[15] << 8);

        if (w > 0 && h > 0 && w <= 4096 && h <= 4096 && (size_t)len >= 18 + idlen + (size_t)w * h * step) {
            const bool top = (data[17] & 0x20) != 0;

            lm->rgb = Z_Malloc((size_t)w * h * 3);
            for (int y = 0; y < h; y++) {
                const byte *from = data + 18 + idlen + (size_t)(top ? y : h - 1 - y) * w * step;
                byte *to = lm->rgb + (size_t)y * w * 3;
                for (int x = 0; x < w; x++, from += step, to += 3) {
                    to[0] = from[2];
                    to[1] = from[1];
                    to[2] = from[0];
                }
            }
            lm->w = w;
            lm->h = h;
        }
    }
    FS_FreeFile(data);
}

// where a map's own lightmap pages are: maps/et/<x>.bsp -> maps/<x>, as the map's
// file is renamed as its pk3 loads and its lightmaps' folder is not
static void lightmap_folder(const char *mapname, char *base, size_t size)
{
    Q_strlcpy(base, mapname, size);
    char *dot = strrchr(base, '.');
    if (dot)
        *dot = 0;
    if (!Q_strncasecmp(base, "maps/et/", 8))
        memmove(base + 5, base + 8, strlen(base + 8) + 1);
}

/* THE LIGHTMAP PAGES, FOR THE RENDERER (2026-12-17; vkpt bsp_mesh.c THE
   LIGHTMAPS THEMSELVES): read again when it asks, not kept here - an etl_ map's
   are eleven pages of 2048 x 2048, 138MB. The file is read again only for
   the pages it holds itself. */
void BSP_Q3_LoadLightmaps(const bsp_t *bsp, byte **pages, int *w, int *h)
{
    const int count = bsp ? min(bsp->q3_numlightmaps, Q3_MAX_LIGHTMAP_PAGES) : 0;
    const size_t size = Q3_LIGHTMAP_SIZE * Q3_LIGHTMAP_SIZE * 3;
    byte *file = NULL;
    const byte *lump = NULL;
    int internal = 0;
    char base[MAX_QPATH];

    for (int n = 0; n < count; n++) {
        pages[n] = NULL;
        w[n] = h[n] = 0;
    }
    if (count <= 0)
        return;
    if (bsp->q3_filelightmaps > 0) {
        const int filelen = FS_LoadFile(bsp->name, (void **)&file);
        if (file && filelen >= (int)sizeof(q3dheader_t)) {
            const q3dheader_t *header = (const q3dheader_t *)file;
            const uint32_t ofs = LittleLong(header->lumps[Q3_LUMP_LIGHTMAPS].fileofs);
            const uint32_t len = LittleLong(header->lumps[Q3_LUMP_LIGHTMAPS].filelen);
            if ((uint64_t)ofs + len <= (uint64_t)filelen) {
                lump = file + ofs;
                internal = (int)(len / size);
            }
        }
    }
    lightmap_folder(bsp->name, base, sizeof(base));
    for (int n = 0; n < count; n++) {
        q3lightmap_t lm;

        memset(&lm, 0, sizeof(lm));
        if (n < internal) {
            lm.rgb = Z_Malloc(size);
            memcpy(lm.rgb, lump + n * size, size);
            lm.w = lm.h = Q3_LIGHTMAP_SIZE;
        } else {
            read_lightmap_tga(va("%s/lm_%04d.tga", base, n), &lm);
        }
        pages[n] = lm.rgb;
        w[n] = lm.w;
        h[n] = lm.h;
    }
    if (file)
        FS_FreeFile(file);
}

// a baked light as the game shows it, 0..1: four times the number, a brighter one
// scaled back to full by its strongest channel (R_ColorShiftLightingBytes)
static float shown_light(const byte *c)
{
    const float peak = max(c[0], max(c[1], c[2])) * (4.0f / 255);
    const float mean = (c[0] + c[1] + c[2]) * (4.0f / (3 * 255));

    return peak > 1.0f ? mean / peak : mean;
}

/*
A PANE BY THE GAME'S CORNER LIGHT (2026-12-17; map_et_pane_light, 1 = on,
Enemy Territory maps only; 2 = the same but never on a decal; 0 = lit by the
path tracer, as before).

A see-through surface drawn by its stages (BSP_Q3_BlendByStages: an image
blended over what is behind it by its own alpha) whose colour stage takes the
map's vertex colours - "rgbGen vertex" or "exactVertex", or an implicitBlend
shader on a face q3map2 lit at its corners (lightmapNum -3), which the game's
SetImplicitShaderStages draws with rgbGen exactVertex - is drawn by the game as
its image times the light baked at its corners, blended across the face, and
nothing else: a lightmap the face may have is never drawn. The path tracer lit
it with its own light instead, about the wall's, and in a window recess that is
a lot more than q3map2 left at the pane's corners. caen2's and radar's windows
(textures/miltary_wall/window_m03, implicitBlend, on the breakable brush
entities *31 and *22) were a milky pale green, 67 and 57, where the game shows
dark glass at 49 and 42 with the room behind it and the wall beside it alike in
both; etl_frostbite's glass blocks (textures/windows/dam_window1_alpha, rgbGen
vertex, corners 0.17 to 0.30 of full light where its unused lightmap has 0.50)
were 43 where the game shows 32 (the real-game review, pictures/rg8,
review_day/water_glass).

So each corner of such a surface carries the light the game shows there -
shown_light, four times the number, a brighter one scaled back by its strongest
channel; one grey number a corner, as a decal's share is - and its stage is
drawn as its image times that light, which the surface gives off, lit by no
light of ours (q3_stages.glsl, Q3P_STAGE_CORNER_LIGHT). The light goes where a
decal's share goes (vertlight, bsp->corner_light), the surface's triangles
marked in bsp->corner_light_shown, and from there into the corner channel
(bsp_mesh.c create_poly, THE CORNER CHANNEL in constants.h). The one rule takes
in every such surface on the 24 maps, the game drawing them all alike:
tramglass2 on 9 of them, safety_glass, the villwin glass, alpha_ice2's icicles
on railgun and etl_frostbite (lighter than the game's since they were drawn by
their stages), raid_final's posters, the iron ornaments (bel_orn_m01) - and the
decals on faces with no lightmap to take a share of, which A DECAL'S OWN LIGHT
cannot reach: fueldump's dirt over its snow (alphatree, cave_floorblend), the
vents and trims of battery, radar and etl_sp_delivery. 2 leaves those decals lit
as their walls are, in case ours and the bake part ways there. A decal on a
lightmapped face keeps its share, under which our light still plays on it.

Not a surface whose corners fade by their alpha (the channel carries that
instead, as for the decals), not a curve (build_patch blends no light), not a
lightingDiffuse stage (a model's light, not its corners'). A brush entity's
faces are the world's: process_bsp_entity draws them from the world's buffer,
so the channel goes with them.

What it costs: these surfaces no longer answer to our light - a flash, a lamp
turned on, the time of day - and where ours is darker than q3map2's bake they
stand out brighter than what is round them. One grey light a corner, so a
coloured bake keeps the image's own hue.
*/
#define Q3_LIGHTMAP_BY_VERTEX   -3  // q3map2: lit at its vertices (the game's LIGHTMAP_BY_VERTEX)
#define Q3_LIGHTMAP_WHITEIMAGE  -2  // ... which the game's implicit shaders draw the same way

static bool pane_by_corner_light(const q3shader_t *sh, int lightmapNum, int mode)
{
    if (!BSP_Q3_BlendByStages(sh))
        return false;
    if (sh->polygon_offset && (lightmapNum >= 0 || mode == 2))
        return false;
    if (sh->implicit)
        return lightmapNum == Q3_LIGHTMAP_BY_VERTEX || lightmapNum == Q3_LIGHTMAP_WHITEIMAGE;
    const q3stage_t *st = &sh->stages[sh->diffuse_stage];
    return st->rgbgen == Q3RGB_LIGHTING && !st->rgbgen_diffuse;
}

static void build_pane_light(q3load_t *L)
{
    const int mode = Cvar_Get("map_et_pane_light", "2", 0)->integer;   // 2 by default: decals (polygonOffset) left out (the review, 2026-12-17)
    const bool list = Cvar_Get("map_et_pane_light_list", "0", 0)->integer != 0;
    int done = 0, left = 0;

    if (LittleLong(L->header->version) != ET_BSPVERSION || mode <= 0)
        return;

    for (int i = 0; i < L->numsurfaces; i++) {
        const q3dsurface_t *s = &L->surfaces[i];
        const int shader = LittleLong(s->shaderNum), type = LittleLong(s->surfaceType), n = LittleLong(s->lightmapNum);
        const int fv = LittleLong(s->firstVert), nv = LittleLong(s->numVerts);
        char name[sizeof(L->shaders[0].shader) + 1];

        // (1 a flat face, 3 triangles)
        if ((type != 1 && type != 3) || shader < 0 || shader >= L->numshaders)
            continue;
        if (fv < 0 || nv < 3 || fv + nv > L->numverts)
            continue;
        memcpy(name, L->shaders[shader].shader, sizeof(L->shaders[shader].shader));
        name[sizeof(name) - 1] = 0;
        if (!pane_by_corner_light(Q3Shader_Find(name), n, mode))
            continue;
        bool whole = true;
        for (int k = 0; whole && k < nv; k++)
            whole = L->verts[fv + k].color[3] == 255;
        if (!whole) {
            left++;
            continue;
        }

        if (!L->vertlight) {
            L->vertlight = Z_Malloc(sizeof(float) * L->numverts);
            for (int k = 0; k < L->numverts; k++)
                L->vertlight[k] = 1.0f;
        }
        if (!L->surfpane)
            L->surfpane = Z_Mallocz(max(L->numsurfaces, 1));
        for (int k = 0; k < nv; k++)
            L->vertlight[fv + k] = shown_light(L->verts[fv + k].color);
        L->surfpane[i] = 1;
        done++;
        if (list)
            Com_Printf("  pane %s at %.0f %.0f %.0f (lightmap %d): light %.2f %.2f %.2f %.2f\n", name,
                       L->verts[fv].xyz[0], L->verts[fv].xyz[1], L->verts[fv].xyz[2], n,
                       L->vertlight[fv], L->vertlight[fv + 1], L->vertlight[fv + 2], nv > 3 ? L->vertlight[fv + 3] : 0.0f);
    }
    if (done || left)
        Com_Printf("Enemy Territory map: %d see-through surfaces drawn by the light at their corners, %d left lit by ours (their corners fade)\n",
                   done, left);
}

// A x = b, n x n, positive definite; A and b are used up
static bool solve_linear(double *A, double *b, int n)
{
    for (int i = 0; i < n; i++) {
        const double pivot = A[i * n + i];
        if (pivot < 1e-12)
            return false;
        for (int r = i + 1; r < n; r++) {
            const double f = A[r * n + i] / pivot;
            if (f == 0.0)
                continue;
            for (int c = i; c < n; c++)
                A[r * n + c] -= f * A[i * n + c];
            b[r] -= f * b[i];
        }
    }
    for (int i = n - 1; i >= 0; i--) {
        for (int c = i + 1; c < n; c++)
            b[i] -= A[i * n + c] * b[c];
        b[i] /= A[i * n + i];
    }
    return true;
}

static bool decal_light_surface(const q3load_t *L, const q3dsurface_t *s, const q3lightmap_t *lm, float *out)
{
    const int fv = LittleLong(s->firstVert), nv = LittleLong(s->numVerts);
    const int fi = LittleLong(s->firstIndex), ni = LittleLong(s->numIndexes);
    const q3drawvert_t *verts = L->verts + fv;
    double *A = Z_Mallocz(sizeof(double) * nv * nv), *b = Z_Mallocz(sizeof(double) * nv);
    double total = 0.0, ll = 0.0, lv = 0.0;
    bool ok = false;

    for (int t = 0; t + 2 < ni; t += 3) {
        int idx[3];
        vec3_t e1, e2, n;

        for (int k = 0; k < 3; k++) {
            idx[k] = LittleLong(L->indexes[fi + t + k]);
            if (idx[k] < 0 || idx[k] >= nv)
                goto done;
        }
        const q3drawvert_t *v[3] = { &verts[idx[0]], &verts[idx[1]], &verts[idx[2]] };
        const float corner[3] = { shown_light(v[0]->color), shown_light(v[1]->color), shown_light(v[2]->color) };

        VectorSubtract(v[1]->xyz, v[0]->xyz, e1);
        VectorSubtract(v[2]->xyz, v[0]->xyz, e2);
        CrossProduct(e1, e2, n);
        const double weight = VectorLength(n);

        for (int i = 0; i < Q3_DECAL_LIGHT_STEPS; i++)
            for (int j = 0; i + j < Q3_DECAL_LIGHT_STEPS; j++) {
                double w[3];
                w[1] = (i + 1.0 / 3) / Q3_DECAL_LIGHT_STEPS;
                w[2] = (j + 1.0 / 3) / Q3_DECAL_LIGHT_STEPS;
                w[0] = 1.0 - w[1] - w[2];

                double lu = 0.0, lt = 0.0, shown = 0.0;
                for (int k = 0; k < 3; k++) {
                    lu += w[k] * v[k]->lightmap[0];
                    lt += w[k] * v[k]->lightmap[1];
                    shown += w[k] * corner[k];
                }
                const int x = min(max((int)(lu * lm->w), 0), lm->w - 1);
                const int y = min(max((int)(lt * lm->h), 0), lm->h - 1);
                const double under = shown_light(lm->rgb + ((size_t)y * lm->w + x) * 3);

                for (int r = 0; r < 3; r++) {
                    b[idx[r]] += weight * w[r] * under * shown;
                    for (int c = 0; c < 3; c++)
                        A[idx[r] * nv + idx[c]] += weight * w[r] * w[c] * under * under;
                }
                total += weight;
                ll += weight * under * under;
                lv += weight * under * shown;
            }
    }
    if (total > 0.0 && ll > 1e-9) {
        const double mean = lv / ll, pull = 0.02 * ll / nv + 1e-9;

        for (int i = 0; i < nv; i++) {
            A[i * nv + i] += pull;
            b[i] += pull * mean;
        }
        if (solve_linear(A, b, nv)) {
            for (int i = 0; i < nv; i++)
                out[i] = min(max((float)b[i], 0.0f), 1.0f);
            ok = true;
        }
    }
done:
    Z_Free(A);
    Z_Free(b);
    return ok;
}

static void build_decal_light(q3load_t *L, const char *mapname)
{
    int lumplen = 0, numlms = 0, done = 0, left = 0;
    const byte *lump;
    q3lightmap_t *lms;
    char base[MAX_QPATH];

    if (LittleLong(L->header->version) != ET_BSPVERSION || !Cvar_Get("map_et_decal_light", "1", 0)->integer)
        return;
    lump = get_lump(L, Q3_LUMP_LIGHTMAPS, 1, &lumplen);
    const int internal = lump && lumplen > 0 ? lumplen / (Q3_LIGHTMAP_SIZE * Q3_LIGHTMAP_SIZE * 3) : 0;
    for (int i = 0; i < L->numsurfaces; i++)
        numlms = max(numlms, (int)LittleLong(L->surfaces[i].lightmapNum) + 1);
    if (numlms < 1 || numlms > Q3_MAX_LIGHTMAP_PAGES)
        return;
    lms = Z_Mallocz(sizeof(*lms) * numlms);
    lightmap_folder(mapname, base, sizeof(base));

    for (int i = 0; i < L->numsurfaces; i++) {
        const q3dsurface_t *s = &L->surfaces[i];
        const int shader = LittleLong(s->shaderNum), type = LittleLong(s->surfaceType), n = LittleLong(s->lightmapNum);
        const int fv = LittleLong(s->firstVert), nv = LittleLong(s->numVerts);
        const int fi = LittleLong(s->firstIndex), ni = LittleLong(s->numIndexes);
        char name[sizeof(L->shaders[0].shader) + 1];

        // (1 a flat face, 3 triangles)
        if ((type != 1 && type != 3) || n < 0 || shader < 0 || shader >= L->numshaders)
            continue;
        if (fv < 0 || nv < 3 || fv + nv > L->numverts || fi < 0 || ni < 3 || fi + ni > L->numindexes)
            continue;
        memcpy(name, L->shaders[shader].shader, sizeof(L->shaders[shader].shader));
        name[sizeof(name) - 1] = 0;
        const q3shader_t *sh = Q3Shader_Find(name);
        if (!BSP_Q3_DecalByStages(sh) || sh->stages[sh->diffuse_stage].rgbgen != Q3RGB_LIGHTING)
            continue;
        // (the share travels where a corner's alpha does (bsp_mesh.c corner_fade):
        // one that fades by its corners' alpha keeps that instead)
        bool whole = nv <= Q3_DECAL_LIGHT_VERTS;
        for (int k = 0; whole && k < nv; k++)
            whole = L->verts[fv + k].color[3] == 255;
        if (!whole) {
            left++;
            continue;
        }

        q3lightmap_t *lm = &lms[n];
        if (!lm->tried) {
            lm->tried = true;
            if (n < internal) {
                const size_t size = Q3_LIGHTMAP_SIZE * Q3_LIGHTMAP_SIZE * 3;
                lm->rgb = Z_Malloc(size);
                memcpy(lm->rgb, lump + n * size, size);
                lm->w = lm->h = Q3_LIGHTMAP_SIZE;
            } else {
                read_lightmap_tga(va("%s/lm_%04d.tga", base, n), lm);
            }
        }
        if (!lm->rgb) {
            left++;
            continue;
        }
        if (!L->vertlight) {
            L->vertlight = Z_Malloc(sizeof(float) * L->numverts);
            for (int k = 0; k < L->numverts; k++)
                L->vertlight[k] = 1.0f;
        }
        if (decal_light_surface(L, s, lm, L->vertlight + fv)) {
            done++;
            if (Cvar_Get("map_et_decal_light_list", "0", 0)->integer)
                Com_Printf("  decal %s at %.0f %.0f %.0f: shares %.2f %.2f %.2f %.2f\n", name,
                           L->verts[fv].xyz[0], L->verts[fv].xyz[1], L->verts[fv].xyz[2],
                           L->vertlight[fv], L->vertlight[fv + 1], L->vertlight[fv + 2], nv > 3 ? L->vertlight[fv + 3] : 0.0f);
        } else {
            left++;
        }
    }
    for (int i = 0; i < numlms; i++)
        Z_Free(lms[i].rgb);
    Z_Free(lms);
    if (done || left)
        Com_Printf("Enemy Territory map: %d decals lit by the light at their corners, %d left as their walls are\n", done, left);
}

/*
A CUT-OUT'S OWN LIGHT (2026-12-17; map_et_own_light, read at load, 1 = kept,
Enemy Territory maps only; the renderer shows it with pt_q3_own_light,
shader/q3_compose.glsl).

The plants, ivy, fences, trusses, grates and barbed wire in an Enemy Territory
map mostly have no lightmap: the compiler lit them at their corners, and the
game shows each as its picture x its corners' colour, four times over and
clipped at full by the brightest channel (etlegacy tr_bsp.c
R_ColorShiftLightingBytes; an implicitMask shader on such a face is
CGEN_EXACT_VERTEX). Any q3map_vertexScale the mapper set is in those colours
already. Here they were lit by the path tracer's light, held to the map's
lightmaps gathered by place and facing (pt_q3_bake_fill, client dynamiclights.c
CL_ETBakeFill) - and the lightmaps there are another surface's: most of these
are "surfaceparm pointlight" or "nolightmap" and are not in that volume at all.
So ivy took the light of the wall it shades, which its own shadow darkens in
the bake (raid_final's hanging plant by the bridge, textures/raid/plant_01: 38
of green where the game shows 64, its own light 0.56 to 0.90 of full and the
wall behind it 0.25 to 0.41); the desert shrubs took the sand's in full sun
under them (et_mor, bush_desert2: 131 107 70 where the game shows 89 69 43);
and a tree's canopy, with nothing lightmapped near it, kept only the light grid
and its own traced shadows (raid_final's tree01_leaves, near black).

So each corner of such a cut-out keeps the light the game shows there, 0..1 of
full light by its brightest channel. Not its hue: there is one half-float a
corner to carry it in (vkpt bsp_mesh.c create_poly), and the renderer takes the
hue from the light round about. Only flat faces and triangle models (types 1
and 3) with no lightmap (or with one: map_et_own_light_lightmapped), whose
shader the game lights by its corners (BSP_Q3_OwnLight). Opaque terrain and
models lit at their corners stay as they were - the volume has them, with its
edges of sunlight - unless map_et_own_light_opaque says otherwise
(BSP_Q3_OwnLightOpaque), and so do curves and foliage (a foliage tuft's light is
its instance's colour: a step of its own).
0 = none kept: every surface as before.
*/
static float own_light_of(const byte *c)
{
    const int peak = max(c[0], max(c[1], c[2]));

    // (64 of 255 is full light, four times over: as the lightmaps are gathered, dynamiclights.c et_bake_triangle)
    return min(peak, 64) * (1.0f / 64);
}

/* ... AND A FLAT FACE AT FULL LIGHT AT EVERY CORNER (map_et_own_light_flat_full,
   read as the map loads; 1 by default, 0 = none, 2026-12-19). Under map_et_own_light_opaque
   1 a flat face lit at its corners is lit by the trace, which on the whole shows
   such faces as the game does (the 7 maps that have them, 35 views: 0.97 to 1.04
   of the game's light over them, review_day/fixes/b10_panes/pred_flat.txt). Not
   where the compiler gave a face more than full light at every corner though the
   face lies in shade: et_village's window reveals (textures/egypt_walls_sd/
   stucco08d, lightmap -3, corners 106 to 213 of 255, four times over in the
   game), which the game shows bright cream, as in sunlight, and the trace dull
   grey in the recess: view 4's top and bottom faces 80 and 105 where the game
   shows 154 and 169. 1 = such a face, every corner at full light or over (its
   strongest channel 64 or more), keeps its corners' light as map_et_own_light_
   opaque 2 would keep it, also under 1: 112 faces on et_village, about 1000 on
   each of battery, fueldump, oasis, radar, railgun and venice, most of them in
   sunlight, where the trace has them at full light already
   (review_day/fixes/b10_panes/pred_flat_sat.txt). */
static bool corners_at_full_light(const q3load_t *L, int fv, int nv)
{
    for (int k = 0; k < nv; k++)
        if (own_light_of(L->verts[fv + k].color) < 1.0f)
            return false;
    return nv > 0;
}

/* ... AND A BLENDED DECAL WITH NO LIGHTMAP (map_et_own_light_decal, read as the
   map loads; 1 by default, 0 = as before, 2026-12-20). A decal drawn by its stages
   (BSP_Q3_DecalByStages: one image blended over a wall or floor by its alpha)
   whose face the compiler lit at its corners ("surfaceparm nolightmap", lightmap
   -3 or -2) and whose image takes those corners' colour (rgbGen vertex): the
   game draws it as its picture x its corners' colours, four times over, as it
   draws a cut-out (etlegacy tr_bsp.c R_ColorShiftLightingBytes, tr_shade.c
   CGEN_VERTEX). It is neither a cut-out (BSP_Q3_OwnLight: alpha-tested only) nor
   opaque (BSP_Q3_OwnLightOpaque), and with no lightmap A DECAL'S OWN LIGHT
   (build_decal_light) passes it by too, so it was lit by the trace alone, which
   no lightmap holds: etl_warbell's papers on the table in the house by the
   church (textures/etl_decals/maps, lightmap -3, corners 14 to 47 of 255, the
   same as the table's lightmap under them) came out 0.61 (the orange note) and
   0.82 (the white sheet) of the game's light, where the table, held to its
   lightmap, is 1.01 - and they did not change with pt_q3_lightmap 0, which takes
   the table to 0.56 (review_day/fixes/q_left). 1 = such a decal keeps its
   corners' light as a cut-out does. Not one that reads its corners' alpha, nor
   one with a $lightmap stage, nor one that fades by its corners' alpha (that
   alpha travels in the same place: bsp_mesh.c corner_fade). */
static bool decal_own_light(const q3load_t *L, const q3shader_t *sh, int lightmapNum, int fv, int nv)
{
    static cvar_t *on;

    if (!on)
        on = Cvar_Get("map_et_own_light_decal", "1", 0);
    if (!on->integer || (lightmapNum != -3 && lightmapNum != -2) || !BSP_Q3_DecalByStages(sh))
        return false;
    const q3stage_t *colour = &sh->stages[sh->diffuse_stage];
    if (colour->rgbgen != Q3RGB_LIGHTING || colour->rgbgen_diffuse)
        return false;
    for (int i = 0; i < sh->num_stages; i++) {
        const q3stage_t *st = &sh->stages[i];
        if (st->lightmap || st->alphagen == Q3ALPHAGEN_VERTEX || st->alphagen == Q3ALPHAGEN_ONE_MINUS_VERTEX)
            return false;
    }
    for (int k = 0; k < nv; k++)
        if (L->verts[fv + k].color[3] != 255)
            return false;
    return true;
}

/* ... AND THE SKY PORTAL'S ROOM, LIT AT ITS CORNERS (map_et_own_light_portal,
   2026-12-19, read as the map loads; 1 by default, 0 = as before). An Enemy Territory sky
   portal (props_skyportal; vkpt cameras.c) is a closed room of the map the game
   draws where its sky is, from the portal's origin. Its hills are models the
   compiler lit at their corners (lightmap -3) with no shader of their own, and
   the game shows each as its picture x its corners' colour, blended across each
   triangle (etlegacy tr_shader.c SetImplicitShaderStages: CGEN_EXACT_VERTEX) -
   no shadow but what the corners hold. Here they were lit by the path tracer's
   sun and sky, which threw the hard shadow of an overhang across stiglitz_b1's
   left mountain (textures/stiglitz/skyportal, 733 corners, a corner's light 0.2
   to 1 of full): view 0's mountain 44 of 255 where the game shows 39, its rows
   under the overhang 27 where the game shows 33 and the slope below 32 to 49
   where it shows 23 to 38. The game's picture x corner light through its gamma
   gives 39.3 there, to a level on every band of rows (review_day/fixes/b8_stig,
   portal_model.py). 1 = such a face in the portal's room - its every corner
   inside the bounds of the leaves the portal's origin sees, a room seeing at
   most an eighth of the map's clusters - keeps its corners' light as a cut-out
   does (A CUT-OUT'S OWN LIGHT, above; pt_q3_own_light), when the game lights it
   by them: an implicit shader (or none) at lightmap -3 or -2, or an opaque one
   whose colour stage is rgbGen vertex or exactVertex with no $lightmap stage.
   etl_ice's room (textures/rock/roc_m01aa, roc_m01p, 880 corners) is reached
   too; no other of the 28 test maps has a portal. */
static bool portal_room_bounds(const q3load_t *L, vec3_t mins, vec3_t maxs)
{
    vec3_t origin;
    bool found = false;

    if (!L->entities || L->entlen <= 0 || !L->numnodes || !L->numleafs || L->vislen < 8)
        return false;
    char *ents = Z_Malloc(L->entlen + 1);
    memcpy(ents, L->entities, L->entlen);
    ents[L->entlen] = 0;
    const char *at = strstr(ents, "\"props_skyportal\"");
    if (at) {
        const char *start = at, *end = strchr(at, '}');
        while (start > ents && *start != '{')
            start--;
        for (const char *k = strstr(start, "\"origin\""); k && (!end || k < end); k = strstr(k + 1, "\"origin\"")) {
            if (sscanf(k + 8, " \"%f %f %f\"", &origin[0], &origin[1], &origin[2]) == 3) {
                found = true;
                break;
            }
        }
    }
    Z_Free(ents);
    if (!found)
        return false;

    // the leaf the origin is in, and the clusters its own (unpatched) PVS row holds
    int n = 0;
    for (int steps = 0; n >= 0 && steps < L->numnodes; steps++) {
        if (n >= L->numnodes)
            return false;
        const q3dnode_t *node = &L->nodes[n];
        const int pn = LittleLong(node->planeNum);
        if (pn < 0 || pn >= L->numplanes)
            return false;
        const q3dplane_t *p = &L->planes[pn];
        const float d = LittleFloat(p->normal[0]) * origin[0] + LittleFloat(p->normal[1]) * origin[1]
                      + LittleFloat(p->normal[2]) * origin[2] - LittleFloat(p->dist);
        n = LittleLong(node->children[d >= 0 ? 0 : 1]);
    }
    if (n >= 0 || -n - 1 >= L->numleafs)
        return false;
    const int cluster = LittleLong(L->leafs[-n - 1].cluster);
    const int numclusters = LittleLong(((const int32_t *)L->vis)[0]);
    const int rowbytes = LittleLong(((const int32_t *)L->vis)[1]);
    if (cluster < 0 || cluster >= numclusters || rowbytes <= 0 || 8 + (int64_t)numclusters * rowbytes > L->vislen)
        return false;
    const byte *row = L->vis + 8 + (size_t)cluster * rowbytes;

    int seen = 0;
    for (int c = 0; c < numclusters; c++)
        seen += Q_IsBitSet(row, c) || c == cluster;
    if (seen > max(numclusters / 8, 1))
        return false;   // (not a closed room)

    ClearBounds(mins, maxs);
    for (int i = 0; i < L->numleafs; i++) {
        const int c = LittleLong(L->leafs[i].cluster);
        if (c < 0 || c >= numclusters || !(Q_IsBitSet(row, c) || c == cluster))
            continue;
        for (int a = 0; a < 3; a++) {
            mins[a] = min(mins[a], (float)(int32_t)LittleLong(L->leafs[i].mins[a]));
            maxs[a] = max(maxs[a], (float)(int32_t)LittleLong(L->leafs[i].maxs[a]));
        }
    }
    return mins[0] <= maxs[0];
}

// (the game lights it by its corners and draws it opaque: see above)
static bool portal_corner_lit(const q3shader_t *sh, int lightmapNum)
{
    if (lightmapNum >= 0)
        return false;
    if (!sh)
        return lightmapNum == -3 || lightmapNum == -2;
    if (sh->sky || sh->portal || sh->no_draw || sh->translucent || sh->additive || sh->alpha_test ||
        sh->chrome || sh->fake_effect || sh->diffuse_stage < 0 ||
        (sh->content_flags & (Q3_CONTENTS_WATER | Q3_CONTENTS_SLIME | Q3_CONTENTS_LAVA | Q3_CONTENTS_FOG)))
        return false;
    for (int i = 0; i < sh->num_stages; i++) {
        const q3stage_t *st = &sh->stages[i];
        if (st->lightmap || st->alphagen == Q3ALPHAGEN_VERTEX || st->alphagen == Q3ALPHAGEN_ONE_MINUS_VERTEX)
            return false;
    }
    if (sh->implicit == Q3IMPLICIT_MAP)
        return lightmapNum == -3 || lightmapNum == -2;
    const q3stage_t *colour = &sh->stages[sh->diffuse_stage];
    return !sh->implicit && colour->rgbgen == Q3RGB_LIGHTING && !colour->rgbgen_diffuse;
}

/* ... OR A LARGE ONE WHOSE CORNERS' NORMALS ARE NOT ITS FACES'
   (map_et_own_light_opaque_bent, 2026-12-19, read as the map loads with
   map_et_own_light_opaque; 0.42 by default, 0 = none, as before). The size limit
   above leaves a large model to the trace, held to the lightmaps gathered by
   place, on the ground that the game's corner light follows its faces there.
   That holds only where the compiler lit the corners by normals that are the
   faces'. etl_bergen's ten sea rocks and islands
   (textures/temperate_sd/rock_grayvar, misc_models of 722 to 4193 units, no
   script) have corner normals that lie nearly flat whatever the face (the
   area-weighted mean cosine between a face and its corners' normals 0.23 to
   0.40; the next lowest on the 28 test maps, bark_small trunks on etl_supply
   and etl_braundorf, 0.43 to 0.50, and almost every other model over 0.7), so
   their corner light is not the sun on their faces: view 3's island (nearly
   all of its faces look up) has 0.4 to 0.5 of full light over most of it and
   full light on one flank, and the game shows it as one dull fogged shape
   (its picture there goes with the corner light, correlation 0.75, more than
   with the sun on the faces, 0.53). Here it had a bright top over a dark band,
   100 to 105 of 255 over 80 where the game has 88 to 96 and 88: a step at one
   height (about 32 units, 80 over the sea) straight across faces the sun meets
   alike, so not the sun on its faces either; taken to be a step of the
   gathered light it is held to (not shot apart). Lit by its corners it has
   neither. (The "etl_bergen's cliffs (4193)" above are these.) Above 0: a
   triangle model past map_et_own_light_opaque_size is taken as well when that
   mean cosine is under this value. 0.42 takes etl_bergen's rocks and no other
   opaque model on the 28 maps (etl_braundorf's ivy and bushes are under it
   too, but they are cut-outs, lit by their corners already; a model drawn on
   both sides would come out near 0 as well). */
/* ... OR A LARGE ONE THE COMPILER LIT AS POINTS (map_et_own_light_opaque_pointlight,
   2026-12-20, read as the map loads with map_et_own_light_opaque; 1 by default, 0 =
   none, as before). "surfaceparm pointlight" tells the compiler to light a
   model's corners by tracing the map's lights to each of them, its sun's shadows
   with them, and the game shows the model by those corners alone. oasis's pool
   and tunnel banks (models/mapobjects/siwa_tunnels_sd/siwa_tunnel, implicitMap,
   pointlight, shadeangle 180, 200 to 1634 units) were left to the trace past
   the size limit: view 4's steep bank faces in traced shadow at about half the
   game's light and the hollow under the bank lit, where the game, by the
   corners, shows sunlit sand over a dark hollow. 1 = a triangle model past
   map_et_own_light_opaque_size whose shader the compiler saw with pointlight is
   taken as well (on the 28 test maps: the oasis banks, 44 surfaces, and
   battery's sea wall rocks, models/mapobjects/seawall_rocks/rocks, 49). */
static float corner_normals_agree(const q3load_t *L, const q3dsurface_t *s)
{
    const int fv = LittleLong(s->firstVert), nv = LittleLong(s->numVerts);
    const int fi = LittleLong(s->firstIndex), ni = LittleLong(s->numIndexes);
    double sum = 0.0, area = 0.0;

    if (fi < 0 || ni < 3 || fi + ni > L->numindexes)
        return 1.0f;
    for (int t = 0; t + 2 < ni; t += 3) {
        q3vtx_t v[3];
        int k;
        for (k = 0; k < 3; k++) {
            const int idx = LittleLong(L->indexes[fi + t + k]);
            if (idx < 0 || idx >= nv)
                break;
            vertex_from_draw(&L->verts[fv + idx], &v[k]);
        }
        if (k < 3)
            continue;
        // (the face's normal as the game's winding has it: the front is clockwise)
        vec3_t e1, e2, n;
        VectorSubtract(v[2].xyz, v[0].xyz, e1);
        VectorSubtract(v[1].xyz, v[0].xyz, e2);
        CrossProduct(e1, e2, n);
        const float twice = VectorNormalize(n);
        if (twice <= 0.0f)
            continue;
        for (k = 0; k < 3; k++)
            sum += twice * DotProduct(n, v[k].normal) / 3.0;
        area += twice;
    }
    return area > 0.0 ? (float)(sum / area) : 1.0f;
}

/* ... AND A FACE WITH A LIGHTMAP THAT MOVES (map_et_own_light_moving_lightmapped,
   2026-12-20, read as the map loads; 1 by default, 0 = left out, as before). A face
   whose shader moves it (deformVertexes wave, bulge or move) is drawn as a model
   (vkpt q3deform.c), and a model has no place on the lightmap pages
   (bsp_mesh.c THE LIGHTMAPS THEMSELVES): such a face was lit by the trace, held
   to the lightmaps gathered by place and facing, with the sun's traced edge
   across it. oasis's awnings (textures/egypt_props_sd/siwa_canvas1, implicitMap,
   cull disable, a lightmap of its own) showed a dark band of traced shadow on
   view 0 where the game shows the cloth evenly lit by its lightmap. The compiler
   lights such a face's corners as well (its tessSize keeps them close), so 1 =
   an implicit shader's face that moves keeps its corners' light, as a cut-out
   does. A script with stages of its own (water, cobwebs) is left as it is. */
static bool moving_lightmapped(const q3shader_t *sh, int lightmapNum)
{
    if (!q3_liquid_map_is_et || lightmapNum < 0 || !sh || !sh->implicit || !sh->deform_wave || sh->num_deforms <= 0)
        return false;
    if (sh->implicit == Q3IMPLICIT_BLEND || sh->translucent || sh->additive || sh->no_draw || sh->sky || sh->portal ||
        sh->chrome || sh->fake_effect || sh->diffuse_stage < 0)
        return false;
    if (sh->content_flags & (Q3_CONTENTS_WATER | Q3_CONTENTS_SLIME | Q3_CONTENTS_LAVA | Q3_CONTENTS_FOG))
        return false;
    for (int i = 0; i < sh->num_stages; i++)
        if (sh->stages[i].alphagen == Q3ALPHAGEN_VERTEX || sh->stages[i].alphagen == Q3ALPHAGEN_ONE_MINUS_VERTEX)
            return false;
    return true;
}

static void build_own_light(q3load_t *L)
{
    int surfaces = 0, corners = 0, in_room = 0, room_corners = 0;

    if (LittleLong(L->header->version) != ET_BSPVERSION || !Cvar_Get("map_et_own_light", "1", 0)->integer)
        return;
    const bool list = Cvar_Get("map_et_own_light_list", "0", 0)->integer != 0;
    const bool with_lightmap = Cvar_Get("map_et_own_light_lightmapped", "1", 0)->integer > 0;
    const int opaque = Cvar_Get("map_et_own_light_opaque", "1", 0)->integer;
    const float opaque_size = opaque > 0 ? Cvar_Get("map_et_own_light_opaque_size", "192", 0)->value : 0.0f;
    const float opaque_bent = opaque > 0 ? Cvar_Get("map_et_own_light_opaque_bent", "0.42", 0)->value : 0.0f;
    const bool flat_full = opaque > 0 && Cvar_Get("map_et_own_light_flat_full", "1", 0)->integer > 0;
    const bool by_point = opaque > 0 && Cvar_Get("map_et_own_light_opaque_pointlight", "1", 0)->integer > 0;
    const bool moving = Cvar_Get("map_et_own_light_moving_lightmapped", "1", 0)->integer > 0;
    int solid = 0, solid_corners = 0, moved = 0, moved_corners = 0, decals = 0, decal_corners = 0;
    vec3_t room_mins, room_maxs;
    const bool room = Cvar_Get("map_et_own_light_portal", "1", 0)->integer > 0 && portal_room_bounds(L, room_mins, room_maxs);

    for (int i = 0; i < L->numsurfaces; i++) {
        const q3dsurface_t *s = &L->surfaces[i];
        const int shader = LittleLong(s->shaderNum), type = LittleLong(s->surfaceType), n = LittleLong(s->lightmapNum);
        const int fv = LittleLong(s->firstVert), nv = LittleLong(s->numVerts);
        char name[sizeof(L->shaders[0].shader) + 1];

        // (one with a lightmap only by map_et_own_light_lightmapped: BSP_Q3_OwnLight)
        if ((type != Q3_MST_PLANAR && type != Q3_MST_TRIANGLE_SOUP) || (n >= 0 && !with_lightmap && !moving) || shader < 0 || shader >= L->numshaders)
            continue;
        if (fv < 0 || nv < 3 || fv + nv > L->numverts)
            continue;
        memcpy(name, L->shaders[shader].shader, sizeof(L->shaders[shader].shader));
        name[sizeof(name) - 1] = 0;
        const q3shader_t *sh = Q3Shader_Find(name);
        if (n >= 0 && !with_lightmap && !(moving && moving_lightmapped(sh, n)))
            continue;
        if (moving && moving_lightmapped(sh, n) && !BSP_Q3_OwnLight(sh, n)) {
            // (a face with a lightmap that moves: map_et_own_light_moving_lightmapped)
            moved++;
            moved_corners += nv;
        } else if (decal_own_light(L, sh, n, fv, nv)) {
            decals++;
            decal_corners += nv;
        } else if (!BSP_Q3_OwnLight(sh, n)) {
            // (or a face of the sky portal's room the game lights by its corners: above)
            bool in_portal = room && portal_corner_lit(sh, n);
            for (int k = 0; k < nv && in_portal; k++)
                for (int a = 0; a < 3 && in_portal; a++)
                    in_portal = L->verts[fv + k].xyz[a] >= room_mins[a] - 1.f && L->verts[fv + k].xyz[a] <= room_maxs[a] + 1.f;
            if (in_portal) {
                in_room++;
                room_corners += nv;
            } else {
                // (an opaque one: a triangle model's by 1, a flat face's as well by 2 -
                // or by map_et_own_light_flat_full when at full light at every corner)
                if (opaque <= 0 || (type == Q3_MST_PLANAR && opaque < 2 && !(flat_full && corners_at_full_light(L, fv, nv))) ||
                    !BSP_Q3_OwnLightOpaque(sh, n))
                    continue;
                // (a triangle model's only when small: BSP_Q3_OwnLightOpaque)
                if (type == Q3_MST_TRIANGLE_SOUP && opaque_size > 0.0f) {
                    vec3_t lo, hi;
                    VectorCopy(L->verts[fv].xyz, lo);
                    VectorCopy(L->verts[fv].xyz, hi);
                    for (int k = 1; k < nv; k++)
                        for (int j = 0; j < 3; j++) {
                            lo[j] = min(lo[j], L->verts[fv + k].xyz[j]);
                            hi[j] = max(hi[j], L->verts[fv + k].xyz[j]);
                        }
                    // (or a large one whose corners' normals are not its faces': corner_normals_agree)
                    // (or a large one the compiler lit as points: map_et_own_light_opaque_pointlight)
                    if (max(hi[0] - lo[0], max(hi[1] - lo[1], hi[2] - lo[2])) > opaque_size &&
                        !(opaque_bent > 0.0f && corner_normals_agree(L, s) < opaque_bent) &&
                        !(by_point && (LittleLong(L->shaders[shader].surfaceFlags) & Q3_SURF_POINTLIGHT)))
                        continue;
                }
                solid++;
                solid_corners += nv;
            }
        }

        // (1 + the light: 0, as memory comes cleared, is none)
        if (!L->vertown)
            L->vertown = Z_Mallocz(sizeof(float) * L->numverts);
        float lo = 1.0f, hi = 0.0f;
        for (int k = 0; k < nv; k++) {
            const float own = own_light_of(L->verts[fv + k].color);

            L->vertown[fv + k] = 1.0f + own;
            lo = min(lo, own);
            hi = max(hi, own);
        }
        surfaces++;
        corners += nv;
        if (list)
            Com_Printf("  own light %s at %.0f %.0f %.0f: %.2f to %.2f over %d corners\n", name,
                       L->verts[fv].xyz[0], L->verts[fv].xyz[1], L->verts[fv].xyz[2], lo, hi, nv);
    }
    if (surfaces > solid + in_room + moved + decals)
        Com_Printf("Enemy Territory map: %d cut-outs lit by the light at their corners (%d corners)\n", surfaces - solid - in_room - moved - decals,
                   corners - solid_corners - room_corners - moved_corners - decal_corners);
    if (decals)
        Com_Printf("Enemy Territory map: %d blended decals with no lightmap lit by the light at their corners (%d corners, map_et_own_light_decal)\n",
                   decals, decal_corners);
    if (moved)
        Com_Printf("Enemy Territory map: %d faces that move lit by the light at their corners, not their lightmap (%d corners, map_et_own_light_moving_lightmapped)\n",
                   moved, moved_corners);
    if (solid)
        Com_Printf("Enemy Territory map: %d solid faces lit by the light at their corners (%d corners; map_et_own_light_opaque %d)\n", solid, solid_corners, opaque);
    if (in_room)
        Com_Printf("Enemy Territory map: %d faces of the sky portal's room lit by the light at their corners (%d corners, map_et_own_light_portal)\n",
                   in_room, room_corners);
}

static int build_trisurf(q3load_t *L, int surfnum)
{
    const q3dsurface_t *s = &L->surfaces[surfnum];
    q3surfrange_t *range = &L->ranges[surfnum];
    int shader = LittleLong(s->shaderNum);
    int fv = LittleLong(s->firstVert), nv = LittleLong(s->numVerts);
    int fi = LittleLong(s->firstIndex), ni = LittleLong(s->numIndexes);

    if (fv < 0 || nv < 0 || fv + nv > L->numverts)
        return Q_ERR_BAD_INDEX;
    if (fi < 0 || ni < 0 || fi + ni > L->numindexes || ni % 3)
        return Q_ERR_BAD_INDEX;

    if (L->surfflags[shader] & SURF_NODRAW && !(L->surfflags[shader] & SURF_SKY))
        return Q_ERR_SUCCESS;

    /* A DECAL LYING ON ITS WALL (2026-12-09). A shader with "polygonOffset" is
       a picture laid exactly on another surface - etl_warbell's hall windows
       (textures/etl_decals/castle_m11b_1: the whole gothic window, frame and
       lit glass, is one flat picture on the brick), posters, stains, cracks -
       and the game draws it a little toward the eye so that it wins. A ray
       finds whichever of the two it likes, and it was the wall: the hall had
       no windows. So the decal is lifted off its wall along its own normal by
       map_q3_decal_lift units (0.3; 0 = left where it is). */
    float lift = 0.f;
    {
        char name[sizeof(L->shaders[shader].shader) + 1];
        const q3shader_t *sh;

        memcpy(name, L->shaders[shader].shader, sizeof(L->shaders[shader].shader));
        name[sizeof(name) - 1] = 0;
        sh = Q3Shader_Find(name);
        if (sh && sh->polygon_offset)
            lift = max(0.f, min(Cvar_Get("map_q3_decal_lift", "0.3", 0)->value, 4.f));
        /* ... BUT NOT ONE THAT ONLY DARKENS what is under it (blendFunc GL_ZERO
           GL_ONE_MINUS_SRC_COLOR: fueldump's tracks in the snow, its river's
           edge - a soft grey picture that takes a third off the snow's
           brightness). The renderer has that blend only as a black cut-out
           (q3shader.c dark_cutout, made for Team Arena's branches), and lifted
           into view the tracks were black strokes across the snow. Lying on
           the ground they had not shown at all, so they are not drawn - the
           game's faint tracks are missing - until there is a soft darkening
           to draw them with. map_q3_decal_dark 1 = lifted and drawn, black. */
        if (lift > 0.f && sh->dark_cutout && !BSP_Q3_DarkDecal(sh) &&
            !Cvar_Get("map_q3_decal_dark", "0", 0)->integer)
            return Q_ERR_SUCCESS;
    }

    const bool keep = keep_winding();
    range->firsttri = L->tris.count;
    for (int i = 0; i < ni; i += 3) {
        q3vtx_t v[3];
        for (int k = 0; k < 3; k++) {
            int idx = LittleLong(L->indexes[fi + i + k]);
            if (idx < 0 || idx >= nv)
                return Q_ERR_BAD_INDEX;
            vertex_from_draw(&L->verts[fv + idx], &v[k]);
            if (L->vertlight)
                v[k].light = L->vertlight[fv + idx];
            if (L->vertown)
                v[k].own = L->vertown[fv + idx];
            if (lift > 0.f)
                VectorMA(v[k].xyz, lift, v[k].normal, v[k].xyz);
        }
        const q3vtx_t *a = &v[0], *b = &v[1], *c = &v[2];
        if (keep ? !face_triangle(v) : !orient_triangle(&a, &b, &c))
            continue;
        q3tri_t *tri = array_push(&L->tris);
        tri->v[0] = *a;
        tri->v[1] = *b;
        tri->v[2] = *c;
        tri->shader = shader;
        tri->foliage = 0;
        tri->turn = 0;
    }
    range->numtris = L->tris.count - range->firsttri;
    return Q_ERR_SUCCESS;
}

/*
A TUFT'S OWN LIGHT (2026-12-17; map_et_tuft_light, 1 = on, Enemy Territory
maps only; 0 = lit by the trace and the bake as any surface, as before).

The game lights a tuft of its foliage with one colour: the light the compiler
stored at the tuft's foot, the colour of the drawvert that places it
(tr_bsp.c ParseFoliage, four times over by R_ColorShiftLightingBytes), which
tr_surface.c RB_SurfaceFoliage gives every vertex of the tuft. Its shaders draw
by it (models/foliage/grassfoliage1-3: rgbGen exactVertex), so both sides of
every blade show the ground's light - on etl_beach 0.69 of full light, where
the ground's lightmap right under the tufts has 0.65. Here a blade was lit by
the trace along its own normals, which lie nearly flat (z 0.22 to 0.36, the
ground's 0.86 to 0.95): from the side away from the moon and the sky it got
almost nothing, the lightmaps' fill light - read by the way a surface faces -
gave it little more, and grassfoliage's own picture is near black (32 34 17).
etl_beach's slope had black tufts where the game's are the ground's tone, its
darkest pixels (the 2nd percentile) 16 to the game's 28; radar's slope 21 to
its 30.

So each corner of a tuft carries the tuft's light, as the bake keeps a
lightmap's (client dynamiclights.c: four times the number, a brighter one
clipped to full by its brightest channel), and q3_compose.glsl makes it the
least light and the most that the tuft shows, in place of the lightmaps' by
place and facing: the game's flat tuft in the ground's tone, its colour and
all. The trace's shadows on it no longer show (they do not in the game); a
gun's flash still lights it (q3_flash). Only where the shader draws by the
vertex colour - rgbGen vertex or exactVertex, or no script, or Enemy
Territory's implicit one (LIGHTMAP_BY_VERTEX: exactVertex) - for that is what
the game does with it; lightingDiffuse is the light grid's, as a model's. It
goes to the renderer in bsp->corner_tuft, and from there in the triangles'
custom_w (bsp_mesh.c).
*/
static bool tuft_by_vertex_light(const q3shader_t *sh)
{
    if (!sh || sh->implicit)
        return true;
    if (sh->diffuse_stage < 0)
        return false;
    const q3stage_t *st = &sh->stages[sh->diffuse_stage];
    return st->rgbgen == Q3RGB_LIGHTING && !st->rgbgen_diffuse;
}

// a tuft's light, 1 + 0..254 a channel
static void tuft_light(const byte *c, byte *out)
{
    const int peak = max(c[0], max(c[1], c[2]));
    const float scale = (peak > 64 ? 64.0f / peak : 1.0f) / 64.0f;

    for (int k = 0; k < 3; k++)
        out[k] = (byte)(1 + Q_rint(min(c[k] * scale, 1.0f) * 254));
}

/*
Enemy Territory's foliage (Q3_MST_FOLIAGE, bsp3.h): the mesh once for every
place it stands at, as plain triangles. Enemy Territory fades these out with
distance to save drawing them; here they are part of the world like any other
surface, so they are lit and cast shadows.

They fade and go here too now (2026-12-17). Enemy Territory does it by their
shader's distanceCull (RB_SurfaceFoliage), and the maps were made for that:
radar's slope and etl_beach's hill are bare in the game past 500 to 1150 units,
where ours had every tuft out to the skyline - 4099 in radar's first view (v0)
against the game's 70 (review_day plants, findings 95 and 66). So each
triangle keeps that it is foliage, and the low two bits of its place's number:
the game counts every odd place 1.25 times as far, and every fourth 1.25 times
that again, so they do not all go at one distance. The path tracer's cut-out
test does the rest (mface_t.q3_foliage, vkpt shader/masked_test.h
q3_foliage_fade, pt_q3_foliage_cull).
*/
static int build_foliage(q3load_t *L, int surfnum)
{
    const q3dsurface_t *s = &L->surfaces[surfnum];
    q3surfrange_t *range = &L->ranges[surfnum];
    int shader = LittleLong(s->shaderNum);
    int fv = LittleLong(s->firstVert);
    int nv = LittleLong(s->patchHeight), ninst = LittleLong(s->patchWidth);
    int fi = LittleLong(s->firstIndex), ni = LittleLong(s->numIndexes);

    if (fv < 0 || nv < 0 || ninst < 0 || (int64_t)fv + nv + ninst > L->numverts)
        return Q_ERR_BAD_INDEX;
    if (fi < 0 || ni < 0 || fi + ni > L->numindexes || ni % 3)
        return Q_ERR_BAD_INDEX;

    if (L->surfflags[shader] & SURF_NODRAW && !(L->surfflags[shader] & SURF_SKY))
        return Q_ERR_SUCCESS;

    /* A glow scattered as foliage is an effect, not a plant: radar's rain
       rings (models/foliage/raincircle*, a ring that widens and fades, added
       to the ground it lies on). As a light of the path tracer's each was a
       patch of white blocks on the ground. Not drawn. */
    bool own = false;
    {
        char name[sizeof(L->shaders[shader].shader) + 1];
        const q3shader_t *sh;

        memcpy(name, L->shaders[shader].shader, sizeof(L->shaders[shader].shader));
        name[sizeof(name) - 1] = 0;
        sh = Q3Shader_Find(name);
        if (sh && sh->additive)
            return Q_ERR_SUCCESS;
        // (A TUFT'S OWN LIGHT, above)
        own = LittleLong(L->header->version) == ET_BSPVERSION && tuft_by_vertex_light(sh) &&
              Cvar_Get("map_et_tuft_light", "1", 0)->integer;
    }

    const bool keep = keep_winding();
    range->firsttri = L->tris.count;
    for (int n = 0; n < ninst; n++) {
        const float *origin = L->verts[fv + nv + n].xyz;
        byte tuft[3] = { 0, 0, 0 };

        if (own)
            tuft_light(L->verts[fv + nv + n].color, tuft);
        for (int i = 0; i < ni; i += 3) {
            q3vtx_t v[3];
            for (int k = 0; k < 3; k++) {
                int idx = LittleLong(L->indexes[fi + i + k]);
                if (idx < 0 || idx >= nv)
                    return Q_ERR_BAD_INDEX;
                vertex_from_draw(&L->verts[fv + idx], &v[k]);
                VectorAdd(v[k].xyz, origin, v[k].xyz);
                memcpy(v[k].tuft, tuft, sizeof(tuft));
            }
            const q3vtx_t *a = &v[0], *b = &v[1], *c = &v[2];
            if (keep ? !face_triangle(v) : !orient_triangle(&a, &b, &c))
                continue;
            q3tri_t *tri = array_push(&L->tris);
            tri->v[0] = *a;
            tri->v[1] = *b;
            tri->v[2] = *c;
            tri->shader = shader;
            tri->foliage = (byte)(1 + (n & 3));     // the game's place number, as it walks them (srf->instances)
            tri->turn = 0;
        }
    }
    range->numtris = L->tris.count - range->firsttri;
    L->numfoliage += ninst;
    if (own)
        L->numtufts += ninst;
    return Q_ERR_SUCCESS;
}

/*
CUTTING THE WORLD'S TRIANGLES AT LEAF BOUNDARIES.

A Quake II compiler splits every face by the tree, so each face lies in one
leaf, and bsp_mesh.c gives each triangle the cluster its centre is in - which
light list and light statistics it reads. Quake III's compiler does not split
draw surfaces: one floor polygon runs under walls and across a dozen clusters,
and the cluster at its centre can be one that sees none of the lights over the
rest of it - or no cluster at all, its centre buried under a wall. On q3dm0
that is the sharp, dark triangle on the open floor.

So the world's triangles are pushed down the tree here and cut where they
cross a node plane, the way the Quake II compilers do it. A piece lying ON a
plane goes to the side its own normal faces - the leaf it is seen from.
Inline models move, so their triangles are left alone.

A piece that ends up in an opaque leaf (no cluster) is KEPT. This was meant to
drop them, but the test read LittleLong (unsigned) as < 0 and never fired, so
everything Matt has seen keeps them. When it was fixed (2026-11-16) it would
have dropped 6-19% of the world's triangles, and an offline check found
hundreds per map with no solid brush in front of them - q3dm0's blue tube
(sfx/proto_zzztblu3), q3dm1's tongue decorations - so not all of them are
hidden. Quake III draws a surface whole whenever any leaf of it is seen.

A cut point is computed from the edge's two ends in a fixed order, so the two
triangles sharing an edge put the new vertex in exactly the same place.

A CARD CUT IN PIECES STILL TURNS WHOLE. deformVertexes autosprite2 turns each
quad of its shader round the quad's long axis to face the eye (q3deform.c THE
QUADS THAT TURN, pt_q3_autosprite2). q3deform.c takes each triangle it gets as
half a rectangle and turns it round the middle of its own long side - but the
cut above hands it pieces: stiglitz_b1 had 208 of its 485 tree cards cut into 6
to 18, each turned round its own middle or not at all, and the cards tore
(2026-12-19). So every world triangle of such a shader tells its pieces where
its quad's middle is and which way its face looks (card_turn, the test
q3deform.c turn_setup makes), and q3deform.c turns all of them round that one
upright axis, together. It is worked out whatever the switch says - a map cfg
sets it after the map is loaded - and nothing reads it with the switch off: the
cut itself is the same either way.
*/

// the triangle as q3deform.c turn_setup sees it: half a rectangle whose long
// side stands upright (within about 8 degrees); its quad's middle and the yaw
// its face looks along, on the side its corners' normals are
static bool card_turn(const q3tri_t *tri, vec3_t pivot, float *front)
{
    vec3_t e[3], fn, vn;
    float len[3];

    for (int i = 0; i < 3; i++) {
        VectorSubtract(tri->v[(i + 1) % 3].xyz, tri->v[i].xyz, e[i]);
        len[i] = VectorLength(e[i]);
    }
    int d = 0;
    for (int i = 1; i < 3; i++)
        if (len[i] > len[d])
            d = i;
    const int a = (d + 1) % 3, b = (d + 2) % 3;
    if (!(len[a] > 0.f) || !(len[b] > 0.f))
        return false;
    if (fabsf(DotProduct(e[a], e[b])) > 0.02f * len[a] * len[b])
        return false;
    const int major = (len[a] >= len[b]) ? a : b;
    if (fabsf(e[major][2]) < 0.99f * len[major])
        return false;

    CrossProduct(e[0], e[1], fn);
    VectorAdd(tri->v[0].normal, tri->v[1].normal, vn);
    VectorAdd(vn, tri->v[2].normal, vn);
    if (DotProduct(fn, vn) < 0.f)
        VectorInverse(fn);
    if (!(fn[0] * fn[0] + fn[1] * fn[1] > 0.f))
        return false;

    VectorAdd(tri->v[d].xyz, tri->v[(d + 1) % 3].xyz, pivot);
    VectorScale(pivot, 0.5f, pivot);
    *front = atan2f(fn[1], fn[0]);
    return true;
}

#define Q3_CLIP_MAX_VERTS   32
#define Q3_CLIP_EPSILON     0.01f

typedef struct {
    int     node;
    int     numverts;
    q3vtx_t v[Q3_CLIP_MAX_VERTS];
} q3clippoly_t;

static void lerp_vertex(const q3vtx_t *a, const q3vtx_t *b, float da, float db, q3vtx_t *out)
{
    // same order whichever way round the edge is walked
    if (memcmp(a->xyz, b->xyz, sizeof(vec3_t)) > 0) {
        const q3vtx_t *t = a; a = b; b = t;
        float tf = da; da = db; db = tf;
    }
    float f = da / (da - db);
    for (int k = 0; k < 3; k++) {
        out->xyz[k] = a->xyz[k] + f * (b->xyz[k] - a->xyz[k]);
        out->normal[k] = a->normal[k] + f * (b->normal[k] - a->normal[k]);
    }
    out->st[0] = a->st[0] + f * (b->st[0] - a->st[0]);
    out->st[1] = a->st[1] + f * (b->st[1] - a->st[1]);
    out->lm[0] = a->lm[0] + f * (b->lm[0] - a->lm[0]);
    out->lm[1] = a->lm[1] + f * (b->lm[1] - a->lm[1]);
    out->alpha = a->alpha + f * (b->alpha - a->alpha);
    out->light = a->light + f * (b->light - a->light);
    // (one face's corners all have their own light or none: A CUT-OUT'S OWN LIGHT)
    out->own = a->own + f * (b->own - a->own);
    // (one light over a whole tuft: the same at both ends)
    memcpy(out->tuft, a->tuft, sizeof(out->tuft));
}

// (the pieces of `from` - its shader, lightmap page and surface)
static void emit_clipped(q3array_t *out, const q3clippoly_t *p, const q3tri_t *from)
{
    for (int i = 1; i + 1 < p->numverts; i++) {
        vec3_t e1, e2, n;
        VectorSubtract(p->v[i].xyz, p->v[0].xyz, e1);
        VectorSubtract(p->v[i + 1].xyz, p->v[0].xyz, e2);
        CrossProduct(e2, e1, n);
        if (VectorLength(n) < 0.001f)
            continue;
        q3tri_t *tri = array_push(out);
        tri->v[0] = p->v[0];
        tri->v[1] = p->v[i];
        tri->v[2] = p->v[i + 1];
        tri->shader = from->shader;
        tri->lightmap = from->lightmap;
        tri->surface = from->surface;
        tri->foliage = 0;       // clip_world_to_leaves sets it, from the triangle these are pieces of
        tri->turn = 0;          // and this
    }
}

// returns how many pieces landed in opaque leaves (kept; see above)
static int clip_tri_to_leaves(const q3load_t *L, const q3tri_t *tri, q3array_t *out, q3array_t *stack, int *pieces)
{
    vec3_t e1, e2, facenormal;
    VectorSubtract(tri->v[1].xyz, tri->v[0].xyz, e1);
    VectorSubtract(tri->v[2].xyz, tri->v[0].xyz, e2);
    CrossProduct(e2, e1, facenormal);   // Quake winding (orient_triangle)

    int buried = 0;
    stack->count = 0;
    q3clippoly_t *first = array_push(stack);
    first->node = 0;
    first->numverts = 3;
    first->v[0] = tri->v[0];
    first->v[1] = tri->v[1];
    first->v[2] = tri->v[2];

    while (stack->count) {
        q3clippoly_t p = ARRAY_AT(*stack, q3clippoly_t, stack->count - 1);
        stack->count--;

        if (p.node < 0) {
            int leaf = -1 - p.node;
            // (LittleLong is unsigned: the cluster goes through an int, or -1 never tests < 0)
            if (leaf >= 0 && leaf < L->numleafs && (int)LittleLong(L->leafs[leaf].cluster) < 0 && L->numclusters > 0)
                buried++;
            emit_clipped(out, &p, tri);
            (*pieces)++;
            continue;
        }
        if (p.node >= L->numnodes) {
            emit_clipped(out, &p, tri);
            (*pieces)++;
            continue;
        }

        const q3dnode_t *node = &L->nodes[p.node];
        const q3dplane_t *plane = &L->planes[LittleLong(node->planeNum)];
        vec3_t pn = { LittleFloat(plane->normal[0]), LittleFloat(plane->normal[1]), LittleFloat(plane->normal[2]) };
        float pd = LittleFloat(plane->dist);
        int child[2] = { LittleLong(node->children[0]), LittleLong(node->children[1]) };

        float d[Q3_CLIP_MAX_VERTS];
        bool front = false, back = false;
        for (int i = 0; i < p.numverts; i++) {
            d[i] = DotProduct(p.v[i].xyz, pn) - pd;
            if (d[i] > Q3_CLIP_EPSILON) front = true;
            else if (d[i] < -Q3_CLIP_EPSILON) back = true;
        }

        int side = -1;
        if (!front && !back)
            side = DotProduct(facenormal, pn) >= 0 ? 0 : 1;     // on the plane
        else if (!back)
            side = 0;
        else if (!front)
            side = 1;
        else if (p.numverts + 2 > Q3_CLIP_MAX_VERTS)
            side = d[0] >= 0 ? 0 : 1;   // pathological; leave it whole

        if (side >= 0) {
            p.node = child[side];
            *(q3clippoly_t *)array_push(stack) = p;
            continue;
        }

        q3clippoly_t f, b;
        f.numverts = b.numverts = 0;
        f.node = child[0];
        b.node = child[1];
        for (int i = 0; i < p.numverts; i++) {
            int j = (i + 1) % p.numverts;
            float di = fabsf(d[i]) <= Q3_CLIP_EPSILON ? 0 : d[i];
            float dj = fabsf(d[j]) <= Q3_CLIP_EPSILON ? 0 : d[j];

            if (di >= 0) f.v[f.numverts++] = p.v[i];
            if (di <= 0) b.v[b.numverts++] = p.v[i];
            if ((di > 0 && dj < 0) || (di < 0 && dj > 0)) {
                q3vtx_t mid;
                lerp_vertex(&p.v[i], &p.v[j], d[i], d[j], &mid);
                f.v[f.numverts++] = mid;
                b.v[b.numverts++] = mid;
            }
        }
        if (f.numverts >= 3)
            *(q3clippoly_t *)array_push(stack) = f;
        if (b.numverts >= 3)
            *(q3clippoly_t *)array_push(stack) = b;
    }
    return buried;
}

static void clip_world_to_leaves(q3load_t *L)
{
    int fs = LittleLong(L->models[0].firstSurface);
    int ns = LittleLong(L->models[0].numSurfaces);
    q3array_t out = ARRAY(q3tri_t);
    q3array_t stack = ARRAY(q3clippoly_t);
    int before = L->tris.count, buried = 0, pieces = 0;

    // per shader: deformVertexes autosprite2 (A CARD CUT IN PIECES STILL TURNS WHOLE)
    byte *cards = L->numshaders > 0 ? Z_Mallocz(L->numshaders) : NULL;
    for (int i = 0; i < L->numshaders; i++) {
        char name[sizeof(L->shaders[i].shader) + 1];
        memcpy(name, L->shaders[i].shader, sizeof(L->shaders[i].shader));
        name[sizeof(name) - 1] = 0;
        const q3shader_t *sh = Q3Shader_Find(name);
        cards[i] = sh && sh->deform_autosprite2;
    }

    for (int s = 0; s < L->numsurfaces; s++) {
        q3surfrange_t *r = &L->ranges[s];
        int first = r->firsttri, num = r->numtris;
        bool world = s >= fs && s < fs + ns;

        r->firsttri = out.count;
        for (int t = first; t < first + num; t++) {
            const q3tri_t *tri = &ARRAY_AT(L->tris, q3tri_t, t);
            if (world) {
                const int from = out.count;
                buried += clip_tri_to_leaves(L, tri, &out, &stack, &pieces);
                // the pieces of a foliage tuft are foliage, and of its place (q3tri_t.foliage)
                for (int k = from; k < out.count; k++)
                    ARRAY_AT(out, q3tri_t, k).foliage = tri->foliage;
                // ... and of a card, of its quad
                if (cards && tri->shader >= 0 && tri->shader < L->numshaders && cards[tri->shader]) {
                    vec3_t pivot = { 0 };
                    float front = 0.f;
                    const byte turn = card_turn(tri, pivot, &front) ? 1 : 2;
                    for (int k = from; k < out.count; k++) {
                        q3tri_t *p = &ARRAY_AT(out, q3tri_t, k);
                        p->turn = turn;
                        VectorCopy(pivot, p->turn_pivot);
                        p->turn_front = front;
                    }
                }
            } else {
                *(q3tri_t *)array_push(&out) = *tri;
            }
        }
        r->numtris = out.count - r->firsttri;
        if (!r->numtris)
            r->firsttri = 0;
    }

    array_free(&L->tris);
    L->tris = out;
    array_free(&stack);
    Z_Free(cards);
    Com_DPrintf("%s: %d triangles cut at leaf boundaries into %d (%d of them in opaque leaves, kept)\n",
                __func__, before, L->tris.count, buried);
}
#endif

#if USE_REF
/*
A brush as the box of its axial planes; a slanted side is left out, so the box
can only be larger. False when the planes don't close a box.
*/
static bool brush_axial_box(const q3load_t *L, int bn, vec3_t mins, vec3_t maxs)
{
    const q3dbrush_t *brush = &L->brushes[bn];
    int fs = LittleLong(brush->firstSide), ns = LittleLong(brush->numSides);

    if (fs < 0 || ns < 0 || fs + ns > L->numbrushsides)
        return false;

    VectorSet(mins, -FLT_MAX, -FLT_MAX, -FLT_MAX);
    VectorSet(maxs, FLT_MAX, FLT_MAX, FLT_MAX);
    for (int k = 0; k < ns; k++) {
        int pn = LittleLong(L->brushsides[fs + k].planeNum);
        if (pn < 0 || pn >= L->numplanes)
            continue;
        const q3dplane_t *pl = &L->planes[pn];
        float d = LittleFloat(pl->dist);
        for (int ax = 0; ax < 3; ax++) {
            float c = LittleFloat(pl->normal[ax]);
            if (c > 0.9999f)
                maxs[ax] = min(maxs[ax], d);
            else if (c < -0.9999f)
                mins[ax] = max(mins[ax], -d);
        }
    }
    return !(mins[0] >= maxs[0] || mins[1] >= maxs[1] || mins[2] >= maxs[2] ||
             maxs[0] == FLT_MAX || mins[0] == -FLT_MAX ||
             maxs[1] == FLT_MAX || mins[1] == -FLT_MAX ||
             maxs[2] == FLT_MAX || mins[2] == -FLT_MAX);
}

#define Q3_LIQUID_CONTENTS  (Q3_CONTENTS_WATER | Q3_CONTENTS_SLIME | Q3_CONTENTS_LAVA)

// a brush's contents, as its shader gives them to the compiler
static int brush_q3_contents(const q3load_t *L, int bn)
{
    int sn = LittleLong(L->brushes[bn].shaderNum);
    return (sn >= 0 && sn < L->numshaders) ? LittleLong(L->shaders[sn].contentFlags) : 0;
}

/*
HOW AN ENEMY TERRITORY MAP's FOG OVER THE WHOLE MAP LIES OVER ITS SKY (2026-12-17,
map_et_fog_sky; mfogvolume_t.sky): 1 = not at all, 2 = all of it, 3 = as the
game fogs its sky box. `fognum` is the fog's index in the fog lump, `distance`
its fogparms distance. `how` is told the reason, for the console.

WHICH SKIES THE GAME FOGS. Not the ones whose worldspawn says "fogclip" -
ET: Legacy never reads that key - but the ones whose sky surfaces carry the
fog: the compiler gives every surface the fog it lies in (fogNum, -1 for
none), and a sky surface that has this one is drawn with the fog's own pass
laid over it (tr_shade.c RB_StageIteratorGeneric, RB_FogPass). radar, railgun
and oasis have their skies fogged; battery, et_village, etl_bergen and
etl_warbell have the same kind of fog over the map but skies with -1, and the
game shows their clouds clear, as they have always shown here.

AND HOW MUCH. A fogged sky is not all fog in the game. Its clouds are drawn on
a box round the eye (tr_sky.c MakeSkyVec, FillCloudBox) whose half-size is the
view's far distance over 1.75, and the far distance is held to the fog's own
(tr_main.c R_SetFarClip). The fog pass lays the fog over that box by its depth
along the view, as over any wall - and over the far box behind the clouds too,
as it blends over what is already on the screen (the clouds' box is built
whatever the stages are, tr_sky.c R_BuildCloudData). Looking along a world
axis the box is 0.57 of the fog's distance away, 0.54 of the fog over the sky;
at 45 degrees it is 0.81 and 0.77; mostly less toward the screen's edges, where
the depth along the view is shorter than the way out to the box. About half of
radar's clouds, its lightning and its fog mask show through its night fog.
Covered whole here, as "fogclip" had it, radar's sky was one flat field of the
fog's colour, where the game shows faint clouds moving (review 2026-12-17,
finding 97: the top of radar's first view, 0.8 of a level of spread here
against 1.3 to 2.0). The share itself is worked where the picture is composed
(q3_compose.glsl q3_whole_map_fog), and through glass and mirrors
(fog_q3.glsl).

TWO SKIES KEEP OTHERWISE:
- one that draws nothing of its own, no far box and no picture stage (railgun's
  "skyparms - 200 -"): the game shows its clear colour there, which is the
  fog's colour (tr_backend.c RB_BeginDrawingView), and fogs that, so it is all
  fog. Here such a sky is a flat stand-in (main.c q3_sky_faces, a grey in the
  hue of its sun), which must not show through: 2, covered whole, as before.
- a fog deeper than the whole map, corner to corner (oasis: 20480 units over a
  map of 16349): then the far distance is never held to the fog's, and the box
  is only as big as the farthest corner of what is in view - which only the
  game's own walk of the map knows. The share is small then, a fifth to a
  third, and changes with the view. Left clear: 1, as it was, and `deep` set:
  the renderer can walk the map as the game does and fog it by that box
  (vkpt fog.c pt_fog_q3_sky_far, main.c et_view_far).

map_et_fog_sky 0 = the rule before: "fogclip" in the worldspawn covers the sky
whole, nothing else touches it. Read when the map loads.
*/
static int et_fog_over_sky(const q3load_t *L, int fognum, float distance, char *how, size_t how_size, bool *deep)
{
    bool fogged = false, draws = false;

    how[0] = 0;
    *deep = false;
    if (!Cvar_Get("map_et_fog_sky", "1", 0)->integer) {
        // "fogclip" in the worldspawn, the first entity
        for (int k = 0; k + 9 < L->entlen && L->entities[k] != '}'; k++) {
            if (!memcmp(L->entities + k, "\"fogclip\"", 9)) {
                Q_snprintf(how, how_size, ", the sky too (\"fogclip\", map_et_fog_sky 0)");
                return 2;
            }
        }
        return 1;
    }

    // every sky shader that one of this fog's surfaces is drawn with
    for (int sn = 0; sn < L->numshaders; sn++) {
        if (!(LittleLong(L->shaders[sn].surfaceFlags) & Q3_SURF_SKY))
            continue;
        int s;
        for (s = 0; s < L->numsurfaces; s++)
            if (LittleLong(L->surfaces[s].shaderNum) == sn && LittleLong(L->surfaces[s].fogNum) == fognum)
                break;
        if (s == L->numsurfaces)
            continue;
        fogged = true;

        char name[sizeof(L->shaders[sn].shader) + 1];
        memcpy(name, L->shaders[sn].shader, sizeof(L->shaders[sn].shader));
        name[sizeof(L->shaders[sn].shader)] = 0;
        const q3shader_t *sh = Q3Shader_Find(name);
        if (!sh)
            continue;
        // (a far box, or a stage with a picture: what main.c q3_sky_faces draws)
        if (sh->sky_farbox[0])
            draws = true;
        for (int k = 0; k < sh->num_stages; k++) {
            const q3stage_t *st = &sh->stages[k];
            if (st->map[0] && !st->lightmap && !st->white && !st->video)
                draws = true;
        }
    }
    if (!fogged)
        return 1;
    if (!draws) {
        Q_snprintf(how, how_size, ", the sky too (it draws nothing of its own)");
        return 2;
    }

    vec3_t size;
    for (int k = 0; k < 3; k++)
        size[k] = LittleFloat(L->models[0].maxs[k]) - LittleFloat(L->models[0].mins[k]);
    if (distance >= VectorLength(size)) {
        Q_snprintf(how, how_size, ", the sky left clear (fogged in the game only as deep as the view, "
                   "and the fog is deeper than the map's %.0f units)", VectorLength(size));
        *deep = true;
        return 1;
    }
    Q_snprintf(how, how_size, ", over the sky as the game fogs its sky box (%.0f units out along an axis)",
               distance / 1.75f);
    return 3;
}

/*
Quake III's fog volumes: a brush whose shader says "fogparms ( r g b ) d".
Every one in the retail maps is an axis-aligned box, so the box is what the
renderer gets (vkpt fog.c turns it into a block of real fog in the volumetric
medium). Returns how many there are; `out` NULL just counts.

NO FOG UNDER WATER (Matt, 2026-11-27: "It's a fog volume under water and I
don't want you to render the fog brush if it's under water"). Water, slime and
lava are already a medium in the path tracer, with their own extinction, so a
fog brush there is a second medium on the same path. A fog brush that is itself
a liquid (a water shader with fogparms - Team Arena's liquids/ripplewater2,
xripplewater2, lavahell2) is left out. One sitting over a liquid (q3dm7's
fog_intel over lava, q3dm8's fog_pjdm1 over its pool) is cut off at the
liquid's surface: the box's floor is raised to the top of every liquid brush
that covers its whole footprint, and a box left with nothing above the liquid
is dropped. A liquid under only part of the box can't be cut from a box, so
that part stays here; the shaders leave it out of any leg that runs through a
liquid (fog_q3.glsl q3_fog_leg_in_liquid), and the brush still renders in the
air. map_q3_fog_in_liquid 1 = keep them as they were.
*/
static int build_fog_volumes(const q3load_t *L, mfogvolume_t *out)
{
    cvar_t *keep_in_liquid = Cvar_Get("map_q3_fog_in_liquid", "0", 0);
    int count = 0;

    for (int i = 0; i < L->numfogs; i++) {
        const q3dfog_t *fog = &L->fogs[i];
        char name[sizeof(fog->shader) + 1];
        int bn = LittleLong(fog->brushNum);

        /* ENEMY TERRITORY's FOG OVER THE WHOLE MAP (2026-12-09). A worldspawn
           "_fog" is compiled into a fog with no brush (-1), and the game draws
           the whole map through it: the shader's fogparms colour, flat,
           whatever the light, opaque at its distance - radar's night is that
           fog (0.09 0.10 0.13 at 3192 units), railgun's white-out too. It is a
           fog brush as big as the map here, drawn in its own colour
           (pt_fog_q3_level, baseq2/maps/et.cfg). The sky is left clear of it
           where the game leaves it clear (battery's clouds show), and fogged
           where and as much as the game fogs it (et_fog_over_sky, above).
           map_et_fog 0 = none of it (the client's lit distance fog instead,
           mapfog.c cl_et_fog). */
        if (bn == -1 && LittleLong(L->header->version) == ET_BSPVERSION) {
            memcpy(name, fog->shader, sizeof(fog->shader));
            name[sizeof(fog->shader)] = 0;
            const q3shader_t *gsh = Q3Shader_Find(name);

            if (!gsh || !gsh->has_fog || gsh->fog_distance <= 0 || !Cvar_Get("map_et_fog", "1", 0)->integer)
                continue;
            if (out) {
                mfogvolume_t *v = &out[count];
                char how[192];

                VectorSet(v->mins, -131072, -131072, -131072);
                VectorSet(v->maxs, 131072, 131072, 131072);
                VectorCopy(gsh->fog_color, v->color);
                v->distance = gsh->fog_distance;
                v->sky = et_fog_over_sky(L, i, v->distance, how, sizeof(how), &v->sky_deep);
                Com_Printf("Enemy Territory map fog: %s over the whole map, colour %.2f %.2f %.2f, opaque at %.0f units%s\n",
                           name, v->color[0], v->color[1], v->color[2], v->distance, how);
            }
            count++;
            continue;
        }

        if (bn < 0 || bn >= L->numbrushes)
            continue;

        memcpy(name, fog->shader, sizeof(fog->shader));
        name[sizeof(fog->shader)] = 0;
        const q3shader_t *sh = Q3Shader_Find(name);
        if (!sh || !sh->has_fog || sh->fog_distance <= 0)
            continue;

        vec3_t mins, maxs;
        if (!brush_axial_box(L, bn, mins, maxs))
            continue;

        if (!keep_in_liquid->integer) {
            // the fog brush is the water itself
            if ((sh->content_flags | brush_q3_contents(L, bn)) & Q3_LIQUID_CONTENTS) {
                if (out)
                    Com_DPrintf("%s: fog '%s' is a liquid - not drawn\n", __func__, name);
                continue;
            }

            // a liquid under it: the fog starts at the liquid's surface
            for (int b = 0; b < L->numbrushes; b++) {
                vec3_t lmins, lmaxs;
                if (b == bn || !(brush_q3_contents(L, b) & Q3_LIQUID_CONTENTS))
                    continue;
                if (!brush_axial_box(L, b, lmins, lmaxs))
                    continue;
                if (lmins[0] > mins[0] || lmaxs[0] < maxs[0] ||
                    lmins[1] > mins[1] || lmaxs[1] < maxs[1] ||
                    lmins[2] >= maxs[2] || lmaxs[2] <= mins[2])
                    continue;
                if (out)
                    Com_DPrintf("%s: fog '%s' cut at the liquid's surface, z %.0f -> %.0f\n",
                                __func__, name, mins[2], lmaxs[2]);
                mins[2] = lmaxs[2];
            }
            if (mins[2] >= maxs[2])
                continue;
        }

        if (out) {
            mfogvolume_t *v = &out[count];
            VectorCopy(mins, v->mins);
            VectorCopy(maxs, v->maxs);
            VectorCopy(sh->fog_color, v->color);
            v->distance = sh->fog_distance;
            v->sky = 0;
            v->sky_deep = false;
        }
        count++;
    }
    return count;
}
#endif

static int build_surfaces(q3load_t *L)
{
#if USE_REF
    // each pane's own light at its corners, before its triangles take it
    // (build_trisurf; after build_decal_light, which touches no pane)
    build_pane_light(L);
#endif
    L->ranges = Z_Mallocz(sizeof(q3surfrange_t) * max(L->numsurfaces, 1));

    // every curve's spans, cut alike where curves meet (plan_patch_steps)
    L->patchfirst = Z_Malloc(sizeof(int) * max(L->numsurfaces, 1));
    L->numpatchspans = 0;
    for (int i = 0; i < L->numsurfaces; i++) {
        if (!patch_surface(L, i)) {
            L->patchfirst[i] = -1;
            continue;
        }
        const q3dsurface_t *s = &L->surfaces[i];
        L->patchfirst[i] = L->numpatchspans;
        L->numpatchspans += (LittleLong(s->patchWidth) - 1) / 2 + (LittleLong(s->patchHeight) - 1) / 2;
    }
    L->clipsteps = plan_patch_steps(L, map_q3_curve_clip_error->value);
#if USE_REF
    L->drawsteps = plan_patch_steps(L, map_q3_curve_error->value);
#endif

    for (int i = 0; i < L->numsurfaces; i++) {
        const q3dsurface_t *s = &L->surfaces[i];
        int shader = LittleLong(s->shaderNum);
        int type = LittleLong(s->surfaceType);

        if (shader < 0 || shader >= L->numshaders) {
            Com_DPrintf("%s: surface %d has bad shader %d\n", __func__, i, shader);
            continue;
        }

        switch (type) {
        case Q3_MST_PATCH:
            if (!validate_patch(s, L->numverts)) {
                Com_DPrintf("%s: surface %d is a bad patch\n", __func__, i);
                continue;
            }
            build_patch(L, i);
            break;
#if USE_REF
        case Q3_MST_PLANAR:
        case Q3_MST_TRIANGLE_SOUP: {
            int ret = build_trisurf(L, i);
            if (ret)
                return ret;
            break;
        }
        case Q3_MST_FOLIAGE: {
            int ret = build_foliage(L, i);
            if (ret)
                return ret;
            break;
        }
#endif
        default:
            // flares, and on the server everything that only draws
            break;
        }

#if USE_REF
        /* THE LIGHTMAP AT EACH FACE (2026-12-17; vkpt bsp_mesh.c THE LIGHTMAPS
           THEMSELVES): every triangle drawn of the surface knows its page and
           the surface it is of; each corner already has its place on the page
           (q3vtx_t.lm). Foliage has none: a mesh placed many times over is lit
           at its corners. */
        const int lightmap = type == Q3_MST_FOLIAGE ? -1 : (int)LittleLong(s->lightmapNum);
        for (int t = 0; t < L->ranges[i].numtris; t++) {
            q3tri_t *tri = &ARRAY_AT(L->tris, q3tri_t, L->ranges[i].firsttri + t);
            tri->lightmap = (lightmap >= 0 && lightmap < Q3_MAX_LIGHTMAP_PAGES) ? lightmap : -1;
            tri->surface = i;
        }
#endif
    }

    return Q_ERR_SUCCESS;
}

/*
===============================================================================

LEAVES

===============================================================================
*/

static bool boxes_overlap(const vec3_t amins, const vec3_t amaxs, const vec3_t bmins, const vec3_t bmaxs)
{
    for (int i = 0; i < 3; i++)
        if (amins[i] > bmaxs[i] || amaxs[i] < bmins[i])
            return false;
    return true;
}

/*
A CURVE'S SLABS GO IN EVERY LEAF THEY REACH.

A box trace tests only the brushes listed in the leaves it passes through. The
facets used to be listed by Quake III's own list of the leaves each curve is in,
cut down by bounding box. But a facet is a flat chord of the curve, and its slab
runs 2 units behind it, so on the inside of a bend the slab leaves the curve's
leaves. q3dm1's tower (km_arena1tower_short) had a third of its points with no
solid behind them, and the player sank into it there (Matt, 2026-11-16: "I am
clipping through curved surfaces"). The arches beside it were the same.

So each world facet is pushed down the tree by its six corners (the slab is
exactly their hull) into every leaf it touches, as a Quake II compiler places a
brush, with a unit of slack either side of each plane. Quake III's list still
adds its leaves too, and each facet is listed once per leaf.

Opaque leaves get them too. Only brushes stop a trace - a leaf's own contents
never do - and Quake III's opaque leaves include the sealed-off void outside
the map, which has no brushes: a curve flush against the outer hull has its
slab there. Skipping them brought hundreds of holes back on pro-q3dm6/dm13.
*/
#define Q3_FACET_LEAF_SLACK     1.0f

typedef struct {
    int     leaf, facet;
} q3leaffacet_t;

static void facet_leaves(const q3load_t *L, int facet, q3array_t *stack, q3array_t *out)
{
    const q3clipbrush_t *cb = &ARRAY_AT(L->clipbrushes, q3clipbrush_t, facet);

    stack->count = 0;
    *(int *)array_push(stack) = 0;      // the world's head node

    while (stack->count) {
        int n = ARRAY_AT(*stack, int, stack->count - 1);
        stack->count--;

        const q3dnode_t *node = &L->nodes[n];
        int pn = LittleLong(node->planeNum);
        if (pn < 0 || pn >= L->numplanes)
            continue;   // the load fails on it later
        const q3dplane_t *plane = &L->planes[pn];
        vec3_t normal = { LittleFloat(plane->normal[0]), LittleFloat(plane->normal[1]), LittleFloat(plane->normal[2]) };
        float dist = LittleFloat(plane->dist);

        bool side[2] = { false, false };
        for (int i = 0; i < 6; i++) {
            float d = DotProduct(cb->pts[i], normal) - dist;
            if (d > -Q3_FACET_LEAF_SLACK)
                side[0] = true;
            if (d < Q3_FACET_LEAF_SLACK)
                side[1] = true;
        }

        for (int j = 0; j < 2; j++) {
            if (!side[j])
                continue;
            int child = LittleLong(node->children[j]);
            if (child < 0) {
                int leaf = -1 - child;
                if (leaf < L->numleafs) {
                    q3leaffacet_t *lf = array_push(out);
                    lf->leaf = leaf;
                    lf->facet = facet;
                }
            } else if (child > n && child < L->numnodes) {
                // (Quake III writes a node before its children; anything else is
                // a broken tree, which BSP_ValidateTree turns away)
                *(int *)array_push(stack) = child;
            }
        }
    }
}

// Every leaf's brush list: its own brushes, then the curve facets that reach
// into it. Leaf 0 is our solid leaf with none; the inline models' leaves
// follow the map's.
static int build_leaf_brushes(q3load_t *L)
{
    int numq3brushes = L->numbrushes;
    int ret = Q_ERR_SUCCESS;

    L->numoutleafs = 1 + L->numleafs + max(L->nummodels - 1, 0);
    L->leaffirst = Z_Mallocz(sizeof(int) * L->numoutleafs);
    L->leafcount = Z_Mallocz(sizeof(int) * L->numoutleafs);

    // the world's facets down the tree (A CURVE'S SLABS GO IN EVERY LEAF THEY REACH)
    q3array_t stack = ARRAY(int), pairs = ARRAY(q3leaffacet_t);
    int numfacets = L->clipbrushes.count;
    int *treefirst = Z_Mallocz(sizeof(int) * (L->numleafs + 1));
    int *treelist = NULL;
    int *listed = Z_Malloc(sizeof(int) * max(numfacets, 1));    // the leaf a facet was last listed in

    int wfs = LittleLong(L->models[0].firstSurface), wns = LittleLong(L->models[0].numSurfaces);
    if (wfs < 0 || wns < 0 || wfs + wns > L->numsurfaces) {
        ret = Q_ERR_BAD_INDEX;
        goto done;
    }
    for (int sn = wfs; sn < wfs + wns; sn++) {
        const q3surfrange_t *r = &L->ranges[sn];
        for (int c = 0; c < r->numclip; c++)
            facet_leaves(L, r->firstclip + c, &stack, &pairs);
    }

    // grouped by leaf
    for (int k = 0; k < pairs.count; k++)
        treefirst[ARRAY_AT(pairs, q3leaffacet_t, k).leaf + 1]++;
    for (int i = 0; i < L->numleafs; i++)
        treefirst[i + 1] += treefirst[i];
    treelist = Z_Malloc(sizeof(int) * max(pairs.count, 1));
    {
        int *fill = Z_Malloc(sizeof(int) * max(L->numleafs, 1));
        memcpy(fill, treefirst, sizeof(int) * L->numleafs);
        for (int k = 0; k < pairs.count; k++) {
            const q3leaffacet_t *lf = &ARRAY_AT(pairs, q3leaffacet_t, k);
            treelist[fill[lf->leaf]++] = lf->facet;
        }
        Z_Free(fill);
    }
    for (int k = 0; k < numfacets; k++)
        listed[k] = -1;

    for (int i = 0; i < L->numleafs; i++) {
        const q3dleaf_t *in = &L->leafs[i];
        int out = i + 1;
        int flb = LittleLong(in->firstLeafBrush), nlb = LittleLong(in->numLeafBrushes);
        int fls = LittleLong(in->firstLeafSurface), nls = LittleLong(in->numLeafSurfaces);

        if (flb < 0 || nlb < 0 || flb + nlb > L->numleafbrushes ||
            fls < 0 || nls < 0 || fls + nls > L->numleafsurfaces) {
            ret = Q_ERR_BAD_INDEX;
            goto done;
        }

        L->leaffirst[out] = L->leafbrushlist.count;

        for (int k = 0; k < nlb; k++) {
            int b = LittleLong(L->leafbrushes[flb + k]);
            if (b < 0 || b >= numq3brushes) {
                ret = Q_ERR_BAD_INDEX;
                goto done;
            }
            *(int *)array_push(&L->leafbrushlist) = b;
        }

        // the curve facets in this leaf: those the tree put here...
        for (int k = treefirst[i]; k < treefirst[i + 1]; k++) {
            int f = treelist[k];
            if (listed[f] == i)
                continue;
            listed[f] = i;
            *(int *)array_push(&L->leafbrushlist) = numq3brushes + f;
        }

        // ...and those of the curves Quake III lists here, by bounding box. This box is still read
        // through LittleLong, which is unsigned: a leaf with a negative side has it about 4.29e9
        // out, and the test then adds nothing there. Left so on purpose (2026-12-19). The tree walk
        // above is complete by its own rule: a facet it does not list here has all six corners
        // Q3_FACET_LEAF_SLACK or more beyond one of this leaf's planes, so no point of this leaf is
        // in it, and a box that touches it is also in a leaf that does list it. Read signed, the
        // test would add some 11,000 such entries on the 28 ET test maps (to the 2,573 it adds
        // now) and nothing a trace needs.
        vec3_t lmins, lmaxs;
        for (int j = 0; j < 3; j++) {
            lmins[j] = (float)LittleLong(in->mins[j]) - 2;
            lmaxs[j] = (float)LittleLong(in->maxs[j]) + 2;
        }

        for (int k = 0; k < nls; k++) {
            int sn = LittleLong(L->leafsurfaces[fls + k]);
            if (sn < 0 || sn >= L->numsurfaces)
                continue;
            const q3surfrange_t *r = &L->ranges[sn];
            for (int c = 0; c < r->numclip; c++) {
                int f = r->firstclip + c;
                const q3clipbrush_t *cb = &ARRAY_AT(L->clipbrushes, q3clipbrush_t, f);
                if (listed[f] == i || !boxes_overlap(cb->mins, cb->maxs, lmins, lmaxs))
                    continue;
                listed[f] = i;
                *(int *)array_push(&L->leafbrushlist) = numq3brushes + f;
            }
        }

        L->leafcount[out] = L->leafbrushlist.count - L->leaffirst[out];
    }

done:
    array_free(&stack);
    array_free(&pairs);
    Z_Free(treefirst);
    Z_Free(treelist);
    Z_Free(listed);
    if (ret)
        return ret;

    for (int m = 1; m < L->nummodels; m++) {
        const q3dmodel_t *in = &L->models[m];
        int out = L->numleafs + m;
        int fb = LittleLong(in->firstBrush), nb = LittleLong(in->numBrushes);
        int fs = LittleLong(in->firstSurface), ns = LittleLong(in->numSurfaces);

        if (fb < 0 || nb < 0 || fb + nb > numq3brushes)
            return Q_ERR_BAD_INDEX;
        if (fs < 0 || ns < 0 || fs + ns > L->numsurfaces)
            return Q_ERR_BAD_INDEX;

        L->leaffirst[out] = L->leafbrushlist.count;
        for (int k = 0; k < nb; k++)
            *(int *)array_push(&L->leafbrushlist) = fb + k;
        for (int k = 0; k < ns; k++) {
            const q3surfrange_t *r = &L->ranges[fs + k];
            for (int c = 0; c < r->numclip; c++)
                *(int *)array_push(&L->leafbrushlist) = numq3brushes + r->firstclip + c;
        }
        L->leafcount[out] = L->leafbrushlist.count - L->leaffirst[out];
    }

    return Q_ERR_SUCCESS;
}

/*
===============================================================================

VIS

===============================================================================
*/

// Quake II's run-length coding: a zero byte is followed by how many zero
// bytes it stands for.
static byte *compress_row(const byte *in, int rowbytes, byte *out)
{
    for (int j = 0; j < rowbytes; j++) {
        *out++ = in[j];
        if (in[j])
            continue;

        int rep = 1;
        for (j++; j < rowbytes; j++) {
            if (in[j] || rep == 255)
                break;
            rep++;
        }
        *out++ = rep;
        j--;
    }
    return out;
}

static int build_vis(q3load_t *L)
{
    /* NOT VISED: EVERYTHING SEES EVERYTHING (2026-12-16). A map whose compile
       left the visibility out (carentan_b1 has none, nor light) was refused by
       the path tracers, whose light lists go by cluster. Its leaves are numbered
       all the same, so it gets the visibility it would have had: all of it. */
    const bool novis = L->vislen < 8;
    int numclusters = 0;
    if (novis)
        for (int i = 0; i < L->numleafs; i++)
            numclusters = max(numclusters, (int)LittleLong(L->leafs[i].cluster) + 1);
    else
        numclusters = LittleLong(((const int32_t *)L->vis)[0]);
    int rowsize = (numclusters + 7) >> 3;
    int clusterbytes = novis ? rowsize : (int)LittleLong(((const int32_t *)L->vis)[1]);

    if (numclusters <= 0)
        return Q_ERR_SUCCESS;
    // the client keeps PVS rows in VIS_MAX_BYTES buffers
    if (numclusters > MAX_MAP_LEAFS || clusterbytes < rowsize)
        return Q_ERR_TOO_MANY;
    if (!novis && 8 + (int64_t)numclusters * clusterbytes > L->vislen)
        return Q_ERR_TOO_FEW;

    const byte *rows = L->vis + 8;
    size_t longs = (rowsize + sizeof(uint64_t) - 1) / sizeof(uint64_t);
    uint64_t *pvs = Z_Mallocz(sizeof(uint64_t) * longs * numclusters);
    uint64_t *phs = Z_Malloc(sizeof(uint64_t) * longs);

    if (novis)
        Com_WPrintf("The map has no visibility (its compile left it out): every part of it sees every other.\n");
    for (int i = 0; i < numclusters; i++) {
        if (novis) {
            for (int j = 0; j < numclusters; j++)
                Q_SetBit((byte *)(pvs + longs * i), j);
            continue;
        }
        memcpy(pvs + longs * i, rows + (size_t)clusterbytes * i, rowsize);
        Q_SetBit((byte *)(pvs + longs * i), i);     // a cluster always sees itself
    }

    // header, then each row at worst doubled by the coding
    size_t maxlen = 4 + 8 * (size_t)numclusters + (size_t)numclusters * 2 * (rowsize * 2 + 2);
    byte *out = Z_Malloc(maxlen);
    dvis_t *dvis = (dvis_t *)out;
    byte *cursor = out + 4 + 8 * (size_t)numclusters;

    dvis->numclusters = numclusters;

    for (int i = 0; i < numclusters; i++) {
        const uint64_t *row = pvs + longs * i;

        dvis->bitofs[i][DVIS_PVS] = (uint32_t)(cursor - out);
        cursor = compress_row((const byte *)row, rowsize, cursor);

        // potentially hearable: everything visible from anything visible
        memset(phs, 0, sizeof(uint64_t) * longs);
        for (int j = 0; j < numclusters; j++) {
            if (!Q_IsBitSet((const byte *)row, j))
                continue;
            const uint64_t *other = pvs + longs * j;
            for (size_t k = 0; k < longs; k++)
                phs[k] |= other[k];
        }

        dvis->bitofs[i][DVIS_PHS] = (uint32_t)(cursor - out);
        cursor = compress_row((const byte *)phs, rowsize, cursor);
    }

    Z_Free(pvs);
    Z_Free(phs);

    L->numclusters = numclusters;
    L->visrowsize = rowsize;
    L->viscompressed = out;
    L->viscompressedlen = (int)(cursor - out);
    return Q_ERR_SUCCESS;
}

/*
===============================================================================

WELDING

===============================================================================
*/

#if USE_REF
static inline uint32_t hash_float_bits(uint32_t h, float f)
{
    union { float f; uint32_t u; } v;
    v.f = f + 0.0f;     // -0 and +0 alike
    h ^= v.u;
    h *= 0x9E3779B1u;
    return h ^ (h >> 15);
}

// Shares a vertex between every face that has one at the same place, and an
// edge between every face that has one between the same two vertices, so that
// faces connect the way they do in a Quake II map.
static void weld_geometry(q3load_t *L)
{
    int numtris = L->tris.count;
    int maxverts = numtris * 3;
    uint32_t vsize = 1, esize = 1;

    while (vsize < (uint32_t)maxverts * 2)
        vsize <<= 1;
    esize = vsize;

    int *vhash = Z_Mallocz(sizeof(int) * vsize);
    int *ehash = Z_Mallocz(sizeof(int) * esize);
    int *corner = Z_Malloc(sizeof(int) * max(maxverts, 1));

    L->weldverts = Z_Malloc(sizeof(vec3_t) * max(maxverts, 1));
    L->edges = Z_Malloc(sizeof(*L->edges) * max(maxverts, 1));
    L->surfedgeedge = Z_Malloc(sizeof(int) * max(maxverts, 1));
    L->surfedgevert = Z_Malloc(max(maxverts, 1));
    L->numweldverts = 0;
    L->numedges = 0;

    for (int t = 0; t < numtris; t++) {
        const q3tri_t *tri = &ARRAY_AT(L->tris, q3tri_t, t);
        for (int k = 0; k < 3; k++) {
            const float *p = tri->v[k].xyz;
            uint32_t h = hash_float_bits(hash_float_bits(hash_float_bits(2166136261u, p[0]), p[1]), p[2]);
            uint32_t slot = h & (vsize - 1);
            int found = -1;

            while (vhash[slot]) {
                int idx = vhash[slot] - 1;
                if (VectorCompare(L->weldverts[idx], p)) {
                    found = idx;
                    break;
                }
                slot = (slot + 1) & (vsize - 1);
            }
            if (found < 0) {
                found = L->numweldverts++;
                VectorCopy(p, L->weldverts[found]);
                vhash[slot] = found + 1;
            }
            corner[t * 3 + k] = found;
        }
    }

    for (int t = 0; t < numtris; t++) {
        for (int k = 0; k < 3; k++) {
            int a = corner[t * 3 + k], b = corner[t * 3 + (k + 1) % 3];
            int lo = min(a, b), hi = max(a, b);
            uint32_t h = ((uint32_t)lo * 0x9E3779B1u) ^ ((uint32_t)hi * 0x85EBCA77u);
            h ^= h >> 15;
            uint32_t slot = h & (esize - 1);
            int found = -1;

            while (ehash[slot]) {
                int idx = ehash[slot] - 1;
                int ea = L->edges[idx][0], eb = L->edges[idx][1];
                if (min(ea, eb) == lo && max(ea, eb) == hi) {
                    found = idx;
                    break;
                }
                slot = (slot + 1) & (esize - 1);
            }
            if (found < 0) {
                found = L->numedges++;
                L->edges[found][0] = a;
                L->edges[found][1] = b;
                ehash[slot] = found + 1;
            }

            // the surfedge's vertex is the corner it starts from
            L->surfedgeedge[t * 3 + k] = found;
            L->surfedgevert[t * 3 + k] = (L->edges[found][0] == a) ? 0 : 1;
        }
    }

    Z_Free(vhash);
    Z_Free(ehash);
    Z_Free(corner);
}

// The UV mapping that passes exactly through a triangle's three corners,
// taken in the triangle's own plane (no component along its normal): of the
// texture, or with `lightmap` of the lightmap page (THE LIGHTMAP AT EACH FACE).
static void triangle_uv_axis(const q3tri_t *tri, bool lightmap, float axis[2][4])
{
    const float *uv[3] = {
        lightmap ? tri->v[0].lm : tri->v[0].st,
        lightmap ? tri->v[1].lm : tri->v[1].st,
        lightmap ? tri->v[2].lm : tri->v[2].st
    };
    double e1[3], e2[3];
    for (int k = 0; k < 3; k++) {
        e1[k] = (double)tri->v[1].xyz[k] - tri->v[0].xyz[k];
        e2[k] = (double)tri->v[2].xyz[k] - tri->v[0].xyz[k];
    }
    double a11 = e1[0] * e1[0] + e1[1] * e1[1] + e1[2] * e1[2];
    double a12 = e1[0] * e2[0] + e1[1] * e2[1] + e1[2] * e2[2];
    double a22 = e2[0] * e2[0] + e2[1] * e2[1] + e2[2] * e2[2];
    double det = a11 * a22 - a12 * a12;
    bool ok = det > 1e-12 * a11 * a22 && det > 0;

    for (int c = 0; c < 2; c++) {
        double ax[3] = { 0, 0, 0 };
        if (ok) {
            double d1 = (double)uv[1][c] - uv[0][c];
            double d2 = (double)uv[2][c] - uv[0][c];
            double alpha = (a22 * d1 - a12 * d2) / det;
            double beta = (a11 * d2 - a12 * d1) / det;
            for (int k = 0; k < 3; k++)
                ax[k] = alpha * e1[k] + beta * e2[k];
        }
        double off = uv[0][c];
        for (int k = 0; k < 3; k++) {
            axis[c][k] = (float)ax[k];
            off -= ax[k] * tri->v[0].xyz[k];
        }
        axis[c][3] = (float)off;
    }
}

// dP/du of a triangle: where the texture's u runs across it.
static void triangle_sdir(const q3tri_t *tri, vec3_t sdir)
{
    vec3_t dp0, dp1;
    VectorSubtract(tri->v[1].xyz, tri->v[0].xyz, dp0);
    VectorSubtract(tri->v[2].xyz, tri->v[0].xyz, dp1);
    float dt0[2] = { tri->v[1].st[0] - tri->v[0].st[0], tri->v[1].st[1] - tri->v[0].st[1] };
    float dt1[2] = { tri->v[2].st[0] - tri->v[0].st[0], tri->v[2].st[1] - tri->v[0].st[1] };
    float den = dt0[0] * dt1[1] - dt1[0] * dt0[1];

    if (fabsf(den) < 1e-12f) {
        VectorCopy(dp0, sdir);
        return;
    }
    float r = 1.0f / den;
    for (int k = 0; k < 3; k++)
        sdir[k] = (dt1[1] * dp0[k] - dt0[1] * dp1[k]) * r;
}
#endif

/*
===============================================================================

LOAD

===============================================================================
*/

#define ALLOC(size) q3_alloc(bsp, size)

static void *q3_alloc(bsp_t *bsp, size_t size)
{
    void *p = Hunk_Alloc(&bsp->hunk, size);
    if (!p)
        Com_Error(ERR_DROP, "%s: %s needs more memory than was reserved", __func__, bsp->name);
    memset(p, 0, size);
    return p;
}

#define HUNK_SIZE(count, type) ALIGN((size_t)(count) * sizeof(type), 64)

static bool brush_contains_point(const q3load_t *L, int b, const vec3_t p)
{
    const q3dbrush_t *brush = &L->brushes[b];
    int fs = LittleLong(brush->firstSide), ns = LittleLong(brush->numSides);

    for (int i = 0; i < ns; i++) {
        const q3dplane_t *pl = &L->planes[LittleLong(L->brushsides[fs + i].planeNum)];
        if (DotProduct(p, pl->normal) > pl->dist)
            return false;
    }
    return ns > 0;
}

#if USE_REF
/*
A SKY ROOM COPIED OUT PAST THE SKY (2026-12-18; vkpt cameras.c, pt_q3_sky_room).

q3map2's "_skybox" entity stands in a small closed room of the map - hills
under a sky of their own - and the compiler copies every surface of that room
out round the map's origin, "_scale" times over (64 unless the mapper says),
into every leaf that holds sky. The game draws the copies over its sky like
any surface in a leaf it sees: capuzzo's mountains round the horizon, its room
128 times over. The path tracer's rays stopped on the sky brush in front of
them and showed the plain sky there, brighter than the hills: all of the 2 to
4% capuzzo's views 0, 1 and 4 came out over the game's, and half of view 3's
10% (it sees them through a window's pane).

The entity is gone from the file. What is left are the copies, and no other
surface is like them: each is in every leaf that holds sky and in no other
leaf, and each is the room's surface it was made from - the same shader, kind
and counts - moved and scaled: copy = (room - origin) x scale. So the room's
origin and scale come back from a copy that is not sky and its room surface,
checked at every corner. A room the entity turned ("angle") is not found, and
the map keeps its plain sky. The room is still in the map, and is what the
renderer traces: the eye at E sees the copies where the eye at origin + E /
scale sees the room.
*/
static void find_sky_room(const q3load_t *L, bsp_t *bsp)
{
    Vector4Clear(bsp->q3_sky_room);
    if (!L->nummodels || !L->numleafs || !L->numsurfaces)
        return;

    const int fs = LittleLong(L->models[0].firstSurface), ns = LittleLong(L->models[0].numSurfaces);
    if (fs < 0 || ns <= 0 || fs + ns > L->numsurfaces)
        return;

    // per surface: how many leaves hold it, and how many of them hold sky
    int *refs = Z_Mallocz(sizeof(int) * L->numsurfaces * 2);
    int *skyrefs = refs + L->numsurfaces;
    int skyleaves = 0;

    for (int i = 0; i < L->numleafs; i++) {
        const int first = LittleLong(L->leafs[i].firstLeafSurface), num = LittleLong(L->leafs[i].numLeafSurfaces);
        if (first < 0 || num <= 0 || first + num > L->numleafsurfaces)
            continue;
        bool sky = false;
        for (int k = first; k < first + num && !sky; k++) {
            const int s = LittleLong(L->leafsurfaces[k]);
            if (s < 0 || s >= L->numsurfaces)
                continue;
            const int sh = LittleLong(L->surfaces[s].shaderNum);
            sky = sh >= 0 && sh < L->numshaders && (LittleLong(L->shaders[sh].surfaceFlags) & Q3_SURF_SKY);
        }
        skyleaves += sky;
        for (int k = first; k < first + num; k++) {
            const int s = LittleLong(L->leafsurfaces[k]);
            if (s >= 0 && s < L->numsurfaces) {
                refs[s]++;
                skyrefs[s] += sky;
            }
        }
    }

    int copies = 0;
    float scale = 0;
    vec3_t origin = { 0, 0, 0 };

    for (int c = fs; c < fs + ns && skyleaves >= 2; c++) {
        if (refs[c] != skyleaves || skyrefs[c] != skyleaves)
            continue;
        copies++;
        if (scale > 0)
            continue;   // (found: the rest are only counted)

        const q3dsurface_t *cs = &L->surfaces[c];
        const int sh = LittleLong(cs->shaderNum), type = LittleLong(cs->surfaceType);
        const int cv = LittleLong(cs->firstVert), nv = LittleLong(cs->numVerts), ni = LittleLong(cs->numIndexes);
        if (sh < 0 || sh >= L->numshaders || (LittleLong(L->shaders[sh].surfaceFlags) & Q3_SURF_SKY))
            continue;   // (a sky wall of the room: flat, and its scale cannot be read on every axis)
        if (type == Q3_MST_FLARE || nv < 3 || cv < 0 || cv + nv > L->numverts)
            continue;

        vec3_t cmins, cmaxs;
        ClearBounds(cmins, cmaxs);
        for (int k = 0; k < nv; k++)
            AddPointToBounds(L->verts[cv + k].xyz, cmins, cmaxs);

        for (int o = fs; o < fs + ns && scale <= 0; o++) {
            const q3dsurface_t *os = &L->surfaces[o];
            const int ov = LittleLong(os->firstVert);
            if (o == c || refs[o] >= skyleaves || LittleLong(os->shaderNum) != sh || LittleLong(os->surfaceType) != type
                || LittleLong(os->numVerts) != nv || LittleLong(os->numIndexes) != ni || ov < 0 || ov + nv > L->numverts)
                continue;

            vec3_t omins, omaxs, s3;
            ClearBounds(omins, omaxs);
            for (int k = 0; k < nv; k++)
                AddPointToBounds(L->verts[ov + k].xyz, omins, omaxs);
            bool ok = true;
            for (int a = 0; a < 3 && ok; a++) {
                ok = omaxs[a] - omins[a] > 0.5f;
                s3[a] = ok ? (cmaxs[a] - cmins[a]) / (omaxs[a] - omins[a]) : 0;
            }
            const float s = (s3[0] + s3[1] + s3[2]) / 3;
            if (!ok || s <= 1.0f || fabsf(s3[0] - s) > s * 1e-3f || fabsf(s3[1] - s) > s * 1e-3f || fabsf(s3[2] - s) > s * 1e-3f)
                continue;

            // the origin from the first corner, then every corner checked against it
            vec3_t at;
            for (int a = 0; a < 3; a++)
                at[a] = L->verts[ov].xyz[a] - L->verts[cv].xyz[a] / s;
            for (int k = 0; k < nv && ok; k++)
                for (int a = 0; a < 3 && ok; a++)
                    ok = fabsf((L->verts[ov + k].xyz[a] - at[a]) * s - L->verts[cv + k].xyz[a]) <= 1.0f + s * 0.01f;
            if (!ok)
                continue;
            scale = s;
            VectorCopy(at, origin);
        }
    }
    Z_Free(refs);

    if (scale <= 0)
        return;
    VectorCopy(origin, bsp->q3_sky_room);
    bsp->q3_sky_room[3] = scale;
    Com_Printf("%s map: a sky room %g times over round %.0f %.0f %.0f, %d of its surfaces copied out past the sky (pt_q3_sky_room)\n",
               bsp->et ? "Enemy Territory" : "Quake III", scale, origin[0], origin[1], origin[2], copies);
}
#endif

/*
THE MAP'S LEAST LIGHT AS STORED (2026-12-18). The compiler worked the floor out
in fractions - "_minlight" x "_color", each channel in floats (q3map2 light.c
LightWorld) - but stored it in bytes, and a float goes into a byte cut to the
whole number below (light_ydnar.c ColorToBytes). The lightmaps hold it so
(lightmaps_ydnar.c StoreSurfaceLightmaps), and the corners of a face whose
lightmap was taken over by them: stiglitz_b1's 18 x 0.73 0.70 0.58 is 13 12 10
in every texel at the floor, not 13.14 12.6 10.44; venice's and oasis's 20 x
0.8 0.84 0.9 is 16 16 18, capuzzo's 24 22 19. (The light grid and the faces lit
by their corners take "_mingridlight" and "_minvertexlight" the same way, where
a map sets them.) Worked here as the compiler did, in floats and
with ET's settings (gamma 1, compensate 1, no exposure), they are the least
texel of the lightmaps of each of our 20 maps whose lightmaps reach the floor
(pirates' do not). A "_color" that does not read as three numbers has 0 for the
missing ones, and none at all is white, as the compiler's.
*/
static void minlight_as_stored(const char *minlight, const char *color, vec3_t out)
{
    double c[3] = { 0.0, 0.0, 0.0 };
    float sample[3], peak = 0.f;
    const float f = (float)atof(minlight);

    if (color)
        sscanf(color, "%lf %lf %lf", &c[0], &c[1], &c[2]);
    if ((float)c[0] == 0.f && (float)c[1] == 0.f && (float)c[2] == 0.f)
        c[0] = c[1] = c[2] = 1.0;
    for (int i = 0; i < 3; i++) {
        const float m = (float)c[i] * f;
        // (through the compiler's gamma of 1: / 255, then x 255 back)
        sample[i] = m > 0.f ? (float)((double)(m / 255.0f) * 255.0f) : 0.f;
        peak = max(peak, sample[i]);
    }
    for (int i = 0; i < 3; i++)
        out[i] = floorf(peak > 255.f ? sample[i] * (255.0f / peak) : sample[i]);
}

int BSP_LoadQ3(bsp_t *bsp, const byte *buf, size_t filelen)
{
    q3load_t L;
    int ret = Q_ERR_SUCCESS;
    int count;

    memset(&L, 0, sizeof(L));
    L.clipplanes = (q3array_t)ARRAY(cplane_t);
    L.clipbrushes = (q3array_t)ARRAY(q3clipbrush_t);
#if USE_REF
    L.tris = (q3array_t)ARRAY(q3tri_t);
    L.tubes = (q3array_t)ARRAY(float[8]);
#endif
    L.leafbrushlist = (q3array_t)ARRAY(int);

    if (filelen < sizeof(q3dheader_t))
        return Q_ERR_FILE_TOO_SMALL;

    L.buf = buf;
    L.filelen = filelen;
    L.header = (const q3dheader_t *)buf;

#define GET(field, lump, type) \
    L.field = get_lump(&L, lump, sizeof(type), &count); \
    if (count < 0) { ret = Q_ERR_BAD_EXTENT; goto fail; } \
    L.num##field = count;

    GET(shaders,        Q3_LUMP_SHADERS,        q3dshader_t);
    GET(planes,         Q3_LUMP_PLANES,         q3dplane_t);
    GET(nodes,          Q3_LUMP_NODES,          q3dnode_t);
    GET(leafs,          Q3_LUMP_LEAFS,          q3dleaf_t);
    GET(leafsurfaces,   Q3_LUMP_LEAFSURFACES,   int32_t);
    GET(leafbrushes,    Q3_LUMP_LEAFBRUSHES,    int32_t);
    GET(models,         Q3_LUMP_MODELS,         q3dmodel_t);
    GET(brushes,        Q3_LUMP_BRUSHES,        q3dbrush_t);
    GET(brushsides,     Q3_LUMP_BRUSHSIDES,     q3dbrushside_t);
    GET(verts,          Q3_LUMP_DRAWVERTS,      q3drawvert_t);
    GET(indexes,        Q3_LUMP_DRAWINDEXES,    int32_t);
    GET(surfaces,       Q3_LUMP_SURFACES,       q3dsurface_t);
    GET(fogs,           Q3_LUMP_FOGS,           q3dfog_t);
#undef GET

    L.vis = get_lump(&L, Q3_LUMP_VISIBILITY, 1, &count);
    if (count < 0) { ret = Q_ERR_BAD_EXTENT; goto fail; }
    L.vislen = count;

    L.entities = get_lump(&L, Q3_LUMP_ENTITIES, 1, &count);
    if (count < 0) { ret = Q_ERR_BAD_EXTENT; goto fail; }
    L.entlen = count;

    // the light grid, kept as it is (BSP_Q3LightLevel); a bad one is left out
    int gridlen = 0;
    const byte *gridlump = get_lump(&L, Q3_LUMP_LIGHTGRID, 1, &gridlen);
    if (gridlen < 0 || !gridlump)
        gridlen = 0;

    if (!L.numnodes || !L.numleafs || !L.nummodels || !L.numplanes) {
        ret = Q_ERR_TOO_FEW;
        goto fail;
    }

#if USE_REF
    Q3Shader_Load();
#endif

    translate_shaders(&L);
#if USE_REF
    build_decal_light(&L, bsp->name);
    build_own_light(&L);
#endif

    if ((ret = build_surfaces(&L)) != 0)
        goto fail;
    if ((ret = build_leaf_brushes(&L)) != 0)
        goto fail;
    if ((ret = build_vis(&L)) != 0)
        goto fail;
#if USE_REF
    clip_world_to_leaves(&L);
    weld_geometry(&L);
#endif

    //
    // sizes
    //
    int numfaces = 0;
#if USE_REF
    int numfogvolumes = 0;
    numfaces = L.tris.count;
#endif
    int numplanes = L.numplanes + L.clipplanes.count + numfaces;
    int numbrushes = L.numbrushes + L.clipbrushes.count;
    int numbrushsides = L.numbrushsides + L.clipplanes.count;
    int numtexinfo = max(L.numshaders, 1);

    size_t memsize = 4096 * 4;
    memsize += HUNK_SIZE(numtexinfo, mtexinfo_t);
    memsize += HUNK_SIZE(numplanes, cplane_t);
    memsize += HUNK_SIZE(numbrushsides, mbrushside_t);
    memsize += HUNK_SIZE(numbrushes, mbrush_t);
    memsize += HUNK_SIZE(L.leafbrushlist.count + 1, mbrush_t *);
    memsize += HUNK_SIZE(L.numoutleafs, mleaf_t);
    memsize += HUNK_SIZE(L.numnodes, mnode_t);
    memsize += HUNK_SIZE(L.nummodels, mmodel_t);
    memsize += HUNK_SIZE(2, marea_t);
    memsize += ALIGN((size_t)L.viscompressedlen, 64);
    memsize += ALIGN((size_t)L.entlen + 1, 64);
    memsize += ALIGN((size_t)gridlen, 64);
#if USE_REF
    memsize += HUNK_SIZE(numfaces, mface_t);
    memsize += HUNK_SIZE(numfaces, byte);       // corner_light_shown
    memsize += HUNK_SIZE(numfaces, byte);       // q3_lightmapped
    memsize += HUNK_SIZE(max(L.tubes.count, 1), float[8]);     // q3_tubes
    memsize += HUNK_SIZE(L.numweldverts, mvertex_t);
    memsize += HUNK_SIZE(L.numedges, medge_t);
    memsize += HUNK_SIZE(numfaces * 3, msurfedge_t);
    memsize += HUNK_SIZE(numfaces * 3 * 2, vec3_t);
    memsize += HUNK_SIZE(numfaces * 3, mbasis_t);
    memsize += HUNK_SIZE(numfaces * 3, byte) * 4;   // corner_alpha, corner_light, corner_own, corner_tuft
    numfogvolumes = build_fog_volumes(&L, NULL);
    memsize += HUNK_SIZE(max(numfogvolumes, 1), mfogvolume_t);
#endif

    Hunk_Begin(&bsp->hunk, memsize);
    bsp->extended = true;
    bsp->q3 = true;
    bsp->et = LittleLong(L.header->version) == ET_BSPVERSION;
    // the lightmap pages its surfaces name, and those of them in the file (BSP_Q3_LoadLightmaps)
    bsp->q3_numlightmaps = 0;
    for (int i = 0; i < L.numsurfaces; i++) {
        const int n = (int)LittleLong(L.surfaces[i].lightmapNum);
        if (n >= 0 && n < Q3_MAX_LIGHTMAP_PAGES)
            bsp->q3_numlightmaps = max(bsp->q3_numlightmaps, n + 1);
    }
    {
        int lmlen = 0;
        get_lump(&L, Q3_LUMP_LIGHTMAPS, 1, &lmlen);
        bsp->q3_filelightmaps = lmlen > 0 ? lmlen / (128 * 128 * 3) : 0;
    }
#if USE_REF
    if (bsp->et)
        Com_Printf("Enemy Territory map: %d surfaces, %d triangles, %d foliage meshes placed%s\n",
                    L.numsurfaces, numfaces, L.numfoliage,
                    L.numtufts ? va(", %d by their own light", L.numtufts) : "");
#endif

    //
    // texinfo: one per shader
    //
    bsp->numtexinfo = numtexinfo;
    bsp->texinfo = ALLOC(sizeof(mtexinfo_t) * numtexinfo);
    for (int i = 0; i < L.numshaders; i++) {
        mtexinfo_t *out = &bsp->texinfo[i];
        char raw[sizeof(L.shaders[i].shader) + 1];
        memcpy(raw, L.shaders[i].shader, sizeof(L.shaders[i].shader));
        raw[sizeof(L.shaders[i].shader)] = 0;

        shader_texinfo_name(raw, out->name, sizeof(out->name));

        // the game sees 15 characters: keep the end, which names the texture
        const char *tail = strrchr(raw, '/');
        Q_strlcpy(out->c.name, tail ? tail + 1 : raw, sizeof(out->c.name));
        out->c.flags = L.surfflags[i];
        out->c.value = L.surfvalue[i];
#if USE_REF
        out->radiance = L.surfvalue[i];
        out->numframes = 1;
        out->next = NULL;
        out->alt = NULL;
#endif
    }

    //
    // planes: the map's, the curve facets', then one per drawn triangle
    //
    bsp->numplanes = numplanes;
    bsp->planes = ALLOC(sizeof(cplane_t) * max(numplanes, 1));
    for (int i = 0; i < L.numplanes; i++) {
        cplane_t *out = &bsp->planes[i];
        for (int k = 0; k < 3; k++)
            out->normal[k] = LittleFloat(L.planes[i].normal[k]);
        out->dist = LittleFloat(L.planes[i].dist);
        SetPlaneType(out);
        SetPlaneSignbits(out);
    }
    if (L.clipplanes.count)
        memcpy(bsp->planes + L.numplanes, L.clipplanes.data, sizeof(cplane_t) * L.clipplanes.count);

    //
    // brush sides and brushes
    //
    bsp->numbrushsides = numbrushsides;
    bsp->brushsides = ALLOC(sizeof(mbrushside_t) * max(numbrushsides, 1));
    for (int i = 0; i < L.numbrushsides; i++) {
        mbrushside_t *out = &bsp->brushsides[i];
        int pn = LittleLong(L.brushsides[i].planeNum);
        int sn = LittleLong(L.brushsides[i].shaderNum);
        if (pn < 0 || pn >= L.numplanes) {
            ret = Q_ERR_BAD_INDEX;
            goto fail;
        }
        out->plane = bsp->planes + pn;
        out->texinfo = (sn >= 0 && sn < L.numshaders) ? bsp->texinfo + sn : &nulltexinfo;
    }
    for (int i = 0; i < L.clipplanes.count; i++) {
        mbrushside_t *out = &bsp->brushsides[L.numbrushsides + i];
        out->plane = bsp->planes + L.numplanes + i;
        out->texinfo = &nulltexinfo;    // set per brush below
    }

    bsp->numbrushes = numbrushes;
    bsp->brushes = ALLOC(sizeof(mbrush_t) * max(numbrushes, 1));
    for (int i = 0; i < L.numbrushes; i++) {
        mbrush_t *out = &bsp->brushes[i];
        int fs = LittleLong(L.brushes[i].firstSide), ns = LittleLong(L.brushes[i].numSides);
        int sn = LittleLong(L.brushes[i].shaderNum);
        if (fs < 0 || ns < 0 || fs + ns > L.numbrushsides) {
            ret = Q_ERR_BAD_INDEX;
            goto fail;
        }
        out->firstbrushside = bsp->brushsides + fs;
        out->numsides = ns;
        out->contents = (sn >= 0 && sn < L.numshaders) ? L.contents[sn] : CONTENTS_SOLID;

        // Quake III climbs a ladder by the side's surface flag, Quake II by
        // the brush's contents
        for (int k = 0; k < ns; k++) {
            int ss = LittleLong(L.brushsides[fs + k].shaderNum);
            if (ss >= 0 && ss < L.numshaders && (LittleLong(L.shaders[ss].surfaceFlags) & Q3_SURF_LADDER))
                out->contents |= CONTENTS_LADDER;
        }
    }
    for (int i = 0; i < L.clipbrushes.count; i++) {
        const q3clipbrush_t *cb = &ARRAY_AT(L.clipbrushes, q3clipbrush_t, i);
        mbrush_t *out = &bsp->brushes[L.numbrushes + i];
        out->firstbrushside = bsp->brushsides + L.numbrushsides + cb->firstplane;
        out->numsides = cb->numplanes;
        out->contents = L.contents[cb->shader];
        for (int k = 0; k < cb->numplanes; k++)
            out->firstbrushside[k].texinfo = bsp->texinfo + cb->shader;
    }

    bsp->numleafbrushes = L.leafbrushlist.count;
    bsp->leafbrushes = ALLOC(sizeof(mbrush_t *) * (L.leafbrushlist.count + 1));
    for (int i = 0; i < L.leafbrushlist.count; i++)
        bsp->leafbrushes[i] = bsp->brushes + ARRAY_AT(L.leafbrushlist, int, i);

    //
    // vis
    //
    if (L.viscompressed) {
        bsp->numvisibility = L.viscompressedlen;
        bsp->vis = ALLOC(L.viscompressedlen);
        memcpy(bsp->vis, L.viscompressed, L.viscompressedlen);
        bsp->visrowsize = L.visrowsize;
    }

    //
    // areas: one open area, area 0 for solid
    //
    bsp->numareas = 2;
    bsp->areas = ALLOC(sizeof(marea_t) * 2);
    bsp->numareaportals = 0;
    bsp->areaportals = NULL;
    bsp->lastareaportal = 0;

    //
    // leafs
    //
    bsp->numleafs = L.numoutleafs;
    bsp->leafs = ALLOC(sizeof(mleaf_t) * L.numoutleafs);
    {
        mleaf_t *solid = &bsp->leafs[0];
        solid->contents = CONTENTS_SOLID;
        solid->cluster = -1;
        solid->area = 0;
        solid->firstleafbrush = bsp->leafbrushes;
#if USE_REF
        solid->visframe = -1;
#endif
    }

    for (int i = 0; i < L.numleafs; i++) {
        const q3dleaf_t *in = &L.leafs[i];
        mleaf_t *out = &bsp->leafs[i + 1];
        int cluster = LittleLong(in->cluster);
        vec3_t mins, maxs, center;

        // the box the centre below is taken from: signed under map_q3_eye_liquid 1 (LIQUID AT THE
        // EYE), else the old unsigned reading, a negative bound about 4.29e9
        const bool signed_box = map_q3_eye_liquid->integer != 0;
        for (int k = 0; k < 3; k++) {
            mins[k] = signed_box ? (float)(int32_t)LittleLong(in->mins[k]) : (float)LittleLong(in->mins[k]);
            maxs[k] = signed_box ? (float)(int32_t)LittleLong(in->maxs[k]) : (float)LittleLong(in->maxs[k]);
        }

        if (cluster < 0) {
            out->cluster = -1;
        } else if (!bsp->vis) {
            out->cluster = 0;
        } else {
            if (cluster >= L.numclusters) {
                ret = Q_ERR_BAD_INDEX;
                goto fail;
            }
            out->cluster = cluster;
        }
        out->area = (cluster < 0) ? 0 : 1;

        out->firstleafbrush = bsp->leafbrushes + L.leaffirst[i + 1];
        out->numleafbrushes = L.leafcount[i + 1];
        out->pointtest = true;

        // what the whole leaf counts as: solid when opaque, else the liquid
        // its middle is in
        VectorAvg(mins, maxs, center);
        out->contents = (cluster < 0) ? CONTENTS_SOLID : 0;
        out->brushcontents = out->contents;
        for (int k = 0; k < out->numleafbrushes; k++) {
            int b = (int)(out->firstleafbrush[k] - bsp->brushes);
            int bc = out->firstleafbrush[k]->contents;
            out->brushcontents |= bc;
            if (cluster >= 0 && b < L.numbrushes && (bc & (MASK_WATER | CONTENTS_MIST)) &&
                brush_contains_point(&L, b, center))
                out->contents |= bc & (MASK_WATER | CONTENTS_MIST);
        }

#if USE_REF
        // The leaf's box as the map has it (signed: LittleLong is unsigned, and a negative bound read
        // through it was about 4.29e9). The centre above takes it only under map_q3_eye_liquid 1.
        for (int k = 0; k < 3; k++) {
            out->mins[k] = (float)(int32_t)LittleLong(in->mins[k]);
            out->maxs[k] = (float)(int32_t)LittleLong(in->maxs[k]);
        }
        out->visframe = -1;
#endif
    }

    for (int m = 1; m < L.nummodels; m++) {
        int idx = L.numleafs + m;
        mleaf_t *out = &bsp->leafs[idx];
        out->cluster = -1;
        out->area = 0;
        out->firstleafbrush = bsp->leafbrushes + L.leaffirst[idx];
        out->numleafbrushes = L.leafcount[idx];
        out->pointtest = true;
        for (int k = 0; k < out->numleafbrushes; k++)
            out->brushcontents |= out->firstleafbrush[k]->contents;
        out->contents = 0;
#if USE_REF
        for (int k = 0; k < 3; k++) {
            out->mins[k] = LittleFloat(L.models[m].mins[k]);
            out->maxs[k] = LittleFloat(L.models[m].maxs[k]);
        }
        out->visframe = -1;
#endif
    }

    //
    // nodes
    //
    bsp->numnodes = L.numnodes;
    bsp->nodes = ALLOC(sizeof(mnode_t) * L.numnodes);
    for (int i = 0; i < L.numnodes; i++) {
        const q3dnode_t *in = &L.nodes[i];
        mnode_t *out = &bsp->nodes[i];
        int pn = LittleLong(in->planeNum);

        if (pn < 0 || pn >= L.numplanes) {
            ret = Q_ERR_BAD_INDEX;
            goto fail;
        }
        out->plane = bsp->planes + pn;

        for (int j = 0; j < 2; j++) {
            int child = LittleLong(in->children[j]);
            if (child < 0) {
                int leaf = -(child + 1);
                if (leaf >= L.numleafs) {
                    ret = Q_ERR_BAD_INDEX;
                    goto fail;
                }
                out->children[j] = (mnode_t *)(bsp->leafs + leaf + 1);
            } else {
                if (child >= L.numnodes) {
                    ret = Q_ERR_BAD_INDEX;
                    goto fail;
                }
                out->children[j] = bsp->nodes + child;
            }
        }

#if USE_REF
        for (int k = 0; k < 3; k++) {
            // (signed: LittleLong is unsigned, and a negative bound read through it was about 4.29e9)
            out->mins[k] = (float)(int32_t)LittleLong(in->mins[k]);
            out->maxs[k] = (float)(int32_t)LittleLong(in->maxs[k]);
        }
        out->visframe = -1;
#endif
    }

#if USE_REF
    //
    // faces: one per drawn triangle
    //
    bsp->numvertices = L.numweldverts;
    bsp->vertices = ALLOC(sizeof(mvertex_t) * max(L.numweldverts, 1));
    for (int i = 0; i < L.numweldverts; i++)
        VectorCopy(L.weldverts[i], bsp->vertices[i].point);

    bsp->numedges = L.numedges;
    bsp->edges = ALLOC(sizeof(medge_t) * max(L.numedges, 1));
    for (int i = 0; i < L.numedges; i++) {
        bsp->edges[i].v[0] = bsp->vertices + L.edges[i][0];
        bsp->edges[i].v[1] = bsp->vertices + L.edges[i][1];
    }

    bsp->numsurfedges = numfaces * 3;
    bsp->surfedges = ALLOC(sizeof(msurfedge_t) * max(numfaces * 3, 1));
    for (int i = 0; i < numfaces * 3; i++) {
        bsp->surfedges[i].edge = bsp->edges + L.surfedgeedge[i];
        bsp->surfedges[i].vert = L.surfedgevert[i];
    }

    bsp->numbasisvectors = numfaces * 3 * 2;
    bsp->basisvectors = ALLOC(sizeof(vec3_t) * max(numfaces * 3 * 2, 1));
    bsp->numbases = numfaces * 3;
    bsp->bases = ALLOC(sizeof(mbasis_t) * max(numfaces * 3, 1));
    // each corner's vertex alpha, for alphaGen vertex (Team Arena's terrain
    // blends one rock into the next by it): indexed as the bases
    bsp->corner_alpha = ALLOC(max(numfaces * 3, 1));
    bsp->corner_light = L.vertlight ? ALLOC(max(numfaces * 3, 1)) : NULL;
    bsp->corner_own = L.vertown ? ALLOC(max(numfaces * 3, 1)) : NULL;
    // ... and a foliage tuft's own light: corner k of a face, channel k of it (A TUFT'S OWN LIGHT)
    bsp->corner_tuft = L.numtufts ? ALLOC(max(numfaces * 3, 1)) : NULL;

    bsp->numfaces = numfaces;
    bsp->faces = ALLOC(sizeof(mface_t) * max(numfaces, 1));

    cplane_t *faceplanes = bsp->planes + L.numplanes + L.clipplanes.count;

    for (int i = 0; i < numfaces; i++) {
        const q3tri_t *tri = &ARRAY_AT(L.tris, q3tri_t, i);
        mface_t *out = &bsp->faces[i];
        cplane_t *plane = &faceplanes[i];
        vec3_t e1, e2, n, sdir;

        VectorSubtract(tri->v[1].xyz, tri->v[0].xyz, e1);
        VectorSubtract(tri->v[2].xyz, tri->v[0].xyz, e2);
        CrossProduct(e2, e1, n);
        VectorNormalize(n);
        VectorCopy(n, plane->normal);
        plane->dist = DotProduct(n, tri->v[0].xyz);
        SetPlaneType(plane);
        SetPlaneSignbits(plane);

        out->firstsurfedge = bsp->surfedges + i * 3;
        out->numsurfedges = 3;
        out->plane = plane;
        out->drawflags = 0;
        out->lightmap = NULL;
        for (int k = 0; k < MAX_LIGHTMAPS; k++)
            out->styles[k] = 255;
        out->numstyles = 0;
        out->texinfo = bsp->texinfo + tri->shader;
        out->q3_foliage = tri->foliage;
        out->q3_turn = tri->turn;
        VectorCopy(tri->turn_pivot, out->q3_turn_pivot);
        out->q3_turn_front = tri->turn_front;
        out->q3_planar = 0;
        if (tri->surface >= 0 && tri->surface < L.numsurfaces) {
            const float *pn = L.surfaces[tri->surface].lightmapVecs[2];
            out->q3_planar = LittleFloat(pn[0]) != 0 || LittleFloat(pn[1]) != 0 || LittleFloat(pn[2]) != 0;
        }
        out->uv_mapped = true;
        triangle_uv_axis(tri, false, out->uv_axis);
        // (THE LIGHTMAP AT EACH FACE: the page + 1, and its mapping as the texture's)
        out->q3_lightmap = tri->lightmap >= 0 ? tri->lightmap + 1 : 0;
        out->q3_surface = tri->surface;
        if (out->q3_lightmap)
            triangle_uv_axis(tri, true, out->lm_axis);
        out->firstbasis = i * 3;

        triangle_sdir(tri, sdir);

        for (int k = 0; k < 3; k++) {
            int s = i * 3 + k;
            float *vn = bsp->basisvectors[s * 2];
            float *vt = bsp->basisvectors[s * 2 + 1];

            VectorCopy(tri->v[k].normal, vn);
            if (VectorNormalize(vn) < 0.5f)
                VectorCopy(n, vn);

            // Gram-Schmidt the triangle's u direction against this corner's normal
            vec3_t t;
            VectorMA(sdir, -DotProduct(vn, sdir), vn, t);
            if (VectorNormalize(t) < 1e-6f) {
                vec3_t up = { 0, 0, 1 };
                if (fabsf(vn[2]) > 0.9f)
                    VectorSet(up, 1, 0, 0);
                CrossProduct(up, vn, t);
                VectorNormalize(t);
            }
            VectorCopy(t, vt);

            bsp->bases[s].normal = s * 2;
            bsp->bases[s].tangent = s * 2 + 1;
            bsp->bases[s].bitangent = s * 2 + 1;

            float a = min(max(tri->v[k].alpha, 0.0f), 1.0f) * 255;
            bsp->corner_alpha[s] = (byte)Q_rint(a);
            if (bsp->corner_light)
                bsp->corner_light[s] = (byte)Q_rint(min(max(tri->v[k].light, 0.0f), 1.0f) * 255);
            if (bsp->corner_own)
                bsp->corner_own[s] = tri->v[k].own < 0.5f ? 0 : (byte)(1 + Q_rint(min(max(tri->v[k].own - 1.0f, 0.0f), 1.0f) * 254));
            if (bsp->corner_tuft)
                bsp->corner_tuft[s] = tri->v[k].tuft[k];
        }
    }

    // the faces of each A PANE BY THE GAME'S CORNER LIGHT, whose corner_light
    // is the light itself rather than a decal's share of it (bsp_mesh.c create_poly)
    bsp->corner_light_shown = NULL;
    if (L.surfpane && bsp->corner_light) {
        bsp->corner_light_shown = ALLOC(max(numfaces, 1));
        memset(bsp->corner_light_shown, 0, max(numfaces, 1));
        for (int k = 0; k < L.numsurfaces; k++) {
            const q3surfrange_t *r = &L.ranges[k];
            if (!L.surfpane[k])
                continue;
            for (int t = max(r->firsttri, 0); t < r->firsttri + r->numtris && t < numfaces; t++)
                bsp->corner_light_shown[t] = 1;
        }
    }

    /* WHICH FACES HAVE A LIGHTMAP OF THEIR OWN (2026-12-17; vkpt bsp_mesh.c
       create_poly, TEXTURE_FLAG_Q3_LIGHTMAP; pt_q3_lightfilter). Those whose
       surface the file gives one, lightmapNum 0 and up - not those the
       compiler lit at their corners (-3: the models it built into the map,
       battery's rocks) or not at all. By face, not by shader: one shader can
       be both, and battery's rock_graynoise has a lightmap on 188 of its
       surfaces and corners on 24. Foliage is lit at its corners whatever the
       file says, as the game draws it. */
    bsp->q3_lightmapped = ALLOC(max(numfaces, 1));
    for (int k = 0; k < L.numsurfaces; k++) {
        const q3surfrange_t *r = &L.ranges[k];
        if ((int)LittleLong(L.surfaces[k].lightmapNum) < 0
            || (int)LittleLong(L.surfaces[k].surfaceType) == Q3_MST_FOLIAGE)
            continue;
        for (int t = max(r->firsttri, 0); t < r->firsttri + r->numtris && t < numfaces; t++)
            bsp->q3_lightmapped[t] = 1;
    }

    // the room q3map2 copied out past the sky, if the map has one (A SKY ROOM COPIED OUT PAST THE SKY)
    find_sky_room(&L, bsp);

    // no node or leaf face lists: the path tracers walk bsp->faces, and the
    // classic renderers do not draw Quake III maps
    bsp->numleaffaces = 0;
    bsp->leaffaces = NULL;

    bsp->numfogvolumes = numfogvolumes;
    bsp->fogvolumes = ALLOC(sizeof(mfogvolume_t) * max(numfogvolumes, 1));
    build_fog_volumes(&L, bsp->fogvolumes);

    // THIN TUBES
    bsp->q3_numtubes = L.tubes.count;
    bsp->q3_tubes = ALLOC(sizeof(float[8]) * max(L.tubes.count, 1));
    if (L.tubes.count)
        memcpy(bsp->q3_tubes, L.tubes.data, sizeof(float[8]) * L.tubes.count);
    Com_DPrintf("%s: %d thin tube segments\n", __func__, L.tubes.count);
#endif

    //
    // models
    //
    bsp->nummodels = L.nummodels;
    bsp->models = ALLOC(sizeof(mmodel_t) * L.nummodels);
    for (int m = 0; m < L.nummodels; m++) {
        const q3dmodel_t *in = &L.models[m];
        mmodel_t *out = &bsp->models[m];

        for (int k = 0; k < 3; k++) {
            out->mins[k] = LittleFloat(in->mins[k]) - 1;
            out->maxs[k] = LittleFloat(in->maxs[k]) + 1;
            out->origin[k] = 0;
        }

        out->headnode = m ? (mnode_t *)(bsp->leafs + L.numleafs + m) : bsp->nodes;

#if USE_REF
        out->radius = RadiusFromBounds(out->mins, out->maxs);
        if (m == 0)
            continue;   // the world's faces are everything no model owns

        int fs = LittleLong(in->firstSurface), ns = LittleLong(in->numSurfaces);
        int first = -1, last = -1;
        for (int k = fs; k < fs + ns && k < L.numsurfaces; k++) {
            const q3surfrange_t *r = &L.ranges[k];
            if (!r->numtris)
                continue;
            if (first < 0)
                first = r->firsttri;
            last = r->firsttri + r->numtris;
        }
        if (first >= 0) {
            out->firstface = bsp->faces + first;
            out->numfaces = last - first;
        }
#endif
    }

    //
    // entities
    //
    bsp->numentitychars = L.entlen;
    bsp->entitystring = ALLOC(L.entlen + 1);
    if (L.entlen)
        memcpy(bsp->entitystring, L.entities, L.entlen);
    bsp->entitystring[L.entlen] = 0;

    /* THE MAP'S LEAST LIGHT (2026-12-09). An Enemy Territory map's compiler
       was told the least light any surface may have: the worldspawn's
       "_minlight" (a floor under the lightmap) or "ambient" (added to all of
       it) - 15 to 22 of the stock maps' 255, which the game shows four times
       over: no shadow on fueldump or oasis is darker than a third of the
       texture. The path tracer has no such floor and its shadows were far
       darker than the game's (Nick: "foliage shadows are too heavy"). Kept
       here for the renderer (vkpt q3stages.c vkpt_q3_minlight, pt_q3_minlight). */
    /* ... AND THE LIGHT ADDED TO EVERY SURFACE (2026-12-09, later). "ambient"
       is not a floor: the compiler starts every lightmap point at "ambient" x
       "_color" and adds the lights to it (battery and radar, 18). And the
       remade etl_ maps have a "_floodlight" - "r g b distance intensity", nine
       of the ten, mostly "1 1 1 16 25": intensity x the colour (brightest
       channel 1) on every surface, less where something stands within the
       distance. 25 of 64 is four tenths of full light on every wall, which is
       why those maps were so much brighter in the game than their sky shaders
       said - it had been taken for sky light. Where the distance is past 64
       units a room's walls are within it everywhere: half, flat. */
    bsp->q3_minlight = 0;
    VectorSet(bsp->q3_mincolor, 1.f, 1.f, 1.f);
    VectorClear(bsp->q3_minbytes);
    VectorClear(bsp->q3_addlight);
    VectorClear(bsp->q3_flood_rgb);
    bsp->q3_floodlight = 0;
    {
        static const char *const keys[5] = { "\"_minlight\"", "\"ambient\"", "\"_ambient\"", "\"_color\"", "\"_floodlight\"" };
        const char *world_end = strchr(bsp->entitystring, '}'), *value[5] = { NULL };
        float ambient = 0.f, color[3] = { 1.f, 1.f, 1.f };

        for (int k = 0; k < 5 && world_end; k++) {
            const char *key = strstr(bsp->entitystring, keys[k]);
            if (!key || key > world_end)
                continue;
            key = strchr(key + strlen(keys[k]), '"');
            if (key && key < world_end)
                value[k] = key + 1;
        }
        if (value[0])
            bsp->q3_minlight = max(0.f, min((float)atof(value[0]), 64.f));
        if (value[2])
            ambient = (float)atof(value[2]);
        if (ambient == 0.f && value[1])
            ambient = (float)atof(value[1]);
        if (value[3] && sscanf(value[3], "%f %f %f", &color[0], &color[1], &color[2]) != 3)
            VectorSet(color, 1.f, 1.f, 1.f);
        for (int i = 0; i < 3; i++)
            bsp->q3_addlight[i] = max(0.f, min(ambient * color[i], 64.f));
        /* (The compiler's floor is "_minlight" x "_color" too, each channel by
           itself: oasis has 20 and 0.8 0.84 0.9, and its unlit rooms' lightmaps
           hold 16 16 18. The floor is its brightest channel, the colour apart.) */
        {
            const float peak = max(color[0], max(color[1], color[2]));

            if (bsp->q3_minlight > 0.f && peak > 0.f) {
                for (int i = 0; i < 3; i++)
                    bsp->q3_mincolor[i] = max(0.f, color[i]) / peak;
                bsp->q3_minlight = min(bsp->q3_minlight * peak, 64.f);
            }
        }
        // ... and as the compiler stored it (pt_q3_minlight_bytes, vkpt q3stages.c)
        if (value[0])
            minlight_as_stored(value[0], value[3], bsp->q3_minbytes);
        if (value[4]) {
            float f[5] = { 0.f, 0.f, 0.f, 1024.f, 128.f };

            if (sscanf(value[4], "%f %f %f %f %f", &f[0], &f[1], &f[2], &f[3], &f[4]) >= 3) {
                float peak = max(f[0], max(f[1], f[2]));
                if (peak <= 0.f) {
                    f[0] = f[1] = 0.94f;
                    f[2] = peak = 1.f;
                }
                if (f[3] < 1.f)
                    f[3] = 1024.f;
                if (f[4] < 1.f)
                    f[4] = 128.f;
                bsp->q3_floodlight = f[4];
                for (int i = 0; i < 3; i++) {
                    bsp->q3_flood_rgb[i] = f[i] / peak;
                    bsp->q3_addlight[i] = min(bsp->q3_addlight[i] + bsp->q3_flood_rgb[i] * f[4] * (f[3] > 64.f ? 0.5f : 1.f), 64.f);
                }
            }
        }
        /* ... AND THE FLOOR UNDER WHAT IT LIT AT ITS CORNERS (2026-12-18;
           pt_q3_minlight_vertex). The compiler floors a surface's corner
           colours at "_minvertexlight" x "_color" - at "_minlight" where the
           worldspawn names no such key (q3map2 light.c) - and not at
           "_minlight": a face whose lightmap it swaps for its corners' colours
           (-approx) is compared with both at "_minlight" and then stored at
           this (lightmaps_ydnar.c ApproximateLuxel, StoreSurfaceLightmaps).
           railgun's hut: walls and roof at 16, its lightmaps at 22. */
        {
            const char *key = strstr(bsp->entitystring, "\"_minvertexlight\"");
            const float peak = max(color[0], max(color[1], color[2]));

            bsp->q3_minvertexlight = bsp->q3_minlight;
            if (key && world_end && key < world_end) {
                key = strchr(key + 17, '"');
                if (key && key < world_end)
                    bsp->q3_minvertexlight = max(0.f, min((float)atof(key + 1) * (peak > 0.f ? peak : 1.f), 64.f));
            }
        }
    }

    //
    // the light grid: the compiler laid it over the world model's bounds in
    // steps of the worldspawn's "gridsize" (64 64 128 unless it says)
    //
    bsp->q3_lightgrid = NULL;
    if (gridlen >= 8 && L.nummodels > 0) {
        vec3_t size = { 64, 64, 128 };
        const char *key = strstr(bsp->entitystring, "gridsize");
        const char *end = strchr(bsp->entitystring, '}');
        if (key && end && key < end) {
            vec3_t v;
            key = strchr(key + 9, '"');
            if (key && sscanf(key + 1, "%f %f %f", &v[0], &v[1], &v[2]) == 3 && v[0] >= 1 && v[1] >= 1 && v[2] >= 1)
                VectorCopy(v, size);
        }
        int64_t points = 1;
        for (int k = 0; k < 3; k++) {
            const float lo = size[k] * ceilf(LittleFloat(L.models[0].mins[k]) / size[k]);
            const float hi = size[k] * floorf(LittleFloat(L.models[0].maxs[k]) / size[k]);
            bsp->q3_lightgrid_origin[k] = lo;
            bsp->q3_lightgrid_size[k] = size[k];
            bsp->q3_lightgrid_bounds[k] = (int)((hi - lo) / size[k]) + 1;
            points *= max(bsp->q3_lightgrid_bounds[k], 0);
        }
        if (points > 0 && points * 8 == gridlen) {
            byte *grid = ALLOC(gridlen);
            memcpy(grid, gridlump, gridlen);
            bsp->q3_lightgrid = grid;
        } else {
            Com_DPrintf("%s: light grid of %d bytes does not fit %d x %d x %d points, left out\n", bsp->name, gridlen,
                        bsp->q3_lightgrid_bounds[0], bsp->q3_lightgrid_bounds[1], bsp->q3_lightgrid_bounds[2]);
        }
    }

    Com_DPrintf("%s: Quake III map, %d shaders, %d brushes + %d curve facets, %d leafs, %d clusters, %d faces\n",
                bsp->name, L.numshaders, L.numbrushes, L.clipbrushes.count, L.numleafs, L.numclusters, numfaces);

    free_load(&L);
    return Q_ERR_SUCCESS;

fail:
    free_load(&L);
    return ret;
}

void BSP_Q3_Init(void)
{
    // How far, in world units, a curve may sag from its true shape when it is
    // cut into triangles - drawn, and for collision. Take effect on the next
    // map load that is not already cached. There is no distance LOD: the cut is
    // made once, at load. 0.25 is twice the triangles of the 0.5 this had (Matt,
    // 2026-11-16: "double it with no lod"); every quarter of the error doubles
    // them again. Curves that meet are cut alike whatever it is (plan_patch_steps).
    map_q3_curve_error = Cvar_Get("map_q3_curve_error", "0.25", 0);
    map_q3_curve_clip_error = Cvar_Get("map_q3_curve_clip_error", "2", 0);

    /* LIQUID AT THE EYE (2026-12-19). A Quake III leaf is not split at a
       liquid's surface (its brushes do not cut the tree), so the liquid at a
       leaf's centre says little about the rest of it, and the path tracer took the
       eye's medium from that centre (vkpt main.c prepare_ubo). Under water the
       eye goes dark and teal and the map's fog is left out. warbell's pond leaf
       (1024..2048, 1024..1536, 320..448) has its centre on the water's top
       (384) and more than 80% of its open space is air: a head above the pond,
       or the grass beside it, was "under water". Enemy Territory asks at the
       eye itself (cg_view.c, CG_PointContents). The centre was also read
       unsigned (LittleLong), so a leaf with a negative side never counted as a
       liquid at all: 460 leaves on 9 of the 28 test maps, which left the eye's
       medium there to ET's own flag - by luck the right answer. Read signed
       with nothing else changed, capuzzo's leaf at (1024..2048, -4096..-3336,
       -256..168) would count as water from its centre, 2% of it wet; so the
       two go together.

       1: the eye's medium on a Quake III map is the liquid of the world's
       brushes at the eye, as Enemy Territory has it (live), and a leaf's own
       liquid is taken at the true centre of its box (at a map load, not for a
       map that is already loaded). 0: both as before.
       On since the game test of 2026-12-19: the dry spots of warbell, battery
       and caen2 show air, every dive stays under water, the reference views
       of the nine maps with water are as they were. Change it before a map
       starts, not from a map's cfg: that runs after the map's file is read,
       and a leaf centre read signed with the eye test off puts dry ground
       under water (capuzzo, etl_bergen, venice, etl_base, stiglitz_b1). */
    map_q3_eye_liquid = Cvar_Get("map_q3_eye_liquid", "1", 0);
    // (registered here so a map cfg can mapcvar it: vkpt material.c map_et_pane_gl1, night43)
    Cvar_Get("map_et_pane_gl1", "0", 0);
}

/*
===============================================================================

THE GAME'S OWN LIGHT AT A POINT (2026-12-09)

The compiler baked the map's light into a grid as well as into its lightmaps:
at every gridsize step, the ambient and the directed light there (the game
lights its models with it). It is the one record in the map of how bright the
game shows each place - a night map's is low everywhere, an interior's is what
the mapper's own lights gave it - and the path tracer has no such lights: they
are compiled away. NOT USED YET: exposing the picture by it was tried and
dropped (it does not tell a night map from a day one where the camera stands;
q3stages.c THE SKY'S OWN LIGHT). Kept for the fill light interiors still lack.

The level is the ambient plus half the directed, as brightness, 0 .. 382; the
eight points around p weighted by nearness, a point in solid (all 0) left out.

===============================================================================
*/
float BSP_Q3LightLevel(const bsp_t *bsp, const vec3_t p)
{
    if (!bsp || !bsp->q3_lightgrid)
        return -1.f;

    int base[3];
    float frac[3];
    for (int k = 0; k < 3; k++) {
        float v = (p[k] - bsp->q3_lightgrid_origin[k]) / bsp->q3_lightgrid_size[k];
        v = max(0.f, min(v, (float)(bsp->q3_lightgrid_bounds[k] - 1)));
        base[k] = min((int)v, max(bsp->q3_lightgrid_bounds[k] - 2, 0));
        frac[k] = v - base[k];
    }

    float sum = 0.f, total = 0.f;
    for (int c = 0; c < 8; c++) {
        int idx[3];
        float w = 1.f;
        for (int k = 0; k < 3; k++) {
            const int up = (c >> k) & 1;
            idx[k] = min(base[k] + up, bsp->q3_lightgrid_bounds[k] - 1);
            w *= up ? frac[k] : 1.f - frac[k];
        }
        const byte *g = bsp->q3_lightgrid
            + 8 * ((size_t)idx[0] + (size_t)idx[1] * bsp->q3_lightgrid_bounds[0]
                   + (size_t)idx[2] * bsp->q3_lightgrid_bounds[0] * bsp->q3_lightgrid_bounds[1]);
        if (!(g[0] | g[1] | g[2] | g[3] | g[4] | g[5]) || w <= 0.f)
            continue;
        sum += w * (0.299f * (g[0] + 0.5f * g[3]) + 0.587f * (g[1] + 0.5f * g[4]) + 0.114f * (g[2] + 0.5f * g[5]));
        total += w;
    }
    return total > 0.f ? sum / total : -1.f;
}
