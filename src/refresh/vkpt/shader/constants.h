/*
Copyright (C) 2019, NVIDIA CORPORATION. All rights reserved.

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

#ifndef  _CONSTANTS_H_
#define  _CONSTANTS_H_

#define GRAD_DWN (3)

#define SHADOWMAP_SIZE 4096

#define HISTOGRAM_BINS 128

#define EMISSIVE_TRANSFORM_BIAS -0.001

#define MAX_MIRROR_ROUGHNESS 0.02

#define NUM_GLOBAL_TEXTUES 8192

#define NUM_BLUE_NOISE_TEX (128 * 4)
#define BLUE_NOISE_RES     (256)

#define NUM_LIGHT_STATS_BUFFERS 3

/* THE LIGHT STATISTICS' LAYOUT (2026-11-26) - light_lists.h says why. Each of the
   three buffers: a header of LIGHT_STATS_HEADER_WORDS(clusters) words - the cluster
   count, then where each cluster's counts start, as a word of the buffer (clusters
   + 1 of them, from bsp_mesh cluster_light_offsets) - then the counts: one slot of
   6 orientations x 2 counts (got through, shadowed) per entry of the static cluster
   light lists. Only the counts are zeroed each frame. */
#define LIGHT_STATS_HDR_CLUSTERS    0
#define LIGHT_STATS_HDR_FIRST       1
#define LIGHT_STATS_WORDS_PER_SLOT  12
#define LIGHT_STATS_HEADER_WORDS(clusters) ((((clusters) + 2 + 63) / 64) * 64)

#define PRIMARY_RAY_T_MAX 10000

/* pt_fog_q3_far_clip (global_ubo.h): the farthest the eye's ray goes to the
   game's far plane - under the largest number the half floats of
   PT_PRIMARY_DIST hold - and the depth PT_VIEW_DEPTH_A keeps for a surface
   past PRIMARY_RAY_T_MAX: a whole step of those floats (8 units there) short
   of the PRIMARY_RAY_T_MAX - 1 the sky is told by */
#define Q3_FAR_CLIP_MAX 60000.0
#define Q3_FAR_HIT_DEPTH (PRIMARY_RAY_T_MAX - 16.0)

// security cameras and portals - Quake III's, and Quake 1's teleporters (up to
// 15 on one map: mg3/dm1, mg1/mgdm2). A power of two, at most 16: the camera
// number is 4 bits of the camera UV word (primary_rays.rgen) and the slot,
// camera * 4, 6 bits of the material's light style field.
#define MAX_CAMERAS 16

#define MAX_FOG_VOLUMES 16  // the "fog" command's boxes, then a Quake III map's fog brushes (fog.c)

// HEAT HAZE (transparency.c vkpt_haze_fill_ubo, primary_rays.rgen
// bend_through_haze): the Doom 3 heat-haze quads the eye's rays are bent
// through a frame, the nearest first, each HAZE_QUAD_VEC4S vec4s of the UBO
#define MAX_HAZE_QUADS 32
#define HAZE_QUAD_VEC4S 6
// THIN TUBES (pt_thin_floor, global_ubo.h thin_tubes): the far cable segments the eye's rays look for
// (cable56: 384, was 64 - oasis' ten cables alone are 71 segments, all in view from 1500 units, and the
// farthest fell off the list; battery shows 321 at once. Each has a plane the shader tests first, so a ray
// pays one dot product for a segment it is not near; main.c pt_thin_floor_log 2 tells when a view needs more)
#define MAX_THIN_TUBES 384
// ... and the screen in THIN_TILES_X x THIN_TILES_Y tiles, each listing the segments that may reach it (cable56:
// battery's 365 far pipe and rail segments, every one tested by every ray, cost 1.5-1.8 ms of primary rays)
#define THIN_TILES_X 16
#define THIN_TILES_Y 9
#define MAX_THIN_TILE_REFS 4096
// VOLUMETRIC SMOKE (plan 11.3, pt_q3_smoke_light; global_ubo.h q3_smoke): the smoke balls that hide the
// sun, the client's heaviest cells of ET's puffs (client etl.c; inc/refresh/refresh.h has the same number)
#ifndef MAX_Q3_SMOKE
#define MAX_Q3_SMOKE 48
#endif

/* QUAKE III CODE, COMPILED IN OR OUT (spec_q3, global_ubo.h). The specialization
   constant every shader with Quake III code reads; the C side passes it with this
   id (vkpt_spec_q3_info, and the D3D12 ".spec_..._7_0" variants). */
#define SPEC_Q3_CONSTANT_ID 7
// spec_q3_program_pass (global_ubo.h): primary_rays' programs in a pass of their own
#define SPEC_Q3_PROGRAM_PASS_CONSTANT_ID 6
// spec_filter_in_numbers (global_textures.h): pt_q3_filter_in_numbers' table and decode
// compiled in or out. Vulkan only (vkpt_spec_filter_in_numbers, main.c).
#define SPEC_FILTER_IN_NUMBERS_CONSTANT_ID 8

/* QUAKE III SHADER STAGES (q3stages.c, q3_stages.glsl). A Quake III shader that
   animates or draws from several images is uploaded as a PROGRAM: a header vec4
   and Q3P_STAGE_VEC4S per stage, in LightBuffer.q3_stages, re-evaluated for the
   current time on the CPU every frame. The material table's word 9 carries the
   program's first vec4 + 1 in its top half (0 = none). */
#define MAX_Q3_STAGE_VEC4S  4096
#define Q3P_MAX_STAGES      8
#define Q3P_STAGE_VEC4S     5

/* MOTION (q3stages.c, pt_scroll_mv): a program whose picture moves this frame
   has Q3P_MOTION_VEC4S at the end, header .y vec4s after the header (0 =
   still): where last frame showed each texel, as surface coordinates
   uv' = uv + (A - I) uv + e - (A - I) row by row, then e, 0, 0. */
#define Q3P_MOTION_VEC4S    2

