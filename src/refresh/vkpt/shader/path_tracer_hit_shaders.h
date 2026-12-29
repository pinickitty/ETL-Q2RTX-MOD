/*
Copyright (C) 2020-2021, NVIDIA CORPORATION. All rights reserved.
Copyright (C) 2021 Frank Richter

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

layout(set = 0, binding = 1)
uniform textureBuffer particle_color_buffer;

layout(set = 0, binding = 2)
uniform textureBuffer beam_color_buffer;

layout(set = 0, binding = 3)
uniform utextureBuffer sprite_texure_buffer;

layout(set = 0, binding = 4)
uniform utextureBuffer beam_info_buffer;

// get_model_index_and_prim_offset, q3_mask_coords, pt_logic_masked
#include "masked_test.h"

void pt_logic_rchit(inout RayPayloadGeometry ray_payload, int primitiveID, int instanceID, int geometryIndex, uint instanceCustomIndex, float hitT, vec2 bary)
{
	int model_index;
	uint prim_offset;
	get_model_index_and_prim_offset(instanceID, geometryIndex, model_index, prim_offset);

	ray_payload.barycentric = bary.xy;
	ray_payload.primitive_id = primitiveID + prim_offset;
	ray_payload.buffer_and_instance_idx = (int(instanceCustomIndex) & 0xffff)
	                                    | (model_index << 16);
	ray_payload.hit_distance = hitT;
}

/* pt_dlss_particle_layer 2: how far particle `particle_index` moved in the world since the
   previous frame (particle_t.motion), from the texel after its colour - transparency.c
   writes the two side by side. */
vec3 particle_motion(int particle_index)
{
	return texelFetch(particle_color_buffer, particle_index * 2 + 1).xyz;
}

vec4 pt_logic_particle(int primitiveID, vec2 bary, bool reflection_ray)
{
	const vec3 barycentric = vec3(1.0 - bary.x - bary.y, bary.x, bary.y);
	const vec2 uv = vec2(0.0, 0.0) * barycentric.x + vec2(1.0, 0.0) * barycentric.y + vec2(1.0, 1.0) * barycentric.z;

	const float factor = pow(clamp(1.0 - length(vec2(0.5) - uv) * 2.0, 0.0, 1.0), global_ubo.pt_particle_softness);

	if (factor > 0.0)
	{
		const int particle_index = primitiveID / 2;
		// two texels per particle: the colour, then its motion (particle_motion below)
		vec4 color = texelFetch(particle_color_buffer, particle_index * 2);

		// [Q2RTX] A particle that belongs to the other view contributes
		// nothing - the particle twin of the MATERIAL_FLAG_FX_* test in
		// pt_logic_explosion. transparency.c sets the sign bit of G for
		// first-person-only particles (RF_FIRST_PERSON_FX) and of B for
		// mirror-only ones (RF_REFLECTION_FX): your own plasma beam's sparkle
		// rings, one set on the beam down the barrel, one on its mirror twin.
		const bool first_person_only = (floatBitsToUint(color.g) & 0x80000000u) != 0u;
		const bool reflection_only   = (floatBitsToUint(color.b) & 0x80000000u) != 0u;
		if (reflection_ray ? first_person_only : reflection_only)
			return vec4(0);
		color.gb = abs(color.gb);

		/* CLAMPED, so an alpha ABOVE 1 means "solid disc with a soft rim".

		   `factor` is a radial falloff that only reaches 1 at the exact centre,
		   so a particle submitted at alpha 1 is a translucent blob rather than a
		   disc - right for smoke and sparks, useless for a debug marker you are
		   trying to SEE against a dark room. Submitting alpha 4 makes the
		   falloff saturate out to ~87% of the radius instead.

		   The clamp is what makes that safe: alpha_blend_premultiplied computes
		   bottom.rgb * (1 - top.a), so an unclamped alpha above 1 goes NEGATIVE
		   and subtracts light from whatever is behind it. Every ordinary
		   particle submits alpha <= 1, where this is exactly a no-op. */
		color.a = clamp(color.a * factor, 0.0, 1.0);
		color.rgb *= color.a;

		color.rgb *= global_ubo.prev_adapted_luminance * global_ubo.pt_particle_brightness;

		return color;
	}

	return vec4(0);
}

vec4 pt_logic_beam(int primitiveID, vec2 beam_fade_and_thickness, float hitT, float maxT)
{
	const float x = beam_fade_and_thickness.x;
	const float factor = pow(clamp(x, 0.0, 1.0), global_ubo.pt_beam_softness);

	if (factor > 0.0)
	{
		const int beam_index = primitiveID;
		vec4 color = texelFetch(beam_color_buffer, beam_index);

		color.a *= factor;
		color.rgb *= color.a;

		color.rgb *= global_ubo.prev_adapted_luminance * 20;

	    int texnum = global_ubo.current_frame_idx & (NUM_BLUE_NOISE_TEX - 1);
	    ivec2 texpos = ivec2(rt_LaunchID.xy) & ivec2(BLUE_NOISE_RES - 1);
	    float noise = texelFetch(TEX_BLUE_NOISE, ivec3(texpos, texnum), 0).r;
	    color.rgb *= noise * noise + 0.1;

	    float thickness = beam_fade_and_thickness.y;
	    if (thickness > 0)
	    {
	    	float ratio = clamp((maxT - hitT) / thickness, 0.0, 1.0);
	    	color.rgba *= ratio;
	    }

	    return color;
	}

	return vec4(0);
}

