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

#ifndef Q3SHADER_H
#define Q3SHADER_H

//
// q3shader.c -- reading Quake III Arena's scripts/*.shader
//
// Quake III describes every surface with a "shader": a short script naming the
// images it is drawn from, how they blend, how they scroll, and what the
// compiler and the game should make of it (surfaceparm sky, q3map_surfacelight
// and so on). This renderer is a path tracer, so a shader is not executed. It
// is READ for the facts a material needs - which stage is the surface colour,
// which one glows, whether it is see-through, a liquid, a sky, a light - and
// those become the defaults of the material that a .mat entry can still
// override. See material.c (q3_material_definition) and bsp_q3.c.
//

#define Q3S_MAX_STAGES      8
#define Q3S_MAX_ANIMFRAMES  8

typedef enum {
    Q3BLEND_OPAQUE,     // no blendFunc, or GL_ONE GL_ZERO
    Q3BLEND_FILTER,     // multiplies what is behind it (lightmap style)
    Q3BLEND_BLEND,      // alpha-blends over what is behind it
    Q3BLEND_ADD,        // adds light to what is behind it
    Q3BLEND_OTHER
} q3blend_t;

enum {
    Q3ALPHA_NONE,
    Q3ALPHA_GT0,        // alpha > 0 is drawn
    Q3ALPHA_LT128,      // alpha < 0.5 is drawn
    Q3ALPHA_GE128       // alpha >= 0.5 is drawn
};

enum {
    Q3CULL_FRONT,       // the default: back faces culled
    Q3CULL_BACK,
    Q3CULL_NONE         // "cull none / disable / twosided"
};

// GL blend factors, as the scripts spell them (blendFunc)
enum {
    Q3BF_NONE,
    Q3BF_ONE,
    Q3BF_ZERO,
    Q3BF_DST_COLOR,
    Q3BF_ONE_MINUS_DST_COLOR,
    Q3BF_SRC_ALPHA,
    Q3BF_ONE_MINUS_SRC_ALPHA,
    Q3BF_DST_ALPHA,
    Q3BF_ONE_MINUS_DST_ALPHA,
    Q3BF_SRC_COLOR,
    Q3BF_ONE_MINUS_SRC_COLOR,
    Q3BF_SRC_ALPHA_SATURATE
};

// waveform functions (rgbGen wave, alphaGen wave, tcMod stretch)
enum {
    Q3WAVE_NONE,
    Q3WAVE_SIN,
    Q3WAVE_TRIANGLE,
    Q3WAVE_SQUARE,
    Q3WAVE_SAWTOOTH,
    Q3WAVE_INVSAWTOOTH,
    Q3WAVE_NOISE
};

typedef struct {
    int         func;               // Q3WAVE_*
    float       base, amp, phase, freq;
} q3wave_t;

// rgbGen
enum {
    Q3RGB_DEFAULT,      // not stated: identity (identityLighting is the same here)
    Q3RGB_IDENTITY,
    Q3RGB_CONST,
    Q3RGB_WAVE,
    Q3RGB_LIGHTING,     // vertex, exactVertex, lightingDiffuse: the light itself
    Q3RGB_ONE_MINUS_LIGHTING
};

// alphaGen
enum {
    Q3ALPHAGEN_DEFAULT, // 1, or the texture's own alpha
    Q3ALPHAGEN_CONST,
    Q3ALPHAGEN_WAVE,
    Q3ALPHAGEN_ZERO,    // lightingSpecular: a fake highlight the path tracer makes for real
    Q3ALPHAGEN_VERTEX,  // the drawverts' alpha (bsp->corner_alpha): Team Arena's terrain blends
    Q3ALPHAGEN_ONE_MINUS_VERTEX
};

// tcGen
enum {
    Q3TCGEN_BASE,
    Q3TCGEN_LIGHTMAP,
    Q3TCGEN_ENVIRONMENT,
    Q3TCGEN_VECTOR
};

// tcMod, applied in the order the script lists them
enum {
    Q3TCMOD_SCROLL,     // v[0..1] units per second
    Q3TCMOD_SCALE,      // v[0..1]
    Q3TCMOD_ROTATE,     // v[0] degrees per second
    Q3TCMOD_STRETCH,    // wave
    Q3TCMOD_TRANSFORM,  // v[0..5]: m00 m01 m10 m11 t0 t1
    Q3TCMOD_TURB        // wave: base unused, amp, phase, freq
};

