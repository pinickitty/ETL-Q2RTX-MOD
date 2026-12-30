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

// A PUDDLE AS WATER (pt_wet_puddle_water, global_ubo.h): the part of wet.glsl's
// puddles that the passes after the G-buffer need (indirect_lighting.rgen,
// q3_compose.glsl). Needs only global_ubo.

#ifndef _WET_PUDDLE_GLSL_
#define _WET_PUDDLE_GLSL_

// The soaked rim round a puddle in a wet floor's stored metallic (code 2; bit 2 is a
// hand-tuned surface's, Q3_TUNED_SHINE_METALLIC_BIT): wet.glsl wet_encode_metallic
#define WET_RIM_METALLIC_BIT 8u

/* How much of this surface is a puddle's water, 0..1, from what the G-buffer
   keeps: the wet code 3 in the stored metallic (wet.glsl WET IN THE METALLIC)
   and the roughness, which runs from the wet ground's to pt_wet_puddle_rough
   across the shore - so the shore stays soft in the later passes too. 0 while it
   is dry, and with pt_wet_puddle_water 0. */
float wet_puddle_share(float metallic, float roughness)
{
	if (global_ubo.pt_wet <= 0.0 || global_ubo.pt_wet_puddle_water <= 0.0 || metallic >= 0.5
		|| (uint(round(metallic * 255.0)) & 3u) != 3u)
		return 0.0;
	const float water = max(global_ubo.pt_wet_puddle_rough, 0.03) + 0.03;
	return 1.0 - smoothstep(water, max(0.30, water + 0.05), roughness);
}

/* The share of the sun's glare left there (pt_wet_puddle_sun): the puddle,
   all of its shore and the soaked rim round it, or a white line of it stood along the
   water. The rim by its own bit: taken for one by its smoothness alone, every polished
   floor lost the sun's shine once wet, puddles or none (2026-12-30). 1 = in full. */
float wet_puddle_sun_left(float metallic, float roughness)
{
	if (global_ubo.pt_wet <= 0.0 || global_ubo.pt_wet_puddle_sun == 1.0 || metallic >= 0.5)
		return 1.0;
	const uint stored = uint(round(metallic * 255.0)), code = stored & 3u;
	const float share = code == 3u ? 1.0 : (code == 2u && (stored & WET_RIM_METALLIC_BIT) != 0u) ? 1.0 - smoothstep(0.26, 0.36, roughness) : 0.0;
	return mix(1.0, max(global_ubo.pt_wet_puddle_sun, 0.0), share);
}

#endif // _WET_PUDDLE_GLSL_