/* GL1 ORDER (pt_q3_effect_gl_order, global_ubo.h; client etl.c etl_gl_order):
   an Enemy Territory effect with a place in the game's drawing order (sprite
   info bits 16-31, 1 = drawn last) is laid over the others by that place, not
   by its distance - a stand-in distance of half its place, which the
   payload's near/far blend (update_payload_transparency) orders by. 0, or the
   switch off: its distance. */
float sprite_order_t(int primitiveID, float hitT)
{
	if (global_ubo.pt_q3_effect_gl_order <= 0.0)
		return hitT;
	const uint order = texelFetch(sprite_texure_buffer, (primitiveID / 2) * 2).w >> 16;
	return order != 0u ? float(order) * 0.5 : hitT;
}

/* (fx21) a sprite's flag for update_payload_dominant: DOMINANT_NOFOG for a nofog
   shader's (info.w bit 11, SPRITE_INFO_NOFOG: client etl.c etl_fx_nofog) */
uint sprite_dominant_flags(int primitiveID)
{
	return (texelFetch(sprite_texure_buffer, (primitiveID / 2) * 2).w & 2048u) != 0u ? DOMINANT_NOFOG : 0u;
}

/* AN ENEMY TERRITORY FLASH ON THE SMOKE (pt_q3_gl1_smoke, global_ubo.h; light17):
   GL1's dlight factor at `at` - the sum over the GL1 dlights (q3_flash entries
   whose .w is below 0, first: q3stages.c q3_flash_upload) of colour x
   min(1, intensity x (1 - |dx| / R)(1 - |dy| / R)(1 - |dz| / R)), a light under
   1/128 left out, at most 1 (q3_compose.glsl q3_gl1_box) */
vec3 q3_gl1_point_light(vec3 at)
{
	vec3 m = vec3(0.0);
	for (int fl = 0; fl < 8; fl++)
	{
		const vec4 fc = global_ubo.q3_flash[fl * 2 + 1];
		if (!(fc.w < 0.0))
			break;
		const vec4 fp = global_ubo.q3_flash[fl * 2];
		const vec3 d = vec3(1.0) - abs(at - fp.xyz) / abs(fp.w);
		if (d.x <= 0.0 || d.y <= 0.0 || d.z <= 0.0)
			continue;
		const float k = -fc.w * d.x * d.y * d.z;
		if (k >= 1.0 / 128.0)
			m += fc.rgb * min(k, 1.0);
	}
	return min(m, vec3(1.0));
}

// `at`: where the ray meets the card (for pt_q3_gl1_smoke)
/* (plan 11.3, pt_q3_smoke_soft) set by pt_logic_sprite for the card it just handed back: the
   distance (world units) over which it fades out in front of what lies behind it on the ray -
   a lit puff of ET smoke, which would otherwise show its straight cut where it meets a floor or
   a stair; 0 = none. Its callers (path_tracer_sprite.rahit, trace_effects_ray's ray query) do it. */
float pt_sprite_soft = 0.0;
/* (smoke2, pt_q3_smoke_light) ... and that card's light for the payload's sum: rgb its light x its
   weight, w the weight, before the card's own cover (update_payload_smoke_light); 0 = none */
vec4 pt_sprite_light = vec4(0.0);
/* (smoke3) set by those callers before it: the ray runs under a liquid's surface (reflect_refract.rgen) */
bool pt_sprite_in_liquid = false;

