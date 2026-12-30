/*
Copyright (C) 2018 Christoph Schied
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

// ========================================================================== //
// WHAT A SURFACE'S LIGHT IS MADE INTO BEFORE IT MEETS ITS TEXTURE, and an Enemy
// Territory map's fog over the result. It belongs to composing the picture, and
// two shaders do that: asvgf_atrous.comp with A-SVGF, compositing.comp without
// it (DLSS Ray Reconstruction, the reference mode). These lived in the first
// alone, so with Ray Reconstruction on the maps lost their baked fill, their
// models' light, the exact curve and their whole-map fog (2026-12-16).
//
// Needs global_ubo.h, global_textures.h, utils.glsl and vertex_buffer.h.
// ========================================================================== //

#ifndef _Q3_COMPOSE_GLSL_
#define _Q3_COMPOSE_GLSL_

// (the map's fog over what is seen through glass: q3_fog_through_on)
#include "fog_q3.glsl"
// (a rain puddle's share of a surface: q3_shine_left, q3_shine_cap)
#include "wet_puddle.glsl"

/* THE GAME'S CURVE WORKED EXACTLY (global_ubo.h pt_light_exact). The light, as a
   share of full light as light, under which a texture of brightness `a` (as
   light) shows at `share` of its own numbers - which is how the game shows it
   in that share of full light. */
float q3_game_light(float a, float share)
{
	a = clamp(a, 0.002, 1.0);
	return srgb_to_linear(linear_to_srgb(a) * clamp(share, 0.0, 1.0)) / a;
}

// ... and the power that is of the share, for a light's colour (its channels as shares of its brightest)
/* AN ENEMY TERRITORY MAP'S FOG AS THE GAME BLENDS IT (pt_fog_q3_exact,
   global_ubo.h): the share of the fog's number over the picture's, for what
   lies `depth` along the view's own axis - that depth over the fog's far
   distance (fog.c: density.w is 1 / that distance, density.y 1 = the sky is
   left clear, 2 = the sky too, 3 = the sky as the game fogs it, q3_whole_map_fog
   below). `sky`: what is there is the sky; `sky_d`: there, for 3, the depth of
   the game's sky box over the fog's distance (q3_whole_map_fog works it out).
   `lin`: the same depth over the far distance as it is, in a straight line
   and without the steps below, 1 at the far distance and past it - the game
   fades a blended or added card by that, and draws nothing past it
   (q3_compose_fog_effects, below). */
float q3_whole_map_fog_at(float depth, bool sky, float sky_d, out vec3 color, out float lin)
{
	float f = 0.0;
	color = vec3(0.0);
	lin = 0.0;
	for (int i = 0; i < MAX_FOG_VOLUMES; i++)
	{
		uint a = global_ubo.fog_volumes[i].is_active;
		if (a == 0u)
			break;
		if (a != 2u || global_ubo.fog_volumes[i].density.y == 0.0)
			continue;
		if (sky && global_ubo.fog_volumes[i].density.y == 1.0)
			continue;
		/* (The game reads the share from a picture 16 steps of distance wide
		   - etlegacy renderer/tr_image.c R_CreateFogImage: 270 x step / 16 x 15 / 16
		   of 255, none in the first step and all in the last - between the steps'
		   middles: nothing for the first 32nd of the distance, 0.9926 of the rest
		   from there, and the last tenth up to all of it. Measured in the game's
		   lightmap-only pictures of railgun and radar: 0.04 of fog at 0.07 of the
		   distance, 0.09 at 0.12, 0.34 at 0.37.) */
		/* (density.z above 0: the box held to the view's far distance, that over
		   the fog's - fog.c pt_fog_q3_sky_far) */
		float d = (sky && global_ubo.fog_volumes[i].density.y == 3.0)
			? sky_d * ((global_ubo.fog_volumes[i].density.z > 0.0) ? global_ubo.fog_volumes[i].density.z : 1.0)
			: depth * global_ubo.fog_volumes[i].density.w;
		float s = (sky && global_ubo.fog_volumes[i].density.y == 2.0) ? 1.0 : (d >= 0.96875) ? 1.0
			: (d > 0.90625) ? mix(0.8685, 1.0, (d - 0.90625) / 0.0625) : max(0.9926 * (d - 0.03125), 0.0);
		if (s > f)
		{
			f = s;
			color = global_ubo.fog_volumes[i].color;
		}
		lin = max(lin, clamp(d, 0.0, 1.0));
	}
	// the time of day (pt_q3_daytime, offline): the game's flat fog colour as the sky's light goes
	if (global_ubo.q3_daytime_sky.w > 0.0)
		color *= global_ubo.q3_daytime_sky.rgb;
	return f;
}

// ... for what the eye sees directly at `dist` along `dir` (`lin`: as above)
float q3_whole_map_fog_lin(vec3 dir, float dist, out vec3 color, out float lin)
{
	float along = abs(dot(dir, normalize(global_ubo.invV[2].xyz)));
	/* THE SKY AS THE GAME FOGS IT (density.y 3, 2026-12-17; bsp_q3.c
	   et_fog_over_sky says which maps). The game draws a fogged sky's clouds
	   on a box round the eye whose half-size is the fog's distance over 1.75
	   (tr_sky.c MakeSkyVec: the view's far distance, held to the fog's), and
	   lays the fog over them by the box's depth along the view like any other
	   surface's - and so over the far box behind them too, as its pass blends
	   over what is already on the screen: the whole sky pixel here, as composed
	   (radar has no far box anyway). The ray meets the box at 1 / (1.75 x the
	   direction's largest component) of the fog's distance, and the depth is
	   that along the view's own axis - 0.57 straight along a world axis, 0.81
	   at 45 degrees, at the middle of the screen. The same steps above make
	   that a share: radar's clouds, lightning and fog mask show about half
	   through its night fog, as in the game, where the whole fog hid them. 2
	   stays the whole fog: a sky that draws nothing of its own (railgun) is
	   the fog's colour in the game. (The box's floor, straight down, the game
	   draws neither clouds nor fog on; nobody looks down into a sky.) */
	float sky_d = along / (1.75 * max(max(abs(dir.x), abs(dir.y)), max(abs(dir.z), 1e-4)));
	return q3_whole_map_fog_at(dist * along,
		dist >= float(PRIMARY_RAY_T_MAX) - 1.0, sky_d, color, lin);
}

float q3_whole_map_fog(vec3 dir, float dist, out vec3 color)
{
	float lin;
	return q3_whole_map_fog_lin(dir, dist, color, lin);
}

/* One facing's picture of an Enemy Territory map's lightmap bake (q3_bake_*,
   below: THE LIGHTMAPS THEMSELVES) at a place in grid steps: smooth across the
   sheet's two ways, and between the two layers the third lies between. */
vec4 q3_bake_at(uint img, vec3 g, vec3 kb, float kacross, vec2 ksheet)
{
	g = clamp(g, vec3(0.0), kb - vec3(1.0));
	float z0 = floor(g.z), z1 = min(z0 + 1.0, kb.z - 1.0);
	vec2 uv0 = (vec2(mod(z0, kacross), floor(z0 / kacross)) * kb.xy + g.xy + vec2(0.5)) / ksheet;
	vec2 uv1 = (vec2(mod(z1, kacross), floor(z1 / kacross)) * kb.xy + g.xy + vec2(0.5)) / ksheet;
	return mix(global_textureLod(img, uv0, 0.0), global_textureLod(img, uv1, 0.0), g.z - z0);
}

float q3_game_power(float a, float share)
{
	if (global_ubo.pt_light_exact <= 0.0)
		return global_ubo.pt_light_curve;
	share = clamp(share, 0.01, 0.95);
	return log(q3_game_light(a, share)) / log(share);
}

/* ... AND A LIGHT'S COLOUR GIVEN IN THE COMPILER'S NUMBERS, AS LIGHT (2026-12-18;
   pt_q3_hue_exact, global_ubo.h). `hue`: its channels as shares of its
   brightest, which is `share` of full light; `base_color`: the surface's texture,
   as light. 0: the power above for the three channels, the texture's brightest
   channel's at that share - right where the screen's curve is a power, and the
   dim channels of a coloured light on a texture as dim in them lie low on it,
   near its straight part, where that power takes too much: et_mor's lamp-lit
   rooms (an amber lightmap, 1 0.7 0.4, on orange plaster and sand) showed blue
   at 16.8 where the game shows 24.8, green 47.0 for 50.2. Above 0: each channel
   by its own texture channel, as the game has it - after the curve on the
   composed light (q3_compose_light, below, channel by channel too) a surface lit
   by this alone shows decode(encode(texture) x share x hue) in each channel. */
vec3 q3_game_hue(vec3 hue, vec3 base_color, float share)
{
	if (global_ubo.pt_q3_hue_exact <= 0.0 || global_ubo.pt_light_exact <= 0.0)
		return pow(hue, vec3(q3_game_power(max(base_color.r, max(base_color.g, base_color.b)), share)));
	share = clamp(share, 0.0, 1.0);
	hue = clamp(hue, vec3(0.0), vec3(1.0));
	const vec3 whole = vec3(q3_game_light(base_color.r, share), q3_game_light(base_color.g, share),
		q3_game_light(base_color.b, share));
	const vec3 part = vec3(q3_game_light(base_color.r, share * hue.r), q3_game_light(base_color.g, share * hue.g),
		q3_game_light(base_color.b, share * hue.b));
	return part / max(whole, vec3(1e-8));
}

/* THE MAP'S OWN LIGHTMAP AT THE SURFACE SEEN (2026-12-17; pt_q3_lightmap,
   global_ubo.h q3_lightmap_*; vkpt bsp_mesh.c THE LIGHTMAPS THEMSELVES). Where
   the eye's ray met a surface that has a lightmap - the world's, or a brush
   entity's, which is a range of the world's own primitives from its
   render_prim_offset - its place on the page, put together from the
   primitive's corners by the hit's barycentrics. Both are the visibility
   buffer's, which reflect_refract.rgen leaves as what is seen through glass or
   water. `at`: that place in the pages' picture, in texels; `cell`: the page's
   square there, its two corners. False: no lightmap there - a model, a
   surface the compiler lit at its corners, a map with none made. */
bool q3_lightmap_place(ivec2 ipos, out vec2 at, out vec4 cell)
{
	at = vec2(0.0);
	cell = vec4(0.0);
	if (global_ubo.pt_q3_lightmap <= 0.0 || global_ubo.q3_lightmap_images.x < 0.5)
		return false;
	const uvec2 vis = texelFetch(TEX_PT_VISBUF_PRIM_A, ipos, 0).xy;
	uint prim = vis.y;
	if (vis.x != ~0u)
	{
		if (vis.x >= MAX_MODEL_INSTANCES
			|| instance_buffer.model_instances[vis.x].source_buffer_idx != VERTEX_BUFFER_WORLD
			|| instance_buffer.model_instances[vis.x].render_buffer_idx != VERTEX_BUFFER_WORLD)
			return false;
		prim += instance_buffer.model_instances[vis.x].render_prim_offset;
	}
	if (float(prim) >= global_ubo.q3_lightmap_images.w)
		return false;
	// (four texels a primitive: its page + 1, then each corner's place, 16 bits a way)
	const uint data = uint(global_ubo.q3_lightmap_images.y + 0.5);
	const uint data_w = max(uint(global_ubo.q3_lightmap_images.z + 0.5), 1u);
	uint word[4];
	for (uint k = 0u; k < 4u; k++)
	{
		const uint i = prim * 4u + k;
		word[k] = packUnorm4x8(global_texelFetch(data, ivec2(i % data_w, i / data_w)));
	}
	const uint page = word[0] & 0xffffu;
	if (page == 0u)
		return false;
	const vec2 bary = texelFetch(TEX_PT_VISBUF_BARY_A, ipos, 0).xy;
	const vec2 st = unpackUnorm2x16(word[1]) * (1.0 - bary.x - bary.y)
		+ unpackUnorm2x16(word[2]) * bary.x + unpackUnorm2x16(word[3]) * bary.y;
	const float side = global_ubo.q3_lightmap_layout.x;
	const float across = max(global_ubo.q3_lightmap_layout.y, 1.0);
	const vec2 corner = vec2(mod(float(page - 1u), across), floor(float(page - 1u) / across)) * side;
	cell = vec4(corner, corner + vec2(side));
	at = corner + clamp(st, vec2(0.0), vec2(1.0)) * side;
	return true;
}

