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

// Needs constants.h, global_ubo.h and global_textures.h first.

#ifndef Q3_SKY_GLSL_
#define Q3_SKY_GLSL_

#include "q3_blend.glsl"

/*
QUAKE III SKY CLOUDS (q3stages.c vkpt_q3_sky_upload).

A Quake III sky is a far box with cloud layers over it: scrolling images that
Quake III wrapped round a dome "cloud height" units above the eye. The far box
is the cube map (TEX_ENVMAP); the layers are drawn here, per ray, so they move -
the CPU turns the time into each layer's tcMod transform and colour every frame.

The dome is R_InitSkyTexCoords': a sphere of radius 4096 whose top is the cloud
height above the eye. Where the ray meets it, the angles of that point from the
sphere's centre are the layer's s and t, before its tcMods.

The layers blend as their blendFuncs say, in the cube map's own space: skybox
images are uploaded as plain UNORM and read as they are (the sky has always
been lit by its gamma-encoded values), and the cloud images are loaded the same
way, so the blend is the framebuffer blend Quake III did.

A QUAKE 1 SKY (q3stages.c vkpt_q1_sky_set) comes the same way, as two layers -
the back one solid, the front one see-through where its colour was 0 - with a
negative cloud height to say so. Its s and t are GLQuake's (gl_warp.c
EmitSkyPolys): the direction with its height tripled, scaled to 6*63 units,
over 128 - a sphere squashed flat, so the clouds stretch out to the horizon.

A Quake 1 sky's COLOURS are not used as they are, though. Its textures are far
darker than Quake II's or Quake III's (sky1's average is about 30/255), and
taken as linear light their darkest browns and olives - (7,7,0), (15,11,7),
next to black in Quake - come up nearly as bright as the clouds: the maroon
sky turned pink-white with olive blotches, and sky4's blue turned grey. So the
two layers are blended as GLQuake's framebuffer blended them, in their
gamma-encoded values, and the result is made linear (the sRGB curve) and
multiplied by the cloud height's size: the bake (main.c q1_sky_faces) picks
that so the sky's average brightness, and so the light it casts, is what it
was before.
*/

vec3 q1_sky_srgb_to_linear(vec3 c)
{
	return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), greaterThan(c, vec3(0.04045)));
}

/* The dome's s and t where the ray `d` (of length 1) meets it, before a
   layer's tcMods: Quake III's sphere, or with a negative cloud height Quake 1's
   squashed one (above). */
vec2 q3_sky_dome_st(vec3 d, float h)
{
	const float R = 4096.0;
	if (h < 0.0)
		return d.xy * (6.0 * 63.0 / 128.0) / length(vec3(d.xy, 3.0 * d.z));
	float p = -d.z * R + sqrt(d.z * d.z * R * R + 2.0 * R * h + h * h);
	vec3 v = normalize(d * p + vec3(0, 0, R));
	return vec2(acos(clamp(v.x, -1.0, 1.0)), acos(clamp(v.y, -1.0, 1.0)));
}

