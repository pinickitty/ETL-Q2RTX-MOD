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

#include "shared/shared.h"
#include "refresh/refresh.h"
#include "client/client.h"
#include "refresh/images.h"

#include <assert.h>

#include "vkpt.h"
#include "material.h"
#include "shader/global_textures.h"

enum {
	STRETCH_PIC_SDR,
	STRETCH_PIC_HDR,
	STRETCH_PIC_NUM_PIPELINES
};

#define TEXNUM_WHITE (~0)
#define MAX_STRETCH_PICS (1<<14)

/* Per-quad flags in the top five bits (27-31) of StretchPic_t.tex_handle; image handles
   stay far below them (NUM_GLOBAL_TEXTUES). TEXNUM_WHITE, ~0, is exempt and
   still means "no texture". stretch_pic.vert splits them off - keep in sync. */
#define STRETCH_PIC_FLAG_VIDEO (1u << 30)
// the image's alpha is ignored: drawn as its colour alone (vkpt_draw_stretch_pic_opaque)
#define STRETCH_PIC_FLAG_OPAQUE (1u << 31)
// 'mat author's map view (vkpt_draw_stretch_subpic_flags): nearest texel; red as grey
#define STRETCH_PIC_FLAG_NEAREST (1u << 28)
#define STRETCH_PIC_FLAG_RED_GREY (1u << 29)
// ... and the map as a layer over the base texture (vkpt_draw_stretch_subpic_layer):
// then the quad's colour holds the base's handle and the layer's opacity, not a tint
#define STRETCH_PIC_FLAG_LAYER (1u << 27)
// a textured TRIANGLE, not a quad (enqueue_triangle, for R_DrawModel2D): its corners
// are the quad's (0,1), (0,0) and (1,1), the texture skewed (uv_skew_*) and a colour
// per corner (color, color1, color2); sampled with its own mip level, unclamped
#define STRETCH_PIC_FLAG_TRIANGLE (1u << 26)
// adds its light to what is behind it (Enemy Territory's GL_ONE / GL_SRC_ALPHA, GL_ONE 2D,
// R_DrawTriangle2D's R_2D_ADDITIVE): the pipeline blends premultiplied colour, so
// stretch_pic.frag writes its alpha as 0 and the colour times alpha adds
#define STRETCH_PIC_FLAG_ADDITIVE (1u << 25)
// multiplies what is behind it by its grey (Enemy Territory's blendfunc filter 2D:
// the binoculars' and scopes' masks, R_2D_MULTIPLY): stretch_pic.frag writes black
// at alpha 1 - grey, which the premultiplied blend makes behind * grey
#define STRETCH_PIC_FLAG_MULTIPLY (1u << 24)
// both of those: added to the finished picture's display numbers (R_2D_ADD_NUMBERS,
// Enemy Territory's coronas as GL1 adds them): stretch_pic.vert leaves the colour
// as numbers, stretch_pic.frag reads the 3D view under it (numbers_source below)
// and writes the light that takes it to its numbers plus the pic's
#define STRETCH_PIC_FLAG_ADD_NUMBERS (STRETCH_PIC_FLAG_ADDITIVE | STRETCH_PIC_FLAG_MULTIPLY)

static drawStatic_t draw = {
	.scale = 1.0f,
	.alpha_scale = 1.0f
};

static int num_stretch_pics = 0;
typedef struct {
	float x, y, w,   h;
	float s, t, w_s, h_t;
	uint32_t color, tex_handle;
	// The quad's edges are (w, skew_y) and (skew_x, h), so 0 is an upright
	// rectangle; R_DrawRotatedPic and enqueue_triangle set them.
	float skew_x, skew_y;
	// The texture along those edges is (w_s, uv_skew_t) and (uv_skew_s, h_t): 0
	// but for a triangle (STRETCH_PIC_FLAG_TRIANGLE), as are color1 and color2,
	// its corners' (0,0) and (1,1) colours. stretch_pic.vert's StretchPic - keep
	// in sync; the D3D12 2D layer reads the same queue (d3d12/draw.c).
	float uv_skew_s, uv_skew_t;
	uint32_t color1, color2;
} StretchPic_t;

// Not using global UBO b/c it's only filled when a world is drawn, but here we need it all the time
typedef struct {
	float ui_hdr_nits;
	float tm_hdr_saturation_scale;
	float ui_hdr_video_gamma;
	float ui_hdr_gamma;
	// R_2D_ADD_NUMBERS: the 3D view the final blit copied to the swapchain this
	// frame, as final_blit_sources[] numbers it (0 TAA_OUTPUT, 1 DLSS_OUTPUT), the
	// part of it the blit covered and the swapchain size it covered; -1 when
	// there is none to read (no 3D view, HDR, the CRT, frame generation's
	// several blits). stretch_pic.frag's UBO - keep in sync.
	int32_t numbers_source;
	int32_t numbers_src_width, numbers_src_height;
	int32_t numbers_out_width, numbers_out_height;
	// ... and the screen's gamma they are added under (etl_coronas_gamma): above 0
	// on the numbers, below 0 on the light, 0 none
	float numbers_gamma;
	// the screen's gamma the 2D layer goes under (etl_2d_gamma_order, below)
	float layer_gamma;
	int32_t numbers_pad[1];
} StretchPic_UBO_t;

/* The final blit of this frame (note_final_blit): which source, its covered
   size, and how many blits there were since the 2D layer was last drawn. */
static int        final_blit_last_source = -1;
static VkExtent2D final_blit_last_extent;
static int        final_blit_count;
// a pic added in display numbers is queued (R_2D_ADD_NUMBERS): only then is
// the 3D view read, so a frame without one records exactly what it did
static bool       draw_numbers_queued;

static clipRect_t clip_rect;
static bool clip_enable = false;

/* etl_2d_gamma_order: the queue's first game_2d_end pics are the game's own 2D -
   Enemy Territory's HUD, menus, console and coronas, drawn under its screen gamma
   (R_End2DGameLayer, called at the end of client etl.c CL_ETL_Draw2D); the rest is
   the engine's own (Quake II RTX's menu, console, overlays), drawn over the
   picture as always. -1: not marked this frame - then none of it is the game's. */
static int game_2d_end = -1;

static StretchPic_t stretch_pic_queue[MAX_STRETCH_PICS];

static VkPipelineLayout        pipeline_layout_stretch_pic;
static VkPipelineLayout        pipeline_layout_final_blit;
static VkRenderPass            render_pass_stretch_pic;
static VkPipeline              pipeline_stretch_pic[STRETCH_PIC_NUM_PIPELINES];
static VkPipeline              pipeline_final_blit;
static VkPipeline              pipeline_film_grain;
static VkFramebuffer*          framebuffer_stretch_pic = NULL;
// etl_2d_gamma_order: the 2D drawn into UI_NUMBERS, then laid over the picture
static VkRenderPass            render_pass_ui_layer;
static VkFramebuffer           framebuffer_ui_layer;
static VkPipeline              pipeline_ui_layer;
static VkPipeline              pipeline_ui_composite;

/* R_2D_DST_COLOR (GL_DST_COLOR GL_ONE: behind x (1 + colour); client etl.c
   etl_2d_stages - Enemy Territory's console and menu backgrounds lay clouds over
   clouds with it). No premultiplied trick gives a factor above 1, so such pics
   are drawn with pipelines of their own (stretch_pic.frag spec_dst_color):
   [0] over the picture in light, [1] into UI_NUMBERS (etl_2d_gamma_order) - rgb
   times (1 + colour), and the layer's alpha (the share of the picture left)
   times (1 + its grey). Their places in the queue, in order; the queue is drawn
   in runs between them. None on an HDR screen (dropped there). */
#define MAX_DST_COLOR_PICS 512
static VkPipeline              pipeline_dst_color[2];
static int                     dst_color_pics[MAX_DST_COLOR_PICS];
static int                     num_dst_color_pics;
static BufferResource_t        buf_stretch_pic_queue[MAX_FRAMES_IN_FLIGHT];
static BufferResource_t        buf_ubo[MAX_FRAMES_IN_FLIGHT];
static VkDescriptorSetLayout   desc_set_layout_sbo;
static VkDescriptorSetLayout   desc_set_layout_ubo;
static VkDescriptorPool        desc_pool_sbo;
static VkDescriptorPool        desc_pool_ubo;
static VkDescriptorSet         desc_set_sbo[MAX_FRAMES_IN_FLIGHT];
static VkDescriptorSet         desc_set_ubo[MAX_FRAMES_IN_FLIGHT];

extern cvar_t* cvar_ui_hdr_nits;
extern cvar_t* cvar_tm_hdr_saturation_scale;

/* HOW A CINEMATIC FRAME IS PUT ON AN HDR SCREEN.

   The 2D layer decodes its sRGB textures with the piecewise sRGB curve and
   scales the result to ui_hdr_nits. That curve has a straight-line toe that
   sits far above the ~2.2 power an SDR monitor actually shows near black. At
   ui_hdr_nits 500, code 4 of 255 lands at 0.61 nits where a 2.2 power gives
   0.05 (11x), and code 1 at 0.15 against 0.0025 (60x). The rerelease videos
   are mostly near black (half of ntro.ogv's pixels are luma 16-17, i.e. RGB
   codes 0-1), and their 8x8 Theora blocks differ by a code or two there - so
   on an HDR display every block of every shadow lit up as a visible grid.
   The official game has no HDR output at all.

   2.2 (default) maps video frames with the power curve an SDR monitor uses:
   the picture as it was graded, near black included. From about code 100 up
   the two curves agree within 2%, so mid-tones and whites do not move. 0
   restores the piecewise curve the rest of the UI uses. Only IF_VIDEO
   images, and only in HDR. */
static cvar_t *cvar_ui_hdr_video_gamma;

/* etl_coronas_gamma (2026-12-19, Enemy Territory; shader/stretch_pic.frag): GL1
   draws its coronas into the frame (tr_flares.c RB_RenderFlares, at the end of
   the view) and only then raises the whole frame to 1 / r_gamma (tr_gamma.c
   R_ScreenGamma, in RB_SwapBuffers); R_2D_ADD_NUMBERS added them to the picture
   the screen's gamma (tm_gamma, et.cfg's 1.3) had already raised. Added under the
   gamma, a halo's faint tail comes up most: 0.02 over a wall at 13 of 255 shows as
   +9 levels, not +5. Worked out from the halo pairs batch 4 shot (pictures/b4g_cv2,
   review_day/fixes/b10_glow/scripts/halo_gamma.py), the light added round etl_supply
   view 2's lamp in rings out to 8, 20, 40, 70 px of 960: 44 31 16 7 levels today,
   56 42 23 11 this way, the game's 58 44 24 11; view 4 45 34 19 9 -> 49 39 24 13
   (49 42 26 16); etl_frostbite view 0 32 13 5 2 -> 41 19 7 3 (40 19 7 2). 1 = the
   halo added to the numbers as they were before the gamma, the gamma then put back
   (tm_gamma_encoded's way, on the numbers, or on the light without it). 0 = added
   to the finished numbers, as before. Live. */
static cvar_t *cvar_etl_coronas_gamma;

/* etl_2d_gamma_order (2026-12-22, Enemy Territory; review_day/fixes/hud2d;
   shader/stretch_pic.vert/.frag spec_ui_mode, the image UI_NUMBERS). THE 2D UNDER
   THE SCREEN'S GAMMA, AS GL1 DRAWS IT. GL1 draws the HUD, menus and console into
   the framebuffer's numbers over the view, and only then raises the WHOLE frame,
   2D included, to 1 / r_gamma (tr_gamma.c R_ScreenGamma, in RB_SwapBuffers; ET
   1.3). Here the screen's gamma (tm_gamma 1.3 on the numbers, tm_gamma_encoded)
   is in the tone map, so the 2D is laid over the finished picture - after the
   gamma - and in light: stretch_pic.vert raises the colour, alpha too, to 2.4, and
   the blend is in linear light. So a translucent box (CG_FillRect: the HUD's
   panels, the mortar sight's boxes, the scoreboard, the console) shows darker
   than the game's and covers less, and a multiplied mask (the binoculars', blendfunc
   filter) darkens by m where the game darkens by m ^ (1 / 1.3): its soft edge is
   darker. 1 = the frame's 2D drawn into UI_NUMBERS, an image of its own, in the
   numbers GL1 has - colours and alpha as the game gives them, the pictures' own
   numbers, every blend as GL1's (blend, add, filter, the coronas' add) - and laid
   over the picture in one pass: the picture under it taken back to its numbers
   before the gamma, the 2D put on, the gamma put back (stretch_pic.frag
   ui_composite). Colour and alpha both as the game's, whatever the picture under
   them. Where nothing 2D is drawn the picture is left as it is. Only on an SDR
   screen, without the CRT, and with one picture blitted this frame (not with frame
   generation): otherwise as before. The picture under the 2D is read from the 3D
   view as the blit took it (nearest texel; film grain is not under the 2D). 0 = as
   before. Live. Only the game's own 2D (R_End2DGameLayer: Enemy Territory's HUD,
   menus, console, coronas); Quake II RTX's own menu and console are drawn over it
   as always (review_day/fixes/combo: under the gamma the ESC menu came out 25%
   brighter than everywhere else). */
static cvar_t *cvar_etl_2d_gamma_order;

void
vkpt_draw_init_cvars(void)
{
	cvar_ui_hdr_video_gamma = Cvar_Get("ui_hdr_video_gamma", "2.2", CVAR_ARCHIVE);
	cvar_etl_coronas_gamma = Cvar_Get("etl_coronas_gamma", "0", 0);
	cvar_etl_2d_gamma_order = Cvar_Get("etl_2d_gamma_order", "0", 0);
}

// stretch_pic.frag's layer_gamma: the screen's gamma the 2D goes under, + on the
// numbers (tm_gamma_encoded), - on the light, 0 none
static float
draw_layer_gamma(void)
{
	extern cvar_t *cvar_tm_gamma, *cvar_tm_gamma_encoded;
	if (!cvar_tm_gamma || !cvar_tm_gamma_encoded)
		return 0.f;
	const float gamma = cvar_tm_gamma->value;
	if (gamma == 1.f || !(gamma > 0.f))
		return 0.f;
	return cvar_tm_gamma_encoded->value > 0.f ? gamma : -gamma;
}

// stretch_pic.frag's numbers_gamma: the screen's gamma R_2D_ADD_NUMBERS adds under
// (etl_coronas_gamma, above), + on the numbers, - on the light, 0 for none
static float
draw_numbers_gamma(void)
{
	extern cvar_t *cvar_tm_gamma, *cvar_tm_gamma_encoded;
	if (!cvar_etl_coronas_gamma || cvar_etl_coronas_gamma->integer == 0)
		return 0.f;
	if (!cvar_tm_gamma || !cvar_tm_gamma_encoded)
		return 0.f;
	const float gamma = cvar_tm_gamma->value;
	if (gamma == 1.f || !(gamma > 0.f))
		return 0.f;
	return cvar_tm_gamma_encoded->value > 0.f ? gamma : -gamma;
}

/* stretch_pic.frag's UBO, as both renderers fill it: the UI's brightness on an HDR
   screen, its saturation, and the video frames' curve (above). */
