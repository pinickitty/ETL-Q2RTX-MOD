/*
Copyright (C) 2026, the ETL-Q2RTX-MOD authors.

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

// ========================================================================== //
// WET SURFACES WHILE IT RAINS (pt_wet, global_ubo.h; 2026-12-26,
// review_day/fixes/wet). The eye's surface (primary_rays.rgen) and the surface
// seen in a mirror or through glass (reflect_refract.rgen) are made wet just
// before their G-buffer stores, so everything after them - the light, the
// reflections, Ray Reconstruction's roughness / albedo / normal guides - sees
// the wet surface. Bounces are not (their roughness is floored anyway).
//
// global_ubo.pt_wet is the strength x the rain's level (vkpt main.c WET
// SURFACES): 0 when it does not rain, and then nothing here runs.
//
// Which surfaces: the static world only (no model, no brush model), a regular
// or chrome face (not glass, water, sky, screens), with no glow of its own, not
// turned down (a ceiling), whose cluster sees the sky at all, and that is open
// to the sky straight above: a ray up to the sky faces, then one against the
// static world (opaque and cut-out faces, AS_FLAG_WORLD_STATIC) up to there.
// Players, doors and vehicles above leave no dry patch that moves; a roof, a
// bridge, an arch, a tree keep the ground under them dry. The ray leaves 4
// units out of a floor, 8 out of a wall, so the ground right under a roof's
// edge and a wall's foot under an eave stay dry. The direction is fixed and
// the masks do not depend on time: they hold still from frame to frame. What
// moves is a puddle's surface, offline: pt_wet_puddle_rings, pt_wet_puddle_chop.
//
// Needs path_tracer_rgen.h (trace_geometry_ray, trace_shadow_ray, light_buffer).
// ========================================================================== //

#ifndef _WET_GLSL_
#define _WET_GLSL_

#include "wet_puddle.glsl"      // WET_RIM_METALLIC_BIT
#define WET_CODE_RIM 4u         // apply_wet's code: a puddle's soaked rim (with 2)

float wet_hash(vec2 p)
{
	vec3 p3 = fract(vec3(p.xyx) * 0.1031);
	p3 += dot(p3, p3.yzx + 33.33);
	return fract((p3.x + p3.y) * p3.z);
}

// value noise, 0..1, smooth between whole numbers
float wet_value_noise(vec2 p)
{
	vec2 i = floor(p), f = fract(p);
	vec2 u = f * f * (3.0 - 2.0 * f);
	float a = wet_hash(i), b = wet_hash(i + vec2(1, 0));
	float c = wet_hash(i + vec2(0, 1)), d = wet_hash(i + vec2(1, 1));
	return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

// its slope (the noise's derivative, per unit of p)
vec2 wet_value_noise_slope(vec2 p)
{
	vec2 i = floor(p), f = fract(p);
	vec2 u = f * f * (3.0 - 2.0 * f), du = 6.0 * f * (1.0 - f);
	float a = wet_hash(i), b = wet_hash(i + vec2(1, 0));
	float c = wet_hash(i + vec2(0, 1)), d = wet_hash(i + vec2(1, 1));
	return du * vec2(b - a + (a - b - c + d) * u.y, c - a + (a - b - c + d) * u.x);
}

/* RAINDROP RINGS (pt_wet_puddle_rings): xy = the surface's slope (1 at the
   steepest), z = the crests (-0.4..1). Three turned grids, one drop at a time in a
   cell, its ring kept inside the cell (no neighbours to look at), at a new place each
   time; a third of the drops left out so no beat shows. Wider and as much weaker
   where a pixel (`footprint`) covers more, so they do not sparkle. */
