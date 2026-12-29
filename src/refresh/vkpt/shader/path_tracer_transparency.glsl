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

#ifndef PATH_TRACER_TRANSPARENCY_GLSL_
#define PATH_TRACER_TRANSPARENCY_GLSL_

vec4 evaluate_fog(uvec4 fog, float t1, float t2)
{
	vec2 fog_bounds = unpackHalf2x16(fog.z);
	vec2 fog_density = unpackHalf2x16(fog.w) / 65536.0; // same scale as in find_fog_volume(...)
	vec3 fog_color = unpackHalf4x16(fog.xy).rgb;

	t1 = max(t1, fog_bounds.x);
	t2 = min(t2, fog_bounds.y);

	if (t1 >= t2)
		return vec4(0);

	// solution to the diff equation: dL = -(at+b) dt,
	// where L is luminance and alpha is (1 - L_out / L_in),
	// a and b are the density function parameters
	float alpha = 1.0 - exp((t1 * t1 - t2 * t2) * fog_density.x + (t1 - t2) * fog_density.y);

	return vec4(fog_color * alpha, alpha);
}

void blend_fogs(in RayPayloadEffects rp, float t1, float t2, inout vec4 accumulated_color)
{
	// Blend the further fog volume first...
	if (rp.fog2.w != 0) // test the density for being nonzero
	{
		vec4 fog_color = evaluate_fog(rp.fog2, t1, t2);
		accumulated_color = alpha_blend_premultiplied(fog_color, accumulated_color);
	}

	// ...Then blend the closer volume.
	if (rp.fog1.w != 0)
	{
		vec4 fog_color = evaluate_fog(rp.fog1, t1, t2);
		accumulated_color = alpha_blend_premultiplied(fog_color, accumulated_color);
	}
}

// pt_decal_filter: one more darkening decal's multiply (RayPayloadEffects.decal_filter)
/* ... and one that brightens (an ET bullet mark's rim, SPRITE_INFO_BRIGHTEN): the
   multiply past 1, up to 4 - its rgb the multiply over k, its alpha 1 - (k - 1) / 3
   (decal_filter_scale). Below 1 everywhere, as before bit for bit (alpha 1, k 1). */
float decal_filter_scale(uint f)
{
	return 1.0 + 3.0 * (1.0 - unpackUnorm4x8(f).a);
}

void update_payload_filter(inout RayPayloadEffects rp, vec3 m)
{
	const vec4 f = unpackUnorm4x8(rp.decal_filter);
	if (f.a >= 1.0 && max(m.r, max(m.g, m.b)) <= 1.0)
	{
		rp.decal_filter = packUnorm4x8(vec4(f.rgb * clamp(m, vec3(0), vec3(1)), 1.0));
		return;
	}
	const vec3 total = f.rgb * decal_filter_scale(rp.decal_filter) * clamp(m, vec3(0), vec3(4));
	const float k = clamp(max(total.r, max(total.g, total.b)), 1.0, 4.0);
	rp.decal_filter = packUnorm4x8(vec4(total / k, 1.0 - (k - 1.0) / 3.0));
}

/* (fog33) ONE BLENDED CARD OVER ANOTHER IN THE SCREEN'S NUMBERS (pt_q3_effect_stack_numbers,
   global_ubo.h): `top` over `bottom` (premultiplied light) as GL1 blends them - each to the
   numbers of full light (its light over its alpha and full light, clipped there: what is
   over that stays light, added on top), over in numbers, made light again at the sum's
   alpha. Exact for any stack of cards within full light, as the layer is then laid over
   the picture in numbers (compositing.comp q3_layer_in_numbers). */
bool q3_stack_in_numbers()
{
	return global_ubo.pt_q3_effect_stack_numbers > 0.0 && global_ubo.pt_q3_effect_numbers > 0.0
		&& global_ubo.pt_q3_effect_layer_in_numbers > 0.0 && global_ubo.pt_maxlight > 0.0;
}

vec4 q3_over_in_numbers(vec4 top, vec4 bottom)
{
	if (top.a <= 1.0 / 512.0 || bottom.a <= 1.0 / 512.0 || top.a >= 1.0)
		return alpha_blend_premultiplied(top, bottom);
	const float white = global_ubo.pt_maxlight;
	const vec3 ct = clamp(top.rgb / (top.a * white), vec3(0.0), vec3(1.0));
	const vec3 cb = clamp(bottom.rgb / (bottom.a * white), vec3(0.0), vec3(1.0));
	const vec3 xt = max(top.rgb - ct * (top.a * white), vec3(0.0));
	const vec3 xb = max(bottom.rgb - cb * (bottom.a * white), vec3(0.0));
	const float a = top.a + (1.0 - top.a) * bottom.a;
	const vec3 n = linear_to_srgb(ct) * top.a + (1.0 - top.a) * linear_to_srgb(cb) * bottom.a;
	return vec4(srgb_to_linear(clamp(n / a, vec3(0.0), vec3(1.0))) * (a * white) + xt + (1.0 - top.a) * xb, a);
}