// header .x: stage count in the low byte, then these
#define Q3P_PROG_TRANSLUCENT    0x100   // what is behind shows through: alpha comes from the program
#define Q3P_PROG_IMPLICIT_LIT   0x200   // no lightmap stage: the colour stages are lit anyway
#define Q3P_PROG_SHINE          0x400   // pt_q3_env_shine: reflection-map stages make the surface glossy instead of drawing
#define Q3P_PROG_SHINE_METAL    0x800   // ... and metal (metalsteps, or a metal word in the shader's or its reflection map's name)
#define Q3P_PROG_SELF_LIT       0x1000  // q3map_surfacelight, but every stage is multiplied by the light: it emits its fully lit colour (q3stages.c program_emits)
#define Q3P_PROG_GLOW           0x2000  // a stage is Q3P_STAGE_GLOW
#define Q3P_PROG_PROPS          0x4000  // .mat stage<N>_* settings: Q3P_PROP_VEC4S per stage follow the stages
#define Q3P_PROG_STAGE_EMIT     0x8000  // a stage<N>_emissive_factor: half float in the top of a stage's word 1
#define Q3P_PROG_ADDED_ENV      0x10000 // a reflection map added as the game adds it (map_et_env_added), the program's only glow: kept whole under pt_q3_env_added_whole
#define Q3P_PROG_BLEND_IN_NUMBERS 0x20000 // opaque, no glow, no reflection map, a picture blended by its alpha before a $lightmap filter: blended in numbers under pt_q3_blend_in_numbers
#define Q3P_PROG_SEE_THROUGH    0x40000 // see-through, its first stage writes depth: the game sorts it seeThrough and lays its fog pass over it (q3stages.c THE GAME'S FOG PASS, pt_fog_q3_see_through)
#define Q3P_PROG_GLOW_IN_NUMBERS 0x80000 // see-through, no stage lit, a picture added over its layers: its glow put together in numbers under pt_q3_glow_in_numbers (q3stages.c)
#define Q3P_PROG_COVER_IN_NUMBERS 0x100000 // see-through, no glow, no reflection map, a picture blended by its alpha before a $lightmap filter: blended in numbers where the layers before it hide what is behind, under pt_q3_cover_in_numbers
#define Q3P_PROG_COVERED_GLOW   0x200000 // see-through by its shader, but a stage covers all before it and the stages from there on light nothing: its glow put together in numbers, whole, under pt_q3_covered_glow_in_numbers (q3stages.c)
#define Q3P_PROG_BRIGHTEN_IN_NUMBERS 0x400000 // opaque, no glow, no reflection map, a picture that brightens what is under it (GL_DST_COLOR GL_ONE) before a $lightmap filter: put together in numbers under pt_q3_brighten_in_numbers

/* A stage's own surface (q3stages.h STAGE SETTINGS, q3_stages.glsl): two vec4s
   per stage after all the stages - .x roughness | metallic map << 16 and .y
   normal map | Q3P_PROP_* << 16 (image indices, 0 = none), then roughness_override,
   metalness_factor, specular_factor, bump_scale. */
#define Q3P_PROP_VEC4S          2
#define Q3P_PROP_ROUGH          0x0001  // roughness_override: the roughness, or a floor under the map
#define Q3P_PROP_METAL          0x0002  // metalness_factor: the metalness, or what scales the map
#define Q3P_PROP_SPEC           0x0004  // specular_factor
#define Q3P_PROP_BUMP           0x0008  // bump_scale of its normal map
#define Q3P_PROP_ROUGH_MAP      0x0010  // texture_roughness
#define Q3P_PROP_METAL_MAP      0x0020  // texture_metallic
#define Q3P_PROP_NORMAL_MAP     0x0040  // texture_normals

/* pt_q3_env_shine 1 (never on a see-through program, where the reflection map
   is the effect itself). The values live on the MATERIAL - material.c's
   apply_q3_shader starts them here unless the .mat entry sets its own, and
   'mat print' shows them:
   - a METAL shader: roughness_override Q3_SHINE_ROUGHNESS_METAL and
     metalness_factor Q3_SHINE_METALLIC, flat over the whole surface;
   - any other: roughness_override Q3_SHINE_ROUGHNESS, only where its reflection
     map showed (the share of the colour it made, doubled, up to 1);
   - both: specular_factor 1.
   A metal's reflection map stands in at its own hue with Q3_SHINE_METAL_F0
   luminance - the reflectance of a bright steel - where the surface is made of
   it; one added on top (dst ONE) keeps its own average, as Quake III added. */
#define Q3_SHINE_ROUGHNESS_METAL        0.2
#define Q3_SHINE_METALLIC               0.9
#define Q3_SHINE_ROUGHNESS              0.08
#define Q3_SHINE_METAL_F0               0.6

// stage word 0, top 16 bits
#define Q3P_STAGE_LIGHTMAP      0x0001  // $lightmap: the light itself, L
#define Q3P_STAGE_WHITE         0x0002  // $whiteimage
#define Q3P_STAGE_ENV           0x0004  // tcGen environment
#define Q3P_STAGE_CLAMP         0x0008  // clampMap
#define Q3P_STAGE_LIT           0x0010  // multiplied by L (rgbGen vertex/lightingDiffuse, or implicit)
#define Q3P_STAGE_ONE_MINUS_LIT 0x0020  // multiplied by 1 - L (rgbGen oneMinusVertex)
#define Q3P_STAGE_TURB          0x0040  // tcMod turb between the two matrices
#define Q3P_STAGE_NO_IMAGE      0x0080  // the image did not load: the stage is skipped
#define Q3P_STAGE_HIGHLIGHT     0x0100  // a reflection map added after the light: never drawn; marks gloss under Q3P_PROG_SHINE
#define Q3P_STAGE_ENV_EFFECT    0x0200  // a reflection map that scrolls or spins: an effect, drawn as it is even under Q3P_PROG_SHINE
#define Q3P_STAGE_GLOW          0x0400  // the .mat entry's texture_emissive is this stage's image: what shows of it, fully lit, is emitted too
#define Q3P_STAGE_VERTEX_ALPHA  0x0800  // alphaGen vertex: alpha x the map's vertex alpha at the hit (q3_vertex_alpha)
#define Q3P_STAGE_ONE_MINUS_VERTEX_ALPHA 0x1000 // alphaGen oneMinusVertex
#define Q3P_STAGE_CORNER_LIGHT  0x2000  // LIT, but where the hit carries a pane's own light (q3_corner_light): its image x that, unlit
#define Q3P_STAGE_PACK_TWICE    0x4000  // its picture is the 2x pack's copy, twice the game's own (q3stages.c stage_image_twice): pt_q3_stretched_pack_mip

// stage word 1: source factor, destination factor (Q3BF_* in q3shader.h), alpha
// test; top 16 bits stage<N>_emissive_factor as a half float (0 = none)
#define Q3P_BF_NONE                 0
#define Q3P_BF_ONE                  1
#define Q3P_BF_ZERO                 2
#define Q3P_BF_DST_COLOR            3
#define Q3P_BF_ONE_MINUS_DST_COLOR  4
#define Q3P_BF_SRC_ALPHA            5
#define Q3P_BF_ONE_MINUS_SRC_ALPHA  6
#define Q3P_BF_DST_ALPHA            7
#define Q3P_BF_ONE_MINUS_DST_ALPHA  8
#define Q3P_BF_SRC_COLOR            9
#define Q3P_BF_ONE_MINUS_SRC_COLOR  10
#define Q3P_BF_SRC_ALPHA_SATURATE   11