/*
THE LAYERS AT THE MIP A PIXEL CALLS FOR (2026-12-17, pt_q3_sky_lod).

The layers were read at full detail, whatever a pixel spans of them.
etl_beach's sky is one layer: its 2048 star picture (nightsky.tga) tiled 16
times over a dome only 200 units high (tcMod scale 16). At 1280 x 960 and the
game's field of view a pixel spans about 2 of its texels straight up, 3 to 5
at 45 degrees and 15 to 50 at the horizon - so a star, a texel or two, was
either hit, a full-bright pixel, or missed: a crisp point that twinkled as the
view turned. The game mipmaps the layer as it does any wall picture, and shows
a dim soft dot where the star is.

So the sky as SEEN - the eye's rays (primary_rays.rgen) and those through
glass or off water (reflect_refract.rgen, with the eye's pixel: a flat pane or
calm water hands the footprint on as it is) - is read with gradients: the
dome's s and t for the ray, and for two rays a pixel's angle away from it at
right angles, each through the layer's tcMods. That is the footprint a wall's
texture is read with, and the sampler's 16x anisotropic filter resolves it,
so near the horizon, where the dome is stretched one way, the picture is
averaged along the stretch and kept sharp across it. A mip is the average of
its picture, so the sky keeps its mean brightness; and its light is not
touched at all: every lighting lookup (env_map) passes a pixel angle of 0 and
reads full detail as before.

pt_q3_sky_lod scales the footprint: 1 = the pixel's, 0 = full detail always
(the old look). pt_texture_lod_bias moves it as it moves every surface's -
finer under DLSS's lower resolution, finer as photo mode adds up frames. And
no coarser than mip pt_q3_sky_lod_most: within about ten degrees of the
horizon etl_beach's stars would go to mip 4, an even grey; held at 3 they stay
faint dots there. Cloud layers never reach it - the ET maps' (scale 1 to 5,
pictures of 256 to 1024) are read at mip 0 to 1 all over the sky, as before
or nearly; the star layer etl_frostbite, etl_adlernest, goldrush and pirates
share (nightsky1, scale 10) at 1 overhead to 3 at the horizon. The game's
r_picmip 1, one mip coarser still, is a player's setting and is not copied.

READ AS THE GAME READS IT (pt_q3_sky_lod_iso, 2026-12-19). The game has no
anisotropic filter on the sky: the larger side of a pixel's footprint picks the
mip. Low over the horizon, where the dome is stretched one way, it reads
etl_beach's stars at a mip where they are gone, and its low sky is empty (view
2); the 16x anisotropic filter kept them sharp across the stretch, about 25
faint dots there. Above 0 a layer is read with one trilinear tap at the mip of
the footprint's larger side, no coarser than pt_q3_sky_lod_most (set that to 8
with it, or the low sky stops at mip 3). Overhead the footprint is round and
nothing changes. 0 = the anisotropic read, as before.

pixel_angle below 0 reads the layers at their last mip, their mean: the sky
without its stars, that primary_rays.rgen takes them off against
(pt_dlss_sky_layer).

NO FINER THAN pt_q3_sky_layer_mip (2026-12-19). A cloud layer read at its full
detail shows all of its picture, and the 2x pack's copy is twice the game's
own: battery's and etl_bergen's clouds (battery_clouds, 512 in the pack, 256 in
the game) showed the picture's fine cells as a web of thin white veins above
the horizon, where the game, at r_picmip 1 a quarter of the pack's size, shows
soft cloud. least_lod is the mip the sky as seen reads its layers at, or a
coarser one (env_map_sky passes pt_q3_sky_layer_mip there, 0 for the sky's
light); 0 = as before. A mip is its picture's mean, so the sky's brightness
stays.
*/

/* q1_fog: a Quake 1 sky's fog as its rerelease draws it (global_ubo.h
   q1_sky_fog) - the drawn colours go a = "_skyfog" of the way to the fog's
   colour, in the same gamma-encoded values the layers blend in, which is
   QuakeSpasm's r_skyfog overlay. e1m7: 0.85 of the way to its purple fog. Only
   the sky as SEEN passes it (env_map_seen); the light paths pass vec4(0).
   pixel_angle: the angle one pixel spans along this ray, in radians (above);
   0 = the layers at full detail, as the light paths read them; below 0 at
   their mean (above). least_lod: the finest mip read (above); 0 = mip 0. */