/* ... OR THAT IT HAS NONE: A SURFACE THE COMPILER LIT AT ITS CORNERS
   (pt_q3_minlight_vertex, global_ubo.h). True where the surface seen is the
   world's or a brush entity's and its primitive has no page: a face whose
   lightmap the compiler swapped for its corners' colours (-approx), a
   misc_model, a surface with no lightmap. False where that is not known: a
   model, a primitive past the pictures, pt_q3_lightmap 0. */
bool q3_lit_at_corners(ivec2 ipos)
{
	if (global_ubo.pt_q3_lightmap <= 0.0 || global_ubo.q3_lightmap_images.x < 0.5)
		return false;
	const uvec2 vis = texelFetch(TEX_PT_VISBUF_PRIM_A, ipos, 0).xy;
	uint prim = vis.y;
	if (vis.x != ~0u)
	{
		if (vis.x >= MAX_MODEL_INSTANCES
			|| instance_buffer.model_instances[vis.x].source_buffer_idx != VERTEX_BUFFER_WORLD
			|| instance_buffer.model_instances[vis.x].render_buffer_idx != VERTEX_BUFFER_WORLD)
			return false;
		prim += instance_buffer.model_instances[vis.x].render_prim_offset;
	}
	if (float(prim) >= global_ubo.q3_lightmap_images.w)
		return false;
	// (its first texel: the page + 1, 0 = none - q3_lightmap_place)
	const uint data = uint(global_ubo.q3_lightmap_images.y + 0.5);
	const uint data_w = max(uint(global_ubo.q3_lightmap_images.z + 0.5), 1u);
	const uint i = prim * 4u;
	return (packUnorm4x8(global_texelFetch(data, ivec2(i % data_w, i / data_w))) & 0xffffu) == 0u;
}

/* ... its light there: the four texels round `at`, each by its share, of them
   those that a surface was drawn on alone (their fourth number is not 0 - the
   compiler leaves black between its surfaces, and read through it darkened
   every surface's edge). The game reads the page so, smooth and clamped at its
   edge. rgb: the light as the game shows it, 1 = full light, times a - how much
   of the four's share was a surface's; as the volume's pictures are, so that
   rgb / a is the light and a how far it is known. */
vec4 q3_lightmap_read(uint atlas, vec2 at, vec4 cell)
{
	const vec2 p = clamp(at, cell.xy + vec2(0.5), cell.zw - vec2(0.5)) - vec2(0.5);
	const ivec2 i0 = ivec2(floor(p));
	const ivec2 last = ivec2(cell.zw) - ivec2(1);
	const vec2 f = p - vec2(i0);
	vec4 sum = vec4(0.0);
	for (int k = 0; k < 4; k++)
	{
		const ivec2 o = ivec2(k & 1, k >> 1);
		const vec4 t = global_texelFetch(atlas, min(i0 + o, last));
		if (t.a > 0.0)
			sum += vec4(t.rgb, 1.0) * ((o.x != 0) ? f.x : 1.0 - f.x) * ((o.y != 0) ? f.y : 1.0 - f.y);
	}
	return sum;
}

/* ... and the least and the most of it round about (pt_q3_lightmap_edge): `peak`
   (the light at `at`, its brightest channel), the texel nearest `at`, and the
   texels `reach` away from that one along the page's two ways - along the
   surface - each by its brightest channel. Only those of the same surface of the
   file as the texel nearest `at` count: the page has other surfaces' texels
   right beside its own, as bright or as dark as they happen to be. False when
   that texel is none's. */
bool q3_lightmap_edges(uint atlas, vec2 at, vec4 cell, float reach, float peak, out float e_lo, out float e_hi)
{
	e_lo = e_hi = peak;
	const ivec2 first = ivec2(cell.xy), last = ivec2(cell.zw) - ivec2(1);
	const ivec2 c = clamp(ivec2(floor(at)), first, last);
	const vec4 here = global_texelFetch(atlas, c);
	if (here.a <= 0.0)
		return false;
	const int r = clamp(int(reach + 0.5), 1, 16);
	for (int k = 0; k < 5; k++)
	{
		const ivec2 q = c + ((k == 1) ? ivec2(r, 0) : (k == 2) ? ivec2(-r, 0) : (k == 3) ? ivec2(0, r) : (k == 4) ? ivec2(0, -r) : ivec2(0));
		if (any(lessThan(q, first)) || any(greaterThan(q, last)))
			continue;
		const vec4 t = (k == 0) ? here : global_texelFetch(atlas, q);
		if (abs(t.a - here.a) > 0.5 / 255.0)
			continue;
		const float t_peak = max(t.r, max(t.g, t.b));
		e_lo = min(e_lo, t_peak);
		e_hi = max(e_hi, t_peak);
	}
	return true;
}

/* How much the trace decides where the lightmap steps from e_lo to e_hi round a
   surface (pt_q3_bake_fill_edge on the volume, pt_q3_lightmap_edge on the
   lightmap itself): where the light grid's light there comes from open sky
   (`way_open`), the step is a third and more, and the light is bright. Why each,
   in q3_compose_light: WHERE THE LIGHTMAP HAS AN EDGE. */
float q3_bake_edge_gate(float way_open, float e_lo, float e_hi)
{
	return smoothstep(0.3, 0.7, way_open) * smoothstep(1.3, 1.8, e_hi / max(e_lo, 1e-4))
		* smoothstep(0.6, 0.9, e_hi * global_ubo.q3_bake_origin.w);
}

// how much of a light the map never had (global_ubo.h q3_flash) could reach `on`
float q3_flash_leave(vec3 on, vec3 normal)
{
	float leave = 0.0;
	for (int fl = 0; fl < 8; fl++)
	{
		vec3 fc = global_ubo.q3_flash[fl * 2 + 1].rgb;
		const float freach = global_ubo.q3_flash[fl * 2 + 1].w;	// > 0: falls off to nothing there (q3stages.c)
		float fpeak = max(fc.r, max(fc.g, fc.b));
		if (fpeak <= 0.0)
			break;
		// (one GL1 lays, untraced, needs no leave: THE GAME'S LIGHTNING, q3_gl1_dlights)
		if (freach < 0.0)
			continue;
		vec4 fp = global_ubo.q3_flash[fl * 2];
		vec3 to = fp.xyz - on;
		float d2 = max(dot(to, to), fp.w * fp.w);
		float lv = 2.0 * fpeak * fp.w * fp.w / d2 * max(dot(normal, to) * inversesqrt(d2), 0.25);
		// (a light with a reach, as light_sampling.h sphere_light_reach has it)
		if (freach > 0.0)
		{
			const float x = sqrt(d2) / freach;
			lv *= x < 1.0 ? 6.75 * x * x * (1.0 - x) : 0.0;
		}
		leave += lv;
	}
	return leave;
}

/* THE CORNERS OF THE SURFACE SEEN (constants.h THE CORNER CHANNEL): the spare
   half of the custom field at each corner of the triangle the eye sees at this
   pixel, false where it saw none. The triangle is the visibility buffer's, read
   again as A MODEL'S OWN LIGHT reads its instance below: the world's; a brush
   model's, whose triangles are the world's too (a door, a breakable fence); or
   a model's, in the buffer its instance is drawn from - a face q3deform.c
   moves carries its corners' own light there beside its motion (vkpt
   q3deform.c THE CORNERS' OWN LIGHT), and every other model 0 or a blood
   film's depth, which no rule below takes for a light. This pass runs after
   the screen's picture is made and has no other way back to the hit. */
bool q3_seen_corners(ivec2 ipos, out vec3 w)
{
	w = vec3(0.0);
	const uvec2 vis = texelFetch(TEX_PT_VISBUF_PRIM_A, ipos, 0).xy;
	// (~0u twice: a pixel the Quake III programs' first pass left to the second, primary_rays.rgen PROGRAM_PIXEL)
	if (vis.y == ~0u)
		return false;
	uint buffer_idx = VERTEX_BUFFER_WORLD;
	uint prim = vis.y;
	if (vis.x != ~0u)
	{
		if (vis.x >= MAX_MODEL_INSTANCES)
			return false;
		buffer_idx = instance_buffer.model_instances[vis.x].render_buffer_idx;
		prim += instance_buffer.model_instances[vis.x].render_prim_offset;
	}
	w = vec3(unpackHalf2x16(primitive_buffers[nonuniformEXT(buffer_idx)].primitives[prim].custom0.y).y,
		unpackHalf2x16(primitive_buffers[nonuniformEXT(buffer_idx)].primitives[prim].custom1.y).y,
		unpackHalf2x16(primitive_buffers[nonuniformEXT(buffer_idx)].primitives[prim].custom2.y).y);
	return true;
}

/* ENEMY TERRITORY'S DLIGHTS AS GL1 LAYS THEM (2026-12-22; client etl.c FLASH
   LIGHT, GL1, etl_dlights_gl1; q3stages.c q3_flash_upload: global_ubo.q3_flash
   entries with .w < 0, first; review_day/fixes/light15). GL1's dynamic light pass
   (tr_shade.c DynamicLightSinglePass, r_dynamiclight 1) works at the corners of
   each triangle of a lit surface: for each light, intensity x (1 - |dx| / R) x
   (1 - |dy| / R) x (1 - |dz| / R) - a box round it, R its radius (320 for a
   muzzle, 512 or 320 for an explosion), with no facing and no shadow: a floor
   under a gun and the wall it is fired at alike, either side - left out under
   1/128, at most 1; the lights' colours x that summed, at most 1 (a byte); that
   blended across the triangle, and the surface's own numbers x (1 + it). Here:
   the factor m of that, at the corners of the world's triangle the eye sees
   (its corners are in the world's own place) and at the pixel where it is a
   brush model's or a model's, or where the light asks for it (a radius below
   0: dlight_t.gl1_smooth). `at`: the pixel's place. */
float q3_gl1_box(vec3 p, vec4 fp, float intensity)
{
	const vec3 d = vec3(1.0) - abs(p - fp.xyz) / abs(fp.w);
	if (d.x <= 0.0 || d.y <= 0.0 || d.z <= 0.0)
		return 0.0;
	const float m = intensity * d.x * d.y * d.z;
	return (m < 1.0 / 128.0) ? 0.0 : min(m, 1.0);
}

