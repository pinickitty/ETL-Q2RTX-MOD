/*
Copyright (C) 2018 Christoph Schied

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
// Pixel shader for UI rendering.
// ========================================================================== //

#version 450
#extension GL_GOOGLE_include_directive    : enable
#extension GL_ARB_separate_shader_objects : enable
#extension GL_EXT_nonuniform_qualifier    : enable

layout(constant_id = 0) const uint spec_tone_mapping_hdr = 0;
// 0: the 2D over the picture in light; 1: into UI_NUMBERS in the screen's numbers;
// 2: UI_NUMBERS laid over the picture (etl_2d_gamma_order, draw.c; stretch_pic.vert)
layout(constant_id = 1) const uint spec_ui_mode = 0;
// 1: drawn with GL_DST_COLOR GL_ONE (R_2D_DST_COLOR, draw.c pipeline_dst_color):
// the colour itself, not premultiplied; into UI_NUMBERS its grey as the alpha
layout(constant_id = 2) const uint spec_dst_color = 0;

#define GLOBAL_TEXTURES_DESC_SET_IDX 1
#include "global_textures.h"

#include "utils.glsl"

layout(set = 2, binding = 2, std140) uniform UBO {
	float ui_hdr_nits;
	float tm_hdr_saturation_scale;
	float ui_hdr_video_gamma;
	float ui_hdr_gamma;     // tm_hdr_sdr_gamma: the whole UI as an SDR monitor shows it; 0 = off
#ifndef VKPT_D3D12
	// bits 8 and 9 both (R_2D_ADD_NUMBERS): the 3D view the final blit copied
	// (0 TAA_OUTPUT, 1 DLSS_OUTPUT; -1 none), the part it covered and the
	// screen it covered (draw.c StretchPic_UBO_t)
	int numbers_source;
	int numbers_src_width, numbers_src_height;
	int numbers_out_width, numbers_out_height;
	// ... and the screen's gamma they go under (etl_coronas_gamma): + on the numbers,
	// - on the light, 0 none
	float numbers_gamma;
	// the screen's gamma the 2D layer goes under (etl_2d_gamma_order, spec_ui_mode 2):
	// + on the numbers, - on the light, 0 none
	float layer_gamma;
	// HDR (spec_tone_mapping_hdr, spec_ui_mode 2): the world's paper white in scRGB
	// (tm_hdr_paper_white / 80, hdr_display.c vkpt_hdr_paper_white)
	float layer_hdr_white;
#endif
};

layout(location = 0) in vec4 color;
layout(location = 1) in flat uint tex_id;
layout(location = 2) in vec2 tex_coord;
layout(location = 3) in flat vec4 tex_rect;
layout(location = 4) in flat uint pic_flags;  // bit 0: video frame (a triangle: alpha test GE128); bit 1: ignore alpha; bit 2: nearest (a triangle: GL1's mip); bit 3: red as grey; bit 4: layer over base_id; bits 5-6: its glow view; bit 7: a triangle; bit 8: additive; bit 9: multiply; 8 and 9: added in display numbers
layout(location = 5) in flat uint base_id;    // bit 4's base texture

layout(location = 0) out vec4 outColor;

#ifndef VKPT_D3D12
// the 3D view at this pixel, as the final blit put it on the swapchain (its
// texel: the plain blit's nearest; Lanczos' resampling is not redone)
vec3
numbers_view()
{
	const ivec2 size = ivec2(numbers_src_width, numbers_src_height);
	const vec2 scale = vec2(size) / vec2(max(ivec2(numbers_out_width, numbers_out_height), ivec2(1)));
	const ivec2 p = clamp(ivec2(gl_FragCoord.xy * scale), ivec2(0), max(size - 1, ivec2(0)));
	return numbers_source == 1 ? texelFetch(TEX_DLSS_OUTPUT, p, 0).rgb : texelFetch(TEX_TAA_OUTPUT, p, 0).rgb;
}
#endif

#ifndef VKPT_D3D12
/* THE 2D LAYER LAID OVER THE PICTURE AS GL1 LAYS IT (spec_ui_mode 2,
   etl_2d_gamma_order). GL1 draws its 2D into the framebuffer's numbers - the
   picture's numbers BEFORE the screen's gamma - and only then raises the whole
   frame to 1 / r_gamma (tr_gamma.c R_ScreenGamma). Every 2D blend there is
   n -> n x k + add, so the frame's whole 2D is one such step per pixel:
   UI_NUMBERS holds it (alpha k, rgb add). The picture under it is taken back to
   its numbers before the gamma, the 2D applied, the gamma put on again. Where
   no 2D touched the pixel it is left as it is. */