vec3 q3_sky_clouds_fogged(vec3 direction, vec3 farbox, vec4 q1_fog, float pixel_angle, float least_lod)
{
	if (!Q3_SHADERS)    // spec_q3 0 (global_ubo.h)
		return farbox;
	int num_layers = min(global_ubo.q3_sky_num_layers, Q3_SKY_MAX_LAYERS);
	if (num_layers <= 0)
		return farbox;

	float h = global_ubo.q3_sky_cloud_height;
	vec3 d = normalize(direction);
	vec2 st = q3_sky_dome_st(d, h);

	// THE FOOTPRINT (pt_q3_sky_lod, above): how far s and t move over one
	// pixel, along two ways across the ray at right angles - taken a whole
	// pixel apart and scaled after, so a tiny scale (photo mode's) loses no
	// precision in the difference
	float scale = pixel_angle > 0.0 ? global_ubo.pt_q3_sky_lod : 0.0;
	if (scale > 0.0 && global_ubo.pt_texture_lod_bias != 0.0)
		scale *= exp2(global_ubo.pt_texture_lod_bias);
	const bool footprint = scale > 0.0;
	vec2 st_x = vec2(0.0), st_y = vec2(0.0);
	if (footprint)
	{
		vec3 across = normalize(cross(d, abs(d.z) < 0.999 ? vec3(0, 0, 1) : vec3(1, 0, 0)));
		vec3 up = cross(across, d);
		st_x = (q3_sky_dome_st(normalize(d + pixel_angle * across), h) - st) * scale;
		st_y = (q3_sky_dome_st(normalize(d + pixel_angle * up), h) - st) * scale;
	}
	const float most_lod = max(global_ubo.pt_q3_sky_lod_most, 0.0);

	vec4 dst = vec4(farbox, 1.0);
	for (int l = 0; l < num_layers; l++)
	{
		vec4 m = global_ubo.q3_sky_layers[l * Q3_SKY_LAYER_VEC4S + 0];
		vec4 k = global_ubo.q3_sky_layers[l * Q3_SKY_LAYER_VEC4S + 1];
		vec4 colour = global_ubo.q3_sky_layers[l * Q3_SKY_LAYER_VEC4S + 2];
		uint image = floatBitsToUint(k.z);
		uint blend = floatBitsToUint(k.w);

		vec2 uv = vec2(m.x * st.x + m.y * st.y + k.x,
		               m.z * st.x + m.w * st.y + k.y);
		vec4 src;
		if (footprint)
		{
			// the footprint through the layer's tcMods (their linear part: a
			// scroll moves it and does not stretch it)
			vec2 uv_x = vec2(m.x * st_x.x + m.y * st_x.y, m.z * st_x.x + m.w * st_x.y);
			vec2 uv_y = vec2(m.x * st_y.x + m.y * st_y.y, m.z * st_y.x + m.w * st_y.y);
			// no coarser than pt_q3_sky_lod_most: the mip the 16x anisotropic
			// filter takes from these (as global_textureGrad reckons it on
			// D3D12), and over it the whole footprint shrunk to that mip, its
			// shape kept
			vec2 size = vec2(global_textureSize(image, 0));
			float texels_x = length(uv_x * size), texels_y = length(uv_y * size);
			// (pt_q3_sky_lod_iso: the larger side's mip, one tap, as the game reads it)
			if (global_ubo.pt_q3_sky_lod_iso > 0.0)
			{
				float lod = min(log2(max(max(texels_x, texels_y), 1e-8)), most_lod);
				if (least_lod > 0.0)
					lod = max(lod, least_lod);
				src = global_textureLod(image, uv, lod);
			}
			else
			{
				float lod = log2(max(max(min(texels_x, texels_y), max(texels_x, texels_y) * (1.0 / 16.0)), 1e-8));
				if (lod > most_lod)
				{
					float shrink = exp2(most_lod - lod);
					uv_x *= shrink;
					uv_y *= shrink;
					lod = most_lod;
				}
				// (no finer than least_lod: the footprint grown to it, its shape kept)
				if (least_lod > 0.0 && lod < least_lod)
				{
					float grow = exp2(least_lod - lod);
					uv_x *= grow;
					uv_y *= grow;
				}
				src = global_textureGrad(image, uv, uv_x, uv_y);
			}
		}
		else if (pixel_angle < 0.0)
			src = global_textureLod(image, uv, 20.0);    // the layer's mean: its last mip (pt_dlss_sky_layer)
		else
			src = global_textureLod(image, uv, least_lod);
		/* A CLOUD IMAGE THAT COMES DECODED (2026-12-09, Q3_SKY_LAYER_SRGB). The
		   layers blend in the picture's own numbers (above), but an image the
		   cache already holds as sRGB - a map surface loaded it first, or a
		   texture pack's copy - is read here as light. oasis's only layer is
		   one: its sky came out as light, was then decoded again with the cube
		   (pt_env_srgb), and showed 12 times too dark and gave a twelfth of
		   its light, while its brightness was reckoned from the picture
		   (main.c R_SetSky_RTX). Put back into the picture's numbers first.
		   Only where the sky is decoded (pt_env_srgb, Enemy Territory): a
		   Quake III sky stays as it has been. */
		/* (By the sRGB curve itself, which is what decoded it - not a 2.2 power:
		   the two part company in the dark, where sRGB is a straight line.
		   etl_beach's night sky is 3 2 8 of 255; read back with the power it
		   came out 16, 26 and 5 times its light, lit the sand four times too
		   much and too red, and showed three times too bright.) */
		if ((blend & Q3_SKY_LAYER_SRGB) != 0u && global_ubo.pt_env_srgb > 0)
		{
			vec3 lin = max(src.rgb, vec3(0.0));
			src.rgb = mix(lin * 12.92, 1.055 * pow(lin, vec3(1.0 / 2.4)) - 0.055, greaterThan(lin, vec3(0.0031308)));
		}
		src *= colour;

		vec4 sf = q3_blend_factor(blend & 0xfu, src, dst);
		vec4 df = q3_blend_factor((blend >> 4) & 0xfu, src, dst);
		dst = clamp(src * sf + dst * df, vec4(0), vec4(1));
	}
	if (h < 0.0)    // Quake 1: its blend, fogged, made linear, at the bake's scale
	{
		dst.rgb = mix(dst.rgb, clamp(q1_fog.rgb, vec3(0.0), vec3(1.0)), clamp(q1_fog.a, 0.0, 1.0));
		return q1_sky_srgb_to_linear(dst.rgb) * -h;
	}
	return dst.rgb;
}