vec3 wet_rain_rings(vec2 p, float footprint, float time)
{
	vec3 sum = vec3(0.0);
	for (int i = 0; i < 3; i++)
	{
		const float size = 15.0 + 5.0 * float(i), turn = 0.4 + 1.1 * float(i);
		const mat2 m = mat2(cos(turn), -sin(turn), sin(turn), cos(turn));
		const vec2 q = m * p / size + vec2(3.7, 8.1) * float(i);
		const vec2 cell = floor(q);
		const float phase = time * (1.25 - 0.2 * float(i)) + 16.0 * wet_hash(cell + 11.0 * float(i));
		const float turn_no = mod(floor(phase), 256.0), age = fract(phase);
		const vec2 seed = cell + vec2(turn_no * 1.37, turn_no * 2.11);
		if (wet_hash(seed + 5.3) > 0.67)
			continue;
		const vec2 d = (q - cell - 0.35 - 0.3 * vec2(wet_hash(seed), wet_hash(seed + 71.9))) * size;
		const float r = length(d), fine = 0.8 + 0.7 * age, width = max(fine, 0.9 * footprint);
		const float x = (r - age * (0.33 * size - 1.5)) / width, y = x + 2.2;
		const float strength = (1.0 - age) * (1.0 - age) * smoothstep(0.0, 0.06, age) * fine / width;
		const float a = exp(-x * x), b = 0.5 * exp(-y * y);
		sum.xy += (d * m) / max(r, 0.3) * (-2.0 * x * a - 2.0 * y * b) * 1.16 * strength;
		sum.z += (a + b - 0.4 * exp(-(x + 1.1) * (x + 1.1) * 2.0)) * strength;
	}
	return sum;
}

// open to the sky straight above
bool wet_open_to_sky(vec3 position, vec3 geo_normal, int cluster)
{
	if (cluster >= 0 && (light_buffer.sky_visibility[cluster >> 5] & (1u << (cluster & 31))) == 0u)
		return false;

	Ray ray;
	ray.origin = position + geo_normal * mix(8.0, 4.0, clamp(geo_normal.z, 0.0, 1.0));
	ray.direction = vec3(0, 0, 1);
	ray.t_min = 0.0;
	ray.t_max = 65536.0;
	trace_geometry_ray(ray, false, AS_FLAG_SKY | AS_FLAG_CUSTOM_SKY);
	if (!found_intersection(ray_payload_geometry))
		return false;
	ray.t_max = max(ray_payload_geometry.hit_distance - 0.5, 0.0);
	return trace_shadow_ray(ray, AS_FLAG_WORLD_STATIC) > 0.0;
}

/* WET IN THE METALLIC. The map's shine limit (pt_q3_shine_most: a non-metal's
   shine at most 0.1 of its own light, compositing.comp / asvgf_atrous.comp
   q3_shine_cap) would hold a puddle's reflection of the sky to a tenth of the
   ground's light. Those passes have no spare channel for the wetness, so it
   rides in the two lowest bits of a non-metal's stored metallic (rg8: 3 of
   255 at most, nothing that shows): 0 dry, 1 a little wet (a wall), 2 wet,
   3 a puddle (q3_compose.glsl q3_shine_cap: pt_wet_shine_most,
   pt_wet_puddle_shine). Only while pt_wet is above 0, and then on EVERY
   surface stored, so a dry one always reads 0. A metal (0.5 and up) is left
   as it is: the limit is not a metal's. */
float wet_encode_metallic(float metallic, float code)
{
	if (global_ubo.pt_wet <= 0.0 || metallic >= 0.5)
		return metallic;
	const uint k = uint(max(code, 0.0));
	uint c = uint(round(clamp(metallic, 0.0, 1.0) * 255.0)) & ~3u;
	c |= k & 3u;
	// (the soaked rim round a puddle, WET_CODE_RIM: a bit of its own, on wet floors only)
	if ((k & 3u) == 2u && global_ubo.pt_wet_puddle_sun != 1.0)
		c = (c & ~WET_RIM_METALLIC_BIT) | ((k & WET_CODE_RIM) != 0u ? WET_RIM_METALLIC_BIT : 0u);
	return float(c) / 255.0;
}

/* A HAND-TUNED SURFACE IN THE METALLIC (pt_q3_tuned_shine, offline; material.c
   tuned_shine): bit 2 of a non-metal's stored metallic (4 of 255), beside the
   wet code, says the shine limit is pt_q3_tuned_shine's, not the map's
   (q3_compose.glsl q3_shine_cap). Written on EVERY surface stored while
   pt_q3_tuned_shine is above 0, so any other reads 0; never online (vkpt main.c). */