vec3 q3_gl1_dlights(ivec2 ipos, vec3 at)
{
	if (!(global_ubo.q3_flash[1].w < 0.0))
		return vec3(0.0);
	bool corners = false;
	vec3 p0 = at, p1 = at, p2 = at, bary = vec3(1.0, 0.0, 0.0);
	const uvec2 vis = texelFetch(TEX_PT_VISBUF_PRIM_A, ipos, 0).xy;
	if (vis.y != ~0u && vis.x == ~0u)
	{
		p0 = primitive_buffers[nonuniformEXT(VERTEX_BUFFER_WORLD)].primitives[vis.y].pos0;
		p1 = primitive_buffers[nonuniformEXT(VERTEX_BUFFER_WORLD)].primitives[vis.y].pos1;
		p2 = primitive_buffers[nonuniformEXT(VERTEX_BUFFER_WORLD)].primitives[vis.y].pos2;
		bary.yz = texelFetch(TEX_PT_VISBUF_BARY_A, ipos, 0).xy;
		bary.x = 1.0 - bary.y - bary.z;
		bary = max(bary, vec3(0.0));
		bary /= max(bary.x + bary.y + bary.z, 1e-4);
		corners = true;
	}
	vec3 c0 = vec3(0.0), c1 = vec3(0.0), c2 = vec3(0.0), cp = vec3(0.0);
	for (int fl = 0; fl < 8; fl++)
	{
		const vec4 fc = global_ubo.q3_flash[fl * 2 + 1];
		if (!(fc.w < 0.0))
			break;
		const vec4 fp = global_ubo.q3_flash[fl * 2];
		// (light17) the strongest one's shadow, where pt_q3_gl1_shadow traced it
		// (direct_lighting.rgen GL1 FLASH SHADOW): its factor x (1 - s x hidden),
		// never below the unflashed surface
		vec3 colour = fc.rgb;
		if (fl == 0 && global_ubo.pt_q3_gl1_shadow > 0.0)
			colour *= 1.0 - clamp(global_ubo.pt_q3_gl1_shadow, 0.0, 1.0) * clamp(imageLoad(IMG_PT_ALBEDO, ipos).a, 0.0, 1.0);
		if (corners && fp.w > 0.0)
		{
			c0 += colour * q3_gl1_box(p0, fp, -fc.w);
			c1 += colour * q3_gl1_box(p1, fp, -fc.w);
			c2 += colour * q3_gl1_box(p2, fp, -fc.w);
		}
		else
			cp += colour * q3_gl1_box(at, fp, -fc.w);
	}
	vec3 m = min(cp, vec3(1.0));
	if (corners)
		m += min(c0, vec3(1.0)) * bary.x + min(c1, vec3(1.0)) * bary.y + min(c2, vec3(1.0)) * bary.z;
	return m;
}

/* AN ENEMY TERRITORY CUT-OUT'S OWN LIGHT (pt_q3_own_light; common bsp_q3.c A
   CUT-OUT'S OWN LIGHT): the light the game shows on the surface the eye sees at
   this pixel, 0..1 of full light by its brightest channel - its triangle's
   corners' (vkpt bsp_mesh.c create_poly, constants.h Q3_OWN_LIGHT_BASE) blended
   across it as the game blends them - or below 0 where it has none. The world's
   or a brush model's triangle, or a swaying one's model (q3_seen_corners). */
float q3_own_light_at(ivec2 ipos)
{
	vec3 w;
	if (!q3_seen_corners(ipos, w))
		return -1.0;
	if (max(w.x, max(w.y, w.z)) > Q3_OWN_LIGHT_BELOW)
		return -1.0;
	// (from -4 down it is a foliage tuft's own light, a colour and not a share: q3_tuft_light below)
	if (min(w.x, min(w.y, w.z)) < Q3_OWN_LIGHT_BASE - 1.5)
		return -1.0;
	vec3 bary;
	bary.yz = texelFetch(TEX_PT_VISBUF_BARY_A, ipos, 0).xy;
	bary.x = 1.0 - bary.y - bary.z;
	// (held inside the triangle: the buffer's halves stray a little past its edges)
	bary = max(bary, vec3(0.0));
	bary /= max(bary.x + bary.y + bary.z, 1e-4);
	return clamp(Q3_OWN_LIGHT_BASE - dot(w, bary), 0.0, 1.0);
}

/* A TUFT'S OWN LIGHT (bsp_q3.c; map_et_tuft_light): whether what the eye sees
   here is a tuft of an Enemy Territory map's foliage, and its light - 0..1 of
   full light in each channel, as the bake keeps a lightmap's. A tuft is world
   geometry, or a swaying foliage shader's model (q3_seen_corners), and its
   triangle carries the light in its corners' custom_w, from -4 down to -7: a
   channel to a corner, -(4 + channel + share x 254 / 256) (bsp_mesh.c). Every
   other use of that half is above -4, and must stay there. */
bool q3_tuft_light(ivec2 ipos, out vec3 light)
{
	light = vec3(0.0);
	vec3 w;
	if (!q3_seen_corners(ipos, w) || w.x > -4.0)
		return false;
	w = -w;
	for (int k = 0; k < 3; k++)
	{
		const float channel = floor(w[k]);
		if (channel < 4.0 || channel > 6.0)
			return false;
		light[int(channel) - 4] = round((w[k] - channel) * 256.0) / 254.0;
	}
	return true;
}

/* The light of a surface (`lit`: both channels, each x its flt_scale) under the
   map's rules: the least it shows, the most, the game's curve. The result is
   given as  light x mul + add,  so that the rules can be worked out from a light
   with little noise in it and then done to one with much: they bend and clip,
   and done to raw samples one by one they change how bright the average is.
   Handed the pixel's own light, light x mul + add is exactly the rules' result. */
// (what the most - the bake's, a cut-out's own, a model's - left of the light at
// the last call, 1 = all of it; not the game's curve: compositing.comp
// pt_q3_compose_calm)
float q3_light_held = 1.0;
// (... and how much room the rules leave the trace at the last call, whatever
// it brings: (what they give for an endless trace - what they give for none) /
// the first, from the brightest channels; 1 = all, where nothing holds the
// light, 0 = none, where a lightmap or a model's own light is both its least
// and its most. The leave for a gun's flash is room. Not the game's curve, nor
// the clip at full light: compositing.comp pt_q3_compose_calm_span)
float q3_light_span = 1.0;