/* THE CORNER CHANNEL (bsp_mesh.c create_poly corner_fade, Triangle.custom_w):
   one half float at each corner of a world or brush-model triangle, blended
   across it as any vertex value is. Its range says what it holds - one kind
   to a face, so the blend never mixes two:
     0 .. 1     1 - the map's vertex alpha (alphaGen vertex: Team Arena's
                terrain), and 0 on every other face
     -1 .. 0    an Enemy Territory decal's share of the light under it, - 1
                (bsp_q3.c A DECAL'S OWN LIGHT)
     2 .. 3     an Enemy Territory pane's own light L as the game shows it,
                0..1, held as Q3_CORNER_PANE + L (bsp_q3.c A PANE BY THE GAME'S
                CORNER LIGHT; q3_stages.glsl q3_corner_pane_light)
   Below -1.5 is left for the own light of what else the game lights at its
   corners alone - vertex-lit cut-outs, the tufts of foliage - which compose
   reads back through the visibility buffer: a pane is see-through, and its
   light belongs to what the pane itself shows, so it stays out of their way
   up here. Half a unit or more between each two, so that half floats (steps
   of a 512th from 2 to 4, finer than the byte the light was kept in) never
   carry one into the next. A face q3deform.c moves keeps that own light, and
   nothing else of the channel, on its model's triangles, where the same half
   is spare beside the motion (vertex_buffer.c, instance_geometry.comp). */
#define Q3_CORNER_PANE          2.0     // a pane's light L is held as this + L
#define Q3_CORNER_PANE_MIN      1.5     // ... at or above this

/* QUAKE III SKY CLOUD LAYERS (q3stages.c vkpt_q3_sky_upload, q3_sky.glsl): the
   sky shader's cloud stages, in global_ubo.q3_sky_layers, Q3_SKY_LAYER_VEC4S
   each - the tcMod transform a b c d; e f, image index, blend factors; colour. */
#define Q3_SKY_MAX_LAYERS   4
#define Q3_SKY_LAYER_VEC4S  3
// in a layer's blend word: its image is read decoded (sRGB) - see q3_cloud_thickness
#define Q3_SKY_LAYER_SRGB   0x100

#define AA_MODE_OFF 0
#define AA_MODE_TAA 1
#define AA_MODE_UPSCALE 2
#define AA_MODE_DLSS 3

// Scaling factors for lighting components when they are stored in textures.
// FP16 and RGBE textures have very limited range, and these factors help bring the signal within that range.
#define STORAGE_SCALE_LF 1024
#define STORAGE_SCALE_HF 32
#define STORAGE_SCALE_SPEC 32
#define STORAGE_SCALE_HDR 128

#define MATERIAL_KIND_MASK           0xf0000000
#define MATERIAL_KIND_INVALID        0x00000000
#define MATERIAL_KIND_REGULAR        0x10000000
#define MATERIAL_KIND_CHROME         0x20000000
#define MATERIAL_KIND_WATER          0x30000000
#define MATERIAL_KIND_LAVA           0x40000000
#define MATERIAL_KIND_SLIME          0x50000000
#define MATERIAL_KIND_GLASS          0x60000000
#define MATERIAL_KIND_SKY            0x70000000
#define MATERIAL_KIND_INVISIBLE      0x80000000
#define MATERIAL_KIND_EXPLOSION      0x90000000
#define MATERIAL_KIND_TRANSPARENT    0xa0000000 // Transparent walls. Have a distortion effect applied.
#define MATERIAL_KIND_SCREEN         0xb0000000
#define MATERIAL_KIND_CAMERA         0xc0000000
#define MATERIAL_KIND_CHROME_MODEL   0xd0000000
#define MATERIAL_KIND_TRANSP_MODEL   0xe0000000 // Transparent models. No distortion, just "see through".
// Blood droplets drawn as sphere geometry (cl_blood_spheres). The LAST free
// value in the 4-bit kind field. Deliberately NOT in IS_REFLECT_REFRACT_KIND:
// blood is a glossy DIELECTRIC, not a mirror, so it wants the ordinary shading
// path at a low roughness, not a second traced ray. get_material() intercepts it
// before any texture lookup - these primitives carry no albedo texture and no
// meaningful UVs, only a per-droplet colour packed into the UV slots.
#define MATERIAL_KIND_BLOOD          0xf0000000

#define MATERIAL_FLAG_LIGHT          0x08000000
// Marks a WATER/SLIME material as a CLOSED SHAPE rather than a flat brush face,
// and sends all of it down the force-field path in primary_rays.rgen and
// reflect_refract.rgen instead of only the part facing sideways.
//
// Those shaders treat a near-vertical water surface as a force field and render
// it as GLASS.  That matters for more than naming: the glass refraction branch
// does `throughput *= primary_base_color`, so a force field SHOWS ITS OWN
// TEXTURE tinting what is behind it, while plain water only refracts and never
// multiplies by the albedo.
//
// The normal test is meaningless on a sphere - it passes through every
// orientation - so without this only the narrow band where |n.z| < 0.1 came out
// glass, and the model wore a hard stripe round its equator where the textured
// band met the untextured caps.  Set from a .mat with `curved_water 1`.
#define MATERIAL_FLAG_CURVED_WATER   0x04000000
// Marks rogue's plasma / heat beam (models/proj/beam, MCLASS_PLAYER_BEAM).
//
// CL_AddPlayerBeams starts the beam AT the muzzle, so its first 32-unit segment
// begins ~7 units from the eye and physically intersects the view weapon. A path
// tracer keeps the nearest hit, so the beam painted a bright cone across the gun.
// The GL renderer never had this problem - it draws RF_DEPTHHACK weapons with a
// crunched depth range, so the gun always wins, which is what the rerelease
// shows. primary_rays.rgen uses this flag to reproduce that for the beam alone.
//
// RECLAIMED 2026-09-10 from MATERIAL_FLAG_HANDEDNESS, whose note here already
// named it "the next bit to reclaim": nothing had read handedness since
// path_tracer_rgen.h started deriving it per triangle from the UV winding, and
// its three dead CPU write sites (bsp_mesh.c x2, main.c) went with this change.
// A flag bit was the only room left - the 4-bit kind field is full, since
// MATERIAL_KIND_BLOOD took its last value.
#define MATERIAL_FLAG_PLAYER_BEAM    0x02000000

// [Q2RTX] IN THE EFFECTS TLAS ONLY, these two bits mean something else.
//
// Explosions and muzzle flashes live in the effects TLAS and never in the
// geometry TLAS; beams and models live in the geometry TLAS and never in the
// effects one. The two sets can therefore never collide, so the bits above are
// reused here rather than spending the last of the material word:
//
//   MATERIAL_FLAG_PLAYER_BEAM  -> this effect is FIRST PERSON ONLY
//   MATERIAL_FLAG_WEAPON       -> this effect is REFLECTION ONLY
//
// pt_logic_explosion drops whichever does not belong to the ray being traced.
#define MATERIAL_FLAG_FX_FIRST_PERSON   MATERIAL_FLAG_PLAYER_BEAM
#define MATERIAL_FLAG_FX_REFLECTION     MATERIAL_FLAG_WEAPON
#define MATERIAL_FLAG_WEAPON         0x01000000
#define MATERIAL_FLAG_WARP           0x00800000
#define MATERIAL_FLAG_FLOWING        0x00400000
#define MATERIAL_FLAG_DOUBLE_SIDED   0x00200000
#define MATERIAL_FLAG_SHELL_RED      0x00100000
#define MATERIAL_FLAG_SHELL_GREEN    0x00080000
#define MATERIAL_FLAG_SHELL_BLUE     0x00040000