#define Q3S_MAX_TCMODS  4

typedef struct {
    int         type;               // Q3TCMOD_*
    float       v[6];
    q3wave_t    wave;
} q3tcmod_t;

typedef struct {
    char        map[MAX_QPATH];     // image, "$lightmap", "$whiteimage", or animMap frame 0
    int         num_frames;         // animMap frames, 0 if not animated
    char        (*frames)[MAX_QPATH];
    float       anim_freq;
    q3blend_t   blend;
    bool        lightmap;           // map $lightmap
    bool        white;              // map $whiteimage
    bool        video;              // videoMap
    bool        clamp;              // clampMap
    bool        env_map;            // tcGen environment
    bool        alpha_test;         // alphaFunc
    int         alpha_func;         // Q3ALPHA_*
    bool        detail;
    bool        rgbgen_wave;        // rgbGen wave: a flickering or pulsing layer
    bool        rgbgen_diffuse;     // rgbGen lightingDiffuse (Q3RGB_LIGHTING): lit as a model is, not by its vertices
    float       scroll[2];          // tcMod scroll, texture widths per second
    float       scale[2];           // tcMod scale
    bool        turb;               // tcMod turb
    float       rotate;             // tcMod rotate, degrees per second

    // The whole stage, for drawing it (vkpt q3stages.c) rather than reading it.
    int         src_blend, dst_blend;   // Q3BF_*, Q3BF_NONE when no blendFunc
    int         rgbgen;             // Q3RGB_*
    vec3_t      rgb_const;
    q3wave_t    rgb_wave;
    int         alphagen;           // Q3ALPHAGEN_*
    bool        rgbgen_entity;      // rgbGen entity / oneMinusEntity (kept as Q3RGB_DEFAULT): the entity's
                                    // colour, where unstated is white (tr_shader.c) - effects tell them apart
    bool        alphagen_entity;    // alphaGen entity / oneMinusEntity, likewise
    float       alpha_const;
    q3wave_t    alpha_wave;
    int         tcgen;              // Q3TCGEN_*
    int         num_tcmods;
    q3tcmod_t   tcmods[Q3S_MAX_TCMODS];
    // depthWrite, or an implicit shader's stage (the game's implicitStateBits
    // write depth, etlegacy tr_shader.c): a blended one is sorted "seeThrough" by the
    // game and gets its fog pass (vkpt q3stages.c THE GAME'S FOG PASS)
    bool        depth_write;
    // depthFunc equal: drawn only where the depth is what it writes - Enemy Territory's
    // compass map and its icons, inside the circle levelshots/automap_mask wrote
    // (client etl.c etl_2d_depth_equal)
    bool        depth_equal;
} q3stage_t;

// deformVertexes that move a surface over time, as RB_DeformTessGeometry does
// (vkpt q3deform.c draws them). normal, autosprite, text and projectionShadow
// are not kept here.
enum {
    Q3DEFORM_WAVE = 1,  // along the normal by a wave whose phase runs with x+y+z
    Q3DEFORM_BULGE,     // along the normal by a sine running along the texture's s
    Q3DEFORM_MOVE       // the whole surface along a vector by a wave
};

#define Q3S_MAX_DEFORMS 3

typedef struct {
    int         type;               // Q3DEFORM_*
    float       spread;             // wave: 1 / div, phase per unit of x+y+z
    q3wave_t    wave;               // wave, move
    float       bulge_width;        // bulge: radians per unit of s
    float       bulge_height;       // bulge: units along the normal
    float       bulge_speed;        // bulge: radians per second
    vec3_t      move;               // move: the direction and scale
} q3deform_t;

enum {
    Q3IMPLICIT_NONE,
    Q3IMPLICIT_MAP,     // opaque
    Q3IMPLICIT_MASK,    // alpha tested at 0.5, two sided
    Q3IMPLICIT_BLEND    // alpha blended, two sided
};

enum {
    Q3ETFOG_MAP,        // fogvars
    Q3ETFOG_SKY,        // skyfogvars
    Q3ETFOG_WATER,      // waterfogvars
    Q3ETFOG_COUNT
};

typedef struct {
    bool        set;
    vec3_t      color;
    float       value;
} q3etfog_t;

