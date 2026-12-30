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

// q3stages.c -- Quake III shader stages drawn by the path tracer; see q3stages.h

#include "vkpt.h"
#include "q3stages.h"
#include "physical_sky.h"
#include "conversion.h"
#include "shader/vertex_buffer.h"
#include "format/bsp3.h"

#include <assert.h>

// the GPU reads the blend factors with q3shader.h's numbering
static_assert(Q3P_BF_ONE == Q3BF_ONE && Q3P_BF_ZERO == Q3BF_ZERO && Q3P_BF_DST_COLOR == Q3BF_DST_COLOR &&
              Q3P_BF_ONE_MINUS_DST_COLOR == Q3BF_ONE_MINUS_DST_COLOR && Q3P_BF_SRC_ALPHA == Q3BF_SRC_ALPHA &&
              Q3P_BF_ONE_MINUS_SRC_ALPHA == Q3BF_ONE_MINUS_SRC_ALPHA && Q3P_BF_DST_ALPHA == Q3BF_DST_ALPHA &&
              Q3P_BF_ONE_MINUS_DST_ALPHA == Q3BF_ONE_MINUS_DST_ALPHA && Q3P_BF_SRC_COLOR == Q3BF_SRC_COLOR &&
              Q3P_BF_ONE_MINUS_SRC_COLOR == Q3BF_ONE_MINUS_SRC_COLOR &&
              Q3P_BF_SRC_ALPHA_SATURATE == Q3BF_SRC_ALPHA_SATURATE,
              "Q3P_BF_* (shader/constants.h) must match Q3BF_* (q3shader.h)");
static_assert(Q3ALPHA_GT0 == 1 && Q3ALPHA_LT128 == 2 && Q3ALPHA_GE128 == 3,
              "q3_stages.glsl reads the alpha test as 1 GT0, 2 LT128, 3 GE128");

#define MAX_Q3_PROGRAMS     512

typedef struct {
    image_t     *images[Q3S_MAX_ANIMFRAMES];
    int         num_images;
    float       anim_freq;
    int         src_blend, dst_blend;   // never Q3BF_NONE: no blendFunc is ONE, ZERO
    int         alpha_func;             // Q3ALPHA_*
    uint32_t    flags;                  // Q3P_STAGE_*
    int         rgbgen;
    vec3_t      rgb_const;
    q3wave_t    rgb_wave;
    int         alphagen;
    float       alpha_const;
    q3wave_t    alpha_wave;
    int         num_tcmods;
    q3tcmod_t   tcmods[Q3S_MAX_TCMODS];
    // its own surface, from the .mat's stage<N>_* settings (STAGE SETTINGS)
    uint32_t    prop_flags;             // Q3P_PROP_*
    image_t     *prop_images[3];        // roughness, metallic, normals
    float       prop_values[4];         // roughness_override, metalness_factor, specular_factor, bump_scale
    float       glow_factor;            // stage<N>_emissive_factor, 0 = none: Q3P_PROG_STAGE_EMIT
    bool        fake_clouds;            // Quake III's fake cloud shadows: off under pt_q3_cloud_shadow
} q3pstage_t;

static bool q3_cloud_shadows_on(void);

typedef struct {
    bool        in_use;
    int         owner;                  // index of the material that built it
    uint32_t    flags;                  // Q3P_PROG_*
    bool        has_env;                // a reflection-map stage, for pt_q3_env_shine
    bool        shine_metal;            // ... and the shader reads as metal (shine_is_metal)
    bool        env_as_drawn;           // ... drawn as the game draws it, never gloss (vkpt_q3_env_as_drawn)
    bool        env_masked;             // ... a reflection painted behind a mask, lit: never gloss (env_masked_as_drawn)
    bool        has_props;              // a stage has prop_flags: Q3P_PROG_PROPS
    uint32_t    off;                    // 1 << stage: "stage<N>_map off", left out ('mat print')
    int         num_stages;
    int         script_stages;          // ... of which the script's own, stage0 on: the rest are added
    q3pstage_t  stages[Q3P_MAX_STAGES];
    uint32_t    offset;                 // this frame's first vec4 + 1, 0 when not uploaded
    // for the glow as a light (vkpt_q3_light_glow):
    uint32_t    build;                  // which build of it this is, never 0 (vkpt_q3_program_key)
    bool        varies;                 // what it emits changes with time
    bool        glow_moves;             // ... moves over the surface, or is more than one glow
} q3program_t;

static q3program_t programs[MAX_Q3_PROGRAMS];
static uint32_t program_builds;

/*
===============================================================================

STAGE SETTINGS (.mat "stage<N>_<setting>", q3stages.h)

===============================================================================
*/

typedef struct {
    int         scope;                  // Q3SS_SCOPE_*
    int         stage;
    char        material[MAX_QPATH];
    uint32_t    set;                    // 1 << Q3SS_*: what this record states
    uint32_t    none;                   // ... as "there is none"
    uint32_t    unsaved;                // ... typed in the console, not in a file yet
    char        paths[Q3SS_NUM_PATHS][MAX_IMAGE_PATH];
    float       values[Q3SS_COUNT - Q3SS_NUM_PATHS];
} q3override_t;

static q3override_t *overrides;
static int num_overrides, max_overrides;

static const char *const stage_field_names[Q3SS_COUNT] = {
    "map", "texture_roughness", "texture_metallic", "texture_normals",
    "roughness_override", "metalness_factor", "specular_factor", "bump_scale", "emissive_factor",
};

int vkpt_q3_stage_field(const char *word)
{
    if (!word)
        return -1;
    if (!Q_stricmp(word, "texture_base"))
        return Q3SS_MAP;
    for (int f = 0; f < Q3SS_COUNT; f++)
        if (!Q_stricmp(word, stage_field_names[f]))
            return f;
    return -1;
}

const char *vkpt_q3_stage_field_name(int field)
{
    return field >= 0 && field < Q3SS_COUNT ? stage_field_names[field] : "?";
}

int vkpt_q3_stage_parse_key(const char *key, int *field)
{
    *field = -1;

    // "stage" <digit> "_" <setting>
    if (!key || Q_strncasecmp(key, "stage", 5))
        return -1;
    if (key[5] < '0' || key[5] > '9' || key[6] != '_')
        return -1;
    int stage = key[5] - '0';
    if (stage >= Q3P_MAX_STAGES)
        return -1;

    *field = vkpt_q3_stage_field(key + 7);
    return stage;
}

void vkpt_q3_stage_override_clear(int scope)
{
    int n = 0;
    for (int i = 0; i < num_overrides; i++)
        if (overrides[i].scope != scope)
            overrides[n++] = overrides[i];
    num_overrides = n;
}

static q3override_t *find_override(int scope, const char *material, int stage, bool create)
{
    for (int i = 0; i < num_overrides; i++) {
        q3override_t *o = &overrides[i];
        if (o->scope == scope && o->stage == stage && !Q_stricmp(o->material, material))
            return o;
    }
    if (!create)
        return NULL;

    if (num_overrides == max_overrides) {
        max_overrides = max_overrides ? max_overrides * 2 : 256;
        q3override_t *grown = Z_Malloc(sizeof(*grown) * max_overrides);
        if (overrides) {
            memcpy(grown, overrides, sizeof(*grown) * num_overrides);
            Z_Free(overrides);
        }
        overrides = grown;
    }

    q3override_t *o = &overrides[num_overrides++];
    memset(o, 0, sizeof(*o));
    o->scope = scope;
    o->stage = stage;
    Q_strlcpy(o->material, material, sizeof(o->material));
    return o;
}

bool vkpt_q3_stage_setting_add(int scope, const char *material, int stage, int field,
                               const char *value, char *err, size_t err_size)
{
    if (stage < 0 || stage >= Q3P_MAX_STAGES || !material || !value) {
        Q_snprintf(err, err_size, "stages go from 0 to %d", Q3P_MAX_STAGES - 1);
        return false;
    }
    if (field < 0 || field >= Q3SS_COUNT) {
        Q_strlcpy(err, "not a stage setting - map, texture_roughness, texture_metallic, texture_normals, "
                  "roughness_override, metalness_factor, specular_factor, bump_scale or emissive_factor", err_size);
        return false;
    }

    // nothing, or "" (a .mat line arrives with its quote marks), is none too -
    // as for the material's own texture_* (material.c MAT_TextureValueClears)
    bool none = !Q_stricmp(value, "none") || !strcmp(value, "-") || !value[0] || !strcmp(value, "\"\"");
    float number = 0;
    if (field < Q3SS_NUM_PATHS) {
        if (!strcmp(value, "0"))
            none = true;
        // as set_material_attribute: a path cut short names no file
        if (!none && strlen(value) >= MAX_IMAGE_PATH) {
            Q_snprintf(err, err_size, "the path is %u characters, and can be %d at most - shorten the file name",
                       (unsigned)strlen(value), MAX_IMAGE_PATH - 1);
            return false;
        }
    } else if (!none) {
        char *end;
        number = strtof(value, &end);
        if (end == value || *end || !isfinite(number)) {    // (nan, inf: a mapper's file may say anything)
            Q_strlcpy(err, "not a number (or none)", err_size);
            return false;
        }
        if (field == Q3SS_ROUGHNESS_OVERRIDE && number < 0)
            none = true;
        // a half float on the GPU (write_stage)
        if (field == Q3SS_EMISSIVE_FACTOR && !(number >= 0.f && number <= 60000.f)) {
            Q_strlcpy(err, "from 0 up (0 or none: the stage glows only as the material does)", err_size);
            return false;
        }
    }

    q3override_t *o = find_override(scope, material, stage, true);
    const uint32_t bit = 1u << field;
    o->set |= bit;
    if (none) {
        o->none |= bit;
    } else {
        o->none &= ~bit;
        if (field < Q3SS_NUM_PATHS)
            Q_strlcpy(o->paths[field], value, sizeof(o->paths[field]));
        else
            o->values[field - Q3SS_NUM_PATHS] = number;
    }
    if (scope == Q3SS_SCOPE_CONSOLE)
        o->unsaved |= bit;
    return true;
}

// the material (name) is an instance of - "name#1a2b3c4d" -> "name" - or false
static bool instance_base_name(const char *name, char *out, size_t size)
{
    size_t len = strlen(name);
    if (len < 9 || name[len - 9] != '#')
        return false;
    for (size_t i = len - 8; i < len; i++) {
        const int c = Q_tolower(name[i]);
        if (!Q_isdigit(c) && (c < 'a' || c > 'f'))
            return false;
    }
    Q_strlcpy(out, name, min(size, len - 9 + 1));
    return true;
}

bool vkpt_q3_stage_settings(const char *material, int stage, q3stagesettings_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!material || stage < 0 || stage >= Q3P_MAX_STAGES || !num_overrides)
        return false;

    char base[MAX_QPATH];
    const bool instance = instance_base_name(material, base, sizeof(base));

    // most specific first: the material's own name, then the one it is an
    // instance of; within each, the console's, the map's, the global .mat's
    // each Q3SS_SCOPE_*'s rank: the console first, then the map's .mat, the mapper's
    // keywords, our pack (et.mat), the global .mat files
    static const int scope_rank[Q3SS_NUM_SCOPES] = { 4, 1, 0, 3, 2 };
    const q3override_t *by_rank[2 * Q3SS_NUM_SCOPES] = { NULL };
    for (int i = 0; i < num_overrides; i++) {
        const q3override_t *o = &overrides[i];
        if (o->stage != stage)
            continue;
        if (!Q_stricmp(o->material, material))
            by_rank[scope_rank[o->scope]] = o;
        else if (instance && !Q_stricmp(o->material, base))
            by_rank[Q3SS_NUM_SCOPES + scope_rank[o->scope]] = o;
    }

    uint32_t decided = 0;
    for (int r = 0; r < 2 * Q3SS_NUM_SCOPES; r++) {
        const q3override_t *o = by_rank[r];
        if (!o)
            continue;
        for (int f = 0; f < Q3SS_COUNT; f++) {
            const uint32_t bit = 1u << f;
            if (!(o->set & bit) || (decided & bit))
                continue;
            decided |= bit;
            if (o->none & bit)
                continue;
            out->set |= bit;
            if (f < Q3SS_NUM_PATHS)
                out->paths[f] = o->paths[f];
            else
                out->values[f - Q3SS_NUM_PATHS] = o->values[f - Q3SS_NUM_PATHS];
        }
    }
    return out->set != 0;
}

const char *vkpt_q3_stage_override(const char *material, int stage)
{
    q3stagesettings_t s;
    if (!vkpt_q3_stage_settings(material, stage, &s) || !(s.set & (1u << Q3SS_MAP)))
        return NULL;
    // "off" names no image: the stage is not drawn (vkpt_q3_stage_off)
    if (!Q_stricmp(s.paths[Q3SS_MAP], Q3SS_MAP_OFF))
        return NULL;
    return s.paths[Q3SS_MAP];
}

bool vkpt_q3_stage_off(const char *material, int stage)
{
    q3stagesettings_t s;
    return material && vkpt_q3_stage_settings(material, stage, &s) && (s.set & (1u << Q3SS_MAP))
        && !Q_stricmp(s.paths[Q3SS_MAP], Q3SS_MAP_OFF);
}

void vkpt_q3_stage_format_value(const q3stagesettings_t *s, int field, char *out, size_t size)
{
    if (field < 0 || field >= Q3SS_COUNT || !(s->set & (1u << field)))
        Q_strlcpy(out, field < Q3SS_NUM_PATHS ? "0" : field == Q3SS_ROUGHNESS_OVERRIDE ? "-1" : "none", size);
    else if (field < Q3SS_NUM_PATHS)
        Q_strlcpy(out, s->paths[field], size);
    else
        Q_snprintf(out, size, "%g", s->values[field - Q3SS_NUM_PATHS]);
}

// one record's setting as a .mat value, "none" included
static void format_override_value(const q3override_t *o, int field, char *out, size_t size)
{
    q3stagesettings_t s;
    memset(&s, 0, sizeof(s));
    if (!(o->none & (1u << field))) {
        s.set = 1u << field;
        if (field < Q3SS_NUM_PATHS)
            s.paths[field] = o->paths[field];
        else
            s.values[field - Q3SS_NUM_PATHS] = o->values[field - Q3SS_NUM_PATHS];
    }
    vkpt_q3_stage_format_value(&s, field, out, size);
}

bool vkpt_q3_stage_unsaved(const char *material)
{
    for (int i = 0; i < num_overrides; i++) {
        const q3override_t *o = &overrides[i];
        if (o->scope == Q3SS_SCOPE_CONSOLE && o->unsaved && !Q_stricmp(o->material, material))
            return true;
    }
    return false;
}

bool vkpt_q3_stage_unsaved_get(const char *material, int index, char *key, size_t key_size,
                               char *value, size_t value_size)
{
    for (int stage = 0; stage < Q3P_MAX_STAGES; stage++) {
        const q3override_t *o = find_override(Q3SS_SCOPE_CONSOLE, material, stage, false);
        if (!o || !o->unsaved)
            continue;
        for (int f = 0; f < Q3SS_COUNT; f++) {
            if (!(o->unsaved & (1u << f)) || index-- > 0)
                continue;
            Q_snprintf(key, key_size, "stage%d_%s", stage, stage_field_names[f]);
            format_override_value(o, f, value, value_size);
            return true;
        }
    }
    return false;
}

void vkpt_q3_stage_saved(const char *material, bool map_scope)
{
    char err[128], value[MAX_IMAGE_PATH];

    for (int stage = 0; stage < Q3P_MAX_STAGES; stage++) {
        q3override_t *o = find_override(Q3SS_SCOPE_CONSOLE, material, stage, false);
        if (!o || !o->unsaved)
            continue;
        // into the file's own scope too, the way the next 'mat reload' reads it
        for (int f = 0; f < Q3SS_COUNT; f++) {
            if (!(o->unsaved & (1u << f)))
                continue;
            format_override_value(o, f, value, sizeof(value));
            vkpt_q3_stage_setting_add(map_scope ? Q3SS_SCOPE_MAP : Q3SS_SCOPE_GLOBAL, material, stage, f,
                                      value, err, sizeof(err));
        }
        // the add may have moved the table
        o = find_override(Q3SS_SCOPE_CONSOLE, material, stage, false);
        if (o)
            o->unsaved = 0;
    }
}

/*
===============================================================================

BUILDING

===============================================================================
*/

static bool has_lightmap_stage(const q3shader_t *q3)
{
    for (int i = 0; i < q3->num_stages; i++)
        if (q3->stages[i].lightmap)
            return true;
    return false;
}

// A $lightmap multiplied in somewhere after stage `after`.
static bool lightmap_filter_after(const q3shader_t *q3, int after)
{
    for (int i = after + 1; i < q3->num_stages; i++)
        if (q3->stages[i].lightmap && q3->stages[i].blend == Q3BLEND_FILTER)
            return true;
    return false;
}

/* An environment-mapped stage on a lightmapped surface that nothing lights:
   added on top after the light was applied, Quake III's stand-in for a shine.
   The path tracer reflects for real, so the stage is not drawn. Before a
   lightmap multiply it is part of the surface colour and stays. */
static bool env_after_light(const q3shader_t *q3, int i)
{
    const q3stage_t *st = &q3->stages[i];
    return st->env_map && !st->lightmap && has_lightmap_stage(q3) && !lightmap_filter_after(q3, i);
}

static bool env_added_as_drawn(const q3shader_t *q3, int i);

static bool env_is_highlight(const q3shader_t *q3, int i)
{
    return env_after_light(q3, i) && !env_added_as_drawn(q3, i);
}

/* A REFLECTION MAP ADDED AS THE GAME ADDS IT (map_et_env_added, 0; 2026-12-18).
   Such a stage ADDED over an Enemy Territory surface's lit picture (blendFunc
   GL_ONE GL_ONE, after the lightmap) is a picture the game adds in the screen's
   numbers, unlit, read where the view's reflection points. Made a highlight
   above, it is not drawn, and the path tracer's own reflection stands for it:
   a gloss (pt_q3_env_shine), which in a dim room reflects little and is held
   to a tenth of the surface's own light (pt_q3_shine_most). venice's library
   floors are that (textures/venice_floor_c1/office_wood_floor and
   office_tile_floor: the lightmap, floor_c06 or marblefloor_c04 multiplied in,
   envmap_gold_c1 added, tcMod scale 1 1, so a program with a gloss today):
   the gold adds about 7 5 4 of 255 to the game's floor (read at each corner
   and drawn across, as the game reads it), and without it ours was 0.79 of
   the game's there, 50 23 9 where it shows 58 31 15; with it a model of the
   game's arithmetic gives 58 32 17 (review_day/fixes/b3_dark/envmodel2.py).
   View 1 was 0.925 of the game's light, the darkest of the 140. 1: drawn, as
   the added stage of the surface's program it is: what it gives is its glow
   (q3_stages.glsl C00), which the picture adds in its numbers as the game does
   (pt_q3_glow_add), read as the game reads it (pt_q3_env_as_game); and it
   stands for no gloss (has_env: a shine would draw it as its average) and is
   no light (an env stage is never the shader's glow stage). Only GL_ONE
   GL_ONE: on the 28 maps only those two venice floors have it over a lightmap
   (the pianos' GL_ONE_MINUS_DST_ALPHA GL_ONE stay as they are). Not on a
   shader that is a light (q3map_surfacelight): drawn, the stage would count
   as the program's own glow, and the lamp would shine with the reflection
   map alone instead of its lit picture (Q3P_PROG_SELF_LIT, below). Read as the
   program is built (a map load, 'mat reload'). 0 = a highlight, as before. */
static bool env_added_as_drawn(const q3shader_t *q3, int i)
{
    const q3stage_t *st = &q3->stages[i];
    return env_after_light(q3, i) && st->src_blend == Q3BF_ONE && st->dst_blend == Q3BF_ONE &&
           q3->surface_light <= 0 &&
           BSP_Q3_IsEnemyTerritory() && Cvar_Get("map_et_env_added", "0", 0)->integer != 0;
}

/* ... ITS GLOW WHOLE (pt_q3_env_added_whole, global_ubo.h; 2026-12-18). Drawn,
   such a stage is the program's glow, C00, and correct_emissive's bias took
   0.001 of full light off it (q3_stages.glsl EMISSIVE_TRANSFORM_BIAS). That is
   nothing to a lamp, but envmap_gold_c1 is a dark picture: 5 4 3 of 255 on
   average, 0.0017 0.0014 0.0010 of full light made light, so the bias took
   half of its red and nearly all of its blue, and the library floors got
   about half the gold the game adds (venice view 1's wood floor 53.7 26.7 11.2
   where the game shows 57.7 30.6 15.1; a model of the stage with the bias, from
   the picture and each corner's env coordinates, gives 53.8 26.8 10.9, and
   without it 57.7 31.4 16.4: review_day/fixes/b5_small/env_bias_model.py).
   Q3P_PROG_ADDED_ENV marks the program; the cvar takes the bias off its glow. */

/* Quake III faking the shadows of clouds going over: a sky's cloud image
   multiplied over the surface, scrolling - Team Arena's terrain (textures/
   terrain/mpterra*: textures/skies2/clouds2.tga, blendfunc filter, tcMod
   scroll). Left out while pt_q3_cloud_shadow casts real ones from the sky's
   own clouds (write_stage; Matt, 2026-11-26: "disable the environment map"). */
static bool stage_fakes_cloud_shadows(const q3stage_t *st)
{
    if (st->lightmap || st->white || st->video || st->env_map || st->blend != Q3BLEND_FILTER)
        return false;
    if (!Q_stristr(st->map, "skies") && !Q_stristr(st->map, "cloud"))
        return false;
    for (int i = 0; i < st->num_tcmods; i++)
        if (st->tcmods[i].type == Q3TCMOD_SCROLL)
            return true;
    return false;
}

/* A reflection map whose image moves over time - it scrolls, spins, stretches
   or wobbles - is an effect, not Quake III's stand-in for a shine: the orb of
   lightning over q3dm0's console, the CTF banners' shimmer. pt_q3_env_shine
   leaves it drawn as it is. */
static bool env_stage_moves(const q3stage_t *st)
{
    for (int i = 0; i < st->num_tcmods; i++) {
        switch (st->tcmods[i].type) {
        case Q3TCMOD_SCROLL:
        case Q3TCMOD_ROTATE:
        case Q3TCMOD_STRETCH:
        case Q3TCMOD_TURB:
            return true;
        default:
            break;
        }
    }
    return false;
}

/* A REFLECTION PAINTED BEHIND A MASK, LIT (map_et_env_masked, 0; 2026-12-19).
   bremen_final's windows are painted into its walls: textures/bremen/villw1 to
   villw6, villd, door_glass and floor_marble draw a reflection map (envmap_slate,
   then villw1_r.tga - a picture of the map's own street - tcGen environment),
   multiply it by a mask white on the glass and black on the stone (villw1_a,
   blendFunc filter), add the wall's picture over it (villw1.tga, the glass in it
   near black) and multiply the lightmap in. The reflection is part of the lit
   colour: the game shows the part of villw1_r the view's reflection points at,
   times the lightmap. Ours took it for a stand-in for a shine (pt_q3_env_shine):
   the picture's average in its place and a gloss of the real sky over the glass -
   view 2's and 3's window rows a pale lilac at 1.36 of the game's light where the
   wall round them is at 1.09, view 0's lit window (villw6: villw4_r behind
   villw5_a, villwin_c15 added) 93 73 61 where the game shows 91 65 42, pinkish.
   A model of the game's stages (review_day/fixes/b10_panes/gl1full.py) gives
   those glass pixels to 1.03 and 1.02. 1 = such a shader - every reflection map
   in it still, not the lightmap, with a $lightmap multiplied in after it and an
   image multiplied in as the next stage that is not a reflection map, its mask -
   draws its reflection maps as the game reads them (pt_q3_env_as_game) and stands
   for no gloss. Only on an Enemy Territory map. A chrome shader (no program) is
   left as it is: bremen_final's vases. On the 28 maps only bremen_final's nine
   shaders are such (review_day/fixes/b10_panes/envscan.txt); the metals
   that draw their image over the reflection by its alpha (tinfx under xmetal,
   the knights) keep their shine. Read as the program is built (a map load, 'mat
   reload'). 0 = a shine, as before. */
static bool env_masked_as_drawn(const q3shader_t *q3)
{
    bool any = false;

    if (!BSP_Q3_IsEnemyTerritory() || Cvar_Get("map_et_env_masked", "0", 0)->integer == 0)
        return false;
    for (int i = 0; i < q3->num_stages; i++) {
        const q3stage_t *st = &q3->stages[i];
        if (!st->env_map || st->lightmap || env_stage_moves(st))
            continue;
        if (!lightmap_filter_after(q3, i))
            return false;
        int next = i + 1;
        while (next < q3->num_stages && q3->stages[next].env_map && !q3->stages[next].lightmap)
            next++;
        if (next >= q3->num_stages)
            return false;
        const q3stage_t *mask = &q3->stages[next];
        if (mask->lightmap || mask->white || mask->video || !mask->map[0] || mask->blend != Q3BLEND_FILTER)
            return false;
        any = true;
    }
    return any;
}

static float q3_light_curve(void);

static bool name_has_any(const char *name, const char *const *words)
{
    for (int i = 0; words[i]; i++)
        if (Q_stristr(name, words[i]))
            return true;
    return false;
}

/* pt_q3_env_shine: is the shiny part of this shader metal? Quake III played metal
   footsteps on it (surfaceparm metalsteps), or the shader or its reflection map
   is named for a metal ("pewter_shiney", "chrome_env", "tinfx"). A screen, a
   banner, glass, cloth or blood is not, whatever it reflects. */
static bool shine_is_metal(const q3shader_t *q3)
{
    static const char *const not_metal[] = {
        "comp", "screen", "banner", "medal", "glass", "flag", "blood", "tesla", "concrete", NULL
    };
    static const char *const metal[] = {
        "metal", "chrome", "pewter", "tin", "zinc", "steel", "iron", "support", "grate", "grill",
        "door", "pipe", "clang", "brass", "copper", "bronze", "gold", NULL
    };

    if (name_has_any(q3->name, not_metal))
        return false;
    if (q3->surface_flags & Q3_SURF_METALSTEPS)
        return true;
    if (name_has_any(q3->name, metal))
        return true;
    /* (On an Enemy Territory map the reflection map's name does not outweigh what
       the surface says it is: venice's library has a polished wooden floor and a
       marble one under "envmap_gold_c1", and as metal, which has no colour of its
       own, they were black in a dim room - 7 where the game shows 37.) */
    if (q3_light_curve() > 0.f) {
        static const char *const other[] = {
            "wood", "parquet", "marble", "tile", "stone", "brick", "plaster", "carpet", NULL
        };
        if (name_has_any(q3->name, other))
            return false;
        for (int i = 0; i < q3->num_stages; i++)
            if (!q3->stages[i].env_map && !q3->stages[i].lightmap && name_has_any(q3->stages[i].map, other))
                return false;
    }
    for (int i = 0; i < q3->num_stages; i++) {
        const q3stage_t *st = &q3->stages[i];
        if (st->env_map && !st->lightmap && name_has_any(st->map, metal))
            return true;
    }
    return false;
}

/* SHOWN AS IT IS (map_et_unlit_stages, 1; 2026-12-16). A solid Enemy Territory
   shader with no lightmap and no light in its colours ("rgbGen identity", or
   none stated) is drawn in its image's own numbers whatever the light:
   raid_final's lamp glass (textures/magic_misc/lightwhite_2), the flags on
   erdenberg's war table, pirates' sea. With one still image it had no program,
   so it was a surface like any other, and a lamp's glow was made from its
   image's brightest part: the lantern was a small spot in dark glass, 129 where
   the game shows 219. With a program it was lit all the same (Q3P_PROG_IMPLICIT_LIT,
   below). Now all of it is what it gives off, and it reflects no light. Not a
   see-through one (but for the sheets below); not a cut-out, whose mask and
   own test can differ at a distance (black rims); not an implicit shader,
   which the game lights; nor one with a stage whose picture the script's
   reader did not find, which may be its light. 0 = as before.

   A SEE-THROUGH SHEET AS IT IS (map_et_unlit_sheets, 1; 2026-12-17). The game
   draws a see-through sheet with no light in it the same way: each colour layer
   blended over what is behind it in its image's own numbers. Ours lit those
   layers by our light, so in a dim room, at night or under a ship the sheet went
   dark and what is under it showed instead. et_mor's fountain
   (textures/liquids_sd/siwa_water: the dark teal siwa_water.tga blended by its
   own alpha, about 0.54, under alphaFunc GE128, three ripple pictures added over
   it) was 73,60,59 where the game shows 81,78,78 - the teal gone, the floor's
   purple through it. pirates' shallows (textures/pirates/ocean/shore_port, sea
   pictures blended at 0.225 and by the corners' alpha with foam added, over
   sea_down_port, sea.jpg at 0.5) were 86,83,77 for 104,105,100, and under the
   hull 45,47,47 for 58,61,62. The ripples and the foam, added and never lit,
   stood out over the dark layer as bright lines (the real-game review, findings
   19 and 52). So an Enemy Territory sheet drawn by its stages - a liquid
   (bsp_q3.c A LIQUID BY ITS STAGES) or a blended surface (A SURFACE BY ITS
   STAGES) - with no light in any stage is shown as it is too: its layers are
   what it gives off, already weighted by their own alpha (C00, q3_stages.glsl),
   and how much of what is behind shows through is as it was, per pixel. Its
   alphaFunc (siwa_water's GE128) is no cut-out here: a see-through program gets
   no mask (material.c, "Alpha-tested"), so there is no rim to go black, and
   siwa_water's alpha (132 to 142) passes it everywhere. Not an implicit one
   (implicitBlend) either, which the game lights. The same rule changes, on the
   24 maps: oasis's, et_village's and caen2's fountains (siwa_water,
   siwa_water_2), pirates' other sea and horizon sheets, etl_beach's haze2,
   etl_braundorf's _net_rock (123 faces), etl_sp_delivery's kilroy and the
   sherman shadow cards - and, the rule not asking what wears it, a model's
   blended skin with no light in it (the radios' blinking lamps,
   models/mapobjects/radios_sd) - toward the game's colours, but they no longer
   dim with our light, and a flash or a dynamic light no longer lights them.
   One that is also a light - a glow stage makes it one (material.c EVERY GLOW
   IS A LIGHT): siwa_water's ripples, shore_port's foam - sheds what it gives
   off with no light (light_glow_eval's C00), so its colour layers now add to
   the light it casts as well; a layer blended by the corners' alpha
   (shore_port's sea.tga, alphaGen vertex) at its picture's whole alpha, as
   light_glow_eval does not read the corners'. NOT MEASURED: that added light.
   Read as the program is built (a map load, 'mat reload'). 0 = lit as before;
   map_et_unlit_stages 0 = neither. */