void
vkpt_draw_ui_hdr_params(float *ui_hdr_nits, float *saturation_scale, float *video_gamma)
{
	*ui_hdr_nits = cvar_ui_hdr_nits->value;
	*saturation_scale = cvar_tm_hdr_saturation_scale->value;
	*video_gamma = cvar_ui_hdr_video_gamma ? max(0.f, min(4.f, cvar_ui_hdr_video_gamma->value)) : 0.f;
}

/* stretch_pic.frag's ui_hdr_gamma: tm_hdr_sdr_gamma, which matches the world's
   shadows to SDR, applied to the whole UI too (0 = off) */
float
vkpt_draw_ui_hdr_gamma(void)
{
	extern cvar_t *cvar_tm_hdr_sdr_gamma;
	return cvar_tm_hdr_sdr_gamma ? max(0.f, min(4.f, cvar_tm_hdr_sdr_gamma->value)) : 0.f;
}

VkExtent2D
vkpt_draw_get_extent(void)
{
	return qvk.extent_unscaled;
}

/* FINAL BLIT EFFECTS: film grain and the CRT filter. Both are applied in the
   final blit to the swapchain - after everything else that touches the
   picture, frame generation included, and before the HUD. See
   shader/film_grain.glsl and shader/crt.frag for why there. The fragment
   shaders (film_grain.frag, crt.frag, final_blit_lanczos.frag) share one set
   of push constants through pipeline_layout_final_blit; the CRT's grid pass
   (crt_downsample.comp) takes the same set through its own compute layout. */
cvar_t *cvar_film_grain           = NULL;
cvar_t *cvar_film_grain_intensity = NULL;
cvar_t *cvar_crt                  = NULL;
cvar_t *cvar_crt_curvature        = NULL;

/* FinalBlitPushConstants in shader/final_blit_pc.glsl - vkpt.h's, which the
   D3D12 blit sends too. */
typedef vkpt_final_blit_push_t FinalBlit_PushConstants_t;

/* crt_mode in the push constants. */
enum {
	CRT_SHADER_OFF,
	CRT_SHADER_GRID,     /* 240 or 480 lines, through crt_downsample.comp */
	CRT_SHADER_NATIVE,   /* the frame itself, no scanlines */
};

/* Width of the grain kernel at 1080 lines, in pixels; it scales with screen
   height from there, so the grain is the same size on screen at any
   resolution. About a pixel and a half across at 1080p. */
#define FILM_GRAIN_SIGMA_1080P 0.6f

static VkPipeline       pipeline_crt;
static VkPipeline       pipeline_crt_downsample;
static VkPipelineLayout pipeline_layout_crt_downsample;

/* Every image the final blit is handed in play, in the order
   final_blit_fetch() in shader/final_blit_pc.glsl numbers them. Anything
   else - the pt_dlss_debug views - goes through the plain blit, without
   grain or CRT. */
static const int final_blit_sources[] = {
	VKPT_IMG_TAA_OUTPUT,
	VKPT_IMG_DLSS_OUTPUT,
	VKPT_IMG_DLSS_FG_OUTPUT,
	VKPT_IMG_DLSS_FG_OUTPUT2,
	VKPT_IMG_DLSS_FG_OUTPUT3,
	VKPT_IMG_DLSS_FG_OUTPUT4,
	VKPT_IMG_DLSS_FG_OUTPUT5,
};

/* Which 3D view went to the swapchain, for a pic added in display numbers
   (R_2D_ADD_NUMBERS) to read what is under it. Only TAA_OUTPUT and DLSS_OUTPUT
   (stretch_pic.frag numbers_view); anything else, -1. Counted, so a frame of
   several blits (frame generation) reads none. */
static void
note_final_blit(VkImage image, VkExtent2D extent)
{
	final_blit_last_source = -1;
	for (int i = 0; i < 2; i++) {
		if (qvk.images[final_blit_sources[i]] == image)
			final_blit_last_source = i;
	}
	final_blit_last_extent = extent;
	final_blit_count++;
}

/* One per presented frame, generated frames included, so no two frames on
   screen share a grain pattern. */
static uint32_t final_blit_seed;

void
vkpt_film_grain_init_cvars(void)
{
	/* Master switch. Off by default like the other taste effects (motion
	   blur, chromatic aberration). */
	cvar_film_grain = Cvar_Get("pt_film_grain", "0", CVAR_ARCHIVE);

	/* THE SLIDER. Standard deviation of the grain at mid-grey, in perceptual
	   (sRGB-encoded) units: 0.04 moves a mid-tone pixel by about 10 of 255
	   on average. It fades toward black and white - see film_grain.glsl.
	   Clamped to 0.5 in final_blit_params. */
	cvar_film_grain_intensity = Cvar_Get("pt_film_grain_intensity", "0.04", CVAR_ARCHIVE);

	/* CRT filter: 0 off, 1 low (240 lines, as 320x240 had), 2 medium (480
	   lines, as 640x480 had), 3 high (the tube at the game's own resolution,
	   no scanlines). Pixels stay square, so on a 16:9 screen the low grid is
	   427x240 rather than 320 stretched-wide columns. */
	cvar_crt = Cvar_Get("pt_crt", "0", CVAR_ARCHIVE);

	/* How far the tube face bulges, 0 (flat, square corners) to 1. 0.5 is
	   the curvature of Timothy Lottes' CRT shader. Also sets the corner
	   rounding. */
	cvar_crt_curvature = Cvar_Get("pt_crt_curvature", "0.5", CVAR_ARCHIVE);
}

static bool
crt_enabled(void)
{
	return cvar_crt && cvar_crt->integer >= 1 && cvar_crt->integer <= 3;
}

static bool
film_grain_enabled(void)
{
	if (!cvar_film_grain || cvar_film_grain->integer == 0)
		return false;

	if (!cvar_film_grain_intensity || cvar_film_grain_intensity->value <= 0.f)
		return false;

	/* The pause menu's blurred backdrop is not the picture; leave it clean,
	   as chromatic aberration does. */
	if (qvk.frame_menu_mode)
		return false;

	return true;
}

/* The CRT half of the push constants, from pt_crt and pt_crt_curvature. The
   per-mode numbers are the look of each tube: a TV for low (soft signal,
   thick scanlines, coarse mask, more glow), a VGA monitor for medium, and a
   fine high-resolution tube for high. */
static void
crt_params(FinalBlit_PushConstants_t *pc)
{
	if (!crt_enabled())
		return;

	const int out_w = pc->out_width;
	const int out_h = pc->out_height;

	const float curvature = max(0.f, min(1.f, cvar_crt_curvature->value));
	pc->crt_warp_x           = curvature / 16.f;
	pc->crt_warp_y           = curvature / 12.f;
	pc->crt_corner_radius_px = curvature * 0.06f * (float)out_h;

	pc->crt_mask_pitch = 3;

	int lines = 0;
	switch (cvar_crt->integer)
	{
	case 1:
		lines                     = 240;
		pc->crt_hard_pix          = -2.5f;
		pc->crt_scan_hard_dark    = -12.f;
		pc->crt_scan_hard_bright  = -6.f;
		pc->crt_mask_strength     = 0.4f;
		/* A TV's mask is coarse; keep it about 3 pixels a triad at 1080p,
		   which is 6 at 4K. */
		pc->crt_mask_pitch        = 3 * max(1, (int)((float)out_h / 1080.f + 0.5f));
		pc->crt_glow              = 0.15f;
		pc->crt_vignette          = 0.15f;
		break;
	case 2:
		lines                     = 480;
		pc->crt_hard_pix          = -4.f;
		pc->crt_scan_hard_dark    = -10.f;
		pc->crt_scan_hard_bright  = -5.f;
		pc->crt_mask_strength     = 0.3f;
		pc->crt_glow              = 0.08f;
		pc->crt_vignette          = 0.12f;
		break;
	default:
		pc->crt_mask_strength     = 0.25f;
		pc->crt_vignette          = 0.1f;
		break;
	}

	if (lines > 0)
	{
		/* Square pixels: as many columns as the screen's aspect gives 240 or
		   480 lines. Never more than the output has. */
		pc->crt_mode        = CRT_SHADER_GRID;
		pc->crt_grid_height = min(lines, out_h);
		pc->crt_grid_width  = min(out_w, (int)((float)pc->crt_grid_height * (float)out_w / (float)out_h + 0.5f));
	}
	else
	{
		pc->crt_mode = CRT_SHADER_NATIVE;
	}
}

bool
vkpt_final_blit_effects_enabled(void)
{
	return film_grain_enabled() || crt_enabled();
}

/* final_blit_params without the swapchain's part (hdr), for an out_width x
   out_height target - shared with the D3D12 blit (d3d12/frontend.c), which sends
   the same push constants to the same shaders. */
void
vkpt_final_blit_effects_params(int out_width, int out_height, FinalBlit_PushConstants_t *pc)
{
	memset(pc, 0, sizeof(*pc));

	pc->source     = -1;
	pc->out_width  = (int32_t)out_width;
	pc->out_height = (int32_t)out_height;

	pc->seed = final_blit_seed++;

	if (film_grain_enabled())
		pc->grain_intensity = max(0.f, min(0.5f, cvar_film_grain_intensity->value));

	pc->grain_sigma_px = FILM_GRAIN_SIGMA_1080P * (float)out_height / 1080.f;
	pc->grain_radius   = max(1, min(3, (int)ceilf(2.f * pc->grain_sigma_px)));

	crt_params(pc);
}

/* Everything but the source. Grain intensity is 0 and crt_mode is off when
   they are off, which the Lanczos blit relies on. */
static FinalBlit_PushConstants_t
final_blit_params(void)
{
	FinalBlit_PushConstants_t pc;
	const VkExtent2D out = vkpt_draw_get_extent();

	vkpt_final_blit_effects_params((int)out.width, (int)out.height, &pc);

	pc.hdr            = qvk.surf_is_hdr ? 1 : 0;
	pc.hdr_white_nits = cvar_ui_hdr_nits ? max(cvar_ui_hdr_nits->value, 1.f) : 200.f;

	return pc;
}

static inline void enqueue_stretch_pic(
		float x, float y, float w, float h,
		float s1, float t1, float s2, float t2,
		uint32_t color, int tex_handle)
{
	if (draw.alpha_scale == 0.f)
		return;

	if(num_stretch_pics == MAX_STRETCH_PICS) {
		Com_EPrintf("Error: stretch pic queue full!\n");
		assert(0);
		return;
	}
	assert(tex_handle);
	StretchPic_t *sp = stretch_pic_queue + num_stretch_pics++;

	if (clip_enable)
	{
		if (x >= clip_rect.right || x + w <= clip_rect.left || y >= clip_rect.bottom || y + h <= clip_rect.top)
			return;

		if (x < clip_rect.left)
		{
			float dw = clip_rect.left - x;
			s1 += dw / w * (s2 - s1);
			w -= dw;
			x = clip_rect.left;

			if (w <= 0) return;
		}

		if (x + w > clip_rect.right)
		{
			float dw = (x + w) - clip_rect.right;
			s2 -= dw / w * (s2 - s1);
			w -= dw;

			if (w <= 0) return;
		}

		if (y < clip_rect.top)
		{
			float dh = clip_rect.top - y;
			t1 += dh / h * (t2 - t1);
			h -= dh;
			y = clip_rect.top;

			if (h <= 0) return;
		}

		if (y + h > clip_rect.bottom)
		{
			float dh = (y + h) - clip_rect.bottom;
			t2 -= dh / h * (t2 - t1);
			h -= dh;

			if (h <= 0) return;
		}
	}

	float width = r_config.width * draw.scale;
	float height = r_config.height * draw.scale;

	x = 2.0f * x / width - 1.0f;
	y = 2.0f * y / height - 1.0f;

	w = 2.0f * w / width;
	h = 2.0f * h / height;

	sp->x = x;
	sp->y = y;
	sp->w = w;
	sp->h = h;
	sp->skew_x = 0.0f;
	sp->skew_y = 0.0f;
	sp->uv_skew_s = 0.0f;
	sp->uv_skew_t = 0.0f;
	sp->color1 = sp->color2 = 0;

	sp->s   = s1;
	sp->t   = t1;
	sp->w_s = s2 - s1;
	sp->h_t = t2 - t1;

	if (draw.alpha_scale < 1.f)
	{
		float alpha = (color >> 24) & 0xff;
		alpha *= draw.alpha_scale;
		alpha = max(0.f, min(255.f, alpha));
		color = (color & 0xffffff) | ((int)(alpha) << 24);
	}

	sp->color = color;
	sp->tex_handle = tex_handle;
	if(tex_handle >= 0 && tex_handle < MAX_RIMAGES
	&& !r_images[tex_handle].registration_sequence) {
		sp->tex_handle = TEXNUM_WHITE;
	}
	else if (tex_handle > 0 && tex_handle < MAX_RIMAGES
	&& (r_images[tex_handle].flags & IF_VIDEO)) {
		sp->tex_handle |= STRETCH_PIC_FLAG_VIDEO;
	}
}

static void
create_render_pass(void)
{
	LOG_FUNC();
	VkAttachmentDescription color_attachment = {
		.format         = qvk.surf_format.format,
		.samples        = VK_SAMPLE_COUNT_1_BIT,
		.loadOp         = VK_ATTACHMENT_LOAD_OP_LOAD,
		//.loadOp         = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
		//.loadOp         = VK_ATTACHMENT_LOAD_OP_CLEAR,
		.storeOp        = VK_ATTACHMENT_STORE_OP_STORE,
		.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_CLEAR,
		.stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE,
		.initialLayout  = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
		.finalLayout    = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
	};

	VkAttachmentReference color_attachment_ref = {
		.attachment = 0, /* index in fragment shader */
		.layout     = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
	};

	VkSubpassDescription subpass = {
		.pipelineBindPoint    = VK_PIPELINE_BIND_POINT_GRAPHICS,
		.colorAttachmentCount = 1,
		.pColorAttachments    = &color_attachment_ref,
	};

	VkSubpassDependency dependencies[] = {
		{
			.srcSubpass    = VK_SUBPASS_EXTERNAL,
			.dstSubpass    = 0, /* index for own subpass */
			.srcStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
			.srcAccessMask = 0, /* XXX verify */
			.dstStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
			.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT
			               | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
		},
	};

	VkRenderPassCreateInfo render_pass_info = {
		.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
		.attachmentCount = 1,
		.pAttachments    = &color_attachment,
		.subpassCount    = 1,
		.pSubpasses      = &subpass,
		.dependencyCount = LENGTH(dependencies),
		.pDependencies   = dependencies,
	};

	_VK(vkCreateRenderPass(qvk.device, &render_pass_info, NULL, &render_pass_stretch_pic));
	ATTACH_LABEL_VARIABLE(render_pass_stretch_pic, RENDER_PASS);

	/* etl_2d_gamma_order: UI_NUMBERS, cleared to "nothing drawn" (0 0 0 1) - a
	   screen image, in GENERAL as they all are */
	VkAttachmentDescription layer_attachment = {
		.format         = VK_FORMAT_R16G16B16A16_SFLOAT,
		.samples        = VK_SAMPLE_COUNT_1_BIT,
		.loadOp         = VK_ATTACHMENT_LOAD_OP_CLEAR,
		.storeOp        = VK_ATTACHMENT_STORE_OP_STORE,
		.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
		.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
		.initialLayout  = VK_IMAGE_LAYOUT_GENERAL,
		.finalLayout    = VK_IMAGE_LAYOUT_GENERAL,
	};
	VkAttachmentReference layer_ref = {
		.attachment = 0,
		.layout     = VK_IMAGE_LAYOUT_GENERAL,
	};
	VkSubpassDescription layer_subpass = {
		.pipelineBindPoint    = VK_PIPELINE_BIND_POINT_GRAPHICS,
		.colorAttachmentCount = 1,
		.pColorAttachments    = &layer_ref,
	};
	render_pass_info.pAttachments = &layer_attachment;
	render_pass_info.pSubpasses = &layer_subpass;
	_VK(vkCreateRenderPass(qvk.device, &render_pass_info, NULL, &render_pass_ui_layer));
	ATTACH_LABEL_VARIABLE(render_pass_ui_layer, RENDER_PASS);
}