/* ON AN HDR SCREEN (vid_hdr; 2026-12-28, plan 11.5) the picture under the 2D is
   scRGB: the SDR picture at paper white (layer_hdr_white) as an SDR monitor shows
   it (tm_hdr_sdr_gamma, here ui_hdr_gamma: tone_mapping_hdr.glsl), with highlights
   above. It is taken back to the SDR picture's light, the 2D laid over it exactly
   as on an SDR screen, and put back at paper white; what a highlight has above
   SDR white is kept, times the share of the picture the 2D leaves (alpha). So the
   game's 2D - HUD, menus, coronas, the binoculars' mask - is at the world's white
   in HDR as in SDR, under the same gamma. */
vec3
hdr_sdr_light(vec3 s)   // scRGB / paper white, 0..1 -> the SDR picture's light
{
	return ui_hdr_gamma > 0.0 ? srgb_to_linear(pow(s, vec3(1.0 / ui_hdr_gamma))) : s;
}

vec3
hdr_sdr_shown(vec3 c)   // the SDR picture's light, 0..1 -> scRGB / paper white
{
	return ui_hdr_gamma > 0.0 ? pow(linear_to_srgb(c), vec3(ui_hdr_gamma)) : c;
}

// R_2D_ADD_NUMBERS: the light that takes `under` to `shown` (the SDR picture's
// light), for the additive blend - at paper white on an HDR screen
vec3
numbers_added(vec3 shown, vec3 under)
{
	if (spec_tone_mapping_hdr != 0)
		return max(hdr_sdr_shown(clamp(shown, vec3(0), vec3(1))) - hdr_sdr_shown(under), vec3(0)) * layer_hdr_white;
	return max(shown - under, vec3(0));
}

void
ui_composite()
{
	const vec4 l = texelFetch(TEX_UI_NUMBERS, ivec2(gl_FragCoord.xy), 0);
	if (l.a >= 0.99999 && max(l.r, max(l.g, l.b)) <= 1e-6)
		discard;
	const float g = abs(layer_gamma) > 0.0 ? abs(layer_gamma) : 1.0;
	vec3 n = vec3(0);
	vec3 above = vec3(0);   // HDR: the picture above SDR white
	if (numbers_source >= 0 && l.a > 0.0) {
		vec3 under = numbers_view();
		if (spec_tone_mapping_hdr != 0) {
			const vec3 s = max(under, vec3(0)) / max(layer_hdr_white, 1e-6);
			above = max(s - 1.0, vec3(0));
			under = hdr_sdr_light(min(s, vec3(1)));
		}
		under = clamp(under, vec3(0), vec3(1));
		n = layer_gamma < 0.0 ? linear_to_srgb(pow(under, vec3(g))) : pow(linear_to_srgb(under), vec3(g));
	}
	n = clamp(n * l.a + l.rgb, vec3(0), vec3(1));
	vec3 shown = layer_gamma < 0.0 ? pow(srgb_to_linear(n), vec3(1.0 / g)) : srgb_to_linear(pow(n, vec3(1.0 / g)));
	if (spec_tone_mapping_hdr != 0)
		shown = (hdr_sdr_shown(clamp(shown, vec3(0), vec3(1))) + above * l.a) * layer_hdr_white;
	outColor = vec4(shown, 1.0);
}
#endif