float tuned_encode_metallic(float metallic, uint material_id)
{
	if (global_ubo.pt_q3_tuned_shine <= 0.0 || metallic >= 0.5)
		return metallic;
	uint c = uint(round(clamp(metallic, 0.0, 1.0) * 255.0)) & ~Q3_TUNED_SHINE_METALLIC_BIT;
	if ((light_buffer.material_table[(material_id & MATERIAL_INDEX_MASK) * MATERIAL_UINTS + 13] & MATERIAL_W13_TUNED_SHINE) != 0u)
		c |= Q3_TUNED_SHINE_METALLIC_BIT;
	return float(c) / 255.0;
}

/* GRASS HOLDS NO POOLS (pt_wet_puddle_grass, offline; 2026-12-30, review_day/fixes/health/fix):
   how much of this place's colour is a grass or moss picture (material.c GRASS AND MOSS), from
   the shader's two layers and the map's vertex alpha that blends them. The maps'
   footsteps cannot say it: bremen's cobbles are "grasssteps". */
float wet_grass_share(uint material_id, float vertex_alpha)
{
	const uint w13 = light_buffer.material_table[(material_id & MATERIAL_INDEX_MASK) * MATERIAL_UINTS + 13];
	if ((w13 & (MATERIAL_W13_GRASS_FIRST | MATERIAL_W13_GRASS_SECOND)) == 0u)
		return 0.0;
	const float a = (w13 & MATERIAL_W13_TWO_LAYERS) != 0u ? clamp(vertex_alpha, 0.0, 1.0) : 0.0;
	return ((w13 & MATERIAL_W13_GRASS_FIRST) != 0u ? 1.0 - a : 0.0) + ((w13 & MATERIAL_W13_GRASS_SECOND) != 0u ? a : 0.0);
}

/* Make the surface wet. Returns its code for wet_encode_metallic (0..3, + WET_CODE_RIM).
   vertex_alpha: the map's there (q3_corner_vertex_alpha).
   footprint: the pixel's size on the surface, world units (puddle edges
   widen with it so far puddles do not alias); debug_color (pt_wet_debug 1):
   red = wet, blue = puddle, black = not open to the sky (dark grey: a surface
   left alone).
   NoV: the cosine between the eye's ray and the surface (geometric).

   A PUDDLE AS WATER (pt_wet_puddle_water 1, 2026-12-28, review_day/fixes/puddles2).
   Until then a puddle was the ground's own texture made paler: its reflection was
   the sky's LIGHT (one even colour, brighter than the sky drawn), at twice water's
   strength, and held to 1.75 x the light of the very texel under it - so it was that
   texel again, 1.5 times as bright as the wet ground beside it. And the limit
   changed in one pixel at the shore. Now: a darker bed, water's own reflectivity
   (2% looking down, all of it along the surface), the sky as it is drawn
   (indirect_lighting.rgen), a limit without the texture in it and a soft shore
   (q3_compose.glsl), a third octave for a ragged outline, and a still, slight
   unevenness of the surface, so a wall's reflected edge is not ruler-straight.
   STRONGER OFFLINE (pt_wet_puddle_strong 1, 2026-12-29, review_day/fixes/puddles4):
   a clear waterline, a dark deep bed, clouds that can be made out, raindrop rings
   and small waves. Online vkpt main.c wet_puddles_faint turns all of it off. */