// Per-primitive texture flags, stored in VboPrimitive::texture_flags.
//
// These mirror the rerelease's SURF_N64_SCROLL_* surface flags.  They cannot
// live in material_id the way MATERIAL_FLAG_FLOWING does, for two reasons:
// they are a property of the BSP face rather than of the texture (the same
// material scrolls on one face and sits still on another), and material_id has
// exactly one spare bit left while these need three.
#define TEXTURE_FLAG_SCROLL_X        0x00000001
#define TEXTURE_FLAG_SCROLL_Y        0x00000002
#define TEXTURE_FLAG_SCROLL_FLIP     0x00000004

// Doubles the SURF_FLOWING scroll rate on one face. Set only on the fire over
// the MGU drop pod windows (see bsp_mesh.c), which reads as a crawl at 1.6.
#define TEXTURE_FLAG_FAST_FLOW       0x00000008

// Quake III's quad damage look on a model (q3stages.c "QUAKE III QUAD DAMAGE"):
// its powerups/quad stage glows over the surface in place of the blue shell
// (path_tracer_rgen.h get_emissive_q3_quad). Per ENTITY, so it comes from the
// model instance (ModelInstance.texture_flags), never from the mesh - and the
// material word has no bit left for it.
#define TEXTURE_FLAG_Q3_QUAD         0x00000010

// The invisibility powerup (RF_CLOAK, client entities.c): the player is kind
// WATER (main.c compute_mesh_material_flags), and this keeps ALL of it water.
// Plain WATER turns its sideways-facing faces into force-field glass tinted by
// the skin (primary_rays.rgen / reflect_refract.rgen), which on a body is a
// dark band round the middle; the cloak should only bend what is behind it.
// Per entity, from ModelInstance.texture_flags, as TEXTURE_FLAG_Q3_QUAD.
#define TEXTURE_FLAG_CLOAK           0x00000020

// A QUAKE III OR ENEMY TERRITORY FACE WITH A LIGHTMAP OF ITS OWN (bsp_q3.c WHICH
// FACES HAVE A LIGHTMAP OF THEIR OWN, bsp_mesh.c create_poly), per face of the
// world and brush models: one shader can be on faces with a lightmap and on
// faces the compiler lit at their corners. Seen through 'lightfilter' water such
// a face keeps its light (pt_q3_lightfilter; path_tracer_rgen.h
// q3_lightfilter_reached). Never on a model the game draws. Bit 27: free on
// every face, the Doom 3 eye's bits below stop at 23.
#define TEXTURE_FLAG_Q3_LIGHTMAP     0x08000000

// A DOOM 3 EYE ("deform eyeBall", models.c d3_eyeball_texcoords), per face of a
// skinned model: instance_geometry.comp lays the iris on each frame from the
// posed eye, as Doom 3's R_EyeballDeform did. An eyeball face carries the
// offsets of its turning-point and looking-at triangles (signed, in faces, bits
// 8-15 and 16-23); those two MARKER faces are not drawn, and the turning
// point's first texture coordinate holds the stage's centerScale.
#define TEXTURE_FLAG_D3_EYE          0x00000040
#define TEXTURE_FLAG_D3_EYE_MARKER   0x00000080
#define TEXTURE_FLAG_D3_EYE_BITS     0x00ffffc0

// A DOOM 3 LIGHT'S FIXTURE (bsp_d3.c light_pass, mface_t.d3light; LIVE LIGHTS),
// per face of a Doom 3 map's world and brush models: it glows as its light is
// lit now, LightBuffer.d3_lights[index] - rgb against the light's _color,
// which the client reads from the engine every frame (refdef_t.d3_lights).
// The index is in bits 8-18; only a skinned model's eye uses those bits
// otherwise (TEXTURE_FLAG_D3_EYE_BITS), never on the same face.
#define TEXTURE_FLAG_D3_LIGHT        0x80000000
#define TEXTURE_FLAG_D3_LIGHT_SHIFT  8
// ... the index is an entity's colour (entity_t.d3_tint), for its "colored"
// glows only (MATERIAL_W13_D3_COLORED): a model the game draws, from its
// instance (ModelInstance.texture_flags), never over a face's own light
#define TEXTURE_FLAG_D3_TINT         0x40000000
#define TEXTURE_FLAG_D3_LIGHT_BITS   (TEXTURE_FLAG_D3_LIGHT | TEXTURE_FLAG_D3_TINT | ((MAX_D3_LIGHTS - 1) << TEXTURE_FLAG_D3_LIGHT_SHIFT))
#define MAX_D3_LIGHTS                2048       // bsp.h BSP_D3_MAX_LIVE_LIGHTS

// AN ENEMY TERRITORY FOLIAGE TUFT (bsp_q3.c build_foliage, mface_t.q3_foliage;
// bsp_mesh.c create_poly): one of the map's foliage meshes, placed on the
// ground, which the game fades and drops with distance by its shader's
// distanceCull (shader/masked_test.h q3_foliage_fade). Nothing else is culled
// by it: etl_braundorf's trees and etl_frostbite's weeds are misc_models
// wearing such shaders. Per face - a material is the same on both - so here
// and not in material_id. Bits 25-26 are the low two bits of the place's
// number, which push every other tuft a little farther, as the game's do; a
// moving foliage shader's model (q3deform.c) has the flag on its instance
// alone, without them. Bits 24-26 are free on every face: the Doom 3 eye's
// bits stop at 23, its light's at 18.
#define TEXTURE_FLAG_ET_FOLIAGE              0x01000000
#define TEXTURE_FLAG_ET_FOLIAGE_SPREAD_SHIFT 25

// Scroll rate in texture widths per second, for the N64 scroll flags above.
// Matches GL_ScrollSpeed() in the rerelease-derived q2repro renderer, which
// uses 1.6 for plain SURF_FLOWING, 0.5 for SURF_FLOWING on a warped surface,
// and this value whenever either N64 scroll axis is set.
#define TEXTURE_N64_SCROLL_SPEED     0.78125

#define MATERIAL_LIGHT_STYLE_MASK    0x0003f000
#define MATERIAL_LIGHT_STYLE_SHIFT   12
#define MATERIAL_INDEX_MASK          0x00000fff