static bool q3_unlit_sheet(const q3shader_t *q3)
{
    return q3->translucent && (BSP_Q3_LiquidByStages(q3) || BSP_Q3_BlendByStages(q3)) &&
           Cvar_Get("map_et_unlit_sheets", "1", 0)->integer != 0;
}

static bool q3_shown_as_it_is(const q3shader_t *q3)
{
    if (q3->implicit || !BSP_Q3_IsEnemyTerritory())
        return false;
    // see-through, or cut out by its own alphaFunc: only such a sheet
    if ((q3->translucent || q3->alpha_test) && !q3_unlit_sheet(q3))
        return false;
    for (int i = 0; i < q3->num_stages; i++) {
        const q3stage_t *st = &q3->stages[i];
        if (st->lightmap || st->env_map || (!st->map[0] && !st->white) || st->rgbgen == Q3RGB_LIGHTING || st->rgbgen == Q3RGB_ONE_MINUS_LIGHTING)
            return false;
    }
    return Cvar_Get("map_et_unlit_stages", "1", 0)->integer != 0;
}

/* AS THE GAME DRAWS IT (2026-12-17). An Enemy Territory model's reflection map
   lit by the model's own light (rgbGen lightingDiffuse) is a picture painted on
   it, brightened and darkened by that light - the spawn flagpole (flag_clouds.tga,
   a sunny sky, its only stage) and the gold bars (envmap_gold.tga, a warm room,
   added over a near-black gold.tga). The game shows a light silver pole and shiny
   gold bars. Made chrome, the pole was a mirror of whatever stood round it: dark
   indoors, gold or bronze by a warm wall; under pt_q3_env_shine the bars lost the
   only gold they had and came out flat beige - 12 of the 120 real-game views
   (pictures/rg1_cmp). So they are drawn as the game draws them. Only on Enemy
   Territory maps; a map surface's (rgbGen vertex) keeps the rules it had. */
/* ... OR LIT BY THE PICTURE MULTIPLIED OVER IT (map_et_env_lit_filter, 1;
   2026-12-21). The MG42's belt (models/multiplayer/mg42/bullet, v_mg42_barrel2's
   cartridges) draws envmap_gold.tga unlit (rgbGen identity, tcGen environment)
   and multiplies bullet_yd.tga over it lit by the model's light (blendFunc
   GL_DST_COLOR GL_ZERO, rgbGen lightingDiffuse): gold x picture x light, a
   bright brass. An opaque reflection map with only a filter after it is
   q3_analyze's chrome, so it was a mirror of base 230 (material.c) instead -
   it reflected the dim room and the bullet_yd picture was gone: dark grey
   cartridges where the game shows brass (review_day/fixes/cup, MG42 survey).
   1 = such a reflection map - not lit itself, but a stage after it that
   multiplies what is drawn (filter) is lit by lightingDiffuse - counts as lit
   here, so the shader is drawn by its stages, as the game draws it. Of every
   shader in pak0-2, legacy and the maps' pk3s only that one is such
   (review_day/fixes/brass/scripts/envscan2.py). Read as the program is built (a
   map load, 'mat reload'). 0 = chrome, as before. */
static bool env_lit_by_filter(const q3shader_t *q3, int i)
{
    if (Cvar_Get("map_et_env_lit_filter", "1", 0)->integer == 0)
        return false;
    for (int k = i + 1; k < q3->num_stages; k++) {
        const q3stage_t *st = &q3->stages[k];
        if (st->blend == Q3BLEND_FILTER && !st->lightmap && !st->env_map && st->rgbgen_diffuse)
            return true;
    }
    return false;
}

bool vkpt_q3_env_as_drawn(const q3shader_t *q3)
{
    if (!q3 || q3->sky || q3->portal || !BSP_Q3_IsEnemyTerritory())
        return false;
    bool any = false;
    for (int i = 0; i < q3->num_stages; i++) {
        const q3stage_t *st = &q3->stages[i];
        if (!st->env_map || st->lightmap)
            continue;
        if (!st->rgbgen_diffuse && !env_lit_by_filter(q3, i))
            return false;
        any = true;
    }
    return any;
}

bool vkpt_q3_wants_program(const q3shader_t *q3)
{
    if (!q3 || q3->sky || q3->portal || q3->no_draw || (q3->chrome && !vkpt_q3_env_as_drawn(q3)))
        return false;
    // a reflection map drawn as the game draws it follows the view: a program
    if (vkpt_q3_env_as_drawn(q3))
        return true;
    // (the engine's own water - but not an Enemy Territory map's liquid drawn
    // by its stages: a see-through one, bsp_q3.c A LIQUID BY ITS STAGES, or one
    // whose first stage covers what is behind it and the lightmap lights,
    // A SOLID LIQUID BY ITS STAGES - etl_warbell's river: water_dark.tga, the
    // foam over it by vertex alpha, the lightmap multiplied in)
    const bool liquid_by_stages = BSP_Q3_LiquidByStages(q3) || BSP_Q3_OpaqueLiquidByStages(q3);
    if ((q3->content_flags & (Q3_CONTENTS_WATER | Q3_CONTENTS_SLIME)) && !liquid_by_stages)
        return false;
    if (q3->num_stages < 1)
        return false;

    // drawn from several images: a glow pulsing over a trim, text over a screen
    int images = 0;
    for (int i = 0; i < q3->num_stages; i++) {
        const q3stage_t *st = &q3->stages[i];
        if (st->lightmap || st->white || st->video || !st->map[0])
            continue;
        if (env_is_highlight(q3, i))
            continue;
        images++;
    }

    // (and an Enemy Territory map's liquid by its stages, above, even of one
    // image; its blended pane: bsp_q3.c A PANE BY ITS STAGES, or decal: A
    // DECAL BY ITS STAGES)
    return q3->animated || images >= 2 || (images == 1 && q3_shown_as_it_is(q3)) ||
           ((liquid_by_stages || BSP_Q3_BlendByStages(q3) || BSP_Q3_DecalByStages(q3)) && images >= 1);
}

static image_t *load_stage_image(const char *path, imagetype_t type, imageflags_t flags)
{
    char resolved[MAX_IMAGE_PATH];

    if (!path || !path[0] || path[0] == '$' || path[0] == '*')
        return NULL;

    // an override names its file exactly; a script's ".tga" may be a .jpg
    if (strchr(path, '.') && FS_FileExists(path))
        Q_strlcpy(resolved, path, sizeof(resolved));
    else if (!Q3Shader_ResolveImage(path, resolved, sizeof(resolved)))
        return NULL;

    // the file itself, not an image already loaded from its .jpg/.png twin - so a
    // stage<N>_map switched to a .png beside id's .jpg shows on 'mat reload'
    image_t *image = IMG_FindFile(resolved, type, flags);
    return image == R_NOTEXTURE ? NULL : image;
}

/* Whether a stage's picture was read from one of our own .pkz packs on Enemy
   Territory's path (common/files.c add_et_dir: above the game's pk3s). Those hold
   the game's pictures only as the 2x pack's copies, twice the game's own size
   (tools/et: q2rtx_et_2x.pkz; q2rtx_et_media.pkz has the pbr/ maps alone), so the
   copy's mip 1 is the game's own texel grid. Q3P_STAGE_PACK_TWICE,
   pt_q3_stretched_pack_mip (global_ubo.h). */
static bool stage_image_twice(const image_t *image)
{
    char pack[MAX_OSPATH];

    if (!image || !image->filepath[0] || !FS_ETMode())
        return false;
    if (FS_RealPath(image->filepath, 0, pack, sizeof(pack)) != FS_REALPATH_PACK)
        return false;
    return COM_CompareExtension(pack, ".pkz") == 0;
}

/* Whether anything of the program is left with no light at the surface - C00 in
   q3_stages.glsl's terms - judged from the blends alone. A stage the light
   multiplies (the lightmap, or a lit colour) shows nothing then, and wipes out
   what is under it unless it keeps the destination; any other stage that brings
   its own colour leaves something. */
static bool program_emits(const q3program_t *p)
{
    bool emits = false;

    for (int s = 0; s < p->num_stages; s++) {
        const q3pstage_t *ps = &p->stages[s];
        if (ps->flags & (Q3P_STAGE_HIGHLIGHT | Q3P_STAGE_NO_IMAGE))
            continue;

        if (ps->flags & (Q3P_STAGE_LIGHTMAP | Q3P_STAGE_LIT)) {
            // black x anything, plus what was there x the destination factor
            if (ps->dst_blend == Q3BF_ZERO || ps->dst_blend == Q3BF_SRC_COLOR)
                emits = false;
        } else if (ps->src_blend != Q3BF_ZERO && ps->src_blend != Q3BF_DST_COLOR) {
            emits = true;
        }
    }

    return emits;
}

/* LAYERS BLENDED IN THE PICTURE'S NUMBERS (pt_q3_blend_in_numbers, global_ubo.h;
   2026-12-18). A picture laid over another by its alpha (blendFunc blend) is
   blended by the game in the framebuffer's numbers; the program blends the
   two pictures made light, and a mix of light is brighter than the light of
   the mix, most where the two differ most. stiglitz_b1's terrain lays
   grass_ml03cmp (blue 21 of 255) over road_dirty_gravel (blue 60) by the
   corners' alpha (q3map_alphaMod dotproduct2), the $lightmap filtered over:
   its cave gravel 1.03 1.05 1.09 of the game's, its road 1.01 1.03 1.08 - the
   blue excess the floor in bytes left (review_day/fixes/b4_floor
   blend_test.py, b5_small/blend_survey.py). Such a program may have its blend
   stages blended in numbers (q3_stages.glsl): opaque, no glow of any kind, and
   every such stage before a $lightmap filter - so the light multiplies the
   blended picture as the game's does, C00 ends black, and C10 is the whole of
   it. Not a program with a reflection map (radar's road_puddle1 and
   road_bigpuddle lay the road over two of them): under pt_q3_env_shine its
   map is drawn as its average and its share of the colour is worked out from
   the blend as light, and what the change does there was not worked out.
   Enemy Territory maps only. */
/* (the stages such a program blends: a picture laid over the ones before it by
   its alpha, and every such stage before a $lightmap filter) */
static bool layers_before_filter(const q3program_t *p)
{
    int last_filter = -1, first_layer = -1, last_layer = -1;
    for (int s = 0; s < p->num_stages; s++) {
        const q3pstage_t *ps = &p->stages[s];
        if (ps->flags & Q3P_STAGE_ENV)
            return false;
        if (ps->flags & (Q3P_STAGE_NO_IMAGE | Q3P_STAGE_HIGHLIGHT))
            continue;
        if (ps->flags & Q3P_STAGE_LIGHTMAP) {
            if ((ps->src_blend == Q3BF_DST_COLOR && ps->dst_blend == Q3BF_ZERO) ||
                (ps->src_blend == Q3BF_ZERO && ps->dst_blend == Q3BF_SRC_COLOR))
                last_filter = s;
            continue;
        }
        if (ps->src_blend == Q3BF_SRC_ALPHA && ps->dst_blend == Q3BF_ONE_MINUS_SRC_ALPHA) {
            if (first_layer < 0)
                first_layer = s;
            last_layer = s;
        }
    }
    return first_layer >= 0 && last_filter > last_layer;
}

static bool blend_in_numbers_fits(const q3program_t *p)
{
    if (!BSP_Q3_IsEnemyTerritory() ||
        (p->flags & (Q3P_PROG_TRANSLUCENT | Q3P_PROG_SELF_LIT | Q3P_PROG_GLOW | Q3P_PROG_STAGE_EMIT)))
        return false;
    return layers_before_filter(p);
}

/* ... AND IN A SEE-THROUGH PROGRAM WHERE ITS LAYERS HIDE ALL BEHIND THEM
   (pt_q3_cover_in_numbers, global_ubo.h; 2026-12-20). stiglitz_b1's waterfall
   (textures/stiglitz/waterfall) is see-through by its shader - its first stage
   blends - but that stage's picture (liquids_sd/seawall_foam.tga) has no alpha,
   so it covers all behind it; water_dark.tga is laid over it by the corners'
   alpha (q3map_alphaMod dotproduct2: 1 down the middle of the fall, 0.04 to 0.14
   at its sides) and the lightmap filtered over. The game mixes the two in its
   framebuffer's numbers; the program mixed them as light, so the light grey
   foam weighed more than the dark blue water: view 0's fall 64 of 255 where
   the game shows 56 (r g b 58.9 66.1 67.2 against 50.7 57.9 60.0), whatever
   the other switches said. The same layers as above (layers_before_filter) in
   a see-through program with no glow; q3_stages.glsl blends a stage in numbers
   only where nothing of what is behind shows through the stages before it. */
static bool cover_in_numbers_fits(const q3program_t *p)
{
    if (!BSP_Q3_IsEnemyTerritory() || !(p->flags & Q3P_PROG_TRANSLUCENT) ||
        (p->flags & (Q3P_PROG_SELF_LIT | Q3P_PROG_GLOW | Q3P_PROG_STAGE_EMIT)))
        return false;
    return layers_before_filter(p);
}

/* A PICTURE THAT BRIGHTENS WHAT IS UNDER IT, IN THE PICTURE'S NUMBERS
   (pt_q3_brighten_in_numbers, global_ubo.h; 2026-12-29). blendFunc GL_DST_COLOR
   GL_ONE gives what is there x (1 + the picture), in the framebuffer's numbers.
   venice's bridges (textures/venice_wall_c1/caustics) lay two drifting pictures of
   the water's light over their bricks that way, x a wave of 0.3 to 0.5, and filter
   the lightmap over: a bright line of 0.5 x 0.4 is 1.2 x the bricks' numbers, 1.5 x
   their light. Put together as light the same line was 1.08 x their light, and the
   moving light under the bridges could not be seen
   (review_day/fixes/caustics2). Such a program: opaque, no glow of any kind, no
   reflection map, and every such stage lit by nothing itself and before a
   $lightmap filter, so the light multiplies the brightened picture as the game's
   does and C10 is all of it. Of the 28 maps' world only venice's bridges have one:
   caen2's canal is a covered glow (below), etl_braundorf's freeze_glass is
   see-through. Enemy Territory maps only. */
static bool brighten_in_numbers_fits(const q3program_t *p)
{
    if (!BSP_Q3_IsEnemyTerritory() ||
        (p->flags & (Q3P_PROG_TRANSLUCENT | Q3P_PROG_SELF_LIT | Q3P_PROG_GLOW | Q3P_PROG_STAGE_EMIT)))
        return false;

    int last_filter = -1, last_brighten = -1;
    for (int s = 0; s < p->num_stages; s++) {
        const q3pstage_t *ps = &p->stages[s];
        if (ps->flags & Q3P_STAGE_ENV)
            return false;
        if (ps->flags & (Q3P_STAGE_NO_IMAGE | Q3P_STAGE_HIGHLIGHT))
            continue;
        if (ps->flags & Q3P_STAGE_LIGHTMAP) {
            if ((ps->src_blend == Q3BF_DST_COLOR && ps->dst_blend == Q3BF_ZERO) ||
                (ps->src_blend == Q3BF_ZERO && ps->dst_blend == Q3BF_SRC_COLOR))
                last_filter = s;
            continue;
        }
        if (ps->src_blend == Q3BF_DST_COLOR && ps->dst_blend == Q3BF_ONE) {
            if (ps->flags & (Q3P_STAGE_LIT | Q3P_STAGE_ONE_MINUS_LIT | Q3P_STAGE_CORNER_LIGHT))
                return false;
            last_brighten = s;
        }
    }
    return last_brighten >= 0 && last_filter > last_brighten;
}

/* THE GLOW PUT TOGETHER IN THE PICTURE'S NUMBERS (pt_q3_glow_in_numbers,
   global_ubo.h; 2026-12-19). A see-through program that lights none of its
   stages is all glow, C00, which q3_stages.glsl puts together from its
   pictures made light: each stage's picture decoded from sRGB, times its colour
   as it stands, the stages added and blended as light. The game does all of it
   in the framebuffer's numbers. Where a picture is added over the layers with a
   colour of its own the two part most: rgbGen wave's 0.1 is a number the game
   multiplies the picture's numbers by, and as a factor on the light it shows as
   0.35; the added light is then bright where the picture is and dark where it is
   not. battery's sea (textures/battery/ocean_1 and ocean_0to1: seawall_specular
   added by tcGen environment, sea_bright_na blended over it at 0.8,
   seawall_foam added twice at rgbGen wave 0.1 and 0.2) showed its foam far
   whiter and its troughs darker than the game's: view 2's sea 1.054 of the
   game's light where its land is 1.016, its spread 1.30 of the game's, and a
   model of the stages per pixel (review_day/fixes/b9_sea), the screen's gamma
   taken off the pictures, gives ours as the stages made light (each of them
   x 0.96 to 1.03, R2 0.97; by the numbers 0.84) and the game's by the numbers
   (R2 0.90; made light 0.78). Such a program: see-through, on
   an Enemy Territory map, no stage lit (the lightmap, rgbGen vertex or
   lightingDiffuse unadded, an implicit or a pane's corner light), no filter
   (a factor of the colour under it), no glow of another kind (a .mat glow
   stage, stage<N>_emissive_factor, q3map_surfacelight, stage settings), with
   a layer blended by its alpha and a picture added (blendFunc add, or
   GL_SRC_ALPHA GL_ONE). On the 28 maps' world, by their scripts: battery's three
   sea shaders (ocean_0 too, whose added picture is the reflection map - left
   out, its edge with ocean_0to1 would show), the siwa_water fountains (caen2,
   capuzzo, et_mor, et_village, oasis, teuthonia_final), pirates' shore and
   shore_port, etl_warbell's water_inside_black. A sheet that only blends its
   layers by their alpha is pt_q3_sheet_in_numbers'; a flame or a beam that only
   adds is left as it was. */
static bool glow_in_numbers_fits(const q3program_t *p)
{
    if (!BSP_Q3_IsEnemyTerritory() || !(p->flags & Q3P_PROG_TRANSLUCENT) || p->has_props ||
        (p->flags & (Q3P_PROG_IMPLICIT_LIT | Q3P_PROG_SELF_LIT | Q3P_PROG_GLOW | Q3P_PROG_STAGE_EMIT)))
        return false;

    bool adds = false, blends = false;
    for (int s = 0; s < p->num_stages; s++) {
        const q3pstage_t *ps = &p->stages[s];
        if (ps->flags & (Q3P_STAGE_NO_IMAGE | Q3P_STAGE_HIGHLIGHT))
            continue;
        if (ps->flags & (Q3P_STAGE_LIGHTMAP | Q3P_STAGE_LIT | Q3P_STAGE_ONE_MINUS_LIT |
                         Q3P_STAGE_CORNER_LIGHT | Q3P_STAGE_GLOW))
            return false;
        if (ps->src_blend == Q3BF_DST_COLOR || ps->src_blend == Q3BF_ONE_MINUS_DST_COLOR ||
            ps->dst_blend == Q3BF_SRC_COLOR || ps->dst_blend == Q3BF_ONE_MINUS_SRC_COLOR)
            return false;
        if (ps->dst_blend == Q3BF_ONE && !(ps->flags & Q3P_STAGE_WHITE) &&
            (ps->src_blend == Q3BF_ONE || ps->src_blend == Q3BF_SRC_ALPHA))
            adds = true;
        if ((ps->src_blend == Q3BF_SRC_ALPHA && ps->dst_blend == Q3BF_ONE_MINUS_SRC_ALPHA) ||
            (ps->src_blend == Q3BF_ONE_MINUS_SRC_ALPHA && ps->dst_blend == Q3BF_SRC_ALPHA))
            blends = true;
    }
    return adds && blends;
}

/* THE GLOW OVER A STAGE THAT COVERS ALL (pt_q3_covered_glow_in_numbers,
   global_ubo.h; 2026-12-20). caen2's canal (textures/caen2/river) is
   see-through by its shader - its first stage is a $lightmap filter - but its
   second, river_1.tga with no blendFunc, covers that stage and all behind it,
   and its third adds river_1.tga over itself again by GL_DST_COLOR GL_ONE: the
   picture x (1 + the second read), lit by nothing, in the framebuffer's
   numbers. The program put it together as light, where the dark green picture
   adds a twelfth as much as in numbers, and the glow lost correct_emissive's
   bias, a quarter of a dark picture's red: view 0's canal 19.5 31.9 19.4 where
   the game shows 25.6 36.9 25.6. THE GLOW PUT TOGETHER IN THE PICTURE'S
   NUMBERS (above) does not take it: a stage is the lightmap and one is a
   filter. Such a program: see-through, on an Enemy Territory map, no glow of
   another kind, a stage with no blendFunc and no alphaFunc that nothing
   lights, and every stage after it lit by nothing either (no lightmap, no
   rgbGen vertex or lightingDiffuse, no pane's corner light, no reflection
   map). What the stages before that one did is gone, as in the game. */
static bool covered_glow_fits(const q3program_t *p)
{
    if (!BSP_Q3_IsEnemyTerritory() || !(p->flags & Q3P_PROG_TRANSLUCENT) || p->has_props ||
        (p->flags & (Q3P_PROG_IMPLICIT_LIT | Q3P_PROG_SELF_LIT | Q3P_PROG_GLOW | Q3P_PROG_STAGE_EMIT)))
        return false;

    const int unlit = Q3P_STAGE_LIGHTMAP | Q3P_STAGE_LIT | Q3P_STAGE_ONE_MINUS_LIT |
                      Q3P_STAGE_CORNER_LIGHT | Q3P_STAGE_GLOW | Q3P_STAGE_ENV | Q3P_STAGE_HIGHLIGHT;
    int cover = -1;
    for (int s = 0; s < p->num_stages; s++) {
        const q3pstage_t *ps = &p->stages[s];
        if (ps->flags & Q3P_STAGE_NO_IMAGE)
            continue;
        if (!(ps->flags & unlit) && ps->src_blend == Q3BF_ONE && ps->dst_blend == Q3BF_ZERO &&
            ps->alpha_func == Q3ALPHA_NONE)
            cover = s;
    }
    if (cover < 0)
        return false;
    for (int s = cover + 1; s < p->num_stages; s++) {
        const q3pstage_t *ps = &p->stages[s];
        if (!(ps->flags & Q3P_STAGE_NO_IMAGE) && (ps->flags & unlit))
            return false;
    }
    return true;
}

// the same picture: files of one name, in any directory, of any format -
// materialDev/textures/sfx/proto_zzztpink.jpg is textures/sfx/proto_zzztpink.tga
static bool same_picture(const char *a, const char *b)
{
    if (!a || !b || !a[0] || !b[0])
        return false;

    const char *na = COM_SkipPath(a), *nb = COM_SkipPath(b);
    const char *da = strrchr(na, '.'), *db = strrchr(nb, '.');
    const size_t la = da ? (size_t)(da - na) : strlen(na);
    const size_t lb = db ? (size_t)(db - nb) : strlen(nb);
    return la > 0 && la == lb && !Q_strncasecmp(na, nb, la);
}

/* The stage of `q3` whose own picture `image` is - its map, a frame of its
   animMap, or what a stage<N>_map line puts there - or -1. Not the lightmap,
   $whiteimage or a reflection map. */
static int stage_named_by(const pbr_material_t *mat, const q3shader_t *q3, const image_t *image)
{
    for (int i = 0; i < q3->num_stages && i < Q3P_MAX_STAGES; i++) {
        const q3stage_t *st = &q3->stages[i];
        if (st->lightmap || st->white || st->env_map || st->video)
            continue;
        if (same_picture(vkpt_q3_stage_override(mat->name, i), image->name) ||
            same_picture(st->map, image->name))
            return i;
        for (int f = 0; f < st->num_frames && st->frames; f++)
            if (same_picture(st->frames[f], image->name))
                return i;
    }
    return -1;
}

/* A stage's own surface (STAGE SETTINGS, q3stages.h): what the .mat's
   stage<N>_* lines give it, for q3_stages.glsl. Its maps are data, not colour. */
static void stage_surface(q3program_t *p, q3pstage_t *ps, const char *material, int index,
                          imagetype_t type, imageflags_t flags)
{
    static const uint32_t map_flags[3] = { Q3P_PROP_ROUGH_MAP, Q3P_PROP_METAL_MAP, Q3P_PROP_NORMAL_MAP };
    static const uint32_t value_flags[4] = { Q3P_PROP_ROUGH, Q3P_PROP_METAL, Q3P_PROP_SPEC, Q3P_PROP_BUMP };
    q3stagesettings_t s;

    if (!vkpt_q3_stage_settings(material, index, &s))
        return;

    // its own glow (q3_stages.glsl, vkpt_q3_light_glow)
    if ((s.set & (1u << Q3SS_EMISSIVE_FACTOR)) && s.values[Q3SS_EMISSIVE_FACTOR - Q3SS_NUM_PATHS] > 0.f &&
        !(ps->flags & (Q3P_STAGE_NO_IMAGE | Q3P_STAGE_HIGHLIGHT))) {
        ps->glow_factor = s.values[Q3SS_EMISSIVE_FACTOR - Q3SS_NUM_PATHS];
        p->flags |= Q3P_PROG_STAGE_EMIT;
    }

    for (int m = 0; m < 3; m++) {
        const int field = Q3SS_TEXTURE_ROUGHNESS + m;
        if (!(s.set & (1u << field)))
            continue;
        ps->prop_images[m] = load_stage_image(s.paths[field], type, flags & ~IF_SRGB);
        if (ps->prop_images[m])
            ps->prop_flags |= map_flags[m];
        else
            Com_WPrintf("%s: stage%d_%s %s: not found\n", material, index,
                        vkpt_q3_stage_field_name(field), s.paths[field]);
    }
    for (int v = 0; v < 4; v++) {
        if (s.set & (1u << (Q3SS_ROUGHNESS_OVERRIDE + v))) {
            ps->prop_flags |= value_flags[v];
            ps->prop_values[v] = s.values[v];
        }
    }
    // the bump scale alone says nothing about the surface
    if ((ps->prop_flags & ~Q3P_PROP_BUMP) == 0)
        ps->prop_flags = 0;

    if (ps->prop_flags)
        p->has_props = true;
}

static q3program_t *alloc_program(int owner)
{
    for (int i = 0; i < MAX_Q3_PROGRAMS; i++) {
        q3program_t *p = &programs[i];
        if (p->in_use) {
            // still the program of the live material that built it?
            const pbr_material_t *m = MAT_ForIndex(p->owner);
            if (m && m->q3_program == i + 1)
                continue;
        }
        memset(p, 0, sizeof(*p));
        p->in_use = true;
        p->owner = owner;
        return p;
    }

    Com_WPrintf("Quake III shaders: more than %d animated or layered materials; the rest draw still.\n",
                MAX_Q3_PROGRAMS);
    return NULL;
}