void q3_compose_light(ivec2 ipos, vec3 normal, vec3 base_color, vec3 lit, out vec3 mul, out vec3 add)
{
	mul = vec3(1.0);
	add = vec3(0.0);
	q3_light_held = 1.0;
	// (that room: the light with no trace, the most - below 0 none - and how much that most holds)
	float span_lo = 0.0, span_hi = -1.0, span_t = 1.0;
	// (how much this place's light is the open sky's and the sun's, for the time of day below)
	float day_open = 0.0;
#define Q3_LIGHT_ADD(x) { vec3 q3_more = (x); lit += q3_more; add += q3_more; }
#define Q3_LIGHT_TIMES(x) { lit *= (x); mul *= (x); add *= (x); }

	/* THE BAKE AS FILL LIGHT (global_ubo.h q3_fill_origin; q3stages.c): an Enemy
	   Territory map's light grid, where the surface is, as the least light it
	   shows - in the compiler's units, under the game's curve (below). The
	   point is taken a little off the surface, into the room. */
	if (global_ubo.q3_fill_origin.w > 0.0 && global_ubo.pt_maxlight > 0.0
		&& abs(texelFetch(TEX_PT_VIEW_DEPTH_A, ipos, 0).x) < float(PRIMARY_RAY_T_MAX) - 1.0)
	{
		/* (How far into the room: pt_q3_grid_fill_reach of a grid cell along
		   the normal, 12 units at least. At 12 units a floor is read half
		   from the layer of points under it - radar's barracks floor, whose
		   room has 110 at every point, gets the 27 to 60 from beneath mixed
		   in, and half a cell in took that view from 0.70 to 0.81. But half
		   a cell in is also nearer the room's lamp than the surface is, and
		   an Enemy Territory light loses a unit for every unit of distance:
		   etl_supply's room went to 1.24, goldrush's bank to 1.31, and over
		   32 views it was worse. Taking the line through two such readings
		   back to the surface was worse again. So 0, the 12 units, in
		   et.cfg.) */
		vec3 fill_in = max(vec3(12.0), global_ubo.q3_fill_more.x / max(global_ubo.q3_fill_cell.xyz, vec3(1e-4)));
		vec3 at = global_ubo.cam_pos.xyz + texelFetch(TEX_PT_VIEW_DIRECTION, ipos, 0).xyz * abs(texelFetch(TEX_PT_VIEW_DEPTH_A, ipos, 0).x)
			+ normal * fill_in;
		vec3 nb = global_ubo.q3_fill_bounds.xyz;
		vec3 g = clamp((at - global_ubo.q3_fill_origin.xyz) * global_ubo.q3_fill_cell.xyz, vec3(0.0), nb - vec3(1.0));
		float across = max(global_ubo.q3_fill_bounds.w, 1.0);
		vec2 sheet = vec2(across * nb.x, ceil(nb.z / across) * nb.y);
		uint fill_amb = uint(global_ubo.q3_fill_images.x + 0.5), fill_dir = uint(global_ubo.q3_fill_images.y + 0.5),
			fill_way = uint(global_ubo.q3_fill_images.z + 0.5);
		float z0 = floor(g.z), z1 = min(z0 + 1.0, nb.z - 1.0);
		vec2 xy = g.xy + vec2(0.5);
		vec2 uv0 = (vec2(mod(z0, across), floor(z0 / across)) * nb.xy + xy) / sheet;
		vec2 uv1 = (vec2(mod(z1, across), floor(z1 / across)) * nb.xy + xy) / sheet;
		float fz = g.z - z0;
		// (the light added to every surface: four times the compiler's units)
		vec3 amb = mix(global_textureLod(fill_amb, uv0, 0.0).rgb, global_textureLod(fill_amb, uv1, 0.0).rgb, fz)
			* (255.0 / 256.0) * global_ubo.pt_maxlight;
		vec3 dir = mix(global_textureLod(fill_dir, uv0, 0.0).rgb, global_textureLod(fill_dir, uv1, 0.0).rgb, fz);
		vec3 way = mix(global_textureLod(fill_way, uv0, 0.0).rgb, global_textureLod(fill_way, uv1, 0.0).rgb, fz) * 2.0 - vec3(1.0);
		float way_len = length(way);
		// (this place's light is the sun's or the sky's: dynamiclights.c, the picture's fourth number)
		float way_open = mix(global_textureLod(fill_way, uv0, 0.0).a, global_textureLod(fill_way, uv1, 0.0).a, fz);
		day_open = way_open;
		// as a lightmap has a lamp's light: directed x how far the surface faces it
		// ... reaching round as a room's several lamps and its own walls do
		// (pt_q3_grid_fill_wrap, q3stages.c)
		float wrap = global_ubo.q3_fill_images.w;
		float facing = (way_len > 0.05) ? max((dot(normal, way / way_len) + wrap) / (1.0 + wrap), 0.0) : wrap / (1.0 + wrap);
		/* ... OR, WHERE THAT IS MORE, AS ONE LIGHT'S (pt_q3_grid_fill_hard,
		   q3_fill_cell.w; 2026-12-09). The grid's directed light is its
		   lights added as vectors, so on a surface turned squarely to it the
		   lightmap has AT LEAST all of it - exactly that where one light
		   does the lighting. The share above (pt_q3_grid_fill, 0.6 with the
		   wrap) is right for a room's walls and wrong there: radar's
		   barracks, whose roof let the moon through in the bake, has 110 of
		   moonlight at every point inside and the game shows its floor at
		   57, this 26. So the fill is the larger of the two. */
		float hard = (way_len > 0.05) ? global_ubo.q3_fill_cell.w * max(dot(normal, way / way_len), 0.0) : 0.0;
		// (twice the compiler's units: 128 of 255 is full light)
		vec3 fill = dir * max(facing * global_ubo.q3_fill_origin.w, hard) * (255.0 / 128.0) * global_ubo.pt_maxlight;
		// (the hue a cut-out's own light is given, below: the grid's here, the lightmaps' where they are known)
		vec3 own_hue = amb + fill;
		// (their colours are in the compiler's numbers: as light, under the curve below - q3_game_hue)
		float fill_peak = max(fill.r, max(fill.g, fill.b));
		if (global_ubo.pt_light_curve > 0.0 && fill_peak > 0.0)
			fill = q3_game_hue(fill / fill_peak, base_color, fill_peak / global_ubo.pt_maxlight) * fill_peak;
		float amb_peak = max(amb.r, max(amb.g, amb.b));
		if (global_ubo.pt_light_curve > 0.0 && amb_peak > 0.0)
			amb = q3_game_hue(amb / amb_peak, base_color, amb_peak / global_ubo.pt_maxlight) * amb_peak;
		vec3 least = amb + fill;
		float most_peak = -1.0, most_t = 0.0;
		// (the most is the bake's own - not a cut-out's own light's, nor a tuft's: pt_q3_bake_fill_most_floor)
		bool most_bake = false;
		// (the most by channel, below 0 = by the brightest alone: pt_q3_bake_fill_most_rgb)
		vec3 most_rgb = vec3(-1.0);
		/* ... AND THE LIGHTMAPS THEMSELVES, WHERE THEY ARE KNOWN (q3_bake_*,
		   pt_q3_bake_fill; q3stages.c THE LIGHTMAPS AS FILL LIGHT). The map's
		   lightmap light by place and by the way a surface faces, six
		   pictures: read at the surface itself, for the three ways its normal
		   has a share of, each weighted by that share. A picture's alpha is
		   whether a surface was there, and its colour is 0 where none was, so
		   the mix over the points round about is of the known ones only.
		   255 = full light. The least light is then the larger of this and
		   the grid's - or this alone (q3_bake_cell.w). */
		if (global_ubo.q3_bake_origin.w > 0.0)
		{
			vec3 on = at - normal * fill_in;
			vec3 kb = global_ubo.q3_bake_bounds.xyz;
			vec3 kg = clamp((on - global_ubo.q3_bake_origin.xyz) * global_ubo.q3_bake_cell.xyz, vec3(0.0), kb - vec3(1.0));
			float kacross = max(global_ubo.q3_bake_bounds.w, 1.0);
			vec2 ksheet = vec2(kacross * kb.x, ceil(kb.z / kacross) * kb.y);
			float k0 = floor(kg.z), k1 = min(k0 + 1.0, kb.z - 1.0), kf = kg.z - k0;
			/* (Each way's picture is read at the NEAREST point along that way
			   and smoothly along the other two: across a surface's own way
			   lie other surfaces - the floor below, the far side of a wall's
			   room - and along it lies the same surface. The points are set
			   a fifth of a step off the light grid's, so that floors and
			   walls built on the mapper's grid do not lie midway between
			   two: dynamiclights.c.) */
			vec3 kr = floor(kg + vec3(0.5));
	#define Q3_BAKE_UV(px, py, layer) ((vec2(mod(layer, kacross), floor((layer) / kacross)) * kb.xy + vec2(px, py) + vec2(0.5)) / ksheet)
			uint kx = uint((normal.x >= 0.0 ? global_ubo.q3_bake_images_a.x : global_ubo.q3_bake_images_a.y) + 0.5);
			uint ky = uint((normal.y >= 0.0 ? global_ubo.q3_bake_images_a.z : global_ubo.q3_bake_images_a.w) + 0.5);
			uint kz = uint((normal.z >= 0.0 ? global_ubo.q3_bake_images_b.x : global_ubo.q3_bake_images_b.y) + 0.5);
			vec3 kw = normal * normal;
			vec4 had = kw.x * mix(global_textureLod(kx, Q3_BAKE_UV(kr.x, kg.y, k0), 0.0), global_textureLod(kx, Q3_BAKE_UV(kr.x, kg.y, k1), 0.0), kf)
				+ kw.y * mix(global_textureLod(ky, Q3_BAKE_UV(kg.x, kr.y, k0), 0.0), global_textureLod(ky, Q3_BAKE_UV(kg.x, kr.y, k1), 0.0), kf)
				+ kw.z * global_textureLod(kz, Q3_BAKE_UV(kg.x, kg.y, kr.z), 0.0);
	#undef Q3_BAKE_UV
			/* ... OR, WHERE THE SURFACE SEEN HAS ONE, ITS OWN LIGHTMAP (pt_q3_lightmap;
			   THE MAP'S OWN LIGHTMAP, above): the texels where the ray met it, as
			   the game shows them, instead of the lightmaps gathered round about -
			   a point every 21 to 72 units, which kept nothing smaller than two of
			   them: etl_bergen's sunlit rectangle in the bunk room, the stripes its
			   glass roof throws, etl_ice's fir shadow on the cliff (2026-12-17).
			   Everything below - the curve, the least and the most, the trace
			   deciding at an edge - is done to it as it was to the volume's. */
			const uint lm_atlas = uint(global_ubo.q3_lightmap_images.x + 0.5);
			vec2 lm_at;
			vec4 lm_cell;
			bool lm_seen = q3_lightmap_place(ipos, lm_at, lm_cell);
			if (lm_seen)
			{
				const vec4 lm_had = q3_lightmap_read(lm_atlas, lm_at, lm_cell);
				lm_seen = lm_had.a > 0.02;
				if (lm_seen)
					had = lm_had;
			}
			if (had.a > 0.02)
			{
				own_hue = had.rgb / had.a;
				vec3 baked = had.rgb / had.a * global_ubo.q3_bake_origin.w * global_ubo.pt_maxlight;
				// (its colour is in the compiler's numbers, as the grid's is)
				float baked_peak = max(baked.r, max(baked.g, baked.b));
				if (global_ubo.pt_light_curve > 0.0 && baked_peak > 0.0)
					baked = q3_game_hue(baked / baked_peak, base_color, baked_peak / global_ubo.pt_maxlight) * baked_peak;
				/* ... AND WHERE THE LIGHTMAP HAS AN EDGE, THE TRACE DECIDES
				   (pt_q3_bake_fill_edge, global_ubo.h). The least and the most
				   of the bake a little way to each side along the surface - in
				   the picture of the way it faces most - as shares of the bake
				   here: the floor is the bake x the lesser, the ceiling the
				   bake x the greater. On even ground both are 1. */
				float edge_lo = 1.0, edge_hi = 1.0;
				if (lm_seen)
				{
					/* (On the lightmap's own texels: pt_q3_lightmap_edge of them to
					   each side, of the same surface. The gate is the volume's,
					   below - the sun's or the sky's light, a hard step, bright -
					   and keeps the traced sun's sharp shadows where the texels
					   would be blocks: 4 units on the etl_ maps, 16 on the stock
					   ones. etl_bergen's roof stripes, 0.41 to 0.56 of full light,
					   are under its brightness and stay the lightmap's.) */
					const float ec_peak = max(had.r, max(had.g, had.b)) / had.a;
					float e_lo, e_hi;
					if (global_ubo.pt_q3_lightmap_edge > 0.0 && ec_peak > 0.0
						&& q3_lightmap_edges(lm_atlas, lm_at, lm_cell, global_ubo.pt_q3_lightmap_edge, ec_peak, e_lo, e_hi))
					{
						const float e_gate = q3_bake_edge_gate(way_open, e_lo, e_hi);
						edge_lo = mix(1.0, clamp(e_lo / ec_peak, 0.0, 1.0), e_gate);
						edge_hi = mix(1.0, clamp(e_hi / ec_peak, 1.0, 16.0), e_gate);
					}
				}
				else if (global_ubo.pt_q3_bake_fill_edge > 0.0)
				{
					vec3 es = min(vec3(1.0), global_ubo.pt_q3_bake_fill_edge * global_ubo.q3_bake_cell.xyz);
					bool ex = kw.x >= kw.y && kw.x >= kw.z, ey = !ex && kw.y >= kw.z;
					uint ei = ex ? kx : ey ? ky : kz;
					vec3 eg = ex ? vec3(kr.x, kg.y, kg.z) : ey ? vec3(kg.x, kr.y, kg.z) : vec3(kg.x, kg.y, kr.z);
					vec3 ea = ex ? vec3(0.0, es.y, 0.0) : vec3(es.x, 0.0, 0.0);
					vec3 eb = (ex || ey) ? vec3(0.0, 0.0, es.z) : vec3(0.0, es.y, 0.0);
					vec4 ec = q3_bake_at(ei, eg, kb, kacross, ksheet);
					float ec_peak = max(ec.r, max(ec.g, ec.b));
					if (ec.a > 0.25 && ec_peak > 0.0)
					{
						ec_peak /= ec.a;
						float e_lo = ec_peak, e_hi = ec_peak;
						for (int et = 0; et < 4; et++)
						{
							vec4 en = q3_bake_at(ei, eg + ((et == 0) ? ea : (et == 1) ? -ea : (et == 2) ? eb : -eb), kb, kacross, ksheet);
							if (en.a > 0.25)
							{
								float en_peak = max(en.r, max(en.g, en.b)) / en.a;
								e_lo = min(e_lo, en_peak);
								e_hi = max(e_hi, en_peak);
							}
						}
						/* (Only where the light is THE SUN'S OR THE SKY'S - where the
						   map's light grid has its light coming from open sky,
						   way_open above: those are the lights the trace has
						   exactly as the compiler had them. Let decide everywhere,
						   the trace darkened every room whose lamps' light it does
						   not have as the lightmap has it - a lamp's pool fades by
						   a fifth from one step to the next, and the floor sank
						   with it: etl_supply's rooms to 0.83 of the game's,
						   radar's to 0.81. Picked out by brightness and contrast
						   instead - near full light, well over the least - it still
						   took a tenth off rooms with a bright lamp and left half
						   the sun's edges soft; and by the grid's light coming the
						   sun's way it passed nowhere, the grid's way being the
						   sun's and the sky's together, 25 to 30 degrees off.) */
						/* (... and only at a HARD edge, the most a third and more over
						   the least: a lamp's pool out of doors fades slowly, the
						   trace has less of it than the lightmap, and etl_adlernest's
						   yards went to 0.90 of the game's without this.) */
						/* (... and of BRIGHT light, the most six tenths of full light
						   and more: etl_warbell's hall has the sky through its
						   windows, so its grid points count as open, and the pools
						   on its floor are the mapper's lights at the windows -
						   0.1 to 0.3 of full, of which the trace has less: the
						   floor went from 0.90 of the game's to 0.87.) */
						float e_gate = q3_bake_edge_gate(way_open, e_lo, e_hi);
						edge_lo = mix(1.0, clamp(e_lo / ec_peak, 0.0, 1.0), e_gate);
						edge_hi = mix(1.0, clamp(e_hi / ec_peak, 1.0, 16.0), e_gate);
					}
				}
				least = mix(least, (global_ubo.q3_bake_cell.w > 0.5) ? baked * edge_lo : max(least, baked * edge_lo), smoothstep(0.02, 0.25, had.a));
				/* ... AND THE MOST (pt_q3_bake_fill_most, q3_bake_images_b.z; _over, .w).
				   The lightmap is all the light the game had there, shadows
				   and all: what is traced over it is the same lights found
				   again - the sun, the sky, lamps guessed from the grid -
				   and where the trace has no shadow the bake has (battery's
				   dunes, whose shadow nothing in the map's own surfaces
				   casts) or guesses a lamp too strong, the surface came out
				   brighter than the game's. So what a surface shows is held
				   to this many times its lightmap's light and a little over
				   (a share of full light). 0 = no limit. */
				if (global_ubo.q3_bake_images_b.z > 0.0)
				{
					most_peak = baked_peak * edge_hi * global_ubo.q3_bake_images_b.z + global_ubo.q3_bake_images_b.w * global_ubo.pt_maxlight;
					/* (... and all that a light the map never had could give it - a
					   gun's flash, an explosion: global_ubo.h q3_flash, q3stages.c.
					   Unshadowed and doubled, facing it or not by a quarter: this
					   is leave to be lit, not light.) */
					const float most_flash = q3_flash_leave(on, normal);
					most_peak += most_flash;
					most_t = smoothstep(0.02, 0.25, had.a);
					most_bake = true;
					/* ... CHANNEL BY CHANNEL (pt_q3_bake_fill_most_rgb, global_ubo.h):
					   each channel held to that channel of the bake, with the same
					   share over and the same leave for a flash, so that a traced
					   light of another hue cannot lift the channels under the
					   bake's brightest one. */
					if (global_ubo.pt_q3_bake_fill_most_rgb > 0.0)
						most_rgb = baked * edge_hi * global_ubo.q3_bake_images_b.z
							+ vec3(global_ubo.q3_bake_images_b.w * global_ubo.pt_maxlight + most_flash);
				}
			}
		}
		/* ... OR, ON A CUT-OUT WITH A LIGHT OF ITS OWN, THAT (pt_q3_own_light,
		   q3_own_light_at above; 2026-12-17). The game lights ivy, a shrub, a
		   tree's leaves, a fence by their corners' colours alone, and the
		   lightmaps gathered here are another surface's: the wall the ivy
		   shades, darkened in the bake by the ivy's own shadow; the sand in full
		   sun under a shrub; nothing at all round a canopy. So where the surface
		   has its own light, that is the least it shows and - x
		   pt_q3_own_light_most, with the same leave for a gun's flash - the
		   most, in the place of the grid's and the lightmaps'. Its brightness
		   is the game's; its hue, which the corners have no room to carry, is
		   the lightmaps' here, or the grid's where they know nothing, under the
		   game's curve as theirs is. (pt_q3_bake_fill_only 2 shows it with the
		   lightmaps' light round it.) */
		if (global_ubo.pt_q3_own_light > 0.0)
		{
			const float own_share = q3_own_light_at(ipos);
			if (own_share >= 0.0)
			{
				const float own_hue_peak = max(own_hue.r, max(own_hue.g, own_hue.b));
				vec3 own = ((own_hue_peak > 1e-5) ? own_hue / own_hue_peak : vec3(1.0))
					* own_share * global_ubo.pt_q3_own_light * global_ubo.pt_maxlight;
				const float own_peak = max(own.r, max(own.g, own.b));
				if (global_ubo.pt_light_curve > 0.0 && own_peak > 0.0)
					own = q3_game_hue(own / own_peak, base_color, own_peak / global_ubo.pt_maxlight) * own_peak;
				least = own;
				most_peak = -1.0;
				most_t = 0.0;
				most_rgb = vec3(-1.0);
				most_bake = false;
				if (global_ubo.pt_q3_own_light_most > 0.0)
				{
					most_peak = own_peak * global_ubo.pt_q3_own_light_most + q3_flash_leave(at - normal * fill_in, normal);
					most_t = 1.0;
				}
			}
		}
		/* ... BUT A TUFT OF FOLIAGE HAS A LIGHT OF ITS OWN (bsp_q3.c A TUFT'S OWN
		   LIGHT, q3_tuft_light above): the light the compiler stored at its
		   foot, which the game shows on every blade of it. That is its least
		   light and its most, by the same rules as the lightmaps' - their scale,
		   the game's curve, the share over, a gun's flash let through - in
		   place of the lightmaps' read by place and facing. A blade's normal
		   lies nearly flat, and read the ground's picture (the one facing up)
		   with a twentieth to an eighth of its weight, none once turned to face
		   down: etl_beach's and radar's tufts were black where the game's are
		   the ground's tone. No edge: one light holds over the whole tuft. */
		vec3 tuft;
		if (global_ubo.q3_bake_origin.w > 0.0 && q3_tuft_light(ipos, tuft))
		{
			vec3 baked = tuft * global_ubo.q3_bake_origin.w * global_ubo.pt_maxlight;
			float baked_peak = max(baked.r, max(baked.g, baked.b));
			if (global_ubo.pt_light_curve > 0.0 && baked_peak > 0.0)
				baked = q3_game_hue(baked / baked_peak, base_color, baked_peak / global_ubo.pt_maxlight) * baked_peak;
			least = (global_ubo.q3_bake_cell.w > 0.5) ? baked : max(amb + fill, baked);
			// (whatever most the rules above found here was another surface's, or another rule's)
			most_peak = -1.0;
			most_t = 0.0;
			most_rgb = vec3(-1.0);
			most_bake = false;
			if (global_ubo.q3_bake_images_b.z > 0.0)
			{
				most_peak = baked_peak * global_ubo.q3_bake_images_b.z + global_ubo.q3_bake_images_b.w * global_ubo.pt_maxlight
					+ q3_flash_leave(at - normal * fill_in, normal);
				most_t = 1.0;
			}
		}
		/* ... UNDER ENEMY TERRITORY'S SMOKE, LESS OF ITS SUN (plan 11.3, pt_q3_smoke_light, offline;
		   client etl.c VOLUMETRIC SMOKE): the bake has the sun's light in it, and the smoke between a
		   surface and the sun takes its share of that away - pt_q3_smoke_shadow x the open sky's share
		   of this place's light x how squarely it faces the sun - as it dims the traced sun
		   (get_sunlight). A soft shadow under the cloud; none where no smoke is (online: never). */
		if (global_ubo.q3_smoke_info.x > 0.0 && global_ubo.q3_smoke_info.y > 0.0 && global_ubo.sun_visible != 0)
		{
			const float sun_facing = smoothstep(0.0, 0.25, dot(normal, global_ubo.sun_direction));
			const float sun_share = clamp(global_ubo.q3_smoke_info.y * day_open * sun_facing, 0.0, 1.0);
			if (sun_share > 0.0)
				least *= 1.0 - sun_share * (1.0 - q3_smoke_transmittance(at - normal * (fill_in - 1.0), global_ubo.sun_direction));
		}
		// (with no trace the light is the larger of the two, and the most is the most)
		{
			const vec3 span_none = max(amb, least);
			span_lo = max(span_none.r, max(span_none.g, span_none.b));
			if (most_peak >= 0.0)
			{
				span_hi = most_peak;
				span_t = most_t;
			}
		}
		// the added light is added; the bake's light is the least there is over it
		Q3_LIGHT_ADD(amb)
		Q3_LIGHT_ADD(max(least - lit, vec3(0.0)))
		if (most_peak >= 0.0)
		{
			vec3 now3 = max(lit, vec3(0.0));
			float now_peak = max(now3.r, max(now3.g, now3.b));
			/* (Channel by channel where the bake gave one, pt_q3_bake_fill_most_rgb:
			   the least is the bake's channel by channel already, and held by its
			   brightest alone the rest came out whiter than the bake and brighter
			   - etl_sp_delivery's rail ties in the sun, a bluish lightmap and a
			   warmer trace, 1.4% over their own lightmap, its grass and mud
			   1.0 to 1.4%. With the least and the most one, this is the lightmap.) */
			if (most_rgb.x >= 0.0)
			{
				vec3 held3 = mix(vec3(1.0), min(vec3(1.0), most_rgb / max(now3, vec3(1e-8))), most_t);
				Q3_LIGHT_TIMES(held3)
				q3_light_held = min(held3.r, min(held3.g, held3.b));
			}
			else if (now_peak > most_peak)
			{
				float held = mix(1.0, most_peak / now_peak, most_t);
				Q3_LIGHT_TIMES(held)
				q3_light_held = held;
				/* ... AND NO CHANNEL UNDER ITS LEAST (pt_q3_bake_fill_most_floor,
				   global_ubo.h; 2026-12-18). One factor for the three took the
				   channels under the trace's brightest one down with it, and
				   where the trace is of another hue than the bake, under the
				   bake: pirates' alley wall, grey-blue in its lightmap, with a
				   red lantern's light traced over it (pt_q3_surfacelight) kept
				   its red and lost a tenth of its green and blue - red-magenta
				   where the game shows it grey. Those channels come back up to
				   the least, never past the brightest one as held. Only where
				   the most is the bake's, as pt_q3_bake_fill_most_rgb: a
				   cut-out's own light and a tuft's keep theirs. */
				if (global_ubo.pt_q3_bake_fill_most_floor > 0.0 && most_bake)
					Q3_LIGHT_ADD(max(min(least, vec3(now_peak * held)) - max(lit, vec3(0.0)), vec3(0.0)))
			}
		}
		// (pt_q3_bake_fill_only 2, to look at it: the least light alone, as if nothing were traced)
		if (global_ubo.q3_bake_cell.w > 1.5)
		{
			// (3 and 4, to check the picture against the game's own arithmetic: every
			// surface in full light - its texture as it is - and in half of it)
			// (... and 5: no light at all - what still shows is not a surface's light)
			if (global_ubo.q3_bake_cell.w > 2.5)
				least = vec3(global_ubo.pt_maxlight * ((global_ubo.q3_bake_cell.w > 4.5 && global_ubo.q3_bake_cell.w < 5.5) ? 0.0 : (global_ubo.q3_bake_cell.w > 3.5 && global_ubo.q3_bake_cell.w < 4.5) ? 0.5 : 1.0));
			lit = add = least;
			mul = vec3(0.0);
		}
	}

	/* AN ENEMY TERRITORY MODEL'S OWN LIGHT (2026-12-11; client etl.c
	   etl_model_light, constants.h Q3_MODEL_LIGHT_FLAG). The game lights a
	   model from the light grid alone: ambient + directed x how far the
	   surface faces the way it comes, up to full light, a far player's
	   hilight in the ambient - so that, x pt_q3_model_light, is the least
	   light a model shows, in the compiler's units and under the game's
	   curve as the fill above. The traced light shows where there is more.
	   Without it a player on goldrush's square stood out darker against the
	   lit street than the game's: 20 to its 29 near, 14 to its 31 far, where
	   the game lifts him by half of full light (Step 7 parity). */
	bool model_held = false;
	if (global_ubo.pt_q3_model_light > 0.0 && global_ubo.pt_maxlight > 0.0
		&& abs(texelFetch(TEX_PT_VIEW_DEPTH_A, ipos, 0).x) < float(PRIMARY_RAY_T_MAX) - 1.0)
	{
		const uint inst = texelFetch(TEX_PT_VISBUF_PRIM_A, ipos, 0).x;
		if (inst != ~0u && (instance_buffer.model_instances[inst].instance_pad0 & Q3_MODEL_LIGHT_FLAG) != 0u)
		{
			const vec2 amb_rg = unpackUnorm2x16(instance_buffer.model_instances[inst].instance_pad1);
			const vec2 amb_b_dir_r = unpackUnorm2x16(instance_buffer.model_instances[inst].instance_pad2);
			const vec2 dir_gb = unpackUnorm2x16(floatBitsToUint(instance_buffer.model_instances[inst].melt_z0));
			const uint w = floatBitsToUint(instance_buffer.model_instances[inst].melt_height);
			const ivec3 wi = (ivec3(uvec3(w, w >> 10, w >> 20) & 0x3ffu) ^ 0x200) - 0x200;
			const vec3 way = normalize(vec3(wi) / 511.0 + vec3(0.0, 0.0, 1e-6));
			vec3 model_light = min(vec3(amb_rg, amb_b_dir_r.x)
				+ vec3(amb_b_dir_r.y, dir_gb) * max(dot(normal, way), 0.0), vec3(1.0))
				* global_ubo.pt_q3_model_light * global_ubo.pt_maxlight;
			const float model_peak = max(model_light.r, max(model_light.g, model_light.b));
			if (global_ubo.pt_light_curve > 0.0 && model_peak > 0.0)
				model_light = q3_game_hue(model_light / model_peak, base_color, model_peak / global_ubo.pt_maxlight) * model_peak;
			Q3_LIGHT_ADD(max(model_light - lit, vec3(0.0)))
			{
				const float span_model = max(model_light.r, max(model_light.g, model_light.b));
				span_lo = max(span_lo, span_model);
				if (span_hi >= 0.0)
					span_hi = max(span_hi, span_model);
			}
			/* ... AND THE MOST (pt_q3_model_light_most, global_ubo.h), as a
			   lightmap is to what has one, with the same leave for the lights the
			   map never had (pt_q3_bake_fill_most, above). */
			if (global_ubo.pt_q3_model_light_most > 0.0
				&& (instance_buffer.model_instances[inst].instance_pad0 & Q3_MODEL_LIGHT_NO_MOST) == 0u)
			{
				model_held = true;
				float model_most = max(model_light.r, max(model_light.g, model_light.b)) * global_ubo.pt_q3_model_light_most
					+ q3_flash_leave(global_ubo.cam_pos.xyz + texelFetch(TEX_PT_VIEW_DIRECTION, ipos, 0).xyz
						* abs(texelFetch(TEX_PT_VIEW_DEPTH_A, ipos, 0).x), normal);
				float now_peak = max(lit.r, max(lit.g, lit.b));
				if (now_peak > model_most)
				{
					Q3_LIGHT_TIMES(model_most / now_peak)
					q3_light_held *= model_most / now_peak;
				}
				// (the ceiling: this, or the bake's above where that is lower and holds fully)
				if (span_hi < 0.0 || span_t < 1.0 || model_most < span_hi)
				{
					span_hi = model_most;
					span_t = 1.0;
				}
			}
		}
	}

	// the least light a surface shows (pt_minlight, global_ubo.h): not the sky.
	// (nor a model held to the game's own light for it: the map's least light
	// reaches one through the light grid alone, halved, and is in that light)
	if (global_ubo.pt_minlight > 0.0 && !model_held && abs(texelFetch(TEX_PT_VIEW_DEPTH_A, ipos, 0).x) < float(PRIMARY_RAY_T_MAX) - 1.0)
	{
		/* (... and on what the compiler lit at its corners, the floor it gave
		   those, "_minvertexlight": pt_q3_minlight_vertex, global_ubo.h -
		   railgun's hut, 16 under the 22 of its lightmaps) */
		float least_floor = global_ubo.pt_minlight;
		if (global_ubo.pt_q3_minlight_vertex > 0.0 && q3_lit_at_corners(ipos))
			least_floor = global_ubo.pt_q3_minlight_vertex;
		float lit_lum = dot(lit, vec3(0.2126, 0.7152, 0.0722));
		// (its brightest channel, for the room the rules leave: q3_light_span)
		float span_floor = least_floor;
		/* (An Enemy Territory map's floor is each channel's by itself, in the
		   map's "_color", as the compiler's was: it is in the lightmap already -
		   oasis's rooms hold 16 16 18 of 64 from a "_minlight" of 20 x 0.8 0.84
		   0.9, bsp_q3.c - and one over it, white and by brightness, showed them
		   at 1.3 times that. The colour is in the compiler's numbers: as light,
		   under the game's curve, as the bake's. It still lifts what has no
		   lightmap: etl_beach's leaves. global_ubo.h q3_minlight_color) */
		if (global_ubo.q3_minlight_color.w > 0.0 && global_ubo.pt_light_curve > 0.0 && global_ubo.pt_maxlight > 0.0)
		{
			vec3 floor3 = least_floor * q3_game_hue(max(global_ubo.q3_minlight_color.rgb, vec3(1e-4)),
				base_color, least_floor / global_ubo.pt_maxlight);
			Q3_LIGHT_ADD(max(floor3 - lit, vec3(0.0)))
			span_floor = max(floor3.r, max(floor3.g, floor3.b));
		}
		else
			Q3_LIGHT_ADD(vec3(max(least_floor - lit_lum, 0.0)))
		span_lo = max(span_lo, span_floor);
		if (span_hi >= 0.0)
			span_hi = max(span_hi, span_floor);
	}

	/* THE NIGHT FLOOR (2026-12-24, review_day/fixes/night43; pt_q3_night_floor, global_ubo.h):
	   where the surface seen has a lightmap, its light here is never less than
	   that lightmap x pt_q3_night_floor - the light GL1 shows on it - whatever the
	   rules above made of it, a cut-out's own light, a tuft's, the grid's where
	   the lightmap was not read. In the same units and hue as the bake's least
	   above (THE MAP'S OWN LIGHTMAP), so where that least is the lightmap
	   already nothing changes. A model keeps its own light (model_held). 2 and 3
	   to look at it (with flt_fixed_albedo 1): 2 the pixels it lifts red, those
	   with a lightmap it leaves green, none blue; 3 the lightmap's light alone. */
	if (global_ubo.pt_q3_night_floor > 0.0 && global_ubo.pt_maxlight > 0.0 && !model_held
		&& abs(texelFetch(TEX_PT_VIEW_DEPTH_A, ipos, 0).x) < float(PRIMARY_RAY_T_MAX) - 1.0)
	{
		vec2 nf_at;
		vec4 nf_cell;
		vec4 nf_had = vec4(0.0);
		if (q3_lightmap_place(ipos, nf_at, nf_cell))
			nf_had = q3_lightmap_read(uint(global_ubo.q3_lightmap_images.x + 0.5), nf_at, nf_cell);
		const bool nf_seen = nf_had.a > 0.02;
		const bool nf_look = global_ubo.pt_q3_night_floor > 1.5;
		const float nf_k = nf_look ? 1.0 : global_ubo.pt_q3_night_floor;
		vec3 nf_light = vec3(0.0);
		if (nf_seen)
		{
			nf_light = nf_had.rgb / nf_had.a * nf_k * global_ubo.pt_maxlight;
			const float nf_peak = max(nf_light.r, max(nf_light.g, nf_light.b));
			if (global_ubo.pt_light_curve > 0.0 && nf_peak > 0.0)
				nf_light = q3_game_hue(nf_light / nf_peak, base_color, nf_peak / global_ubo.pt_maxlight) * nf_peak;
		}
		const vec3 nf_more = max(nf_light - max(lit, vec3(0.0)), vec3(0.0));
		if (!nf_look)
		{
			Q3_LIGHT_ADD(nf_more)
			const float nf_span = max(nf_light.r, max(nf_light.g, nf_light.b));
			span_lo = max(span_lo, nf_span);
			if (span_hi >= 0.0)
				span_hi = max(span_hi, nf_span);
		}
		else
		{
			const float nf_lift = max(nf_more.r, max(nf_more.g, nf_more.b));
			lit = add = (global_ubo.pt_q3_night_floor > 2.5) ? nf_light
				: (!nf_seen ? vec3(0.0, 0.0, 0.3) : (nf_lift > 0.02 * max(nf_light.r, max(nf_light.g, nf_light.b)) + 1e-6) ? vec3(0.3, 0.0, 0.0) : vec3(0.0, 0.3, 0.0)) * global_ubo.pt_maxlight;
			mul = vec3(0.0);
		}
	}

	/* THE TIME OF DAY (pt_q3_daytime, offline: q3stages.c, which says what it
	   can and cannot do). Out of doors - where the light grid's light comes from
	   open sky - the light the rules give, in the compiler's sense (before the
	   curve below), is split: up to the open ground's sky-only light it is the
	   sky's and goes with the sky; over it, the sun's, and goes with the sun on
	   level ground. Both as shares of the map's own hour, so the map's hour is
	   the map as it is. Nothing sent: one uniform test. */
	if (global_ubo.q3_daytime_open.w > 0.0 && day_open > 0.0 && global_ubo.pt_maxlight > 0.0
		&& abs(texelFetch(TEX_PT_VIEW_DEPTH_A, ipos, 0).x) < float(PRIMARY_RAY_T_MAX) - 1.0)
	{
		const vec3 l = max(lit, vec3(0.0));
		const float peak = max(l.r, max(l.g, l.b));
		if (peak > 1e-6)
		{
			const float sky_part = min(peak, global_ubo.q3_daytime_open.w * global_ubo.pt_maxlight);
			const vec3 k = (sky_part * global_ubo.q3_daytime_sky.rgb + (peak - sky_part) * global_ubo.q3_daytime_open.rgb) / peak;
			Q3_LIGHT_TIMES(mix(vec3(1.0), k, clamp(day_open, 0.0, 1.0)))
		}
	}

	// ... and the most (pt_maxlight, global_ubo.h): a lightmap's clip at full light
	if (global_ubo.pt_maxlight > 0.0 && abs(texelFetch(TEX_PT_VIEW_DEPTH_A, ipos, 0).x) < float(PRIMARY_RAY_T_MAX) - 1.0)
	{
		vec3 lit3 = max(lit, vec3(0.0));
		float peak = max(lit3.r, max(lit3.g, lit3.b));
		// ... and the game's curve on what is under it (pt_light_curve, global_ubo.h)
		if (peak > global_ubo.pt_maxlight || (global_ubo.pt_light_curve > 0.0 && peak > 0.0))
		{
			/* (one factor for the three channels, from the brightest: the light keeps
		   its colour as light. Each channel through the curve by itself took a
		   traced colour - the sky's, a wall's bounce - as if it were the
		   compiler's numbers and doubled its saturation: etl_beach's sand and
		   etl_sp_delivery's cliff came out violet. Sources given in the
		   compiler's numbers - sun, lamps, the fill - bring their colour as
		   light instead: q3stages.c, dynamiclights.c.) */
			float share = min(peak / global_ubo.pt_maxlight, 1.0);
			vec3 k = vec3(min(global_ubo.pt_maxlight / peak, 1.0));
			if (global_ubo.pt_light_curve > 0.0)
			{
				// (exactly, from the pixel's own texture, channel by channel: pt_light_exact)
				if (global_ubo.pt_light_exact > 0.0)
					k *= vec3(q3_game_light(base_color.r, share), q3_game_light(base_color.g, share), q3_game_light(base_color.b, share))
						/ max(share, 1e-5);
				else
					k *= pow(share, global_ubo.pt_light_curve - 1.0);
			}
			Q3_LIGHT_TIMES(k)
		}
	}

	// the room the rules leave the trace (pt_q3_compose_calm_span): all of it where nothing holds the light
	q3_light_span = (span_hi < 0.0) ? 1.0 : mix(1.0,
		(span_hi > 1e-6) ? clamp((span_hi - span_lo) / span_hi, 0.0, 1.0) : 0.0, clamp(span_t, 0.0, 1.0));
	/* THE GAME'S LIGHTNING (2026-12-18, Enemy Territory; global_ubo.h
	   q3_lightning, client etl.c LIGHTNING, etl_dlights_directed). A light from
	   a way - etl_warbell's thunder, radar's at its start - is laid by GL1 on
	   every surface of the world and of a brush model that is not the sky nor
	   blended, unshadowed, after its stages and under its fog, in the screen's
	   numbers (tr_shade.c DynamicLightSinglePass): the colour x (1 + m), m per
	   channel the sum over the lights of their colour x min(intensity x
	   (n . way + 1/8), 1) - a light under 1/128 left out, a two-sided face lit
	   from either side - at most 1. Here the same on the rules' light: what it
	   shows on its texture (full light white) taken to the screen's numbers,
	   multiplied, clipped at full light and brought back, channel by channel:
	   that factor on the light. A model with its own light has the flash in
	   it, as the game gives a model (etl.c etl_model_light), and is left as it
	   is. warbell's courtyard (view 0) flashes so to 1.40 times its numbers.
	   Nothing sent (etl_dlights_directed 0): one uniform test. */
	/* ... AND ITS BALL DLIGHTS SO TOO (etl_dlights_gl1: q3_gl1_dlights above) -
	   a gun's flash, an explosion - added to m as GL1 adds them to the same
	   colours. */
	if ((global_ubo.q3_lightning[0].w > 0.0 || global_ubo.q3_flash[1].w < 0.0) && global_ubo.pt_maxlight > 0.0
		&& abs(texelFetch(TEX_PT_VIEW_DEPTH_A, ipos, 0).x) < float(PRIMARY_RAY_T_MAX) - 1.0)
	{
		// the face's material, as q3_seen_corners finds its triangle
		bool own_light = false, two_sided = false;
		const uvec2 vis = texelFetch(TEX_PT_VISBUF_PRIM_A, ipos, 0).xy;
		if (vis.y != ~0u && (vis.x == ~0u || vis.x < MAX_MODEL_INSTANCES))
		{
			uint buffer_idx = VERTEX_BUFFER_WORLD;
			uint prim = vis.y;
			if (vis.x != ~0u)
			{
				own_light = global_ubo.pt_q3_model_light > 0.0
					&& (instance_buffer.model_instances[vis.x].instance_pad0 & Q3_MODEL_LIGHT_FLAG) != 0u;
				buffer_idx = instance_buffer.model_instances[vis.x].render_buffer_idx;
				prim += instance_buffer.model_instances[vis.x].render_prim_offset;
			}
			two_sided = (primitive_buffers[nonuniformEXT(buffer_idx)].primitives[prim].material_id
				& MATERIAL_FLAG_DOUBLE_SIDED) != 0u;
		}
		vec3 m = vec3(0.0);
		for (int i = 0; i < 4 && !own_light; i++)
		{
			const vec4 way = global_ubo.q3_lightning[i * 2];
			if (way.w <= 0.0)
				break;
			const float facing = dot(normal, way.xyz);
			const float k = way.w * ((two_sided ? abs(facing) : facing) + 0.125);
			if (k >= 1.0 / 128.0)
				m += global_ubo.q3_lightning[i * 2 + 1].rgb * min(k, 1.0);
		}
		if (!own_light)
			m += q3_gl1_dlights(ipos, global_ubo.cam_pos.xyz + texelFetch(TEX_PT_VIEW_DIRECTION, ipos, 0).xyz
				* abs(texelFetch(TEX_PT_VIEW_DEPTH_A, ipos, 0).x));
		m = clamp(m, vec3(0.0), vec3(1.0));
		if (max(m.r, max(m.g, m.b)) > 0.0)
		{
			const vec3 shown = clamp(max(lit, vec3(0.0)) * base_color / global_ubo.pt_maxlight, vec3(0.0), vec3(1.0));
			const vec3 flashed = srgb_to_linear(min(linear_to_srgb(shown) * (vec3(1.0) + m), vec3(1.0)));
			vec3 k;
			for (int c = 0; c < 3; c++)
				k[c] = (shown[c] > 1e-6) ? flashed[c] / shown[c] : pow(1.0 + m[c], 2.2);
			Q3_LIGHT_TIMES(k)
		}
	}

#undef Q3_LIGHT_ADD
#undef Q3_LIGHT_TIMES
}