/*
RTX KEYWORDS FOR MAPPERS (MAPPING-RTX.md). A shader line that starts with
q3map_rtx_ says what the path tracer should make of the surface - metal, glass,
how rough, its own normal map, how bright a lamp - where the game itself and
the map compiler skip it (both skip any q3map_* line they do not know, to the
end of the line). Read from the shader itself, from scripts/<any>.rtxshader
(a texture set, every map) and from maps/<map>.rtxshader (one map), which the
game never reads; vkpt material.c applies them, within the fair-play limits.
*/
enum {
    Q3RTX_MATERIAL,
    Q3RTX_ROUGHNESS,
    Q3RTX_METALNESS,
    Q3RTX_SPECULAR,
    Q3RTX_PBR,
    Q3RTX_BASEMAP,
    Q3RTX_NORMALMAP,
    Q3RTX_ROUGHNESSMAP,
    Q3RTX_METALMAP,
    Q3RTX_GLOWMAP,
    Q3RTX_GLOW,
    Q3RTX_LIGHT,
    Q3RTX_NOLIGHT,
    Q3RTX_NOPACK,
    Q3RTX_IOR,              // v2: parsed, not used yet
    Q3RTX_THICKNESS,        // v2: parsed, not used yet
    Q3RTX_NUM_FIELDS
};

#define Q3RTX_MAX_STAGE_LINES   8

typedef struct {
    int         stage;
    char        setting[16];        // normalmap, roughnessmap, metalmap, roughness, metalness, specular, bumpscale, glow
    char        value[MAX_QPATH];
    char        where[MAX_QPATH];   // "scripts/x.shader:12"
} q3rtx_stage_t;

typedef struct q3rtx_s {
    uint32_t    set;                // 1 << Q3RTX_*
    char        material[16];       // the class: metal, stone, glass...
    float       roughness, metalness, specular, glow, ior, thickness;
    float       light;              // q3map_surfacelight units
    bool        has_light_rgb;
    vec3_t      light_rgb;          // brightest channel 1
    float       bump_scale;         // with the normal map, 1 when not stated
    char        basemap[MAX_QPATH], normalmap[MAX_QPATH], roughnessmap[MAX_QPATH];
    char        metalmap[MAX_QPATH], glowmap[MAX_QPATH];
    int         num_stage_lines;
    q3rtx_stage_t stage_lines[Q3RTX_MAX_STAGE_LINES];
    char        where[Q3RTX_NUM_FIELDS][MAX_QPATH];    // each field's file:line
} q3rtx_t;

const char *Q3Shader_RtxFieldName(int field);     // "q3map_rtx_material"...

