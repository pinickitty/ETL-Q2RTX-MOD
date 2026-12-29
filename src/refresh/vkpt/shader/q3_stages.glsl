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

// Needs constants.h, vertex_buffer.h (light_buffer, Triangle) and
// global_textures.h first. Included by path_tracer_rgen.h.

#ifndef Q3_STAGES_GLSL_
#define Q3_STAGES_GLSL_

/*
QUAKE III SHADER STAGES (q3stages.c).

Quake III drew a surface by blending its stages into the framebuffer one after
another: the lightmap, the texture multiplied over it, a glow added on top, a
pulse scrolling along that. A path tracer needs three things instead - what the
surface REFLECTS (albedo, which the light at the hit then multiplies), what it
EMITS, and how much of what is behind it shows THROUGH.

All three fall out of running the same blend three times. Call the light at the
surface L (what $lightmap stood for) and what is behind it B. Every Quake III
blend is linear in each of them, so with

	C00 = the stages blended with L = 0, B = 0
	C10 =                         L = 1, B = 0
	C11 =                         L = 1, B = 1

the emission is C00 (what is there with no light and nothing behind), the albedo
is C10 - C00 (what one unit of light adds), and the transmission is C11 - C10
(what one unit of background adds). A stage that fails its alphaFunc is left out
of all three. The CPU has already turned the time into each stage's frame,
colour and texture-coordinate matrices; what is left here depends on the hit.
*/

// Set by get_material: how much of a Quake III program's surface covers what is
// behind it at this hit (1 - transmission), or -1 when it has no program or is
// opaque. primary_rays / reflect_refract take it as the triangle's alpha.
float q3_surface_alpha = -1.0;

/* WHAT A SEE-THROUGH LAYER LETS THROUGH, IN ITS COLOUR (pt_q3_through_tint,
   global_ubo.h). q3_program_material: a see-through program that multiplies
   what is behind it by a plain colour ($whiteimage, blendfunc filter) - the
   gold crate's empty place on the truck and the jeep (textures/mapfx/
   translucent_red) - leaves its transmission here, per channel (C11 - C10),
   -1 where it has none such or the cvar is 0. get_material copies it to
   q3_surface_through with q3_surface_alpha, for the split's field that goes
   through and for each further face of the same model the ray passes. */
vec3 q3_program_through = vec3(-1.0);
vec3 q3_surface_through = vec3(-1.0);

/* An Enemy Territory pane's own light at this hit, as the game shows it, 0..1
   - blended from the triangle's corners (Triangle.custom_w, THE CORNER CHANNEL
   in constants.h; bsp_q3.c A PANE BY THE GAME'S CORNER LIGHT) - or -1 where
   the face carries none. Set by the caller before q3_program_material, as
   q3_vertex_alpha is. A Q3P_STAGE_CORNER_LIGHT stage (rgbGen vertex or
   exactVertex, or an implicit shader's, on a see-through surface drawn by its
   stages) is then drawn as the game draws it: its image times this light, in
   the picture's own numbers, as what the surface gives off - lit by no light
   of ours. Where it is -1 the stage is lit by ours, as before. */
float q3_corner_light = -1.0;

// THE CORNER CHANNEL's value at a hit, `w`: a pane's own light there, or -1
float q3_corner_pane_light(float w)
{
	return w >= Q3_CORNER_PANE_MIN ? clamp(w - Q3_CORNER_PANE, 0.0, 1.0) : -1.0;
}

// ... and the map's vertex alpha there (q3_vertex_alpha), 1 on a pane
float q3_corner_vertex_alpha(float w)
{
	return w >= Q3_CORNER_PANE_MIN ? 1.0 : 1.0 - clamp(w, 0.0, 1.0);
}

// The map's vertex alpha at this hit, set by the caller before
// q3_program_material from the triangle's corners (Triangle.custom_w holds 1 -
// it; bsp_mesh.c corner_fade). An alphaGen vertex stage's alpha is multiplied
// by it - how Team Arena's terrain fades one rock into the next. 1 elsewhere.
float q3_vertex_alpha = 1.0;

/* Set by q3_program_material under pt_q3_env_shine (Q3P_PROG_SHINE, see
   constants.h): whether it is on for this surface, how much its reflection-map
   stages showed at this hit (0..1), and whether the shader is metal.
   get_material applies the material's roughness_override / metalness_factor
   with them. */
bool q3_shine_on = false;
float q3_shine = 0.0;
bool q3_shine_metal = false;

/* A REFLECTION MAP READ AS ENEMY TERRITORY'S RENDERER READS IT (pt_q3_env_as_game,
   2026-12-17). Set by q3_env_setup just before q3_program_material, from the
   hit's triangle, as q3_vertex_alpha (above) is: where tcGen environment lands at this
   hit (read once, by q3_program_material, which clears q3_env_given), and how
   far it moves across one pixel of the eye's (0 = read at mip 0, as before). */
bool q3_env_given = false;
vec2 q3_env_st = vec2(0.5);
float q3_env_spread = 0.0;

/* STAGE SETTINGS (q3stages.h, Q3P_PROG_PROPS): a stage with a surface of its
   own - the .mat's stage<N>_roughness_override, _texture_normals, ... - lays it
   over the material's where the stage shows (Matt, 2026-11-16: q3dm2's
   q1metal7_99spot floor is bricks cut out over a pool of grue, and the bricks
   took the grue's slippery metal). Each property is a sum over the stages that
   state it, weighted by how much of the surface each one is by the end, and
   that weight W; get_material ends with sum + (1 - W) x the material's own.

   How much of the surface a stage is, t, comes from its blend:
   - laid over what is there (opaque, alpha blended): 1 - its destination
     factor - its alpha, for a blend;
   - added on top: its share of the brightness, if it states anything (an
     addition stating nothing leaves the surface what it was);
   - multiplied in (a filter): all of it where it is drawn, if it states
     anything - a texture filtered over the lightmap IS the surface - and
     nothing if it does not;
   - the lightmap: the light, never a surface.
   A stage stating a property takes its t of it; one that covers the surface
   without stating it hands its t of that property back to the material. */
vec4 q3_prop_sum = vec4(0);     // roughness, metalness, specular factor, -
vec4 q3_prop_w = vec4(0);       // ... their weights, and the normal's
vec3 q3_prop_normal = vec3(0);  // tangent space, weighted