/* AN ENEMY TERRITORY SUN PICTURE (sunshader, global_ubo.q3_sky_sun). The game
   draws its sky shader's "sunshader" as a square far out along the q3map_sun,
   after the clouds (tr_sky.c RB_DrawSun): half its side is 0.2 of its distance,
   so it covers 0.2 either way of the sun in the plane facing it. Corners as
   RB_AddQuadStamp lays them: s runs against the first side, t against the
   second. Blended over the clouds as its stage says, in the same picture
   numbers - etl_frostbite's moon is added on (GL_SRC_ALPHA GL_ONE). Only the
   sky as SEEN takes it (env_map_sky's seen): the game's picture lights nothing. */
vec3 q3_sky_sun_picture(vec3 direction, vec3 sky)
{
	if (!Q3_SHADERS)
		return sky;
	vec4 sd = global_ubo.q3_sky_sun[0];
	if (sd.w <= 0.0)
		return sky;
	vec3 d = normalize(direction);
	float c = dot(d, sd.xyz);
	if (c <= 0.0)
		return sky;
	vec3 p = d / c - sd.xyz;
	vec3 e1 = global_ubo.q3_sky_sun[1].xyz;
	vec3 e2 = cross(sd.xyz, e1);
	vec2 q = vec2(dot(p, e1), dot(p, e2)) / sd.w;
	if (any(greaterThan(abs(q), vec2(1.0))))
		return sky;
	vec2 st = 0.5 - 0.5 * q;

	vec4 m = global_ubo.q3_sky_sun[2];
	vec4 k = global_ubo.q3_sky_sun[3];
	vec4 colour = global_ubo.q3_sky_sun[4];
	uint blend = floatBitsToUint(k.w);
	vec2 uv = vec2(m.x * st.x + m.y * st.y + k.x,
	               m.z * st.x + m.w * st.y + k.y);
	vec4 src = global_textureLod(floatBitsToUint(k.z), uv, 0.0);
	if ((blend & Q3_SKY_LAYER_SRGB) != 0u && global_ubo.pt_env_srgb > 0)
	{
		vec3 lin = max(src.rgb, vec3(0.0));
		src.rgb = mix(lin * 12.92, 1.055 * pow(lin, vec3(1.0 / 2.4)) - 0.055, greaterThan(lin, vec3(0.0031308)));
	}
	src *= colour;
	vec4 dst = vec4(sky, 1.0);
	vec4 sf = q3_blend_factor(blend & 0xfu, src, dst);
	vec4 df = q3_blend_factor((blend >> 4) & 0xfu, src, dst);
	return clamp(src * sf + dst * df, vec4(0), vec4(1)).rgb;
}

// the sky with no fog: its light (flow_ambient), and every non-Quake 1 sky -
// at full detail, as light is read
vec3 q3_sky_clouds(vec3 direction, vec3 farbox)
{
	return q3_sky_clouds_fogged(direction, farbox, vec4(0.0), 0.0, 0.0);
}