/* THE SHINE UNDER THE LIGHT'S RULES (pt_q3_shine_held, global_ubo.h): what is
   left of a surface's shine where the map's rules left `light_mul` of the
   traced light. The rules - no more than the lightmap has, the game's curve -
   were done to the diffuse light alone, and the shine of the same lamps stayed
   as strong as in full light: a tenth of full light shows at 0.006 under the
   curve, and concrete's faint sheen on it was a seventh of the picture
   (etl_sp_delivery's dark room, its ceiling round the lamps). Not a metal's,
   which has no other colour than its shine. */
float q3_shine_left(vec3 light_mul, float metallic, float roughness)
{
	if (global_ubo.pt_q3_shine_held <= 0.0 || global_ubo.pt_maxlight <= 0.0)
		return 1.0;
	// (a hand-tuned surface's is not dimmed: pt_q3_tuned_shine, offline)
	if (global_ubo.pt_q3_tuned_shine > 0.0 && Q3_TUNED_SHINE_IN(metallic))
		return 1.0;
	float left = clamp(dot(light_mul, vec3(1.0 / 3.0)), 0.0, 1.0);
	// (nor a puddle's, where it is water: the ground's shadows do not lie on a reflection)
	return mix(1.0, left, min(global_ubo.pt_q3_shine_held, 1.0) * clamp(1.0 - metallic, 0.0, 1.0)
		* (1.0 - wet_puddle_share(metallic, roughness)));
}