// Whether material_id has a program that runs this frame - read even where the
// programs' code is compiled out (spec_q3_program_pass 1, global_ubo.h), which hands
// such a pixel to the pass with it
bool q3_material_has_program(uint material_id)
{
	if (!Q3_SHADERS || global_ubo.pt_q3_program_eval == 0)
		return false;
	uint index = material_id & MATERIAL_INDEX_MASK;
	return (light_buffer.material_table[index * MATERIAL_UINTS + 9] >> 16) != 0u;
}

uint q3_program_offset(uint material_id)
{
	// spec_q3 0 (global_ubo.h): no programs, and all of the code below goes; so in
	// the primary rays' first pass of two (spec_q3_program_pass 1), which leaves the
	// pixels with one to the second
	if (!Q3_SHADERS || spec_q3_program_pass == 1u)
		return 0u;
	// pt_q3_program_eval 0: the code stays, no program runs (an A/B, global_ubo.h)
	if (global_ubo.pt_q3_program_eval == 0)
		return 0u;
	uint index = material_id & MATERIAL_INDEX_MASK;
	return light_buffer.material_table[index * MATERIAL_UINTS + 9] >> 16;
}

/* pt_q3_pane_in_numbers, pt_q3_pane_layers (global_ubo.h): whether it is A PANE BY THE
   GAME'S CORNER LIGHT (bsp_q3.c) the game blends by its coverage, which
   primary_rays.rgen's q3_split_by_coverage leaves out for its glow: every stage it
   draws takes the corner light (Q3P_STAGE_CORNER_LIGHT, drawn unlit where the hit
   carries that light - the caller's test) and is laid over
   what is behind it by its alpha, and no glow of another kind is added (a .mat
   entry's glow, a stage<N>_emissive_factor, q3map_surfacelight). Its glow is then the
   image x the corner light x its alpha, on both fields as the split weights it: the
   layer itself, which the combine pass takes back out of the two. One plain blend
   (blendFunc blend, or the same turned round): ONE / ONE_MINUS_SRC_ALPHA's glow is not
   its alpha x a layer. Every corner-lit pane on the 28 maps is one stage of
   blendFunc blend. */
bool q3_pane_by_coverage(uint material_id)
{
	uint prog = q3_program_offset(material_id);
	if (prog == 0u)
		return false;
	uint base = prog - 1u;
	uint header = floatBitsToUint(light_buffer.q3_stages[base].x);
	if ((header & (Q3P_PROG_SELF_LIT | Q3P_PROG_GLOW | Q3P_PROG_STAGE_EMIT)) != 0u)
		return false;
	uint num_stages = min(header & 0xffu, uint(Q3P_MAX_STAGES));
	bool drawn = false;
	for (uint i = 0u; i < num_stages; i++)
	{
		uvec2 info = floatBitsToUint(light_buffer.q3_stages[base + 1u + i * uint(Q3P_STAGE_VEC4S)].xy);
		uint flags = info.x >> 16;
		if ((flags & (Q3P_STAGE_NO_IMAGE | Q3P_STAGE_HIGHLIGHT)) != 0u)
			continue;
		uint src_f = info.y & 0xfu;
		uint dst_f = (info.y >> 4) & 0xfu;
		if ((flags & Q3P_STAGE_CORNER_LIGHT) == 0u
			|| !((src_f == Q3P_BF_SRC_ALPHA && dst_f == Q3P_BF_ONE_MINUS_SRC_ALPHA)
				|| (src_f == Q3P_BF_ONE_MINUS_SRC_ALPHA && dst_f == Q3P_BF_SRC_ALPHA)))
			return false;
		drawn = true;
	}
	return drawn;
}

#include "q3_blend.glsl"

/* The share of the colour so far that a reflection map made, carried through a
   stage the way its blend carries the colour: `w` is the stage's own share (a
   reflection map's strength, 0 for anything else), weighted as the colour is.
   A stage that only scales what is there - a lightmap multiply - leaves it. */
float q3_shine_share(float share, float w, vec4 s, vec4 d, uint src_f, uint dst_f)
{
	if (src_f == Q3P_BF_ZERO || src_f == Q3P_BF_DST_COLOR || src_f == Q3P_BF_ONE_MINUS_DST_COLOR)
		return share;
	vec3 fs = q3_blend_factor(src_f, s, d).rgb;
	vec3 fd = q3_blend_factor(dst_f, s, d).rgb;
	return w * dot(fs, vec3(1.0 / 3.0)) + share * dot(fd, vec3(1.0 / 3.0));
}

/* One of a stage's images at its texture coordinates `st`; `lin` is the linear
   part of its tcMods, for the footprint. `mip_level` < 0: with the gradients. */
vec4 q3_stage_sample(uint image, vec2 st, mat2 lin, bool env, float mip_level, vec2 base_size,
	vec2 tex_coord_x, vec2 tex_coord_y)
{
	if (env)
	{
		// on the eye's ray, at the mip its footprint calls for as the game's
		// renderer picks it (q3_env_setup), widened by the stage's tcMod scale
		// as the game's is; where no footprint was worked out, mip 0 as before
		float lod = mip_level;
		if (mip_level < 0.0 && q3_env_spread > 0.0)
		{
			vec2 size = vec2(global_textureSize(image, 0));
			lod = log2(max(max(size.x, size.y) * q3_env_spread, 1e-6))
				+ 0.5 * log2(max(abs(determinant(lin)), 1e-6));
		}
		return global_textureLod(image, st, max(lod, 0.0));
	}
	if (mip_level >= 0.0)
	{
		float lod = mip_level;
		vec2 size = vec2(global_textureSize(image, 0));
		if (base_size.x > 0.0 && size.x > 0.0)
			lod += log2(size.x / base_size.x);
		lod += 0.5 * log2(max(abs(determinant(lin)), 1e-6));
		return global_textureLod(image, st, max(lod, 0.0));
	}
	return global_textureGrad(image, st, lin * tex_coord_x, lin * tex_coord_y);
}

// path_tracer_rgen.h, which includes this file before it defines it
float AdjustRoughnessToksvig(float roughness, float normalMapLen, float mip_level);

/* The mip q3_stage_sample reads `image` at - the material's normal map takes its
   from the gradients the same way (get_material, for Toksvig). */