void vkpt_q3_build_program(pbr_material_t *mat, const q3shader_t *q3, imagetype_t type, imageflags_t flags,
                           bool own_base, bool own_emissive)
{
    if (!vkpt_q3_wants_program(q3)) {
        mat->q3_program = 0;
        return;
    }

    // only the live materials have programs, never a definition being parsed
    const int index = MAT_IndexOf(mat);
    if (index < 0) {
        mat->q3_program = 0;
        return;
    }

    // its stages' own roughness / metallic maps follow the material's
    // rough_scale / metal_scale (material.c MAT_SyncUploadScales)
    MAT_UploadScalesChanged();

    q3program_t *p = NULL;
    if (mat->q3_program && mat->q3_program <= MAX_Q3_PROGRAMS &&
        programs[mat->q3_program - 1].in_use && programs[mat->q3_program - 1].owner == index) {
        // rebuilding in place, for "mat reload"
        p = &programs[mat->q3_program - 1];
        memset(p, 0, sizeof(*p));
        p->in_use = true;
        p->owner = index;
    } else {
        p = alloc_program(index);
    }
    if (!p) {
        mat->q3_program = 0;
        return;
    }

    const bool lightmapped = has_lightmap_stage(q3);
    bool any_lighting = lightmapped;
    for (int i = 0; i < q3->num_stages; i++)
        if (q3->stages[i].rgbgen == Q3RGB_LIGHTING)
            any_lighting = true;

    if (q3->translucent)
        p->flags |= Q3P_PROG_TRANSLUCENT;
    /* THE GAME'S FOG PASS OVER A SEE-THROUGH SHADER (pt_fog_q3_see_through,
       global_ubo.h). The game sorts a shader by its first blended stage: one that
       writes depth (depthWrite; an implicit shader's, implicitBlend too) is a grate
       or a window, SS_SEE_THROUGH, any other SS_BLEND0 - unless the script states a
       sort. Up to SS_SEE_THROUGH a shader gets a fog pass (FP_EQUAL, etlegacy
       tr_shader.c FinishShader / GeneratePermanentShader): the fog's colour laid over
       all of it at its own depth, over what it and what is behind it made together;
       SS_BLEND0 gets none. railgun's and radar's window_m03, radar's villwin glass.
       The pass is drawn where the depth is EQUAL, so it lands only on a shader that
       wrote its depth: a stated sort that low (or polygonOffset's, decal) on one that
       writes none gets the pass and it fails against what is behind. Enemy Territory's
       rule: Quake III gives the pass up to SS_OPAQUE only. */
    if (q3->translucent && BSP_Q3_IsEnemyTerritory()) {
        int sort = q3->sort ? q3->sort : q3->polygon_offset ? 4 : q3->stages[0].depth_write ? 5 : 9;
        bool writes = false;    // (a stage that is not blended writes depth unasked)
        for (int i = 0; i < q3->num_stages; i++)
            writes |= q3->stages[i].depth_write || q3->stages[i].blend == Q3BLEND_OPAQUE;
        if (sort <= 5 && writes)
            p->flags |= Q3P_PROG_SEE_THROUGH;
    }
    // Nothing in the shader brings light in: Quake III drew it full bright,
    // which in a path tracer would make every pixel of it a lamp. Its colour
    // stages are lit like any surface instead; what it adds still glows.
    // (an Enemy Territory map's is shown as it is: q3_shown_as_it_is)
    if (!any_lighting && !q3_shown_as_it_is(q3))
        p->flags |= Q3P_PROG_IMPLICIT_LIT;

    p->shine_metal = shine_is_metal(q3);
    p->env_as_drawn = vkpt_q3_env_as_drawn(q3);
    p->env_masked = env_masked_as_drawn(q3);

    /* A PANE BY THE GAME'S CORNER LIGHT (bsp_q3.c, map_et_pane_light): a
       see-through surface drawn by its stages whose colour comes from the map's
       vertex colours - rgbGen vertex or exactVertex, or an implicitBlend
       shader's one stage - is drawn by the game as its image times the light
       baked at its corners. Its lit stages are marked Q3P_STAGE_CORNER_LIGHT:
       on a face that carries that light (vertex-lit, lightmapNum -3; or any
       face, for rgbGen vertex) they are drawn so, unlit (q3_stages.glsl
       q3_corner_light); on any other face of the same shader they stay lit by
       ours, as before - an implicit shader on a lightmapped face, a decal that
       takes its share of the light under it. */
    const bool corner_light = BSP_Q3_BlendByStages(q3);

    // the stage the entry's texture_emissive is the picture of (THE ENTRY'S
    // GLOW, below), which it then never replaces
    const int named_stage = (own_emissive && mat->image_emissive)
        ? stage_named_by(mat, q3, mat->image_emissive) : -1;

    for (int i = 0; i < q3->num_stages && p->num_stages < Q3P_MAX_STAGES; i++) {
        const q3stage_t *st = &q3->stages[i];
        q3pstage_t *ps = &p->stages[p->num_stages++];

        /* "stage<N>_map off": not drawn at all. The slot stays, so the stages
           keep their numbers and their stage<N>_* settings. Matt's slamp2 lamp
           shade (models/mapobjects/slamp/slamp2, 2026-11-17): he wanted its
           reflection map (envmapdimb) gone so the glass reflects for real, and
           "stage1_map 0" only took the entry's image away - the script's came
           back. An env stage turned off is no shine either (has_env). */
        if (vkpt_q3_stage_off(mat->name, i)) {
            ps->src_blend = Q3BF_ONE;   // adds nothing; never read, NO_IMAGE skips it
            ps->dst_blend = Q3BF_ONE;
            ps->flags |= Q3P_STAGE_NO_IMAGE;
            p->off |= 1u << i;
            continue;
        }

        ps->src_blend = st->src_blend;
        ps->dst_blend = st->dst_blend;
        if (ps->src_blend == Q3BF_NONE || ps->dst_blend == Q3BF_NONE) {
            ps->src_blend = Q3BF_ONE;
            ps->dst_blend = Q3BF_ZERO;
        }
        const bool adds = (ps->dst_blend == Q3BF_ONE);

        ps->alpha_func = st->alpha_test ? st->alpha_func : Q3ALPHA_NONE;
        ps->rgbgen = st->rgbgen;
        VectorCopy(st->rgb_const, ps->rgb_const);
        ps->rgb_wave = st->rgb_wave;
        ps->alphagen = st->alphagen;
        ps->alpha_const = st->alpha_const;
        ps->alpha_wave = st->alpha_wave;
        ps->num_tcmods = st->num_tcmods;
        memcpy(ps->tcmods, st->tcmods, sizeof(ps->tcmods));
        ps->anim_freq = st->anim_freq;

        if (st->lightmap) {
            ps->flags |= Q3P_STAGE_LIGHTMAP;
            // the lightmap as a reflection (tcGen environment): Quake III
            // reflecting its own light, a shine
            if (st->env_map) {
                ps->flags |= Q3P_STAGE_ENV;
                if (env_stage_moves(st))
                    ps->flags |= Q3P_STAGE_ENV_EFFECT;
                else
                    p->has_env = true;
            }
            // the lightmap ADDED (as a reflection, or over a glow): a fake shine
            if (adds)
                ps->flags |= Q3P_STAGE_NO_IMAGE | (st->env_map ? Q3P_STAGE_HIGHLIGHT : 0);
            continue;
        }
        if (st->white) {
            ps->flags |= Q3P_STAGE_WHITE;
        } else {
            /* A stage<N>_map whose file is missing leaves the stage as it would
               be without the line: the script's own image. quake3.mat names
               copies in materialDev/ for every stage, and only the edited ones
               are in git - the rest are the pak's own pictures anyway. */
            const char *path = vkpt_q3_stage_override(mat->name, i);
            image_t *override = path ? load_stage_image(path, type, flags | IF_SRGB) : NULL;
            if (path && !override)
                Com_DPrintf("%s: stage%d_map %s not found, drawing the script's image\n",
                            mat->name, i, path);

            // the material's own base or glow, when its .mat names one, is the
            // image of the stage that supplied it
            if (override) {
                ps->images[0] = override;
                ps->num_images = 1;
            } else if (i == q3->diffuse_stage && own_base && mat->image_base) {
                ps->images[0] = mat->image_base;
                ps->num_images = 1;
            } else if (i == q3->emissive_stage && own_emissive && mat->image_emissive &&
                       (named_stage < 0 || named_stage == i)) {
                ps->images[0] = mat->image_emissive;
                ps->num_images = 1;
            } else if (st->num_frames > 1 && st->frames) {
                for (int f = 0; f < st->num_frames && f < Q3S_MAX_ANIMFRAMES; f++) {
                    ps->images[f] = load_stage_image(st->frames[f], type, flags | IF_SRGB);
                    ps->num_images = f + 1;
                }
            } else if (!st->video) {
                ps->images[0] = load_stage_image(st->map, type, flags | IF_SRGB);
                ps->num_images = ps->images[0] ? 1 : 0;
            }

            if (!ps->num_images || !ps->images[0])
                ps->flags |= Q3P_STAGE_NO_IMAGE;
            else if (stage_image_twice(ps->images[0]))
                ps->flags |= Q3P_STAGE_PACK_TWICE;
            ps->fake_clouds = stage_fakes_cloud_shadows(st);
        }

        if (st->env_map) {
            ps->flags |= Q3P_STAGE_ENV;
            if (env_stage_moves(st))
                ps->flags |= Q3P_STAGE_ENV_EFFECT;
            // (one added as the game adds it is drawn, and stands for no gloss)
            else if (!env_added_as_drawn(q3, i))
                p->has_env = true;
            // ... and what it adds is the picture's numbers, none taken off (ITS
            // GLOW WHOLE, after env_added_as_drawn)
            if (env_added_as_drawn(q3, i))
                p->flags |= Q3P_PROG_ADDED_ENV;
            // never drawn; under pt_q3_env_shine it still says where the gloss is
            if (env_is_highlight(q3, i))
                ps->flags |= Q3P_STAGE_HIGHLIGHT;
        }
        if (st->clamp)
            ps->flags |= Q3P_STAGE_CLAMP;
        // the map's vertex alpha, per hit (bsp_mesh.c corner_fade)
        if (st->alphagen == Q3ALPHAGEN_VERTEX)
            ps->flags |= Q3P_STAGE_VERTEX_ALPHA;
        else if (st->alphagen == Q3ALPHAGEN_ONE_MINUS_VERTEX)
            ps->flags |= Q3P_STAGE_ONE_MINUS_VERTEX_ALPHA;

        // rgbGen vertex on a glow is how a misc_model's glow was coloured by
        // its baked vertex light; the glow itself is what matters here
        if (!adds) {
            if (st->rgbgen == Q3RGB_LIGHTING)
                ps->flags |= Q3P_STAGE_LIT;
            else if (st->rgbgen == Q3RGB_ONE_MINUS_LIGHTING)
                ps->flags |= Q3P_STAGE_ONE_MINUS_LIT;
            else if ((p->flags & Q3P_PROG_IMPLICIT_LIT) && !(ps->flags & Q3P_STAGE_WHITE))
                ps->flags |= Q3P_STAGE_LIT;
            if (corner_light && (ps->flags & Q3P_STAGE_LIT) &&
                (st->rgbgen == Q3RGB_LIGHTING ? !st->rgbgen_diffuse : q3->implicit != Q3IMPLICIT_NONE))
                ps->flags |= Q3P_STAGE_CORNER_LIGHT;
        }

        stage_surface(p, ps, mat->name, i, type, flags);
    }

    /* THE ENTRY'S GLOW: what the .mat entry's texture_emissive means for a
       program.
       - The picture of one of its stages (stage_named_by: the same file name, in
         any directory, any frame of an animMap): THAT stage glows - what shows
         of it through the layers over it, fully lit, is emitted, and moves as
         the stage does (Q3P_STAGE_GLOW, q3_stages.glsl).
         textures/base_floor/techfloor (q3dm0) is pink lightning scrolling under
         two metal layers, all of it under the lightmap; Matt named the
         lightning, proto_zzztpink. medal_impressive's glow stage is the
         scrolling text (comp3textd) over the medals; he wanted the MEDAL to be
         what glows (2026-11-16) - medal_impressive.jpg lights all six frames.
       - Any other picture replaces the shader's glow stage (the stage loop
         above: shinymetaldoor_outside3a2_light.png) - unless a stage<N>_map line
         already does - or, with no glow stage, is added over the whole program
         as a glow, the way a Quake II texture's _light map is.
       - A glow stage the entry turns off (stage<N>_map off) counts as none: the
         stage loop skips it before it could take the picture, so the picture is
         added instead. textures/base_light/geolight (2026-11-25): Matt turned
         off its glow stage (a big fake lens flare) and painted a glow in mat
         author; the map was dropped, nothing emitted, and q3map_surfacelight
         made the whole face SELF_LIT below - all glowing or, at emissive_factor
         0, none. */
    p->script_stages = p->num_stages;

    const bool glow_stage_live = q3->emissive_stage >= 0 && !vkpt_q3_stage_off(mat->name, q3->emissive_stage);

    if (named_stage >= 0 && named_stage != q3->emissive_stage && named_stage < p->num_stages) {
        q3pstage_t *ps = &p->stages[named_stage];
        if (!(ps->flags & Q3P_STAGE_NO_IMAGE)) {
            ps->flags |= Q3P_STAGE_GLOW;
            p->flags |= Q3P_PROG_GLOW;
        }
    } else if (own_emissive && mat->image_emissive && named_stage < 0 && !glow_stage_live) {
        if (p->num_stages < Q3P_MAX_STAGES) {
            q3pstage_t *ps = &p->stages[p->num_stages++];
            memset(ps, 0, sizeof(*ps));     // rgbGen and alphaGen identity, no tcMods
            ps->images[0] = mat->image_emissive;
            ps->num_images = 1;
            ps->src_blend = Q3BF_ONE;
            ps->dst_blend = Q3BF_ONE;
            ps->alpha_func = Q3ALPHA_NONE;
        } else {
            Com_WPrintf("%s: texture_emissive %s: the shader has %d stages, no room to add it as a glow\n",
                        mat->name, mat->image_emissive->name, Q3P_MAX_STAGES);
        }
    }

    /* A shader the author marked q3map_surfacelight - "this lights the room" -
       whose every stage the light multiplies: the medal screens (textures/
       base_wall/medal_impressive, a $lightmap filter over all of it), the
       computer screens and banners, and lava, which Quake III drew full bright
       with no lightmap at all. With no light at the surface it is black, so it
       emitted nothing: emissive_factor and default_radiance scaled zero, and
       its light polys were dark. Quake III showed it by the light baked onto
       it. It glows with its colour as fully lit instead, at default_radiance
       (q3_stages.glsl, vkpt_q3_light_glow) - unless the entry chose a stage to
       glow (THE ENTRY'S GLOW above): then only that stage does. */
    if (q3->surface_light > 0 && !program_emits(p) && !(p->flags & Q3P_PROG_GLOW))
        p->flags |= Q3P_PROG_SELF_LIT;

    /* For the glow as a light. A tcMod turb only wobbles the image in place,
       and the light leaves it out (vkpt_q3_light_glow), so it moves nothing. */
    int glows = 0;
    for (int s = 0; s < p->num_stages; s++) {
        const q3pstage_t *ps = &p->stages[s];
        if (ps->flags & (Q3P_STAGE_LIGHTMAP | Q3P_STAGE_HIGHLIGHT | Q3P_STAGE_NO_IMAGE))
            continue;

        // a reflection map counts as its average (vkpt_q3_light_glow), which
        // its tcMods do not move
        bool moves = ps->num_images > 1 && ps->anim_freq > 0;
        for (int t = 0; t < ps->num_tcmods && !(ps->flags & Q3P_STAGE_ENV); t++)
            if (ps->tcmods[t].type == Q3TCMOD_SCROLL || ps->tcmods[t].type == Q3TCMOD_ROTATE ||
                ps->tcmods[t].type == Q3TCMOD_STRETCH)
                moves = true;
        if (moves)
            p->glow_moves = true;
        if (moves || ps->rgbgen == Q3RGB_WAVE || ps->alphagen == Q3ALPHAGEN_WAVE)
            p->varies = true;
        if (ps->dst_blend == Q3BF_ONE && !(ps->flags & (Q3P_STAGE_ENV | Q3P_STAGE_WHITE)))
            glows++;
    }
    if (glows > 1)
        p->glow_moves = true;

    if (blend_in_numbers_fits(p))
        p->flags |= Q3P_PROG_BLEND_IN_NUMBERS;
    if (brighten_in_numbers_fits(p))
        p->flags |= Q3P_PROG_BRIGHTEN_IN_NUMBERS;
    if (cover_in_numbers_fits(p))
        p->flags |= Q3P_PROG_COVER_IN_NUMBERS;
    if (glow_in_numbers_fits(p))
        p->flags |= Q3P_PROG_GLOW_IN_NUMBERS;
    if (covered_glow_fits(p))
        p->flags |= Q3P_PROG_COVERED_GLOW;
    // ITS GLOW WHOLE: only where the added reflection map is all of the glow -
    // a .mat entry's glow stage and a stage<N>_emissive_factor keep their bias
    if (p->flags & (Q3P_PROG_GLOW | Q3P_PROG_STAGE_EMIT))
        p->flags &= ~Q3P_PROG_ADDED_ENV;

    if (++program_builds == 0)
        program_builds = 1;
    p->build = program_builds;

    mat->q3_program = (uint16_t)(p - programs + 1);
}

/* A DECAL OVER WHAT IS BEHIND IT, for a material with no Quake III shader:
   Doom 3's dirt, stains, floor markings and lettering (material.c
   apply_d3_material, Matt 2026-11-27). One stage, see-through, so the
   shader's three evaluations (q3_stages.glsl: C00 no light behind black, C10
   light behind black, C11 light behind white) give its colour and coverage:
     FILTER  src DST_COLOR, dst ZERO, unlit: C10 = 0, C11 = image - a black
             film that lets the image's brightness through (exact for grey dirt)
     BLEND   src SRC_ALPHA, dst ONE_MINUS_SRC_ALPHA, lit: coverage = alpha
     PREMUL  src ONE, dst ONE_MINUS_SRC_ALPHA, lit: coverage = alpha, and the
             colour is image / alpha - images.c d3cover's alpha is the brightest
             channel, so what Doom 3 ADDED over the surface is what covers it */
void vkpt_q3_build_overlay_program(pbr_material_t *mat, image_t *image, int mode)
{
    const int index = MAT_IndexOf(mat);
    if (index < 0 || !image || mode < Q3_OVERLAY_FILTER || mode > Q3_OVERLAY_PREMUL) {
        mat->q3_program = 0;
        return;
    }

    q3program_t *p = NULL;
    if (mat->q3_program && mat->q3_program <= MAX_Q3_PROGRAMS &&
        programs[mat->q3_program - 1].in_use && programs[mat->q3_program - 1].owner == index) {
        p = &programs[mat->q3_program - 1];
        memset(p, 0, sizeof(*p));
        p->in_use = true;
        p->owner = index;
    } else {
        p = alloc_program(index);
    }
    if (!p) {
        mat->q3_program = 0;
        return;
    }

    p->flags = Q3P_PROG_TRANSLUCENT;
    p->num_stages = 1;
    p->script_stages = 1;

    q3pstage_t *ps = &p->stages[0];
    ps->images[0] = image;
    ps->num_images = 1;
    ps->alpha_func = Q3ALPHA_NONE;     // rgbGen / alphaGen identity, no tcMods
    switch (mode) {
    case Q3_OVERLAY_FILTER:
        ps->src_blend = Q3BF_DST_COLOR;
        ps->dst_blend = Q3BF_ZERO;
        break;
    case Q3_OVERLAY_BLEND:
        ps->src_blend = Q3BF_SRC_ALPHA;
        ps->dst_blend = Q3BF_ONE_MINUS_SRC_ALPHA;
        ps->flags |= Q3P_STAGE_LIT;
        break;
    default:
        ps->src_blend = Q3BF_ONE;
        ps->dst_blend = Q3BF_ONE_MINUS_SRC_ALPHA;
        ps->flags |= Q3P_STAGE_LIT;
        break;
    }

    if (++program_builds == 0)
        program_builds = 1;
    p->build = program_builds;

    mat->q3_program = (uint16_t)(p - programs + 1);
}

/* A DOOM 3 GHOST (material.c): the overlay above, and its glow added on top,
   unlit - what the surface emits, in C00 (q3_stages.glsl). Added, it changes
   nothing of what shows through. */
void vkpt_q3_overlay_add_glow(pbr_material_t *mat, image_t *glow)
{
    const int index = MAT_IndexOf(mat);
    if (!glow || index < 0 || !mat->q3_program || mat->q3_program > MAX_Q3_PROGRAMS)
        return;
    q3program_t *p = &programs[mat->q3_program - 1];
    if (!p->in_use || p->owner != index || p->num_stages >= Q3P_MAX_STAGES)
        return;

    q3pstage_t *ps = &p->stages[p->num_stages++];
    memset(ps, 0, sizeof(*ps));
    ps->images[0] = glow;
    ps->num_images = 1;
    ps->alpha_func = Q3ALPHA_NONE;
    ps->src_blend = Q3BF_ONE;
    ps->dst_blend = Q3BF_ONE;
    p->script_stages = p->num_stages;

    if (++program_builds == 0)
        program_builds = 1;
    p->build = program_builds;
}

/* A DOOM 3 PICTURE THAT SPINS (d3material.c, a "rotate" stage; Matt
   2026-11-28: "These fan blades should be spinning" - textures/object/fanspin,
   rotate parm4 + time * parm3: a turn a second on a world surface). Doom 3
   turned the fan's bump, colour and specular stages about the texture's
   middle together, so one opaque stage turns the colour, as tcMod rotate
   does (the q3dm11 fan), with the material's normal and roughness maps as
   its own surface (STAGE SETTINGS) - turned with it - and its alphaTest as
   the cut-out, which the any-hit reads through the same turn
   (q3_mask_coords).
   AND ONE THAT SLIDES (a "translate time * a, time * b" stage: the hell
   flesh crawling, Matt 2026-12-02): tcMod scroll (scroll), picture widths a
   second, its maps sliding with it as Doom 3 slid its bump, colour and
   specular stages together. A slide wraps round; only a turn alone is
   clamped (the fan's blades). */
void vkpt_q3_build_move_program(pbr_material_t *mat, float degrees_per_second, const float scroll[2],
                                bool alpha_tested)
{
    const int index = MAT_IndexOf(mat);
    const bool slides = scroll[0] != 0 || scroll[1] != 0;
    if (index < 0 || !mat->image_base || (degrees_per_second == 0 && !slides)) {
        mat->q3_program = 0;
        return;
    }

    q3program_t *p = NULL;
    if (mat->q3_program && mat->q3_program <= MAX_Q3_PROGRAMS &&
        programs[mat->q3_program - 1].in_use && programs[mat->q3_program - 1].owner == index) {
        p = &programs[mat->q3_program - 1];
        memset(p, 0, sizeof(*p));
        p->in_use = true;
        p->owner = index;
    } else {
        p = alloc_program(index);
    }
    if (!p) {
        mat->q3_program = 0;
        return;
    }

    p->flags = Q3P_PROG_IMPLICIT_LIT;
    p->num_stages = 1;
    p->script_stages = 1;

    q3pstage_t *ps = &p->stages[0];
    ps->images[0] = mat->image_base;
    ps->num_images = 1;
    ps->src_blend = Q3BF_ONE;
    ps->dst_blend = Q3BF_ZERO;
    ps->alpha_func = alpha_tested ? Q3ALPHA_GE128 : Q3ALPHA_NONE;
    ps->flags = Q3P_STAGE_LIT | (slides ? 0 : Q3P_STAGE_CLAMP);
    ps->num_tcmods = 0;
    if (degrees_per_second != 0) {
        ps->tcmods[ps->num_tcmods].type = Q3TCMOD_ROTATE;
        ps->tcmods[ps->num_tcmods].v[0] = degrees_per_second;
        ps->num_tcmods++;
    }
    if (slides) {
        ps->tcmods[ps->num_tcmods].type = Q3TCMOD_SCROLL;
        ps->tcmods[ps->num_tcmods].v[0] = scroll[0];
        ps->tcmods[ps->num_tcmods].v[1] = scroll[1];
        ps->num_tcmods++;
    }

    ps->prop_values[0] = mat->roughness_override;
    ps->prop_values[1] = mat->metalness_factor;
    ps->prop_values[2] = mat->specular_factor;
    ps->prop_values[3] = mat->bump_scale;
    if (mat->image_normals) {
        ps->prop_images[2] = mat->image_normals;
        ps->prop_flags |= Q3P_PROP_NORMAL_MAP | Q3P_PROP_BUMP;
    }
    if (mat->image_roughness) {
        ps->prop_images[0] = mat->image_roughness;
        ps->prop_flags |= Q3P_PROP_ROUGH_MAP;
    }
    if (ps->prop_flags & ~Q3P_PROP_BUMP)
        p->has_props = true;
    else
        ps->prop_flags = 0;

    if (++program_builds == 0)
        program_builds = 1;
    p->build = program_builds;

    mat->q3_program = (uint16_t)(p - programs + 1);
}

/* pt_q3_env_shine: a reflection map standing in for a shine - not on a
   see-through program, where the reflection map is the effect itself, drawn
   over what is behind it (q3dm0's floating logo is a sphere of two spinning
   reflection maps, which as gloss went flat cyan). Nor on one whose reflection
   is painted behind a mask under the light (env_masked_as_drawn). */
static bool program_shines(const q3program_t *p)
{
    return p->has_env && !(p->flags & Q3P_PROG_TRANSLUCENT) && !p->env_as_drawn && !p->env_masked;
}

bool vkpt_q3_program_shines(const pbr_material_t *mat, bool *metal)
{
    *metal = false;
    if (!mat || !mat->q3_program || mat->q3_program > MAX_Q3_PROGRAMS)
        return false;

    const q3program_t *p = &programs[mat->q3_program - 1];
    if (!p->in_use || !program_shines(p))
        return false;

    *metal = p->shine_metal;
    return true;
}

void vkpt_q3_touch_program(const pbr_material_t *mat)
{
    if (!mat || !mat->q3_program || mat->q3_program > MAX_Q3_PROGRAMS)
        return;

    q3program_t *p = &programs[mat->q3_program - 1];
    if (!p->in_use)
        return;

    for (int s = 0; s < p->num_stages; s++) {
        for (int f = 0; f < p->stages[s].num_images; f++)
            if (p->stages[s].images[f])
                p->stages[s].images[f]->registration_sequence = registration_sequence;
        for (int m = 0; m < 3; m++)
            if (p->stages[s].prop_images[m])
                p->stages[s].prop_images[m]->registration_sequence = registration_sequence;
    }
}

/*
===============================================================================

EVALUATING

A texture-coordinate transform is kept as s' = a s + b t + e, t' = c s + d t + f,
stored { a, b, c, d, e, f }. Quake III applies its tcMods in the order the
script lists them; everything before a turb folds into the first matrix and
everything after it into the second, and the turb - which depends on where on
the surface the pixel is - runs between them on the GPU.

===============================================================================
*/

static void affine_identity(float m[6])
{
    m[0] = 1; m[1] = 0; m[2] = 0; m[3] = 1; m[4] = 0; m[5] = 0;
}

// m = n after m
static void affine_then(float m[6], const float n[6])
{
    float r[6];
    r[0] = n[0] * m[0] + n[1] * m[2];
    r[1] = n[0] * m[1] + n[1] * m[3];
    r[2] = n[2] * m[0] + n[3] * m[2];
    r[3] = n[2] * m[1] + n[3] * m[3];
    r[4] = n[0] * m[4] + n[1] * m[5] + n[4];
    r[5] = n[2] * m[4] + n[3] * m[5] + n[5];
    memcpy(m, r, sizeof(r));
}

static float clamp01(float x)
{
    return x < 0.f ? 0.f : x > 1.f ? 1.f : x;
}

static float frac(float x)
{
    return x - floorf(x);
}

static void eval_tcmods(const q3pstage_t *ps, float time, float m1[6], float m2[6],
                        float *turb_amp, float *turb_now)
{
    bool after_turb = false;

    affine_identity(m1);
    affine_identity(m2);
    *turb_amp = 0;
    *turb_now = 0;

    for (int i = 0; i < ps->num_tcmods; i++) {
        const q3tcmod_t *mod = &ps->tcmods[i];
        float n[6];
        affine_identity(n);

        switch (mod->type) {
        case Q3TCMOD_SCROLL:
            // wrapped, as Quake III does, so the numbers stay small
            n[4] = frac(mod->v[0] * time);
            n[5] = frac(mod->v[1] * time);
            break;
        case Q3TCMOD_SCALE:
            n[0] = mod->v[0];
            n[3] = mod->v[1];
            break;
        case Q3TCMOD_ROTATE: {
            // about the middle of the texture (RB_CalcRotateTexCoords)
            float degs = -mod->v[0] * time;
            degs -= 360.f * floorf(degs / 360.f);
            float rad = DEG2RAD(degs);
            float s = sinf(rad), c = cosf(rad);
            n[0] = c;  n[1] = -s;
            n[2] = s;  n[3] = c;
            n[4] = 0.5f - 0.5f * c + 0.5f * s;
            n[5] = 0.5f - 0.5f * s - 0.5f * c;
            break;
        }
        case Q3TCMOD_STRETCH: {
            float w = Q3Shader_EvalWave(&mod->wave, time);
            float p = fabsf(w) > 1e-4f ? 1.f / w : 1.f;
            n[0] = p;
            n[3] = p;
            n[4] = 0.5f - 0.5f * p;
            n[5] = 0.5f - 0.5f * p;
            break;
        }
        case Q3TCMOD_TRANSFORM:
            // "m00 m01 m10 m11 t0 t1": s' = s m00 + t m10 + t0, t' = s m01 + t m11 + t1
            n[0] = mod->v[0];
            n[1] = mod->v[2];
            n[2] = mod->v[1];
            n[3] = mod->v[3];
            n[4] = mod->v[4];
            n[5] = mod->v[5];
            break;
        case Q3TCMOD_TURB:
            if (!after_turb) {
                *turb_amp = mod->wave.amp;
                *turb_now = frac(mod->wave.phase + time * mod->wave.freq);
                after_turb = true;
            }
            continue;
        default:
            continue;
        }

        affine_then(after_turb ? m2 : m1, n);
    }
}

/*
MOTION (pt_scroll_mv; primary_rays.rgen texture_scroll_prev_offset)

A stage whose tcMods turn or slide its picture over a surface that stays put -
the q3dm11 fan, rotate 256 - leaves that surface a geometry motion vector of
zero. DLSS-RR then blends each frame's blades with the history of the same
pixels, where other blades were, and smears them round (Matt, 2026-11-19). The
vector has to follow the picture.

The pixel at surface coordinates uv shows the texel T(uv), T this frame's
tcMods. Last frame that texel was drawn at uv' with T'(uv') = T(uv), T' last
frame's, so uv' = T'^-1(T(uv)) = D(uv): one affine map per program per frame.
The GPU turns D(uv) - uv into a step along the surface, as it does a scroll.

Worked in doubles and unwrapped. eval_tcmods wraps a scroll into 0..1 to keep
the GPU's numbers small, and a wrap between the two frames would read as a jump
of a whole texture. The turb is left out: it wobbles the picture in place.
*/

// m = n after m, as affine_then
static void affine_then_d(double m[6], const double n[6])
{
    double r[6];
    r[0] = n[0] * m[0] + n[1] * m[2];
    r[1] = n[0] * m[1] + n[1] * m[3];
    r[2] = n[2] * m[0] + n[3] * m[2];
    r[3] = n[2] * m[1] + n[3] * m[3];
    r[4] = n[0] * m[4] + n[1] * m[5] + n[4];
    r[5] = n[2] * m[4] + n[3] * m[5] + n[5];
    memcpy(m, r, sizeof(r));
}

// both of eval_tcmods' matrices in one, without the turb or the wrapping
static void tcmod_transform_d(const q3pstage_t *ps, double time, double m[6])
{
    m[0] = 1; m[1] = 0; m[2] = 0; m[3] = 1; m[4] = 0; m[5] = 0;

    for (int i = 0; i < ps->num_tcmods; i++) {
        const q3tcmod_t *mod = &ps->tcmods[i];
        double n[6] = { 1, 0, 0, 1, 0, 0 };

        switch (mod->type) {
        case Q3TCMOD_SCROLL:
            n[4] = mod->v[0] * time;
            n[5] = mod->v[1] * time;
            break;
        case Q3TCMOD_SCALE:
            n[0] = mod->v[0];
            n[3] = mod->v[1];
            break;
        case Q3TCMOD_ROTATE: {
            double rad = -mod->v[0] * time * (M_PI / 180.0);
            double s = sin(rad), c = cos(rad);
            n[0] = c;  n[1] = -s;
            n[2] = s;  n[3] = c;
            n[4] = 0.5 - 0.5 * c + 0.5 * s;
            n[5] = 0.5 - 0.5 * s - 0.5 * c;
            break;
        }
        case Q3TCMOD_STRETCH: {
            double w = Q3Shader_EvalWave(&mod->wave, (float)time);
            double p = fabs(w) > 1e-4 ? 1.0 / w : 1.0;
            n[0] = p;
            n[3] = p;
            n[4] = 0.5 - 0.5 * p;
            n[5] = 0.5 - 0.5 * p;
            break;
        }
        case Q3TCMOD_TRANSFORM:
            n[0] = mod->v[0];
            n[1] = mod->v[2];
            n[2] = mod->v[1];
            n[3] = mod->v[3];
            n[4] = mod->v[4];
            n[5] = mod->v[5];
            break;
        default:
            continue;
        }

        affine_then_d(m, n);
    }
}

// a stage drawn from an image lying on the surface - not the light,
// $whiteimage, a reflection map (which follows the view, not the surface) or
// one left out
static bool stage_is_picture(const q3pstage_t *ps)
{
    if (ps->flags & (Q3P_STAGE_LIGHTMAP | Q3P_STAGE_WHITE | Q3P_STAGE_ENV |
                     Q3P_STAGE_NO_IMAGE | Q3P_STAGE_HIGHLIGHT))
        return false;
    return ps->num_images > 0;
}

/* Whether the stage paints its own picture over what is under it - a blend or
   an opaque replace - rather than adding a glow to it (ONE, ONE) or
   multiplying it (the lightmap, a filter). */
static bool stage_covers(const q3pstage_t *ps)
{
    if (ps->src_blend == Q3BF_ZERO || ps->src_blend == Q3BF_DST_COLOR ||
        ps->src_blend == Q3BF_ONE_MINUS_DST_COLOR)
        return false;
    return ps->dst_blend != Q3BF_ONE;
}

extern cvar_t *cvar_pt_q3_scroll_mv_layers;

static bool scroll_mv_layers(void)
{
    return cvar_pt_q3_scroll_mv_layers && cvar_pt_q3_scroll_mv_layers->integer != 0;
}