typedef struct q3shader_s {
    char        name[MAX_QPATH];    // lower case, no extension
    char        file[MAX_QPATH];    // the script it came from, "" for an implicit shader
    int         line;               // line of the name in that script

    int         surface_flags;      // Q3_SURF_* from its surfaceparms
    int         content_flags;      // Q3_CONTENTS_* from its surfaceparms
    bool        trans;              // surfaceparm trans

    float       surface_light;      // q3map_surfacelight
    char        light_image[MAX_QPATH];
    // What the compiler (q3map2, shaders.c LoadShaderImages) took the colour of
    // that light from, for vkpt material.c THE LIGHT ITS COMPILER CAST:
    // q3map_lightRGB with its brightest channel 1, as the compiler keeps it
    // (all 0 is white); qer_editorimage, the editor's picture of the shader; and
    // the image q3map2 "deduces" from the stages - the first one a stage draws,
    // taken only while no qer_editorimage, q3map_lightimage or implicit* line
    // has come before it in the script.
    bool        has_light_rgb;
    vec3_t      light_rgb;
    char        editor_image[MAX_QPATH];
    char        light_stage_image[MAX_QPATH];

    bool        has_sun;            // q3map_sun
    vec3_t      sun_color;          // normalised
    float       sun_intensity;
    float       sun_degrees;        // 0 = from the east, 90 = from the north
    float       sun_elevation;      // 0 = horizon, 90 = straight down

    bool        sky;                // skyparms present
    char        sky_farbox[MAX_QPATH];  // "env/space1", or "" for "-"
    float       sky_cloud_height;
    char        sun_shader[MAX_QPATH];  // sunshader (Enemy Territory): the picture drawn in the sky at the sun

    int         cull;               // Q3CULL_*
    bool        portal;             // "portal" keyword (mirror or portal view)
    int         sort;               // 0 when not stated

    bool        has_fog;            // fogparms
    vec3_t      fog_color;
    float       fog_distance;

    // Enemy Territory's own (its tr_shader.c), read for one of its maps.
    // implicitMap / implicitMask / implicitBlend: the shader draws one image
    // - the one named, or the shader's own name for "-" - opaque, alpha tested
    // or alpha blended, in place of any stages (parse_shader makes that stage).
    int         implicit;           // Q3IMPLICIT_*
    char        implicit_map[MAX_QPATH];
    // q3map_sunExt's last two numbers: how wide the sun is, in degrees, and
    // how many samples the compiler took of it (0 when it was a q3map_sun)
    float       sun_deviance;
    int         sun_samples;
    // q3map_skylight "amount iterations": the light the compiler had the sky
    // itself cast, in q3map_sun's units, summed over the whole dome. Every
    // Enemy Territory sky has one, and it is a large share of the map's light
    // (fueldump: sun 200, sky 85).
    float       sky_light;
    float       sun_ground;         // every q3map_sun's light on level ground together (brightest channel x sin elevation)
    // fogvars, skyfogvars, waterfogvars "( r g b ) value": the map's fog, the
    // sky's, and under water. Kept, not drawn yet. A value above 1 is the
    // distance at which the fog is solid, anything else a density.
    q3etfog_t   et_fog[Q3ETFOG_COUNT];
    // distanceCull "<inner> <outer> <threshold>": how far off the map's
    // foliage (q3map2's, placed on the ground hundreds of times) is drawn. The
    // game draws a tuft whole out to inner, fades it to nothing at outer, and
    // drops it once the fade is under the threshold - its foliage only
    // (RB_SurfaceFoliage), never a misc_model wearing the same shader. All 0
    // when not stated or when outer is not past inner, as the game keeps it.
    // (vkpt shader/masked_test.h q3_foliage_fade)
    float       distance_cull[3];
    bool        polygon_offset;     // polygonOffset: a decal lying on a wall
    bool        no_fog;             // nofog: GL1 leaves the map's fog off it (tr_shade.c R_FogOff, no fog pass) - (fx21) etl_fx_nofog

    bool        deform_autosprite;  // autosprite / autosprite2
    bool        deform_autosprite2; // autosprite2: each quad turned round its long axis to face the eye
    bool        deform_wave;        // wave / bulge / move / normal
    int         num_deforms;        // the moving ones, in script order
    q3deform_t  deforms[Q3S_MAX_DEFORMS];

    int         num_stages;
    q3stage_t   stages[Q3S_MAX_STAGES];

    // What the stages add up to - filled in by the parser, see q3_analyze.
    int         diffuse_stage;      // the surface colour, -1 if none
    int         emissive_stage;     // the glow, -1 if none
    bool        translucent;        // the first stage blends: see-through
    bool        additive;           // ONLY glow: an additive effect surface
    bool        alpha_test;         // the colour stage has alphaFunc
    bool        no_draw;            // nothing to draw (nodraw, fog, no stages)
    bool        nomipmaps;          // nomipmaps: its pictures drawn at full detail at any distance

    // One still image that DARKENS what is behind it by its own colour
    // (blendFunc GL_ZERO GL_ONE_MINUS_SRC_COLOR): white on black in the file,
    // black where it is white on screen - Team Arena's tree branches. Drawn as
    // a black cut-out (vkpt material.c apply_q3_shader).
    bool        dark_cutout;

    // a FAKE effect the path tracer does for real, so not drawn at all: a lens
    // flare sprite or a light beam/shaft made of additive cards (q3_analyze)
    bool        fake_effect;

    // An environment-mapped chrome: an opaque tcGen environment stage first,
    // and only glows / detail / the lightmap after it. Drawn as a real mirror
    // metal (vkpt material.c).
    bool        chrome;

    // anything that moves or changes over time: tcMod, animMap, wave colours
    bool        animated;

    // its own q3map_rtx_* lines (NULL for none); Q3Shader_RtxFor adds the side files'
    q3rtx_t     *rtx;
} q3shader_t;

// Quake III's waveform tables, for evaluating a q3wave_t at a time in seconds.
float Q3Shader_EvalWave(const q3wave_t *wave, float time);