VkResult
vkpt_draw_initialize()
{
	num_stretch_pics = 0;
	LOG_FUNC();
	for(int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
		_VK(buffer_create(buf_stretch_pic_queue + i, sizeof(StretchPic_t) * MAX_STRETCH_PICS, 
			VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));

		_VK(buffer_create(buf_ubo + i, sizeof(StretchPic_UBO_t),
			VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));
	}

	VkDescriptorSetLayoutBinding layout_bindings[] = {
		{
			.descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = 1,
			.binding         = 0,
			.stageFlags      = VK_SHADER_STAGE_VERTEX_BIT,
		},
	};

	VkDescriptorSetLayoutCreateInfo layout_info = {
		.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
		.bindingCount = LENGTH(layout_bindings),
		.pBindings    = layout_bindings,
	};

	_VK(vkCreateDescriptorSetLayout(qvk.device, &layout_info, NULL, &desc_set_layout_sbo));
	ATTACH_LABEL_VARIABLE(desc_set_layout_sbo, DESCRIPTOR_SET_LAYOUT);

	VkDescriptorPoolSize pool_size = {
		.type            = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		.descriptorCount = MAX_FRAMES_IN_FLIGHT,
	};

	VkDescriptorPoolCreateInfo pool_info = {
		.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
		.poolSizeCount = 1,
		.pPoolSizes    = &pool_size,
		.maxSets       = MAX_FRAMES_IN_FLIGHT,
	};

	_VK(vkCreateDescriptorPool(qvk.device, &pool_info, NULL, &desc_pool_sbo));
	ATTACH_LABEL_VARIABLE(desc_pool_sbo, DESCRIPTOR_POOL);

	VkDescriptorSetLayoutBinding layout_bindings_ubo[] = {
		{
			.descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
			.descriptorCount = 1,
			.binding         = 2,
			.stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT,
		},
	};

	VkDescriptorSetLayoutCreateInfo layout_info_ubo = {
		.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
		.bindingCount = LENGTH(layout_bindings_ubo),
		.pBindings    = layout_bindings_ubo,
	};

	_VK(vkCreateDescriptorSetLayout(qvk.device, &layout_info_ubo, NULL, &desc_set_layout_ubo));
	ATTACH_LABEL_VARIABLE(desc_set_layout_ubo, DESCRIPTOR_SET_LAYOUT);

	VkDescriptorPoolSize pool_size_ubo = {
		.type            = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
		.descriptorCount = MAX_FRAMES_IN_FLIGHT,
	};

	VkDescriptorPoolCreateInfo pool_info_ubo = {
		.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
		.poolSizeCount = 1,
		.pPoolSizes    = &pool_size_ubo,
		.maxSets       = MAX_FRAMES_IN_FLIGHT,
	};

	_VK(vkCreateDescriptorPool(qvk.device, &pool_info_ubo, NULL, &desc_pool_ubo));
	ATTACH_LABEL_VARIABLE(desc_pool_ubo, DESCRIPTOR_POOL);


	VkDescriptorSetAllocateInfo descriptor_set_alloc_info = {
		.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
		.descriptorPool     = desc_pool_sbo,
		.descriptorSetCount = 1,
		.pSetLayouts        = &desc_set_layout_sbo,
	};

	VkDescriptorSetAllocateInfo descriptor_set_alloc_info_ubo = {
		.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
		.descriptorPool     = desc_pool_ubo,
		.descriptorSetCount = 1,
		.pSetLayouts        = &desc_set_layout_ubo,
	};

	for(int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
		_VK(vkAllocateDescriptorSets(qvk.device, &descriptor_set_alloc_info, desc_set_sbo + i));
		BufferResource_t *sbo = buf_stretch_pic_queue + i;

		VkDescriptorBufferInfo buf_info = {
			.buffer = sbo->buffer,
			.offset = 0,
			.range  = sizeof(stretch_pic_queue),
		};

		VkWriteDescriptorSet output_buf_write = {
			.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
			.dstSet          = desc_set_sbo[i],
			.dstBinding      = 0,
			.dstArrayElement = 0,
			.descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = 1,
			.pBufferInfo     = &buf_info,
		};

		vkUpdateDescriptorSets(qvk.device, 1, &output_buf_write, 0, NULL);

		_VK(vkAllocateDescriptorSets(qvk.device, &descriptor_set_alloc_info_ubo, desc_set_ubo + i));
		BufferResource_t *ubo = buf_ubo + i;

		VkDescriptorBufferInfo buf_info_ubo = {
			.buffer = ubo->buffer,
			.offset = 0,
			.range  = sizeof(StretchPic_UBO_t),
		};

		VkWriteDescriptorSet output_buf_write_ubo = {
			.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
			.dstSet          = desc_set_ubo[i],
			.dstBinding      = 2,
			.dstArrayElement = 0,
			.descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
			.descriptorCount = 1,
			.pBufferInfo     = &buf_info_ubo,
		};

		vkUpdateDescriptorSets(qvk.device, 1, &output_buf_write_ubo, 0, NULL);
	}
	return VK_SUCCESS;
}

VkResult
vkpt_draw_destroy()
{
	LOG_FUNC();
	for(int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
		buffer_destroy(buf_stretch_pic_queue + i);
		buffer_destroy(buf_ubo + i);
	}
	vkDestroyDescriptorPool(qvk.device, desc_pool_sbo, NULL);
	vkDestroyDescriptorSetLayout(qvk.device, desc_set_layout_sbo, NULL);
	vkDestroyDescriptorPool(qvk.device, desc_pool_ubo, NULL);
	vkDestroyDescriptorSetLayout(qvk.device, desc_set_layout_ubo, NULL);

	return VK_SUCCESS;
}

VkResult
vkpt_draw_destroy_pipelines()
{
	LOG_FUNC();
	for(int i = 0; i < STRETCH_PIC_NUM_PIPELINES; i++) {
		vkDestroyPipeline(qvk.device, pipeline_stretch_pic[i], NULL);
	}
	vkDestroyPipeline(qvk.device, pipeline_final_blit, NULL);
	vkDestroyPipeline(qvk.device, pipeline_film_grain, NULL);
	vkDestroyPipeline(qvk.device, pipeline_crt, NULL);
	vkDestroyPipeline(qvk.device, pipeline_crt_downsample, NULL);
	vkDestroyPipelineLayout(qvk.device, pipeline_layout_crt_downsample, NULL);
	vkDestroyPipelineLayout(qvk.device, pipeline_layout_stretch_pic, NULL);
	vkDestroyPipelineLayout(qvk.device, pipeline_layout_final_blit, NULL);
	for(int i = 0; i < qvk.num_swap_chain_images; i++) {
		vkDestroyFramebuffer(qvk.device, framebuffer_stretch_pic[i], NULL);
	}
	free(framebuffer_stretch_pic);
	framebuffer_stretch_pic = NULL;

	vkDestroyRenderPass(qvk.device, render_pass_stretch_pic, NULL);

	vkDestroyPipeline(qvk.device, pipeline_ui_layer, NULL);
	vkDestroyPipeline(qvk.device, pipeline_ui_composite, NULL);
	vkDestroyFramebuffer(qvk.device, framebuffer_ui_layer, NULL);
	vkDestroyRenderPass(qvk.device, render_pass_ui_layer, NULL);
	pipeline_ui_layer = pipeline_ui_composite = VK_NULL_HANDLE;
	for (int i = 0; i < LENGTH(pipeline_dst_color); i++) {
		vkDestroyPipeline(qvk.device, pipeline_dst_color[i], NULL);
		pipeline_dst_color[i] = VK_NULL_HANDLE;
	}
	framebuffer_ui_layer = VK_NULL_HANDLE;
	render_pass_ui_layer = VK_NULL_HANDLE;
	
	return VK_SUCCESS;
}