// whether a tcMod of the stage slides, turns or stretches its picture
static bool stage_slides(const q3pstage_t *ps)
{
    for (int i = 0; i < ps->num_tcmods; i++) {
        const q3tcmod_t *mod = &ps->tcmods[i];
        if (mod->type == Q3TCMOD_SCROLL && (mod->v[0] != 0.f || mod->v[1] != 0.f))
            return true;
        if (mod->type == Q3TCMOD_ROTATE && mod->v[0] != 0.f)
            return true;
        if (mod->type == Q3TCMOD_STRETCH)
            return true;
    }
    return false;
}

/* The stage the surface's picture is: the first picture stage. A glow or a
   pulse added over a still base therefore keeps the base's zero, as before.

   None when a later picture stage is painted OVER it. That is Quake III's
   way of showing an effect through holes in a skin or a wall: the moving
   layer goes first and the still skin is alpha-blended on top - Phobos (his
   fx spun 360 degrees a second, scaled 7), Xaero's hook, Sarge's krusade, the
   ammo boxes, the _ow and geomtrn walls, the spawn floors. The skin covers
   nearly all of it (phobos.tga: 94% of texels opaque), so the vector has to
   stay with the skin. Given the moving layer's, DLSS-RR dragged the whole
   skin round with it and smeared it, each triangle its own way (Matt,
   2026-11-19, the podium and the model grid; photo mode, with no motion
   vectors, was right). Only a picture that is on top moves the vector: the
   q3dm11 fans, with just the lightmap over them, still do. */
static const q3pstage_t *motion_stage(const q3program_t *p)
{
    /* pt_q3_scroll_mv_layers (global_ubo.h): no still skin to keep - every
       picture stage slides - and the vector follows the top one that covers,
       the picture on top where they are blended: stiglitz_b1's waterfall,
       foam sliding at 0.5 a second and the dark water over it at 0.75. */
    if (scroll_mv_layers()) {
        const q3pstage_t *top = NULL;
        int pictures = 0;
        bool all_slide = true;
        for (int s = 0; s < p->num_stages; s++) {
            const q3pstage_t *ps = &p->stages[s];
            if (!stage_is_picture(ps))
                continue;
            pictures++;
            if (!stage_slides(ps))
                all_slide = false;
            if (stage_covers(ps))
                top = ps;
        }
        if (pictures > 1 && all_slide && top)
            return top;
    }

    for (int s = 0; s < p->num_stages; s++) {
        const q3pstage_t *ps = &p->stages[s];
        if (!stage_is_picture(ps))
            continue;

        for (int t = s + 1; t < p->num_stages; t++)
            if (stage_is_picture(&p->stages[t]) && stage_covers(&p->stages[t]))
                return NULL;
        return ps;
    }
    return NULL;
}

/* D - identity for the program's picture between time_prev and time, the
   linear part then the offset, so a still picture is exactly zero. False when
   it did not move (or last frame's transform cannot be undone). */
static bool program_motion(const q3program_t *p, double time, double time_prev, float out[6])
{
    if (time == time_prev)
        return false;

    const q3pstage_t *ps = motion_stage(p);
    if (!ps || ps->num_tcmods == 0)
        return false;

    double d[6], prev[6];
    tcmod_transform_d(ps, time, d);
    tcmod_transform_d(ps, time_prev, prev);

    double det = prev[0] * prev[3] - prev[1] * prev[2];
    if (fabs(det) < 1e-12)
        return false;

    double inv[6];
    inv[0] = prev[3] / det;
    inv[1] = -prev[1] / det;
    inv[2] = -prev[2] / det;
    inv[3] = prev[0] / det;
    inv[4] = -(inv[0] * prev[4] + inv[1] * prev[5]);
    inv[5] = -(inv[2] * prev[4] + inv[3] * prev[5]);
    affine_then_d(d, inv);     // last frame's undone, after this frame's

    d[0] -= 1.0;
    d[3] -= 1.0;

    double largest = 0;
    for (int i = 0; i < 6; i++)
        if (fabs(d[i]) > largest)
            largest = fabs(d[i]);
    if (largest < 1e-7)
        return false;          // a scale or a transform: still

    for (int i = 0; i < 6; i++)
        out[i] = (float)d[i];
    return true;
}

static uint32_t float_bits(float f)
{
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    return u;
}

static void put_uvec4(vec4 *dst, uint32_t x, uint32_t y, uint32_t z, uint32_t w)
{
    uint32_t v[4] = { x, y, z, w };
    memcpy(dst, v, sizeof(v));
}

static void put_vec4(vec4 *dst, float x, float y, float z, float w)
{
    float v[4] = { x, y, z, w };
    memcpy(dst, v, sizeof(v));
}

// the animMap frame showing at `time`, NULL when it did not load
static const image_t *stage_frame(const q3pstage_t *ps, float time)
{
    int frame = 0;

    if (ps->num_images <= 0)
        return NULL;
    if (ps->num_images > 1 && ps->anim_freq > 0) {
        frame = (int)floorf(time * ps->anim_freq) % ps->num_images;
        if (frame < 0)
            frame += ps->num_images;
    }
    return ps->images[frame];
}

// rgbGen and alphaGen at `time`; what they leave to the lighting is 1
static void stage_colour(const q3pstage_t *ps, float time, float out[4])
{
    vec3_t rgb = { 1, 1, 1 };
    switch (ps->rgbgen) {
    case Q3RGB_CONST:
        VectorCopy(ps->rgb_const, rgb);
        break;
    case Q3RGB_WAVE: {
        float g = Q3Shader_EvalWave(&ps->rgb_wave, time);
        g = clamp01(g);
        VectorSet(rgb, g, g, g);
        break;
    }
    default:
        break;
    }

    float alpha = 1.f;
    switch (ps->alphagen) {
    case Q3ALPHAGEN_CONST:
        alpha = ps->alpha_const;
        break;
    case Q3ALPHAGEN_WAVE:
        alpha = clamp01(Q3Shader_EvalWave(&ps->alpha_wave, time));
        break;
    case Q3ALPHAGEN_ZERO:
        alpha = 0.f;
        break;
    default:
        break;
    }

    out[0] = rgb[0];
    out[1] = rgb[1];
    out[2] = rgb[2];
    out[3] = alpha;
}

static void write_stage(vec4 *out, const q3pstage_t *ps, float time)
{
    uint32_t flags = ps->flags;
    uint32_t image_index = 0;

    // the fake cloud shadows, while the sky casts real ones
    if (ps->fake_clouds && q3_cloud_shadows_on())
        flags |= Q3P_STAGE_NO_IMAGE;

    if (!(flags & (Q3P_STAGE_NO_IMAGE | Q3P_STAGE_LIGHTMAP | Q3P_STAGE_WHITE)) && ps->num_images > 0) {
        const image_t *image = stage_frame(ps, time);
        if (image)
            image_index = (uint32_t)(image - r_images);
        else
            flags |= Q3P_STAGE_NO_IMAGE;
    }

    float m1[6], m2[6], turb_amp, turb_now;
    eval_tcmods(ps, time, m1, m2, &turb_amp, &turb_now);
    if (turb_amp != 0)
        flags |= Q3P_STAGE_TURB;

    float colour[4];
    stage_colour(ps, time, colour);

    put_uvec4(&out[0], (image_index & 0xffff) | (flags << 16),
              (uint32_t)ps->src_blend | ((uint32_t)ps->dst_blend << 4) | ((uint32_t)ps->alpha_func << 8) |
              ((uint32_t)floatToHalf(ps->glow_factor) << 16),
              float_bits(turb_amp), float_bits(turb_now));
    put_vec4(&out[1], m1[0], m1[1], m1[2], m1[3]);
    put_vec4(&out[2], m1[4], m1[5], m2[0], m2[1]);
    put_vec4(&out[3], m2[2], m2[3], m2[4], m2[5]);
    put_vec4(&out[4], colour[0], colour[1], colour[2], colour[3]);
}

// a stage's own surface, Q3P_PROP_VEC4S after the stages (Q3P_PROG_PROPS)
static void write_stage_props(vec4 *out, const q3pstage_t *ps)
{
    uint32_t index[3];
    for (int m = 0; m < 3; m++)
        index[m] = ps->prop_images[m] ? (uint32_t)(ps->prop_images[m] - r_images) & 0xffff : 0;

    put_uvec4(&out[0], index[0] | (index[1] << 16), index[2] | (ps->prop_flags << 16), 0, 0);
    put_vec4(&out[1], ps->prop_values[0], ps->prop_values[1], ps->prop_values[2],
             (ps->prop_flags & Q3P_PROP_BUMP) ? ps->prop_values[3] : 1.f);
}

static cvar_t *cvar_pt_q3_env_shine;
// the clock the last vkpt_q3_upload drew at, for 'mat print' (vkpt_q3_print_program)
static float last_upload_time;

void vkpt_q3_upload(vec4 *dst, float time, float time_prev)
{
    uint32_t used = 0;
    static bool warned;

    // 1 = a reflection-map stage (tcGen environment: Quake III's painted-on
    // shine) is not drawn; where it showed, the surface is glossy - and metal,
    // when the shader says so - and reflects the real scene. 0 = drawn as
    // Quake III drew it, an image that follows the view. Live.
    if (!cvar_pt_q3_env_shine)
        cvar_pt_q3_env_shine = Cvar_Get("pt_q3_env_shine", "1", 0);
    const bool shine = cvar_pt_q3_env_shine->integer != 0;

    // Quake III's shader clock: the tables repeat, so only its phase matters,
    // but floats lose the fraction after a long session - keep it under a day
    // last frame's, the same step back from the wrapped clock (MOTION). The
    // UBO's time_prev is already this frame's time after a jump.
    const float wrapped = fmodf(time, 86400.f);
    time_prev = wrapped + (time_prev - time);
    if (!(fabsf(wrapped - time_prev) < 1.f))
        time_prev = wrapped;
    time = wrapped;
    last_upload_time = time;

    for (int i = 0; i < MAX_Q3_PROGRAMS; i++) {
        q3program_t *p = &programs[i];
        p->offset = 0;

        if (!p->in_use)
            continue;
        const pbr_material_t *m = MAT_ForIndex(p->owner);
        if (!m || m->q3_program != i + 1) {
            p->in_use = false;
            continue;
        }

        const uint32_t stages_size = 1 + (uint32_t)p->num_stages * Q3P_STAGE_VEC4S;
        const uint32_t props_size = p->has_props ? (uint32_t)p->num_stages * Q3P_PROP_VEC4S : 0;
        float motion[6];
        const bool moves = program_motion(p, time, time_prev, motion);
        const uint32_t size = stages_size + props_size + (moves ? Q3P_MOTION_VEC4S : 0);
        if (used + size > MAX_Q3_STAGE_VEC4S) {
            if (!warned) {
                Com_WPrintf("Quake III shaders: the stage table is full (%d vec4s); some surfaces draw still.\n",
                            MAX_Q3_STAGE_VEC4S);
                warned = true;
            }
            continue;
        }

        vec4 *out = dst + used;
        uint32_t header = (uint32_t)p->num_stages | p->flags;
        if (shine && program_shines(p))
            header |= Q3P_PROG_SHINE | (p->shine_metal ? Q3P_PROG_SHINE_METAL : 0);
        if (p->has_props)
            header |= Q3P_PROG_PROPS;
        // .y: where the MOTION block is, from this vec4 (0 = the picture is still);
        // .z: 1 when that picture covers what is under it, which a see-through
        // surface's vector asks under pt_q3_scroll_mv_layers (primary_rays.rgen
        // texture_scroll_prev_offset)
        const uint32_t motion_at = moves ? stages_size + props_size : 0;
        const q3pstage_t *mps = (moves && scroll_mv_layers()) ? motion_stage(p) : NULL;
        const uint32_t motion_covers = (mps && stage_covers(mps)) ? 1 : 0;
        put_uvec4(&out[0], header, motion_at, motion_covers, 0);
        for (int s = 0; s < p->num_stages; s++)
            write_stage(out + 1 + s * Q3P_STAGE_VEC4S, &p->stages[s], time);
        for (int s = 0; p->has_props && s < p->num_stages; s++)
            write_stage_props(out + stages_size + s * Q3P_PROP_VEC4S, &p->stages[s]);
        if (moves) {
            put_vec4(&out[motion_at], motion[0], motion[1], motion[2], motion[3]);
            put_vec4(&out[motion_at + 1], motion[4], motion[5], 0, 0);
        }

        p->offset = used + 1;
        used += size;
    }
}

uint32_t vkpt_q3_program_offset(const pbr_material_t *mat)
{
    if (!mat || !mat->q3_program || mat->q3_program > MAX_Q3_PROGRAMS)
        return 0;

    const q3program_t *p = &programs[mat->q3_program - 1];
    return p->in_use ? p->offset : 0;
}

/* 'mat print': the program as the GPU gets it - each stage's image (or that it
   has none and is skipped), its blend, its colour now and its flags. A surface
   that draws wrong is then read off the console rather than guessed at: a stage
   showing NO IMAGE is one the compositing leaves out, which for the colour stage
   is a black surface (Matt's q3dm1 disc and q3dm0 fixtures, 2026-11-16). */
void vkpt_q3_print_program(const pbr_material_t *mat)
{
    static const char *const blends[] = {
        "-", "ONE", "ZERO", "DST_COLOR", "1-DST_COLOR", "SRC_ALPHA", "1-SRC_ALPHA",
        "DST_ALPHA", "1-DST_ALPHA", "SRC_COLOR", "1-SRC_COLOR", "SRC_ALPHA_SAT",
    };
#define BLEND_NAME(b) ((b) >= 0 && (b) < (int)q_countof(blends) ? blends[b] : "?")

    if (!mat || !mat->q3_program) {
        Com_Printf("    q3 program: none (the images above are drawn as they are)\n");
        return;
    }
    if (mat->q3_program > MAX_Q3_PROGRAMS || !programs[mat->q3_program - 1].in_use) {
        Com_Printf("    q3 program: %u - NOT IN USE (drawn from the images above)\n", mat->q3_program);
        return;
    }

    const q3program_t *p = &programs[mat->q3_program - 1];
    Com_Printf("    q3 program: %d stages%s%s%s%s%s%s%s%s%s%s%s%s, %s\n", p->num_stages,
               (p->flags & Q3P_PROG_TRANSLUCENT) ? ", translucent" : "",
               (p->flags & Q3P_PROG_IMPLICIT_LIT) ? ", implicit lit" : "",
               (p->flags & Q3P_PROG_SELF_LIT) ? ", self lit" : "",
               (p->flags & Q3P_PROG_GLOW) ? ", entry glow" : "",
               (p->flags & Q3P_PROG_STAGE_EMIT) ? ", stage glow" : "",
               (p->flags & Q3P_PROG_ADDED_ENV) ? ", added reflection map (whole under pt_q3_env_added_whole)" : "",
               (p->flags & Q3P_PROG_BLEND_IN_NUMBERS) ? ", layers by alpha (in numbers under pt_q3_blend_in_numbers)" : "",
               (p->flags & Q3P_PROG_BRIGHTEN_IN_NUMBERS) ? ", brightened by a picture (in numbers under pt_q3_brighten_in_numbers)" : "",
               (p->flags & Q3P_PROG_COVER_IN_NUMBERS) ? ", layers by alpha where they cover (in numbers under pt_q3_cover_in_numbers)" : "",
               (p->flags & Q3P_PROG_SEE_THROUGH) ? ", see-through sort (the game's fog pass over it under pt_fog_q3_see_through)" : "",
               (p->flags & Q3P_PROG_GLOW_IN_NUMBERS) ? ", glow in numbers (under pt_q3_glow_in_numbers)" : "",
               (p->flags & Q3P_PROG_COVERED_GLOW) ? ", glow over a stage that covers all (in numbers under pt_q3_covered_glow_in_numbers)" : "",
               p->offset ? "in this frame's table" : "NOT IN THIS FRAME'S TABLE (drawn still)");

    for (int s = 0; s < p->num_stages; s++) {
        const q3pstage_t *ps = &p->stages[s];
        char what[MAX_IMAGE_PATH + 48];
        if (p->off & (1u << s)) {
            Com_Printf("      stage%d OFF (stage%d_map off) - not drawn\n", s, s);
            continue;
        }
        if (ps->flags & Q3P_STAGE_LIGHTMAP)
            Q_strlcpy(what, (ps->flags & Q3P_STAGE_NO_IMAGE) ? "$lightmap (added: not drawn)" : "$lightmap", sizeof(what));
        else if (ps->flags & Q3P_STAGE_WHITE)
            Q_strlcpy(what, "$whiteimage", sizeof(what));
        else if ((ps->flags & Q3P_STAGE_NO_IMAGE) || ps->num_images <= 0 || !ps->images[0])
            Q_strlcpy(what, "NO IMAGE - skipped", sizeof(what));
        else if (ps->num_images > 1)
            Q_snprintf(what, sizeof(what), "%s %dx%d (+%d frames)", ps->images[0]->name,
                       ps->images[0]->width, ps->images[0]->height, ps->num_images - 1);
        else
            Q_snprintf(what, sizeof(what), "%s %dx%d", ps->images[0]->name,
                       ps->images[0]->width, ps->images[0]->height);

        float colour[4];
        stage_colour(ps, last_upload_time, colour);

        Com_Printf("      stage%d %s\n", s, what);
        Com_Printf("        blend %s %s, colour %.2f %.2f %.2f a %.2f%s%s%s%s%s%s%s%s%s%s\n",
                   BLEND_NAME(ps->src_blend), BLEND_NAME(ps->dst_blend),
                   colour[0], colour[1], colour[2], colour[3],
                   ps->alpha_func ? ", alpha test" : "",
                   (ps->flags & Q3P_STAGE_LIT) ? ", lit" : "",
                   (ps->flags & Q3P_STAGE_CORNER_LIGHT) ? " (by the game's corner light where the face has it)" : "",
                   (ps->flags & Q3P_STAGE_ONE_MINUS_LIT) ? ", 1-lit" : "",
                   (ps->flags & Q3P_STAGE_ENV) ? ", reflection map" : "",
                   (ps->flags & Q3P_STAGE_HIGHLIGHT) ? " (highlight: not drawn)" : "",
                   (ps->flags & Q3P_STAGE_ENV_EFFECT) ? " (moving: drawn)" : "",
                   (ps->flags & Q3P_STAGE_CLAMP) ? ", clamped" : "",
                   (ps->flags & Q3P_STAGE_GLOW) ? ", the entry's glow" : "",
                   (ps->flags & Q3P_STAGE_VERTEX_ALPHA) ? ", x vertex alpha" :
                   (ps->flags & Q3P_STAGE_ONE_MINUS_VERTEX_ALPHA) ? ", x 1 - vertex alpha" : "");

        // its own surface (stage<N>_* settings), where it covers the material's
        if (ps->prop_flags) {
            char line[MAX_IMAGE_PATH * 3 + 160] = "";
            static const char *const map_names[3] = { "texture_roughness", "texture_metallic", "texture_normals" };
            static const uint32_t map_flags[3] = { Q3P_PROP_ROUGH_MAP, Q3P_PROP_METAL_MAP, Q3P_PROP_NORMAL_MAP };
            static const char *const value_names[4] = { "roughness_override", "metalness_factor", "specular_factor", "bump_scale" };
            static const uint32_t value_flags[4] = { Q3P_PROP_ROUGH, Q3P_PROP_METAL, Q3P_PROP_SPEC, Q3P_PROP_BUMP };
            for (int v = 0; v < 4; v++) {
                if (!(ps->prop_flags & value_flags[v]))
                    continue;
                char item[64];
                Q_snprintf(item, sizeof(item), "%s%s %g", line[0] ? ", " : "", value_names[v], ps->prop_values[v]);
                Q_strlcat(line, item, sizeof(line));
            }
            for (int m = 0; m < 3; m++) {
                if (!(ps->prop_flags & map_flags[m]) || !ps->prop_images[m])
                    continue;
                Q_strlcat(line, line[0] ? ", " : "", sizeof(line));
                Q_strlcat(line, map_names[m], sizeof(line));
                Q_strlcat(line, " ", sizeof(line));
                Q_strlcat(line, ps->prop_images[m]->name, sizeof(line));
            }
            Com_Printf("        own surface: %s\n", line);
        }
        if (ps->glow_factor > 0.f)
            Com_Printf("        own glow: emissive_factor %g (added, not scaled by the material's)\n", ps->glow_factor);
        else if ((ps->flags & Q3P_STAGE_GLOW) && (p->flags & Q3P_PROG_STAGE_EMIT))
            Com_Printf("        (the entry's glow stage, but other stages have their own emissive_factor: "
                       "this one glows only by one of its own)\n");
    }
    if (p->has_props)
        Com_Printf("      (a stage's own surface replaces the material's values above where it shows)\n");
#undef BLEND_NAME
}

const image_t *vkpt_q3_stage_image(const pbr_material_t *mat, int stage, int which, const char **file)
{
    static char why[MAX_QPATH + 64];
    static const char *const map_names[4] = { "image", "texture_roughness", "texture_metallic", "texture_normals" };

    *file = "";
    if (!mat || !mat->q3_program || mat->q3_program > MAX_Q3_PROGRAMS || !programs[mat->q3_program - 1].in_use) {
        Q_strlcpy(why, "no stage program: the material's own maps are drawn", sizeof(why));
        *file = why;
        return NULL;
    }

    const q3program_t *p = &programs[mat->q3_program - 1];
    if (stage < 0 || stage >= p->num_stages || which < 0 || which > 3) {
        Q_snprintf(why, sizeof(why), "no stage%d: the shader has %d", stage, p->num_stages);
        *file = why;
        return NULL;
    }

    const q3pstage_t *ps = &p->stages[stage];
    const image_t *image = NULL;
    if (which == 0) {
        if (ps->flags & Q3P_STAGE_LIGHTMAP)
            Q_strlcpy(why, "$lightmap: the light, no image", sizeof(why));
        else if (ps->flags & Q3P_STAGE_WHITE)
            Q_strlcpy(why, "$whiteimage", sizeof(why));
        else if (!(image = stage_frame(ps, last_upload_time)))
            Q_strlcpy(why, "NO IMAGE - skipped", sizeof(why));
    } else if (!(image = ps->prop_images[which - 1])) {
        Q_snprintf(why, sizeof(why), "no stage%d_%s", stage, map_names[which]);
    }
    if (p->off & (1u << stage)) {
        Q_snprintf(why, sizeof(why), "stage%d_map off - not drawn", stage);
        image = NULL;
    }

    *file = image ? image->name : why;
    return image;
}

int vkpt_q3_paint_stage_count(const pbr_material_t *mat)
{
    if (!mat || !mat->q3_program || mat->q3_program > MAX_Q3_PROGRAMS || !programs[mat->q3_program - 1].in_use)
        return 0;
    return programs[mat->q3_program - 1].script_stages;
}

bool vkpt_q3_stage_paint_info(const pbr_material_t *mat, int stage, const image_t **picture, bool *clamp,
                              float tc[6], const char **why)
{
    static char reason[128];
    const image_t *pic = NULL;
    bool clamped = false;
    float m1[6], m2[6], turb_amp, turb_now;

    affine_identity(m1);
    *why = reason;
    reason[0] = 0;

    if (stage < 0 || stage >= vkpt_q3_paint_stage_count(mat)) {
        Q_snprintf(reason, sizeof(reason), "no stage%d drawn by a stage program", stage);
        goto done;
    }

    const q3program_t *p = &programs[mat->q3_program - 1];
    const q3pstage_t *ps = &p->stages[stage];
    if (p->off & (1u << stage)) {
        Q_snprintf(reason, sizeof(reason), "stage%d_map off - it is not drawn", stage);
        goto done;
    }
    if (ps->flags & Q3P_STAGE_LIGHTMAP) {
        Q_strlcpy(reason, "it is the $lightmap: the light, not a surface", sizeof(reason));
        goto done;
    }
    if (ps->flags & Q3P_STAGE_ENV) {
        Q_strlcpy(reason, "a reflection map (tcGen environment): it slides with the view", sizeof(reason));
        goto done;
    }
    if (ps->flags & Q3P_STAGE_NO_IMAGE) {
        Q_strlcpy(reason, "its image did not load: it is not drawn", sizeof(reason));
        goto done;
    }

    pic = stage_frame(ps, last_upload_time);
    clamped = (ps->flags & Q3P_STAGE_CLAMP) != 0;
    eval_tcmods(ps, last_upload_time, m1, m2, &turb_amp, &turb_now);
    affine_then(m1, m2);    // a turb between them is left out: it wobbles the picture in place
    memcpy(tc, m1, sizeof(m1));
    if (picture)
        *picture = pic;
    if (clamp)
        *clamp = clamped;
    return true;

done:
    memcpy(tc, m1, sizeof(m1));
    if (picture)
        *picture = NULL;
    if (clamp)
        *clamp = false;
    return false;
}

/*
===============================================================================

GLOWS AS LIGHTS

A light poly cut from a program's surface shines with one colour. Before, that
was the glow IMAGE's average, fixed at map load: a trim whose pulse sweeps past
(q3dm0's purple band, the jump pad wall's scrolling stripes) lit the walls the
same all the time, and dimmed by the image's dark rows, so raising it to the
pulse's level left it glowing while the surface was dark.

Now copy_light (vertex_buffer.c) asks here every frame: the program's emission -
C00 in q3_stages.glsl's terms, the same blend with no light and nothing behind -
averaged over the light's triangle, at the shader clock. The images are read from
the copy each keeps in memory (image_t pix_data), shrunk to LIGHT_IMAGE_SIZE and
mip-mapped, linear; a sample taken at the mip level that matches its share of
the triangle stands for that share's average. A reflection-map stage counts as
its image's average (the light shines every way), and a turb is left out.

===============================================================================
*/

#define LIGHT_IMAGE_SIZE    128
#define LIGHT_IMAGE_LEVELS  8       // 128 .. 1
#define LIGHT_MAX_SAMPLES   4       // per side of the triangle's sample grid

typedef struct {
    // what it was made from, to see the slot now holds something else
    char        name[MAX_IMAGE_PATH];
    const byte  *pix_data;
    int         src_width, src_height;
    uint64_t    last_modified;
    int         num_levels;
    int         width[LIGHT_IMAGE_LEVELS], height[LIGHT_IMAGE_LEVELS];
    float       *levels[LIGHT_IMAGE_LEVELS];    // RGBA, linear
} q3lightimage_t;

static q3lightimage_t *light_images[MAX_RIMAGES];
static float srgb_to_linear[256];

/* Counts free_light_image calls. A light program set up before the latest one
   may hold a freed image (set_up_light_program checks it). */
static uint32_t light_image_frees;
// light images made, ever - the profiler's lights counts (issue #31)
static uint32_t light_images_made;

uint32_t vkpt_q3_light_images_made(void)
{
    return light_images_made;
}

static void free_light_image(q3lightimage_t *li)
{
    light_image_frees++;
    for (int l = 0; l < li->num_levels; l++)
        Z_Free(li->levels[l]);
    Z_Free(li);
}

void vkpt_q3_light_cache_clear(void)
{
    for (int i = 0; i < MAX_RIMAGES; i++) {
        if (light_images[i]) {
            free_light_image(light_images[i]);
            light_images[i] = NULL;
        }
    }
}

// `image` as the lights read it, or NULL while its pixels are not in memory
static const q3lightimage_t *light_image(const image_t *image)
{
    if (!image)
        return NULL;
    const int index = (int)(image - r_images);
    if (index < 0 || index >= MAX_RIMAGES)
        return NULL;

    q3lightimage_t *li = light_images[index];
    if (li && li->pix_data == image->pix_data && li->src_width == image->upload_width &&
        li->src_height == image->upload_height && li->last_modified == image->last_modified &&
        !strcmp(li->name, image->name))
        return li;

    if (li) {
        free_light_image(li);
        light_images[index] = NULL;
    }

    const int sw = image->upload_width, sh = image->upload_height;
    if (!image->pix_data || image->pixel_format != PF_R8G8B8A8_UNORM || sw <= 0 || sh <= 0)
        return NULL;

    if (srgb_to_linear[255] == 0.f) {
        for (int i = 0; i < 256; i++) {
            float x = i / 255.f;
            srgb_to_linear[i] = x < 0.04045f ? x / 12.92f : powf((x + 0.055f) / 1.055f, 2.4f);
        }
    }

    light_images_made++;
    li = Z_Mallocz(sizeof(*li));
    Q_strlcpy(li->name, image->name, sizeof(li->name));
    li->pix_data = image->pix_data;
    li->src_width = sw;
    li->src_height = sh;
    li->last_modified = image->last_modified;

    // level 0: the image boxed down to LIGHT_IMAGE_SIZE at most
    int w = sw, h = sh;
    while (w > LIGHT_IMAGE_SIZE || h > LIGHT_IMAGE_SIZE) {
        w = max(1, w / 2);
        h = max(1, h / 2);
    }
    float *dst = Z_Malloc(sizeof(float) * 4 * w * h);
    for (int y = 0; y < h; y++) {
        const int y0 = y * sh / h, y1 = max(y0 + 1, (y + 1) * sh / h);
        for (int x = 0; x < w; x++) {
            const int x0 = x * sw / w, x1 = max(x0 + 1, (x + 1) * sw / w);
            float sum[4] = { 0, 0, 0, 0 };
            for (int yy = y0; yy < y1; yy++) {
                const byte *px = image->pix_data + 4 * ((size_t)yy * sw + x0);
                for (int xx = x0; xx < x1; xx++, px += 4) {
                    if (image->is_srgb) {
                        sum[0] += srgb_to_linear[px[0]];
                        sum[1] += srgb_to_linear[px[1]];
                        sum[2] += srgb_to_linear[px[2]];
                    } else {
                        sum[0] += px[0] / 255.f;
                        sum[1] += px[1] / 255.f;
                        sum[2] += px[2] / 255.f;
                    }
                    sum[3] += px[3] / 255.f;
                }
            }
            const float n = 1.f / (float)((y1 - y0) * (x1 - x0));
            float *o = dst + 4 * (y * w + x);
            for (int c = 0; c < 4; c++)
                o[c] = sum[c] * n;
        }
    }
    li->levels[0] = dst;
    li->width[0] = w;
    li->height[0] = h;
    li->num_levels = 1;

    // the rest, two by two down to one texel
    while (li->num_levels < LIGHT_IMAGE_LEVELS && (w > 1 || h > 1)) {
        const float *src = li->levels[li->num_levels - 1];
        const int pw = w, ph = h;
        w = max(1, w / 2);
        h = max(1, h / 2);
        dst = Z_Malloc(sizeof(float) * 4 * w * h);
        for (int y = 0; y < h; y++) {
            const int ya = min(2 * y, ph - 1), yb = min(2 * y + 1, ph - 1);
            for (int x = 0; x < w; x++) {
                const int xa = min(2 * x, pw - 1), xb = min(2 * x + 1, pw - 1);
                for (int c = 0; c < 4; c++)
                    dst[4 * (y * w + x) + c] = 0.25f * (src[4 * (ya * pw + xa) + c] + src[4 * (ya * pw + xb) + c] +
                                                        src[4 * (yb * pw + xa) + c] + src[4 * (yb * pw + xb) + c]);
            }
        }
        li->levels[li->num_levels] = dst;
        li->width[li->num_levels] = w;
        li->height[li->num_levels] = h;
        li->num_levels++;
    }

    light_images[index] = li;
    return li;
}