// An Enemy Territory map's see-through liquid, drawn by its own stages and not
// as the engine's water (bsp_q3.c A LIQUID BY ITS STAGES).
bool BSP_Q3_LiquidByStages(const q3shader_t *sh);
// An Enemy Territory map's liquid whose first stage is opaque and which has the
// lightmap in its stages, drawn solid by its stages as a wall is, not as the
// engine's water (bsp_q3.c A SOLID LIQUID BY ITS STAGES).
bool BSP_Q3_OpaqueLiquidByStages(const q3shader_t *sh);
bool BSP_Q3_IsEnemyTerritory(void);    // the map loaded last, of those with Quake III shaders
// One image blended by its own alpha, drawn by its stages (bsp_q3.c A SURFACE BY ITS STAGES).
bool BSP_Q3_BlendByStages(const q3shader_t *sh);
// One image that only multiplies what is behind it, alone in its shader, drawn as a
// multiply (bsp_q3.c A FILTER SHEET: fueldump's icelake_bottom).
bool BSP_Q3_FilterSheet(const q3shader_t *sh);
// A decal blended by its image's alpha, drawn by its stages (bsp_q3.c A DECAL BY ITS STAGES).
bool BSP_Q3_DecalByStages(const q3shader_t *sh);
// A decal that only darkens what is under it, drawn as a multiply (bsp_q3.c A DARKENING DECAL).
bool BSP_Q3_DarkDecal(const q3shader_t *sh);
// A cut-out the game lights by its corners' colours alone, on a surface with
// that lightmapNum (bsp_q3.c A CUT-OUT'S OWN LIGHT).
bool BSP_Q3_OwnLight(const q3shader_t *sh, int lightmapNum);

// True if a "deformVertexes move" carries the whole surface somewhere over time
// (the flying skull lamps bob this way).
bool Q3Shader_Travels(const q3shader_t *s);

// An additive glow, not a sprite, that travels with its lamp (Q3Shader_Travels):
// bot_flare2, the lamp's jets. Drawn as a q3deform model with no light polys
// (they would stay where the map put them), and never taken for a fake flare.
bool Q3Shader_IsTravellingGlow(const q3shader_t *s);

// How far the shader's move deforms have carried a surface at `time` (seconds,
// the clock vkpt q3deform.c animates with: refdef time). Wave/bulge deforms,
// which bend a surface along its normal, are not part of it.
void Q3Shader_MoveOffset(const q3deform_t *deforms, int num_deforms, float time, vec3_t out);

// Registers the q3shader_* console commands.
void Q3Shader_Init(void);

// Reads every scripts/*.shader on the search path, once. Cheap after the first
// call: it only indexes the text, and a shader is parsed when it is looked up.
// Does nothing - and Q3Shader_Find always fails - if there are no scripts.
void Q3Shader_Load(void);
// scripts on the path since Q3Shader_Load (a downloaded map's): their new
// shaders indexed, none replaced
void Q3Shader_AddNewScripts(void);
// Enemy Territory's scripts after a mod's pk3 came on the path (files.c
// FS_ETAddHomeMod, a downloaded pak): new ones indexed, and a copy of a
// script read before that differs adds its new shaders only - no stock
// shader is replaced. A shader looked up before stays as it was.
void Q3Shader_AddModScripts(void);

// Drops everything read, so the next Q3Shader_Load reads the scripts again.
void Q3Shader_Shutdown(void);
// the scripts read again at the next load; the old ones kept (not freed) for whoever holds them
void Q3Shader_Forget(void);

// True once Q3Shader_Load has found at least one script.
bool Q3Shader_Available(void);

// The shader of that name (any case, extension ignored), or NULL if no script
// defines one. An image with no script is an "implicit" shader in Quake III;
// this returns NULL for those and callers treat them as a plain opaque image.
const q3shader_t *Q3Shader_Find(const char *name);

// The RTX keywords for the surface of that name (a shader's or a plain
// texture's): the shader's own lines, then scripts/*.rtxshader over them, then
// the current map's maps/<map>.rtxshader, field by field. False when none says
// anything. Does not look at pt_rtx_keywords.
bool Q3Shader_RtxFor(const char *name, q3rtx_t *out);
// The current map's maps/<map>.rtxshader (<map> without maps/ or .bsp), read
// again; NULL or "" lets the last one go.
void Q3Shader_RtxMapChanged(const char *map);

// Quake III names images ".tga" in its scripts but ships many of them as .jpg,
// and the engine silently tried the other. Writes the path of the file that
// exists (.tga, .jpg or .png, in that order) to `out`; false if none does.
bool Q3Shader_ResolveImage(const char *path, char *out, size_t size);

#endif // Q3SHADER_H