/* ... AND THE SHINE'S OWN LIMIT (pt_q3_shine_most, global_ubo.h): the share of
   `shine` - what the surface's shine adds to the picture - that is kept, so
   that it adds no more than this share of `lit`, the surface's own diffuse
   light as it is shown (after the rules and the curve, in the picture's
   numbers). Looked at along a surface even rough concrete reflects much of a
   lamp beside it, and the lamps guessed from the light grid hang beside
   etl_sp_delivery's ceiling: its dark room was 1.15 of the game's, 1.04
   without the surface pack, and the ceiling's shine alone made the difference
   (1.35 -> 1.04 with it off). Held to the lightmap's light instead, before the
   curve, it was forty times too loose to matter. Not a metal's. */
float q3_shine_cap(vec3 shine, vec3 lit, vec3 base_color, float metallic, float roughness)
{
	if (global_ubo.pt_q3_shine_most <= 0.0 || global_ubo.pt_maxlight <= 0.0 || metallic > 0.5)
		return 1.0;
	float share = global_ubo.pt_q3_shine_most, water = 0.0;
	/* ... A HAND-TUNED SURFACE'S OWN (pt_q3_tuned_shine, global_ubo.h; offline only:
	   material.c tuned_shine, in bit 2 of the stored metallic - wet.glsl
	   tuned_encode_metallic): a polished floor or a steel beam set by hand in
	   baseq2/maps/et/<map>.mat shows its shine */
	if (global_ubo.pt_q3_tuned_shine > 0.0 && Q3_TUNED_SHINE_IN(metallic))
		share = max(share, global_ubo.pt_q3_tuned_shine);
	/* ... LOOSENED ON A WET SURFACE (pt_wet_shine_most, a puddle pt_wet_puddle_shine;
	   wet.glsl WET IN THE METALLIC: 0 dry .. 3 a puddle in the stored metallic's two
	   lowest bits while it rains), so a puddle reflects the sky */
	if (global_ubo.pt_wet > 0.0)
	{
		const uint wet = uint(round(metallic * 255.0)) & 3u;
		if (wet == 3u && global_ubo.pt_wet_puddle_water > 0.0)
			water = wet_puddle_share(metallic, roughness);
		if (wet == 3u && global_ubo.pt_wet_puddle_water <= 0.0)
			share = max(share, global_ubo.pt_wet_puddle_shine);
		else if (wet > 0u)
			share = mix(share, max(share, global_ubo.pt_wet_shine_most), min(float(wet), 2.0) * 0.5);
	}
	float peak = max(shine.r, max(shine.g, shine.b)), most = share * max(lit.r, max(lit.g, lit.b));
	const float kept = peak > most ? most / max(peak, 1e-8) : 1.0;
	if (water <= 0.0)
		return kept;
	/* A PUDDLE'S (pt_wet_puddle_water, wet.glsl): its limit from the light that falls
	   on it, not from the texel under it - what an even bed of the albedo
	   pt_wet_puddle_most would show there, x pt_wet_puddle_shine - and reached in a
	   curve, so the reflection keeps its own picture: clouds, a wall's edge, stronger
	   along the surface. Held to its own texel the water was the gravel again. */
	const vec3 light = lit / (0.96 * max(base_color, vec3(1e-3)));
	const float water_most = global_ubo.pt_wet_puddle_shine * global_ubo.pt_wet_puddle_most
		* max(light.r, max(light.g, light.b));
	const float x = peak / max(water_most, 1e-8);
	return mix(kept, x > 0.5 ? (1.0 - 0.25 / x) / x : 1.0, water);
}