// `ray_dir`, `hit_t`: the ray's way (unit) and how far along it the card is, for the smoke before it
vec4 pt_logic_sprite(int primitiveID, vec2 bary, vec3 at, vec3 ray_dir, float hit_t)
{
	pt_sprite_soft = 0.0;
	pt_sprite_light = vec4(0.0);
	const vec3 barycentric = vec3(1.0 - bary.x - bary.y, bary.x, bary.y);
	
	vec2 uv;
	if((primitiveID & 1) == 0)
	   uv = vec2(0.0, 1.0) * barycentric.x + vec2(0.0, 0.0) * barycentric.y + vec2(1.0, 0.0) * barycentric.z;
	else
	   uv = vec2(1.0, 0.0) * barycentric.x + vec2(1.0, 1.0) * barycentric.y + vec2(0.0, 1.0) * barycentric.z;

	const int sprite_index = primitiveID / 2;

	// two texels a sprite (transparency.c TR_SPRITE_INFO_SIZE): texture, alpha,
	// tint, flags - then its corners' texture coordinates
	uvec4 info = texelFetch(sprite_texure_buffer, sprite_index * 2);

	// flags bit 2 (SPRITE_INFO_UV): each corner's own (s, t), 16-bit fixed
	// point (1/4096ths) - a Doom 3 muzzle flash's frame of its strip, a turned
	// plasma bolt; repeated past 0..1, or clamped with bit 3
	if ((info.w & 4u) != 0u)
	{
		uvec4 st = texelFetch(sprite_texure_buffer, sprite_index * 2 + 1);
		vec2 c[4];
		for (int k = 0; k < 4; k++)
			c[k] = vec2(float(int(st[k] << 16) >> 16), float(int(st[k]) >> 16)) * (1.0 / 4096.0);
		if ((primitiveID & 1) == 0)
			uv = c[0] * barycentric.x + c[1] * barycentric.y + c[2] * barycentric.z;
		else
			uv = c[2] * barycentric.x + c[3] * barycentric.y + c[0] * barycentric.z;
		uv = ((info.w & 8u) != 0u) ? clamp(uv, 0.0, 1.0) : fract(uv);
	}

	uint texture_index = info.x;
	float alpha = uintBitsToFloat(info.y);
	/* info.w bit 13 (SPRITE_INFO_MIP, client etl.c ALL ITS STAGES, etl_fx_stages): an
	   Enemy Territory mark's picture mipped as GL1 mips it - texels per pixel at its
	   distance, the quad's side (world units) in the second texel. Read at its full
	   size at any distance, a far wood_mrk's pale splinters were single bright texels
	   (orange sparks on a dark ceiling) where the game shows their average. Not with
	   bit 2 (corner (s, t)), which has that texel.
	   The picture's sampler must have its mips (client IF_MIPPED_CLAMP, textures.c
	   tex_sampler_linear_clamp_mip): through the 2D clamp sampler (maxLod 0) any level
	   read mip 0. The pixel is the SCREEN's - the output height, as GL1 draws at the
	   screen's size - not the render height, which under DLSS (pt_dlss 3: 2/3 of it)
	   made the level ~0.6 too high; pt_texture_lod_bias moves it as it moves the walls'
	   (review_day/fixes/mip27) */
	float lod = 0.0;
	if ((info.w & 8196u) == 8192u)
	{
		const float side = uintBitsToFloat(texelFetch(sprite_texure_buffer, sprite_index * 2 + 1).x);
		const vec2 size = vec2(global_textureSize(texture_index, 0));
		const float pixel_angle = 2.0 / (abs(global_ubo.P[1][1]) * float(max(global_ubo.unscaled_height, 1)));
		if (side > 0.0)
			lod = max(log2(max(length(at - global_ubo.cam_pos.xyz) * pixel_angle * max(size.x, size.y) / side, 1e-6))
			          + global_ubo.pt_texture_lod_bias, 0.0);
	}
	vec4 color = global_textureLod(texture_index, uv, lod);
	/* (tracer56, pt_q3_plain_after_rr) AN ET TRACER'S PICTURE ACROSS THE PIXEL, AS GL1'S
	   ANISOTROPIC FILTER READS IT. gfx/misc/tracer's picture is bright only along its middle
	   (2 of 16 texels across a poly 1.6 units wide); GL1 (ET's high preset: anisotropy x16)
	   averages it across each display pixel, an even line ~2.6 pixels wide at 450 units. One
	   point a ray met the core or not: dashes, and over a whole stretch of the line, where
	   the core fell between the samples' rows, none. Corners' (s, t) (bit 2), a plain add
	   (bit 6 with bit 8): its short edge's world length in tint's spare low byte (7 bits,
	   2^((b - 64) / 8) units) and which edge (bit 7: corner 0 to 3, else 0 to 1)
	   (transparency.c); eight reads across one display pixel there, along that edge's (s, t) */
	if (global_ubo.pt_q3_plain_after_rr > 0.0 && (info.w & (4u | 64u | 256u | 2u)) == (4u | 64u | 256u) && (info.z & 127u) != 0u)
	{
		uvec4 st = texelFetch(sprite_texure_buffer, sprite_index * 2 + 1);
		vec2 c[4];
		for (int k = 0; k < 4; k++)
			c[k] = vec2(float(int(st[k] << 16) >> 16), float(int(st[k]) >> 16)) * (1.0 / 4096.0);
		const vec2 across = ((info.z & 128u) != 0u) ? c[3] - c[0] : c[1] - c[0];
		const float edge = exp2((float(info.z & 127u) - 64.0) / 8.0);
		/* (tracer58, pt_q3_plain_read) across the spacing of the eye's rays - pt_q3_plain_read render
		   pixels - so the reads of two neighbouring rays meet and the middle cannot fall between
		   them; 0: one display pixel (tracer56: 2/3 of the spacing at DLSS Quality, a gap of 1/3) */
		const float pixel_angle = (global_ubo.pt_q3_plain_read > 0.0)
			? 2.0 * global_ubo.pt_q3_plain_read / (abs(global_ubo.P[1][1]) * float(max(global_ubo.height, 1)))
			: 2.0 / (abs(global_ubo.P[1][1]) * float(max(global_ubo.unscaled_height, 1)));
		const float f = min(length(at - global_ubo.cam_pos.xyz) * pixel_angle / edge, 1.0);
		vec4 sum = vec4(0.0);
		for (int k = 0; k < 8; k++)
		{
			vec2 u = uv + across * (f * ((float(k) + 0.5) / 8.0 - 0.5));
			u = ((info.w & 8u) != 0u) ? clamp(u, 0.0, 1.0) : fract(u);
			sum += global_textureLod(texture_index, u, 0.0);
		}
		color = sum * 0.125;
	}
	const vec3 picture = color.rgb;    // (before its tint: pt_q3_effect_numbers)

	/* info.w bit 5 (SPRITE_INFO_GLOW): a Doom 3 added particle - fire, smoke
	   puffs (transparency.c EFFECT MATERIALS). Doom 3 added its picture times
	   its colour to the screen in the display's values: here the picture
	   (encoded back, as the hardware decoded it) times its colour (its
	   material's tint folded in) times its brightness (the alpha slot, its
	   material's emissive_factor), handed back with the alpha -2 for the
	   payload's display-space sum (RayPayloadEffects.d3_glow, pt_d3_glow),
	   clipped and made light once. Each added as light on its own, the pipe
	   fire was dim at 1 and bright smoke at 500 (Matt, 2026-11-30). */
	if ((info.w & 32u) != 0u)
	{
		vec3 tint = (info.z != 0u) ? vec3(float((info.z >> 24) & 0xffu), float((info.z >> 16) & 0xffu),
		                                  float((info.z >> 8) & 0xffu)) / 255.0 : vec3(1.0);
		vec3 shown = pow(clamp(color.rgb, vec3(0.0), vec3(1.0)), vec3(1.0 / 2.2)) * tint * max(alpha, 0.0);
		return vec4(shown, -2.0);
	}

	/* info.w bit 7 (SPRITE_INFO_STAIN, with FILTER): a melted Doom 3 monster's
	   blood pool on the floor (client doom3.c THE BLOODY MELT) - what is under
	   it multiplied toward its tint by its picture's alpha (bloodpool01_jim's
	   shape) times its own: a multiply on the surface's albedo, as a wound's */
	if ((info.w & 192u) == 192u)
	{
		vec3 stain = vec3(float((info.z >> 24) & 0xffu), float((info.z >> 16) & 0xffu),
		                  float((info.z >> 8) & 0xffu)) / 255.0;
		return vec4(mix(vec3(1.0), stain, clamp(color.a * alpha, 0.0, 1.0)), -1.25);   // on the floor only (pt_d3_wound_reach)
	}

	// info.z is a packed RGBA tint, written as 0xffffffff by ordinary sprites
	// and as the "rgba" key by a rerelease misc_flare. Zero means "no tint",
	// which only happens if something forgot to write it.
	if (info.z != 0u)
	{
		vec3 tint = vec3(float((info.z >> 24) & 0xffu),
		                 float((info.z >> 16) & 0xffu),
		                 float((info.z >>  8) & 0xffu)) / 255.0;
		color.rgb *= tint;
	}

	/* info.w bit 4 (SPRITE_INFO_COLOR): a Doom 3 blended particle - dust, smoke
	   not taken as gas - is a colour laid over the view at its alpha, not a
	   light. Below, every sprite is a glow at 2000 times the exposure, made
	   linear by its luminance (which keeps its display hue): mars_city1's
	   red-brown mc_blowdust (0.31 0.19 0.14) came out white puffs 13 times as
	   bright as the sky behind (2026-11-29; Doom 3 drew a brown haze darker
	   than the sky). Each channel to light, at the level the exposure shows
	   as that colour: the adapted luminance is its middle grey, 0.18. */
	if ((info.w & 16u) != 0u)
	{
		color.a *= alpha;
		/* AN ENEMY TERRITORY EFFECT IN ITS OWN COLOUR (pt_q3_effect_numbers,
		   global_ubo.h): the game lays the picture's numbers times its colour
		   over the screen. So the picture back to its numbers (it is read
		   decoded), times the colour, made light once, at a white wall in full
		   light: etl_ice's white chimney smoke 120 of 255 as the game's, where
		   decoded twice and at the exposure's grey it was 0.6 of that light.
		   Only where the map has the game's full light (pt_maxlight). */
		if (global_ubo.pt_q3_effect_numbers > 0.0 && global_ubo.pt_maxlight > 0.0)
		{
			vec3 tint = (info.z != 0u) ? vec3(float((info.z >> 24) & 0xffu), float((info.z >> 16) & 0xffu),
			                                  float((info.z >> 8) & 0xffu)) / 255.0 : vec3(1.0);
			vec3 shown = clamp(linear_to_srgb(clamp(picture, vec3(0.0), vec3(1.0))) * tint, vec3(0.0), vec3(1.0));
			/* (plan 11.3, smoke2: pt_q3_smoke_light; client etl.c VOLUMETRIC SMOKE) a puff of smoke in
			   the light where it is. Its colour stays stock's; its light goes to the payload's
			   weighted sum (pt_sprite_light, path_tracer_transparency.glsl q3_smoke_relit), which
			   takes every blended card's (1 for one that is not lit), so what is mixed with the
			   smoke keeps its part. From the tint's low byte (255 = unlit): the place's light,
			   2^((n - 30) / 24) from its top 5 bits, at most 1 (stock's own grey), and the directed
			   share of it, n / 7 from the low 3 bits. */
			const uint smoke_byte = info.z & 0xffu;
			const bool smoke_on = global_ubo.q3_smoke_info.x > 0.0 && global_ubo.pt_q3_smoke_light > 0.0;
			const bool smoke_lit = smoke_on && info.z != 0u && smoke_byte != 255u && smoke_byte != 0u;
			if (smoke_lit)
			{
				/* (smoke3) no smoke under water: a puff ends at the water it hangs into, fading out in
				   front of it as before a floor. Its lower half, seen through the surface, began in full
				   right under that fade: a dark straight line of bare water between the two. */
				if (pt_sprite_in_liquid)
					return vec4(0.0);
				pt_sprite_soft = max(global_ubo.pt_q3_smoke_soft, 0.0);
			}
			// (light17) lit by a gun's flash or an explosion as a surface is (pt_q3_gl1_smoke)
			const bool flashes = global_ubo.q3_flash[1].w < 0.0;
			if (global_ubo.pt_q3_gl1_smoke > 0.0 && flashes && !smoke_lit)
				shown = min(shown * (vec3(1.0) + global_ubo.pt_q3_gl1_smoke * q3_gl1_point_light(at)), vec3(1.0));
			if (smoke_on && color.a > 0.0)
			{
				// (the light's way: the sun's where the map has one - the light the grid has from about there is mostly its)
				const vec3 way = (global_ubo.sun_visible != 0) ? global_ubo.sun_direction : global_ubo.q3_smoke_way.xyz;
				float toward, whole, before;
				q3_smoke_taus(at, way, ray_dir, hit_t, toward, whole, before);
				vec3 light = vec3(1.0);
				if (smoke_lit)
				{
					/* what comes through a thick scattering cloud falls as 1 / (1 + K tau), not as
					   e^-tau: its heart is dim, not black. Over its mean along the light's way through
					   the cloud - log(1 + K whole) / (K whole) - so the cloud as a whole keeps the
					   place's light, its sun side above it and its far side below. Three fifths at the
					   directed share, the ambient (mostly from above as well) the other two. */
					const float K = 0.3;
					const float x = K * whole;
					const float mean = x > 1e-3 ? log(1.0 + x) / x : 1.0;
					const float turn = global_ubo.pt_q3_smoke_contrast * (0.4 + 0.6 * float(smoke_byte & 7u) / 7.0);
					float shade = max(1.0 + turn * (1.0 / ((1.0 + K * toward) * mean) - 1.0), 0.0);
					/* ... and each puff is a ball of its own: its edge toward the light lighter, the other
					   darker (its middle and half its side: transparency.c, a
					   square sprite's; a trail's strip has none) */
					if ((info.w & 8196u) == 0u && global_ubo.pt_q3_smoke_puff > 0.0)
					{
						const vec4 ball = uintBitsToFloat(texelFetch(sprite_texure_buffer, sprite_index * 2 + 1));
						if (ball.w > 0.0)
							shade *= max(1.0 + global_ubo.pt_q3_smoke_puff * clamp(dot(at - ball.xyz, way) / ball.w, -1.0, 1.0), 0.0);
					}
					/* (smoke3) the side above the mean is held near stock's brightness: this much of what it
					   has over it (the eye on the lit side sees little else: 12-19% over stock before) */
					if (shade > 1.0)
						shade = 1.0 + (shade - 1.0) * global_ubo.pt_q3_smoke_bright;
					light = vec3(exp2((float(smoke_byte >> 3) - 30.0) / 24.0) * shade);
					// ... and the flashes' and explosions' (GL1's dlight factor, as on a surface)
					const float flash_k = max(global_ubo.pt_q3_gl1_smoke, global_ubo.pt_q3_smoke_flash);
					if (flash_k > 0.0 && flashes)
						light *= vec3(1.0) + flash_k * q3_gl1_point_light(at);
				}
				// as the eye sees it through the smoke before it; a black card adds no light: no weight
				const float weight = exp(-before) * max(shown.r, max(shown.g, shown.b));
				pt_sprite_light = vec4(light, 1.0) * weight;
			}
			color.rgb = srgb_to_linear(shown) * global_ubo.pt_maxlight * color.a;
			return color;
		}
		color.rgb = pow(max(color.rgb, vec3(0.0)), vec3(2.2)) * color.a * (global_ubo.prev_adapted_luminance / 0.18);
		return color;
	}

	// info.w bit 1: a Quake III mark - a bullet hole or a scorch (client
	// q3weapons.c, RF_DECAL). Quake III blends them GL_ZERO
	// GL_ONE_MINUS_SRC_COLOR: what is under one is darkened by its brightness
	// and nothing is added, which is black over the surface at that coverage.
	// pt_decal_filter 1: as the game did it, what is under one times 1 - its
	// colour - in the display's values, as the game's blend was (a splat
	// black outside and cyan inside leaves the floor red) - handed back as a
	// multiply, the alpha -1 (update_payload_filter; primary_rays.rgen puts it
	// on the surface's albedo)
	if ((info.w & 2u) != 0u)
	{
		/* info.w bit 12 (SPRITE_INFO_BRIGHTEN, with FILTER): an ET bullet mark's
		   second stage, GL_DST_COLOR GL_ONE (client etl.c ALL ITS STAGES,
		   etl_fx_stages) - the screen's numbers times 1 + c, c its picture's
		   numbers x its colour x its alpha (the decal's fade): its rim lighter
		   than the wall. As light: that factor to the power 2.2, a multiply of
		   the albedo of the surface behind it, past 1 (update_payload_filter keeps
		   up to 4; primary_rays.rgen holds that albedo at 1, as the game's screen
		   clips at white) */
		if ((info.w & 4096u) != 0u)
		{
			vec3 tint = (info.z != 0u) ? vec3(float((info.z >> 24) & 0xffu), float((info.z >> 16) & 0xffu),
			                                  float((info.z >> 8) & 0xffu)) / 255.0 : vec3(1.0);
			vec3 c = clamp(linear_to_srgb(clamp(picture, vec3(0.0), vec3(1.0))) * tint * clamp(alpha, 0.0, 1.0), vec3(0.0), vec3(1.0));
			/* -1.0 as the mark's own darkening, not a Doom 3 wound's -1.25: the game's
			   decal is already cut to its surface, and pt_d3_wound_reach (a Doom 3
			   setting) is not to say where an ET mark's rim shows (marks25) */
			return vec4(pow(vec3(1.0) + c, vec3(2.2)), -1.0);
		}
		/* info.w bit 15 (SPRITE_INFO_INK, client etl.c etl_decals_ink): an ET bullet hole,
		   GL_ZERO GL_ONE_MINUS_SRC_ALPHA - the wall's numbers times 1 - its picture's alpha
		   x its alpha (the fade) - laid on the albedo of the surface behind it, as the
		   darkening marks are, not as a black colour in the effects' layer: that layer
		   goes through Ray Reconstruction's upscale as a colour over its output, and a
		   far hole (2-3 pixels) came out soft and a third lighter than the game's
		   (review_day/fixes/far29). The power it is made light with in the tint's red byte
		   x 50 (etl_decals_ink_power; 2.2 when 0) */
		if ((info.w & 32768u) != 0u)
		{
			const float k = float((info.z >> 24) & 0xffu) / 50.0;
			return vec4(vec3(pow(1.0 - clamp(color.a * alpha, 0.0, 1.0), k > 0.0 ? k : 2.2)), -1.0);
		}
		// info.w bit 6 (SPRITE_INFO_FILTER): a Doom 3 wound on a body (client
		// doom3.c WOUNDS: hurt02, GL_DST_COLOR GL_ZERO) - what is under it times
		// its picture, handed back as a multiply whatever pt_decal_filter says
		// (its old way would lay a black square over the skin)
		// (the alpha -1.25: only on the surface right behind it, pt_d3_wound_reach),
		// softened by pt_d3_wound_strength - stacked on a face they went black
		if ((info.w & 64u) != 0u)
		{
			const vec3 m = mix(vec3(1.0), clamp(color.rgb, vec3(0), vec3(1)), clamp(alpha, 0.0, 1.0));
			const float k = global_ubo.pt_d3_wound_strength;
			return vec4(k > 0.0 ? pow(max(m, vec3(1e-4)), vec3(k)) : vec3(1.0), -1.25);
		}
		if (global_ubo.pt_decal_filter != 0)
		{
			vec3 shown = pow(clamp(color.rgb, vec3(0), vec3(1)), vec3(1.0 / 2.2)) * clamp(alpha, 0.0, 1.0);
			/* (client etl.c etl_decals_burn_power, clip35) an ET scorch: the power it is made light with in
			   the tint's low byte x 50 - every other quad and sprite writes 255 there (2.2 as before) */
			const uint kb = info.z & 0xffu;
			const float kp = (info.z != 0u && kb != 0u && kb != 255u) ? float(kb) / 50.0 : 2.2;
			return vec4(pow(vec3(1.0) - clamp(shown, vec3(0), vec3(1)), vec3(kp)), -1.0);
		}
		return vec4(0.0, 0.0, 0.0, clamp(luminance(color.rgb) * alpha, 0.0, 1.0));
	}

	/* info.w bit 8 (SPRITE_INFO_SOFT_ADD, with bit 0): an Enemy Territory soft add -
	   the flamethrower's fire, blendFunc GL_ONE (bit 9: GL_SRC_ALPHA)
	   GL_ONE_MINUS_SRC_COLOR (client etl.c etl_fx_soft_add; gl1_19). The game lays
	   s + (1 - s) x the screen in the screen's numbers, s its picture's numbers x
	   its colour, channel by channel - so a stack of them is 1 - (1 - s1)(1 - s2)..
	   in any order, and a stack of orange cards whitens. Handed back as
	   -ln(1 - s) with the alpha -3, for the payload's sum (RayPayloadEffects.d3_glow
	   with .w 1: update_payload_etsoft; path_tracer_transparency.glsl
	   et_soft_layer lays the stack's S over what is behind). Only where the map
	   has the game's full light. */
	if ((info.w & 257u) == 257u && global_ubo.pt_q3_effect_numbers > 0.0 && global_ubo.pt_maxlight > 0.0)
	{
		vec3 tint = (info.z != 0u) ? vec3(float((info.z >> 24) & 0xffu), float((info.z >> 16) & 0xffu),
		                                  float((info.z >> 8) & 0xffu)) / 255.0 : vec3(1.0);
		vec3 s = clamp(linear_to_srgb(clamp(picture, vec3(0.0), vec3(1.0))) * tint, vec3(0.0), vec3(1.0));
		if ((info.w & 512u) != 0u)
			s *= clamp(color.a * alpha, 0.0, 1.0);
		if (max(s.r, max(s.g, s.b)) <= 1.0 / 512.0)
			return vec4(0.0);
		// (fx21) bit 10 (SPRITE_INFO_SOFT_ORDER, etl_fx_soft_order): -3.5 - laid at its place, unfogged
		/* (thin52) bit 6 (SPRITE_INFO_PLAIN_ADD: an ET tracer, GL_ONE GL_ONE; etl_fx_add_gl1): -4 / -4.5 -
		   summed with the stack, which, while it holds only plain adds, compositing.comp adds to the
		   screen's numbers in full (s + behind, as GL1 adds it), not as s + (1 - s) x behind */
		const bool plain = (info.w & 64u) != 0u;
		return vec4(-log(vec3(1.0) - min(s, vec3(0.996))), ((info.w & 1024u) != 0u ? -3.5 : -3.0) - (plain ? 1.0 : 0.0));
	}

	/* info.w bit 14 (SPRITE_INFO_STAGE, etl_fx_stages): a further stage of an ET effect's
	   shader (a mark's pale splinters or ring) is drawn only as the game lays it - the
	   soft add above, in the game's numbers at its full light. Where that is not on
	   (pt_q3_effect_numbers 0, a map with no full light) it is left out: as a glow at the
	   exposure, below, metal_mrk's ring blew out white (review_day/fixes/marks23 crop 05) */
	if ((info.w & 16384u) != 0u)
		return vec4(0.0);

	// info.w bit 0: the sprite is an additive corona - a rerelease misc_flare
	// image is greyscale with no alpha channel at all, so its brightness is
	// what decides how much of it covers the pixel.
	if ((info.w & 1u) != 0u)
		color.a = luminance(color.rgb);

	color.a *= alpha;
	float lum = luminance(color.rgb);
	if(lum > 0)
	{
		float lum2 = pow(lum, 2.2);
		color.rgb = color.rgb * (lum2 / lum) * color.a * alpha;

		color.rgb *= global_ubo.prev_adapted_luminance * 2000;
	}

	return color;
}