// word 13 of a material's row in the material table (vertex_buffer.c): a
// picture redrawn in place where nothing moves - a Doom 3 GUI screen - which
// asks DLSS-RR to trust the current frame (primary_rays.rgen)
#define MATERIAL_W13_LIVE_PICTURE    0x00010000
// bit 17: a Doom 3 decal that multiplies what is under it (stains, an eye's
// iris): the camera ray goes through it and multiplies the albedo of what it
// reaches (primary_rays.rgen skip_multiply_decals, pt_d3_decal_multiply)
#define MATERIAL_W13_MULTIPLY_DECAL  0x00020000
// bit 18: a Doom 3 material that casts no shadow ("noshadows": decals, glows).
// As kind TRANSPARENT, the shadow rays that cross it (trace_caustic_ray) go on
// at full strength (pt_d3_no_shadow)
#define MATERIAL_W13_NO_SHADOW       0x00040000
// word 13: a Doom 3 glow its entity colours ("colored", parm0-2), which an
// engine-drawn model's instance tints (TEXTURE_FLAG_D3_TINT)
#define MATERIAL_W13_D3_COLORED      0x00080000
// bit 20: a multiply decal with a surface of its own (material.c
// MAT_DecalHasSurface): its roughness, metallic, specular and normal go over
// the floor's where it covers it (primary_rays.rgen skip_multiply_decals,
// pt_d3_decal_surface)
#define MATERIAL_W13_DECAL_SURFACE   0x00100000
// bit 21: a Doom 3 decal that is only a see-through glow (material.c
// decal_glow: a pentagram seen in its spectrum's light) - the camera ray goes
// on through it as through a multiply decal, and its glow is added to the
// surface it lies on (primary_rays.rgen skip_multiply_decals, pt_d3_decal_glow)
#define MATERIAL_W13_DECAL_GLOW      0x00200000
// bit 22: a cut-out whose mask is read at full detail at any distance, as its
// shader's "nomipmaps" asks (material.c A LATTICE AT ANY DISTANCE; masked_test.h)
#define MATERIAL_W13_MASK_FULL_DETAIL 0x00400000
// bit 23: an Enemy Territory see-through face whose shader says "surfaceparm
// lightfilter" - water the compiler lit what is under it through (material.c
// light_filter; path_tracer_rgen.h q3_lightfilter_through, pt_q3_lightfilter)
#define MATERIAL_W13_LIGHTFILTER     0x00800000
// bit 24: a hand-tuned surface (material.c tuned_shine, baseq2/maps/et/<map>.mat):
// offline its shine is held to pt_q3_tuned_shine of its light, not to the map's
// pt_q3_shine_most (q3_compose.glsl q3_shine_cap)
#define MATERIAL_W13_TUNED_SHINE     0x01000000
// bit 25: an Enemy Territory water face, whatever kind its drawing made it
// (material.c et_water): the sun's ripples on what lies under it
// (path_tracer_rgen.h q3_caustics, pt_q3_caustics)
#define MATERIAL_W13_ET_WATER        0x02000000
// bits 26-28: an Enemy Territory surface whose colour is grass or moss (material.c
// GRASS AND MOSS): its first layer, the second one the map's vertex alpha blends over
// it, and whether there is such a second one (wet.glsl wet_grass_share)
#define MATERIAL_W13_GRASS_FIRST     0x04000000
#define MATERIAL_W13_GRASS_SECOND    0x08000000
#define MATERIAL_W13_TWO_LAYERS      0x10000000
// ... which the G-buffer carries in bit 2 of a non-metal's stored metallic (4 of
// 255, beside the wet code's bits 0-1: wet.glsl WET IN THE METALLIC)
#define Q3_TUNED_SHINE_METALLIC_BIT  4u
// ... read back: a non-metal's stored metallic with that bit (only while
// global_ubo.pt_q3_tuned_shine is above 0 - offline - is it ever written)
#define Q3_TUNED_SHINE_IN(metallic) ((metallic) < 0.5 && (uint(round((metallic) * 255.0)) & Q3_TUNED_SHINE_METALLIC_BIT) != 0u)

// ModelInstance.instance_pad0 (vkpt main.c q3_model_light_instance): this is an
// Enemy Territory model with the game's own light for it (client etl.c
// etl_model_light), shares of full light as unorm16 pairs - instance_pad1
// ambient r g, instance_pad2 ambient b and directed r, melt_z0's bits directed
// g b - and melt_height's bits the way it comes from, three snorm10. Bits 30-31
// are Doom 3's burn, 0-15 its picture, which use those fields; the two are
// never on one instance. Read in asvgf_atrous.comp.
#define Q3_MODEL_LIGHT_FLAG          0x20000000u
// ... and it is not the most this one shows: the game draws its shader without
// any light (material.h q3_unlit: etl_beach's planes, "rgbGen identity")
#define Q3_MODEL_LIGHT_NO_MOST       0x10000000u
// ... and its triangles keep the glow scale they were staged with (vkpt
// vertex_buffer.c A MODEL'S GLOW AS BRIGHT AS THE MAP'S OWN COPY OF IT,
// pt_q3_model_glow_whole), where a static model's are otherwise drawn at 1
#define Q3_MODEL_GLOW_WHOLE          0x08000000u

// AN ENEMY TERRITORY CUT-OUT'S OWN LIGHT (common bsp_q3.c, vkpt bsp_mesh.c
// create_poly, q3_compose.glsl q3_own_light_at): the spare half of a world
// face's corner (Triangle.custom_w) - or of its model's, where q3deform.c moves
// it (THE CORNERS' OWN LIGHT there) - holds the light the game shows at that
// corner, 0..1 of full light by its brightest channel, as Q3_OWN_LIGHT_BASE
// minus it - from -2 for none to -3 for full. That is below the half's every
// other use: 0..1 is 1 - the corner's alpha (alphaGen vertex), -1..0 a decal's
// share of the light under it (bsp_q3.c A DECAL'S OWN LIGHT). A face has it at
// all its corners or at none, so blended across a triangle it stays in its
// range, and whatever is at or under Q3_OWN_LIGHT_BELOW is one.
#define Q3_OWN_LIGHT_BASE            (-2.0)
#define Q3_OWN_LIGHT_BELOW           (-1.5)

#define CHECKERBOARD_FLAG_PRIMARY    1
#define CHECKERBOARD_FLAG_REFLECTION 2
#define CHECKERBOARD_FLAG_REFRACTION 4