VkResult
vkpt_draw_create_pipelines()
{
	LOG_FUNC();

	// The render pass format follows the swapchain (HDR toggle), so it is
	// recreated along with the pipelines rather than once at init.
	create_render_pass();

	assert(desc_set_layout_sbo);
	VkDescriptorSetLayout desc_set_layouts[] = {
		desc_set_layout_sbo, qvk.desc_set_layout_textures, desc_set_layout_ubo
	};
	CREATE_PIPELINE_LAYOUT(qvk.device, &pipeline_layout_stretch_pic, 
		.setLayoutCount = LENGTH(desc_set_layouts),
		.pSetLayouts    = desc_set_layouts
	);

	desc_set_layouts[0] = qvk.desc_set_layout_ubo;

	VkPushConstantRange final_blit_push_range = {
		.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
		.offset     = 0,
		.size       = sizeof(FinalBlit_PushConstants_t)
	};

	CREATE_PIPELINE_LAYOUT(qvk.device, &pipeline_layout_final_blit,
		.setLayoutCount = LENGTH(desc_set_layouts),
		.pSetLayouts = desc_set_layouts,
		.pushConstantRangeCount = 1,
		.pPushConstantRanges = &final_blit_push_range
	);

	/* The CRT grid pass: global UBO and textures, the same push constants. */
	{
		VkDescriptorSetLayout crt_desc_set_layouts[] = {
			qvk.desc_set_layout_ubo, qvk.desc_set_layout_textures
		};

		VkPushConstantRange crt_push_range = {
			.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
			.offset     = 0,
			.size       = sizeof(FinalBlit_PushConstants_t)
		};

		CREATE_PIPELINE_LAYOUT(qvk.device, &pipeline_layout_crt_downsample,
			.setLayoutCount = LENGTH(crt_desc_set_layouts),
			.pSetLayouts = crt_desc_set_layouts,
			.pushConstantRangeCount = 1,
			.pPushConstantRanges = &crt_push_range
		);

		VkComputePipelineCreateInfo crt_pipeline_info = {
			.sType  = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
			.stage  = SHADER_STAGE(QVK_MOD_CRT_DOWNSAMPLE_COMP, VK_SHADER_STAGE_COMPUTE_BIT),
			.layout = pipeline_layout_crt_downsample,
		};

		_VK(vkCreateComputePipelines(qvk.device, 0, 1, &crt_pipeline_info, 0, &pipeline_crt_downsample));
		ATTACH_LABEL_VARIABLE(pipeline_crt_downsample, PIPELINE);
	}

	VkSpecializationMapEntry specEntries[] = {
		{ .constantID = 0, .offset = 0, .size = sizeof(uint32_t) }
	};

	// "HDR display" flag
	uint32_t spec_data[] = {
		0,
		1,
	};

	VkSpecializationInfo specInfo_SDR = {.mapEntryCount = 1, .pMapEntries = specEntries, .dataSize = sizeof(uint32_t), .pData = &spec_data[0]};
	VkSpecializationInfo specInfo_HDR = {.mapEntryCount = 1, .pMapEntries = specEntries, .dataSize = sizeof(uint32_t), .pData = &spec_data[1]};

	VkPipelineShaderStageCreateInfo shader_info_SDR[] = {
		SHADER_STAGE(QVK_MOD_STRETCH_PIC_VERT, VK_SHADER_STAGE_VERTEX_BIT),
		SHADER_STAGE_SPEC(QVK_MOD_STRETCH_PIC_FRAG, VK_SHADER_STAGE_FRAGMENT_BIT, &specInfo_SDR)
	};

	VkPipelineShaderStageCreateInfo shader_info_HDR[] = {
		SHADER_STAGE(QVK_MOD_STRETCH_PIC_VERT, VK_SHADER_STAGE_VERTEX_BIT),
		SHADER_STAGE_SPEC(QVK_MOD_STRETCH_PIC_FRAG, VK_SHADER_STAGE_FRAGMENT_BIT, &specInfo_HDR)
	};

	VkPipelineVertexInputStateCreateInfo vertex_input_info = {
		.sType                           = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
		.vertexBindingDescriptionCount   = 0,
		.pVertexBindingDescriptions      = NULL,
		.vertexAttributeDescriptionCount = 0,
		.pVertexAttributeDescriptions    = NULL,
	};

	VkPipelineInputAssemblyStateCreateInfo input_assembly_info = {
		.sType                  = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
		.topology               = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
		.primitiveRestartEnable = VK_FALSE,
	};

	VkViewport viewport = {
		.x        = 0.0f,
		.y        = 0.0f,
		.width    = (float) vkpt_draw_get_extent().width,
		.height   = (float) vkpt_draw_get_extent().height,
		.minDepth = 0.0f,
		.maxDepth = 1.0f,
	};

	VkRect2D scissor = {
		.offset = { 0, 0 },
		.extent = vkpt_draw_get_extent(),
	};

	VkPipelineViewportStateCreateInfo viewport_state = {
		.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
		.viewportCount = 1,
		.pViewports    = &viewport,
		.scissorCount  = 1,
		.pScissors     = &scissor,
	};

	VkPipelineRasterizationStateCreateInfo rasterizer_state = {
		.sType                   = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
		.depthClampEnable        = VK_FALSE,
		.rasterizerDiscardEnable = VK_FALSE, /* skip rasterizer */
		.polygonMode             = VK_POLYGON_MODE_FILL,
		.lineWidth               = 1.0f,
		.cullMode                = VK_CULL_MODE_BACK_BIT,
		.frontFace               = VK_FRONT_FACE_CLOCKWISE,
		.depthBiasEnable         = VK_FALSE,
		.depthBiasConstantFactor = 0.0f,
		.depthBiasClamp          = 0.0f,
		.depthBiasSlopeFactor    = 0.0f,
	};

	VkPipelineMultisampleStateCreateInfo multisample_state = {
		.sType                 = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
		.sampleShadingEnable   = VK_FALSE,
		.rasterizationSamples  = VK_SAMPLE_COUNT_1_BIT,
		.minSampleShading      = 1.0f,
		.pSampleMask           = NULL,
		.alphaToCoverageEnable = VK_FALSE,
		.alphaToOneEnable      = VK_FALSE,
	};

	VkPipelineColorBlendAttachmentState color_blend_attachment = {
		.colorWriteMask      = VK_COLOR_COMPONENT_R_BIT
			                 | VK_COLOR_COMPONENT_G_BIT
			                 | VK_COLOR_COMPONENT_B_BIT
			                 | VK_COLOR_COMPONENT_A_BIT,
		.blendEnable         = VK_TRUE,
		// premultiplied (stretch_pic.frag): the same as SRC_ALPHA for a plain pic,
		// and lets an additive one (STRETCH_PIC_FLAG_ADDITIVE) leave what is behind it
		.srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
		.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
		.colorBlendOp        = VK_BLEND_OP_ADD,
		.srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
		.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
		.alphaBlendOp        = VK_BLEND_OP_ADD,
	};

	VkPipelineColorBlendStateCreateInfo color_blend_state = {
		.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
		.logicOpEnable   = VK_FALSE,
		.logicOp         = VK_LOGIC_OP_COPY,
		.attachmentCount = 1,
		.pAttachments    = &color_blend_attachment,
		.blendConstants  = { 0.0f, 0.0f, 0.0f, 0.0f },
	};

	VkGraphicsPipelineCreateInfo pipeline_info = {
		.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
		.stageCount          = LENGTH(shader_info_SDR),

		.pVertexInputState   = &vertex_input_info,
		.pInputAssemblyState = &input_assembly_info,
		.pViewportState      = &viewport_state,
		.pRasterizationState = &rasterizer_state,
		.pMultisampleState   = &multisample_state,
		.pDepthStencilState  = NULL,
		.pColorBlendState    = &color_blend_state,
		.pDynamicState       = NULL,
		
		.layout              = pipeline_layout_stretch_pic,
		.renderPass          = render_pass_stretch_pic,
		.subpass             = 0,

		.basePipelineHandle  = VK_NULL_HANDLE,
		.basePipelineIndex   = -1,
	};

	pipeline_info.pStages = shader_info_SDR;
	_VK(vkCreateGraphicsPipelines(qvk.device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline_stretch_pic[STRETCH_PIC_SDR]));
	ATTACH_LABEL_VARIABLE(pipeline_stretch_pic[STRETCH_PIC_SDR], PIPELINE);

	pipeline_info.pStages = shader_info_HDR;
	_VK(vkCreateGraphicsPipelines(qvk.device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline_stretch_pic[STRETCH_PIC_HDR]));
	ATTACH_LABEL_VARIABLE(pipeline_stretch_pic[STRETCH_PIC_HDR], PIPELINE);


	VkPipelineShaderStageCreateInfo shader_info_final_blit[] = {
		SHADER_STAGE(QVK_MOD_FINAL_BLIT_VERT, VK_SHADER_STAGE_VERTEX_BIT),
		SHADER_STAGE(QVK_MOD_FINAL_BLIT_LANCZOS_FRAG, VK_SHADER_STAGE_FRAGMENT_BIT)
	};

	pipeline_info.pStages = shader_info_final_blit;
	pipeline_info.layout = pipeline_layout_final_blit;

	_VK(vkCreateGraphicsPipelines(qvk.device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline_final_blit));
	ATTACH_LABEL_VARIABLE(pipeline_final_blit, PIPELINE);

	VkPipelineShaderStageCreateInfo shader_info_film_grain[] = {
		SHADER_STAGE(QVK_MOD_FINAL_BLIT_VERT, VK_SHADER_STAGE_VERTEX_BIT),
		SHADER_STAGE(QVK_MOD_FILM_GRAIN_FRAG, VK_SHADER_STAGE_FRAGMENT_BIT)
	};

	pipeline_info.pStages = shader_info_film_grain;

	_VK(vkCreateGraphicsPipelines(qvk.device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline_film_grain));
	ATTACH_LABEL_VARIABLE(pipeline_film_grain, PIPELINE);

	VkPipelineShaderStageCreateInfo shader_info_crt[] = {
		SHADER_STAGE(QVK_MOD_FINAL_BLIT_VERT, VK_SHADER_STAGE_VERTEX_BIT),
		SHADER_STAGE(QVK_MOD_CRT_FRAG, VK_SHADER_STAGE_FRAGMENT_BIT)
	};

	pipeline_info.pStages = shader_info_crt;

	_VK(vkCreateGraphicsPipelines(qvk.device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline_crt));
	ATTACH_LABEL_VARIABLE(pipeline_crt, PIPELINE);

	/* etl_2d_gamma_order: the 2D into UI_NUMBERS (spec_ui_mode 1) - colour as
	   premultiplied, its alpha the share of the picture left (ZERO, ONE_MINUS_SRC_ALPHA) -
	   and UI_NUMBERS laid over the picture (spec_ui_mode 2); SDR only */
	{
		static const uint32_t spec_layer[2] = { 0, 1 }, spec_composite[2] = { 0, 2 };
		static const VkSpecializationMapEntry ui_entries[] = {
			{ .constantID = 0, .offset = 0, .size = sizeof(uint32_t) },
			{ .constantID = 1, .offset = sizeof(uint32_t), .size = sizeof(uint32_t) },
		};
		VkSpecializationInfo si_layer = { .mapEntryCount = 2, .pMapEntries = ui_entries, .dataSize = sizeof(spec_layer), .pData = spec_layer };
		VkSpecializationInfo si_composite = { .mapEntryCount = 2, .pMapEntries = ui_entries, .dataSize = sizeof(spec_composite), .pData = spec_composite };
		VkPipelineShaderStageCreateInfo shader_info_layer[] = {
			SHADER_STAGE_SPEC(QVK_MOD_STRETCH_PIC_VERT, VK_SHADER_STAGE_VERTEX_BIT, &si_layer),
			SHADER_STAGE_SPEC(QVK_MOD_STRETCH_PIC_FRAG, VK_SHADER_STAGE_FRAGMENT_BIT, &si_layer)
		};
		VkPipelineShaderStageCreateInfo shader_info_composite[] = {
			SHADER_STAGE_SPEC(QVK_MOD_STRETCH_PIC_VERT, VK_SHADER_STAGE_VERTEX_BIT, &si_composite),
			SHADER_STAGE_SPEC(QVK_MOD_STRETCH_PIC_FRAG, VK_SHADER_STAGE_FRAGMENT_BIT, &si_composite)
		};
		pipeline_info.layout = pipeline_layout_stretch_pic;

		pipeline_info.pStages = shader_info_composite;
		pipeline_info.renderPass = render_pass_stretch_pic;
		_VK(vkCreateGraphicsPipelines(qvk.device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline_ui_composite));
		ATTACH_LABEL_VARIABLE(pipeline_ui_composite, PIPELINE);

		color_blend_attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
		color_blend_attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		pipeline_info.pStages = shader_info_layer;
		pipeline_info.renderPass = render_pass_ui_layer;
		_VK(vkCreateGraphicsPipelines(qvk.device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline_ui_layer));
		ATTACH_LABEL_VARIABLE(pipeline_ui_layer, PIPELINE);

		/* R_2D_DST_COLOR (etl_2d_stages): GL_DST_COLOR GL_ONE, [0] over the picture,
		   [1] into UI_NUMBERS (its alpha, the share of the picture left, scaled by
		   1 + the pic's grey too); SDR only */
		if (!qvk.surf_is_hdr) {
			static const uint32_t spec_dst[2][3] = { { 0, 0, 1 }, { 0, 1, 1 } };
			static const VkSpecializationMapEntry dst_entries[] = {
				{ .constantID = 0, .offset = 0, .size = sizeof(uint32_t) },
				{ .constantID = 1, .offset = sizeof(uint32_t), .size = sizeof(uint32_t) },
				{ .constantID = 2, .offset = 2 * sizeof(uint32_t), .size = sizeof(uint32_t) },
			};
			for (int i = 0; i < LENGTH(pipeline_dst_color); i++) {
				VkSpecializationInfo si_dst = { .mapEntryCount = LENGTH(dst_entries), .pMapEntries = dst_entries,
				                                .dataSize = sizeof(spec_dst[i]), .pData = spec_dst[i] };
				VkPipelineShaderStageCreateInfo shader_info_dst[] = {
					SHADER_STAGE_SPEC(QVK_MOD_STRETCH_PIC_VERT, VK_SHADER_STAGE_VERTEX_BIT, &si_dst),
					SHADER_STAGE_SPEC(QVK_MOD_STRETCH_PIC_FRAG, VK_SHADER_STAGE_FRAGMENT_BIT, &si_dst)
				};
				color_blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR;
				color_blend_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
				color_blend_attachment.srcAlphaBlendFactor = i ? VK_BLEND_FACTOR_DST_ALPHA : VK_BLEND_FACTOR_ZERO;
				color_blend_attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
				pipeline_info.pStages = shader_info_dst;
				pipeline_info.renderPass = i ? render_pass_ui_layer : render_pass_stretch_pic;
				_VK(vkCreateGraphicsPipelines(qvk.device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline_dst_color[i]));
				ATTACH_LABEL_VARIABLE(pipeline_dst_color[i], PIPELINE);
			}
		}

		VkImageView layer_view = qvk.images_views[VKPT_IMG_UI_NUMBERS];
		VkFramebufferCreateInfo layer_fb_info = {
			.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
			.renderPass      = render_pass_ui_layer,
			.attachmentCount = 1,
			.pAttachments    = &layer_view,
			.width           = vkpt_draw_get_extent().width,
			.height          = vkpt_draw_get_extent().height,
			.layers          = 1,
		};
		_VK(vkCreateFramebuffer(qvk.device, &layer_fb_info, NULL, &framebuffer_ui_layer));
		ATTACH_LABEL_VARIABLE(framebuffer_ui_layer, FRAMEBUFFER);
	}

	framebuffer_stretch_pic = malloc(qvk.num_swap_chain_images * sizeof(*framebuffer_stretch_pic));
	for(int i = 0; i < qvk.num_swap_chain_images; i++) {
		VkImageView attachments[] = {
			qvk.swap_chain_image_views[i]
		};

		VkFramebufferCreateInfo fb_create_info = {
			.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
			.renderPass      = render_pass_stretch_pic,
			.attachmentCount = 1,
			.pAttachments    = attachments,
			.width           = vkpt_draw_get_extent().width,
			.height          = vkpt_draw_get_extent().height,
			.layers          = 1,
		};

		_VK(vkCreateFramebuffer(qvk.device, &fb_create_info, NULL, framebuffer_stretch_pic + i));
		ATTACH_LABEL_VARIABLE(framebuffer_stretch_pic[i], FRAMEBUFFER);
	}

	return VK_SUCCESS;
}

VkResult
vkpt_draw_clear_stretch_pics()
{
	num_stretch_pics = 0;
	num_dst_color_pics = 0;
	game_2d_end = -1;
	draw_numbers_queued = false;
	final_blit_count = 0;
	return VK_SUCCESS;
}

const void *
vkpt_draw_stretch_pic_queue(int *count, size_t *record_size, int *max_count)
{
	*count = num_stretch_pics;
	*record_size = sizeof(StretchPic_t);
	*max_count = MAX_STRETCH_PICS;
	return stretch_pic_queue;
}

/* The queue's pics first .. first + count - 1 with the pipeline bound for them,
   each R_2D_DST_COLOR one (dst_color_pics) with dst instead - skipped when there
   is none - and the plain pipeline bound again after it. */
static void
draw_stretch_pic_runs(VkCommandBuffer cmd_buf, int first, int count, VkPipeline plain, VkPipeline dst)
{
	int at = first;
	const int end = first + count;
	for (int k = 0; k < num_dst_color_pics && at < end; k++) {
		const int i = dst_color_pics[k];
		if (i < at || i >= end)
			continue;
		if (i > at)
			vkCmdDraw(cmd_buf, 4, i - at, 0, at);
		if (dst) {
			vkCmdBindPipeline(cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS, dst);
			vkCmdDraw(cmd_buf, 4, 1, 0, i);
			vkCmdBindPipeline(cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS, plain);
		}
		at = i + 1;
	}
	if (end > at)
		vkCmdDraw(cmd_buf, 4, end - at, 0, at);
}