void update_payload_transparency(inout RayPayloadEffects rp, vec4 color, float hitT)
{
	vec4 accumulated_color = unpackHalf4x16(rp.transparency);
	vec2 distances = unpackHalf2x16(rp.distances);

	/* (dust29, pt_q3_effect_order_ties) a quad of the nearest place so far (GL1 ORDER's
	   stand-in distance, shared by every quad of one shader) over everything gathered,
	   as GL1 draws it after every later place - not under it */
	if(hitT < distances.x || distances.x == 0 || (hitT == distances.x && global_ubo.pt_q3_effect_order_ties > 0.0))
	{
		if (distances.x > 0)
		{
			blend_fogs(rp, hitT, distances.x, accumulated_color);
		}
		accumulated_color = q3_stack_in_numbers() ? q3_over_in_numbers(color, accumulated_color)
			: alpha_blend_premultiplied(color, accumulated_color);
		distances.x = hitT;
	}
	else
	{
		if (hitT > distances.y && distances.y > 0)
		{
			blend_fogs(rp, distances.y, hitT, accumulated_color);
		}
		accumulated_color = q3_stack_in_numbers() ? q3_over_in_numbers(accumulated_color, color)
			: alpha_blend_premultiplied(accumulated_color, color);
	}
	
	distances.y = max(distances.y, hitT);

	rp.transparency = packHalf4x16(accumulated_color);
	rp.distances = packHalf2x16(distances);
}

/* pt_dlss_particle_layer 2: remember the most opaque single hit. Ray Reconstruction takes ONE
   motion vector per pixel for its transparency overlay, so it follows whatever covers the pixel
   most. `particle` is the particle's index + 1, 0 for an effect that does not move with one. */
void update_payload_dominant(inout RayPayloadEffects rp, float alpha, float hitT, uint particle)
{
	if (alpha > rp.dominant_alpha)
	{
		rp.dominant_alpha = alpha;
		rp.dominant_t = hitT;
		rp.dominant_particle = particle;
	}
}

// pt_d3_glow: one more Doom 3 added particle, in the display's values
// (RayPayloadEffects.d3_glow)
void update_payload_d3glow(inout RayPayloadEffects rp, vec3 shown)
{
	vec4 sum = unpackHalf4x16(rp.d3_glow);
	sum.rgb = min(sum.rgb + max(shown, vec3(0)), vec3(64.0));
	rp.d3_glow = packHalf4x16(sum);
}

/* LIT SMOKE (pt_q3_smoke_light, offline; pt_logic_sprite, review_day/fixes/smoke2). A puff's
   light is not put into its colour: the cards are laid over one another in GL1's drawing order,
   the puffs of one shader all share one place in it, and cards of one place stack as the rays
   happen to meet them - the same in stock's one grey, but with a light of its own on each card
   the order flipped along the cards' triangle edges: straight 45 degree bands, far dark puffs
   over near bright ones. So the cards are laid flat, as stock's, and their light is gathered
   beside them as a weighted sum (.w the weights: each card's cover x its brightness x how much
   of it the eye sees through the smoke before it), whose mean q3_smoke_relit puts on the
   finished stack once. */
void update_payload_smoke_light(inout RayPayloadEffects rp, vec4 light)
{
	rp.smoke_light = packHalf4x16(min(unpackHalf4x16(rp.smoke_light) + light, vec4(60000.0)));
}

// the stack of effects t (premultiplied light) with its numbers x the smoke's mean light; its cover stays
vec4 q3_smoke_relit(in RayPayloadEffects rp, vec4 t)
{
	if ((rp.smoke_light.x | rp.smoke_light.y) == 0u || t.a <= 1.0 / 512.0 || global_ubo.pt_maxlight <= 0.0)
		return t;
	const vec4 sum = unpackHalf4x16(rp.smoke_light);
	if (sum.w <= 0.0)
		return t;
	const float white = global_ubo.pt_maxlight * t.a;
	const vec3 c = clamp(t.rgb / white, vec3(0.0), vec3(1.0));
	const vec3 over = max(t.rgb - c * white, vec3(0.0));    // (what is brighter than full light stays)
	return vec4(srgb_to_linear(min(linear_to_srgb(c) * (sum.rgb / sum.w), vec3(1.0))) * white + over, t.a);
}