static int wrap_texel(int i, int n)
{
    i %= n;
    return i < 0 ? i + n : i;
}

// bilinear, wrapped (or clamped to the edge, for clampMap)
static void sample_light_image(const q3lightimage_t *li, int level, float s, float t, bool clamp, float out[4])
{
    const int w = li->width[level], h = li->height[level];
    const float *texels = li->levels[level];

    if (!isfinite(s)) s = 0;
    if (!isfinite(t)) t = 0;
    if (!clamp) {
        // keeps the int conversion small; the image repeats every 1
        s -= floorf(s);
        t -= floorf(t);
    }

    const float x = s * w - 0.5f, y = t * h - 0.5f;
    const float fx0 = floorf(x), fy0 = floorf(y);
    const float fx = x - fx0, fy = y - fy0;
    int x0 = (int)fx0, y0 = (int)fy0, x1 = x0 + 1, y1 = y0 + 1;
    if (clamp) {
        x0 = max(0, min(w - 1, x0)); x1 = max(0, min(w - 1, x1));
        y0 = max(0, min(h - 1, y0)); y1 = max(0, min(h - 1, y1));
    } else {
        x0 = wrap_texel(x0, w); x1 = wrap_texel(x1, w);
        y0 = wrap_texel(y0, h); y1 = wrap_texel(y1, h);
    }

    const float *a = texels + 4 * (y0 * w + x0), *b = texels + 4 * (y0 * w + x1);
    const float *c = texels + 4 * (y1 * w + x0), *d = texels + 4 * (y1 * w + x1);
    for (int k = 0; k < 4; k++) {
        const float top = a[k] + (b[k] - a[k]) * fx;
        const float bottom = c[k] + (d[k] - c[k]) * fx;
        out[k] = top + (bottom - top) * fy;
    }
}

// q3_blend.glsl's q3_blend_factor
static void blend_factor(int f, const float src[4], const float dst[4], float out[4])
{
    switch (f) {
    case Q3BF_ZERO:
        out[0] = out[1] = out[2] = out[3] = 0;
        return;
    case Q3BF_DST_COLOR:
        for (int k = 0; k < 4; k++) out[k] = dst[k];
        return;
    case Q3BF_ONE_MINUS_DST_COLOR:
        for (int k = 0; k < 4; k++) out[k] = 1 - dst[k];
        return;
    case Q3BF_SRC_ALPHA:
        out[0] = out[1] = out[2] = out[3] = src[3];
        return;
    case Q3BF_ONE_MINUS_SRC_ALPHA:
        out[0] = out[1] = out[2] = out[3] = 1 - src[3];
        return;
    case Q3BF_DST_ALPHA:
        out[0] = out[1] = out[2] = out[3] = dst[3];
        return;
    case Q3BF_ONE_MINUS_DST_ALPHA:
        out[0] = out[1] = out[2] = out[3] = 1 - dst[3];
        return;
    case Q3BF_SRC_COLOR:
        for (int k = 0; k < 4; k++) out[k] = src[k];
        return;
    case Q3BF_ONE_MINUS_SRC_COLOR:
        for (int k = 0; k < 4; k++) out[k] = 1 - src[k];
        return;
    case Q3BF_SRC_ALPHA_SATURATE: {
        const float s = min(src[3], 1 - dst[3]);
        out[0] = out[1] = out[2] = s;
        out[3] = 1;
        return;
    }
    default:
        out[0] = out[1] = out[2] = out[3] = 1;
        return;
    }
}

// A program's stages at one moment, for every light that uses it this frame.
typedef struct {
    const q3lightimage_t *image;        // NULL: no image to read (lightmap, white, none)
    float       m[6];                   // both tcMod matrices in one, the turb left out
    float       det;                    // |determinant| of its linear part
    float       colour[4];
    float       average[4];             // a reflection map: the image's average
    uint32_t    flags;
    int         src_blend, dst_blend, alpha_func;
    float       glow_factor;            // stage<N>_emissive_factor
} q3lightstage_t;

typedef struct {
    uint32_t    key;                    // vkpt_q3_program_key it was set up under
    float       time;
    bool        ready;                  // every image it draws is in memory
    uint32_t    frees;                  // light_image_frees when it was set up
    q3lightstage_t stages[Q3P_MAX_STAGES];
} q3lightprog_t;

static q3lightprog_t light_programs[MAX_Q3_PROGRAMS];

static bool shine_on(void)
{
    if (!cvar_pt_q3_env_shine)
        cvar_pt_q3_env_shine = Cvar_Get("pt_q3_env_shine", "1", 0);
    return cvar_pt_q3_env_shine->integer != 0;
}

static const q3program_t *program_of(const pbr_material_t *mat)
{
    if (!mat || !mat->q3_program || mat->q3_program > MAX_Q3_PROGRAMS)
        return NULL;
    const q3program_t *p = &programs[mat->q3_program - 1];
    return p->in_use ? p : NULL;
}

uint32_t vkpt_q3_program_key(const pbr_material_t *mat)
{
    const q3program_t *p = program_of(mat);
    // pt_q3_env_shine changes what a reflection map stands for
    return p ? p->build * 2 + (shine_on() ? 1 : 0) : 0;
}

bool vkpt_q3_program_glow_moves(const pbr_material_t *mat)
{
    const q3program_t *p = program_of(mat);
    return p && p->glow_moves;
}

static const q3lightprog_t *set_up_light_program(const q3program_t *p, uint32_t key, float time)
{
    q3lightprog_t *lp = &light_programs[p - programs];
    /* The stages point into light_images, so a free since the set-up makes it
       stale even at the same key and time. That happened on map changes: the
       programs outlive the map, a still one is set up once at the map's first
       frame (q3_glow_color keeps its colour), the next map's first frame comes
       at the same clock - and its glow read the freed image (w = h = 0 once the
       memory was reused: a divide by zero in wrap_texel). */
    if (lp->key == key && lp->time == time && lp->ready && lp->frees == light_image_frees)
        return lp;

    const bool shine = shine_on() && program_shines(p);

    lp->key = key;
    lp->time = time;
    lp->ready = true;

    for (int s = 0; s < p->num_stages; s++) {
        const q3pstage_t *ps = &p->stages[s];
        q3lightstage_t *ls = &lp->stages[s];

        ls->flags = ps->flags;
        ls->src_blend = ps->src_blend;
        ls->dst_blend = ps->dst_blend;
        ls->alpha_func = ps->alpha_func;
        ls->glow_factor = ps->glow_factor;
        ls->image = NULL;
        stage_colour(ps, time, ls->colour);

        if (ps->flags & (Q3P_STAGE_HIGHLIGHT | Q3P_STAGE_NO_IMAGE | Q3P_STAGE_LIGHTMAP | Q3P_STAGE_WHITE))
            continue;

        const image_t *frame = stage_frame(ps, time);
        if (!frame) {
            ls->flags |= Q3P_STAGE_NO_IMAGE;    // as write_stage
            continue;
        }
        ls->image = light_image(frame);
        if (!ls->image) {
            lp->ready = false;
            continue;
        }

        float m2[6], turb_amp, turb_now;
        eval_tcmods(ps, time, ls->m, m2, &turb_amp, &turb_now);
        affine_then(ls->m, m2);
        ls->det = fabsf(ls->m[0] * ls->m[3] - ls->m[1] * ls->m[2]);

        if (ps->flags & Q3P_STAGE_ENV) {
            const q3lightimage_t *li = ls->image;
            memcpy(ls->average, li->levels[li->num_levels - 1], sizeof(ls->average));
            // as q3_stages.glsl: a metal's shine is its hue at a bright steel's,
            // unless it is added on top of the surface
            if (shine && !(ps->flags & Q3P_STAGE_ENV_EFFECT) && p->shine_metal && ps->dst_blend != Q3BF_ONE) {
                const float lum = 0.2126f * ls->average[0] + 0.7152f * ls->average[1] + 0.0722f * ls->average[2];
                for (int k = 0; k < 3; k++)
                    ls->average[k] = lum > 1e-4f ? min(ls->average[k] * (float)Q3_SHINE_METAL_F0 / lum, 1.f)
                                                 : (float)Q3_SHINE_METAL_F0;
            }
        }
    }

    // after the loop: a free light_image did above replaced another slot's
    // image, never one of these stages'
    lp->frees = light_image_frees;
    return lp;
}

static int light_glow_eval(const q3program_t *p, const q3lightprog_t *lp, const float uv[6], int samples,
                           vec3_t out, vec3_t out_stages);

int vkpt_q3_light_glow(const pbr_material_t *mat, const float uv[6], int samples, float time, vec3_t out,
                       vec3_t out_stages)
{
    VectorClear(out);
    VectorClear(out_stages);

    const q3program_t *p = program_of(mat);
    if (!p)
        return 0;

    time = fmodf(time, 86400.f);    // as vkpt_q3_upload
    const q3lightprog_t *lp = set_up_light_program(p, vkpt_q3_program_key(mat), time);
    if (!lp->ready)
        return 0;

    return light_glow_eval(p, lp, uv, samples, out, out_stages);
}

/* THE GLOWS ON THE RENDERER'S WORKERS (issue #31, 2026-11-24: Quake III maps far
   slower than Quake II ones at the lowest settings, CPU-bound - q3dm0 90 fps
   where q3dm1 gave 175). copy_light worked every moving program's glow out here
   on the main thread, every frame, for every light poly: up to 16 samples a
   triangle, each through every stage. q3dm0's world has some 3,300 triangles of
   moving glow (proto_zzztblu3's 1,376 alone, the jump pad walls, the trims)
   where q3dm1 has about 150. The work is the same now, split: the main thread
   sets each program up for the frame's clock (set_up_light_program writes the
   program's slot and may make light images), then any thread evaluates - it
   only reads what that set-up left. */
bool vkpt_q3_light_glow_prepare(const pbr_material_t *mat, float time)
{
    const q3program_t *p = program_of(mat);
    if (!p)
        return false;
    time = fmodf(time, 86400.f);    // as vkpt_q3_upload
    return set_up_light_program(p, vkpt_q3_program_key(mat), time)->ready;
}

int vkpt_q3_light_glow_prepared(const pbr_material_t *mat, const float uv[6], int samples, float time, vec3_t out,
                                vec3_t out_stages)
{
    VectorClear(out);
    VectorClear(out_stages);

    const q3program_t *p = program_of(mat);
    if (!p)
        return 0;

    time = fmodf(time, 86400.f);
    const q3lightprog_t *lp = &light_programs[p - programs];
    // set up by vkpt_q3_light_glow_prepare at this clock, and still whole -
    // the same test set_up_light_program makes before it would write anything
    if (!(lp->key == vkpt_q3_program_key(mat) && lp->time == time && lp->ready && lp->frees == light_image_frees))
        return 0;

    return light_glow_eval(p, lp, uv, samples, out, out_stages);
}

// the evaluation itself: reads the program and its set-up, writes only `out`s
static int light_glow_eval(const q3program_t *p, const q3lightprog_t *lp, const float uv[6], int samples,
                           vec3_t out, vec3_t out_stages)
{
    const bool self_lit = (p->flags & Q3P_PROG_SELF_LIT) != 0;
    const bool stage_emit = (p->flags & Q3P_PROG_STAGE_EMIT) != 0;
    // as q3_stages.glsl: stage<N>_emissive_factor settings take the entry's
    // glow stage over (it glows by a factor of its own, or not)
    const bool glow = (p->flags & Q3P_PROG_GLOW) != 0 && !stage_emit;
    const int n = max(1, min(LIGHT_MAX_SAMPLES, samples));
    const float e1[2] = { uv[2] - uv[0], uv[3] - uv[1] };
    const float e2[2] = { uv[4] - uv[0], uv[5] - uv[1] };
    // each sample's share of the triangle, in texture repeats squared
    const float share = 0.5f * fabsf(e1[0] * e2[1] - e1[1] * e2[0]) / (float)(n * n);

    // the mip level a sample's share covers, per stage
    int level[Q3P_MAX_STAGES];
    for (int s = 0; s < p->num_stages; s++) {
        const q3lightimage_t *li = lp->stages[s].image;
        level[s] = 0;
        if (!li)
            continue;
        const float texels = lp->stages[s].det * share * (float)(li->width[0] * li->height[0]);
        if (texels > 1.f)
            level[s] = min(li->num_levels - 1, (int)(0.5f * log2f(texels) + 0.5f));
    }

    vec3_t sum = { 0, 0, 0 }, sum_stages = { 0, 0, 0 };

    /* The centres of the n x n triangles the light's triangle splits into, all
       the same size: n(n+1)/2 pointing like it, n(n-1)/2 the other way. */
    for (int i = 0; i < n; i++) {
        for (int j = 0; j < n - i; j++) {
            for (int flip = 0; flip < 2; flip++) {
                if (flip && i + j >= n - 1)
                    break;
                const float a = (i + (flip ? 2.f : 1.f) / 3.f) / (float)n;
                const float b = (j + (flip ? 2.f : 1.f) / 3.f) / (float)n;
                const float u = uv[0] + a * e1[0] + b * e2[0];
                const float v = uv[1] + a * e1[1] + b * e2[1];

                float c00[4] = { 0, 0, 0, 1 };
                // Q3P_PROG_GLOW, as q3_stages.glsl: fully lit, and fully lit
                // with the Q3P_STAGE_GLOW stages black
                float c10[4] = { 0, 0, 0, 1 }, cg[4] = { 0, 0, 0, 1 };
                // Q3P_PROG_STAGE_EMIT: fully lit with each stage<N>_emissive_factor
                // stage's colour x (1 - its factor) - C10 - CS is what of them
                // shows, fully lit, x the factor
                float cs[4] = { 0, 0, 0, 1 };

                for (int s = 0; s < p->num_stages; s++) {
                    const q3lightstage_t *ls = &lp->stages[s];
                    const uint32_t flags = ls->flags;

                    if (flags & (Q3P_STAGE_HIGHLIGHT | Q3P_STAGE_NO_IMAGE))
                        continue;

                    float tex[4] = { 1, 1, 1, 1 };
                    if (ls->image) {
                        if (flags & Q3P_STAGE_ENV) {
                            memcpy(tex, ls->average, sizeof(tex));
                        } else {
                            float st = ls->m[0] * u + ls->m[1] * v + ls->m[4];
                            float tt = ls->m[2] * u + ls->m[3] * v + ls->m[5];
                            const bool clamp = (flags & Q3P_STAGE_CLAMP) != 0;
                            if (clamp) {
                                st = clamp01(st);
                                tt = clamp01(tt);
                            }
                            sample_light_image(ls->image, level[s], st, tt, clamp, tex);
                        }
                    }

                    float s0[4] = { tex[0] * ls->colour[0], tex[1] * ls->colour[1], tex[2] * ls->colour[2],
                                    tex[3] * ls->colour[3] };

                    if (ls->alpha_func == Q3ALPHA_GT0 && !(s0[3] > 0))
                        continue;
                    if (ls->alpha_func == Q3ALPHA_LT128 && !(s0[3] < 0.5f))
                        continue;
                    if (ls->alpha_func == Q3ALPHA_GE128 && !(s0[3] >= 0.5f))
                        continue;

                    if (glow || stage_emit) {
                        float s1[4], fs[4], fd[4];
                        memcpy(s1, s0, sizeof(s1));
                        if (flags & Q3P_STAGE_ONE_MINUS_LIT)
                            s1[0] = s1[1] = s1[2] = 0;

                        blend_factor(ls->src_blend, s1, c10, fs);
                        blend_factor(ls->dst_blend, s1, c10, fd);
                        for (int k = 0; k < 4; k++)
                            c10[k] = s1[k] * fs[k] + c10[k] * fd[k];

                        if (glow) {
                            float sg[4];
                            memcpy(sg, s1, sizeof(sg));
                            if (flags & Q3P_STAGE_GLOW)
                                sg[0] = sg[1] = sg[2] = 0;
                            blend_factor(ls->src_blend, sg, cg, fs);
                            blend_factor(ls->dst_blend, sg, cg, fd);
                            for (int k = 0; k < 4; k++)
                                cg[k] = sg[k] * fs[k] + cg[k] * fd[k];
                        }
                        if (stage_emit) {
                            float se[4];
                            memcpy(se, s1, sizeof(se));
                            for (int k = 0; k < 3; k++)
                                se[k] *= 1.f - ls->glow_factor;
                            blend_factor(ls->src_blend, se, cs, fs);
                            blend_factor(ls->dst_blend, se, cs, fd);
                            for (int k = 0; k < 4; k++)
                                cs[k] = se[k] * fs[k] + cs[k] * fd[k];
                        }
                    }

                    // with no light: what the light multiplies is not there -
                    // or, for Q3P_PROG_SELF_LIT, with all of it (C10): what
                    // only shows without light is not
                    if (self_lit) {
                        if (flags & Q3P_STAGE_ONE_MINUS_LIT)
                            s0[0] = s0[1] = s0[2] = 0;
                    } else if (flags & (Q3P_STAGE_LIGHTMAP | Q3P_STAGE_LIT)) {
                        s0[0] = s0[1] = s0[2] = 0;
                    }

                    float fs[4], fd[4];
                    blend_factor(ls->src_blend, s0, c00, fs);
                    blend_factor(ls->dst_blend, s0, c00, fd);
                    for (int k = 0; k < 4; k++)
                        c00[k] = s0[k] * fs[k] + c00[k] * fd[k];
                }

                // the .mat's glow stage: what shows of it, fully lit
                if (glow)
                    for (int k = 0; k < 3; k++)
                        c00[k] = max(max(c00[k], 0.f), c10[k] - cg[k]);

                // correct_emissive (path_tracer_rgen.h), as the surface shows it
                for (int k = 0; k < 3; k++)
                    sum[k] += max(0.f, c00[k] + (float)EMISSIVE_TRANSFORM_BIAS);
                if (stage_emit)
                    for (int k = 0; k < 3; k++)
                        sum_stages[k] += max(0.f, c10[k] - cs[k] + (float)EMISSIVE_TRANSFORM_BIAS);
            }
        }
    }

    VectorScale(sum, 1.f / (float)(n * n), out);
    VectorScale(sum_stages, 1.f / (float)(n * n), out_stages);
    return p->varies ? 1 : 2;
}

/*
===============================================================================

QUAKE III SKY

A Quake III sky shader's cloud layers, drawn per ray over the far box by
shader/q3_sky.glsl, and its q3map_sun. main.c's R_SetSky_RTX hands the shader
over once per map; the layers are evaluated like any program's stages - frame,
tcMods, rgbGen and alphaGen at the shader clock - into the UBO every frame.

The images are loaded UNORM (no IF_SRGB): the far box is a plain UNORM cube map
read as its gamma-encoded values, and the layers blend over it in that same
space, as Quake III blended them into its framebuffer.

===============================================================================
*/

static struct {
    int         num_layers;
    q3pstage_t  layers[Q3_SKY_MAX_LAYERS];
    q3pstage_t  sun;                // sunshader's picture (q3_sky.glsl q3_sky_sun_picture)
    bool        has_sun_picture;
    vec3_t      sun_dir;            // towards the sun, as Enemy Territory has it
    float       cloud_height;
    bool        has_sun;
    bool        sun_said;           // that sun is the sky shader's own (not pt_q3_sun_stand_in's)
    vec3_t      sun_light;          // q3map_sun's normalised colour x its intensity
    float       sun_degrees;
    float       sun_elevation;
    bool        has_hue;
    vec3_t      sky_hue;            // the sky's average colour, brightest channel 1 (vkpt_q3_sky_tint)
    float       sky_light;          // q3map_skylight's amount (THE SKY'S OWN LIGHT, below)
    float       sun_others;         // the suns that are not the brightest, on level ground (q3shader.h sun_ground)
    float       env_lum;            // the cube map's average brightness, linear, 0 = not known
    float       env_raw;            // the same as the renderer reads it undecoded: the sRGB numbers
    float       env_decoded;        // and with each pixel decoded (pt_env_srgb 1), 0 = not known
    float       env_decoded_peak;   // the same of its brightest channel alone, 0 = not known
    float       env_decoded_rgb[3]; // and of each channel
    // the cloud shadows' none and thickest: the warmth of the sky's colour as
    // drawn, its 10th and 95th percentiles (sky_cloud_warmth)
    float       warm_lo;
    float       warm_hi;
} q3_sky;

static cvar_t *cvar_pt_q3_cloud_shadow;
static cvar_t *cvar_pt_q3_cloud_shadow_strength;
static cvar_t *cvar_pt_q3_cloud_shadow_sky;
static cvar_t *cvar_pt_q3_cloud_shadow_height;
static cvar_t *cvar_pt_q3_cloud_shadow_soft;

static cvar_t *cvar_pt_q3_sky_clouds;
static cvar_t *cvar_pt_q3_sun_picture;
static cvar_t *cvar_pt_q3_sun;
static cvar_t *cvar_pt_q3_sun_scale;
static cvar_t *cvar_pt_env_srgb;        // the sky cube decoded from sRGB (global_ubo.h)
static cvar_t *cvar_pt_q3_minlight;     // an ET map's least light, x this (THE MAP'S LEAST LIGHT)
static cvar_t *cvar_pt_q3_minlight_bytes; // ... in the bytes its compiler stored (q3_minlight_level)
static cvar_t *cvar_pt_q3_light_curve;  // the game's light as light (THE GAME'S LIGHT AS LIGHT)
static cvar_t *cvar_pt_q3_maxlight;     // the game's full light as a ceiling (vkpt_q3_maxlight)
static cvar_t *cvar_pt_q3_outdoor;      // the light grid's measure of the open ground's light (dynamiclights.c)
static cvar_t *cvar_pt_q3_outdoor_match; // 1: the sun and sky scaled to it (q3_outdoor_gain); 2: each to its own measure
static cvar_t *cvar_pt_q3_outdoor_sun;  // ... in the sun
static cvar_t *cvar_pt_q3_outdoor_sky;  // ... and out of it: the sky's light alone
static cvar_t *cvar_pt_q3_skylight;

/* THE GAME'S LIGHT AS LIGHT (2026-12-09, pt_q3_light_curve; Nick: "foliage
   shadows are too heavy", then "Yes, retune").

   Enemy Territory multiplies a texture by its baked light as the PICTURE'S
   NUMBERS, four times over and clipped: light 64 or more shows the texture as
   it is, light 32 at half its numbers - which is not half its light but
   0.5 ^ 1.7 = 0.31 of it (1.7 is the screen's 2.2 over the game's gamma of 1.3,
   the same power the sky picture and the fog colour are decoded by). So a
   share f of full light (64) is f ^ curve as light, and no more than full.

   That clip is why the game's shadows are light. fueldump's sky alone gives
   0.9 of full and its sun, 200, three times full: together they are clipped
   to 1, so the sun adds a tenth on top of the shade. Taken as light, the sun
   was nine times what the game shows and its shadows black beside it. Here:
   the sky gives min(1, 0.68 x q3map_skylight / 64) ^ curve of full light on
   open level ground (vkpt_q3_sky_levels), and the sun what brings open level
   ground up to min(1, sky + sun x sin(elevation) / 64) ^ curve
   (vkpt_q3_sun) - never less than Q3_SUN_LEAST of full, so an overcast map
   keeps a direction to its light. The sun's colour is as the compiler has it,
   brightest channel 1. 0 = light as light, as it was (Quake III maps). */
#define Q3_FULL_LIGHT_UNITS 64.f
#define Q3_SUN_LEAST        0.08f

static float q3_light_curve(void)
{
    return cvar_pt_q3_light_curve ? max(0.f, cvar_pt_q3_light_curve->value) : 0.f;
}

/* ... AND WHERE: ON THE COMPOSED LIGHT (pt_q3_light_compose 1; global_ubo.h
   pt_light_curve). Taking each source through the curve by itself - the sun
   topped up to full, a lamp at some strength - cannot be right for lamps: a
   lamp's light falls off as the square of the distance, the game's picture of
   it as that to the power 2.2, and light from two sources adds in a lightmap
   before the curve, not after. Outdoor lamps lit far too much (etl_beach,
   goldrush) at a strength that left rooms dark. So instead every source keeps
   the compiler's own units - the sun its q3map_sun, the sky its light on level
   ground, a lamp what a light entity of its value gives - they add as they
   added in the lightmap, and the sum is clipped at full and raised to the
   power where the picture is composed (asvgf_atrous.comp, compositing.comp):
   the game's arithmetic, done where the game does it. */
static cvar_t *cvar_pt_q3_light_compose;

static bool q3_light_compose(void)
{
    return q3_light_curve() > 0.f && cvar_pt_q3_light_compose && cvar_pt_q3_light_compose->integer > 0;
}

static void q3_sky_cvars(void);

/* THE BAKE AS FILL LIGHT (2026-12-09, pt_q3_grid_fill; Nick: "Yes, retune").

   An Enemy Territory room is lit mostly by lights that are not there any more:
   the compiler takes the map's "light" entities out, and what is left to find -
   coronas, and the peaks of the light grid (dynamiclights.c) - is the fixtures,
   not the fill lights a mapper puts round them, nor the light that bounced.
   No lamp strength lit etl_supply's or etl_adlernest's rooms as the game shows
   them without burning the yards outside.

   The bake still says what light every place had: the light grid, a point
   every 64 units or so with its ambient light, its directed light and the way
   that comes from. The client makes pictures of the three (dynamiclights.c
   CL_ETGridFill; none of the sun's or the sky's directed light, which are
   traced) and a surface is lit from them as the game lights a player there -
   ambient + directed x how far the surface faces it - which is the least
   light it shows, in the compiler's units and under the game's curve
   (asvgf_atrous.comp): traced light shows where there is more of it, and the
   bake fills in where there is less. */
static struct {
    int     image, images[3];
    float   origin[3], spacing[3];
    int     bounds[3], layers_x;
} q3_fill;
static cvar_t *cvar_pt_q3_grid_fill;

void R_SetLightGridFill(const qhandle_t *images, const float *origin, const float *spacing, const int *bounds, int layers_x)
{
    memset(&q3_fill, 0, sizeof(q3_fill));
    if (!images || images[0] <= 0 || images[1] <= 0 || images[2] <= 0 || !origin || !spacing || !bounds || layers_x <= 0)
        return;
    q3_fill.image = images[0];
    for (int i = 0; i < 3; i++)
        q3_fill.images[i] = images[i];
    VectorCopy(origin, q3_fill.origin);
    VectorCopy(spacing, q3_fill.spacing);
    VectorCopy(bounds, q3_fill.bounds);
    q3_fill.layers_x = layers_x;
}

static void q3_grid_fill_upload(QVKUniformBuffer_t *ubo)
{
    if (!cvar_pt_q3_grid_fill)
        cvar_pt_q3_grid_fill = Cvar_Get("pt_q3_grid_fill", "0", 0);

    Vector4Clear(ubo->q3_fill_origin);
    Vector4Clear(ubo->q3_fill_cell);
    Vector4Clear(ubo->q3_fill_bounds);
    Vector4Clear(ubo->q3_fill_images);
    Vector4Clear(ubo->q3_fill_more);

    const float strength = cvar_pt_q3_grid_fill->value;
    // (the image is freed with the map it was made for)
    if (strength <= 0.f || q3_fill.image <= 0 || q3_fill.image >= MAX_RIMAGES
        || !r_images[q3_fill.image].registration_sequence || strncmp(r_images[q3_fill.image].name, "**etfill", 8))
        return;

    for (int i = 0; i < 3; i++) {
        ubo->q3_fill_origin[i] = q3_fill.origin[i];
        ubo->q3_fill_cell[i] = 1.f / max(q3_fill.spacing[i], 1.f);
        ubo->q3_fill_bounds[i] = (float)q3_fill.bounds[i];
    }
    ubo->q3_fill_origin[3] = strength;
    // the share of it a surface facing it squarely gets (pt_q3_grid_fill_hard)
    ubo->q3_fill_cell[3] = max(0.f, min(Cvar_Get("pt_q3_grid_fill_hard", "0", 0)->value, 8.f));
    for (int i = 0; i < 3; i++)
        ubo->q3_fill_images[i] = (float)q3_fill.images[i];
    // how far the fill reaches round a surface turned from it (pt_q3_grid_fill_wrap)
    ubo->q3_fill_images[3] = max(0.f, min(Cvar_Get("pt_q3_grid_fill_wrap", "0", 0)->value, 64.f));
    ubo->q3_fill_bounds[3] = (float)q3_fill.layers_x;
    // how far into the room it is read, in grid cells (pt_q3_grid_fill_reach)
    ubo->q3_fill_more[0] = max(0.f, min(Cvar_Get("pt_q3_grid_fill_reach", "0", 0)->value, 2.f));
}

/* THE LIGHTMAPS AS FILL LIGHT (2026-12-09, later; pt_q3_bake_fill; client
   dynamiclights.c CL_ETBakeFill, shader asvgf_atrous.comp). Where the map's
   lightmaps say what a surface had - by place, and by the way the surface
   faces - that, times pt_q3_bake_fill, is the least light it shows: the
   larger of it and the light grid's fill, or with pt_q3_bake_fill_only 1 in
   its place (the grid's guess is then not used where the lightmap is known).
   Needs the grid fill on (pt_q3_grid_fill): it is part of the same step. */
static struct {
    int     images[6];
    float   origin[3], spacing[3];
    int     bounds[3], layers_x;
} q3_bake;

void R_SetLightBakeFill(const qhandle_t *images, const float *origin, const float *spacing, const int *bounds, int layers_x)
{
    memset(&q3_bake, 0, sizeof(q3_bake));
    if (!images || !origin || !spacing || !bounds || layers_x <= 0)
        return;
    for (int i = 0; i < 6; i++) {
        if (images[i] <= 0)
            return;
        q3_bake.images[i] = images[i];
    }
    VectorCopy(origin, q3_bake.origin);
    VectorCopy(spacing, q3_bake.spacing);
    VectorCopy(bounds, q3_bake.bounds);
    q3_bake.layers_x = layers_x;
}

/* the strongest at the eye of the dlights of one kind - GL1's (dlight_t.gl1) or
   the traced ones that are not the map's own (dlight_t.fixture) - into pick[],
   brightest first; their number */