static VkResult
draw_stretch_pics_into_current_image(VkCommandBuffer cmd_buf, bool keep_queue)
{
	if (num_stretch_pics == 0) {
		if (!keep_queue)
			final_blit_count = 0;
		return VK_SUCCESS;
	}

	BufferResource_t *buf_spq = buf_stretch_pic_queue + qvk.current_frame_index;
	StretchPic_t *spq_dev = (StretchPic_t *) buffer_map(buf_spq);
	memcpy(spq_dev, stretch_pic_queue, sizeof(StretchPic_t) * num_stretch_pics);
	buffer_unmap(buf_spq);
	spq_dev = NULL;

	/* R_2D_ADD_NUMBERS: the 3D view under the 2D layer, if this frame blitted
	   exactly one that stretch_pic.frag can read. Frame generation draws the
	   layer over several blits from one UBO, so it reads none (added in light). */
	int numbers_source = (draw_numbers_queued && final_blit_count == 1 && !qvk.surf_is_hdr && !crt_enabled())
		? final_blit_last_source : -1;

	/* etl_2d_gamma_order: on an SDR screen without the CRT, over one picture the
	   layer can read (or none: nothing under the 2D), and not over frame generation's
	   several */
	/* Only the game's own 2D (game_2d_end): Quake II RTX's menu and console are not
	   Enemy Territory's and were never under its gamma - put there, the ESC menu came
	   out brighter than it is drawn everywhere else (review_day/fixes/combo). */
	const int layer_count = min(game_2d_end, num_stretch_pics);
	const bool ui_layer = cvar_etl_2d_gamma_order && cvar_etl_2d_gamma_order->integer > 0
		&& layer_count > 0 && pipeline_ui_layer && framebuffer_ui_layer && !qvk.surf_is_hdr && !crt_enabled()
		&& (final_blit_count == 0 || (final_blit_count == 1 && final_blit_last_source >= 0));
	if (ui_layer)
		numbers_source = final_blit_count == 1 ? final_blit_last_source : -1;

	BufferResource_t *ubo_res = buf_ubo + qvk.current_frame_index;
	StretchPic_UBO_t *ubo = (StretchPic_UBO_t *) buffer_map(ubo_res);
	vkpt_draw_ui_hdr_params(&ubo->ui_hdr_nits, &ubo->tm_hdr_saturation_scale, &ubo->ui_hdr_video_gamma);
	ubo->ui_hdr_gamma = vkpt_draw_ui_hdr_gamma();
	ubo->numbers_source = numbers_source;
	ubo->numbers_src_width = (int32_t)final_blit_last_extent.width;
	ubo->numbers_src_height = (int32_t)final_blit_last_extent.height;
	ubo->numbers_out_width = (int32_t)qvk.extent_unscaled.width;
	ubo->numbers_out_height = (int32_t)qvk.extent_unscaled.height;
	ubo->numbers_gamma = draw_numbers_gamma();
	ubo->layer_gamma = draw_layer_gamma();
	buffer_unmap(ubo_res);
	ubo = NULL;

	VkImageSubresourceRange numbers_range = {
		.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
		.levelCount = 1,
		.layerCount = 1
	};
	// the view was last read by the blit (or written by a shader): sampled here
	if (numbers_source >= 0) {
		IMAGE_BARRIER(cmd_buf,
			.image = qvk.images[final_blit_sources[numbers_source]],
			.subresourceRange = numbers_range,
			.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT,
			.dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
			.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
			.newLayout = VK_IMAGE_LAYOUT_GENERAL
		);
	}

	VkRenderPassBeginInfo render_pass_info = {
		.sType             = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
		.renderPass        = render_pass_stretch_pic,
		.framebuffer       = framebuffer_stretch_pic[qvk.current_swap_chain_image_index],
		.renderArea.offset = { 0, 0 },
		.renderArea.extent = vkpt_draw_get_extent()
	};

	VkDescriptorSet desc_sets[] = {
		desc_set_sbo[qvk.current_frame_index],
		qvk_get_current_desc_set_textures(),
		desc_set_ubo[qvk.current_frame_index],
	};

	if (ui_layer) {
		/* the frame's 2D into UI_NUMBERS in the screen's numbers, then laid over
		   the picture under the screen's gamma (etl_2d_gamma_order) */
		VkImageSubresourceRange layer_range = numbers_range;
		IMAGE_BARRIER(cmd_buf,
			.image = qvk.images[VKPT_IMG_UI_NUMBERS],
			.subresourceRange = layer_range,
			.srcAccessMask = VK_ACCESS_SHADER_READ_BIT,
			.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
			.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
			.newLayout = VK_IMAGE_LAYOUT_GENERAL
		);
		const VkClearValue nothing = { .color = { .float32 = { 0.f, 0.f, 0.f, 1.f } } };
		VkRenderPassBeginInfo layer_pass_info = {
			.sType             = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
			.renderPass        = render_pass_ui_layer,
			.framebuffer       = framebuffer_ui_layer,
			.renderArea.offset = { 0, 0 },
			.renderArea.extent = vkpt_draw_get_extent(),
			.clearValueCount   = 1,
			.pClearValues      = &nothing
		};
		vkCmdBeginRenderPass(cmd_buf, &layer_pass_info, VK_SUBPASS_CONTENTS_INLINE);
		vkCmdBindDescriptorSets(cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS,
				pipeline_layout_stretch_pic, 0, LENGTH(desc_sets), desc_sets, 0, 0);
		vkCmdBindPipeline(cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_ui_layer);
		draw_stretch_pic_runs(cmd_buf, 0, layer_count, pipeline_ui_layer, pipeline_dst_color[1]);
		vkCmdEndRenderPass(cmd_buf);

		IMAGE_BARRIER(cmd_buf,
			.image = qvk.images[VKPT_IMG_UI_NUMBERS],
			.subresourceRange = layer_range,
			.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
			.dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
			.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
			.newLayout = VK_IMAGE_LAYOUT_GENERAL
		);

		vkCmdBeginRenderPass(cmd_buf, &render_pass_info, VK_SUBPASS_CONTENTS_INLINE);
		vkCmdBindDescriptorSets(cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS,
				pipeline_layout_stretch_pic, 0, LENGTH(desc_sets), desc_sets, 0, 0);
		vkCmdBindPipeline(cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_ui_composite);
		vkCmdDraw(cmd_buf, 4, 1, 0, 0);
		// the engine's own 2D after the game's, over it as always
		if (num_stretch_pics > layer_count) {
			vkCmdBindPipeline(cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_stretch_pic[STRETCH_PIC_SDR]);
			draw_stretch_pic_runs(cmd_buf, layer_count, num_stretch_pics - layer_count,
			                      pipeline_stretch_pic[STRETCH_PIC_SDR], pipeline_dst_color[0]);
		}
		vkCmdEndRenderPass(cmd_buf);
	} else {
		vkCmdBeginRenderPass(cmd_buf, &render_pass_info, VK_SUBPASS_CONTENTS_INLINE);
		vkCmdBindDescriptorSets(cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS,
				pipeline_layout_stretch_pic, 0, LENGTH(desc_sets), desc_sets, 0, 0);
		const VkPipeline plain = pipeline_stretch_pic[qvk.surf_is_hdr ? STRETCH_PIC_HDR : STRETCH_PIC_SDR];
		vkCmdBindPipeline(cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS, plain);
		draw_stretch_pic_runs(cmd_buf, 0, num_stretch_pics, plain, qvk.surf_is_hdr ? VK_NULL_HANDLE : pipeline_dst_color[0]);
		vkCmdEndRenderPass(cmd_buf);
	}

	// whatever writes the view next waits for that read
	if (numbers_source >= 0) {
		IMAGE_BARRIER(cmd_buf,
			.image = qvk.images[final_blit_sources[numbers_source]],
			.subresourceRange = numbers_range,
			.srcAccessMask = VK_ACCESS_SHADER_READ_BIT,
			.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
			.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
			.newLayout = VK_IMAGE_LAYOUT_GENERAL
		);
	}

	if (!keep_queue) {
		num_stretch_pics = 0;
		num_dst_color_pics = 0;
		game_2d_end = -1;
		draw_numbers_queued = false;
		final_blit_count = 0;
	}
	return VK_SUCCESS;
}

VkResult
vkpt_draw_submit_stretch_pics(VkCommandBuffer cmd_buf)
{
	return draw_stretch_pics_into_current_image(cmd_buf, false);
}

VkResult
vkpt_draw_submit_stretch_pics_keep(VkCommandBuffer cmd_buf)
{
	return draw_stretch_pics_into_current_image(cmd_buf, true);
}

/* The CRT's low-resolution signal: crt_downsample.comp averages the source
   down to the grid, in VKPT_IMG_MOTION_BLUR, for crt.frag to read. */
static void
crt_downsample(VkCommandBuffer cmd_buf, const FinalBlit_PushConstants_t *push)
{
	const VkImageSubresourceRange subresource_range = {
		.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
		.baseMipLevel = 0,
		.levelCount = 1,
		.baseArrayLayer = 0,
		.layerCount = 1
	};

	/* The scratch image's last users this frame - motion blur's and
	   chromatic aberration's copies, DLSS 5, or the previous presented
	   frame's crt.frag - finish before the grid overwrites it. */
	IMAGE_BARRIER(cmd_buf,
		.image = qvk.images[VKPT_IMG_MOTION_BLUR],
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT
		               | VK_ACCESS_TRANSFER_READ_BIT,
		.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
		.newLayout = VK_IMAGE_LAYOUT_GENERAL
	);

	VkDescriptorSet desc_sets[] = {
		qvk.desc_set_ubo,
		qvk_get_current_desc_set_textures()
	};

	vkCmdBindPipeline(cmd_buf, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_crt_downsample);
	vkCmdBindDescriptorSets(cmd_buf, VK_PIPELINE_BIND_POINT_COMPUTE,
		pipeline_layout_crt_downsample, 0, LENGTH(desc_sets), desc_sets, 0, 0);
	vkCmdPushConstants(cmd_buf, pipeline_layout_crt_downsample, VK_SHADER_STAGE_COMPUTE_BIT,
		0, sizeof(*push), push);
	vkCmdDispatch(cmd_buf,
		(push->crt_grid_width  + 7) / 8,
		(push->crt_grid_height + 7) / 8,
		1);

	IMAGE_BARRIER(cmd_buf,
		.image = qvk.images[VKPT_IMG_MOTION_BLUR],
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
		.newLayout = VK_IMAGE_LAYOUT_GENERAL
	);
}

/* vkpt_final_blit_simple with film grain and/or the CRT filter: into the
   current swapchain image, drawn by film_grain.frag or crt.frag instead of
   vkCmdBlitImage. Leaves the swapchain image in PRESENT_SRC_KHR and the
   source in GENERAL, as the plain blit does. */
static VkResult
final_blit_effects(VkCommandBuffer cmd_buf, VkImage image, int source, VkExtent2D extent)
{
	VkImageSubresourceRange subresource_range = {
		.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
		.baseMipLevel = 0,
		.levelCount = 1,
		.baseArrayLayer = 0,
		.layerCount = 1
	};

	/* The source was last written by a shader (resolve, tone mapping, DLSS-G)
	   or by a copy (motion blur, chromatic aberration). */
	IMAGE_BARRIER(cmd_buf,
		.image = image,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
		.newLayout = VK_IMAGE_LAYOUT_GENERAL
	);

	FinalBlit_PushConstants_t push = final_blit_params();
	push.source     = source;
	push.src_width  = (int32_t)extent.width;
	push.src_height = (int32_t)extent.height;

	if (push.crt_mode == CRT_SHADER_GRID)
		crt_downsample(cmd_buf, &push);

	VkRenderPassBeginInfo render_pass_info = {
		.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
		.renderPass = render_pass_stretch_pic,
		.framebuffer = framebuffer_stretch_pic[qvk.current_swap_chain_image_index],
		.renderArea.offset = { 0, 0 },
		.renderArea.extent = vkpt_draw_get_extent()
	};

	VkDescriptorSet desc_sets[] = {
		qvk.desc_set_ubo,
		qvk_get_current_desc_set_textures()
	};

	vkCmdBeginRenderPass(cmd_buf, &render_pass_info, VK_SUBPASS_CONTENTS_INLINE);
	vkCmdBindDescriptorSets(cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS,
		pipeline_layout_final_blit, 0, LENGTH(desc_sets), desc_sets, 0, 0);
	vkCmdBindPipeline(cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS,
		push.crt_mode != CRT_SHADER_OFF ? pipeline_crt : pipeline_film_grain);
	vkCmdPushConstants(cmd_buf, pipeline_layout_final_blit, VK_SHADER_STAGE_FRAGMENT_BIT,
		0, sizeof(push), &push);
	vkCmdDraw(cmd_buf, 4, 1, 0, 0);
	vkCmdEndRenderPass(cmd_buf);

	/* The HUD pass loads what this one stored. */
	IMAGE_BARRIER(cmd_buf,
		.image = qvk.swap_chain_images[qvk.current_swap_chain_image_index],
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
		.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR
	);

	/* Whatever writes the source next waits for this read. */
	IMAGE_BARRIER(cmd_buf,
		.image = image,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_SHADER_READ_BIT,
		.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
		.newLayout = VK_IMAGE_LAYOUT_GENERAL
	);

	return VK_SUCCESS;
}