/* A GLOW OVER A LIT SURFACE, AS THE GAME ADDS IT (pt_q3_glow_add, global_ubo.h):
   what there is to add to the picture, over the surface's light and its glow
   put together as light. A lit window or a lamp's glass is three layers in the
   game: the lightmap, the image over it, and its glow added (blendFunc GL_ONE
   GL_ONE) - in the screen's numbers, 37 + 50 = 87, full at 255. Added as light,
   as a path tracer does it, the same two show at 60.
   `lit`: the surface without its glow and its shine, from a light with little
   noise in it (the sum bends). `glow`: what the surface gives off
   (PT_BEFORE_TRANSPARENT, alpha 0; the sky there is alpha 1 and takes no part). */
vec3 q3_compose_glow(vec3 lit, vec4 glow)
{
	if (global_ubo.pt_q3_glow_add <= 0.0 || global_ubo.pt_maxlight <= 0.0 || glow.a > 0.0)
		return vec3(0.0);
	vec3 a = clamp(lit / global_ubo.pt_maxlight, vec3(0.0), vec3(1.0));
	vec3 b = clamp(glow.rgb / global_ubo.pt_maxlight, vec3(0.0), vec3(1.0));
	if (max(a.r, max(a.g, a.b)) <= 0.0 || max(b.r, max(b.g, b.b)) <= 0.0)
		return vec3(0.0);
	vec3 sum = srgb_to_linear(min(linear_to_srgb(a) + linear_to_srgb(b), vec3(1.0)));
	// (never less than the two together, where they pass full light)
	return max(sum - a - b, vec3(0.0)) * global_ubo.pt_maxlight * min(global_ubo.pt_q3_glow_add, 1.0);
}

// whether the map's fog is blended where the picture is composed (below): for the
// picture and for the effects over it alike (pt_fog_q3_exact, pt_fog_q3_effects)
bool q3_fog_exact_on()
{
	return global_ubo.pt_fog_q3_exact > 0.0 && global_ubo.pt_fog_q3_level > 0.0 && global_ubo.fog_enable != 0
		&& global_ubo.pt_fog_extinction <= 0.0 && global_ubo.medium == MEDIUM_NONE;
}

/* THE MAP'S FOG, AS THE GAME BLENDS IT (pt_fog_q3_exact, global_ubo.h): over
   the finished picture, in the screen's numbers - 1 is a white wall in full
   light. Not through glass, water or a mirror (a negative depth): the fog
   pass does those as it did (god_rays_filter.comp, which leaves this fog out
   exactly where this puts it in) - but what is seen straight through glass
   under pt_fog_q3_through_glass (below). Not with the eye in a liquid.
   `mean` is the colour with little noise in it, as above (the colour itself
   where that has none): the blend bends too. */
// (the blend: the fog's share `fog_f` of its colour over the colour)
/* (light17) THE FLASH IN THE FOG (pt_q3_gl1_fog, global_ubo.h): the fog's colour
   over this pixel lit as a surface by the GL1 dlights - its numbers x (1 + this
   x m), m their factor (q3_gl1_box) at four points along the eye's ray through
   it, evenly (the fog laid on in a straight line with the depth). Set by
   q3_compose_fog for its blend; 0 elsewhere. */
vec3 q3_fog_gl1 = vec3(0.0);

vec3 q3_gl1_fog_glow(vec3 dir, float depth)
{
	if (global_ubo.pt_q3_gl1_fog <= 0.0 || !(global_ubo.q3_flash[1].w < 0.0))
		return vec3(0.0);
	vec3 m = vec3(0.0);
	for (int k = 0; k < 4; k++)
	{
		const vec3 p = global_ubo.cam_pos.xyz + dir * (depth * (float(k) + 0.5) * 0.25);
		vec3 mk = vec3(0.0);
		for (int fl = 0; fl < 8; fl++)
		{
			const vec4 fc = global_ubo.q3_flash[fl * 2 + 1];
			if (!(fc.w < 0.0))
				break;
			mk += fc.rgb * q3_gl1_box(p, global_ubo.q3_flash[fl * 2], -fc.w);
		}
		m += min(mk, vec3(1.0));
	}
	return m * 0.25 * global_ubo.pt_q3_gl1_fog;
}

/* (fog33) A DARKENING MARK UNDER THE FOG (pt_q3_mark_fog, global_ubo.h): the mark's
   multiply on the pixel's albedo (primary_rays.rgen, IMG_PT_ROUGHNESS .y as -(1 + m)),
   1 where there is none, and the fog's share in a straight line with the depth
   (q3_whole_map_fog_lin's `lin`). Set by q3_compose_fog for its blend; 1 and 0 elsewhere. */
float q3_mark_m = 1.0, q3_mark_lin = 0.0;