vec4 pt_logic_explosion(int primitiveID, int instanceID, uint instanceCustomIndex, vec3 worldRayDirection, vec2 bary, bool reflection_ray)
{
	// NOTE: The explosions use a different primitive addressing scheme from the other geometry.
	// This is because the other geometry lives in the geometry TLAS, and the explosions are in the effects TLAS,
	// which makes the instanceID values point to wrong entries in the tlas_instance_model_indices array.
	// So the buffer index is fixed, and the prim offset is stored in instanceCustomIndex here.
	const uint primitive_id = primitiveID + instanceCustomIndex;
	const uint buffer_idx = VERTEX_BUFFER_INSTANCED;
	const Triangle triangle = load_triangle(buffer_idx, primitive_id);

	// [Q2RTX] An effect that belongs to the other view contributes nothing.
	// The first-person muzzle flash is drawn at the VIEW muzzle, which is up at
	// eye level - in a mirror that reads as a flash coming out of your model's
	// face. Its world-space twin is drawn at the third-person gun and is the one
	// mirrors should see. See MATERIAL_FLAG_FX_* in constants.h.
	if (reflection_ray)
	{
		if ((triangle.material_id & MATERIAL_FLAG_FX_FIRST_PERSON) != 0)
			return vec4(0);
	}
	else
	{
		if ((triangle.material_id & MATERIAL_FLAG_FX_REFLECTION) != 0)
			return vec4(0);
	}

	const vec3 barycentric = vec3(1.0 - bary.x - bary.y, bary.x, bary.y);
	const vec2 tex_coord = triangle.tex_coords * barycentric;

	MaterialInfo minfo = get_material_info(triangle.material_id);
	vec4 emission = global_textureLod(minfo.base_texture, tex_coord, 0);

	if((triangle.material_id & MATERIAL_KIND_MASK) == MATERIAL_KIND_EXPLOSION)
	{
		const vec3 normal = triangle.normals * barycentric;
		emission.rgb = mix(emission.rgb, get_explosion_color(normal, worldRayDirection.xyz), triangle.alpha);
		emission.rgb *= global_ubo.pt_explosion_brightness;
	}

	emission.a *= triangle.alpha;
	emission.rgb *= emission.a;

	emission.rgb *= global_ubo.prev_adapted_luminance * 500;

	return emission;
}