static int q3_flash_pick(const refdef_t *fd, bool gl1, int *pick, int most)
{
    float score[8];
    int   npick = 0;

    most = min(most, 8);
    for (int i = 0; i < fd->num_dlights && most > 0; i++) {
        const dlight_t *dl = fd->dlights + i;
        vec3_t d;

        if (gl1 ? !(dl->gl1 > 0.f) : (dl->gl1 > 0.f || dl->fixture || dl->intensity <= 0.f))
            continue;
        // (a GL1 one by the game's place and radius: dlight_t.gl1_origin, light17)
        VectorSubtract(gl1 ? dl->gl1_origin : dl->origin, fd->vieworg, d);
        const float s = (gl1 ? dl->gl1 * dl->gl1_radius * dl->gl1_radius : dl->intensity)
            * max(dl->color[0], max(dl->color[1], dl->color[2])) / (DotProduct(d, d) + 64.f * 64.f);
        int at = npick;
        while (at > 0 && score[at - 1] < s)
            at--;
        if (at >= most)
            continue;
        for (int k = min(npick, most - 1); k > at; k--) {
            pick[k] = pick[k - 1];
            score[k] = score[k - 1];
        }
        pick[at] = i;
        score[at] = s;
        if (npick < most)
            npick++;
    }
    return npick;
}

/* WHETHER THE GL1 DLIGHTS CAN BE MULTIPLIED IN (2026-12-22, light17): only on a
   map with the game's full light (pt_maxlight: the shader's multiply works in
   the screen's numbers, q3_compose.glsl THE GAME'S LIGHTNING). Without it a GL1
   dlight is traced as it was added (main.c add_dlights): the flashes vanished
   with the lightmap rules off (pt_q3_maxlight 0). Last frame's: add_dlights
   runs before this frame's UBO is made. */
static bool q3_gl1_multiply_on;

bool vkpt_q3_gl1_multiply(void)
{
    return q3_gl1_multiply_on;
}

static void q3_flash_upload(QVKUniformBuffer_t *ubo)
{
    q3_gl1_multiply_on = ubo->pt_maxlight > 0.f;
    /* THE LIGHTS THE CEILINGS MUST LET THROUGH (2026-12-09): the
       lightmap is all the light the MAP had, and a gun's flash, a rocket or
       an explosion is light it never had - held to the lightmap they would
       light nothing. The eight strongest at the eye of the lights that are
       not the map's own (dlight_t.fixture: the lamps guessed from the grid
       and the light editor's are fixtures), as the path tracer has them
       (main.c add_dlights: colour x intensity / 25, a ball of its radius);
       the shader adds what each could give a surface, unshadowed, to the
       most that surface may show. A model's ceiling (pt_q3_model_light_most)
       and a cut-out's own (pt_q3_own_light_most, q3_compose.glsl) need them
       too, with the lightmaps' one on or off. */
    memset(ubo->q3_flash, 0, sizeof(ubo->q3_flash));
    /* ... AND ENEMY TERRITORY'S DLIGHTS AS GL1 LAYS THEM, FIRST (2026-12-22;
       dlight_t.gl1, client etl.c FLASH LIGHT, GL1; review_day/fixes/light15):
       not traced, so no leave - the shader multiplies the surfaces round each
       in the screen's numbers after the rules (q3_compose.glsl THE GAME'S
       LIGHTNING). [k * 2] its place and the game's radius, below 0 where it is
       worked at every pixel (dlight_t.gl1_smooth) and not at a triangle's
       corners; [k * 2 + 1] its colour and minus the game's intensity: .w < 0
       marks it, and the leave (q3_flash_leave) passes it by. */
    int ngl1 = 0;
    if (vkpt_refdef.fd) {
        const refdef_t *fd = vkpt_refdef.fd;
        int pick[8];

        ngl1 = q3_flash_pick(fd, true, pick, 8);
        for (int k = 0; k < ngl1; k++) {
            const dlight_t *dl = fd->dlights + pick[k];

            VectorCopy(dl->gl1_origin, ubo->q3_flash[k * 2]);
            ubo->q3_flash[k * 2][3] = max(dl->gl1_radius, 1.f) * (dl->gl1_smooth ? -1.f : 1.f);
            VectorCopy(dl->color, ubo->q3_flash[k * 2 + 1]);
            for (int c = 0; c < 3; c++)
                ubo->q3_flash[k * 2 + 1][c] = max(ubo->q3_flash[k * 2 + 1][c], 1e-6f);
            ubo->q3_flash[k * 2 + 1][3] = -dl->gl1;
        }
    }
    if ((ubo->q3_bake_images_b[2] > 0.f || Cvar_Get("pt_q3_model_light_most", "0", 0)->value > 0.f
         || Cvar_Get("pt_q3_own_light_most", "0", 0)->value > 0.f) && vkpt_refdef.fd && ngl1 < 8) {
        const refdef_t *fd = vkpt_refdef.fd;
        int   pick[8];
        const int npick = ngl1 + q3_flash_pick(fd, false, pick + ngl1, 8 - ngl1);

        for (int k = ngl1; k < npick; k++) {
            const dlight_t *dl = fd->dlights + pick[k];

            VectorCopy(dl->origin, ubo->q3_flash[k * 2]);
            ubo->q3_flash[k * 2][3] = max(dl->radius, 1.f);
            VectorScale(dl->color, dl->intensity / 25.f, ubo->q3_flash[k * 2 + 1]);
            // its reach (dlight_t.reach; > 0 only: an Enemy Territory dlight with
            // etl_dlights_linear), for the leave to fall off as the light does
            ubo->q3_flash[k * 2 + 1][3] = max(dl->reach, 0.f);
        }
        /* (to check it without firing a gun: pt_q3_bake_fill_flash "x y z intensity"
           stands for a white light there in the last place of the eight - only the
           leave, no light, so near it the picture is the one with no ceiling) */
        {
            float t[4];
            if (sscanf(Cvar_Get("pt_q3_bake_fill_flash", "", 0)->string, "%f %f %f %f", &t[0], &t[1], &t[2], &t[3]) == 4 && t[3] > 0.f) {
                VectorCopy(t, ubo->q3_flash[14]);
                ubo->q3_flash[14][3] = 10.f;
                VectorSet(ubo->q3_flash[15], t[3] / 25.f, t[3] / 25.f, t[3] / 25.f);
                // (the shader stops at the first empty place)
                for (int k = npick; k < 7; k++) {
                    VectorSet(ubo->q3_flash[k * 2], 0.f, 0.f, -99999.f);
                    ubo->q3_flash[k * 2][3] = 1.f;
                    VectorSet(ubo->q3_flash[k * 2 + 1], 1e-9f, 1e-9f, 1e-9f);
                }
            }
        }
    }
}

static void q3_bake_fill_upload(QVKUniformBuffer_t *ubo)
{
    Vector4Clear(ubo->q3_bake_origin);
    Vector4Clear(ubo->q3_bake_cell);
    Vector4Clear(ubo->q3_bake_bounds);
    Vector4Clear(ubo->q3_bake_images_a);
    Vector4Clear(ubo->q3_bake_images_b);

    const float strength = Cvar_Get("pt_q3_bake_fill", "0", 0)->value;
    if (strength <= 0.f || q3_bake.layers_x <= 0)
        return;
    // (the pictures are freed with the map they were made for)
    for (int i = 0; i < 6; i++) {
        const int at = q3_bake.images[i];
        if (at <= 0 || at >= MAX_RIMAGES || !r_images[at].registration_sequence || strncmp(r_images[at].name, "**etbake", 8))
            return;
    }
    for (int i = 0; i < 3; i++) {
        ubo->q3_bake_origin[i] = q3_bake.origin[i];
        ubo->q3_bake_cell[i] = 1.f / max(q3_bake.spacing[i], 1.f);
        ubo->q3_bake_bounds[i] = (float)q3_bake.bounds[i];
    }
    ubo->q3_bake_origin[3] = min(strength, 4.f);
    // (2: the least light shown alone, to look at; 3 and 4: full light and half of it in its place)
    ubo->q3_bake_cell[3] = max(0.f, min(floorf(Cvar_Get("pt_q3_bake_fill_only", "0", 0)->value + 0.5f), 9.f));
    ubo->q3_bake_bounds[3] = (float)q3_bake.layers_x;
    for (int i = 0; i < 4; i++)
        ubo->q3_bake_images_a[i] = (float)q3_bake.images[i];
    ubo->q3_bake_images_b[0] = (float)q3_bake.images[4];
    ubo->q3_bake_images_b[1] = (float)q3_bake.images[5];
    // the most a surface shows, in times its lightmap's light and a share of full light over (shader: AND THE MOST)
    ubo->q3_bake_images_b[2] = max(0.f, min(Cvar_Get("pt_q3_bake_fill_most", "0", 0)->value, 64.f));
    ubo->q3_bake_images_b[3] = max(0.f, min(Cvar_Get("pt_q3_bake_fill_over", "0.03", 0)->value, 4.f));
}

/* A PICTURE'S NUMBER AS LIGHT (2026-12-09; pt_env_srgb, global_ubo.h): the sky
   picture and the map's fog colour. A power above 0, or at 1 THE NUMBER THE
   GAME PUTS ON SCREEN FOR IT, exactly: the game shows a sky picture's number
   v as v ^ (1 / its screen gamma), tm_gamma. This renderer puts the gamma on
   in light and the screen then encodes with sRGB, which is a straight line in
   the dark and no power at all - so a 2.2 power here showed etl_beach's night
   sky (3 2 8 of 255) at 3 2 9 where the game shows 10 8 17, and sRGB alone at
   15 12 26. This is the light that comes out as the game's number: sRGB's own
   decode of v ^ (1 / gamma), to the power gamma. The shader's is the same
   (path_tracer_rgen.h env_map_sky). */
float vkpt_q3_picture_decode(float v)
{
    const float p = Cvar_VariableValue("pt_env_srgb");

    v = max(v, 0.f);
    if (fabsf(p - 1.f) < 0.001f) {
        float g = Cvar_VariableValue("tm_gamma");
        // (with the gamma on the picture's numbers - tm_gamma_encoded, global_ubo.h - it is sRGB's own decode)
        if (g <= 0.f || Cvar_VariableValue("tm_gamma_encoded") > 0.f)
            g = 1.f;
        const float e = powf(v, 1.f / g);
        const float lin = (e <= 0.04045f) ? e / 12.92f : powf((e + 0.055f) / 1.055f, 2.4f);
        return powf(lin, g);
    }
    return powf(v, p > 0.f ? p : 2.2f);
}

float vkpt_q3_compose_curve(void)
{
    q3_sky_cvars();
    return q3_light_compose() ? q3_light_curve() : 0.f;
}

// the sky's light on open level ground, in the compiler's units, as its shader
// says (and the suns that are not the brightest: they cast no shadow here)
static float q3_sky_units(void)
{
    /* (A sky whose script says nothing of its light, neither a sun nor
       q3map_skylight - bremen_final's, lit with options of its compile: what
       the bake has on the open ground is then the sky's, all of it.) */
    if (q3_light_curve() > 0.f && !q3_sky.sun_said && q3_sky.sky_light <= 0.f && cvar_pt_q3_outdoor_sky
        && cvar_pt_q3_outdoor_sky->value > 0.f)
        return max(cvar_pt_q3_outdoor_sky->value - max(Cvar_VariableValue("pt_q3_outdoor_flood"), 0.f), 1.f)
            * max(0.f, cvar_pt_q3_skylight->value);
    return 0.68f * q3_sky.sky_light * max(0.f, cvar_pt_q3_skylight->value) + q3_sky.sun_others;
}

/* What the map's own bake says of that (dynamiclights.c THE BAKE'S OWN MEASURE
   OF THE SUN AND SKY): the open ground's directed light in its light grid,
   over the sun and the sky's light added as vectors (the sky's straight down).
   Both are scaled by it. A grid at its limit (255) only says "no less". */
static float q3_outdoor_gain(void)
{
    const float measured = cvar_pt_q3_outdoor ? cvar_pt_q3_outdoor->value : 0.f;
    // (a sky that states no light has the bake's measure for its units already, q3_sky_units;
    // a stand-in sun too - pt_q3_sun_stand_in - whose strength is the bake's measure)
    if (!q3_sky.sun_said && q3_sky.sky_light <= 0.f)
        return 1.f;
    if (measured <= 0.f || q3_light_curve() <= 0.f || !cvar_pt_q3_outdoor_match || cvar_pt_q3_outdoor_match->value <= 0.f)
        return 1.f;

    const float sun = q3_sky.has_sun ? max(q3_sky.sun_light[0], max(q3_sky.sun_light[1], q3_sky.sun_light[2])) : 0.f;
    const float sin_e = max(sinf(q3_sky.sun_elevation * (float)M_PI / 180.f), 0.f);
    const float sky = q3_sky_units();
    const float said = sqrtf(sun * sun + sky * sky + 2.f * sun * sky * sin_e);
    if (said < 1.f)
        return 1.f;

    float gain = measured / said;
    if (measured >= 250.f)
        gain = max(gain, 1.f);
    return max(0.67f, min(8.f, gain));
}

/* EACH TO ITS OWN MEASURE (pt_q3_outdoor_match 2; dynamiclights.c "... AND OF
   EACH ALONE"). The sky's light on open level ground is what the bake shows
   out of the sun, and the sun is what, added to it as a vector, makes what the
   bake shows in the sun. false: not measured (no light grid, too few points,
   or pt_q3_outdoor_match under 2) - the one gain above stands. */
static bool q3_outdoor_as_said;     // the last answer was the shader's own shares (below)
static bool q3_outdoor_each(float *sky_units, float *sun_units)
{
    q3_outdoor_as_said = false;
    if (q3_light_curve() <= 0.f || !cvar_pt_q3_outdoor_match || cvar_pt_q3_outdoor_match->value < 2.f)
        return false;

    const float sky = cvar_pt_q3_outdoor_sky->value, lit = cvar_pt_q3_outdoor_sun->value;
    if (sky <= 0.f || lit <= 0.f || !q3_sky.has_sun)
        return false;

    const float said = max(q3_sky.sun_light[0], max(q3_sky.sun_light[1], q3_sky.sun_light[2]));
    const float e = q3_sky.sun_elevation * (float)M_PI / 180.f;
    const float under = lit * lit - sky * sky * cosf(e) * cosf(e);
    float sun = (under > 0.f) ? sqrtf(under) - sky * sinf(e) : 0.f;
    // a grid at its limit only says "no less"
    if (lit >= 250.f)
        sun = max(sun, said);

    /* WHERE THE BAKE AGREES WITH THE SHADER, THE SHADER'S OWN SHARES
       (2026-12-09). The measure out of the sun is rough - few points, and a
       yard lamp's light in some of them: goldrush's is 54 where its shader says
       44, and the sun worked out against it 33 where the shader says 44. But
       the shader's two, added as vectors, are 81, and 81 is what the bake has
       in the sun: the map was lit as its shader says, so the shader's split is
       the true one, and the moonlit walls and ground were a quarter short of
       their sun. Within a tenth, the shader's shares, scaled to the measure.
       The remade maps, lit with more than their shaders say, do not agree and
       keep the measure. */
    {
        const float sky_said = q3_sky_units();
        const float both = sqrtf(said * said + sky_said * sky_said + 2.f * said * sky_said * max(sinf(e), 0.f));
        static cvar_t *as_said;
        if (!as_said)
            as_said = Cvar_Get("pt_q3_outdoor_as_said", "1", 0);
        if (as_said->value > 0.f && said > 0.f && sky_said > 0.f && both > 1.f && lit < 250.f
            && fabsf(lit - both) <= 0.1f * both) {
            *sky_units = max(sky_said * lit / both, 1.f);
            *sun_units = said * lit / both;
            q3_outdoor_as_said = true;
            return true;
        }
    }

    // (a floodlit map's grid has the floodlight in it, as light from straight
    // above: part of what the sun is worked out against, but not sky light -
    // dynamiclights.c CL_ETGridFill, bsp_q3.c)
    static cvar_t *flood;
    if (!flood)
        flood = Cvar_Get("pt_q3_outdoor_flood", "0", 0);
    *sky_units = max(sky - max(flood->value, 0.f), 1.f);
    *sun_units = max(sun, 0.f);
    return true;
}

// the sky's share of full light on open level ground, as the game shows it
static float q3_sky_share(void)
{
    float sky, sun;
    if (q3_outdoor_each(&sky, &sun))
        return min(1.f, sky / Q3_FULL_LIGHT_UNITS);
    return min(1.f, q3_sky_units() * q3_outdoor_gain() / Q3_FULL_LIGHT_UNITS);
}

// the brightest sun's light face on, in the compiler's units
static float q3_sun_units(void)
{
    float sky, sun;
    if (q3_outdoor_each(&sky, &sun))
        return sun;
    return max(q3_sky.sun_light[0], max(q3_sky.sun_light[1], q3_sky.sun_light[2])) * q3_outdoor_gain();
}
static cvar_t *cvar_pt_q3_sun_sky_tint;
static cvar_t *cvar_pt_q3_sun_color;
// (cvar_pt_q3_skylight - THE SKY'S OWN LIGHT, below - is declared above, for q3_sky_share)
static cvar_t *cvar_pt_q3_sky_match;
static cvar_t *cvar_pt_q3_exposure;
static cvar_t *cvar_pt_q3_exposure_up;
static cvar_t *cvar_pt_q3_exposure_down;

static void q3_daytime_cvars(void);   // (THE TIME OF DAY, below: registered with these, before a map's cfg runs)

static void q3_sky_cvars(void)
{
    if (cvar_pt_q3_sky_clouds)
        return;

    q3_daytime_cvars();

    // 1 = a Quake III sky's cloud layers move, drawn per ray; 0 = baked still into
    // the cube map, as before. Read when a map's sky is set (the next map load).
    cvar_pt_q3_sky_clouds = Cvar_Get("pt_q3_sky_clouds", "1", 0);
    // 1 = an Enemy Territory sky's "sunshader" picture (a sun or a moon) is drawn
    // in the sky (sky_sun_picture_set); 0 = left out, as before. Next map load.
    cvar_pt_q3_sun_picture = Cvar_Get("pt_q3_sun_picture", "1", 0);
    // 1 = a Quake III sky's q3map_sun lights the map under its own skybox; 0 = no
    // sun, the sky's own light only. Live. (Matt tried 0 and kept the sun,
    // 2026-11-16.)
    cvar_pt_q3_sun = Cvar_Get("pt_q3_sun", "1", 0);
    /* The sun's light on surfaces per unit of q3map_sun intensity. 0.1 put the usual
       100 at about the physical sky's noon sun; Matt, 2026-11-16, on q3dm1's
       near-white ground: "255 200 200 and half as bright" - 0.05. The haze keeps
       0.1's sun (vkpt_q3_sun_fog_ratio): he liked the fog as it was. q3dm1 sets
       its own in baseq3/maps/q3dm1.cfg (Matt's 0.0005). Live. */
    cvar_pt_q3_sun_scale = Cvar_Get("pt_q3_sun_scale", "0.05", 0);
    cvar_pt_env_srgb = Cvar_Get("pt_env_srgb", "0", 0);
    cvar_pt_q3_light_curve = Cvar_Get("pt_q3_light_curve", "0", 0);
    cvar_pt_q3_maxlight = Cvar_Get("pt_q3_maxlight", "0", 0);
    cvar_pt_q3_light_compose = Cvar_Get("pt_q3_light_compose", "0", 0);
    cvar_pt_q3_outdoor = Cvar_Get("pt_q3_outdoor", "0", 0);
    cvar_pt_q3_outdoor_match = Cvar_Get("pt_q3_outdoor_match", "1", 0);
    cvar_pt_q3_outdoor_sun = Cvar_Get("pt_q3_outdoor_sun", "0", 0);
    cvar_pt_q3_outdoor_sky = Cvar_Get("pt_q3_outdoor_sky", "0", 0);
    cvar_pt_q3_minlight = Cvar_Get("pt_q3_minlight", "0", 0);
    cvar_pt_q3_minlight_bytes = Cvar_Get("pt_q3_minlight_bytes", "0", 0);
    // (here, not where they are first read - a frame is drawn after the map's
    // cfg has run, and "mapcvar" sets nothing it does not know: the first map
    // of a session had neither)
    Cvar_Get("pt_q3_grid_fill", "0", 0);
    Cvar_Get("pt_q3_sky_tint", "0", 0);
    /* 0 = the fill is the grid's directed light x how far the surface faces
       it, as one lamp would light it. Above 0 it reaches round: (facing + w) /
       (1 + w), so at 1 a surface side-on to it has half and one turned away
       none; a large value is the same light whichever way the surface faces.
       A room's lamps are several and its walls light each other: the bake
       shows walls and floor much alike (radar's hut: wall 61, floor 55 in the
       stock game; with 0 here, 17 and 70) - but its ceilings stay dark
       (etl_frostbite, etl_supply), which the same light everywhere loses. */
    Cvar_Get("pt_q3_grid_fill_wrap", "0", 0);
    Cvar_Get("pt_q3_grid_fill_hard", "0", 0);
    Cvar_Get("pt_q3_grid_fill_reach", "0", 0);
    Cvar_Get("pt_q3_bake_fill", "0", 0);
    Cvar_Get("pt_q3_bake_fill_only", "0", 0);
    Cvar_Get("pt_q3_bake_fill_most", "0", 0);
    Cvar_Get("pt_q3_bake_fill_over", "0.03", 0);
    Cvar_Get("pt_q3_sky_even", "0", 0);
    /* How far the sun's light takes on the sky's colour: 0 = q3map_sun's own, 1 = the
       sky's hue (tim_hell's 1 .10 .02, deep red). The brightest channel keeps its
       strength, the rest come down. Default 0: q3dm1's own 1 .77 .77 is the 255 200
       200 Matt asked for. (Decoding q3map_sun's colour from sRGB with a 0.25 tint
       was written next, then dropped untried: Matt tuned the scale instead.) Live. */
    cvar_pt_q3_sun_sky_tint = Cvar_Get("pt_q3_sun_sky_tint", "0", 0);
    /* The sun's COLOUR in place of q3map_sun's, as "r g b". The scale does not
       matter: 255 200 200 and 1 .78 .78 are the same colour. It is normalised as
       the shader parser normalises q3map_sun's (q3shader.c), so the same hue gives
       exactly the light the map had. The strength stays q3map_sun's intensity x
       pt_q3_sun_scale. Empty = the map's own. Per map: "mapcvar pt_q3_sun_color
       ..." in baseq3/maps/<map>.cfg. Live. (Matt, 2026-11-16: "set the RGB of the
       sun color on certain levels".) */
    cvar_pt_q3_sun_color = Cvar_Get("pt_q3_sun_color", "", 0);
    // the sky's own light and how bright it looks beside it (THE SKY'S OWN LIGHT)
    cvar_pt_q3_skylight = Cvar_Get("pt_q3_skylight", "0", 0);
    cvar_pt_q3_sky_match = Cvar_Get("pt_q3_sky_match", "0", 0);
    cvar_pt_q3_exposure = Cvar_Get("pt_q3_exposure", "0", 0);
    cvar_pt_q3_exposure_up = Cvar_Get("pt_q3_exposure_up", "1", 0);
    cvar_pt_q3_exposure_down = Cvar_Get("pt_q3_exposure_down", "0.5", 0);

    /* CLOUD SHADOWS (q3_sky.glsl q3_cloud_shadow). Matt, 2026-11-26, on Team
       Arena's mpterra1: the terrain fakes clouds going over with a scrolling
       cloud image multiplied on it; "could we really do this effect here with
       clouds passing by attenuating the light from the sun so it effects
       everything outside instead of just the terrain and disable the
       environment map? ... set it as a CVAR option", and "when the red clouds
       pass over the sun we can attenuate the light based on the thickness of
       the red clouds", and "it should be the clouds from the skybox when they
       cover the sun". So: 1 = the sky's clouds, all its layers blended as the
       sky draws them, laid flat over the world and moving with it, dim the
       map's own sun (q3map_sun) and the sky's light where they are thick - on
       every surface, the fog and the Flow smoke - and the terrain's fake
       (stage_fakes_cloud_shadows) is not drawn. Needs a sun and
       pt_q3_sky_clouds 1 (the layers). Live. */
    cvar_pt_q3_cloud_shadow = Cvar_Get("pt_q3_cloud_shadow", "0", CVAR_ARCHIVE);
    /* How much of the light the thickest cloud takes (open sky takes none),
       0..0.9: 0.6 leaves it 40%. Never all of it - Matt, 11-26: "we need
       visible dimming without pitch black shadows". The clouds thin out
       smoothly to the open sky, so less strength makes the same shadows
       lighter, not smaller. Live. */
    cvar_pt_q3_cloud_shadow_strength = Cvar_Get("pt_q3_cloud_shadow_strength", "0.6", 0);
    /* How much the clouds take of the SKY's light as well as the sun's: 1 = as
       much (the default), 0 = the sun's only. On Team Arena's terrain most of
       the light outside is the sky's, so the sun's alone could not be seen -
       Matt, 2026-11-26, "I set the strength to 1,000 and could not see it ...
       the effect needs to be much stronger. At least as strong as it was with
       the fake effect", which multiplied its clouds over all of the terrain's
       light; and on "all geometry in the sun". Live. */
    cvar_pt_q3_cloud_shadow_sky = Cvar_Get("pt_q3_cloud_shadow_sky", "1", 0);
    /* How high the clouds are, in world units: the higher, the bigger their
       shadows and the faster they cross the ground - as the clouds seen
       overhead would cast them from there. Matt, 11-26, raising it from 1024:
       "It's starting to look better the higher I set the height". 2048 makes
       terrain1's sky repeat every 6000-9000 units on the ground. Live. */
    cvar_pt_q3_cloud_shadow_height = Cvar_Get("pt_q3_cloud_shadow_height", "2048", 0);
    // how soft their edges are: the mip level the clouds are read at (0 = as
    // sharp as the sky's images, each level twice as soft). Live.
    cvar_pt_q3_cloud_shadow_soft = Cvar_Get("pt_q3_cloud_shadow_soft", "2", 0);
}

// pt_q3_sun_color as a unit-length colour, false when it is unset or unusable
static bool q3_sun_color_override(vec3_t out)
{
    vec3_t c;

    if (sscanf(cvar_pt_q3_sun_color->string, "%f %f %f", &c[0], &c[1], &c[2]) != 3)
        return false;
    for (int i = 0; i < 3; i++)
        c[i] = max(0.f, c[i]);
    if (VectorNormalize(c) <= 0.f)
        return false;

    VectorCopy(c, out);
    return true;
}

void vkpt_q3_sky_register(void)
{
    q3_sky_cvars();
}

// a Quake III blendFunc factor for channel c, as q3_blend.glsl's q3_blend_factor
static float sky_blend_factor(int f, const float src[4], const float dst[4], int c)
{
    switch (f) {
    case Q3BF_ZERO:                 return 0.f;
    case Q3BF_DST_COLOR:            return dst[c];
    case Q3BF_ONE_MINUS_DST_COLOR:  return 1.f - dst[c];
    case Q3BF_SRC_ALPHA:            return src[3];
    case Q3BF_ONE_MINUS_SRC_ALPHA:  return 1.f - src[3];
    case Q3BF_DST_ALPHA:            return dst[3];
    case Q3BF_ONE_MINUS_DST_ALPHA:  return 1.f - dst[3];
    case Q3BF_SRC_COLOR:            return src[c];
    case Q3BF_ONE_MINUS_SRC_COLOR:  return 1.f - src[c];
    case Q3BF_SRC_ALPHA_SATURATE:   return c < 3 ? min(src[3], 1.f - dst[3]) : 1.f;
    default:                        return 1.f;     // Q3BF_ONE
    }
}