float q3_stage_lod(uint image, mat2 lin, float mip_level, vec2 base_size,
	vec2 tex_coord_x, vec2 tex_coord_y)
{
	vec2 size = vec2(global_textureSize(image, 0));
	if (mip_level >= 0.0)
	{
		float lod = mip_level;
		if (base_size.x > 0.0 && size.x > 0.0)
			lod += log2(size.x / base_size.x);
		return lod + 0.5 * log2(max(abs(determinant(lin)), 1e-6));
	}
	vec2 tx = (lin * tex_coord_x) * size;
	vec2 ty = (lin * tex_coord_y) * size;
	return 0.5 * log2(max(max(dot(tx, tx), dot(ty, ty)), 1e-12));
}

/* A stage's image as q3_stage_sample reads it - or, under pt_q3_stretched_pack_mip
   (global_ubo.h), no finer than that mip where the stage's tcMod shrinks its
   picture to 1/1024 of its area or less and the picture is the 2x pack's copy
   (Q3P_STAGE_PACK_TWICE): siwa_water's ripple stretched a hundred times, where the
   game shows the smooth blend of a few of its own texels and the copy what its
   upscaler made up inside them. Mip 1 of the copy is the game's texel grid. */
vec4 q3_stage_read(uint image, vec2 st, mat2 lin, bool env, uint flags, float mip_level, vec2 base_size,
	vec2 tex_coord_x, vec2 tex_coord_y)
{
	if (global_ubo.pt_q3_stretched_pack_mip > 0.0 && !env && (flags & Q3P_STAGE_PACK_TWICE) != 0u
		&& abs(determinant(lin)) <= 1.0 / 1024.0)
	{
		float least = global_ubo.pt_q3_stretched_pack_mip;
		if (q3_stage_lod(image, lin, mip_level, base_size, tex_coord_x, tex_coord_y) < least)
			return global_textureLod(image, st, least);
	}
	return q3_stage_sample(image, st, lin, env, mip_level, base_size, tex_coord_x, tex_coord_y);
}

/* Where the stage whose vec4s start at `o` reads its images, from `st0` (the
   surface's texture coordinates, or tcGen environment's): tcMods before the
   turb, the turb, the tcMods after it - and `lin`, the linear part of both
   matrices, for the footprint. */
void q3_stage_coords(uint o, uvec4 info, uint flags, vec2 st0, vec3 position, out vec2 st, out mat2 lin)
{
	vec4 m1 = light_buffer.q3_stages[o + 1u];     // a1 b1 c1 d1
	vec4 m12 = light_buffer.q3_stages[o + 2u];    // e1 f1 a2 b2
	vec4 m2 = light_buffer.q3_stages[o + 3u];     // c2 d2 e2 f2

	st = vec2(m1.x * st0.x + m1.y * st0.y + m12.x, m1.z * st0.x + m1.w * st0.y + m12.y);
	if ((flags & Q3P_STAGE_TURB) != 0u)
	{
		// RB_CalcTurbulentTexCoords: the warp follows the surface's position
		float amp = uintBitsToFloat(info.z);
		float now = uintBitsToFloat(info.w);
		st.x += sin(2.0 * M_PI * ((position.x + position.z) * (1.0 / 1024.0) + now)) * amp;
		st.y += sin(2.0 * M_PI * (position.y * (1.0 / 1024.0) + now)) * amp;
	}
	st = vec2(m12.z * st.x + m12.w * st.y + m2.z, m2.x * st.x + m2.y * st.y + m2.w);

	if ((flags & Q3P_STAGE_CLAMP) != 0u)
		st = clamp(st, vec2(0), vec2(1));

	lin = mat2(m12.z, m2.x, m12.w, m2.y) * mat2(m1.x, m1.z, m1.y, m1.w);
}

/* STAGE SETTINGS, for one drawn stage: its two settings vec4s at `o`, its own
   at `o_stage`, its blend, its colour s1 and the composite before and after
   it. Its texture coordinates are worked out again here rather than kept from
   the colour pass (registers, see q3_program_material). */