// Adapted from: http://www.pbr-book.org/3ed-2018/Utilities/Mathematical_Routines.html#SolvingQuadraticEquations
bool solve_quadratic(in float a, in float b, in float c, out vec2 t)
{
	float discrim = b * b - 4 * a * c;
	if (discrim < 0) return false;
	float q;
	if (b < 0)
		q = -0.5 * (b - sqrt(discrim));
	else
		q = -0.5 * (b + sqrt(discrim));
	float t0 = q / a;
	float t1 = c / q;
	t = vec2(min(t0, t1), max(t0, t1));
	return true;
}

bool hit_cylinder(in vec3 o, in vec3 d, in float radius, out vec2 t)
{
	// Adapted from: http://www.pbr-book.org/3ed-2018/Shapes/Cylinders.html#IntersectionTests
	float a = dot(d.xy, d.xy);
	float b = 2 * dot(d.xy, o.xy);
	float c = dot(o.xy, o.xy) - radius * radius;

	return solve_quadratic(a, b, c, t);
}

bool hit_sphere(in vec3 o, in vec3 d, in float radius, out vec2 t)
{
	// Adapted from: http://www.pbr-book.org/3ed-2018/Shapes/Spheres.html#IntersectionTests
	float a = dot(d, d);
	float b = 2 * dot(d, o);
	float c = dot(o, o) - radius * radius;

	return solve_quadratic(a, b, c, t);
}