/*
QUAKE III CLOUD SHADOWS (pt_q3_cloud_shadow; q3stages.c q3_cloud_shadow_upload).

The sky's clouds laid flat over the world, so the map's own sun (q3map_sun)
comes through them: where the clouds between a point and the sun are thick,
less light. Matt, 2026-11-26: "when the red clouds pass over the sun we can
attenuate the light based on the thickness of the red clouds", for everything
outside, and "it should be the clouds from the skybox when they cover the sun".

A point looks up along the sun to the clouds. Flat, their height only moves
the whole pattern, so the CPU folds it into one scale: p.x turns world units
into the dome's s and t - near its top, 1 / (R + cloud height) per sky unit,
as q3_sky_clouds' acos does, times the sky units per world unit that
pt_q3_cloud_shadow_height picks. There ALL the sky's layers are read, with
this frame's tcMods, and blended as q3_sky_clouds blends them - the clouds
the sky shows, moving as they do - at a coarser mip (k.y,
pt_q3_cloud_shadow_soft) for soft edges.

How thick: Matt, "The blue is the sky. The rest is clouds and the orange
parts are the thickest parts". So the blend's warmth, (r + g) / 2 - b, in the
gamma-encoded values Quake III blended (an image read decoded is encoded
again, Q3_SKY_LAYER_SRGB), from its 10th percentile (p.y, none) to its 95th
(p.z, the thickest) - q3stages.c sky_cloud_warmth. A first try took one
layer's brightness: terrain1's blue is its second layer, and only the red
one's brightest specks counted - small shadows that went from nothing to
pitch black, and got smaller rather than lighter with less strength.

THE SKY'S LIGHT TOO. Taking only the sun could not be seen: Matt, on the first
run, "I set the strength to 1,000 and could not see it" - on Team Arena's
terrain most of the light outside is the sky's (q3map_surfacelight, its sky
light polygons), and the sun is the smaller part (pt_q3_sun_scale). The
terrain's own fake multiplied its clouds over all the light on it, and Matt
wanted it "at least as strong as it was with the fake effect", on "all
geometry in the sun". So the sky's light that reaches a point - its sky light
polygons (sample_lights, process_selected_light_restir) and a bounce ray that
finds the sky (indirect_lighting.rgen) - goes through the same clouds, looked
up the same way, along the sun: one pattern, moving with the sun's shadows.

The thickest cloud takes k.x of the sun and p.w of the sky's light
(pt_q3_cloud_shadow_strength, times pt_q3_cloud_shadow_sky for the sky), never
more than 0.9: "we need visible dimming without pitch black shadows". p.x is 0
when they are off.
*/

vec3 q3_cloud_srgb_encode(vec3 c)
{
	return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, greaterThan(c, vec3(0.0031308)));
}

// how thick the clouds are over this point, along the sun: 0 open sky, 1 the
// thickest; -1 when there are none (pt_q3_cloud_shadow 0)
float q3_cloud_thickness(vec3 position)
{
	if (!Q3_SHADERS)
		return -1.0;
	vec4 p = global_ubo.q3_cloud_shadow_p;
	if (p.x == 0.0)
		return -1.0;
	int num_layers = min(global_ubo.q3_sky_num_layers, Q3_SKY_MAX_LAYERS);
	float lod = global_ubo.q3_cloud_shadow_k.y;

	vec3 to_sun = global_ubo.sun_direction;
	vec2 at = position.xy - to_sun.xy * (position.z / max(to_sun.z, 0.05));
	vec2 st = vec2(0.5 * M_PI) - at * p.x;

	vec4 dst = vec4(0, 0, 0, 1);
	for (int l = 0; l < num_layers; l++)
	{
		vec4 m = global_ubo.q3_sky_layers[l * Q3_SKY_LAYER_VEC4S + 0];
		vec4 k = global_ubo.q3_sky_layers[l * Q3_SKY_LAYER_VEC4S + 1];
		vec4 colour = global_ubo.q3_sky_layers[l * Q3_SKY_LAYER_VEC4S + 2];
		uint blend = floatBitsToUint(k.w);

		vec2 uv = vec2(m.x * st.x + m.y * st.y + k.x,
		               m.z * st.x + m.w * st.y + k.y);
		vec4 tex = global_textureLod(floatBitsToUint(k.z), uv, lod);
		if ((blend & Q3_SKY_LAYER_SRGB) != 0u)
			tex.rgb = q3_cloud_srgb_encode(max(tex.rgb, vec3(0)));
		vec4 src = tex * colour;

		vec4 sf = q3_blend_factor(blend & 0xfu, src, dst);
		vec4 df = q3_blend_factor((blend >> 4) & 0xfu, src, dst);
		dst = clamp(src * sf + dst * df, vec4(0), vec4(1));
	}

	float warmth = 0.5 * (dst.r + dst.g) - dst.b;
	return clamp((warmth - p.y) / max(p.z - p.y, 1e-4), 0.0, 1.0);
}

// what the clouds leave of the sun's light here
float q3_cloud_shadow(vec3 position)
{
	float thickness = q3_cloud_thickness(position);
	return thickness <= 0.0 ? 1.0 : max(1.0 - global_ubo.q3_cloud_shadow_k.x * thickness, 0.0);
}

// and of the sky's (pt_q3_cloud_shadow_sky)
float q3_cloud_sky_shadow(vec3 position)
{
	float thickness = q3_cloud_thickness(position);
	return thickness <= 0.0 ? 1.0 : max(1.0 - global_ubo.q3_cloud_shadow_p.w * thickness, 0.0);
}

#endif // Q3_SKY_GLSL_