// Combines the PRIMARY, REFLECTION, REFRACTION fields
#define CHECKERBOARD_FLAG_FIELD_MASK 7 
// Not really a checkerboard flag, but it's stored in the same channel.
// Signals that the surface is a first-person weapon.
#define CHECKERBOARD_FLAG_WEAPON     8
// Also not a checkerboard flag. Signals that reflect_refract.rgen replaced this
// pixel's shading surface with the reflected one but deliberately kept the primary
// surface's motion vector and depth (MATERIAL_KIND_CHROME_MODEL). The DLSS-RR guide
// buffers must then describe the mirror itself, not what it reflects.
#define CHECKERBOARD_FLAG_MIRROR_MODEL 16
// Also not a checkerboard flag. The split at this pixel was GLASS, not water or slime.
// pt_dlss_guide_field needs to tell them apart, and the material kind cannot be
// recovered downstream - reflect_refract.rgen has replaced the shading surface by then.
#define CHECKERBOARD_FLAG_GLASS      32
// Also not a checkerboard flag. The path from the camera to this pixel's surface has
// already been folded by something other than a straight-through refraction - a mirror
// reflection, a chrome model, a security camera, total internal reflection. Once that
// has happened, the "apparent position" motion vector in reflect_refract.rgen is no
// longer meaningful: it is a FIRST-ORDER construction that projects the hit position
// straight to the screen, and after a fold the pixel does not see that point there.
// Set at the bounce that folds the path, carried through every later bounce.
#define CHECKERBOARD_FLAG_MIRRORED   64

// Also not a checkerboard flag. A PER-MATERIAL override of pt_dlss_guide_field,
// carried from reflect_refract.rgen (which is the last place the material is
// known) to the combine pass (which is where the guide buffers are chosen).
//
// pt_dlss_guide_field is a single global answer to a question that is really
// per-surface: does this pane of glass read as a MIRROR, whose reflection is
// the thing you look at, or as a WINDOW, which you look through? Mode 3 answers
// "mirror" for all glass, which is right for most of it and wrong for a clear
// window - RR is then told the pixel is the reflected surface while the colour
// is mostly the room behind, and it filters the view through the glass into
// mush. Nothing downstream can tell the two apart, so the material says which.
//
// GUIDE_SET means the material stated a value; the three bits above it hold it,
// using the same 0..5 numbering as the cvar so both feed one branch.
//
// These flags travel in the ALPHA OF AN rgba16f IMAGE (IMG_PT_VIEW_DIRECTION, then
// IMG_ASVGF_COLOR), and half floats represent integers exactly only up to 2048. Every
// bit below now sums to 2047, so the word is full: a further flag needs a different
// home, not bit 11.
#define CHECKERBOARD_FLAG_GUIDE_SET   128
#define CHECKERBOARD_FLAG_GUIDE_SHIFT 8
#define CHECKERBOARD_FLAG_GUIDE_MASK  1792  /* bits 8-10 */

// pt_dlss_blood_guides: the bias primary_rays.rgen puts on a translucent blood splat's
// alpha in the alpha of IMG_PT_REFLECTED_ALBEDO, field 0. Glass and water park
// 1 + Fresnel weight (1..2) in the same channel, so 3 + alpha (3..4) marks the pixel as
// a BLOOD split by itself. The combine pass used to recognise blood by field 0's
// material in IMG_PT_SHADING_POSITION, but with pt_num_bounce_rays > 1
// indirect_lighting.rgen overwrites that image with each bounce's hit for the next
// bounce, so the test never passed and RR got the floor's guides under every splat.
#define REFLECTED_ALBEDO_BLOOD_BIAS 3.0

// pt_q3_split_in_numbers: the same channel holds a see-through Quake III layer's alpha
// below zero, -(2 + alpha), -3..-2. Every test on it reads from 1 up (the Fresnel weight
// at 1..2, blood at 3..4) and the per-frame clear is 0, so to all of them such a pixel
// is one with nothing recorded, as it was: its guides do not change. rgba16f resolves
// steps of 1/512 there.
#define REFLECTED_ALBEDO_Q3_SPLIT_BIAS 2.0

// pt_q3_pane_in_numbers: ... and a pane by the game's corner light further down,
// -(4 + alpha), -5..-4, so that the combine pass tells the two apart (the layers' range
// ends at -3, the panes' starts at -4; -3.5 is the line between). Steps of 1/256 there.
#define REFLECTED_ALBEDO_Q3_PANE_BIAS 4.0

// pt_fog_q3_see_through: ... and such a pane whose program is Q3P_PROG_SEE_THROUGH
// further down still, -(6 + alpha), -7..-6 (the panes' range ends at -5; -5.5 is the
// line), still read as a pane's alpha. Steps of 1/256 there too. Parked only with
// the cvar on.
#define REFLECTED_ALBEDO_Q3_SEE_THROUGH_BIAS 6.0

// DLSS_RESPONSIVITY between primary_rays.rgen and checkerboard_interleave.comp (DLSS
// split fields only). primary_rays writes field 0's PRIMARY surface verdict there:
// the responsivity it wants (0..1, pt_dlss_animated_responsive), plus this bias when
// the primary surface is a security-camera screen. The combine pass needs to know that
// (pt_dlss_camera_mv) and by then reflect_refract.rgen has replaced every G-buffer
// trace of it with what the camera sees. The combine strips the bias before RR reads
// the image. R16F: 2..3 still resolves steps of 0.002.
#define DLSS_RESPONSIVITY_CAMERA_BIAS 2.0
// The first part of each half-second world animation step during which a screen that
// has just cut to its next camera gets the responsivity mask (0.3 of 0.5 s = 150 ms).
#define DLSS_CAMERA_CUT_WINDOW        0.3

// The value a material stores for the above, as packed into the material table.
// 0 means the material said nothing and pt_dlss_guide_field decides; otherwise
// the guide field is this minus one. Three bits, so it fits beside next_frame.
#define MATERIAL_GUIDE_FIELD_UNSET    0

// pt_fullres_fields - reflection/refraction field layout. See the FIELD LAYOUT note
// in global_ubo.h.
#define PT_FIELDS_CHECKERBOARD    0
#define PT_FIELDS_FULLRES         1
#define PT_FIELDS_HALFRES         2

// In PT_FIELDS_HALFRES, the reflection and refraction layers are traced only on the
// rows whose parity matches this frame, alternating every frame; the combine pass reads
// the untraced rows from their neighbour. Only reflect/refract materials are affected -
// the opaque frame stays at full render resolution.
#define PT_FIELD_ROW_TRACED(ubo, y) \
	((ubo).pt_fullres_fields != PT_FIELDS_HALFRES \
	 || (((y) & 1) == ((ubo).current_frame_idx & 1)))

// The materials reflect_refract.rgen will trace a second path for. Kept in step with
// the early-out at the top of that shader; the combine pass needs the same test and
// cannot include path_tracer_rgen.h.
#define IS_REFLECT_REFRACT_KIND(m) ( \
	   ((m) & MATERIAL_KIND_MASK) == MATERIAL_KIND_WATER \
	|| ((m) & MATERIAL_KIND_MASK) == MATERIAL_KIND_SLIME \
	|| ((m) & MATERIAL_KIND_MASK) == MATERIAL_KIND_GLASS \
	|| ((m) & MATERIAL_KIND_MASK) == MATERIAL_KIND_CHROME \
	|| ((m) & MATERIAL_KIND_MASK) == MATERIAL_KIND_CHROME_MODEL \
	|| ((m) & MATERIAL_KIND_MASK) == MATERIAL_KIND_SCREEN \
	|| ((m) & MATERIAL_KIND_MASK) == MATERIAL_KIND_CAMERA \
	|| ((m) & MATERIAL_KIND_MASK) == MATERIAL_KIND_TRANSPARENT)