/*
  A lightning beam is a thin bolt that wanders inside a fatter cylinder rather
  than a straight tube. Two sine pairs at different rates give a rope that never
  visibly repeats, and scrolling them ALONG the bolt (rather than just phasing in
  place) is what reads as energy travelling down it.

  LIGHTNING_BOUNDS is how much wider than the bolt the test cylinder has to be to
  contain that wander - it must not exceed the AABB padding in transparency.c.
*/
#define LIGHTNING_BOUNDS   2.2
#define LIGHTNING_CORE     0.55
#define LIGHTNING_STEPS    12
// How fast the crackle travels. One knob for the whole effect - the per-octave
// rates below keep their ratios, which is what stops the pattern visibly
// repeating, so scale them together rather than editing them individually.
//
// Worth knowing what this buys, because the first two values here were far too
// slow to read as lightning. The octaves run at 4.1 / 6.1 / 9.0 rad/s BEFORE
// this multiplier - so at 1.0 the finest detail is a 1.4 Hz wallow, and even at
// 2.2 it was only 3.2 Hz. At 11.0 they land at roughly 7 / 11 / 16 Hz, which is
// where the eye stops tracking individual waves and just sees it crackle.
// (60 Hz display, so ~16 Hz is still well inside Nyquist - going much past
// ~25 Hz would start to strobe rather than flicker.)
#define LIGHTNING_SPEED    11.0

