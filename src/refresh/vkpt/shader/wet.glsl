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
// nothing here depends on time: the result holds still from frame to frame.
//
// Needs path_tracer_rgen.h (trace_geometry_ray, trace_shadow_ray, light_buffer).
// ========================================================================== //

#ifndef _WET_GLSL_
#define _WET_GLSL_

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
	uint c = uint(round(clamp(metallic, 0.0, 1.0) * 255.0)) & ~3u;
	c |= uint(clamp(code, 0.0, 3.0));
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

/* Make the surface wet. Returns its code for wet_encode_metallic (0..3).
   footprint: the pixel's size on the surface, world units (puddle edges
   widen with it so far puddles do not alias); debug_color (pt_wet_debug 1):
   red = wet, blue = puddle, black = not open to the sky (dark grey: a surface
   left alone). */
float apply_wet(
	uint material_id, uint instance_index, int cluster,
	vec3 position, vec3 geo_normal, vec3 emissive, float footprint,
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
	float puddle = 0.0;
	const float flat_ground = smoothstep(0.96, 0.995, up);
	if (flat_ground > 0.0 && global_ubo.pt_wet_puddles > 0.0)
	{
		const float scale = max(global_ubo.pt_wet_puddle_scale, 1e-5);
		const vec2 p = position.xy * scale;
		// two octaves, the second turned (37 degrees) so the value noise's grid shows no straight edges
		const vec2 q = mat2(0.799, -0.602, 0.602, 0.799) * p * 2.73 + vec2(17.1, 5.3);
		float n = 0.65 * wet_value_noise(p) + 0.35 * wet_value_noise(q);
		// the cracks and grout, where the normal map tilts away, fill first
		n += 0.15 * clamp((1.0 - dot(normal, geo_normal)) * 8.0, 0.0, 1.0);
		// (the two octaves' sum is bunched round 0.5: a share c of it lies above
		// 0.5 + 0.47 x (0.5 - c), within 0.01 for c 0.15..0.5 - review_day/fixes/wet)
		const float cover = clamp(global_ubo.pt_wet_puddles, 0.0, 1.0) * level * level;
		const float t = 0.5 + 0.47 * (0.5 - cover);
		// a soft shore (~15 units), wider where a pixel covers more
		const float edge = max(0.06, footprint * scale * 3.0);
		const float grows = flat_ground * clamp(cover * 20.0, 0.0, 1.0);
		puddle = smoothstep(t, t + edge, n) * grows;
		// round it the ground soaked darker and smoother, the water's damp rim
		const float rim = smoothstep(t - 0.1, t, n) * grows * (1.0 - puddle);
		if (rim > 0.0)
		{
			base_color *= mix(1.0, 0.85, rim * clamp(1.0 - 2.0 * metallic, 0.0, 1.0));
			roughness = min(roughness, mix(roughness, 0.25, rim));
		}
		if (puddle > 0.0)
		{
			roughness = mix(roughness, max(global_ubo.pt_wet_puddle_rough, 0.03), puddle);
			normal = normalize(mix(normal, geo_normal, puddle));
			metallic = mix(metallic, 0.0, puddle);
			base_color *= mix(1.0, 0.7, puddle);
			specular_factor = mix(specular_factor, 1.0, puddle);
		}
	}

	debug_color = vec3(w, 0.0, puddle);
	return puddle > 0.5 ? 3.0 : (w >= 0.6 ? 2.0 : 1.0);
}

#endif // _WET_GLSL_