static int sky_warmth_cmp(const void *a, const void *b)
{
    const float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

/* HOW THICK THE SKY'S CLOUDS ARE (q3_sky.glsl q3_cloud_thickness). Matt, on
   Team Arena's terrain1, 2026-11-26: "The blue is the sky. The rest is clouds
   and the orange parts are the thickest parts". So it is the sky's colour as
   drawn - its layers blended over black as q3_sky_clouds blends them, in their
   gamma-encoded values - judged by its warmth, (r + g) / 2 - b: the blue gaps
   lowest, the orange highest. (The first try took one layer's brightness;
   terrain1's blue comes from its second layer, topclouds, added over the
   first, and the brightness picked out only the brightest specks of the red
   one: small shadows that went from nothing to black.)

   This finds where the warmth runs, sampling the blend at random - each layer
   at its own texel, as they drift apart at their own speeds: its 10th
   percentile is no cloud, its 95th the thickest. terrain1: about 0.006 and
   0.19. From the pixels while they are there (an image kept from an earlier
   map has had them freed by its upload), so what was found is remembered by
   the sky's name. False when neither. */
static bool sky_cloud_warmth(const char *name, float *lo, float *hi)
{
    enum { SAMPLES = 4096 };
    static float warmth[SAMPLES];
    static struct {
        char    name[MAX_QPATH];
        float   lo, hi;
    } known[16];
    static int next_known;

    for (int i = 0; i < q_countof(known); i++) {
        if (known[i].name[0] && !strcmp(known[i].name, name)) {
            *lo = known[i].lo;
            *hi = known[i].hi;
            return true;
        }
    }

    if (q3_sky.num_layers <= 0)
        return false;
    for (int l = 0; l < q3_sky.num_layers; l++) {
        const image_t *image = q3_sky.layers[l].images[0];
        if (!image || !image->pix_data || image->pixel_format != PF_R8G8B8A8_UNORM ||
            image->upload_width <= 0 || image->upload_height <= 0)
            return false;
    }

    uint32_t seed = 0x9e3779b9u;
    for (int i = 0; i < SAMPLES; i++) {
        float dst[4] = { 0.f, 0.f, 0.f, 1.f };

        for (int l = 0; l < q3_sky.num_layers; l++) {
            const q3pstage_t *ps = &q3_sky.layers[l];
            const image_t *image = ps->images[0];
            float colour[4], src[4], out[4];

            stage_colour(ps, 0.f, colour);
            seed = seed * 1664525u + 1013904223u;
            const int x = (int)((seed >> 8) % (uint32_t)image->upload_width);
            seed = seed * 1664525u + 1013904223u;
            const int y = (int)((seed >> 8) % (uint32_t)image->upload_height);
            const byte *px = image->pix_data + 4 * (y * image->upload_width + x);

            for (int c = 0; c < 4; c++)
                src[c] = px[c] / 255.f * colour[c];
            for (int c = 0; c < 4; c++) {
                const float v = src[c] * sky_blend_factor(ps->src_blend, src, dst, c) +
                                dst[c] * sky_blend_factor(ps->dst_blend, src, dst, c);
                out[c] = min(max(v, 0.f), 1.f);
            }
            memcpy(dst, out, sizeof(dst));
        }

        warmth[i] = 0.5f * (dst[0] + dst[1]) - dst[2];
    }

    qsort(warmth, SAMPLES, sizeof(warmth[0]), sky_warmth_cmp);
    *lo = warmth[SAMPLES / 10];
    *hi = max(warmth[SAMPLES * 95 / 100], *lo + 1.f / 255.f);

    Q_strlcpy(known[next_known].name, name, sizeof(known[next_known].name));
    known[next_known].lo = *lo;
    known[next_known].hi = *hi;
    next_known = (next_known + 1) % q_countof(known);
    return true;
}

// Quake III's PerpendicularVector (q_math.c): the axis src is least along,
// laid flat on the plane facing src - so the sun picture turns as the game's
static void sky_perpendicular(vec3_t dst, const vec3_t src)
{
    int pos = 0;
    float least = 1.f;
    for (int i = 0; i < 3; i++) {
        if (fabsf(src[i]) < least) {
            pos = i;
            least = fabsf(src[i]);
        }
    }
    vec3_t axis = { 0.f, 0.f, 0.f };
    axis[pos] = 1.f;
    const float d = DotProduct(axis, src) / max(DotProduct(src, src), 1e-6f);
    VectorMA(axis, -d, src, dst);
    VectorNormalize(dst);
}

// one of a sky shader's stages as a layer: false when it draws no picture
static bool sky_layer_from_stage(const q3stage_t *st, q3pstage_t *ps)
{
    // the same stages main.c's bake draws
    if (st->lightmap || st->white || st->video || !st->map[0])
        return false;

    memset(ps, 0, sizeof(*ps));
    if (st->num_frames > 1 && st->frames) {
        for (int f = 0; f < st->num_frames && f < Q3S_MAX_ANIMFRAMES; f++) {
            ps->images[f] = load_stage_image(st->frames[f], IT_WALL, IF_REPEAT);
            ps->num_images = f + 1;
        }
    } else {
        ps->images[0] = load_stage_image(st->map, IT_WALL, IF_REPEAT);
        ps->num_images = ps->images[0] ? 1 : 0;
    }
    if (!ps->num_images || !ps->images[0])
        return false;

    ps->anim_freq = st->anim_freq;
    ps->src_blend = st->src_blend;
    ps->dst_blend = st->dst_blend;
    if (ps->src_blend == Q3BF_NONE || ps->dst_blend == Q3BF_NONE) {
        ps->src_blend = Q3BF_ONE;
        ps->dst_blend = Q3BF_ZERO;
    }
    ps->rgbgen = st->rgbgen;
    VectorCopy(st->rgb_const, ps->rgb_const);
    ps->rgb_wave = st->rgb_wave;
    ps->alphagen = st->alphagen;
    ps->alpha_const = st->alpha_const;
    ps->alpha_wave = st->alpha_wave;
    ps->num_tcmods = st->num_tcmods;
    memcpy(ps->tcmods, st->tcmods, sizeof(ps->tcmods));
    return true;
}

/* AN ENEMY TERRITORY SUN PICTURE (2026-12-11; pt_q3_sun_picture). A sky shader's
   "sunshader" names a shader the game draws as a square in the sky along its
   q3map_sun (tr_sky.c RB_DrawSun): etl_frostbite's and etl_adlernest's full
   moon, etl_beach's half moon, etl_supply's and etl_bergen's sun. Its first
   stage with a picture, at the direction the game takes from the q3map_sun
   (tr_shader.c: cos and sin of its degrees and elevation). Drawn by
   q3_sky.glsl q3_sky_sun_picture where the sky is seen. */
static void sky_sun_picture_set(const q3shader_t *sky)
{
    q3_sky.has_sun_picture = false;
    if (!sky->sun_shader[0] || !sky->has_sun || !cvar_pt_q3_sun_picture->integer)
        return;
    const q3shader_t *sun = Q3Shader_Find(sky->sun_shader);
    if (!sun) {
        Com_DPrintf("%s: sunshader %s not found\n", sky->name, sky->sun_shader);
        return;
    }
    for (int i = 0; i < sun->num_stages; i++) {
        if (sky_layer_from_stage(&sun->stages[i], &q3_sky.sun)) {
            const float a = sky->sun_degrees * (float)M_PI / 180.f;
            const float b = sky->sun_elevation * (float)M_PI / 180.f;
            q3_sky.sun_dir[0] = cosf(a) * cosf(b);
            q3_sky.sun_dir[1] = sinf(a) * cosf(b);
            q3_sky.sun_dir[2] = sinf(b);
            q3_sky.has_sun_picture = true;
            return;
        }
    }
}

static unsigned q3_sky_sets;        // how many skies were set: pt_q3_sun_stand_in looks again on each

bool vkpt_q3_sky_set(const q3shader_t *sky)
{
    q3_sky_cvars();
    memset(&q3_sky, 0, sizeof(q3_sky));
    q3_sky_sets++;
    // the layers' textures in numbers or not, for the sky set below
    // (pt_q3_sky_in_numbers: looked at with the next frame's uploads)
    vkpt_image_sky_layers_changed();

    if (!sky)
        return false;

    q3_sky.cloud_height = sky->sky_cloud_height > 0 ? sky->sky_cloud_height : 512.f;
    q3_sky.sky_light = sky->sky_light;
    q3_sky.sun_others = 0.f;

    if (sky->has_sun) {
        q3_sky.has_sun = true;
        q3_sky.sun_said = true;
        VectorScale(sky->sun_color, sky->sun_intensity, q3_sky.sun_light);
        q3_sky.sun_degrees = sky->sun_degrees;
        q3_sky.sun_elevation = sky->sun_elevation;
        q3_sky.sun_others = max(0.f, sky->sun_ground - max(sky->sun_color[0], max(sky->sun_color[1], sky->sun_color[2]))
            * sky->sun_intensity * max(0.f, sinf(sky->sun_elevation * (float)M_PI / 180.f)));
    }

    sky_sun_picture_set(sky);

    if (!cvar_pt_q3_sky_clouds->integer)
        return false;

    for (int i = 0; i < sky->num_stages && q3_sky.num_layers < Q3_SKY_MAX_LAYERS; i++) {
        if (sky_layer_from_stage(&sky->stages[i], &q3_sky.layers[q3_sky.num_layers]))

            q3_sky.num_layers++;
    }

    // pixels already freed and never seen: terrain1's range
    if (q3_sky.num_layers > 0 && !sky_cloud_warmth(sky->name, &q3_sky.warm_lo, &q3_sky.warm_hi)) {
        Com_DPrintf("%s: no pixels to measure for cloud shadows, guessing\n", sky->name);
        q3_sky.warm_lo = 0.006f;
        q3_sky.warm_hi = 0.19f;
    }

    return q3_sky.num_layers > 0;
}

/* pt_q3_cloud_shadow can act: on, the map's own sun, clouds to cast them - and
   the Quake III sky is the one being drawn (Matt, 2026-11-26: "the cloud effect
   should only be on q3 skies"). Under an explicit sky type (earth, stroggos) the
   procedural sky and its own sun are drawn, without these clouds and without the
   q3map_sun (vkpt_evaluate_sun_light), so they cast nothing, and the terrain's
   painted-on clouds (write_stage) come back as Quake III drew them. A space-sky
   override (sky_override) clears the layers itself (vkpt_q3_sky_set(NULL)). */
static bool q3_cloud_shadows_on(void)
{
    q3_sky_cvars();
    return cvar_pt_q3_cloud_shadow->integer && q3_sky.has_sun && cvar_pt_q3_sun->integer &&
           q3_sky.cloud_height > 0.f && q3_sky.num_layers > 0 && vkpt_physical_sky_uses_skybox();
}

/* This frame's cloud shadows into the UBO: see q3_sky.glsl q3_cloud_thickness.
   After the sky's layers - the shadows are those layers, as this frame draws
   them, so they move with the clouds overhead. */
static void q3_cloud_shadow_upload(QVKUniformBuffer_t *ubo)
{
    put_vec4(&ubo->q3_cloud_shadow_k, 0.f, 0.f, 0.f, 0.f);
    put_vec4(&ubo->q3_cloud_shadow_p, 0.f, 0.f, 0.f, 0.f);
    if (!q3_cloud_shadows_on() || ubo->q3_sky_num_layers <= 0)
        return;

    // the dome's cloud height is that many world units up: its s and t per
    // world unit near its top, as q3_sky_clouds' acos makes them
    const float h = q3_sky.cloud_height;
    const float deck = max(cvar_pt_q3_cloud_shadow_height->value, 1.f);
    const float per_unit = (h / deck) / (4096.f + h);
    // never all of the light: "visible dimming without pitch black shadows"
    const float strength = min(max(cvar_pt_q3_cloud_shadow_strength->value, 0.f), 0.9f);
    const float sky = min(strength * max(cvar_pt_q3_cloud_shadow_sky->value, 0.f), 0.9f);
    const float soft = min(max(cvar_pt_q3_cloud_shadow_soft->value, 0.f), 8.f);

    // p.x, never 0 here (h > 0, deck >= 1), says they are on
    put_vec4(&ubo->q3_cloud_shadow_k, strength, soft, 0.f, 0.f);
    put_vec4(&ubo->q3_cloud_shadow_p, per_unit, q3_sky.warm_lo, q3_sky.warm_hi, sky);
}

/* A QUAKE 1 SKY's two cloud layers (main.c q1_sky_faces), drawn per ray by
   q3_sky.glsl like a Quake III sky's - with Quake's own projection, which a
   negative cloud height asks for. GLQuake's EmitSkyPolys moved them 8 and 16
   units a second over 128-unit tiles: the front layer twice as fast as the
   back one, the parallax. pt_q3_sky_clouds 0 leaves them still, in the cube
   map.

   (scale) is how bright the blended clouds are once made linear (the bake
   works it out); its negation is the "cloud height", so the shader learns
   both the projection and the scale from the one number. */
bool vkpt_q1_sky_set(image_t *back, image_t *front, float scale)
{
    image_t *const images[2] = { back, front };

    q3_sky_cvars();
    memset(&q3_sky, 0, sizeof(q3_sky));
    vkpt_image_sky_layers_changed();    // (as vkpt_q3_sky_set)

    if (!cvar_pt_q3_sky_clouds->integer || !back)
        return false;

    q3_sky.cloud_height = -max(scale, 1e-3f);   // Quake 1's flattened sphere

    for (int l = 0; l < 2; l++) {
        if (!images[l])
            continue;

        q3pstage_t *ps = &q3_sky.layers[q3_sky.num_layers++];
        memset(ps, 0, sizeof(*ps));
        ps->images[0] = images[l];
        ps->num_images = 1;
        ps->src_blend = l ? Q3BF_SRC_ALPHA : Q3BF_ONE;
        ps->dst_blend = l ? Q3BF_ONE_MINUS_SRC_ALPHA : Q3BF_ZERO;
        ps->num_tcmods = 1;
        ps->tcmods[0].type = Q3TCMOD_SCROLL;
        ps->tcmods[0].v[0] = ps->tcmods[0].v[1] = (l ? 16.f : 8.f) / 128.f;
    }

    return true;
}

bool vkpt_q3_sky_layer_image(const image_t *image)
{
    for (int l = 0; l < q3_sky.num_layers; l++) {
        const q3pstage_t *ps = &q3_sky.layers[l];
        for (int f = 0; f < ps->num_images && f < Q3S_MAX_ANIMFRAMES; f++)
            if (ps->images[f] == image)
                return true;
    }
    return false;
}

/*
===============================================================================

A SUN IN PLACE OF ONE THE SKY DOES NOT STATE, AND THE TIME OF DAY

(2026-12-28, plan 11.7; review_day/fixes/sunsky117.) The map's sun is its sky
shader's q3map_sun / q3map_sunExt: the compiler lit the map with it, so its
traced shadows fall where the lightmaps have theirs. tools/et/et_sun_audit.py
and et_sun_shadow_check.py measured that on the 28 maps of the check: the
lightmaps' sunlit and shadowed floors (for a low sun, its sun-facing walls) are
split best by the stated sun, within 0 to 3 degrees, on every map whose bake
has sun shadows to speak of (etl_base's moon of strength 5 casts none).

ONE DOES NOT AGREE: bremen_final. Its sky shader states no sun (the one it was
compiled with did; the released script has none), yet its lightmaps have sharp
sun shadows (AUC 0.95-0.96, from bearing 211, 57-60 degrees up, floors and
sun-facing walls; colour 0.91 0.84 1.0, the sunlit floors' over the shaded). With no sun the path
tracer had none: no player's or object's shadow in the sun, no crisp edge where
the lightmap's is soft. pt_q3_sun_stand_in "r g b intensity degrees elevation"
(baseq2/maps/et/bremen_final.cfg) is that sun. OFFLINE ONLY: online (the fair
lock) the map is as before - a sun that was not there would cast players'
shadows round corners that the game and the map's other players never had.
Its strength is the bake's own measure of its open ground (q3_outdoor_each),
as for a stated sun.

THE TIME OF DAY (pt_q3_daytime, OFFLINE ONLY, default off). The sun moves on a
day's arc through where the map has it: pt_q3_daytime_shift hours from the
map's own hour (0 = the map as it is), and with pt_q3_daytime 2 the clock runs
on from there, pt_q3_daytime_speed game hours a real minute. The arc: a pole
50 degrees up (a European latitude), set so the map's sun lies 75 degrees
from it (a summer day) - or on the arc's top, for a sun higher than such a day
reaches - and on its afternoon side: later hours take it down. The light and
the sky go with it, always as a share of the map's own hour, so at shift 0
everything is exactly as without it:
 - the traced sun: its direction, and its colour and strength through the air
   it crosses (redder and weaker low down, gone below the horizon);
 - the sky, drawn and as light: dimmer at twilight and night, warmer when the
   sun is low (q3_daytime_sky; path_tracer_rgen.h env_map_sky);
 - the BAKED light out of doors (q3_compose.glsl THE TIME OF DAY), where the
   light grid's light comes from open sky: what a surface's lightmap holds up
   to the open ground's sky-only level is the sky's, and goes with the sky;
   what is over it is the sun's, and goes with the sun on level ground
   (q3_daytime_open). Rooms lit by lamps are left as they are;
 - the map's flat fog colour, and the covering part of blended cards drawn in
   their own colour (smoke, haze, decals: q3_compose.glsl q3_daytime_effects).
THE LIMIT: the lightmaps are baked. Their sun shadows stay where the map's own
sun put them; they fade with the sun's share as it sets, and come back as it
rises, but they do not turn with it. What is traced - a player's, a vehicle's,
an object's shadow, the shine, a shadow's crisp edge - follows the moving sun.
So the further from the map's hour, the more the two disagree; near it (within
an hour or two) they hardly differ. Night is the sky's dim light alone, and a
night map's moon moves as its sun would. Also not followed (measured,
sunsky117): a surface drawn in its own colour that is not a blended card -
battery's sea keeps its day colour at night - and what the grid does not count
as open (vertex-lit rocks in battery's water); a lamp out of doors dims with
the sky round it. A map whose sky has no sun (and no stand-in) has no day.
===============================================================================
*/
static cvar_t *cvar_pt_q3_sun_stand_in;
static cvar_t *cvar_pt_q3_daytime;
static cvar_t *cvar_pt_q3_daytime_shift;
static cvar_t *cvar_pt_q3_daytime_speed;

static struct {
    bool    on;
    vec3_t  dir;            // towards the sun now
    float   degrees;        // the same as bearing and height, as q3map_sun has them
    float   elevation;
    vec3_t  sun_mul;        // the traced sun's light, x the map's own
    vec3_t  open_sun;       // the baked sun's share out of doors, x the map's own
    vec3_t  sky_mul;        // the sky's light, drawn and baked, x the map's own
    float   sky_level;      // the open ground's sky-only light, share of full light (before the curve)
} q3_day;

static float q3_clip(float v, float lo, float hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static void q3_daytime_cvars(void)
{
    if (cvar_pt_q3_daytime)
        return;
    // "r g b intensity degrees elevation", as q3map_sun; a sky with a sun of its own ignores it
    cvar_pt_q3_sun_stand_in = Cvar_Get("pt_q3_sun_stand_in", "", 0);
    // 0 = off (the map's own sun), 1 = the sun at pt_q3_daytime_shift hours from the map's own,
    // 2 = and the clock running on from there. Offline only.
    cvar_pt_q3_daytime = Cvar_Get("pt_q3_daytime", "0", CVAR_ARCHIVE);
    cvar_pt_q3_daytime_shift = Cvar_Get("pt_q3_daytime_shift", "0", CVAR_ARCHIVE);
    cvar_pt_q3_daytime_speed = Cvar_Get("pt_q3_daytime_speed", "1", CVAR_ARCHIVE);
}

// a sky that states no sun gets pt_q3_sun_stand_in's, offline
static void q3_sun_stand_in(void)
{
    static unsigned seen_sets = ~0u;
    static char seen[MAX_QPATH];    // (as much of it as six numbers need; compared as cut)
    static bool seen_lock;
    const bool lock = Cmd_FairLocked();

    q3_daytime_cvars();
    if (seen_sets == q3_sky_sets && !strncmp(seen, cvar_pt_q3_sun_stand_in->string, sizeof(seen) - 1) && seen_lock == lock)
        return;
    seen_sets = q3_sky_sets;
    Q_strlcpy(seen, cvar_pt_q3_sun_stand_in->string, sizeof(seen));
    seen_lock = lock;

    if (q3_sky.sun_said)
        return;
    q3_sky.has_sun = false;
    VectorClear(q3_sky.sun_light);

    float c[6];
    if (sscanf(cvar_pt_q3_sun_stand_in->string, "%f %f %f %f %f %f", &c[0], &c[1], &c[2], &c[3], &c[4], &c[5]) != 6)
        return;
    if (lock) {
        Com_Printf("pt_q3_sun_stand_in: not online, this sky has no sun\n");
        return;
    }
    vec3_t colour = { max(c[0], 0.f), max(c[1], 0.f), max(c[2], 0.f) };
    if (VectorNormalize(colour) <= 0.f || c[3] <= 0.f || c[5] <= 0.f || c[5] > 90.f)
        return;
    q3_sky.has_sun = true;
    VectorScale(colour, c[3], q3_sky.sun_light);
    q3_sky.sun_degrees = c[4];
    q3_sky.sun_elevation = c[5];
    Com_Printf("pt_q3_sun_stand_in: this sky's sun from %g, %g up\n", c[4], c[5]);
}

static void q3_dir_of(float degrees, float elevation, vec3_t out)
{
    const float a = DEG2RAD(degrees), e = DEG2RAD(elevation);
    VectorSet(out, cosf(a) * cosf(e), sinf(a) * cosf(e), sinf(e));
}

// v turned by `angle` radians about the unit axis k (Rodrigues)
static void q3_turn(const vec3_t v, const vec3_t k, float angle, vec3_t out)
{
    vec3_t kxv;
    CrossProduct(k, v, kxv);
    const float c = cosf(angle), s = sinf(angle), kv = DotProduct(k, v) * (1.f - c);
    for (int i = 0; i < 3; i++)
        out[i] = v[i] * c + kxv[i] * s + k[i] * kv;
}

// the sun's light through the air at `elevation` degrees, by channel (Kasten and Young's air mass)
static void q3_sun_through_air(float elevation, vec3_t out)
{
    static const vec3_t thick = { 0.09f, 0.16f, 0.33f };    // the air's take per air mass: blue the most
    const float e = max(elevation, -1.f);
    const float mass = 1.f / (sinf(DEG2RAD(max(e, 0.f))) + 0.50572f * powf(e + 1.f + 6.07995f, -1.6364f));
    for (int i = 0; i < 3; i++)
        out[i] = expf(-thick[i] * mass);
    // (gone below the horizon: its disc set over two degrees)
    VectorScale(out, q3_clip((e + 1.f) / 3.f, 0.f, 1.f), out);
}

// the sky's light at that height of the sun: full by day, dimmer through twilight, a moonless night's least
static void q3_sky_at(float elevation, vec3_t out)
{
    const float t = q3_clip((elevation + 12.f) / 24.f, 0.f, 1.f);
    const float level = 0.03f + 0.97f * t * t * (3.f - 2.f * t);
    // warmer as the sun goes down to the horizon, bluer once it is under it
    const float low = 1.f - q3_clip(elevation / 15.f, 0.f, 1.f);
    const float under = q3_clip(-elevation / 8.f, 0.f, 1.f);
    VectorSet(out, level * (1.f - 0.10f * under), level * (1.f - 0.12f * low * (1.f - under) - 0.02f * under),
              level * (1.f - 0.28f * low * (1.f - under)));
}

static void q3_daytime_eval(float time)
{
    q3_daytime_cvars();
    q3_day.on = false;

    const int mode = cvar_pt_q3_daytime->integer;
    // (only under the map's own sky, where its sun is the one traced: vkpt_evaluate_sun_light)
    if (mode <= 0 || Cmd_FairLocked() || !q3_sky.has_sun || !cvar_pt_q3_sun->integer || !vkpt_physical_sky_uses_skybox())
        return;

    float hours = q3_clip(cvar_pt_q3_daytime_shift->value, -12.f, 12.f);
    if (mode >= 2)
        hours += time / 60.f * cvar_pt_q3_daytime_speed->value;
    hours = fmodf(hours + 12.f, 24.f);
    if (hours < 0.f)
        hours += 24.f;
    hours -= 12.f;

    const float e0 = q3_clip(q3_sky.sun_elevation, 1.f, 89.f);
    vec3_t s0, pole, s;
    q3_dir_of(q3_sky.sun_degrees, e0, s0);

    // the pole: 50 degrees up, 75 from the map's sun (or the arc's top, for a higher sun)
    const float lat = DEG2RAD(50.f);
    const float from_pole = DEG2RAD(min(75.f, 130.f - e0));
    const float cos_d = q3_clip((cosf(from_pole) - sinf(lat) * sinf(DEG2RAD(e0))) / (cosf(lat) * cosf(DEG2RAD(e0))), -1.f, 1.f);
    q3_dir_of(q3_sky.sun_degrees - RAD2DEG(acosf(cos_d)), 50.f, pole);

    // the afternoon side: an hour later is lower (at the top either way is)
    float sense = 1.f;
    q3_turn(s0, pole, DEG2RAD(7.5f), s);
    if (s[2] > s0[2])
        sense = -1.f;
    q3_turn(s0, pole, sense * DEG2RAD(15.f * hours), s);
    VectorNormalize(s);

    VectorCopy(s, q3_day.dir);
    q3_day.elevation = RAD2DEG(asinf(q3_clip(s[2], -1.f, 1.f)));
    q3_day.degrees = RAD2DEG(atan2f(s[1], s[0]));

    // the light, as shares of the map's own hour's
    vec3_t air, air0, sky, sky0;
    q3_sun_through_air(q3_day.elevation, air);
    q3_sun_through_air(e0, air0);
    q3_sky_at(q3_day.elevation, sky);
    q3_sky_at(e0, sky0);
    const float level = max(sinf(DEG2RAD(q3_day.elevation)), 0.f) / sinf(DEG2RAD(e0));
    for (int i = 0; i < 3; i++) {
        q3_day.sun_mul[i] = min(air[i] / max(air0[i], 1e-4f), 2.f);
        q3_day.open_sun[i] = min(q3_day.sun_mul[i] * level, 2.f);
        q3_day.sky_mul[i] = min(sky[i] / max(sky0[i], 1e-4f), 1.25f);
    }
    q3_day.sky_level = q3_sky_share();
    q3_day.on = true;
}

static void q3_daytime_upload(QVKUniformBuffer_t *ubo)
{
    Vector4Clear(ubo->q3_daytime_open);
    Vector4Clear(ubo->q3_daytime_sky);
    if (!q3_day.on)
        return;
    // w: the open ground's sky-only light as a share of full light, 0 = no split (all as the sky)
    put_vec4(&ubo->q3_daytime_open, q3_day.open_sun[0], q3_day.open_sun[1], q3_day.open_sun[2], max(q3_day.sky_level, 1e-4f));
    put_vec4(&ubo->q3_daytime_sky, q3_day.sky_mul[0], q3_day.sky_mul[1], q3_day.sky_mul[2], 1.f);
}

void vkpt_q3_sky_upload(QVKUniformBuffer_t *ubo, float time)
{
    int n = 0;

    time = fmodf(time, 86400.f);   // as vkpt_q3_upload

    // (before the sun picture below: it stands where the time of day has the sun)
    q3_sun_stand_in();
    q3_daytime_eval(time);

    for (int l = 0; l < q3_sky.num_layers; l++) {
        const q3pstage_t *ps = &q3_sky.layers[l];
        const image_t *image = stage_frame(ps, time);

        // freed under the sky (a renderer restart before the next R_SetSky)
        if (!image || !image->name[0] || !image->registration_sequence)
            continue;

        float m1[6], m2[6], turb_amp, turb_now, colour[4];
        eval_tcmods(ps, time, m1, m2, &turb_amp, &turb_now);
        affine_then(m1, m2);    // a turb between them is left out on the sky
        stage_colour(ps, time, colour);

        vec4 *out = &ubo->q3_sky_layers[n * Q3_SKY_LAYER_VEC4S];
        put_vec4(&out[0], m1[0], m1[1], m1[2], m1[3]);
        // Q3_SKY_LAYER_SRGB: the image is read decoded - it can be the copy a
        // map surface's program loaded first, with IF_SRGB, as the cache finds
        // an image by its name and type only (the cloud shadows re-encode it)
        put_uvec4(&out[1], float_bits(m1[4]), float_bits(m1[5]), (uint32_t)(image - r_images),
                  (uint32_t)ps->src_blend | ((uint32_t)ps->dst_blend << 4) |
                  (image->is_srgb ? Q3_SKY_LAYER_SRGB : 0u));
        put_vec4(&out[2], colour[0], colour[1], colour[2], colour[3]);
        n++;
    }

    ubo->q3_sky_num_layers = n;
    ubo->q3_sky_cloud_height = q3_sky.cloud_height;

    // the sun picture (q3_sky.glsl q3_sky_sun_picture): its square's sides are
    // tr_sky.c's - PerpendicularVector of the direction, then their cross
    put_vec4(&ubo->q3_sky_sun[0], 0.f, 0.f, 0.f, 0.f);
    if (q3_sky.has_sun_picture) {
        const image_t *image = stage_frame(&q3_sky.sun, time);
        if (image && image->name[0] && image->registration_sequence) {
            float m1[6], m2[6], turb_amp, turb_now, colour[4];
            vec3_t e1;
            eval_tcmods(&q3_sky.sun, time, m1, m2, &turb_amp, &turb_now);
            affine_then(m1, m2);
            stage_colour(&q3_sky.sun, time, colour);
            // (where the time of day has the sun now: pt_q3_daytime, THE TIME OF DAY below)
            vec3_t sun_dir;
            VectorCopy(q3_day.on ? q3_day.dir : q3_sky.sun_dir, sun_dir);
            sky_perpendicular(e1, sun_dir);
            put_vec4(&ubo->q3_sky_sun[0], sun_dir[0], sun_dir[1], sun_dir[2], 0.2f);
            put_vec4(&ubo->q3_sky_sun[1], e1[0], e1[1], e1[2], 0.f);
            put_vec4(&ubo->q3_sky_sun[2], m1[0], m1[1], m1[2], m1[3]);
            put_uvec4(&ubo->q3_sky_sun[3], float_bits(m1[4]), float_bits(m1[5]), (uint32_t)(image - r_images),
                      (uint32_t)q3_sky.sun.src_blend | ((uint32_t)q3_sky.sun.dst_blend << 4) |
                      (image->is_srgb ? Q3_SKY_LAYER_SRGB : 0u));
            put_vec4(&ubo->q3_sky_sun[4], colour[0], colour[1], colour[2], colour[3]);
        }
    }

    q3_cloud_shadow_upload(ubo);
    q3_daytime_upload(ubo);
    q3_grid_fill_upload(ubo);
    q3_bake_fill_upload(ubo);
    q3_flash_upload(ubo);
}

bool vkpt_q3_sky_sun(vec3_t color, float *degrees, float *elevation)
{
    q3_sky_cvars();
    q3_sun_stand_in();

    if (!q3_sky.has_sun || !cvar_pt_q3_sun->integer)
        return false;

    VectorScale(q3_sky.sun_light, max(0.f, cvar_pt_q3_sun_scale->value), color);

    // the game's light as light (THE GAME'S LIGHT AS LIGHT above)
    const float curve = q3_light_curve();
    // (the compiler clips a lightmap by its brightest channel, so that is the sun's amount)
    const float peak = max(q3_sky.sun_light[0], max(q3_sky.sun_light[1], q3_sky.sun_light[2]));
    const float intensity = q3_sun_units();
    if (curve > 0.f && peak > 0.f) {
        const float sin_e = max(sinf(q3_sky.sun_elevation * (float)M_PI / 180.f), 0.1f);
        const float sky = q3_sky_share();
        const float open = min(1.f, sky + intensity * sin_e / Q3_FULL_LIGHT_UNITS);
        const float level = max(powf(open, curve) - powf(sky, curve), Q3_SUN_LEAST);
        // face on, as light - or, with the curve on the composed light, as the compiler has it
        const float units = q3_light_compose() ? intensity : level / sin_e * Q3_FULL_LIGHT_UNITS;

        if (peak > 0.f)
            VectorScale(q3_sky.sun_light, units / peak * max(0.f, cvar_pt_q3_sun_scale->value), color);
        // (with the curve on the composed light, which keeps a light's colour
        // as it is: the sun's colour is in the compiler's numbers, so as light
        // it is those through the curve)
        if (peak > 0.f && q3_light_compose())
            for (int i = 0; i < 3; i++)
                color[i] = powf(max(q3_sky.sun_light[i], 0.f) / peak, curve) * units * max(0.f, cvar_pt_q3_sun_scale->value);
    }

    // pt_q3_sun_color: another colour at the same strength (sun_light is the
    // unit-length colour x the intensity, so its length is the intensity)
    vec3_t own;
    if (q3_sun_color_override(own))
        VectorScale(own, VectorLength(color), color);

    // the sky's colour imparted on it (pt_q3_sun_sky_tint)
    if (q3_sky.has_hue) {
        const float t = clamp01(cvar_pt_q3_sun_sky_tint->value);
        for (int i = 0; i < 3; i++)
            color[i] *= 1.f + (q3_sky.sky_hue[i] - 1.f) * t;
    }

    *degrees = q3_sky.sun_degrees;
    *elevation = q3_sky.sun_elevation;

    // the time of day (pt_q3_daytime: offline, off by default) - where the sun is now,
    // and its light through the air there as a share of the map's own hour's
    if (q3_day.on) {
        for (int i = 0; i < 3; i++)
            color[i] *= q3_day.sun_mul[i];
        *degrees = q3_day.degrees;
        *elevation = q3_day.elevation;
    }
    return true;
}

// The pt_q3_sun_scale the haze's sun stays at (see vkpt_q3_sun_fog_ratio).
#define Q3_SUN_FOG_SCALE 0.1f

float vkpt_q3_sun_fog_ratio(void)
{
    q3_sky_cvars();

    const float scale = cvar_pt_q3_sun_scale->value;
    if (!q3_sky.has_sun || !cvar_pt_q3_sun->integer || scale <= 0.f)
        return 1.f;

    return Q3_SUN_FOG_SCALE / scale;
}

void vkpt_q3_sky_tint(const vec3_t avg)
{
    const float peak = max(avg[0], max(avg[1], avg[2]));

    q3_sky.has_hue = peak > 1e-3f;
    if (q3_sky.has_hue)
        VectorScale(avg, 1.f / peak, q3_sky.sky_hue);

    // the picture's average is of sRGB values: about this bright as light
    q3_sky.env_lum = powf(max(0.f, 0.299f * avg[0] + 0.587f * avg[1] + 0.114f * avg[2]), 2.2f);
    q3_sky.env_raw = max(0.f, 0.299f * avg[0] + 0.587f * avg[1] + 0.114f * avg[2]);
}

void vkpt_q3_sky_decoded(float lum)
{
    q3_sky.env_decoded = max(0.f, lum);
    q3_sky.env_decoded_peak = 0.f;
}

void vkpt_q3_sky_decoded_peak(float peak)
{
    q3_sky.env_decoded_peak = max(0.f, peak);
    VectorClear(q3_sky.env_decoded_rgb);
}

void vkpt_q3_sky_decoded_rgb(float r, float g, float b)
{
    VectorSet(q3_sky.env_decoded_rgb, max(0.f, r), max(0.f, g), max(0.f, b));
}

/* THE SKY'S LIGHT IN THE BAKE'S COLOUR (2026-12-09, pt_q3_sky_tint). The
   compiler lit a map with its sky shader's colour - the average of its editor
   picture, or whatever the mapper set when the map was compiled - which need
   not be the colour of the sky that is drawn: etl_adlernest's yards are a warm
   grey in the game under a deep blue night sky, and lit by that sky's picture
   they came out blue and a third darker. The bake still has the colour: the
   directed light of the grid's open points the sun does not reach
   (dynamiclights.c, pt_q3_outdoor_sky_rgb, in the compiler's numbers). The
   sky's light - not the sky as drawn - is tinted to it, its brightest channel
   left as bright as it was. */
bool vkpt_q3_sky_light_tint(float *out)
{
    static cvar_t *cvar_rgb, *cvar_tint;
    float want[3], have[3];

    q3_sky_cvars();
    if (!cvar_rgb) {
        cvar_rgb = Cvar_Get("pt_q3_outdoor_sky_rgb", "", 0);
        cvar_tint = Cvar_Get("pt_q3_sky_tint", "0", 0);
    }
    const float t = min(cvar_tint->value, 1.f);
    const float curve = q3_light_curve();
    if (t <= 0.f || curve <= 0.f || !q3_light_compose() || cvar_pt_q3_outdoor_match->integer < 2
        || sscanf(cvar_rgb->string, "%f %f %f", &want[0], &want[1], &want[2]) != 3)
        return false;

    const float want_peak = max(want[0], max(want[1], want[2]));
    const float have_peak = max(q3_sky.env_decoded_rgb[0], max(q3_sky.env_decoded_rgb[1], q3_sky.env_decoded_rgb[2]));
    if (want_peak <= 0.f || have_peak <= 0.f)
        return false;
    for (int i = 0; i < 3; i++) {
        // (the bake's colour is in the compiler's numbers: as light, those through the curve)
        want[i] = powf(max(want[i], 0.f) / want_peak, curve);
        have[i] = max(q3_sky.env_decoded_rgb[i] / have_peak, 0.02f);
        out[i] = 1.f + (min(want[i] / have[i], 8.f) - 1.f) * t;
    }
    // said once a map, and when it changes
    static float said[3];
    if (fabsf(said[0] - out[0]) + fabsf(said[1] - out[1]) + fabsf(said[2] - out[2]) > 0.01f) {
        VectorCopy(out, said);
        Com_Printf("Sky light: tinted %.2f %.2f %.2f, to the colour the bake had (%s)\n", out[0], out[1], out[2], cvar_rgb->string);
    }
    return true;
}

#define Q3_ENV_SHOWN  0.5f     // what env_map_sky makes of a map's sky picture (path_tracer_rgen.h)

/* ... AND FROM EVERY DIRECTION ALIKE (2026-12-09, pt_q3_sky_even; shader
   path_tracer_rgen.h env_map). out: rgb what the sky gives as light in every
   direction - the picture's average, each channel, as the sky lookup reads it,
   in the tint's colour, so open level ground has just what it had - and a,
   how far toward it (0 = the picture as it is). Only with the picture decoded
   and measured (pt_env_srgb), and the game's light taken as light. */
void vkpt_q3_sky_even(const float *tint, float *out)
{
    static cvar_t *even;

    out[0] = out[1] = out[2] = out[3] = 0.f;
    q3_sky_cvars();
    if (!even)
        even = Cvar_Get("pt_q3_sky_even", "0", 0);
    const float w = min(even->value, 1.f);
    const float peak = max(q3_sky.env_decoded_rgb[0], max(q3_sky.env_decoded_rgb[1], q3_sky.env_decoded_rgb[2]));
    if (w <= 0.f || q3_light_curve() <= 0.f || cvar_pt_env_srgb->value <= 0.f || peak <= 0.f || q3_sky.env_decoded_peak <= 0.f)
        return;
    for (int i = 0; i < 3; i++)
        out[i] = Q3_ENV_SHOWN * q3_sky.env_decoded_rgb[i] * tint[i];
    out[3] = w;
}

/*
===============================================================================

THE SKY'S OWN LIGHT (q3map_skylight), 2026-12-09

Nick, on the Enemy Territory maps: "foliage shadows are too heavy". Beside the
stock renderer every shadow was: a tree's on etl_warbell was a black blot where
the game shows a soft grey one, and fueldump's shaded snow was near black.

The game's light is baked, and its compiler lit the map with two things: the
sun (q3map_sun) and the whole sky (q3map_skylight - a dome of small suns whose
strengths add up to the amount, in the sun's units). The sky's share is large:
fueldump has a sun of 200 at 28 degrees - 94 on level ground - and a sky of 85,
about 54 on level ground. So a shadow there keeps over a third of the light.

Here the sun was the map's (pt_q3_sun_scale) but the sky's light was whatever
its picture gave at pt_sky_light_scale: for fueldump about a twentieth of the
sun. With pt_q3_skylight above 0 the sky's light is set from the amount
instead: the cube map, whatever its colours, lights level ground

    0.64 x 0.9 x amount x pt_q3_sun_scale x pt_q3_skylight

(0.64: the dome's suns are spread evenly in elevation, and the mean sine of
that is 2 / pi; 0.9: the compiler takes the sky's colour with its brightest
channel at 1, and a sky's is near white). The picture gives pi x its average
brightness x pt_env_scale, so pt_env_scale is multiplied by the ratio, held to
1/4 .. 64. The fog's sky term is left as it was (physical_sky.c).

FULL LIGHT. The game shows its baked light four times over and clips it
(r_mapOverBrightBits 2 with no overbright in the frame buffer), so a surface
is at its texture's own brightness from a light of 64 up - 64 of the sun's
units, 64 x pt_q3_sun_scale here - and darker in proportion below. Most
daylight maps are near or over it in the sun (fueldump 148, etl_ice 54) and
well under it in shadow; a night map is far under it everywhere (etl_base 6).
The two settings below are stated against it.

pt_q3_sky_match: with the sky's light turned up, how bright it LOOKS has to be
said too. The game draws a sky at its texture's own values, as bright as a wall
in full light. 1 = that: the picture's 1.0 is drawn as bright as a white
surface in a light of 64. 0 = it looks as it did before its light changed.

pt_q3_exposure: the game does not adapt to the light - a night map is dark
and stays dark - where this renderer exposes every scene to the same middle
grey, which showed radar, etl_beach and etl_base as day. Above 0, the scene
brightness the picture is exposed for is held near

    pt_q3_exposure x 18% grey in full light (0.18 x 64 x pt_q3_sun_scale / pi)

It may still adapt pt_q3_exposure_up stops toward a dark scene and
pt_q3_exposure_down toward a bright one (tm_min_luminance .. tm_max_luminance
are narrowed to that). Up is what keeps interiors visible: the game lights
those with the mapper's lamps, which are compiled away, and held exactly
(0 and 0, tried first) etl_sp_delivery's hall came out a third as bright as
the game's. 0 = adapts freely, as before.

(Tried and dropped, 2026-12-09: bringing the exposure down by the game's own
baked light at the eye, from the map's light grid - BSP_Q3LightLevel. It does
not tell night from day: etl_base reads 87 of 64 at its camera, fueldump 124.)

All are 0 by default - a Quake III map is as it was - and maps/et.cfg turns
them on for Enemy Territory's maps. Live.

===============================================================================
*/

// the light, in q3map_sun's units, from which the game shows a surface at its
// texture's own brightness (FULL LIGHT, above)
#define Q3_FULL_LIGHT 64.f

// What pt_env_scale (the sky's light) and pt_sky_brightness (how it looks) are
// multiplied by under this sky; false, and 1 and 1, when it states no sky
// light or pt_q3_skylight is 0.
bool vkpt_q3_sky_levels(float env_scale, float *light_mul, float *seen_mul)
{
    *light_mul = *seen_mul = 1.f;

    q3_sky_cvars();

    const float amount = q3_sky.sky_light * max(0.f, cvar_pt_q3_skylight->value);
    const float sun_scale = max(0.f, cvar_pt_q3_sun_scale->value);
    // (a sky whose light is all suns - radar's eleven - has no q3map_skylight:
    // with the game's light taken as light, its lesser suns are its sky light)
    const bool lit = amount > 0.f || (q3_light_curve() > 0.f && cvar_pt_q3_skylight->value > 0.f && q3_sky_share() > 0.f);
    if (!lit || sun_scale <= 0.f || q3_sky.env_lum < 1e-5f || env_scale <= 0.f)
        return false;

    // on level ground: the compiler's dome of suns shares the amount out, and
    // the mean sine of their heights is 0.67 to 0.70 (3 to 5 iterations)
    const float curve = q3_light_curve();
    const float want = (curve > 0.f)
        ? powf(q3_sky_share(), q3_light_compose() ? 1.f : curve) * Q3_FULL_LIGHT_UNITS * sun_scale   // THE GAME'S LIGHT AS LIGHT
        : 0.68f * amount * sun_scale;
    /* WHAT THE SKY PICTURE GIVES AS IT IS READ (2026-12-09). This was the
       average's 2.2 power - "about this bright as light" - but the renderer
       reads the cube undecoded, its sRGB numbers as light (global_ubo.h
       pt_env_srgb): the sky really gave average^-1.2 times more than this
       reckoned, 2.8 times on fueldump's day and 18 times on etl_base's night,
       and the night maps were lit like dusk. So: the numbers as they stand
       with pt_env_srgb 0, each pixel decoded with it on. */
    const bool decoded = cvar_pt_env_srgb->value > 0.f && q3_sky.env_decoded > 0.f;
    // (x Q3_ENV_SHOWN: the sky lookup halves a map's sky picture - path_tracer_rgen.h
    // DESATURATE_ENVIRONMENT_MAP - which this did not reckon with: every sky gave
    // half the light asked of it and was drawn at half its brightness)
    /* BY ITS BRIGHTEST CHANNEL (2026-12-09), with the game's light taken as
       light: the compiler gives a sky's light as so many units of its colour,
       the colour brought to 1 in its brightest channel - so the units are that
       channel's. This went by the picture's brightness to the eye, which for a
       grey day sky is the same thing; etl_beach's night sky is deep blue, a
       third as bright to the eye as its blue channel, and gave three times the
       light asked: its sand was lit more by the sky than by the moon. */
    const bool by_peak = decoded && q3_light_curve() > 0.f && q3_sky.env_decoded_peak > 0.f;
    const float have = M_PI * Q3_ENV_SHOWN * env_scale
        * (by_peak ? q3_sky.env_decoded_peak : decoded ? q3_sky.env_decoded : q3_sky.env_raw);
    if (have <= 0.f)
        return false;
    // (up to 4096 times: with the picture decoded a night sky is next to
    // black - etl_beach's gives 0.0001 of the 0.72 its map asks of it - and at
    // 64 times, the limit this had, such a map got a hundredth of its sky light)
    *light_mul = max(0.25f, min(4096.f, want / have));

    // as it looked, unless it is to match the light
    *seen_mul = 1.f / *light_mul;
    const float match = max(0.f, cvar_pt_q3_sky_match->value);
    // a white surface in full light, against the picture's 1.0 as it is lit now
    if (match > 0.f)
        *seen_mul = match * Q3_FULL_LIGHT * sun_scale / M_PI / (Q3_ENV_SHOWN * env_scale * *light_mul);

    // said once a map, and when it changes
    static float said_light, said_seen;
    if (fabsf(said_light - *light_mul) > 0.002f * *light_mul || fabsf(said_seen - *seen_mul) > 0.002f * *seen_mul) {
        said_light = *light_mul;
        said_seen = *seen_mul;
        Com_Printf("Sky light: q3map_skylight %.0f, the sky picture's own light %.4f of %.4f wanted: its light x %.2f, as seen x %.3f\n",
                   q3_sky.sky_light, have, want, *light_mul, *seen_mul);
        if (Cvar_VariableValue("cl_et_grid_debug") > 0.f)
            Com_Printf("  sky debug: the picture decoded %.6f %.6f %.6f, to the eye %.6f, undecoded %.4f, env scale %.3f\n",
                       q3_sky.env_decoded_rgb[0], q3_sky.env_decoded_rgb[1], q3_sky.env_decoded_rgb[2], q3_sky.env_decoded, q3_sky.env_raw, env_scale);
        if (curve > 0.f) {
            const float peak = max(q3_sky.sun_light[0], max(q3_sky.sun_light[1], q3_sky.sun_light[2]));
            const float sin_e = max(sinf(q3_sky.sun_elevation * (float)M_PI / 180.f), 0.f);
            float each_sky, each_sun;
            const bool each = q3_outdoor_each(&each_sky, &each_sun);
            Com_Printf("  as the game shows it, of full light on open level ground: the sky %.2f, the sun %.0f units at %.0f deg "
                       "= %.2f more, %.2f together (its shader: sky %.0f units, sun %.0f; %s)\n",
                       q3_sky_share(), q3_sun_units(), q3_sky.sun_elevation,
                       q3_sun_units() * sin_e / Q3_FULL_LIGHT_UNITS, min(1.f, q3_sky_share() + q3_sun_units() * sin_e / Q3_FULL_LIGHT_UNITS),
                       q3_sky_units(), peak, !each ? va("x %.2f, the bake's measure", q3_outdoor_gain())
                       : q3_outdoor_as_said ? "the bake agrees: the shader's own shares" : "each from the bake's measure");
        }
    }
    return true;
}

/* THE GAME'S FULL LIGHT AS A CEILING (2026-12-09, pt_q3_maxlight; global_ubo.h
   pt_maxlight). A lightmap holds no more than full light: under a lamp, or in
   sun and sky together, the game shows the texture as it is and no brighter.
   Traced light has no such limit - a floor under a lamp gets many times full
   light and shows far brighter than its texture - so lamps could not be made
   strong enough to light a room as the game does without burning what is near
   them. This is that clip: the diffuse light of a surface seen directly is
   held to pt_q3_maxlight x full light (64 units, in the sun's scale, as the
   light a surface sends on). 0 = no ceiling. */
float vkpt_q3_maxlight(void)
{
    q3_sky_cvars();
    return max(0.f, cvar_pt_q3_maxlight->value) * Q3_FULL_LIGHT * max(0.f, cvar_pt_q3_sun_scale->value) / M_PI;
}

// pt_q3_exposure: the scene brightness the exposure is held between, false
// when it adapts freely (0, or no Quake III sky with a sun or a sky light)
/* THE MAP'S LEAST LIGHT (bsp_q3.c THE MAP'S LEAST LIGHT). What a surface's
   diffuse light is brought up to where it has less (shader/compositing.comp,
   global_ubo.h pt_minlight): the map's "_minlight" in the sun's units, as the
   light a surface sends on (irradiance over pi), times pt_q3_minlight - 1 as
   the compiler had it, 0 none. */
static float q3_minlight_units;
static vec3_t q3_minlight_rgb = { 1.f, 1.f, 1.f };
static vec3_t q3_minlight_bytes;

/* ... IN THE COMPILER'S WHOLE NUMBERS (2026-12-18, pt_q3_minlight_bytes). The
   floor above is "_minlight" x "_color" in fractions; the compiler stored it in
   bytes, each channel cut to the whole number below (bsp_q3.c THE MAP'S LEAST
   LIGHT AS STORED), and the game shows those. Where a lightmap sits at its
   floor the fractions lifted the channels the cut had taken from: stiglitz_b1's
   13 12 10 came out as 13.14 12.6 10.44 - green and blue about 5% over the
   lightmap on two thirds of its cave (views 3 and 4) - and venice's and oasis's
   green 16 as 16.8, capuzzo's 22 as 22.5. 1 = the level and the colour from the
   stored bytes, so that a lightmap at the floor is not lifted at all; 0 = the
   fractions, as before. Live. */
static float q3_minlight_level(vec3_t rgb)
{
    if (!cvar_pt_q3_minlight_bytes)
        cvar_pt_q3_minlight_bytes = Cvar_Get("pt_q3_minlight_bytes", "0", 0);
    if (cvar_pt_q3_minlight_bytes->integer > 0 && q3_minlight_units > 0.f) {
        const float peak = max(q3_minlight_bytes[0], max(q3_minlight_bytes[1], q3_minlight_bytes[2]));

        // (a floor under 1 in every channel was stored as none)
        if (peak <= 0.f) {
            VectorSet(rgb, 1.f, 1.f, 1.f);
            return 0.f;
        }
        VectorScale(q3_minlight_bytes, 1.f / peak, rgb);
        return min(peak, 64.f);
    }
    VectorCopy(q3_minlight_rgb, rgb);
    return q3_minlight_units;
}

void vkpt_q3_minlight_color(vec4_t out)
{
    out[3] = q3_minlight_level(out) > 0.f ? 1.f : 0.f;
}

void vkpt_q3_set_minlight(float units, const vec3_t color, const vec3_t bytes)
{
    q3_minlight_units = max(0.f, units);
    VectorCopy(color, q3_minlight_rgb);
    VectorCopy(bytes, q3_minlight_bytes);
    if (q3_minlight_units > 0.f)
        Com_Printf("Enemy Territory map: least light %.0f of 255 (the worldspawn's _minlight), stored as %.0f %.0f %.0f\n",
                   q3_minlight_units, bytes[0], bytes[1], bytes[2]);
}

float vkpt_q3_minlight(void)
{
    q3_sky_cvars();
    if (!cvar_pt_q3_minlight)
        cvar_pt_q3_minlight = Cvar_Get("pt_q3_minlight", "0", 0);
    /* The game multiplies the texture by the light as the picture's numbers,
       not as light: a floor of 18 shows the texture at 18 x 4 / 255 = 0.28 of
       its numbers, which is 0.28 ^ 2.2 = 0.06 of its light. So the floor is
       that share of full light (64 units), not 18 / 64 of it - which would
       show the texture at over half. */
    // (with the curve on the composed light, the floor goes under the light before it)
    vec3_t rgb;
    const float share = powf(min(q3_minlight_level(rgb) / 64.f, 1.f), q3_light_compose() ? 1.f : q3_light_curve() > 0.f ? q3_light_curve() : 2.2f);
    return share * 64.f * max(0.f, cvar_pt_q3_minlight->value) * max(0.f, cvar_pt_q3_sun_scale->value) / M_PI;
}

/* ... AND UNDER WHAT ITS COMPILER LIT AT ITS CORNERS (pt_q3_minlight_vertex,
   global_ubo.h; bsp_q3.c "_minvertexlight"). The same floor for a world
   surface with no lightmap of its own - a face the compiler gave its corners'
   colours in place of a lightmap, a misc_model, a surface with no lightmap -
   from the map's "_minvertexlight", as pt_q3_minlight makes the one above: the
   compiler stored those corners at that, not at "_minlight" (railgun's hut 16,
   its lightmaps 22). `above`: also where it is over "_minlight" (goldrush and
   teuthonia_final, 20 over 15), else only where it is under it. `own`: the
   pt_minlight cvar's own floor, kept under it as under the one above. 0 where
   the map has no "_minlight" (no floor above to take the place of: those
   surfaces as before) or the two are one (nothing to tell apart, nothing read
   for it); otherwise above 0 - none floored at all is a hair over it, as the
   shader reads 0 as off. */
static float q3_minvertexlight_units;

void vkpt_q3_set_minvertexlight(float units)
{
    q3_minvertexlight_units = max(0.f, units);
    if (q3_minlight_units > 0.f && q3_minvertexlight_units != q3_minlight_units)
        Com_Printf("Enemy Territory map: least light %.0f of 255 where it was lit at the corners (the worldspawn's _minvertexlight)\n",
            q3_minvertexlight_units);
}

float vkpt_q3_minlight_vertex(float own, bool above)
{
    if (q3_minlight_units <= 0.f)
        return 0.f;
    const float corners = above ? q3_minvertexlight_units : min(q3_minvertexlight_units, q3_minlight_units);
    if (corners == q3_minlight_units)
        return 0.f;
    q3_sky_cvars();
    if (!cvar_pt_q3_minlight)
        cvar_pt_q3_minlight = Cvar_Get("pt_q3_minlight", "0", 0);
    // (as vkpt_q3_minlight, above, from the corners' floor)
    const float share = powf(min(corners / 64.f, 1.f), q3_light_compose() ? 1.f : q3_light_curve() > 0.f ? q3_light_curve() : 2.2f);
    const float units = share * 64.f * max(0.f, cvar_pt_q3_minlight->value) * max(0.f, cvar_pt_q3_sun_scale->value) / M_PI;
    return max(max(units, own), 1e-6f);
}

bool vkpt_q3_exposure(float *lo, float *hi)
{
    q3_sky_cvars();

    const float level = max(0.f, cvar_pt_q3_exposure->value);
    const float sun_scale = max(0.f, cvar_pt_q3_sun_scale->value);
    // (a sky whose script states no light counts where the map's light grid has it,
    // q3_sky_units: left to adapt, bremen_final was shown at twice the game's
    // brightness. With no grid either there is nothing to expose for: it adapts)
    if (level <= 0.f || sun_scale <= 0.f || (!q3_sky.has_sun && q3_sky.sky_light <= 0.f && q3_sky_units() <= 0.f))
        return false;

    const float mid = level * 0.18f * Q3_FULL_LIGHT * sun_scale / M_PI;
    *lo = mid * exp2f(-max(0.f, min(8.f, cvar_pt_q3_exposure_up->value)));
    *hi = mid * exp2f(max(0.f, min(8.f, cvar_pt_q3_exposure_down->value)));
    return true;
}

/*
===============================================================================

QUAKE III QUAD DAMAGE (TEXTURE_FLAG_Q3_QUAD)

Matt, 2026-11-17: on the Quake III maps the quad should not make the model glow
blue but wear Quake III's glowing lightning. That is its powerups/quad shader
(scripts/gfx.shader), which cgame drew as a second pass over the player model
and the gun:

    deformVertexes wave 100 sin 3 0 0 0
    { map textures/effects/quadmap2.tga; blendfunc GL_ONE GL_ONE;
      tcGen environment; tcmod rotate 30; tcmod scroll 1 .1 }

The client marks a quad entity on a Quake III map RF_Q3_QUAD, main.c gives its
model instances TEXTURE_FLAG_Q3_QUAD in place of MATERIAL_FLAG_SHELL_BLUE, and
the path tracer adds this stage as a glow on them (path_tracer_rgen.h
get_emissive_q3_quad). The stage is read from the script and goes into the UBO
like a sky cloud layer, its tcMods worked out here every frame. The deform,
which floated the pass 3 units out (half a unit on the gun), is left out: the
glow is on the model's own surface, where the blue shell was.

A "powerups/quad" entry in a .mat with a stage0_map line swaps the image, as on
any Quake III shader. pt_q3_quad_emissive (archived, live) is its brightness,
read like a material's emissive_factor: 1 = the first version's (what was
pt_q3_quad_glow 0.5), default 2 at Matt's asking (2026-11-17). It replaces
pt_q3_quad_glow, whose 0.5 was already saved in the config.

===============================================================================
*/

#define Q3_QUAD_SHADER  "powerups/quad"

static q3pstage_t q3_quad;          // num_images 0: none this map
static cvar_t *cvar_pt_q3_quad_emissive;

// the layer colour at pt_q3_quad_emissive 1
#define Q3_QUAD_EMISSIVE_UNIT   0.5f

void vkpt_q3_quad_register(bool quake3)
{
    // the last map's images are about to be freed (IMG_FreeUnused)
    memset(&q3_quad, 0, sizeof(q3_quad));

    if (!cvar_pt_q3_quad_emissive)
        cvar_pt_q3_quad_emissive = Cvar_Get("pt_q3_quad_emissive", "2", CVAR_ARCHIVE);

    if (!quake3)
        return;

    Q3Shader_Load();
    const q3shader_t *q3 = Q3Shader_Find(Q3_QUAD_SHADER);
    if (!q3) {
        Com_DPrintf("%s: no %s shader, the quad keeps its blue shell\n", __func__, Q3_QUAD_SHADER);
        return;
    }

    // its first stage with a picture: quadmap2
    for (int i = 0; i < q3->num_stages; i++) {
        const q3stage_t *st = &q3->stages[i];
        q3pstage_t *ps = &q3_quad;
        const char *path = vkpt_q3_stage_override(Q3_QUAD_SHADER, i);

        if (st->lightmap || st->white || st->video || (!st->map[0] && !path)
            || vkpt_q3_stage_off(Q3_QUAD_SHADER, i))
            continue;

        memset(ps, 0, sizeof(*ps));
        // a stage<N>_map whose file is missing: the script's image, as without it
        image_t *override = path ? load_stage_image(path, IT_SKIN, IF_REPEAT | IF_SRGB) : NULL;
        if (override) {
            ps->images[0] = override;
            ps->num_images = 1;
        } else if (st->num_frames > 1 && st->frames) {
            for (int f = 0; f < st->num_frames && f < Q3S_MAX_ANIMFRAMES; f++) {
                ps->images[f] = load_stage_image(st->frames[f], IT_SKIN, IF_REPEAT | IF_SRGB);
                ps->num_images = f + 1;
            }
        } else {
            ps->images[0] = load_stage_image(st->map, IT_SKIN, IF_REPEAT | IF_SRGB);
            ps->num_images = ps->images[0] ? 1 : 0;
        }
        if (!ps->num_images || !ps->images[0]) {
            memset(ps, 0, sizeof(*ps));
            continue;
        }

        ps->anim_freq = st->anim_freq;
        ps->rgbgen = st->rgbgen;
        VectorCopy(st->rgb_const, ps->rgb_const);
        ps->rgb_wave = st->rgb_wave;
        ps->alphagen = st->alphagen;
        ps->alpha_const = st->alpha_const;
        ps->alpha_wave = st->alpha_wave;
        ps->num_tcmods = st->num_tcmods;
        memcpy(ps->tcmods, st->tcmods, sizeof(ps->tcmods));
        return;
    }
}

bool vkpt_q3_quad_ready(void)
{
    const image_t *image = q3_quad.num_images > 0 ? q3_quad.images[0] : NULL;

    // freed under it (a renderer restart before the next registration)
    return image && image->name[0] && image->registration_sequence;
}

void vkpt_q3_quad_upload(QVKUniformBuffer_t *ubo, float time)
{
    ubo->q3_quad_active = 0;

    if (!vkpt_q3_quad_ready())
        return;

    time = fmodf(time, 86400.f);    // as vkpt_q3_upload
    const image_t *image = stage_frame(&q3_quad, time);
    if (!image || !image->name[0] || !image->registration_sequence)
        return;

    float m1[6], m2[6], turb_amp, turb_now, colour[4];
    eval_tcmods(&q3_quad, time, m1, m2, &turb_amp, &turb_now);
    affine_then(m1, m2);            // a turb between them is left out, as on the sky
    stage_colour(&q3_quad, time, colour);

    const float glow = Q3_QUAD_EMISSIVE_UNIT
        * (cvar_pt_q3_quad_emissive ? max(0.f, cvar_pt_q3_quad_emissive->value) : 2.f);

    vec4 *out = ubo->q3_quad_layer;
    put_vec4(&out[0], m1[0], m1[1], m1[2], m1[3]);
    put_uvec4(&out[1], float_bits(m1[4]), float_bits(m1[5]), (uint32_t)(image - r_images), 0);
    put_vec4(&out[2], colour[0] * glow, colour[1] * glow, colour[2] * glow, colour[3]);
    ubo->q3_quad_active = 1;
}

/* 'MAT RELOAD' AND THE STAGES' OWN IMAGES. A stage program loads its pictures
   by name (load_stage_image -> IMG_FindFile), so a rebuild finds the copy
   already in memory, and the material's own refresh (material_refresh_images)
   only looks at its seven maps. A stage texture edited in a paint program and
   saved - a frame, a glow, a stage<N>_map or stage<N>_texture_* file - was
   never read again until a restart (Matt, 11-18: "mat reload doesn't catch the
   texture stages"). The images reload in place, so the programs keep pointing
   at them; the lights' CPU copies of the pixels (light_image) are dropped so
   the glows are measured again. */
static int refresh_stage(q3pstage_t *ps)
{
    int reloaded = 0;

    for (int f = 0; f < ps->num_images && f < Q3S_MAX_ANIMFRAMES; f++)
        if (ps->images[f] && IMG_ReloadIfModified(ps->images[f]))
            reloaded++;
    for (int m = 0; m < 3; m++)
        if (ps->prop_images[m] && IMG_ReloadIfModified(ps->prop_images[m]))
            reloaded++;
    return reloaded;
}

int vkpt_q3_refresh_stage_images(void)
{
    int reloaded = 0;

    for (int i = 0; i < MAX_Q3_PROGRAMS; i++) {
        q3program_t *p = &programs[i];

        if (!p->in_use)
            continue;
        for (int s = 0; s < p->num_stages && s < Q3P_MAX_STAGES; s++)
            reloaded += refresh_stage(&p->stages[s]);
    }
    for (int i = 0; i < q3_sky.num_layers && i < Q3_SKY_MAX_LAYERS; i++)
        reloaded += refresh_stage(&q3_sky.layers[i]);
    if (q3_sky.has_sun_picture)
        reloaded += refresh_stage(&q3_sky.sun);
    reloaded += refresh_stage(&q3_quad);

    if (reloaded)
        vkpt_q3_light_cache_clear();
    return reloaded;
}