/*
  THREE octaves, not one. A single sine at high amplitude does not read as
  lightning - it reads as a rope or a snake, which is what the first attempt at
  this looked like. What sells it is a modest overall displacement carrying
  progressively finer, faster detail, so the eye sees crackle rather than a
  smooth curve.

  Amplitude is deliberately under half the beam radius: the retail beam wanders
  by about its own thickness, not several times it.
*/
vec2 lightning_offset(float z, float radius, float t)
{
	t *= LIGHTNING_SPEED;

	float s = z * 0.09;
	vec2 a = vec2(sin(s * 1.00 + t * 4.1), cos(s * 1.13 - t * 3.3));
	vec2 b = vec2(sin(s * 2.70 - t * 6.1), cos(s * 3.10 + t * 5.2));
	vec2 c = vec2(sin(s * 6.30 + t * 9.0), cos(s * 7.10 - t * 8.0));
	return (a * 0.55 + b * 0.30 + c * 0.15) * radius * 0.45;
}

bool pt_logic_beam_intersection(int beam_index,
	vec3 worldRayOrigin, vec3 worldRayDirection,
	float rayTmin, float rayTmax, out vec2 beam_fade_and_thickness, out float tShapeHit)
{
	beam_fade_and_thickness = vec2(0);
	tShapeHit = 0;

	const uvec4 beam_info[3] = { texelFetch(beam_info_buffer, beam_index * 3),
								 texelFetch(beam_info_buffer, beam_index * 3 + 1),
								 texelFetch(beam_info_buffer, beam_index * 3 + 2) };
	/* Transform from world space to "beam space" (really, object space),
	   where the beam starts at the origin and points towards +Z */
	const mat4 world_to_beam = mat4(unpackHalf4x16(beam_info[1].xy),
									unpackHalf4x16(beam_info[1].zw),
									unpackHalf4x16(beam_info[2].xy),
									uintBitsToFloat(beam_info[0]));
	// Negative radius is the "this is lightning" flag - see transparency.c.
	const float beam_radius_raw = uintBitsToFloat(beam_info[2].z);
	const bool  beam_lightning  = beam_radius_raw < 0.0;
	const float beam_radius     = abs(beam_radius_raw);
	const float beam_length     = uintBitsToFloat(beam_info[2].w);

	// the bolt wanders, so test against the volume it can wander in
	const float test_radius = beam_lightning ? beam_radius * LIGHTNING_BOUNDS
	                                         : beam_radius;

	// Ray origin, direction in "beam space"
	const vec3 o = (world_to_beam * vec4(worldRayOrigin, 1)).xyz;
	const vec3 d = (world_to_beam * vec4(worldRayDirection, 0)).xyz;

	vec2 t;
	if(!hit_cylinder(o, d, test_radius, t)) 
		return false;

	// The intersection Z values (ie "height on beam")
	vec2 hit_z = vec2(o.z) + vec2(d.z) * t;
	/* Check if we hit outside the cylinder bounds -
	   if so, see if we hit the "end spheres",
	   and update the hit location */
	bvec2 hit_below_0 = lessThan(hit_z, vec2(0));
	if(any(hit_below_0))
	{
		vec2 t_sphere;
		if(!hit_sphere(o, d, test_radius, t_sphere))
			return false;

		if(hit_below_0.x) t.x = max(t.x, t_sphere.x);
		if(hit_below_0.y) t.y = min(t.y, t_sphere.y);
	}

	bvec2 hit_above_end = greaterThan(hit_z, vec2(beam_length));
	if(any(hit_above_end))
	{
		vec2 t_sphere;
		if(!hit_sphere(o - vec3(0, 0, beam_length), d, test_radius, t_sphere))
			return false;

		if(hit_above_end.x) t.x = max(t.x, t_sphere.x);
		if(hit_above_end.y) t.y = min(t.y, t_sphere.y);
	}

	if((t.x >= rayTmax) || (t.y < rayTmin))
		return false;

	tShapeHit = t.x;
	if (tShapeHit < rayTmin)
	{
		tShapeHit = t.y;
		if (tShapeHit >= rayTmax)
			return false;
	}

	// Compute points on ray and beam center where they're closest to each other
	const vec3 perp_norm = normalize(vec3(d.y, -d.x, 0));
	const vec3 n2 = vec3(-perp_norm.y, perp_norm.x, 0);
	const float t1 = dot(-o, n2) / dot(d, n2);
	const vec3 n1 = cross(d, perp_norm);
	const float t2 = dot(o, n1) / n1.z;

	const vec3 c_ray = o + t1 * d; // Point on ray closest to beam center
	const vec3 c_beam = vec3(0, 0, t2); // Point on beam closest to ray

	/* Compute "distance" to beam center used for beam intensity.
	   Using the closest distance between the ray and the beam line segment
	   looks best when the beam is seen from the side;
	   Using the closest distance between the ray and the beam infinitely
	   extended looks looks best when looking at the beam "head on"
	   (ray parallel to beam) -
	   so mix between those two, based on the ray/beam angle.
	 */
	const float dist_side = distance(c_ray, vec3(0, 0, clamp(t2, 0, beam_length)));
	const float dist_head = distance(c_ray, c_beam);
	const float dist = mix(dist_side, dist_head, abs(d.z));

	float fade;
	float thickness = t.y - t.x;

	if (beam_lightning)
	{
		/* Measure to the DISPLACED centre line, which is what bends the beam.
		   c_ray CANNOT be reused for this: it is the point on the ray closest to
		   the STRAIGHT axis, which is not the point closest to a curve that has
		   been pushed sideways - using it made the bolt break up into sparse
		   speckle instead of a line. So walk the ray's span inside the cylinder
		   and keep the closest approach to the curve. */
		const float core = beam_radius * LIGHTNING_CORE;
		const float t_lo = max(t.x, rayTmin);
		const float t_hi = min(t.y, rayTmax);

		float closest = 1e9;
		for (int si = 0; si < LIGHTNING_STEPS; si++)
		{
			const float f = (float(si) + 0.5) / float(LIGHTNING_STEPS);
			const vec3 p = o + d * mix(t_lo, t_hi, f);
			const float z = clamp(p.z, 0, beam_length);
			const vec2 off = lightning_offset(z, beam_radius, global_ubo.time);
			closest = min(closest, distance(p, vec3(off, z)));
		}

		fade = 1.0 - closest / core;

		// depth fade should behave like the thin bolt, not the wide test volume
		thickness = 2 * core;
	}
	else
	{
		fade = 1.0 - dist / beam_radius;
		fade *= clamp(thickness / (2 * beam_radius), 0, 1);
	}

	beam_fade_and_thickness = vec2(fade, thickness);
	return true;
}