/* (gl1_19) one more Enemy Territory soft add (pt_logic_sprite, etl_fx_soft_add): its
   -ln(1 - s) summed in the same place, .w 1 marking the sum as ET's (Doom 3's never
   share a map with it) */
/* (thin52) `plain`: an ET plain add (a tracer, GL_ONE GL_ONE; etl_fx_add_gl1). While the stack
   holds only plain adds its .w is negative (-1, or -(2 + the place)): compositing.comp adds it
   to the screen's numbers in full, as GL1 adds it; one soft add in it makes it a soft stack */
float et_soft_mark(float w_old, float w_new, bool plain)
{
	const bool all_plain = plain && (abs(w_old) < 0.5 || w_old < 0.0);
	return all_plain ? -w_new : w_new;
}

void update_payload_etsoft(inout RayPayloadEffects rp, vec3 v, bool plain)
{
	vec4 sum = unpackHalf4x16(rp.d3_glow);
	sum.rgb = min(sum.rgb + max(v, vec3(0)), vec3(64.0));
	sum.w = et_soft_mark(sum.w, 1.0, plain);
	rp.d3_glow = packHalf4x16(sum);
}

/* (fx21, etl_fx_soft_order) the same, the stack's place kept in .w as 2 + the place of its
   front card - sprite_order_t's: its place in GL1's drawing order, or its depth - for
   et_soft_compose */
void update_payload_etsoft_ordered(inout RayPayloadEffects rp, vec3 v, float place, bool plain)
{
	vec4 sum = unpackHalf4x16(rp.d3_glow);
	sum.rgb = min(sum.rgb + max(v, vec3(0)), vec3(64.0));
	place = clamp(place, 0.0, 60000.0);
	const float w = abs(sum.w);
	sum.w = et_soft_mark(sum.w, 2.0 + (w >= 1.5 ? min(w - 2.0, place) : place), plain);
	rp.d3_glow = packHalf4x16(sum);
}

// (thin52) the stack holds only plain adds (et_soft_mark)
bool et_soft_plain(in RayPayloadEffects rp)
{
	return unpackHalf4x16(rp.d3_glow).w < -0.5;
}

/* ... and the stack as the game's screen has it: S = 1 - (1 - s1)(1 - s2).. channel
   by channel, laid as S + (1 - S) x behind in the numbers of full light - here the
   colour S / a at the alpha a = S's brightest channel (one alpha a pixel): exact
   where the stack is white or one card is grey, the behind dimmed by the brightest
   channel at a coloured fringe. In front of the other effects (the fire is nearest
   the eye). */
vec4 et_soft_layer(in RayPayloadEffects rp)
{
	vec4 g = unpackHalf4x16(rp.d3_glow);
	if (abs(g.w) < 0.5 || global_ubo.pt_maxlight <= 0.0)
		return vec4(0);
	vec3 S = clamp(vec3(1.0) - exp(-max(g.rgb, vec3(0))), vec3(0), vec3(1));
	float a = max(S.r, max(S.g, S.b));
	if (a <= 1.0 / 512.0)
		return vec4(0);
	return vec4(srgb_to_linear(S / a) * global_ubo.pt_maxlight * a, a);
}

/* Doom 3's added particles as Doom 3's screen had them: their sum in the
   display's values, clipped at 1 (four dim orange fire puffs saturate red: a
   solid orange-yellow core, dim fringes), and then the light the exposure
   shows as that - tone_mapping_apply.comp's Reinhard (scaled = 2^(bias - 2)
   lum / adapted) solved for lum, on the luminance so the hue stays - times
   pt_d3_glow. Not fogged: they glow through it. */
vec3 d3_glow_radiance(in RayPayloadEffects rp)
{
	vec4 g4 = unpackHalf4x16(rp.d3_glow);
	vec3 g = g4.rgb;
	if (max(g.r, max(g.g, g.b)) <= 0.0 || global_ubo.pt_d3_glow <= 0.0 || abs(g4.w) > 0.5)
		return vec3(0);
	vec3 shown = pow(clamp(g, vec3(0), vec3(1)), vec3(2.2));
	float lum_shown = luminance(shown);
	if (lum_shown <= 0.0)
		return vec3(0);
	float m = min(lum_shown, 0.97);
	float lum = global_ubo.prev_adapted_luminance * exp2(2.0 - global_ubo.tm_exposure_bias) * m / (1.0 - m);
	return shown * (lum / lum_shown) * global_ubo.pt_d3_glow;
}