void q3_stage_props(uint o, uint o_stage, uvec4 info, uint flags, uint src_f, uint dst_f, vec4 s1, vec4 before, vec4 after,
	vec2 st0, vec3 position, bool env, float mip_level, vec2 base_size, vec2 tex_coord_x, vec2 tex_coord_y)
{
	if ((flags & Q3P_STAGE_LIGHTMAP) != 0u)
		return;

	uvec2 pi = floatBitsToUint(light_buffer.q3_stages[o].xy);
	uint pflags = pi.y >> 16;
	bool states = pflags != 0u;

	float t_cover, t_state;
	if (src_f == Q3P_BF_ZERO || src_f == Q3P_BF_DST_COLOR || src_f == Q3P_BF_ONE_MINUS_DST_COLOR)
	{
		// multiplied in
		t_cover = 0.0;
		t_state = 1.0;
	}
	else
	{
		t_cover = clamp(1.0 - dot(q3_blend_factor(dst_f, s1, before).rgb, vec3(1.0 / 3.0)), 0.0, 1.0);
		t_state = t_cover;
		if (t_state <= 0.0 && states)
		{
			// added on top
			float added = dot(s1.rgb * q3_blend_factor(src_f, s1, before).rgb, vec3(1.0 / 3.0));
			float total = dot(after.rgb, vec3(1.0 / 3.0));
			t_state = total > 1e-4 ? clamp(added / total, 0.0, 1.0) : 0.0;
		}
	}

	if (!states)
	{
		q3_prop_sum *= 1.0 - t_cover;
		q3_prop_w *= 1.0 - t_cover;
		q3_prop_normal *= 1.0 - t_cover;
		return;
	}

	vec4 pv = light_buffer.q3_stages[o + 1u];   // roughness_override, metalness_factor, specular_factor, bump_scale
	vec2 st;
	mat2 lin;
	q3_stage_coords(o_stage, info, flags, st0, position, st, lin);

	// as a material's: a roughness map with an override under it as a floor,
	// a metallic map scaled by the factor
	float rough = pv.x;
	if ((pflags & Q3P_PROP_ROUGH_MAP) != 0u)
	{
		float r = q3_stage_sample(pi.x & 0xffffu, st, lin, env, mip_level, base_size, tex_coord_x, tex_coord_y).r;
		rough = (pflags & Q3P_PROP_ROUGH) != 0u ? max(r, pv.x) : r;
	}
	float metal = pv.y;
	if ((pflags & Q3P_PROP_METAL_MAP) != 0u)
	{
		float m = q3_stage_sample(pi.x >> 16, st, lin, env, mip_level, base_size, tex_coord_x, tex_coord_y).r;
		metal = m * ((pflags & Q3P_PROP_METAL) != 0u ? pv.y : 1.0);
	}
	vec3 n = vec3(0, 0, 1);
	if ((pflags & Q3P_PROP_NORMAL_MAP) != 0u)
	{
		uint normal_image = pi.y & 0xffffu;
		vec3 rgb = q3_stage_sample(normal_image, st, lin, env, mip_level, base_size, tex_coord_x, tex_coord_y).rgb;
		vec3 m = vec3(rgb.xy * 2.0 - 1.0, rgb.z);     // as rgbToNormal

		/* pt_toksvig, as the material's normal map has it (get_material): far
		   off, the map's mips average its bumps into shorter normals, and the
		   roughness rises to stand in for them. Without it a stage's own
		   surface kept its roughness at any distance - the same maps as the
		   floor around it, and in q3dm0's mirror the patch read smoother and
		   darker (Matt, 2026-11-25, diamond2c_ow in diamond2c; pt_toksvig 0
		   matched them). */
		if (!env && (pflags & (Q3P_PROP_ROUGH | Q3P_PROP_ROUGH_MAP)) != 0u && global_ubo.pt_toksvig > 0)
		{
			float len = length(m);
			float lod = q3_stage_lod(normal_image, lin, mip_level, base_size, tex_coord_x, tex_coord_y);
			if (len > 0.0 && lod > 0.0)
				rough = AdjustRoughnessToksvig(clamp(rough, 0.0, 1.0), len, lod);
		}

		// the map's slopes run along the stage's own axes, which its tcMods
		// turned: turned back onto the surface's (the turn only, not the scale)
		if (!env)
			m.xy = (transpose(lin) * m.xy) * inversesqrt(max(abs(determinant(lin)), 1e-6));
		if (dot(m, m) > 1e-8)
			n = normalize(mix(vec3(0, 0, 1), normalize(m), pv.w * global_ubo.pt_bump_scale));
	}

	bvec4 stated = bvec4((pflags & (Q3P_PROP_ROUGH | Q3P_PROP_ROUGH_MAP)) != 0u,
		(pflags & (Q3P_PROP_METAL | Q3P_PROP_METAL_MAP)) != 0u,
		(pflags & Q3P_PROP_SPEC) != 0u,
		(pflags & Q3P_PROP_NORMAL_MAP) != 0u);
	vec4 s = vec4(stated);
	vec4 t = mix(vec4(t_cover), vec4(t_state), stated);
	q3_prop_sum = q3_prop_sum * (1.0 - t) + vec4(clamp(rough, 0.0, 1.0), clamp(metal, 0.0, 1.0), pv.z, 0.0) * t * s;
	q3_prop_w = q3_prop_w * (1.0 - t) + t * s;
	q3_prop_normal = q3_prop_normal * (1.0 - t.w) + n * (t.w * s.w);
}

// Whether material_id's program has STAGE SETTINGS (Q3P_PROG_PROPS).
bool q3_program_has_props(uint material_id)
{
	uint prog = q3_program_offset(material_id);
	return prog != 0u && (floatBitsToUint(light_buffer.q3_stages[prog - 1u].x) & Q3P_PROG_PROPS) != 0u;
}

/* A REFLECTION MAP READ AS ENEMY TERRITORY'S RENDERER READS IT (pt_q3_env_as_game;
   2026-12-17 real-game review, findings 93, 94 and 4).

   The spawn flagpole (models/multiplayer/flagpole: flag_clouds.tga, tcGen
   environment, its only stage) and the gold bars (envmap_gold.tga) are drawn
   as the game draws them (q3stages.c AS THE GAME DRAWS IT): a picture that
   slides with the view. Which part of the picture lands where was still our
   own, and three things in the game's renderer decide it (tr_shade_calc.c
   RB_CalcEnvironmentTexCoords, and GL's own texturing):
   - the coordinates are worked out at each CORNER and drawn straight across
     the triangle. The pole has eight sides, and the side turned to where the
     reflection peaks has both its corners at one value: the game shows that
     side flat, where per pixel we showed the picture's brightest or darkest
     column on it;
   - the picture is read at the MIP its slide across the screen calls for. A
     pole 3 to 8 pixels wide sweeps the whole 128 x 128 sky picture, so the
     game reads its 2 x 2 to 8 x 8 mip (GL_LINEAR_MIPMAP_NEAREST). We read mip 0
     on the eye's ray (mip_level -1), and the pole's ball showed the picture's
     rings in full detail where the game shows a plain pale one;
   - an entity's ORIGIN shifts the picture, every 256 units ("origin of entity
     affects its environment map"): s by 0.5 - frac(|origin| / 256), t by
     0.5 - frac(origin.z / 256). The world's origin is 0, and its 0.5 / 0.5 is
     what we always used. The shift decides which band of the picture is on the
     pole: et_village's spawn pole (-2112 3712 -184) is 0.28 of the picture away
     from where we read it, railgun's 0.44.
   In the real game (pictures/rg8, review_day/poles/scripts/integ.py) et_village's
   pole was 86 where the game shows 100, railgun's 111 to its 96, pirates' 28 to
   its 18.5. The three go together: the shift alone, read at mip 0, turned
   railgun's pole near black and halved etl_beach's, and the mip alone leaves the
   band where it was. A texture-only model of the pole's MD3 seen from the review's
   cameras (review_day/fixes/fix21_sim/polesim.py) puts this reading within 5% of
   the game's on all eleven pole views; per pixel at mip 0 it was up to 1.5
   times off (railgun 1.53, etl_beach 1.31, et_village 0.80).

   For the hit on triangle `t`, ahead of q3_program_material:
   - q3_env_st: tcGen environment at each corner - the reflected view in the
     world's frame, into which the game turns an entity's own back - plus the
     shift on an Enemy Territory model (Q3_MODEL_LIGHT_FLAG, vkpt main.c
     q3_model_light_instance; the instance sits at the entity's origin, as the
     game's orientation does), interpolated by the hit's barycentrics. The view
     comes from the eye's distance back along the ray: the camera itself for the
     eye's ray, a stand-in eye on the ray for one seen in a mirror or a bounce.
   - q3_env_spread, only with `footprint` (the eye's ray: mip_level < 0): how far
     q3_env_st moves for one pixel - its gradient over the triangle's plane,
     stretched along the way the plane slants from the view by 1 / cos (at most
     10), times the pixel's size at that distance and pt_texture_lod_bias, as the
     eye's other textures have it. Of s's and t's the larger, as the hardware
     takes the larger of its two axes. A flat face (its corners all one way)
     moves next to nothing and keeps mip 0: gold bars and a gun seen close change
     by the shift alone.
   pt_q3_env_as_game 2: all of it but the shift, for an A/B; there is no shift
   without the rest (at mip 0 it is far too strong). The world, a brush model and
   any other game's model take no shift: the world is what the game shifts by 0.
   Only where the material has a program this frame, as only a program reads it.
   0 = per pixel, 0.5 / 0.5, mip 0, as before. */