VkResult
vkpt_final_blit_simple(VkCommandBuffer cmd_buf, VkImage image, VkExtent2D extent)
{
	note_final_blit(image, extent);

	/* Every presented frame passes through here - the real one and each
	   generated one - so this is the one place grain and the CRT need
	   adding. */
	if (film_grain_enabled() || crt_enabled()) {
		for (int i = 0; i < LENGTH(final_blit_sources); i++) {
			if (qvk.images[final_blit_sources[i]] == image)
				return final_blit_effects(cmd_buf, image, i, extent);
		}
	}

	VkImageSubresourceRange subresource_range = {
		.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
		.baseMipLevel = 0,
		.levelCount = 1,
		.baseArrayLayer = 0,
		.layerCount = 1
	};

	IMAGE_BARRIER(cmd_buf,
		.image = qvk.swap_chain_images[qvk.current_swap_chain_image_index],
		.subresourceRange = subresource_range,
		.srcAccessMask = 0,
		.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
		.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
	);

	IMAGE_BARRIER(cmd_buf,
		.image = image,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
		.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
	);

	VkOffset3D blit_size = {
		.x = extent.width,
		.y = extent.height,
		.z = 1
	};

	
	VkOffset3D blit_size_unscaled = {
		.x = qvk.extent_unscaled.width,.y = qvk.extent_unscaled.height,.z = 1
	};
	VkImageBlit img_blit = {
		.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
		.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
		.srcOffsets = { [1] = blit_size },
		.dstOffsets = { [1] = blit_size_unscaled },
	};
	vkCmdBlitImage(cmd_buf,
		image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		qvk.swap_chain_images[qvk.current_swap_chain_image_index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		1, &img_blit, VK_FILTER_NEAREST);

	IMAGE_BARRIER(cmd_buf,
		.image = qvk.swap_chain_images[qvk.current_swap_chain_image_index],
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask = 0,
		.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR
	);

	IMAGE_BARRIER(cmd_buf,
		.image = image,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
		.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		.newLayout = VK_IMAGE_LAYOUT_GENERAL
	);

	return VK_SUCCESS;
}


VkResult
vkpt_final_blit_simpleDLSS(VkCommandBuffer cmd_buf, VkImage image, VkExtent2D extent)
{
	VkImageSubresourceRange subresource_range = {
		.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
		.baseMipLevel = 0,
		.levelCount = 1,
		.baseArrayLayer = 0,
		.layerCount = 1
	};

	IMAGE_BARRIER(cmd_buf,
		.image = qvk.swap_chain_images[qvk.current_swap_chain_image_index],
		.subresourceRange = subresource_range,
		.srcAccessMask = 0,
		.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
		.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
	);

	IMAGE_BARRIER(cmd_buf,
		.image = image,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
		.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
	);


	VkOffset3D blit_size = {
		.x = qvk.extent_unscaled.width,
		.y = qvk.extent_unscaled.height,
		.z = 1
	};


	VkOffset3D blit_size_unscaled = {
		.x = qvk.extent_unscaled.width,.y = qvk.extent_unscaled.height,.z = 1
	};
	VkImageBlit img_blit = {
		.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
		.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
		.srcOffsets = { [1] = blit_size },
		.dstOffsets = { [1] = blit_size_unscaled },
	};
	vkCmdBlitImage(cmd_buf,
		image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		qvk.swap_chain_images[qvk.current_swap_chain_image_index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		1, &img_blit, VK_FILTER_NEAREST);

	IMAGE_BARRIER(cmd_buf,
		.image = qvk.swap_chain_images[qvk.current_swap_chain_image_index],
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask = 0,
		.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR
	);

	IMAGE_BARRIER(cmd_buf,
		.image = image,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
		.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		.newLayout = VK_IMAGE_LAYOUT_GENERAL
	);

	return VK_SUCCESS;
}


VkResult
vkpt_final_blit_filtered(VkCommandBuffer cmd_buf)
{
	// (resampled by Lanczos: a pic added in numbers reads the texel under it)
	note_final_blit(qvk.images[VKPT_IMG_TAA_OUTPUT], qvk.extent_taa_output);

	/* The CRT does its own resampling, so it takes the frame as it is; this
	   path only runs without DLSS, so that is TAA_OUTPUT. */
	if (crt_enabled())
		return final_blit_effects(cmd_buf, qvk.images[VKPT_IMG_TAA_OUTPUT],
			0 /* final_blit_sources[0] */, qvk.extent_taa_output);

	VkRenderPassBeginInfo render_pass_info = {
		.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
		.renderPass = render_pass_stretch_pic,
		.framebuffer = framebuffer_stretch_pic[qvk.current_swap_chain_image_index],
		.renderArea.offset = { 0, 0 },
		.renderArea.extent = vkpt_draw_get_extent()
	};

	VkDescriptorSet desc_sets[] = {
		qvk.desc_set_ubo,
		qvk_get_current_desc_set_textures()
	};

	/* Grain is added in final_blit_lanczos.frag on this path; intensity is 0
	   when it is off. */
	FinalBlit_PushConstants_t push = final_blit_params();

	vkCmdBeginRenderPass(cmd_buf, &render_pass_info, VK_SUBPASS_CONTENTS_INLINE);
	vkCmdBindDescriptorSets(cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS,
		pipeline_layout_final_blit, 0, LENGTH(desc_sets), desc_sets, 0, 0);
	vkCmdBindPipeline(cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_final_blit);
	vkCmdPushConstants(cmd_buf, pipeline_layout_final_blit, VK_SHADER_STAGE_FRAGMENT_BIT,
		0, sizeof(push), &push);
	vkCmdDraw(cmd_buf, 4, 1, 0, 0);
	vkCmdEndRenderPass(cmd_buf);

	return VK_SUCCESS;
}

// the 2D queued so far this frame is the game's own (game_2d_end, etl_2d_gamma_order)
void R_End2DGameLayer_RTX(void)
{
	game_2d_end = num_stretch_pics;
}

void R_SetClipRect_RTX(const clipRect_t *clip) 
{ 
	if (clip)
	{
		clip_enable = true;
		clip_rect = *clip;
	}
	else
	{
		clip_enable = false;
	}
}

void
R_ClearColor_RTX(void)
{
	draw.colors[0].u32 = U32_WHITE;
	draw.colors[1].u32 = U32_WHITE;
}

void
R_SetAlpha_RTX(float alpha)
{
    alpha = powf(fabsf(alpha), 0.4545f); // un-sRGB the alpha
	draw.colors[0].u8[3] = draw.colors[1].u8[3] = alpha * 255;
}

void
R_SetAlphaScale_RTX(float alpha)
{
	draw.alpha_scale = alpha;
}

void
R_SetColor_RTX(uint32_t color)
{
	draw.colors[0].u32   = color;
	draw.colors[1].u8[3] = draw.colors[0].u8[3];
}

void
R_LightPoint_RTX(const vec3_t origin, vec3_t light)
{
	VectorSet(light, 1, 1, 1);
}

void
R_SetScale_RTX(float scale)
{
	draw.scale = scale;
}

static drawStatic_t draw_saved;
static bool clip_enable_saved;

void
vkpt_draw_push_state(float scale)
{
	draw_saved = draw;
	clip_enable_saved = clip_enable;

	clip_enable = false;
	draw.scale = scale;
	draw.alpha_scale = 1.f;
	R_ClearColor_RTX();
}

void
vkpt_draw_pop_state(void)
{
	draw = draw_saved;
	clip_enable = clip_enable_saved;
}

void
R_DrawStretchPic_RTX(int x, int y, int w, int h, qhandle_t pic)
{
	enqueue_stretch_pic(
		x,    y,    w,    h,
		0.0f, 0.0f, 1.0f, 1.0f,
		draw.colors[0].u32, pic);
}

/* R_DrawStretchPic with the image's alpha ignored, its colour as stored - the way
   'mat print' shows a material's maps (MAT_DrawPreview): an albedo whose alpha is
   a cutout, or zero everywhere, would otherwise draw as holes. */
void
vkpt_draw_stretch_pic_opaque(int x, int y, int w, int h, qhandle_t pic)
{
	int before = num_stretch_pics;
	R_DrawStretchPic_RTX(x, y, w, h, pic);
	if (num_stretch_pics > before && stretch_pic_queue[before].tex_handle != (uint32_t)TEXNUM_WHITE)
		stretch_pic_queue[before].tex_handle |= STRETCH_PIC_FLAG_OPAQUE;
}

/* Part of an image (s1,t1)-(s2,t2), for 'mat author's map view (mat_author.c):
   nearest = each texel a sharp square, red_grey = its red channel as grey, the
   way the path tracer reads a roughness or metallic map, opaque = the image's
   alpha ignored (the draw colour's alpha still blends it: R_SetColor). */
void
vkpt_draw_stretch_subpic_flags(float x, float y, float w, float h,
	float s1, float t1, float s2, float t2, qhandle_t pic, bool nearest, bool red_grey, bool opaque)
{
	int before = num_stretch_pics;
	enqueue_stretch_pic(x, y, w, h, s1, t1, s2, t2, draw.colors[0].u32, pic);
	if (num_stretch_pics > before && stretch_pic_queue[before].tex_handle != (uint32_t)TEXNUM_WHITE)
	{
		if (opaque)
			stretch_pic_queue[before].tex_handle |= STRETCH_PIC_FLAG_OPAQUE;
		if (nearest)
			stretch_pic_queue[before].tex_handle |= STRETCH_PIC_FLAG_NEAREST;
		if (red_grey)
			stretch_pic_queue[before].tex_handle |= STRETCH_PIC_FLAG_RED_GREY;
	}
}

/* 'mat author's map view with the base texture under the map: one opaque quad,
   the map (pic) over the base at (alpha), both over the same (s1,t1)-(s2,t2).

   The two used to be drawn as two quads, the map blended over the base by the
   draw colour's alpha. That mixes LIGHT - and with vid_hdr after the UI is
   scaled to ui_hdr_nits - so a Quake 1 base, most of it below 10% linear,
   added about 2 nits to a grey map's 120: "a problem seeing the base texture
   under the map preview" (Matt, 11-21, textures/q1/m5_5 under an 82% metal map).
   The vertex shader also raises the colour's alpha to the 2.4th power, so the
   panel's 60% drew the map at 29%. stretch_pic.frag now mixes the two itself,
   in sRGB-encoded values - the way an image editor's layer opacity reads - so
   (alpha) is exactly the panel's number and a dark base shows through.
   The image's alpha is ignored for both, as the map view's 'opaque' does.

   (glow), DRAW_GLOW_* (vkpt.h): the emissive map's view instead - the base as
   bright as (pic) makes it glow, a purple veil (alpha) strong over what does
   not glow at all (stretch_pic.frag). */
void
vkpt_draw_stretch_subpic_layer(float x, float y, float w, float h,
	float s1, float t1, float s2, float t2, qhandle_t pic, qhandle_t base, float alpha, bool nearest, bool red_grey,
	int glow)
{
	int before = num_stretch_pics;
	if (pic == (qhandle_t)TEXNUM_WHITE || base == (qhandle_t)TEXNUM_WHITE || (uint32_t)base > 0xffffu)
		return;
	// the colour: the base's handle in the low 16 bits, the opacity in the next 8, the glow
	// view in the next 2 (stretch_pic.vert)
	const float opacity = alpha < 0.f ? 0.f : alpha > 1.f ? 1.f : alpha;
	const uint32_t packed = ((uint32_t)base & 0xffffu) | ((uint32_t)(opacity * 255.f + 0.5f) << 16)
		| (((uint32_t)glow & 3u) << 24);
	enqueue_stretch_pic(x, y, w, h, s1, t1, s2, t2, packed, pic);
	if (num_stretch_pics > before)
	{
		stretch_pic_queue[before].tex_handle |= STRETCH_PIC_FLAG_LAYER | STRETCH_PIC_FLAG_OPAQUE;
		if (nearest)
			stretch_pic_queue[before].tex_handle |= STRETCH_PIC_FLAG_NEAREST;
		if (red_grey)
			stretch_pic_queue[before].tex_handle |= STRETCH_PIC_FLAG_RED_GREY;
	}
}

// A pic w x h centred on (cx, cy), turned clockwise by `angle` radians. The
// queue works in normalized device coordinates, which stretch x and y by
// different amounts, so the turn is done here in pixels and handed over as the
// quad's two edge vectors. The clip rect is not applied to these.
void
R_DrawRotatedPic_RTX(float cx, float cy, float w, float h, float angle, qhandle_t pic)
{
	float c = cosf(angle), s = sinf(angle);
	float ux = w * c, uy = w * s;      // along the pic's width
	float vx = -h * s, vy = h * c;     // down its height
	float width = r_config.width * draw.scale;
	float height = r_config.height * draw.scale;
	bool clip = clip_enable;
	StretchPic_t *sp;

	if (draw.alpha_scale == 0.f || num_stretch_pics == MAX_STRETCH_PICS)
		return;

	clip_enable = false;
	enqueue_stretch_pic(cx - (ux + vx) * 0.5f, cy - (uy + vy) * 0.5f, 0.0f, 0.0f,
		0.0f, 0.0f, 1.0f, 1.0f, draw.colors[0].u32, pic);
	clip_enable = clip;

	sp = stretch_pic_queue + num_stretch_pics - 1;
	sp->w = 2.0f * ux / width;
	sp->skew_y = 2.0f * uy / height;
	sp->skew_x = 2.0f * vx / width;
	sp->h = 2.0f * vy / height;
}

void
R_DrawStretchSubPic_RTX(float x, float y, float w, float h,
	float s1, float t1, float s2, float t2, qhandle_t pic)
{
	enqueue_stretch_pic(x, y, w, h, s1, t1, s2, t2, draw.colors[0].u32, pic);
}

/*
=============================================================================

MODELS IN THE 2D LAYER (R_DrawModel2D)

Quake III's HUD drew its icons - the head, the ammo box, the armor - as models,
each in a little scene of its own over the view (cg_draw.c CG_Draw3DModel,
cg_draw3dIcons 1). The path tracer renders one scene a frame, and a second
R_RenderFrame replaces the first rather than drawing over it. So the model is
transformed, lit and sorted here on the CPU, and its triangles go in the 2D
queue as textured triangles (STRETCH_PIC_FLAG_TRIANGLE): over the gun, as Quake
III's were, and drawn by the D3D12 renderer from the same queue. A few hundred
triangles a frame, painter's order, no depth buffer.

=============================================================================
*/

#define MODEL2D_MAX_TRIS    4096
#define MODEL2D_MAX_VERTS   8192

typedef struct {
	float       x[3], y[3];     // the 2D layer's units, as a pic's
	float       s[3], t[3];
	uint32_t    color[3];
	uint32_t    tex_handle;
	float       depth;          // how far ahead of the icon's camera
	float       iz[3];          // 1 / the corners' depth (R_DrawModelScene2D's visibility)
} model2d_tri_t;

static model2d_tri_t    model2d_tris[MODEL2D_MAX_TRIS];
static int              model2d_order[MODEL2D_MAX_TRIS];
static vec3_t           model2d_pos[MODEL2D_MAX_VERTS];     // the icon's camera space
static vec3_t           model2d_norm[MODEL2D_MAX_VERTS];
static float            model2d_sx[MODEL2D_MAX_VERTS], model2d_sy[MODEL2D_MAX_VERTS];
static uint32_t         model2d_color[MODEL2D_MAX_VERTS];

static inline int model2d_clip(int a, int lo, int hi)          { return a < lo ? lo : a > hi ? hi : a; }
static inline float model2d_clipf(float a, float lo, float hi)  { return a < lo ? lo : a > hi ? hi : a; }

// the farthest first
static int model2d_cmp(const void *a, const void *b)
{
	const float da = model2d_tris[*(const int *)a].depth;
	const float db = model2d_tris[*(const int *)b].depth;
	return (da < db) - (da > db);
}

/* One triangle into the queue: corners (0,1), (0,0) and (1,1) of a skewed quad
   (stretch_pic.vert folds the fourth onto the third), the texture skewed with it.
   Turned to the winding an upright pic has - the Vulkan pipeline culls the other. */
static void enqueue_triangle(const model2d_tri_t *tri)
{
	int a = 0, b = 1, c = 2;
	const float cross = (tri->x[1] - tri->x[0]) * (tri->y[2] - tri->y[0])
	                  - (tri->y[1] - tri->y[0]) * (tri->x[2] - tri->x[0]);
	if (cross == 0.f || num_stretch_pics >= MAX_STRETCH_PICS)
		return;
	if (cross < 0.f) {
		b = 2;
		c = 1;
	}

	const float width = r_config.width * draw.scale;
	const float height = r_config.height * draw.scale;
	float nx[3], ny[3];
	for (int i = 0; i < 3; i++) {
		nx[i] = 2.0f * tri->x[i] / width - 1.0f;
		ny[i] = 2.0f * tri->y[i] / height - 1.0f;
	}

	StretchPic_t *sp = stretch_pic_queue + num_stretch_pics++;
	// corner (0,0) = b, (0,1) = a = b + edge 2, (1,1) = c = b + edge 1 + edge 2
	sp->x = nx[b];
	sp->y = ny[b];
	sp->w = nx[c] - nx[a];
	sp->skew_y = ny[c] - ny[a];
	sp->skew_x = nx[a] - nx[b];
	sp->h = ny[a] - ny[b];
	sp->s = tri->s[b];
	sp->t = tri->t[b];
	sp->w_s = tri->s[c] - tri->s[a];
	sp->uv_skew_t = tri->t[c] - tri->t[a];
	sp->uv_skew_s = tri->s[a] - tri->s[b];
	sp->h_t = tri->t[a] - tri->t[b];
	sp->color = tri->color[a];
	sp->color1 = tri->color[b];
	sp->color2 = tri->color[c];
	sp->tex_handle = tri->tex_handle;
}

/* A model's triangle cut to the 2D clip rectangle (R_SetClipRect), as GL1 cuts a
   scene to its viewport: Enemy Territory's HUD head (client etl.c etl_hud_models)
   is drawn in a view of its own, and its neck runs below that view's box over the
   HP text. The corners' texture coordinates and colours are cut with it; what is
   left goes in as a fan. Only while a clip rectangle is set. */
static void enqueue_triangle_clipped(const model2d_tri_t *tri)
{
	enum { MAXV = 9, NA = 8 };  // x y s t r g b a
	float poly[2][MAXV][NA];
	int n = 3, cur = 0;
	for (int k = 0; k < 3; k++) {
		color_t c;
		c.u32 = tri->color[k];
		poly[0][k][0] = tri->x[k];
		poly[0][k][1] = tri->y[k];
		poly[0][k][2] = tri->s[k];
		poly[0][k][3] = tri->t[k];
		for (int j = 0; j < 4; j++)
			poly[0][k][4 + j] = c.u8[j];
	}
	const float edge[4] = { clip_rect.left, clip_rect.right, clip_rect.top, clip_rect.bottom };
	for (int e = 0; e < 4 && n >= 3; e++) {
		const int axis = e >> 1;
		const float sign = (e & 1) ? -1.f : 1.f;  // inside: sign * (v - edge) >= 0
		int m = 0;
		for (int k = 0; k < n; k++) {
			const float *a = poly[cur][k], *b = poly[cur][(k + 1) % n];
			const float da = sign * (a[axis] - edge[e]), db = sign * (b[axis] - edge[e]);
			if (da >= 0.f && m < MAXV)
				memcpy(poly[cur ^ 1][m++], a, sizeof(float) * NA);
			if ((da >= 0.f) != (db >= 0.f) && m < MAXV) {
				const float f = da / (da - db);
				for (int j = 0; j < NA; j++)
					poly[cur ^ 1][m][j] = a[j] + (b[j] - a[j]) * f;
				m++;
			}
		}
		n = m;
		cur ^= 1;
	}
	for (int k = 1; k + 1 < n; k++) {
		model2d_tri_t t = *tri;
		const int idx[3] = { 0, k, k + 1 };
		for (int v = 0; v < 3; v++) {
			const float *p = poly[cur][idx[v]];
			color_t c;
			t.x[v] = p[0];
			t.y[v] = p[1];
			t.s[v] = p[2];
			t.t[v] = p[3];
			for (int j = 0; j < 4; j++)
				c.u8[j] = (uint8_t)model2d_clip((int)(p[4 + j] + 0.5f), 0, 255);
			t.color[v] = c.u32;
		}
		enqueue_triangle(&t);
	}
}

/* A TEXTURED TRIANGLE IN THE 2D LAYER (R_DrawTriangle2D; Enemy Territory's 2D,
   client/etl.c: its 2D polys, its turned pictures with part of their texture,
   its compass map cut round): corners in the 2D layer's units, as a pic's,
   their texture coordinates and colours (packed as R_SetColor's). Alpha
   blended (R_2D_ADDITIVE: added; R_2D_MULTIPLY: what is behind times its grey;
   R_2D_ADD_NUMBERS: added to the display numbers), not clipped. */
void R_DrawTriangle2D_RTX(const float xy[3][2], const float st[3][2], const uint32_t color[3], qhandle_t pic, int flags)
{
	model2d_tri_t tri;

	if (!pic || draw.alpha_scale == 0.f)
		return;
	for (int k = 0; k < 3; k++) {
		tri.x[k] = xy[k][0];
		tri.y[k] = xy[k][1];
		tri.s[k] = st[k][0];
		tri.t[k] = st[k][1];
		tri.color[k] = color[k];
	}
	if (flags & R_2D_ADD_NUMBERS) {
		tri.tex_handle = (uint32_t)pic | STRETCH_PIC_FLAG_TRIANGLE | STRETCH_PIC_FLAG_ADD_NUMBERS;
		draw_numbers_queued = true;
	} else {
		// both asked for was multiply (stretch_pic.frag tested it first) and stays so:
		// the two bits together now mean R_2D_ADD_NUMBERS
		tri.tex_handle = (uint32_t)pic | STRETCH_PIC_FLAG_TRIANGLE
		               | ((flags & R_2D_MULTIPLY) ? STRETCH_PIC_FLAG_MULTIPLY
		                  : (flags & R_2D_ADDITIVE) ? STRETCH_PIC_FLAG_ADDITIVE : 0);
	}
	// its picture's alpha ignored (etl_2d_stages: an opaque stage, a GL_ONE GL_ONE add)
	if (flags & R_2D_OPAQUE)
		tri.tex_handle |= STRETCH_PIC_FLAG_OPAQUE;
	tri.depth = 0;
	/* R_2D_DST_COLOR: drawn with a pipeline of its own (dst_color_pics); none
	   (HDR, D3D12) or no room left: not drawn */
	if (flags & R_2D_DST_COLOR) {
		if (!pipeline_dst_color[0] || num_dst_color_pics >= MAX_DST_COLOR_PICS)
			return;
		tri.tex_handle &= ~(STRETCH_PIC_FLAG_MULTIPLY | STRETCH_PIC_FLAG_ADDITIVE);
		const int before = num_stretch_pics;
		enqueue_triangle(&tri);
		if (num_stretch_pics > before)
			dst_color_pics[num_dst_color_pics++] = before;
		return;
	}
	enqueue_triangle(&tri);
}

// a mesh's skin for the entity, as main.c's get_mesh_skin_material picks it
static const pbr_material_t *model2d_material(const entity_t *ent, const model_t *model, const maliasmesh_t *mesh)
{
	if (ent->skin)
		return MAT_ForSkin(IMG_ForHandle(ent->skin));

	int skinnum = 0;
	const int wanted = ent->skinnum + model->skin_base;
	if (ent->skinnum >= 0 && wanted < q_countof(mesh->materials) && mesh->materials[wanted])
		skinnum = wanted;
	return mesh->materials[skinnum];
}

bool
R_ModelBounds_RTX(qhandle_t handle, vec3_t mins, vec3_t maxs)
{
	const model_t *model = MOD_ForHandle(handle);
	bool any = false;

	if (!model || model->type != MOD_ALIAS || !model->meshes || model->iqmData)
		return false;

	ClearBounds(mins, maxs);
	for (int m = 0; m < model->nummeshes; m++) {
		const maliasmesh_t *mesh = model->meshes + m;
		for (int v = 0; v < mesh->numverts; v++) {
			AddPointToBounds(mesh->positions[v], mins, maxs);
			any = true;
		}
	}
	return any;
}

/* One model's triangles, transformed, lit and culled, appended to model2d_tris
   from num_tris on; the new count. light: MODEL2D_LIGHT_Q3 (Quake III's light for a
   scene with no world) or MODEL2D_LIGHT_ET (Enemy Territory's, below). */
#define MODEL2D_LIGHT_Q3    0
#define MODEL2D_LIGHT_ET    1

static int
model2d_collect(float x, float y, float w, float h, float fov_x, float fov_y, const entity_t *ent,
                int light, int num_tris)
{
	const model_t *model = MOD_ForHandle(ent->model);
	if (!model || model->type != MOD_ALIAS || !model->meshes || model->iqmData || model->numframes < 1)
		return -1;

	const int frame = model2d_clip(ent->frame, 0, model->numframes - 1);
	const int oldframe = model2d_clip(ent->oldframe, 0, model->numframes - 1);
	const float back = (frame == oldframe) ? 0.f : model2d_clipf(ent->backlerp, 0.f, 1.f);
	const float front = 1.f - back;
	// the game's own axes, scale and squash in them, as create_entity_matrix
	// (refresh.h entity_t.has_axis); else angles and one scale
	const float scale = ent->has_axis ? 1.f : ent->scale ? ent->scale : 1.f;
	const float tan_x = tanf(DEG2RAD(model2d_clipf(fov_x, 1.f, 170.f)) * 0.5f);
	const float tan_y = tanf(DEG2RAD(model2d_clipf(fov_y, 1.f, 170.f)) * 0.5f);
	const float cx = x + w * 0.5f, cy = y + h * 0.5f;
	vec3_t axis[3];
	if (ent->has_axis) {
		VectorCopy(ent->axis[0], axis[0]);
		VectorCopy(ent->axis[1], axis[1]);
		VectorCopy(ent->axis[2], axis[2]);
	} else {
		AnglesToAxis(ent->angles, axis);
	}

	/* Quake III's light for a scene with no world (tr_light.c R_SetupEntityLighting):
	   ambient 150 + the minimum 32, directed 150, both at identityLight 0.5, from the
	   default sun (0.45, 0.3, 0.9) - here in the icon's camera space, as there - and
	   rgbGen lightingDiffuse. The 2D layer's colours stop at 1, so the lit side is 1
	   and the dark side keeps its share: 91 of 166.
	   ENEMY TERRITORY'S (MODEL2D_LIGHT_ET; etlegacy tr_light.c R_SetupEntityLighting
	   for RDF_NOWORLDMODEL, review_day/fixes/combo): ambient 64 64 96, + 32 with
	   RF_MINLIGHT (CG_DrawPlayerHead sets it), directed 255 232 224 from (-1, 1, 1.25)
	   - from the camera's side, up and to the left: the face lit; Quake III's sun
	   lit the head from behind, the face showed only its ambient (review: "the face
	   much darker than stock") - at identityLight 1 (GL1 windowed: no overbright
	   bits), and RB_CalcDiffuseColor's 64-step table: ambient + directed x
	   min(int(64 x n.l), 63) / 63, each channel at most 255. The direction is in the
	   view's space; ET's head views have the identity axis (AxisClear), so camera
	   space. */
	vec3_t sun = { 0.45f, 0.3f, 0.9f };
	float ambient_c[3] = { 91.f / 166.f, 91.f / 166.f, 91.f / 166.f }, directed_c[3] = { 75.f / 166.f, 75.f / 166.f, 75.f / 166.f };
	if (light == MODEL2D_LIGHT_ET) {
		const float minlight = (ent->flags & RF_MINLIGHT) ? 32.f : 0.f;
		VectorSet(sun, -1.f, 1.f, 1.25f);
		ambient_c[0] = min(64.f + minlight, 255.f) / 255.f;
		ambient_c[1] = min(64.f + minlight, 255.f) / 255.f;
		ambient_c[2] = min(96.f + minlight, 255.f) / 255.f;
		directed_c[0] = 255.f / 255.f;
		directed_c[1] = 232.f / 255.f;
		directed_c[2] = 224.f / 255.f;
	}
	VectorNormalize(sun);

	const color_t tint = draw.colors[0];
	float alpha = tint.u8[3] * draw.alpha_scale;
	alpha = model2d_clipf(alpha, 0.f, 255.f);

	for (int m = 0; m < model->nummeshes; m++) {
		const maliasmesh_t *mesh = model->meshes + m;
		const pbr_material_t *mat = model2d_material(ent, model, mesh);

		if (!mat || !mat->image_base || mesh->numverts > MODEL2D_MAX_VERTS)
			continue;
		// nothing drawn of it, or only light added over what is behind
		if (MAT_IsKind(mat->flags, MATERIAL_KIND_INVISIBLE) || MAT_IsKind(mat->flags, MATERIAL_KIND_SKY)
			|| MAT_IsKind(mat->flags, MATERIAL_KIND_TRANSPARENT))
			continue;
		const int tex = (int)(mat->image_base - r_images);
		if (tex <= 0 || tex >= MAX_RIMAGES || !r_images[tex].registration_sequence)
			continue;

		const vec3_t *p1 = mesh->positions + (size_t)frame * mesh->numverts;
		const vec3_t *p0 = mesh->positions + (size_t)oldframe * mesh->numverts;
		const vec3_t *n1 = mesh->normals + (size_t)frame * mesh->numverts;
		const vec3_t *n0 = mesh->normals + (size_t)oldframe * mesh->numverts;

		for (int v = 0; v < mesh->numverts; v++) {
			vec3_t p, n, cam;
			for (int k = 0; k < 3; k++) {
				p[k] = (front * p1[v][k] + back * p0[v][k]) * scale;
				n[k] = front * n1[v][k] + back * n0[v][k];
			}
			for (int k = 0; k < 3; k++) {
				cam[k] = ent->origin[k] + axis[0][k] * p[0] + axis[1][k] * p[1] + axis[2][k] * p[2];
				model2d_norm[v][k] = axis[0][k] * n[0] + axis[1][k] * n[1] + axis[2][k] * n[2];
			}
			VectorNormalize(model2d_norm[v]);
			VectorCopy(cam, model2d_pos[v]);

			// ahead of the camera: +X; left on the screen: +Y; up: +Z
			const float depth = max(cam[0], 0.01f);
			model2d_sx[v] = cx - (cam[1] / depth) / tan_x * (w * 0.5f);
			model2d_sy[v] = cy - (cam[2] / depth) / tan_y * (h * 0.5f);

			const float nl = DotProduct(model2d_norm[v], sun);
			float lit[3];
			if (light == MODEL2D_LIGHT_ET) {
				const int dp = (int)(64.f * nl);
				const float d = dp <= 0 ? 0.f : (float)min(dp, 63) / 63.f;
				for (int k = 0; k < 3; k++)
					lit[k] = min(ambient_c[k] + d * directed_c[k], 1.f);
			} else {
				for (int k = 0; k < 3; k++)
					lit[k] = ambient_c[k] + directed_c[k] * max(nl, 0.f);
			}
			model2d_color[v] = MakeColor((int)(tint.u8[0] * lit[0]), (int)(tint.u8[1] * lit[1]),
			                             (int)(tint.u8[2] * lit[2]), (int)alpha);
		}

		for (int i = 0; i + 2 < mesh->numindices && num_tris < MODEL2D_MAX_TRIS; i += 3) {
			const int i0 = mesh->indices[i], i1 = mesh->indices[i + 1], i2 = mesh->indices[i + 2];
			if (i0 < 0 || i1 < 0 || i2 < 0 || i0 >= mesh->numverts || i1 >= mesh->numverts || i2 >= mesh->numverts)
				continue;
			const float *a = model2d_pos[i0], *b = model2d_pos[i1], *c = model2d_pos[i2];
			// behind the camera, or too near it
			if (a[0] < 1.f || b[0] < 1.f || c[0] < 1.f)
				continue;

			/* Facing away: the face's normal, turned to agree with its vertices'
			   (whichever winding the file has), pointing away from the camera */
			vec3_t e1, e2, fn, vn;
			VectorSubtract(b, a, e1);
			VectorSubtract(c, a, e2);
			CrossProduct(e1, e2, fn);
			VectorAdd(model2d_norm[i0], model2d_norm[i1], vn);
			VectorAdd(vn, model2d_norm[i2], vn);
			if (DotProduct(fn, vn) < 0.f)
				VectorInverse(fn);
			if (DotProduct(fn, a) >= 0.f)
				continue;

			model2d_tri_t *tri = model2d_tris + num_tris;
			const int idx[3] = { i0, i1, i2 };
			for (int k = 0; k < 3; k++) {
				tri->x[k] = model2d_sx[idx[k]];
				tri->y[k] = model2d_sy[idx[k]];
				tri->s[k] = mesh->tex_coords[idx[k]][0];
				tri->t[k] = mesh->tex_coords[idx[k]][1];
				tri->color[k] = model2d_color[idx[k]];
				tri->iz[k] = 1.f / model2d_pos[idx[k]][0];
			}
			// the skin's colour alone: an alpha channel on a Quake III skin is more
			// often a shine mask than a hole
			tri->tex_handle = (uint32_t)tex | STRETCH_PIC_FLAG_TRIANGLE | STRETCH_PIC_FLAG_OPAQUE;
			tri->depth = a[0] + b[0] + c[0];
			model2d_order[num_tris] = num_tris;
			num_tris++;
		}
	}
	return num_tris;
}

// the queued triangles in model2d_order's order, cut to the clip rectangle if set
static void
model2d_emit(int count)
{
	for (int i = 0; i < count; i++) {
		if (clip_enable)
			enqueue_triangle_clipped(model2d_tris + model2d_order[i]);
		else
			enqueue_triangle(model2d_tris + model2d_order[i]);
	}
}

bool
R_DrawModel2D_RTX(float x, float y, float w, float h, float fov_x, float fov_y, const entity_t *ent)
{
	if (draw.alpha_scale == 0.f) {
		const model_t *model = MOD_ForHandle(ent->model);
		return model && model->type == MOD_ALIAS && model->meshes && !model->iqmData && model->numframes >= 1;
	}
	const int num_tris = model2d_collect(x, y, w, h, fov_x, fov_y, ent, MODEL2D_LIGHT_Q3, 0);
	if (num_tris < 0)
		return false;
	qsort(model2d_order, num_tris, sizeof(model2d_order[0]), model2d_cmp);
	model2d_emit(num_tris);
	return true;
}

/*
A SCENE OF SEVERAL MODELS, WHAT HIDES WHAT RESOLVED AS A DEPTH BUFFER WOULD
(R_DrawModelScene2D; review_day/fixes/combo, 2026-12-22). Enemy Territory's HUD
head is one scene of two or three models - the head, the helmet on its
tag_mouth, the rank on the helmet - that GL1 draws with a depth buffer. Drawn as
one R_DrawModel2D each, each model was sorted on its own and the helmet, drawn
after the head, lay whole over it: its inner liner (the back of the helmet seen
from inside, facing the camera under the brim) covered the face - the Axis
helmet's dark visor with a bar down the middle, the Allied one's striped band
(review of hud2d). Painter's order alone is not enough even in one scene: a
triangle's mean depth does not tell which of two overlapping triangles is in
front.
So here every model's triangles go in one list, and a small visibility buffer is
drawn on the CPU over the scene's box, one sample per pixel centre, depth as
1 / z (exact across a triangle in screen space): every sample knows its nearest
triangle. A triangle that is nearest at no sample is hidden and not drawn; for
the rest, every sample where triangle A is covered by the nearest triangle B
says "A before B", and the triangles are drawn in an order that keeps all of
those (a topological sort, ties and cycles - triangles through each other - by
painter's order). Each pixel then ends with its nearest triangle on top, as with
a depth test, while the 2D queue stays a plain list of triangles (no depth
attachment; D3D12 draws the same queue). A box wider than 512 samples is sampled
every few pixels. flags: MODEL2D_SCENE_ET_LIGHT = Enemy Territory's light
(model2d_collect), an entity's RF_MINLIGHT its minimum light. Cut to the clip
rectangle when one is set, as GL1's viewport cuts the scene.
*/
#define MODEL2D_VIS_MAX         512
#define MODEL2D_MAX_EDGES       (1 << 16)

static int      model2d_vis[MODEL2D_VIS_MAX * MODEL2D_VIS_MAX];        // the nearest triangle, -1 none
static float    model2d_visz[MODEL2D_VIS_MAX * MODEL2D_VIS_MAX];       // its 1 / z
static int      model2d_edge_from[MODEL2D_MAX_EDGES], model2d_edge_to[MODEL2D_MAX_EDGES];
static int      model2d_succ_start[MODEL2D_MAX_TRIS + 1], model2d_succ[MODEL2D_MAX_EDGES];
static int      model2d_indeg[MODEL2D_MAX_TRIS], model2d_rank[MODEL2D_MAX_TRIS], model2d_stamp[MODEL2D_MAX_TRIS];
static int      model2d_heap[MODEL2D_MAX_TRIS], model2d_sorted[MODEL2D_MAX_TRIS];
static bool     model2d_shown[MODEL2D_MAX_TRIS], model2d_done[MODEL2D_MAX_TRIS];

typedef struct {
	int     x0, y0, nx, ny;     // the samples: pixel x0 + i * step, y0 + j * step
	int     step;
	float   unit;               // the 2D layer's units per pixel (draw.scale)
} model2d_grid_t;

static int model2d_num_edges;
static bool model2d_edges_full;

/* Triangle t over the samples (pixel centres, edges included, either winding),
   in one pass: where it is nearer than the sample's nearest so far it becomes
   the nearest, and the one it covers is drawn before it; where it is farther,
   it is drawn before that one. Every triangle on a sample is then ordered
   before the sample's final nearest through that chain. A pair is noted once
   per triangle (model2d_stamp). A tie goes to the later triangle (a model drawn
   again over itself). */
static void
model2d_raster(const model2d_grid_t *g, int t)
{
	const model2d_tri_t *tri = model2d_tris + t;
	float px[3], py[3];
	for (int k = 0; k < 3; k++) {
		px[k] = tri->x[k] / g->unit - g->x0 - 0.5f;     // in samples' pixels, centre at 0
		py[k] = tri->y[k] / g->unit - g->y0 - 0.5f;
	}
	const float area = (px[1] - px[0]) * (py[2] - py[0]) - (py[1] - py[0]) * (px[2] - px[0]);
	if (fabsf(area) < 1e-8f)
		return;
	const float inv = 1.f / area, st = (float)g->step;
	int i0 = (int)ceilf(min(px[0], min(px[1], px[2])) / st), i1 = (int)floorf(max(px[0], max(px[1], px[2])) / st);
	int j0 = (int)ceilf(min(py[0], min(py[1], py[2])) / st), j1 = (int)floorf(max(py[0], max(py[1], py[2])) / st);
	i0 = max(i0, 0); j0 = max(j0, 0);
	i1 = min(i1, g->nx - 1); j1 = min(j1, g->ny - 1);
	if (i0 > i1 || j0 > j1)
		return;
	// barycentric weights w0, w1 as planes over the sample grid; 1/z likewise
	const float a0 = (py[1] - py[2]) * inv, b0 = (px[2] - px[1]) * inv, c0 = (px[1] * py[2] - py[1] * px[2]) * inv;
	const float a1 = (py[2] - py[0]) * inv, b1 = (px[0] - px[2]) * inv, c1 = (px[2] * py[0] - py[2] * px[0]) * inv;
	const float dz1 = tri->iz[1] - tri->iz[0], dz2 = tri->iz[2] - tri->iz[0];
	for (int j = j0; j <= j1; j++) {
		const float sy = j * st;
		float sx = i0 * st;
		float w0 = a0 * sx + b0 * sy + c0, w1 = a1 * sx + b1 * sy + c1;
		const float dw0 = a0 * st, dw1 = a1 * st;
		int *vis = model2d_vis + j * g->nx;
		float *visz = model2d_visz + j * g->nx;
		for (int i = i0; i <= i1; i++, w0 += dw0, w1 += dw1) {
			const float w2 = 1.f - w0 - w1;
			if (w0 < -1e-6f || w1 < -1e-6f || w2 < -1e-6f)
				continue;
			// iz = w0 iz0 + w1 iz1 + w2 iz2
			const float iz = tri->iz[0] + w1 * dz1 + w2 * dz2;
			const int other = vis[i];
			if (other < 0 || iz >= visz[i]) {
				vis[i] = t;
				visz[i] = iz;
			}
			if (other < 0 || model2d_stamp[other] == t + 1)
				continue;
			model2d_stamp[other] = t + 1;
			if (model2d_num_edges >= MODEL2D_MAX_EDGES) {
				model2d_edges_full = true;
				continue;
			}
			// the farther first
			const bool nearer = vis[i] == t;
			model2d_edge_from[model2d_num_edges] = nearer ? other : t;
			model2d_edge_to[model2d_num_edges] = nearer ? t : other;
			model2d_num_edges++;
		}
	}
}

static void
model2d_heap_push(int *n, int t)
{
	int i = (*n)++;
	while (i > 0) {
		const int parent = (i - 1) / 2;
		if (model2d_rank[model2d_heap[parent]] <= model2d_rank[t])
			break;
		model2d_heap[i] = model2d_heap[parent];
		i = parent;
	}
	model2d_heap[i] = t;
}

static int
model2d_heap_pop(int *n)
{
	const int top = model2d_heap[0];
	const int last = model2d_heap[--(*n)];
	int i = 0;
	for (;;) {
		int c = 2 * i + 1;
		if (c >= *n)
			break;
		if (c + 1 < *n && model2d_rank[model2d_heap[c + 1]] < model2d_rank[model2d_heap[c]])
			c++;
		if (model2d_rank[model2d_heap[c]] >= model2d_rank[last])
			break;
		model2d_heap[i] = model2d_heap[c];
		i = c;
	}
	if (*n > 0)
		model2d_heap[i] = last;
	return top;
}

/* model2d_order[0..num_tris) in painter's order on entry; on return its first
   *count entries are the triangles to draw, in an order that leaves every
   sample's nearest triangle on top */
static void
model2d_resolve(const model2d_grid_t *g, int num_tris, int *count)
{
	*count = num_tris;
	if (num_tris <= 1 || g->nx <= 0 || g->ny <= 0)
		return;

	for (int s = 0; s < g->nx * g->ny; s++)
		model2d_vis[s] = -1;
	for (int t = 0; t < num_tris; t++) {
		model2d_shown[t] = false;
		model2d_stamp[t] = 0;
		model2d_indeg[t] = 0;
		model2d_done[t] = false;
	}
	for (int i = 0; i < num_tris; i++)
		model2d_rank[model2d_order[i]] = i;

	model2d_num_edges = 0;
	model2d_edges_full = false;
	for (int t = 0; t < num_tris; t++)
		model2d_raster(g, t);
	if (model2d_edges_full)
		return;     // painter's order, as before
	for (int s = 0; s < g->nx * g->ny; s++)
		if (model2d_vis[s] >= 0)
			model2d_shown[model2d_vis[s]] = true;

	// successors, grouped by the triangle drawn first
	for (int t = 0; t <= num_tris; t++)
		model2d_succ_start[t] = 0;
	for (int e = 0; e < model2d_num_edges; e++) {
		model2d_succ_start[model2d_edge_from[e] + 1]++;
		model2d_indeg[model2d_edge_to[e]]++;
	}
	for (int t = 0; t < num_tris; t++)
		model2d_succ_start[t + 1] += model2d_succ_start[t];
	for (int t = 0; t < num_tris; t++)
		model2d_stamp[t] = model2d_succ_start[t];
	for (int e = 0; e < model2d_num_edges; e++)
		model2d_succ[model2d_stamp[model2d_edge_from[e]]++] = model2d_edge_to[e];

	// hidden ones are left out only when every pixel had its sample
	const bool drop_hidden = g->step == 1;
	int heap_n = 0, out = 0, next_forced = 0;
	for (int t = 0; t < num_tris; t++)
		if (model2d_indeg[t] == 0)
			model2d_heap_push(&heap_n, t);
	while (out < num_tris) {
		int t;
		if (heap_n > 0) {
			t = model2d_heap_pop(&heap_n);
			if (model2d_done[t])
				continue;
		} else {
			// a cycle: the farthest left
			while (next_forced < num_tris && model2d_done[model2d_order[next_forced]])
				next_forced++;
			if (next_forced >= num_tris)
				break;
			t = model2d_order[next_forced];
		}
		model2d_done[t] = true;
		model2d_sorted[out++] = t;
		for (int k = model2d_succ_start[t]; k < model2d_succ_start[t + 1]; k++) {
			const int u = model2d_succ[k];
			if (--model2d_indeg[u] == 0 && !model2d_done[u])
				model2d_heap_push(&heap_n, u);
		}
	}
	int n = 0;
	for (int i = 0; i < out; i++)
		if (!drop_hidden || model2d_shown[model2d_sorted[i]])
			model2d_order[n++] = model2d_sorted[i];
	*count = n;
}

bool
R_DrawModelScene2D_RTX(float x, float y, float w, float h, float fov_x, float fov_y,
                       const entity_t *ents, int num_ents, int flags)
{
	const int light = (flags & MODEL2D_SCENE_ET_LIGHT) ? MODEL2D_LIGHT_ET : MODEL2D_LIGHT_Q3;
	int num_tris = 0;
	bool any = false;
	for (int e = 0; e < num_ents; e++) {
		const int n = model2d_collect(x, y, w, h, fov_x, fov_y, ents + e, light, num_tris);
		if (n < 0)
			continue;
		any = true;
		num_tris = n;
	}
	if (!any || draw.alpha_scale == 0.f || num_tris == 0)
		return any;
	qsort(model2d_order, num_tris, sizeof(model2d_order[0]), model2d_cmp);

	// the samples: the scene's box (and the clip rectangle), in pixels
	model2d_grid_t g;
	g.unit = draw.scale > 0.f ? draw.scale : 1.f;
	float bx0 = x / g.unit, by0 = y / g.unit, bx1 = (x + w) / g.unit, by1 = (y + h) / g.unit;
	if (clip_enable) {
		bx0 = max(bx0, clip_rect.left / g.unit);
		by0 = max(by0, clip_rect.top / g.unit);
		bx1 = min(bx1, clip_rect.right / g.unit);
		by1 = min(by1, clip_rect.bottom / g.unit);
	}
	g.x0 = (int)floorf(bx0);
	g.y0 = (int)floorf(by0);
	const int pw = (int)ceilf(bx1) - g.x0, ph = (int)ceilf(by1) - g.y0;
	g.step = 1;
	while (pw > 0 && ph > 0 && ((pw + g.step - 1) / g.step > MODEL2D_VIS_MAX || (ph + g.step - 1) / g.step > MODEL2D_VIS_MAX))
		g.step++;
	g.nx = pw > 0 ? (pw + g.step - 1) / g.step : 0;
	g.ny = ph > 0 ? (ph + g.step - 1) / g.step : 0;

	int count = num_tris;
	model2d_resolve(&g, num_tris, &count);
	model2d_emit(count);
	return true;
}

void
R_DrawPic_RTX(int x, int y, qhandle_t pic)
{
	image_t *image = IMG_ForHandle(pic);
	R_DrawStretchPic(x, y, image->width, image->height, pic);
}

#define DIV64 (1.0f / 64.0f)

void
R_TileClear_RTX(int x, int y, int w, int h, qhandle_t pic)
{
	enqueue_stretch_pic(x, y, w, h,
		x * DIV64, y * DIV64, (x + w) * DIV64, (y + h) * DIV64,
		U32_WHITE, pic);
}

void
R_DrawFill8_RTX(int x, int y, int w, int h, int c)
{
	if(!w || !h)
		return;
	enqueue_stretch_pic(x, y, w, h, 0.0f, 0.0f, 1.0f, 1.0f,
		d_8to24table[c & 0xff], TEXNUM_WHITE);
}

void
R_DrawFill32_RTX(int x, int y, int w, int h, uint32_t color)
{
	if(!w || !h)
		return;
	enqueue_stretch_pic(x, y, w, h, 0.0f, 0.0f, 1.0f, 1.0f,
		color, TEXNUM_WHITE);
}

static inline void
draw_char(int x, int y, int flags, int c, qhandle_t font)
{
	if ((c & 127) == 32) {
		return;
	}

	if (flags & UI_ALTCOLOR) {
		c |= 0x80;
	}
	if (flags & UI_XORCOLOR) {
		c ^= 0x80;
	}

	/* The glyph's cell in the 16x16 character atlas, passed exactly. Keeping
	   the bilinear tap from reaching into the neighbouring cells is the pixel
	   shader's job, since only it knows the font's texel size; see the clamp in
	   shader/stretch_pic.frag. Nudging these coordinates inwards here cannot do
	   it - the inset needed is half a texel, which depends on a resolution this
	   code does not have, and paying it on the coordinates would squeeze the
	   glyph into 7 of its 8 texels and soften it at every scale. */
	float s = (c & 15) * 0.0625f;
	float t = (c >> 4) * 0.0625f;

	enqueue_stretch_pic(x, y, CHAR_WIDTH, CHAR_HEIGHT,
		s, t, s + 0.0625f, t + 0.0625f,
		draw.colors[c >> 7].u32, font);
}

void
R_DrawChar_RTX(int x, int y, int flags, int c, qhandle_t font)
{
	draw_char(x, y, flags, c & 255, font);
}

int
R_DrawString_RTX(int x, int y, int flags, size_t maxlen, const char *s, qhandle_t font)
{
	while(maxlen-- && *s) {
		byte c = *s++;
		draw_char(x, y, flags, c, font);
		x += CHAR_WIDTH;
	}

	return x;
}

// vim: shiftwidth=4 noexpandtab tabstop=4 cindent