#define MEDIUM_NONE  0
#define MEDIUM_WATER 1
#define MEDIUM_SLIME 2
#define MEDIUM_LAVA  3
#define MEDIUM_GLASS 4

#define ENVIRONMENT_NONE 0
#define ENVIRONMENT_STATIC 1
#define ENVIRONMENT_DYNAMIC 2

#define MAX_MODEL_INSTANCES      8192 // MAX_ENTITIES * (some number of geometries per model, usually 1)
#define MAX_RESERVED_INSTANCES   16   // TLAS instances reserved for skinned geometry, particles and the like
#define MAX_TLAS_INSTANCES       (MAX_MODEL_INSTANCES + MAX_RESERVED_INSTANCES)

// pt_clusters (vkpt/clusters.h): the triangles of one cluster of a clustered
// dynamic BLAS - 255 vertices, all an 8-bit index reaches. The triangle of its
// run a ray hit is geometry index * this + primitive index.
#define PT_CLUSTER_TRIANGLES     85

#define SHADER_MAX_ENTITIES                  8192
#define SHADER_MAX_BSP_ENTITIES              8192
#define MAX_LIGHT_STYLES                     64
#define MAX_MODEL_LIGHTS                     16384

#define TLAS_INDEX_GEOMETRY      0
#define TLAS_INDEX_EFFECTS       1
#define TLAS_COUNT               2

// Geometry TLAS flags
#define AS_FLAG_OPAQUE          (1 << 0)
#define AS_FLAG_TRANSPARENT     (1 << 1)
#define AS_FLAG_VIEWER_MODELS   (1 << 2)
#define AS_FLAG_VIEWER_WEAPON   (1 << 3)
#define AS_FLAG_SKY             (1 << 4)
#define AS_FLAG_CUSTOM_SKY      (1 << 5)
// Blood droplets. They are opaque geometry in every way that matters - they are
// lit, they cast shadows and they show up in reflections - but they get a bit of
// their own so the FOG MARCH can leave them out.
//
// god_rays.comp steps along every pixel's ray and fires a sky-visibility ray, and
// at cl_fog 3 a shadow ray, FROM EVERY STEP. Those queries cull on AS_FLAG_OPAQUE
// (fog_medium.glsl), so with blood in that set a floorful of droplets is
// traversed by tens of thousands of rays per pixel to decide whether a 1.2-unit
// sphere shades the fog - which it does not, in any sense worth paying for.
//
// Anything that should still SEE blood adds this bit; the four ray cull masks in
// path_tracer_rgen.h are the complete list, and every other ray path in the tree
// derives from them.
#define AS_FLAG_BLOOD           (1 << 6)
// The static world - BSP model 0's opaque and masked instances only, set as an
// override where main.c instances them. Always carried TOGETHER with
// AS_FLAG_OPAQUE, so every existing cull mask still hits the world exactly as
// before; the bit exists so the sky-exposure bake (sky_exposure_bake.comp) can
// trace the level while ignoring brush models (doors, the fan), monsters and
// items, none of which belong in a bake that runs once per map.
#define AS_FLAG_WORLD_STATIC    (1 << 7)

/* The sky-exposure volume (pt_fog_sky_exposure): a world-space grid over the
   map's bounds holding how much of the sky each point can see. Allocated at this
   size; the voxel size is chosen per map so the bounds fit, and only the used
   part is baked. One packed uint per voxel, so 8 MB. */
#define SKY_EXPOSURE_DIM_X      160
#define SKY_EXPOSURE_DIM_Y      160
#define SKY_EXPOSURE_DIM_Z      80
#define SKY_EXPOSURE_BAKE_GROUP 64
// the bake's solid mask: one bit per voxel (god_rays.c's, and the D3D12 renderer's buffer)
#define SKY_EXPOSURE_MASK_WORDS \
	((SKY_EXPOSURE_DIM_X * SKY_EXPOSURE_DIM_Y * SKY_EXPOSURE_DIM_Z + 31) / 32)

// Effects TLAS flags
#define AS_FLAG_EFFECTS         (1 << 0)

#define RT_PAYLOAD_GEOMETRY      0
#define RT_PAYLOAD_EFFECTS       1

#define SBT_RGEN                 0
#define SBT_RMISS_EMPTY          1

#define SBT_RCHIT_GEOMETRY       2
#define SBT_RAHIT_MASKED         3

#define SBT_RCHIT_EFFECTS        4
#define SBT_RAHIT_PARTICLE       5
#define SBT_RAHIT_EXPLOSION      6
#define SBT_RAHIT_SPRITE         7
#define SBT_RINT_BEAM            8
#define SBT_ENTRIES_PER_PIPELINE 9
// vkpt_pt_create_pipelines() relies on all 'transparency' SBT entries coming after SBT_FIRST_TRANSPARENCY
#define SBT_FIRST_TRANSPARENCY SBT_RCHIT_EFFECTS

// SBT indices for geometry and shadow rays
#define SBTO_OPAQUE     (SBT_RCHIT_GEOMETRY - SBT_RCHIT_GEOMETRY)
#define SBTO_MASKED     (SBT_RAHIT_MASKED - SBT_RCHIT_GEOMETRY)
// SBT indices for effect rays
#define SBTO_PARTICLE   (SBT_RAHIT_PARTICLE - SBT_RCHIT_EFFECTS)
#define SBTO_EXPLOSION  (SBT_RAHIT_EXPLOSION - SBT_RCHIT_EFFECTS)
#define SBTO_SPRITE     (SBT_RAHIT_SPRITE - SBT_RCHIT_EFFECTS)
#define SBTO_BEAM       (SBT_RINT_BEAM - SBT_RCHIT_EFFECTS)

#ifndef M_PI
#define M_PI 3.1415926535897932384626433832795
#endif

// Dynamic light types
#define DYNLIGHT_POLYGON        0
#define DYNLIGHT_SPHERE         1
#define DYNLIGHT_SPOT           2
// The straight-through light behind one tile of stained glass (material.h
// stained_glass): a lamp or sun seen through the tile, in the colour of the
// glass where the line to it crosses. Not a shape the light lists' usual tests
// understand - see WindowLight in stained_glass.h for its record.
#define DYNLIGHT_WINDOW         3