/* (fx21) the stack `et` laid with the other effects `t`. Without a place (.w 1):
   in front of them all, as before. With one (etl_fx_soft_order): in front of
   the effects behind its place and under those in front of it - the payload
   keeps only the nearest and the farthest place of the others (distances), so
   a stack between them is laid in proportion */
vec4 et_soft_compose(in RayPayloadEffects rp, vec4 et, vec4 t)
{
	// k: 0 the stack in front of the other effects, 1 under them
	float k = 0.0;
	float w = abs(unpackHalf4x16(rp.d3_glow).w);
	if (w >= 1.5 && t.a > 0.0)
	{
		float place = w - 2.0;
		vec2 d = unpackHalf2x16(rp.distances);
		if (d.x > 0.0 && place > d.x)
			k = (place >= d.y) ? 1.0 : clamp((place - d.x) / max(d.y - d.x, 1e-3), 0.0, 1.0);
	}
	/* (fx23, pt_q3_soft_through) put together in the numbers of full light, as GL1's
	   screen and compositing.comp's q3_layer_in_numbers have them: mixed as light and
	   made numbers at the sum's alpha, the stack's dim cards over the explosion's or
	   the fire's black smoke came out brighter than the game's (numbers bend: a red
	   fringe ring round the fire) */
	if (global_ubo.pt_q3_soft_through > 0.0 && global_ubo.pt_q3_effect_layer_in_numbers > 0.0
		&& global_ubo.pt_maxlight > 0.0 && t.a > 0.0)
	{
		const float white = global_ubo.pt_maxlight;
		const vec3 ce = clamp(et.rgb / (et.a * white), vec3(0.0), vec3(1.0));
		const vec3 ct = clamp(t.rgb / (t.a * white), vec3(0.0), vec3(1.0));
		const vec3 xe = max(et.rgb - ce * (et.a * white), vec3(0.0));
		const vec3 xt = max(t.rgb - ct * (t.a * white), vec3(0.0));
		const vec4 ne = vec4(linear_to_srgb(ce) * et.a, et.a);
		const vec4 nt = vec4(linear_to_srgb(ct) * t.a, t.a);
		// over the others: S + (1 - S) x theirs, channel by channel, as GL1 lays it
		// (thin52) a plain add's stack (a tracer): S + theirs, held at full scale
		const vec3 over = et_soft_plain(rp) ? min(ne.rgb + nt.rgb, vec3(1.0)) : ne.rgb + (vec3(1.0) - ne.rgb) * nt.rgb;
		const vec4 n = mix(vec4(over, ne.a + (1.0 - ne.a) * nt.a), nt + (1.0 - t.a) * ne, k);
		const vec3 extra = mix(xe + (1.0 - et.a) * xt, xt + (1.0 - t.a) * xe, k);
		if (n.a <= 1.0 / 512.0)
			return vec4(extra, n.a);
		return vec4(srgb_to_linear(clamp(n.rgb / n.a, vec3(0.0), vec3(1.0))) * (n.a * white) + extra, n.a);
	}
	vec4 front = alpha_blend_premultiplied(et, t);
	if (k <= 0.0)
		return front;
	vec4 back = alpha_blend_premultiplied(t, et);
	return (k >= 1.0) ? back : mix(front, back, k);
}

vec4 get_payload_transparency(in RayPayloadEffects rp)
{
	vec4 t = q3_smoke_relit(rp, unpackHalf4x16(rp.transparency));
	t.rgb += d3_glow_radiance(rp);
	vec4 et = et_soft_layer(rp);
	if (et.a > 0.0)
		t = et_soft_compose(rp, et, t);
	return t;
}

vec4 get_payload_transparency_with_fog(in RayPayloadEffects rp, float t_max)
{
	vec2 distances = unpackHalf2x16(rp.distances);

	vec4 accumulator = vec4(0);
	float current_dist = t_max;

	if (distances.y > 0)
	{
		blend_fogs(rp, distances.y, t_max, accumulator);

		vec4 ray_transparency = q3_smoke_relit(rp, unpackHalf4x16(rp.transparency));
		accumulator = alpha_blend_premultiplied(ray_transparency, accumulator);

		current_dist = distances.x;
	}

	blend_fogs(rp, 0, current_dist, accumulator);

	accumulator.rgb += d3_glow_radiance(rp);
	vec4 et = et_soft_layer(rp);
	if (et.a > 0.0)
		accumulator = et_soft_compose(rp, et, accumulator);
	return accumulator;
}

#endif // PATH_TRACER_TRANSPARENCY_GLSL_