float apply_wet(
	uint material_id, uint instance_index, int cluster,
	vec3 position, vec3 geo_normal, vec3 emissive, float footprint, float NoV, float vertex_alpha,
	inout vec3 base_color, inout vec3 normal, inout float metallic,
	inout float roughness, inout float specular_factor, out vec3 debug_color)
{
	debug_color = vec3(0.1);
	const float level = global_ubo.pt_wet;
	if (level <= 0.0)
		return 0.0;
	if (instance_index != ~0u)
		return 0.0;
	const uint kind = material_id & MATERIAL_KIND_MASK;
	if (kind != MATERIAL_KIND_REGULAR && kind != MATERIAL_KIND_CHROME)
		return 0.0;
	if (any(greaterThan(emissive, vec3(0.0))))
		return 0.0;
	if (geo_normal.z < -0.3)
		return 0.0;
	// (nor a river or a lake itself, where it is drawn as a plain surface: stiglitz's lake had puddles)
	if (global_ubo.pt_wet_under_water <= 0.0 && q3_et_water(material_id))
		return 0.0;

	debug_color = vec3(0.0);
	if (!wet_open_to_sky(position, geo_normal, cluster))
		return 0.0;

	// a floor all of it, an upright face pt_wet_wall's share, a face turned down none
	const float up = geo_normal.z;
	const float face = mix(clamp(global_ubo.pt_wet_wall, 0.0, 1.0), 1.0, smoothstep(0.3, 0.7, up))
		* smoothstep(-0.3, -0.1, up);
	const float w = clamp(level * face, 0.0, 1.0);
	if (w <= 0.0)
		return 0.0;

	// the wet surface: a porous one darker, all of them smoother
	const float porous = clamp((roughness - 0.2) / 0.6, 0.0, 1.0) * clamp(1.0 - 2.0 * metallic, 0.0, 1.0);
	base_color *= mix(1.0, clamp(global_ubo.pt_wet_dark, 0.0, 1.0), w * porous);
	roughness = min(roughness, mix(roughness, roughness * global_ubo.pt_wet_rough + 0.06, w));
	specular_factor = max(specular_factor, mix(specular_factor, 1.0, w));

	// puddles on flat ground, in its low spots
	float puddle = 0.0, rim = 0.0;
	const bool water = global_ubo.pt_wet_puddle_water > 0.0;
	const float flat_ground = smoothstep(0.96, 0.995, up);
	if (flat_ground > 0.0 && global_ubo.pt_wet_puddles > 0.0)
	{
		const float scale = max(global_ubo.pt_wet_puddle_scale, 1e-5);
		const vec2 p = position.xy * scale;
		// two octaves, the second turned (37 degrees) so the value noise's grid shows no straight edges
		const vec2 q = mat2(0.799, -0.602, 0.602, 0.799) * p * 2.73 + vec2(17.1, 5.3);
		float n;
		if (water)
			// (a third, turned 67 degrees: a ragged shore)
			n = 0.58 * wet_value_noise(p) + 0.30 * wet_value_noise(q)
				+ 0.12 * wet_value_noise(mat2(0.391, 0.920, -0.920, 0.391) * p * 7.1 + vec2(3.7, 61.2));
		else
			n = 0.65 * wet_value_noise(p) + 0.35 * wet_value_noise(q);
		// the cracks and grout, where the normal map tilts away, fill first
		// (no wider than the shore, or it stands in the water as cracks: 0.15 at the shore's old 0.09)
		const float shore = max(global_ubo.pt_wet_puddle_edge, 0.005), low = n;
		n += (water ? 0.15 * min(shore / 0.09, 1.0) : 0.15) * clamp((1.0 - dot(normal, geo_normal)) * 8.0, 0.0, 1.0);
		// (the two octaves' sum is bunched round 0.5: a share c of it lies above
		// 0.5 + 0.47 x (0.5 - c), within 0.01 for c 0.15..0.5 - review_day/fixes/wet)
		float cover = clamp(global_ubo.pt_wet_puddles, 0.0, 1.0) * level * level;
		// (fewer and smaller as the grass takes over, then none: no straight cut along an edge of the terrain)
		if (global_ubo.pt_wet_puddle_grass > 0.0)
			cover *= 1.0 - min(global_ubo.pt_wet_puddle_grass, 1.0) * smoothstep(0.2, 0.6, wet_grass_share(material_id, vertex_alpha));
		// (three octaves: 0.445, from 0.02 lower and 0.09 wide - the same ground under water within 0.01)
		const float t = 0.5 + (water ? 0.445 : 0.47) * (0.5 - cover) - (water ? 0.02 : 0.0);
		// a soft shore, wider where a pixel covers more
		const float edge = max(water ? shore : 0.06, footprint * scale * 3.0);
		const float grows = flat_ground * clamp(cover * 20.0, 0.0, 1.0);
		puddle = smoothstep(t, t + edge, n) * grows;
		// round it the ground soaked darker and smoother, the water's damp rim
		rim = smoothstep(t - 0.1, t, n) * grows * (1.0 - puddle);
		if (rim > 0.0)
		{
			base_color *= mix(1.0, water ? clamp(global_ubo.pt_wet_puddle_rim, 0.0, 1.0) : 0.85, rim * clamp(1.0 - 2.0 * metallic, 0.0, 1.0));
			roughness = min(roughness, mix(roughness, 0.25, rim));
		}
		if (puddle > 0.0)
		{
			roughness = mix(roughness, max(global_ubo.pt_wet_puddle_rough, 0.03), puddle);
			// (water: level well before it is all smooth, or the shore's gravel glints stone by stone)
			normal = normalize(mix(normal, geo_normal, water ? smoothstep(0.0, 0.35, puddle) : puddle));
			metallic = mix(metallic, 0.0, puddle);
			float deep = puddle;
			if (water && global_ubo.pt_wet_puddle_depth > 0.0)
				deep *= mix(0.35, 1.0, smoothstep(t, t + global_ubo.pt_wet_puddle_depth, low));
			base_color *= mix(1.0, water ? clamp(global_ubo.pt_wet_puddle_bed, 0.0, 1.0) : 0.7, deep);
			if (water)
			{
				// water's Fresnel (2% head on) out of the dielectric's 4% (get_reflectivity)
				const float k = pow(clamp(1.0 - NoV, 0.0, 1.0), 5.0);
				const float f0 = clamp(global_ubo.pt_wet_puddle_f0, 0.0, 1.0);
				specular_factor = mix(specular_factor, (f0 + (1.0 - f0) * k) / (0.04 + 0.96 * k), puddle);
				// not quite level: long low waves (~60 and ~23 units) that stand still (nothing to shimmer),
				// gone where a pixel is too wide for them
				const float wave = global_ubo.pt_wet_puddle_wave * puddle * (1.0 - smoothstep(2.0, 8.0, footprint));
				if (wave > 0.0)
				{
					const vec2 slope = wet_value_noise_slope(position.xy * 0.0167)
						+ 0.3 * wet_value_noise_slope(position.yx * 0.0437 + vec2(31.7, 11.9)).yx;
					normal = normalize(normal - vec3(slope * wave, 0.0));
				}
				// small waves in the wind, each length gone where a pixel is too wide for it (as they move,
				// they would shimmer). (These and the rings: 0 online. footprint 0: seen in a mirror)
				if (global_ubo.pt_wet_puddle_chop > 0.0 && footprint > 0.0)
				{
					const float move = global_ubo.time * 0.9;
					// (the long ones low, 0.35: at full height they dragged dark islands of a roof's
					// or wall's reflection across the water, 2026-12-30)
					const vec2 chop = 0.35 * wet_value_noise_slope(position.xy * 0.11 + vec2(move, 0.6 * move))
							* (1.0 - smoothstep(1.5, 5.0, footprint))
						+ 0.5 * wet_value_noise_slope(position.yx * 0.27 + vec2(-1.3 * move, 1.1 * move)).yx
							* (1.0 - smoothstep(0.7, 2.5, footprint));
					normal = normalize(normal - vec3(chop * (global_ubo.pt_wet_puddle_chop * puddle), 0.0));
				}
				if (global_ubo.pt_wet_puddle_rings > 0.0 && footprint > 0.0)
				{
					const float seen = puddle * (1.0 - smoothstep(1.2, 3.0, footprint));
					if (seen > 0.0)
					{
						const vec3 rings = wet_rain_rings(position.xy, footprint, global_ubo.time) * seen;
						normal = normalize(normal - vec3(rings.xy * global_ubo.pt_wet_puddle_rings, 0.0));
						const float light = max(1.0 + rings.z * global_ubo.pt_wet_puddle_ring_light, 0.2);
						base_color = min(base_color * light, vec3(1.0));
						specular_factor *= light;
					}
				}
				// (a joint of the paving darker than what q3_shine_cap can work its light out from cut the
				// reflection there: black cracks across the water)
				if (global_ubo.pt_wet_puddle_depth > 0.0)
					base_color = max(base_color, vec3(0.0015 * puddle));
			}
			else
				specular_factor = mix(specular_factor, 1.0, puddle);
		}
	}

	debug_color = vec3(w, 0.0, puddle);
	// (as water: the whole shore, whose share the roughness carries - wet_puddle.glsl)
	return puddle > (water ? 0.05 : 0.5) ? 3.0 : (w >= 0.6 ? 2.0 + (rim > 0.1 ? float(WET_CODE_RIM) : 0.0) : 1.0);
}

#endif // _WET_GLSL_