//
// Spotlight styles (emission profiles)
//
// spotlight emission profile is smooth falloff between two angle values
#define DYNLIGHT_SPOT_EMISSION_PROFILE_FALLOFF              0
// spotlight emission profile given by an 1D texture, indexed by the cosine of the angle from the axis
#define DYNLIGHT_SPOT_EMISSION_PROFILE_AXIS_ANGLE_TEXTURE   1
// q3map2's spot cone: positions[1].y units wide for each unit along the axis, soft
// over the last 32 units inside its edge whatever the distance (light.c "handle spotlights")
#define DYNLIGHT_SPOT_EMISSION_PROFILE_Q3MAP                2

//
// Camera projections - the value of the pt_projection cvar, mirrored into
// global_ubo.pt_projection and switched on in projection.glsl.
//
// RECTILINEAR is the only one that goes through the projection MATRIX; every
// other mode ignores P/invP entirely and maps the screen through a closed-form
// warp of the view direction, scaled by global_ubo.projection_fov_scale.
//
// These numbers are the upstream Q2RTX ones and are part of the cvar's public
// interface - do not renumber them.
//
#define PROJECTION_RECTILINEAR      0
#define PROJECTION_PANINI           1
#define PROJECTION_STEREOGRAPHIC    2
#define PROJECTION_CYLINDRICAL      3
#define PROJECTION_EQUIRECTANGULAR  4
#define PROJECTION_MERCATOR         5

// Fraction of the polar angle the stereographic projection carries to the plane.
// 0.5 is the true stereographic map (projecting from the antipode); smaller
// values pull the edges in and flatten the fisheye.
#define STEREOGRAPHIC_ANGLE         0.5

// Panini distance of the projection centre from the cylinder axis.
// 0.0 -> rectilinear, 1.0 -> cylindrical stereographic, +inf -> cylindrical orthographic.
#define PANINI_D                    1.0

/* TILE COMPACTION (pt_tile_compaction, ray query mode only; path_tracer.c).

   The reflect/refract bounces only do anything on water, slime, glass, chrome,
   screens, cameras and transparent surfaces, and used to be launched over BOTH
   full-resolution fields anyway: in a room with no glass, four dispatches of
   ~4M threads that each read one texel and returned. primary_rays.rgen now adds
   every 8x8 tile (per field) holding such a surface to list 0, and bounce b of
   reflect_refract.rgen walks list b with vkCmdDispatchIndirect and adds the
   tiles whose NEXT vertex is one to list b + 1. A tile runs the same 64 threads
   it always did, so the image is unchanged; the tiles with nothing to do are
   simply never launched.

   One buffer, in uints: per list a VkDispatchIndirectCommand padded to 4 words
   whose x is the tile count, then the layout below, then per list a bitmask
   that keeps a tile from being added twice, then per list the tile ids
   (field * PER_FIELD + y * TILES_X + x, all in launch-ID tiles). */
#define PT_TILE_LISTS              5   /* every list, for the buffer's layout */
#define PT_TILE_REFLECT_LISTS      4   /* lists 0..3: the reflect/refract bounces' chain */
/* List 4: the tiles holding a surface with a Quake III / Doom 3 stage program, for
   the primary rays' second pass (spec_q3_program_pass, global_ubo.h). */
#define PT_TILE_LIST_PROGRAMS      4
#define PT_TILE_HDR_ARGS           0   /* list i: words 4i..4i+3 = { count, 1, 1, 0 } */
#define PT_TILE_HDR_TILES_X        20  /* tiles per launch row */
#define PT_TILE_HDR_PER_FIELD      21  /* tiles per field */
#define PT_TILE_HDR_MASK           22  /* word offset of list 0's mask */
#define PT_TILE_HDR_MASK_STRIDE    23  /* words per mask */
#define PT_TILE_HDR_DATA           24  /* word offset of list 0's tile ids */
#define PT_TILE_HDR_DATA_STRIDE    25  /* words per tile id list */
#define PT_TILE_HDR_PATH_DATA      26  /* PATH LISTS (below): word offset of region 0, 0 = none this view */
#define PT_TILE_HDR_PATH_STRIDE    27  /* words per region */
#define PT_TILE_HDR_PATH_REGIONS   28  /* regions after PATH_DATA (1 or 2): the buffer's size, for the renderer */
#define PT_TILE_HDR_PATHS          32  /* path list j's 4 words { count, row, rows, 1 } at 32 + 4j */
#define PT_TILE_HDR_WORDS          64

/* PATH LISTS (pt_bounce_cull 1-3, ray query, the same buffer). Bounce b > 0 of
   indirect_lighting.rgen used to be launched over the whole grid, and every pixel
   whose path had ended (a miss, the sky, Russian roulette, nothing left to carry)
   read one texel and returned - but a GPU runs 32 neighbouring pixels together, so
   a group of them only finishes early if ALL of them have ended. Roulette ends
   paths at random, which is the worst case: at 5% survival 81% of the groups still
   ran. Tiles do not help either (96% of 8x8 tiles keep a survivor), so here it is
   per pixel: bounce b - 1 appends each pixel whose path continues to list b
   (field << 31 | y << 15 | x), and bounce b walks list b with an indirect dispatch,
   64 entries per 8x8 group. Lists alternate between two regions of
   PT_TILE_HDR_PATH_STRIDE words (list j in region (j - 1) & 1), each as big as the
   launch grid. The dispatch goes as rows of PT_PATH_ROW_GROUPS groups on both
   APIs (D3D12's 65535-group cap, see below), the append adding a row with every
   row's first group; the threads past the list's end stand down. */
#define PT_PATH_ROW_GROUPS         256
#define PT_PATH_LISTS              8   /* lists 1..7 (bounce 1 to 7), and list 0's words hold PT_PATH_LIST_SPARSE */

/* SPARSE RENDERING (pt_sparse, after RTX Remix's): the pixels a frame lights. Direct
   lighting first covers the grid and appends each active pixel here (the rest get their
   guides and an empty sample there and then), then direct lighting and the first
   indirect bounce run over this list alone, and the bounce fills list 1 as usual. Its
   number is 8 so that 0 can keep meaning "no list" in the push constants: its header is
   path list 0's unused words (PT_PATH_HDR) and its pixels region 1 (list 8 - 1 is odd),
   which list 2 only overwrites at the second bounce, after the last reader. The layout
   gives it the second region whenever pt_sparse is on. */
#define PT_PATH_LIST_SPARSE        8
#define PT_PATH_HDR(list)          (PT_TILE_HDR_PATHS + ((list) & 7) * 4)

/* The D3D12 renderer (src/refresh/d3d12) cannot dispatch a list as one row of
   groups: a dispatch holds at most 65535 groups a dimension, and a 4K view at full
   resolution has 129600 tiles. There list i's words are { count, row, rows, 1 },
   the last three its DISPATCH arguments - rows of `row` groups, the renderer's
   choice - and the append adds a row with each row's first tile; the groups of the
   last row past the list's end stand down (shader/path_tracer.h). */

#endif /*_CONSTANTS_H_*/