void q3_env_setup(Triangle t, vec3 bary, vec3 ray_direction, bool footprint)
{
	q3_env_given = false;
	q3_env_spread = 0.0;
	if (global_ubo.pt_q3_env_as_game <= 0.0 || q3_program_offset(t.material_id) == 0u)
		return;

	vec2 centre = vec2(0.5);
	if (global_ubo.pt_q3_env_as_game < 1.5 && t.instance_index != ~0u
		&& (instance_buffer.model_instances[t.instance_index].instance_pad0 & Q3_MODEL_LIGHT_FLAG) != 0u)
	{
		vec3 origin = instance_buffer.model_instances[t.instance_index].transform[3].xyz;
		centre = vec2(0.5) - fract(vec2(length(origin), origin.z) * (1.0 / 256.0));
	}

	vec3 hit = t.positions * bary;
	float dist = length(hit - global_ubo.cam_pos.xyz);
	vec3 eye = hit - ray_direction * dist;
	mat3x2 st;
	for (int i = 0; i < 3; i++)
	{
		vec3 viewer = normalize(eye - t.positions[i]);
		vec3 reflected = t.normals[i] * (2.0 * dot(t.normals[i], viewer)) - viewer;
		st[i] = centre + vec2(reflected.y, -reflected.z) * 0.5;
	}
	q3_env_st = st * bary;
	q3_env_given = true;

	if (!footprint)
		return;
	vec3 e1 = t.positions[1] - t.positions[0];
	vec3 e2 = t.positions[2] - t.positions[0];
	vec3 n = cross(e1, e2);
	float nn = dot(n, n);
	if (!(nn > 1e-12))
		return;
	// the gradient over the plane of a value with these steps along e1 and e2
	vec3 along1 = cross(e2, n) / nn;
	vec3 along2 = cross(n, e1) / nn;
	vec2 d1 = st[1] - st[0];
	vec2 d2 = st[2] - st[0];
	vec3 grad_s = along1 * d1.x + along2 * d2.x;
	vec3 grad_t = along1 * d1.y + along2 * d2.y;
	// one pixel covers `pixel` across the view and pixel / cos along the slant;
	// a gradient's part along the slant is its part along the ray
	float cos2 = max(dot(ray_direction, n) * dot(ray_direction, n) / nn, 0.01);
	float slant_s = dot(grad_s, ray_direction);
	float slant_t = dot(grad_t, ray_direction);
	float g2 = max(dot(grad_s, grad_s) + slant_s * slant_s / cos2,
		dot(grad_t, grad_t) + slant_t * slant_t / cos2);
	// P[1][1] is negative (Vulkan Y flip): see indirect_lighting.rgen
	float pixel = 2.0 / (abs(global_ubo.P[1][1]) * float(global_ubo.height)) * dist;
	q3_env_spread = pixel * sqrt(g2) * exp2(global_ubo.pt_texture_lod_bias);
}

/* Composites material_id's program at a hit. False when the material has none
   (or it did not fit in this frame's table) - the caller then uses the
   material's own images. `normal` is the smooth surface normal, for tcGen
   environment where q3_env_setup did not work it out as the game does;
   `mip_level` < 0 means sample with the gradients.

   `want_props`: a second pass for the STAGE SETTINGS (q3_prop_*), run by
   get_material only for a program that has them, where it uses them. Done in
   the first pass, the sums stayed live through the colour loop and the rest of
   get_material, and pushed the path tracers past 128 registers into local
   memory (2026-11-16: primary_rays 16 -> 64 bytes, indirect_lighting 96 -> 160)
   on every surface, for the few that have them.

   `emission` is what the surface emits as drawn: correct_emissive's bias and
   the material's emissive_factor (light style included, as get_material_info)
   applied here, because the stage<N>_emissive_factor stages' glow
   (Q3P_PROG_STAGE_EMIT) is added to it unscaled by the latter. That glow rides
   the entry glow's composite (CG) in the one pass: as a pass of its own it
   pushed reflect_refract from 32 to 48 bytes of local memory, folded into the
   want_props pass primary_rays from 16 to 32 (11-18). */