void
main()
{
#ifndef VKPT_D3D12
	if (spec_ui_mode == 2u) {
		ui_composite();
		return;
	}
#endif
	vec4 c = color;
	/* A TRIANGLE (bit 7, R_DrawModel2D's) never carries a video frame, the map
	   view's nearest texel: those bits mean for it (draw.c STRETCH_PIC_FLAG_TRI_*;
	   review_day/fixes/rank14) bit 0 an alpha test, bit 2 GL1's mip choice */
	const bool tri = (pic_flags & 128u) != 0u;
	const uint quad_flags = tri ? (pic_flags & ~5u) : pic_flags;
	// a triangle's own mip level (bit 7, R_DrawModel2D's skins shrunk to an icon);
	// taken here, where every pixel of the quad still runs
	const vec2 tc_dx = dFdx(tex_coord), tc_dy = dFdy(tex_coord);
	if(tex_id != ~0u) {
		/* Keep the bilinear footprint inside the quad's own rectangle.

		   The character atlas packs the whole font into one texture as a 16x16
		   grid of cells, and a glyph quad maps to exactly one of those cells.
		   Nothing separates a cell from its neighbours, so as soon as the glyph
		   is magnified the outermost row of screen pixels sits less than half a
		   texel from the cell border and the bilinear tap reaches across it,
		   printing an edge row of whatever letter happens to be stored above,
		   below or beside this one. That is the stray bar over a character that
		   the artifact reports show.

		   How much leaks is set purely by the magnification: the weight on the
		   neighbour is 0.5 - 0.5/M for a glyph blown up M times, so it is zero
		   at 1:1 and reaches 26% at the ~2x a menu runs at on a 1080p window.
		   A quarter of a neighbouring glyph sounds faint, but the UI is written
		   in linear light and displayed through a gamma, which lifts that 26%
		   to roughly 55% of full brightness on screen - hence a bar that reads
		   as solid rather than as a hint. It stays invisible for anyone whose
		   font texture is large enough to land at or below 1:1, which is why
		   the same build looks clean on one machine and streaked on another.

		   Clamping half a texel inside the rectangle pins those edge samples to
		   the centres of the border texels. The mapping is untouched everywhere
		   else, so this costs no sharpness at 1:1 - unlike insetting the quad's
		   texture coordinates, which would shrink the glyph across 7 texels
		   instead of 8 and soften it at every scale.

		   Every other UI quad passes its full image rectangle, so for those this
		   is just clamp-to-edge and stops the opposite edge wrapping in. Tiled
		   backgrounds span many repeats and only ever clamp the outermost half
		   texel of the whole tiled area, leaving the repeats within it intact. */
		/* max() because an out-of-range handle reports a zero size. */
		vec2 tex_size = vec2(max(global_textureSize(tex_id, 0), ivec2(1)));
		vec2 half_texel = 0.5 / tex_size;
		vec2 tc = clamp(tex_coord, tex_rect.xy + half_texel, tex_rect.zw - half_texel);
		// 'mat author's map view: each texel a sharp square (sampled at its centre)
		if ((quad_flags & 4u) != 0u)
			tc = (min(floor(clamp(tex_coord, vec2(0), vec2(1)) * tex_size), tex_size - 1) + 0.5) / tex_size;
		// a triangle: the skin as the model wraps it - no rectangle to keep to
		vec4 t;
		if (tri && (pic_flags & 4u) != 0u) {
			/* GL1'S MIP (STRETCH_PIC_FLAG_TRI_GL1_MIP; review_day/fixes/rank14): ET's
			   defaults, r_textureMode GL_LINEAR_MIPMAP_NEAREST without anisotropy -
			   the level from the footprint's LONGER side (GL's rho), the nearest
			   level, bilinear in it. The anisotropic sampler takes the level from
			   the shorter side: a strip seen edge-on (the Allied chin strap) kept
			   its brown middle where GL1 reads a small mip, mostly the black
			   around it. No anisotropy on an explicit level (global_textureLod). A
			   2x picture (q2rtx_et_2x.pkz) has one level more: chosen by the
			   footprint, the same texel size is read as GL1 reads from the
			   original, and its own level 0 where GL1 magnifies. */
			const float rho = max(length(tc_dx * tex_size), length(tc_dy * tex_size));
			t = global_textureLod(tex_id, tex_coord, max(floor(log2(max(rho, 1e-8)) + 0.5), 0.0));
		} else if (tri)
			t = global_textureGrad(tex_id, tex_coord, tc_dx, tc_dy);
		else
			t = global_textureLod(tex_id, tc, 0);
		/* ALPHA TEST (STRETCH_PIC_FLAG_TRI_ALPHA_TEST; review_day/fixes/rank14): a
		   Quake III stage's alphaFunc GE128 - the rank on the HUD head's helmet
		   (models/players/temperate/common/arank<n> / xrank<n>): kept whole where
		   the picture's alpha is at least 128 / 255, nothing elsewhere */
		if (tri && (pic_flags & 1u) != 0u) {
			if (t.a < 128.0 / 255.0)
				discard;
			t.a = 1.0;
		}
		const float stored_alpha = t.a;     // a painted emissive map's brightness (the glow view)

		// 'mat print' showing a map as stored, whatever its alpha holds
		if ((pic_flags & 2u) != 0u)
			t.a = 1.0;
		// a roughness or metallic map as the path tracer reads it: red only
		if ((quad_flags & 8u) != 0u)
			t.rgb = t.rrr;

		/* 'mat author's map view: the map as a layer over the base texture, at
		   color.a. Mixed here, in sRGB-encoded values as an image editor's layer
		   opacity is, not blended as light - in light a dark base under a bright
		   map is lost, and more so with vid_hdr (vkpt_draw_stretch_subpic_layer).
		   Same coordinates as the map, at the base's own size; opaque. */
		if ((pic_flags & 16u) != 0u) {
			vec2 base_size = vec2(max(global_textureSize(base_id, 0), ivec2(1)));
			vec2 base_tc = clamp(tex_coord, tex_rect.xy + 0.5 / base_size, tex_rect.zw - 0.5 / base_size);
			if ((quad_flags & 4u) != 0u)
				base_tc = (min(floor(clamp(tex_coord, vec2(0), vec2(1)) * base_size), base_size - 1) + 0.5) / base_size;
			vec3 b = global_textureLod(base_id, base_tc, 0).rgb;
			const uint glow = (pic_flags >> 5) & 3u;
			if (glow != 0u) {
				/* The emissive map's GLOW VIEW (DRAW_GLOW_*): the base texture as
				   bright as it glows, what glows less under a purple veil - color.a
				   of it at 0%, none at 100% and up (Matt, 11-21: "I can't see what
				   has been marked as emissive"). The brightness, 1 = 100%: a painted
				   map's alpha, stored at half; any other glow's luminance over the
				   texture's, as the first stroke converts it (create_emit_map). */
				const vec3 rec709 = vec3(0.2126, 0.7152, 0.0722);
				const float lb = dot(b, rec709);
				float k = glow == 1u ? stored_alpha * 2.0
				        : glow == 2u ? (lb > 1e-4 ? dot(t.rgb, rec709) / lb : 0.0)
				        : 0.0;
				k = clamp(k, 0.0, 2.0);
				// over 100% the texture brighter; under it, veiled
				vec3 lit = min(linear_to_srgb(clamp(b, vec3(0), vec3(1))) * max(k, 1.0), vec3(1));
				t.rgb = srgb_to_linear(mix(lit, vec3(0.32, 0.02, 0.42), color.a * (1.0 - min(k, 1.0))));
			}
			else
				t.rgb = srgb_to_linear(mix(linear_to_srgb(clamp(b, vec3(0), vec3(1))),
				                           linear_to_srgb(clamp(t.rgb, vec3(0), vec3(1))), color.a));
			t.a = 1.0;
			c = vec4(1.0);
		}

		/* In the screen's numbers (spec_ui_mode 1): the texture's own numbers, as
		   GL1 reads them (2D pictures are sRGB textures, decoded by the sampler);
		   added in numbers, R_2D_ADD_NUMBERS is a plain add there. */
		if (spec_ui_mode == 1u) {
			t.rgb = linear_to_srgb(clamp(t.rgb, vec3(0), vec3(1)));
			if ((pic_flags & 768u) == 768u) {
				outColor = vec4(clamp(c.rgb * t.rgb * (c.a * t.a), vec3(0), vec3(1)), 0.0);
				return;
			}
		}

		/* A video frame on an HDR screen: undo the piecewise sRGB decode the
		   sampler did and apply the power curve an SDR monitor shows instead.
		   The piecewise toe lifts near black 10-60x and with it the 8x8 block
		   grid of every dark Theora frame - see ui_hdr_video_gamma in draw.c. */
		if (spec_tone_mapping_hdr != 0 && (quad_flags & 1u) != 0u && ui_hdr_video_gamma > 0)
			t.rgb = pow(linear_to_srgb(clamp(t.rgb, vec3(0), vec3(1))), vec3(ui_hdr_video_gamma));

		/* Added in the display numbers (bits 8 and 9 both, R_2D_ADD_NUMBERS):
		   Enemy Territory's coronas, which GL1 adds to the finished picture as
		   numbers (GL_SRC_ALPHA GL_ONE: picture x colour x alpha). The colour
		   came as numbers (stretch_pic.vert); the picture's are its sampled light
		   encoded again. Written: the light that takes what is under it to its
		   numbers plus these, through the additive blend - over a lit wall far
		   more than the same numbers added as light. Two that overlap each add
		   to the view as it was, a little less than the game's sum. With no
		   view to read (the CRT, frame generation, D3D12) added in light; on an HDR screen as on SDR (plan 11.5). */
		if (spec_ui_mode == 0u && (pic_flags & 768u) == 768u) {
			const vec3 add = clamp(c.rgb * linear_to_srgb(clamp(t.rgb, vec3(0), vec3(1))) * (c.a * t.a), vec3(0), vec3(1));
#ifndef VKPT_D3D12
			if (numbers_source >= 0) {
				/* on an HDR screen (plan 11.5) the picture under it is taken back to
				   the SDR picture's light, and what is added put back at paper white;
				   above SDR white the picture stays as it is (the blend adds) */
				const vec3 view = numbers_view();
				const vec3 under = spec_tone_mapping_hdr != 0
					? hdr_sdr_light(clamp(max(view, vec3(0)) / max(layer_hdr_white, 1e-6), vec3(0), vec3(1)))
					: clamp(view, vec3(0), vec3(1));
				/* etl_coronas_gamma (draw.c): GL1 adds them before the screen's gamma
				   (tr_flares.c, then tr_gamma.c over the whole frame): the numbers
				   taken back to before it, the halo added, the gamma put on again */
				if (numbers_gamma != 0.0) {
					const float g = abs(numbers_gamma);
					vec3 shown;
					if (numbers_gamma > 0.0) {
						const vec3 before = pow(linear_to_srgb(under), vec3(g));
						shown = srgb_to_linear(pow(min(before + add, vec3(1)), vec3(1.0 / g)));
					} else {
						const vec3 before = linear_to_srgb(pow(under, vec3(g)));
						shown = pow(srgb_to_linear(min(before + add, vec3(1))), vec3(1.0 / g));
					}
					outColor = vec4(numbers_added(shown, under), 0.0);
					return;
				}
				outColor = vec4(numbers_added(srgb_to_linear(min(linear_to_srgb(under) + add, vec3(1))), under), 0.0);
				return;
			}
#endif
			c = vec4(1.0);
			t = vec4(srgb_to_linear(add), 1.0);
		}

		c *= t;
		/* GL_DST_COLOR GL_ONE (etl_2d_stages): the blend makes it behind x (1 + this);
		   in UI_NUMBERS the alpha - the share of the picture left - is scaled with
		   it, by its grey (draw.c pipeline_dst_color) */
		if (spec_dst_color != 0u) {
			const vec3 k = max(c.rgb, vec3(0));
			outColor = vec4(k, spec_ui_mode == 1u ? dot(k, vec3(0.2126, 0.7152, 0.0722)) : 0.0);
			return;
		}
		// multiply (bit 9 alone): what is behind times this grey - black at alpha
		// 1 - grey through the premultiplied blend (linear, as the blend is)
		if ((pic_flags & 768u) == 512u) {
			outColor = vec4(0.0, 0.0, 0.0, clamp(1.0 - dot(c.rgb, vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0));
			return;
		}
	}
	if(spec_tone_mapping_hdr != 0) {
		/* The UI as an SDR monitor shows it - the sRGB encode an SDR swapchain does,
		   decoded with a plain power - the same match tone_mapping_hdr.glsl gives the
		   world (tm_hdr_sdr_gamma). Without it dark panels, the console and shadowed
		   HUD art come out lifted. A video frame already had its own curve above. */
		bool video_curve = (quad_flags & 1u) != 0u && ui_hdr_video_gamma > 0;
		if (ui_hdr_gamma > 0 && !video_curve)
			c.rgb = pow(linear_to_srgb(clamp(c.rgb, vec3(0), vec3(1))), vec3(ui_hdr_gamma));
		c.rgb *= ui_hdr_nits / 80;
		c.rgb = apply_saturation_scale(c.rgb, tm_hdr_saturation_scale * 0.01);
	}
	// premultiplied (draw.c's blend: ONE, ONE_MINUS_SRC_ALPHA); an additive pic
	// leaves what is behind it, its light added
	outColor = vec4(c.rgb * c.a, ((pic_flags & 256u) != 0u) ? 0.0 : c.a);
}