vec3 q3_compose_fog_blend(vec3 final_color, vec3 mean, float fog_f, vec3 fog_color)
{
	float white = max(global_ubo.pt_maxlight, 1e-3);
	vec3 was = clamp(mean / white, vec3(0.0), vec3(64.0));
	vec3 fog = clamp(fog_color * global_ubo.pt_fog_q3_level / white, vec3(0.0), vec3(64.0));
	vec3 fog_n = min(vec3(linear_to_srgb(fog.r), linear_to_srgb(fog.g), linear_to_srgb(fog.b)) * (vec3(1.0) + q3_fog_gl1), vec3(1.0)) * fog_f;
	vec3 was_n = vec3(linear_to_srgb(was.r), linear_to_srgb(was.g), linear_to_srgb(was.b));
	/* (pt_q3_mark_fog) GL1's order: the wall and its fog pass, then the mark over both,
	   its alpha x (1 - lin) (tr_shade_calc.c RB_CalcModulateAlphasByFog). The mark's
	   multiply in the screen's numbers is its albedo multiply to 1 / the power it was
	   made light with (etl_decals_ink_power); the wall without it is the pixel over that
	   (held at a tenth: a black core's wall is not known, and only the faded part of the
	   mark needs it). Nothing changes where the fog is 0. */
	if (q3_mark_m < 1.0 && global_ubo.pt_q3_mark_fog > 0.0)
	{
		const float ms = pow(clamp(q3_mark_m, 0.0, 1.0), 1.0 / global_ubo.pt_q3_mark_fog);
		const float g = 1.0 - (1.0 - ms) * (1.0 - clamp(q3_mark_lin, 0.0, 1.0));
		was_n = was_n / max(ms, 0.1) * g;
		fog_n *= g;
	}
	vec3 n = was_n * (1.0 - fog_f) + fog_n;
	vec3 blended = vec3(srgb_to_linear(n.r), srgb_to_linear(n.g), srgb_to_linear(n.b)) * white;
	// (a line from the fog alone, at no light, through the mean's own blend)
	vec3 bare = vec3(srgb_to_linear(fog_n.r), srgb_to_linear(fog_n.g), srgb_to_linear(fog_n.b)) * white;
	return blended + (final_color - mean) * (blended - bare) / max(mean, vec3(1e-4));
}

vec3 q3_compose_fog(ivec2 ipos, vec3 final_color, vec3 mean)
{
	if (q3_fog_exact_on())
	{
		float fog_depth = texelFetch(TEX_PT_VIEW_DEPTH_A, ipos, 0).x;
		vec3 fog_dir = texelFetch(TEX_PT_VIEW_DIRECTION, ipos, 0).xyz;
		if (fog_depth >= 0.0 && dot(fog_dir, fog_dir) > 0.0)
		{
			vec3 fog_color;
			float fog_f;
			/* (pt_fog_q3_far_clip: a surface past PRIMARY_RAY_T_MAX, held at
			   Q3_FAR_HIT_DEPTH, is fogged by its true distance) */
			float far_dist = (global_ubo.pt_fog_q3_far_clip > 0.0 && fog_depth >= Q3_FAR_HIT_DEPTH - 8.0
				&& fog_depth < float(PRIMARY_RAY_T_MAX) - 1.0) ? texelFetch(TEX_PT_PRIMARY_DIST, ipos, 0).x : 0.0;
			if (far_dist > fog_depth)
			{
				float far_lin;
				fog_f = q3_whole_map_fog_at(far_dist * abs(dot(normalize(fog_dir), normalize(global_ubo.invV[2].xyz))),
					false, 0.0, fog_color, far_lin);
			}
			else
				fog_f = q3_whole_map_fog(normalize(fog_dir), fog_depth, fog_color);
			if (fog_f > 0.0)
			{
				q3_fog_gl1 = q3_gl1_fog_glow(normalize(fog_dir), fog_depth);
				// (pt_q3_mark_fog) a darkening mark here, and the fog's straight-line share
				if (global_ubo.pt_q3_mark_fog > 0.0)
				{
					const float y = imageLoad(IMG_PT_ROUGHNESS, ipos).y;
					if (y < -0.5)
					{
						vec3 lin_color;
						if (far_dist > fog_depth)
							q3_whole_map_fog_at(far_dist * abs(dot(normalize(fog_dir), normalize(global_ubo.invV[2].xyz))),
								false, 0.0, lin_color, q3_mark_lin);
						else
							q3_whole_map_fog_lin(normalize(fog_dir), fog_depth, lin_color, q3_mark_lin);
						q3_mark_m = clamp(-y - 1.0, 0.0, 1.0);
					}
				}
				const vec3 fogged = q3_compose_fog_blend(final_color, mean, fog_f, fog_color);
				q3_fog_gl1 = vec3(0.0);
				q3_mark_m = 1.0;
				q3_mark_lin = 0.0;
				return fogged;
			}
		}
		/* WHAT IS SEEN STRAIGHT THROUGH GLASS (pt_fog_q3_through_glass,
		   global_ubo.h): its path's legs were left without this fog, which
		   reflect_refract.rgen marks on what the path lets through (fog_q3.glsl
		   THE MARK: its fourth number below 0), and it is laid here as the game
		   lays it on what it drew behind the pane before the pane went over it:
		   at the depth of what the path ends on - the negative depth's size,
		   from the eye, along the last leg (a pane bends the ray by a hair) -
		   and over what this field shows of it, per unit of what the path lets
		   through (the pane's 1 - alpha, the glass's tint): a share of the fog
		   over the share of what is behind, not over that x 1 - alpha. The
		   pane's own glow on this field is fogged with it, at that depth, not
		   the pane's (on a dark pane next to nothing). (Held to a 64th and more
		   let through: what is on the field at more than that - an effect in
		   front of the pane - would pass the blend's own limit, 64 times full
		   light, and come back dark.) */
		else if (fog_depth < 0.0 && dot(fog_dir, fog_dir) > 0.0 && q3_fog_through_on())
		{
			vec4 through = texelFetch(TEX_PT_THROUGHPUT, ipos, 0);
			if (through.a < 0.0)
			{
				vec3 fog_color;
				float fog_f = q3_whole_map_fog(normalize(fog_dir), -fog_depth, fog_color);
				if (fog_f > 0.0)
				{
					through.rgb = max(through.rgb, vec3(1.0 / 64.0));
					return q3_compose_fog_blend(final_color / through.rgb, mean / through.rgb, fog_f, fog_color) * through.rgb;
				}
			}
		}
	}
	return final_color;
}

/* ... AND ON THE EFFECTS OVER THE PICTURE, AT THEIR OWN DEPTH (pt_fog_q3_effects,
   global_ubo.h). The game fogs every card it draws by the map's fog over the
   whole map - its bounds are the whole world (etlegacy renderer/tr_bsp.c 2338),
   so R_SpriteFogNum gives it to every sprite and rail core (tr_main.c 1420) -
   at the card's own depth along the view's axis, `depth` here, by one of two
   rules:
   - an OPAQUE card (sort up to SS_SEE_THROUGH, fogPass FP_EQUAL: tr_shader.c
     2540) gets the fog laid over it as a wall does: the same 16 steps and the
     same blend in the screen's numbers as q3_compose_fog above. railgun's crane
     cable is one: textures/mp_railgun/cable, one stage, rgbGen vertex, no
     blendFunc - alpha 1 here.
   - a BLENDED or ADDED card gets no fog pass: its colour (and alpha) is faded
     by 1 - the depth over the far distance, in a straight line, not the steps
     (RB_CalcModulateColorsByFog and the like, tr_shade_calc.c 889-925), into
     the fogged picture behind it.
   Nothing is drawn past the far distance: it is the game's far clip there
   (tr_main.c 832). Only the alpha tells the two apart here - a smoke puff
   comes out of the same kind as the cable (transparency.c's colour quads) - so
   the first takes over from an alpha of 0.9, all of it at 1.
   `effects`: premultiplied, in the picture's units (final_color's: pt_maxlight
   is a white wall in full light). `depth`: one for the pixel, the effect's
   that covers it most (update_payload_dominant), 0 where there is none.
   Under Ray Reconstruction's transparency layer the effects were laid over the
   fogged picture with none of the map's fog, and the cable, at 25 of 255 in
   its own colour, showed black where the game shows it fog-grey: railgun's
   view 0, 0 to 1 against the game's 70 to 79, 770 to 850 units deep in fog
   that is all there at 2560 (2026-12-17). */
/* THE TIME OF DAY ON WHAT IS DRAWN IN ITS OWN COLOUR (pt_q3_daytime, offline;
   q3stages.c): a blended card - battery's sea, smoke, a decal - is lit by no
   light of the map's, so the light rules above never dim it, and battery's sea
   stayed day-bright at night. Its covering part goes with the sky's light;
   what is added (a flame, a glow: no cover) keeps its own. Nothing sent: one
   uniform test. */
vec4 q3_daytime_effects(vec4 effects)
{
	if (global_ubo.q3_daytime_sky.w > 0.0)
		effects.rgb *= mix(vec3(1.0), global_ubo.q3_daytime_sky.rgb, clamp(effects.a, 0.0, 1.0));
	return effects;
}

/* ... AND ON THE WHOLE OVERLAY (PT_TRANSPARENT), which has the drawn sky in it where the
   path ends there (2026-12-30): env_map_sky dimmed that already, and dimmed again a
   dusk's sky was a quarter of the day's instead of a half, a night's black. `sky` is
   the overlay's opaque part (PT_BEFORE_TRANSPARENT, pt_dlss_bt_guide: alpha above 0
   where the sky is seen): there only what lies over it in its own colour is dimmed. */
vec4 q3_daytime_overlay(vec4 overlay, vec4 sky)
{
	if (global_ubo.q3_daytime_sky.w <= 0.0)
		return overlay;
	if (sky.a <= 0.0)
		return q3_daytime_effects(overlay);
	overlay.rgb -= max(overlay.rgb - sky.rgb, vec3(0.0)) * (1.0 - min(global_ubo.q3_daytime_sky.rgb, vec3(1.0)));
	return overlay;
}

vec4 q3_compose_fog_effects(vec4 effects, float depth)
{
	if (global_ubo.pt_fog_q3_effects <= 0.0 || !q3_fog_exact_on() || depth <= 0.0 || all(equal(effects, vec4(0.0))))
		return effects;

	vec3 fog_color;
	float fog_lin;
	float fog_f = q3_whole_map_fog_at(depth, false, 0.0, fog_color, fog_lin);
	// (no fog over the whole map here: as it was, to the bit)
	if (fog_lin <= 0.0)
		return effects;
	// (past the far distance: the game's far clip)
	if (fog_lin >= 1.0)
		return vec4(0.0);

	// a blended or added card: faded
	vec4 fade = effects * (1.0 - fog_lin);
	// an opaque card: the fog over it, as over a wall at that depth
	float opaque = smoothstep(0.9, 1.0, effects.a);
	vec4 cover = effects;
	if (opaque > 0.0 && fog_f > 0.0)
	{
		float white = max(global_ubo.pt_maxlight, 1e-3);
		vec3 was = clamp(effects.rgb / (effects.a * white), vec3(0.0), vec3(64.0));
		vec3 fog = clamp(fog_color * global_ubo.pt_fog_q3_level / white, vec3(0.0), vec3(64.0));
		vec3 n = vec3(linear_to_srgb(was.r), linear_to_srgb(was.g), linear_to_srgb(was.b)) * (1.0 - fog_f)
			+ vec3(linear_to_srgb(fog.r), linear_to_srgb(fog.g), linear_to_srgb(fog.b)) * fog_f;
		cover = vec4(vec3(srgb_to_linear(n.r), srgb_to_linear(n.g), srgb_to_linear(n.b)) * white * effects.a, effects.a);
	}
	return mix(fade, cover, opaque);
}

#endif // _Q3_COMPOSE_GLSL_