bool q3_program_material(
	uint material_id,
	vec3 position,
	vec2 tex_coord,
	vec2 tex_coord_x,
	vec2 tex_coord_y,
	float mip_level,
	vec3 normal,
	vec3 ray_direction,
	uint base_texture,
	bool want_props,
	out vec3 albedo,
	out vec3 emission,
	out float alpha)
{
	albedo = vec3(0);
	emission = vec3(0);
	alpha = 1.0;
	q3_program_through = vec3(-1.0);
	q3_shine_on = false;
	q3_shine = 0.0;
	q3_shine_metal = false;
	if (want_props)
	{
		q3_prop_sum = vec4(0);
		q3_prop_w = vec4(0);
		q3_prop_normal = vec3(0);
	}

	uint prog = q3_program_offset(material_id);
	if (prog == 0u)
		return false;

	uint base = prog - 1u;
	uint header = floatBitsToUint(light_buffer.q3_stages[base].x);
	uint num_stages = min(header & 0xffu, uint(Q3P_MAX_STAGES));
	bool translucent = (header & Q3P_PROG_TRANSLUCENT) != 0u;
	// STAGE SETTINGS: after the stages, Q3P_PROP_VEC4S each
	bool props = want_props && (header & Q3P_PROG_PROPS) != 0u;
	uint props_base = base + 1u + num_stages * uint(Q3P_STAGE_VEC4S);
	bool shine = (header & Q3P_PROG_SHINE) != 0u;
	bool shine_metal = (header & Q3P_PROG_SHINE_METAL) != 0u;
	// the stages' own glow, in CG in place of the entry's
	bool stage_emit = (header & Q3P_PROG_STAGE_EMIT) != 0u;
	bool glow = (header & (Q3P_PROG_GLOW | Q3P_PROG_STAGE_EMIT)) != 0u;
	// pt_q3_glow_in_numbers (global_ubo.h; q3stages.c Q3P_PROG_GLOW_IN_NUMBERS): C00
	// put together in the picture's numbers, made light after the loop
	bool glow_in_numbers = global_ubo.pt_q3_glow_in_numbers > 0.0 && (header & Q3P_PROG_GLOW_IN_NUMBERS) != 0u;
	// ... and a see-through program whose own stage covers all before it, the stages
	// from there on lit by nothing (pt_q3_covered_glow_in_numbers, global_ubo.h;
	// q3stages.c Q3P_PROG_COVERED_GLOW): the same, and at 1 its glow kept whole
	bool covered_glow = global_ubo.pt_q3_covered_glow_in_numbers > 0.0 && (header & Q3P_PROG_COVERED_GLOW) != 0u;
	glow_in_numbers = glow_in_numbers || covered_glow;
	// pt_q3_through_tint (global_ubo.h): a plain colour multiplied over what is behind
	bool through_tint = translucent && global_ubo.pt_q3_through_tint > 0.0;
	bool tinted = false;
	float share = 0.0;      // how much of c10 a reflection map made

	// RB_CalcEnvironmentTexCoords: the reflected view direction, in the
	// surface's own frame - which for the world is the world's
	vec3 viewer = -ray_direction;
	vec3 reflected = normal * (2.0 * dot(normal, viewer)) - viewer;
	vec2 env_st = vec2(0.5 + reflected.y * 0.5, 0.5 - reflected.z * 0.5);
	// ... or as Enemy Territory's renderer has it at this hit (pt_q3_env_as_game,
	// q3_env_setup): read once, so a caller that did not set it gets the above
	if (q3_env_given)
		env_st = q3_env_st;
	q3_env_given = false;

	vec2 base_size = base_texture != 0u ? vec2(global_textureSize(base_texture, 0)) : vec2(0);

	vec4 c00 = vec4(0, 0, 0, 1);
	vec4 c10 = vec4(0, 0, 0, 1);
	vec4 c11 = vec4(1, 1, 1, 1);
	// Q3P_PROG_GLOW: C10 with the Q3P_STAGE_GLOW stages black - so C10 - CG is
	// what of them shows, fully lit. Q3P_PROG_STAGE_EMIT instead: C10 with
	// each stage's colour x (1 - its stage<N>_emissive_factor) - C10 - CG is
	// what of them shows, fully lit, x their factors. (The entry's glow stage
	// then glows only by a factor of its own.)
	vec4 cg = vec4(0, 0, 0, 1);

	for (uint i = 0u; i < num_stages; i++)
	{
		uint o = base + 1u + i * uint(Q3P_STAGE_VEC4S);
		uvec4 info = floatBitsToUint(light_buffer.q3_stages[o]);
		uint flags = info.x >> 16;
		bool env = (flags & Q3P_STAGE_ENV) != 0u;
		// a reflection map standing in for a shine (not a moving effect)
		bool env_shine = shine && env && (flags & Q3P_STAGE_ENV_EFFECT) == 0u;
		uint src_f = info.y & 0xfu;
		uint dst_f = (info.y >> 4) & 0xfu;
		vec4 color = light_buffer.q3_stages[o + 4u];

		// a reflection map added on top after the light: never drawn (the path
		// tracer reflects for real), but under pt_q3_env_shine it marks gloss
		if ((flags & Q3P_STAGE_HIGHLIGHT) != 0u)
		{
			if (env_shine)
				share = q3_shine_share(share, clamp(dot(color.rgb, vec3(1.0 / 3.0)), 0.0, 1.0),
					color, c10, src_f, dst_f);
			continue;
		}
		if ((flags & Q3P_STAGE_NO_IMAGE) != 0u)
			continue;

		vec4 tex = vec4(1);
		if ((flags & (Q3P_STAGE_LIGHTMAP | Q3P_STAGE_WHITE)) == 0u)
		{
			uint image = info.x & 0xffffu;
			vec2 st;
			mat2 lin;
			q3_stage_coords(o, info, flags, env ? env_st : tex_coord, position, st, lin);

			if (env_shine)
			{
				// the map's average colour, the same from every side - the scene
				// does the reflecting. A metal's is its reflectance: the map's
				// hue at a bright steel's luminance - when the surface is made of
				// it. One ADDED on top of a surface (dst ONE) stays what Quake III
				// added, or a near-black glint map like tinfx3 (0.005) came out
				// 0.6 grey and washed out the colour under it (Matt, 2026-11-17:
				// q3dm2's q1metal7_99spot grue went a white mirror)
				tex = global_textureLod(image, vec2(0.5), 16.0);
				if (shine_metal && dst_f != Q3P_BF_ONE)
				{
					float lum = dot(tex.rgb, vec3(0.2126, 0.7152, 0.0722));
					tex.rgb = lum > 1e-4 ? min(tex.rgb * (Q3_SHINE_METAL_F0 / lum), vec3(1)) : vec3(Q3_SHINE_METAL_F0);
				}
			}
			else
			{
				tex = q3_stage_read(image, st, lin, env, flags, mip_level, base_size, tex_coord_x, tex_coord_y);
			}
		}

		vec3 rgb = tex.rgb * color.rgb;
		float a = tex.a * color.a;
		if ((flags & Q3P_STAGE_VERTEX_ALPHA) != 0u)
			a *= q3_vertex_alpha;
		else if ((flags & Q3P_STAGE_ONE_MINUS_VERTEX_ALPHA) != 0u)
			a *= 1.0 - q3_vertex_alpha;

		uint alpha_func = (info.y >> 8) & 3u;
		if (alpha_func == 1u && !(a > 0.0))
			continue;
		if (alpha_func == 2u && !(a < 0.5))
			continue;
		if (alpha_func == 3u && !(a >= 0.5))
			continue;

		// the stage as it is with no light (s0) and with one unit of it (s1)
		vec4 s0 = vec4(rgb, a);
		vec4 s1 = vec4(rgb, a);
		// a pane's own light (q3_corner_light): the game multiplies the picture's
		// numbers by the light's, and what comes of it is the same lit or not
		if ((flags & Q3P_STAGE_CORNER_LIGHT) != 0u && q3_corner_light >= 0.0)
		{
			s0.rgb = srgb_to_linear(linear_to_srgb(rgb) * q3_corner_light);
			s1.rgb = s0.rgb;
		}
		else if ((flags & (Q3P_STAGE_LIGHTMAP | Q3P_STAGE_LIT)) != 0u)
			s0.rgb = vec3(0);
		else if ((flags & Q3P_STAGE_ONE_MINUS_LIT) != 0u)
			s1.rgb = vec3(0);

		if (shine)
			share = q3_shine_share(share, env_shine ? clamp(dot(color.rgb, vec3(1.0 / 3.0)), 0.0, 1.0) : 0.0,
				s1, c10, src_f, dst_f);

		/* pt_q3_glow_in_numbers: the stage as the game's framebuffer has it, its
		   picture's numbers x its colour (rgbGen wave's value is a number the game
		   multiplies the picture's numbers by; made a factor on the light, 0.1 shows
		   as 0.35), blended in numbers and kept within them as the framebuffer
		   keeps them. Such a program lights no stage, so s0 is all of the stage. */
		if (glow_in_numbers)
			s0.rgb = linear_to_srgb(max(tex.rgb, vec3(0))) * color.rgb;

		/* pt_q3_through_tint: a plain colour multiplied over all before it and what
		   is behind (blendfunc filter on $whiteimage, rgbGen const) is a factor the
		   game puts on the frame's NUMBERS: translucent_red's ( 1.0 0.6 0.6 ) keeps
		   0.6 of each green and blue number, 0.32 of their light. As a factor on
		   light it is that colour decoded - on what is behind and on the reflection
		   map added under it alike. */
		if (through_tint && (flags & Q3P_STAGE_WHITE) != 0u
			// (a plain colour only: not one the light or a pane's corner light goes into)
			&& (flags & (Q3P_STAGE_LIGHTMAP | Q3P_STAGE_LIT | Q3P_STAGE_ONE_MINUS_LIT | Q3P_STAGE_CORNER_LIGHT)) == 0u
			&& ((src_f == Q3P_BF_DST_COLOR && dst_f == Q3P_BF_ZERO) || (src_f == Q3P_BF_ZERO && dst_f == Q3P_BF_SRC_COLOR)))
		{
			s0.rgb = srgb_to_linear(clamp(rgb, vec3(0), vec3(1)));
			s1.rgb = s0.rgb;
			tinted = true;
		}

		vec4 c10_before = c10;
		vec4 c11_before = c11;
		c00 =s0 * q3_blend_factor(src_f, s0, c00) + c00 * q3_blend_factor(dst_f, s0, c00);
		if (glow_in_numbers)
			c00 = clamp(c00, vec4(0), vec4(1));
		c10 = s1 * q3_blend_factor(src_f, s1, c10) + c10 * q3_blend_factor(dst_f, s1, c10);
		c11 = s1 * q3_blend_factor(src_f, s1, c11) + c11 * q3_blend_factor(dst_f, s1, c11);
		// a picture laid over the ones before it by its alpha, blended in their numbers as
		// the game's framebuffer blends it and made light after (pt_q3_blend_in_numbers,
		// global_ubo.h; q3stages.c Q3P_PROG_BLEND_IN_NUMBERS: the light is multiplied in
		// after it, so C00 ends black and this is all of C10 that matters; nothing
		// under 0 goes into the curve - a pow of it would be no number)
		if (global_ubo.pt_q3_blend_in_numbers > 0.0 && (header & Q3P_PROG_BLEND_IN_NUMBERS) != 0u
			&& src_f == Q3P_BF_SRC_ALPHA && dst_f == Q3P_BF_ONE_MINUS_SRC_ALPHA)
			c10.rgb = srgb_to_linear(linear_to_srgb(max(s1.rgb, vec3(0))) * s1.a
				+ linear_to_srgb(max(c10_before.rgb, vec3(0))) * (1.0 - s1.a));
		// ... and in a see-through program, where the stages before it hide all that is
		// behind them (C11 = C10 there): nothing shows through, so what is under it is
		// the program's own numbers, as in the game's framebuffer (pt_q3_cover_in_numbers,
		// global_ubo.h; q3stages.c Q3P_PROG_COVER_IN_NUMBERS: stiglitz_b1's waterfall).
		// At 1 the layer's own numbers are its picture's x its colour, as the game
		// multiplies them (rgbGen wave's 0.5 is half the numbers, not half the light);
		// at 2 its colour stays a factor on the light, as above. (Not a stage the light
		// takes away, rgbGen oneMinusVertex: fully lit it is black, and stays so.)
		if (global_ubo.pt_q3_cover_in_numbers > 0.0 && (header & Q3P_PROG_COVER_IN_NUMBERS) != 0u
			&& src_f == Q3P_BF_SRC_ALPHA && dst_f == Q3P_BF_ONE_MINUS_SRC_ALPHA
			&& all(lessThanEqual(abs(c11_before.rgb - c10_before.rgb), vec3(1.0 / 255.0))))
		{
			vec3 layer = (global_ubo.pt_q3_cover_in_numbers < 1.5 && (flags & (Q3P_STAGE_CORNER_LIGHT | Q3P_STAGE_ONE_MINUS_LIT)) == 0u)
				? linear_to_srgb(max(tex.rgb, vec3(0))) * color.rgb
				: linear_to_srgb(max(s1.rgb, vec3(0)));
			c10.rgb = srgb_to_linear(max(layer, vec3(0)) * s1.a
				+ linear_to_srgb(max(c10_before.rgb, vec3(0))) * (1.0 - s1.a));
			c11.rgb = c10.rgb;
		}
		// a picture that brightens what is under it, x (1 + its own numbers x its colour), in
		// the picture's numbers as the framebuffer does it and keeps it within them
		// (pt_q3_brighten_in_numbers, global_ubo.h; q3stages.c Q3P_PROG_BRIGHTEN_IN_NUMBERS:
		// the light is multiplied in after it, as with pt_q3_blend_in_numbers above)
		if (global_ubo.pt_q3_brighten_in_numbers > 0.0 && (header & Q3P_PROG_BRIGHTEN_IN_NUMBERS) != 0u
			&& src_f == Q3P_BF_DST_COLOR && dst_f == Q3P_BF_ONE)
			c10.rgb = srgb_to_linear(min(linear_to_srgb(max(c10_before.rgb, vec3(0)))
				* (1.0 + linear_to_srgb(max(tex.rgb, vec3(0))) * max(color.rgb, vec3(0))), vec3(1)));
		// a stage that doubles what is under it, as the game showed it (pt_q3_blend_2x, global_ubo.h)
		if (global_ubo.pt_q3_blend_2x > 0.0 && src_f == Q3P_BF_DST_COLOR && dst_f == Q3P_BF_SRC_COLOR)
		{
			float twice = pow(2.0, global_ubo.pt_q3_blend_2x - 1.0);
			c00.rgb *= twice;
			c10.rgb *= twice;
			c11.rgb *= twice;
		}
		if (props)
			q3_stage_props(props_base + i * uint(Q3P_PROP_VEC4S), o, info, flags, src_f, dst_f, s1, c10_before, c10,
				env ? env_st : tex_coord, position, env, mip_level, base_size, tex_coord_x, tex_coord_y);
		if (glow)
		{
			vec4 sg = s1;
			if (stage_emit)
				sg.rgb *= 1.0 - unpackHalf2x16(info.y).y;
			else if ((flags & Q3P_STAGE_GLOW) != 0u)
				sg.rgb = vec3(0);
			cg = sg * q3_blend_factor(src_f, sg, cg) + cg * q3_blend_factor(dst_f, sg, cg);
			if (global_ubo.pt_q3_blend_2x > 0.0 && src_f == Q3P_BF_DST_COLOR && dst_f == Q3P_BF_SRC_COLOR)
				cg.rgb *= pow(2.0, global_ubo.pt_q3_blend_2x - 1.0);
		}
	}

	// pt_q3_glow_in_numbers: C00 made light
	if (glow_in_numbers)
		c00.rgb = srgb_to_linear(c00.rgb);
	// Q3P_PROG_SELF_LIT: a q3map_surfacelight shader whose every stage the light
	// multiplies (the medal and computer screens, lava) - C00 is black, and it
	// glows with its colour as fully lit instead (q3stages.c program_emits)
	emission = max((header & Q3P_PROG_SELF_LIT) != 0u ? c10.rgb : c00.rgb, vec3(0));
	// Q3P_PROG_GLOW: the stage the .mat's texture_emissive names glows with what
	// shows of it - the max, not the sum, as a stage that already emits is in C00
	if (glow && !stage_emit)
		emission = max(emission, c10.rgb - cg.rgb);
	{
		// the material's emissive_factor x its light style, as get_material_info
		// - read again here rather than passed in and held through the loop
		uint index = material_id & MATERIAL_INDEX_MASK;
		float style = 1.0;
		uint light_style = (material_id & MATERIAL_LIGHT_STYLE_MASK) >> MATERIAL_LIGHT_STYLE_SHIFT;
		if ((material_id & MATERIAL_KIND_MASK) != MATERIAL_KIND_CAMERA && light_style != 0u)
			style = light_buffer.light_styles[light_style];
		float factor = unpackHalf2x16(light_buffer.material_table[index * MATERIAL_UINTS + 3]).y * style;
		// correct_emissive (path_tracer_rgen.h); none taken off a reflection map the
		// game adds whole (pt_q3_env_added_whole, global_ubo.h; Q3P_PROG_ADDED_ENV)
		// nor off a glow over a stage that covers all (pt_q3_covered_glow_in_numbers 1)
		float bias = ((global_ubo.pt_q3_env_added_whole > 0.0 && (header & Q3P_PROG_ADDED_ENV) != 0u)
			|| (covered_glow && global_ubo.pt_q3_covered_glow_in_numbers < 1.5))
			? 0.0 : EMISSIVE_TRANSFORM_BIAS;
		emission = max(emission + vec3(bias), vec3(0)) * factor;
		// stage<N>_emissive_factor: added, the material's factor left out
		if (stage_emit)
			emission += max(c10.rgb - cg.rgb + vec3(EMISSIVE_TRANSFORM_BIAS), vec3(0)) * style;
	}
	// (pt_q3_glow_in_numbers: nothing in such a program is lit - C10 is C00 put
	// together as light - and it reflects none, as before)
	albedo = glow_in_numbers ? vec3(0) : max(c10.rgb - c00.rgb, vec3(0));

	if (translucent)
	{
		vec3 through = clamp(c11.rgb - c10.rgb, vec3(0), vec3(1));
		alpha = clamp(1.0 - (through.r + through.g + through.b) * (1.0 / 3.0), 0.0, 1.0);
		// pt_q3_through_tint: ... and in its colour (q3_program_through)
		if (tinted)
			q3_program_through = through;
		// what is left of the surface reflects the light that falls on it; the
		// split in primary_rays weights it by alpha again
		if (alpha > 0.01)
			albedo /= alpha;
		// The emission is NOT divided: C00 is already each layer x its own alpha,
		// and primary_rays / reflect_refract add it on both fields of the split -
		// x alpha on the one that stays, x (1 - alpha) on the one that goes
		// through (summed, or averaged at split_weight 2) - so it counts once. A
		// sheet shown as it is (q3stages.c A SEE-THROUGH SHEET AS IT IS) is all
		// emission, its albedo 0.
	}

	albedo = clamp(albedo, vec3(0), vec3(1));

	if (shine)
	{
		q3_shine_on = true;
		// Quake III's shiny panels show their reflection map at 30-50%: that much
		// already reads as a polished surface
		q3_shine = clamp(2.0 * share, 0.0, 1.0);
		q3_shine_metal = shine_metal;
	}
	return true;
}

#endif // Q3_STAGES_GLSL_
