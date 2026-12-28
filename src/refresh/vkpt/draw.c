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
#include "system/system.h"
#include "refresh/images.h"

#include <assert.h>

#include "vkpt.h"
#include "material.h"
#include "texture_mips.h"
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
/* A TRIANGLE's own (review_day/fixes/rank14): a triangle is never a video frame nor
   the map view's nearest texel, so those bits mean for it: kept only where the
   texture's alpha is at least 128 / 255 (a Quake III stage's alphaFunc GE128);
   read at the mip level GL1 takes (GL_LINEAR_MIPMAP_NEAREST, no anisotropy).
   stretch_pic.frag - keep in sync. */
#define STRETCH_PIC_FLAG_TRI_ALPHA_TEST STRETCH_PIC_FLAG_VIDEO
#define STRETCH_PIC_FLAG_TRI_GL1_MIP    STRETCH_PIC_FLAG_NEAREST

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
	// HDR: the world's paper white in scRGB, for the layer laid over it (plan 11.5)
	float layer_hdr_white;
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
   in runs between them. On an HDR screen only [1] (plan 11.5). */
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
/* etl_hud_models_stats (review_day/fixes/head13): 1 = one line per
   R_DrawModelScene2D call - triangles collected and drawn, the sample grid, the
   order pairs noted and the time taken (collect, resolve, emit, microseconds).
   0 = none. Only a report; the picture is the same. */
static cvar_t *cvar_etl_hud_models_stats;
/* etl_hud_models_cache (review_day/fixes/head14): > 0 = R_DrawModelScene2D keeps
   what it resolved - the drawing order and the exact patches - and uses it again
   while the scene is the same (its models, skins, box and flags, the same
   triangles facing the camera) and no corner of a triangle has moved more than
   this many pixels since it was resolved; the triangles drawn are always this
   frame's. 0 = resolved every frame, as before. */
static cvar_t *cvar_etl_hud_models_cache;

/* A 2D PICTURE NOT ON THE GPU YET (etl_2d_wait_gpu 1; review_day/fixes/magenta,
   2026-12-22). A picture registered during a frame - after its R_BeginFrame
   made the frame's textures (vkpt_textures_end_registration) - has no image
   view until the next frame's start, and its descriptor is the invalid
   texture: a pic or a 2D triangle drawn with it that frame is a MAGENTA box
   (Enemy Territory's icons the first time they are shown on a map, client
   etl.c etl_2d_preload_new). 1 = such a picture is left out for that one
   frame, as transparency.c's quads already are (vkpt_texture_on_gpu, which
   D3D12 answers through its hook). 2 = the same, and a console line for
   each picture left out. 0 = as before. Live. */
static cvar_t *cvar_etl_2d_wait_gpu;

static inline bool pic_waits_for_gpu(uint32_t tex_handle)
{
	if (!cvar_etl_2d_wait_gpu || cvar_etl_2d_wait_gpu->integer <= 0)
		return false;
	const uint32_t index = tex_handle & ((1u << 24) - 1);
	if (index == 0 || index >= MAX_RIMAGES || !r_images[index].registration_sequence)
		return false;   // not a picture (drawn white, as before)
	if (vkpt_texture_on_gpu(&r_images[index]))
		return false;
	if (cvar_etl_2d_wait_gpu->integer > 1)
		Com_Printf("2D: %s not on the GPU yet, left out this frame\n", r_images[index].name);
	return true;
}

void
vkpt_draw_init_cvars(void)
{
	cvar_etl_hud_models_stats = Cvar_Get("etl_hud_models_stats", "0", 0);
	cvar_etl_hud_models_cache = Cvar_Get("etl_hud_models_cache", "0", 0);
	cvar_etl_2d_wait_gpu = Cvar_Get("etl_2d_wait_gpu", "0", 0);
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
	if (pic_waits_for_gpu((uint32_t)tex_handle))
		return;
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
	   and UI_NUMBERS laid over the picture (spec_ui_mode 2). On an HDR screen too
	   (plan 11.5): the layer is in the SDR picture's numbers either way, and the
	   composite takes the scRGB picture back to them and its result to scRGB
	   (stretch_pic.frag ui_composite, spec_tone_mapping_hdr). */
	{
		static const uint32_t spec_layer[2] = { 0, 1 };
		const uint32_t spec_composite[2] = { qvk.surf_is_hdr ? 1 : 0, 2 };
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
		   1 + the pic's grey too); [0] on an SDR screen only (over scRGB light it
		   would multiply nits), [1] on either (the layer is in numbers) */
		{
			static const uint32_t spec_dst[2][3] = { { 0, 0, 1 }, { 0, 1, 1 } };
			static const VkSpecializationMapEntry dst_entries[] = {
				{ .constantID = 0, .offset = 0, .size = sizeof(uint32_t) },
				{ .constantID = 1, .offset = sizeof(uint32_t), .size = sizeof(uint32_t) },
				{ .constantID = 2, .offset = 2 * sizeof(uint32_t), .size = sizeof(uint32_t) },
			};
			for (int i = qvk.surf_is_hdr ? 1 : 0; i < LENGTH(pipeline_dst_color); i++) {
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
	int numbers_source = (draw_numbers_queued && final_blit_count == 1 && !crt_enabled())
		? final_blit_last_source : -1;

	/* etl_2d_gamma_order: without the CRT, over one picture the layer can read (or
	   none: nothing under the 2D), and not over frame generation's several; on an
	   HDR screen too (plan 11.5, stretch_pic.frag ui_composite) */
	/* Only the game's own 2D (game_2d_end): Quake II RTX's menu and console are not
	   Enemy Territory's and were never under its gamma - put there, the ESC menu came
	   out brighter than it is drawn everywhere else (review_day/fixes/combo). */
	const int layer_count = min(game_2d_end, num_stretch_pics);
	const bool ui_layer = cvar_etl_2d_gamma_order && cvar_etl_2d_gamma_order->integer > 0
		&& layer_count > 0 && pipeline_ui_layer && framebuffer_ui_layer && !crt_enabled()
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
	ubo->layer_hdr_white = vkpt_hdr_paper_white() / 80.f;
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
		// the engine's own 2D after the game's, over it as always (at ui_hdr_nits on
		// an HDR screen)
		if (num_stretch_pics > layer_count) {
			const VkPipeline plain = pipeline_stretch_pic[qvk.surf_is_hdr ? STRETCH_PIC_HDR : STRETCH_PIC_SDR];
			vkCmdBindPipeline(cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS, plain);
			draw_stretch_pic_runs(cmd_buf, layer_count, num_stretch_pics - layer_count,
			                      plain, qvk.surf_is_hdr ? VK_NULL_HANDLE : pipeline_dst_color[0]);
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
	bool        blend;          // a blended skin's (MODEL2D_SCENE_BLEND): hides nothing
	uint32_t    id;             // entity << 24 | mesh << 16 | triangle (etl_hud_models_cache)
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
	if (cross == 0.f || pic_waits_for_gpu(tri->tex_handle))
		return;
	/* NO ROOM LEFT: dropped. Said once (review of head13: a hurt, ranked HUD head
	   queues up to ~1300 triangles of the 2D queue's 16384, shared with all other 2D) */
	if (num_stretch_pics >= MAX_STRETCH_PICS) {
		static bool warned;
		if (!warned) {
			warned = true;
			Com_WPrintf("2D queue full (%d): triangles dropped (said once)\n", MAX_STRETCH_PICS);
		}
		return;
	}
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
	/* wholly inside: as it is (the same triangle the cut below would give; most of
	   a HUD head's - review_day/fixes/head14: the emit's time) */
	if (min(tri->x[0], min(tri->x[1], tri->x[2])) >= clip_rect.left && max(tri->x[0], max(tri->x[1], tri->x[2])) <= clip_rect.right &&
	    min(tri->y[0], min(tri->y[1], tri->y[2])) >= clip_rect.top && max(tri->y[0], max(tri->y[1], tri->y[2])) <= clip_rect.bottom) {
		enqueue_triangle(tri);
		return;
	}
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
	   (D3D12) or no room left: not drawn. On an HDR screen only [1] exists, the
	   ET 2D layer's (etl_2d_gamma_order); without the layer it is left out there */
	if (flags & R_2D_DST_COLOR) {
		if ((!pipeline_dst_color[0] && !pipeline_dst_color[1]) || num_dst_color_pics >= MAX_DST_COLOR_PICS)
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
                int light, int num_tris, bool blend_ok, bool two_sided_ok, int scene_flags)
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

		if (cvar_etl_hud_models_stats && cvar_etl_hud_models_stats->integer > 1)
			Com_Printf("model2d mesh %d of %s: material %s kind %#x mask %s base %s (%d mip levels)\n", m, model->name,
			           mat ? mat->name : "(none)", mat ? (unsigned)(mat->flags & MATERIAL_KIND_MASK) : 0u,
			           mat && mat->image_mask ? mat->image_mask->name : "-", mat && mat->image_base ? mat->image_base->name : "-",
			           mat && mat->image_base ? vkpt_image_num_miplevels(mat->image_base) : 0);
		if (!mat || !mat->image_base || mesh->numverts > MODEL2D_MAX_VERTS)
			continue;
		/* A SEE-THROUGH SKIN (MODEL2D_SCENE_BLEND; review_day/fixes/head13): ET
		   draws the HUD head a second time under 60 HP with a blood skin
		   (models/players/hud/damagedskins/bloodNN: polygonOffset, blendfunc
		   blend, rgbGen identity; its eyes and teeth gfx/misc/head_open, alpha 0
		   under alphaFunc GE128 - INVISIBLE here). Left out, the hurt head had no
		   blood at all. With it: drawn in its own colours, unlit, blended by its
		   alpha over the face it lies on. */
		const bool blended = blend_ok && ((MAT_IsKind(mat->flags, MATERIAL_KIND_TRANSPARENT) && !mat->q3_additive)
		                                  || (ent->flags & RF_TRANSLUCENT));
		// nothing drawn of it, or only light added over what is behind
		if (MAT_IsKind(mat->flags, MATERIAL_KIND_INVISIBLE) || MAT_IsKind(mat->flags, MATERIAL_KIND_SKY)
			|| (MAT_IsKind(mat->flags, MATERIAL_KIND_TRANSPARENT) && !blended))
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
			/* the blood skin: rgbGen identity. The rank's customShader (RF_TRANSLUCENT;
			   models/players/temperate/common/arank<n> / xrank<n>, legacy_models_
			   players.shader: polygonoffset, alphaFunc GE128, rgbGen lightingDiffuse)
			   lit as the helmet it lies on, as lightingDiffuse is (review_day/fixes/
			   head14; head13 drew it at 1, 7-12% brighter than stock and flat). Its
			   entity has no RF_MINLIGHT in ET (CG_DrawPlayerHead), so no minimum. */
			if (blended && !(ent->flags & RF_TRANSLUCENT))
				lit[0] = lit[1] = lit[2] = 1.f;
			model2d_color[v] = MakeColor((int)(tint.u8[0] * lit[0]), (int)(tint.u8[1] * lit[1]),
			                             (int)(tint.u8[2] * lit[2]), (int)alpha);
		}

		/* TWO-SIDED ("cull disable"; review_day/fixes/head14): the Allied helmet's chin
		   strap (models/players/temperate/allied/strap: cull disable) is a thin band
		   that turns round the jaw, half of it facing away from the camera. GL1 draws
		   both sides; culled here, the strap was a dotted line (combo, head13). Its
		   far side kept with MODEL2D_SCENE_EXACT (two_sided_ok). */
		const bool two_sided = two_sided_ok && (mat->flags & MATERIAL_FLAG_DOUBLE_SIDED);
		/* THE RANK AS ITS SHADER SAYS (MODEL2D_SCENE_ALPHA_TEST; review_day/fixes/
		   rank14): alphaFunc GE128, not blended - still drawn as a blended one in the
		   order (it hides nothing: the helmet under its cut-out parts stays), but
		   kept whole or not at all per pixel, as stock's hard-edged chevrons.
		   MODEL2D_SCENE_GL1_MIP: every texture read at the level GL1 picks
		   (stretch_pic.frag). */
		uint32_t tri_flags = 0;
		if (blended && (ent->flags & RF_TRANSLUCENT) && (scene_flags & MODEL2D_SCENE_ALPHA_TEST))
			tri_flags |= STRETCH_PIC_FLAG_TRI_ALPHA_TEST;
		if (scene_flags & MODEL2D_SCENE_GL1_MIP)
			tri_flags |= STRETCH_PIC_FLAG_TRI_GL1_MIP;
		int num_away = 0, first_tri = num_tris;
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
			if (DotProduct(fn, a) >= 0.f) {
				num_away++;
				if (!two_sided)
					continue;
			}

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
			tri->tex_handle = (uint32_t)tex | STRETCH_PIC_FLAG_TRIANGLE | (blended ? 0 : STRETCH_PIC_FLAG_OPAQUE) | tri_flags;
			tri->blend = blended;
			tri->id = ((uint32_t)m << 16) | (uint32_t)(i / 3);
			tri->depth = a[0] + b[0] + c[0];
			model2d_order[num_tris] = num_tris;
			num_tris++;
		}
		if (cvar_etl_hud_models_stats && cvar_etl_hud_models_stats->integer > 1)
			Com_Printf("model2d mesh %d of %s: %d triangles in, %d facing away (%s)%s\n", m, model->name,
			           num_tris - first_tri, num_away, two_sided ? "kept: two-sided" : "culled",
			           (mat->flags & MATERIAL_FLAG_DOUBLE_SIDED) ? ", material two-sided" : "");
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
	const int num_tris = model2d_collect(x, y, w, h, fov_x, fov_y, ent, MODEL2D_LIGHT_Q3, 0, false, false, 0);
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
// MODEL2D_SCENE_EXACT: the triangle the drawing order leaves on top of each sample,
// and the runs of samples where that is not the nearest one (one row, one triangle)
#define MODEL2D_MAX_PATCHES     2048
#define MODEL2D_MAX_OVERS       4096
typedef struct { int tri, row, i0, i1; } model2d_run_t;
static int      model2d_paint[MODEL2D_VIS_MAX * MODEL2D_VIS_MAX];
static model2d_run_t model2d_patch[MODEL2D_MAX_PATCHES];
static int      model2d_num_patches, model2d_patch_px;
static bool     model2d_patches_full;
/* ...and over each patch the blended triangles shown there (review of head13: a
   patch drawn after the blood skin wiped it on its pixels): per sample up to two
   blended triangles lying on its nearest one, and the runs to draw them again in */
static int      model2d_blend_top[2][MODEL2D_VIS_MAX * MODEL2D_VIS_MAX];
static model2d_run_t model2d_over[MODEL2D_MAX_OVERS];
static int      model2d_num_overs;
/* a triangle met by another both ways round (they pass through each other) or one
   whose order pair the drawing order broke: only where such a one lies can the
   order leave a farther triangle on top (model2d_resolve) */
static uint8_t  model2d_conflict[MODEL2D_MAX_TRIS], model2d_stampdir[MODEL2D_MAX_TRIS];
static int      model2d_place[MODEL2D_MAX_TRIS];
/* TWINS (review_day/fixes/head14): ET's blood skin is the head drawn again - every
   blended triangle of it lies exactly on an opaque one of the face (the same
   corners). Such a one is not resolved at all: it is drawn right after its twin
   (all that its twin hides was drawn before the twin, all that hides the twin comes
   after it), shown where its twin is, and over its twin's patches. Its raster and
   its order pairs were a third of a hurt head's resolve. */
#define MODEL2D_TWIN_HASH       8192
static int      model2d_twin[MODEL2D_MAX_TRIS];       // a blended one's opaque twin, -1 none
static int      model2d_twin_of[MODEL2D_MAX_TRIS];    // an opaque one's blended twin, -1 none
static int      model2d_twin_hash[MODEL2D_TWIN_HASH];
static int      model2d_num_twins;
static int      model2d_paint_box[4];       // the samples painted: i0 j0 i1 j1 (stats)
#define MODEL2D_MAX_RECTS       256
static int      model2d_rect[MODEL2D_MAX_RECTS][4];
static uint8_t  model2d_mask[MODEL2D_VIS_MAX * MODEL2D_VIS_MAX];
static bool     model2d_keep_hidden;        // etl_hud_models_cache: hidden ones drawn too

typedef struct {
	int     x0, y0, nx, ny;     // the samples: pixel x0 + i * step, y0 + j * step
	int     step;
	float   unit;               // the 2D layer's units per pixel (draw.scale)
} model2d_grid_t;

static int model2d_num_edges;
static bool model2d_edges_full;
static bool model2d_exact;      // MODEL2D_SCENE_EXACT for this scene
static bool model2d_has_blend;  // a blended triangle in it
static uint64_t model2d_us[5];  // etl_hud_models_stats 3: clear, raster, order, paint, runs

/* THE ROW'S SAMPLES INSIDE, AS ONE SPAN (review_day/fixes/head14). The loops of
   MODEL2D_SCENE_EXACT (the raster, the blended ones', the paint) take each row of a
   triangle as the span [lo, hi] between its edges - each edge's crossing of the row
   a straight line in the row number, set up once per triangle - with no test per
   sample: that test's branch, mispredicted where a row enters and leaves the
   triangle, and the per-row divisions and end tests that replaced it in head13,
   were most of the resolve's time (bench/: 334 of 374 us for a HUD head's 660
   triangles, then 42 ns a row). The same spans in all three loops, so they agree
   to the sample. */
typedef struct {
	float           u[3], v[3];     // an edge's crossing: i = u + v j
	float           fb[3], fc[3];   // an edge along the row: inside where fb j + fc >= -1e-6
	signed char     side[3];        // +1 the span starts there, -1 it ends there, 0 along the row
} model2d_rows_t;

static inline int model2d_floor(float x) { const int i = (int)x; return i - (x < (float)i); }
static inline int model2d_ceil(float x)  { const int i = (int)x; return i + (x > (float)i); }

// w0 = a0 i st + b0 j st + c0, w1 likewise, w2 = 1 - w0 - w1; inside where all >= -1e-6
static inline void
model2d_rows_setup(model2d_rows_t *r, float a0, float b0, float c0, float a1, float b1, float c1, float st)
{
	const float A[3] = { a0 * st, a1 * st, -(a0 + a1) * st };
	const float Bj[3] = { b0 * st, b1 * st, -(b0 + b1) * st };
	const float Bc[3] = { c0, c1, 1.f - c0 - c1 };
	for (int k = 0; k < 3; k++) {
		r->side[k] = A[k] > 1e-12f ? 1 : A[k] < -1e-12f ? -1 : 0;
		if (r->side[k]) {
			r->u[k] = (-1e-6f - Bc[k]) / A[k];
			r->v[k] = -Bj[k] / A[k];
		} else {
			r->fb[k] = Bj[k];
			r->fc[k] = Bc[k];
		}
	}
}

// [*lo, *hi] (the bounding box's on entry) narrowed to row j's span; false: none
static inline bool
model2d_rows_span(const model2d_rows_t *r, int j, int *lo, int *hi)
{
	float l = (float)*lo, h = (float)*hi;
	const float fj = (float)j;
	for (int k = 0; k < 3; k++) {
		if (r->side[k] > 0)
			l = max(l, r->u[k] + r->v[k] * fj);
		else if (r->side[k] < 0)
			h = min(h, r->u[k] + r->v[k] * fj);
		else if (r->fb[k] * fj + r->fc[k] < -1e-6f)
			return false;
	}
	if (!(l <= h))
		return false;
	*lo = model2d_ceil(l);
	*hi = model2d_floor(h);
	return *lo <= *hi;
}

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
	const bool exact = model2d_exact;
	model2d_rows_t rows;
	if (exact)
		model2d_rows_setup(&rows, a0, b0, c0, a1, b1, c1, st);
	for (int j = j0; j <= j1; j++) {
		const float sy = j * st;
		int r0 = i0, r1 = i1;
		// (MODEL2D_SCENE_EXACT: the row's span, no test per sample; without it as before)
		if (exact && !model2d_rows_span(&rows, j, &r0, &r1))
			continue;
		float sx = r0 * st;
		float w0 = a0 * sx + b0 * sy + c0, w1 = a1 * sx + b1 * sy + c1;
		const float dw0 = a0 * st, dw1 = a1 * st;
		int *vis = model2d_vis + j * g->nx;
		float *visz = model2d_visz + j * g->nx;
		int last_other = -1;
		bool last_nearer = false;
		// iz = w0 iz0 + w1 iz1 + w2 iz2, a step along the row added to it
		float iz = tri->iz[0] + w1 * dz1 + (1.f - w0 - w1) * dz2;
		const float diz = dw1 * dz1 - (dw0 + dw1) * dz2;
		for (int i = r0; i <= r1; i++, w0 += dw0, w1 += dw1, iz += diz) {
			if (!exact) {
				const float w2 = 1.f - w0 - w1;
				if (w0 < -1e-6f || w1 < -1e-6f || w2 < -1e-6f)
					continue;
				iz = tri->iz[0] + w1 * dz1 + w2 * dz2;      // as before
			}
			const int other = vis[i];
			if (other < 0) {
				vis[i] = t;
				visz[i] = iz;
				continue;
			}
			const bool nearer = iz >= visz[i];
			if (nearer) {
				vis[i] = t;
				visz[i] = iz;
			}
			// the sample before in this row said the same: nothing new (head14)
			if (other == last_other && nearer == last_nearer)
				continue;
			last_other = other;
			last_nearer = nearer;
			if (model2d_stamp[other] == t + 1) {
				// noted at another sample the other way round: through each other
				if (model2d_stampdir[other] != nearer)
					model2d_conflict[t] = model2d_conflict[other] = 1;
				continue;
			}
			model2d_stamp[other] = t + 1;
			model2d_stampdir[other] = nearer;
			if (model2d_num_edges >= MODEL2D_MAX_EDGES) {
				model2d_edges_full = true;
				continue;
			}
			// the farther first
			model2d_edge_from[model2d_num_edges] = nearer ? other : t;
			model2d_edge_to[model2d_num_edges] = nearer ? t : other;
			model2d_num_edges++;
		}
	}
}

/* A blended triangle (MODEL2D_SCENE_BLEND) over the samples the opaque ones left:
   it hides nothing, so it changes no sample's nearest. Where it lies on or in front
   of that nearest triangle (a blood skin on the face it was drawn from: the same
   corners, so the same depth - ET gives it polygonOffset) it is drawn after it,
   and shown; where something nearer covers it (the helmet's brim over the
   forehead), before that. One order per pair, as model2d_raster. */
static void
model2d_raster_blend(const model2d_grid_t *g, int t)
{
	const model2d_tri_t *tri = model2d_tris + t;
	float px[3], py[3];
	for (int k = 0; k < 3; k++) {
		px[k] = tri->x[k] / g->unit - g->x0 - 0.5f;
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
	const float a0 = (py[1] - py[2]) * inv, b0 = (px[2] - px[1]) * inv, c0 = (px[1] * py[2] - py[1] * px[2]) * inv;
	const float a1 = (py[2] - py[0]) * inv, b1 = (px[0] - px[2]) * inv, c1 = (px[2] * py[0] - py[2] * px[0]) * inv;
	const float dz1 = tri->iz[1] - tri->iz[0], dz2 = tri->iz[2] - tri->iz[0];
	const bool exact = model2d_exact;
	model2d_rows_t rows;
	model2d_rows_setup(&rows, a0, b0, c0, a1, b1, c1, st);
	for (int j = j0; j <= j1; j++) {
		const float sy = j * st;
		int r0 = i0, r1 = i1;
		if (!model2d_rows_span(&rows, j, &r0, &r1))
			continue;
		const float sx = r0 * st;
		float w0 = a0 * sx + b0 * sy + c0, w1 = a1 * sx + b1 * sy + c1;
		const float dw0 = a0 * st, dw1 = a1 * st;
		const int *vis = model2d_vis + j * g->nx;
		const float *visz = model2d_visz + j * g->nx;
		int *top0 = model2d_blend_top[0] + j * g->nx, *top1 = model2d_blend_top[1] + j * g->nx;
		int last_other = -1;
		bool last_front = false;
		for (int i = r0; i <= r1; i++, w0 += dw0, w1 += dw1) {
			const float w2 = 1.f - w0 - w1;
			const int other = vis[i];
			const float iz = tri->iz[0] + w1 * dz1 + w2 * dz2;
			// on it or in front (1/z within 0.1%: the same surface)
			const bool front = other < 0 || iz >= visz[i] * 0.999f;
			if (front) {
				model2d_shown[t] = true;
				if (exact && other >= 0) {
					if (top0[i] < 0)
						top0[i] = t;
					else if (top1[i] < 0)
						top1[i] = t;
				}
			}
			// the sample before in this row said the same: nothing new (head14)
			if (other == last_other && front == last_front)
				continue;
			last_other = other;
			last_front = front;
			if (other < 0 || model2d_stamp[other] == t + 1)
				continue;
			model2d_stamp[other] = t + 1;
			if (model2d_num_edges >= MODEL2D_MAX_EDGES) {
				model2d_edges_full = true;
				continue;
			}
			model2d_edge_from[model2d_num_edges] = front ? other : t;
			model2d_edge_to[model2d_num_edges] = front ? t : other;
			model2d_num_edges++;
		}
	}
}

// the samples triangle t's bounding box holds: i0 j0 i1 j1 (empty: i0 > i1 or j0 > j1)
static void
model2d_tri_box(const model2d_grid_t *g, int t, int r[4])
{
	const model2d_tri_t *tri = model2d_tris + t;
	float lo_x = 1e30f, hi_x = -1e30f, lo_y = 1e30f, hi_y = -1e30f;
	for (int k = 0; k < 3; k++) {
		const float px = tri->x[k] / g->unit - g->x0 - 0.5f, py = tri->y[k] / g->unit - g->y0 - 0.5f;
		lo_x = min(lo_x, px); hi_x = max(hi_x, px);
		lo_y = min(lo_y, py); hi_y = max(hi_y, py);
	}
	r[0] = max((int)ceilf(lo_x), 0);
	r[1] = max((int)ceilf(lo_y), 0);
	r[2] = min((int)floorf(hi_x), g->nx - 1);
	r[3] = min((int)floorf(hi_y), g->ny - 1);
}

/* MODEL2D_SCENE_EXACT: triangle t painted over the samples it covers, in the
   drawing order - what the 2D queue will show at each pixel centre */
static void
model2d_raster_paint(const model2d_grid_t *g, int t, const int box[4])
{
	const model2d_tri_t *tri = model2d_tris + t;
	float px[3], py[3];
	for (int k = 0; k < 3; k++) {
		px[k] = tri->x[k] / g->unit - g->x0 - 0.5f;
		py[k] = tri->y[k] / g->unit - g->y0 - 0.5f;
	}
	const float area = (px[1] - px[0]) * (py[2] - py[0]) - (py[1] - py[0]) * (px[2] - px[0]);
	if (fabsf(area) < 1e-8f)
		return;
	const float inv = 1.f / area;
	int i0 = (int)ceilf(min(px[0], min(px[1], px[2]))), i1 = (int)floorf(max(px[0], max(px[1], px[2])));
	int j0 = (int)ceilf(min(py[0], min(py[1], py[2]))), j1 = (int)floorf(max(py[0], max(py[1], py[2])));
	i0 = max(i0, box[0]); j0 = max(j0, box[1]);
	i1 = min(i1, box[2]); j1 = min(j1, box[3]);
	if (i0 > i1 || j0 > j1)
		return;
	const float a0 = (py[1] - py[2]) * inv, b0 = (px[2] - px[1]) * inv, c0 = (px[1] * py[2] - py[1] * px[2]) * inv;
	const float a1 = (py[2] - py[0]) * inv, b1 = (px[0] - px[2]) * inv, c1 = (px[2] * py[0] - py[2] * px[0]) * inv;
	model2d_rows_t rows;
	model2d_rows_setup(&rows, a0, b0, c0, a1, b1, c1, 1.f);
	for (int j = j0; j <= j1; j++) {
		int r0 = i0, r1 = i1;
		if (!model2d_rows_span(&rows, j, &r0, &r1))
			continue;
		int *paint = model2d_paint + j * g->nx;
		for (int i = r0; i <= r1; i++)
			paint[i] = t;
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

static inline uint32_t model2d_tri_hash(const model2d_tri_t *tri)
{
	uint32_t a, b;
	memcpy(&a, &tri->x[0], 4);
	memcpy(&b, &tri->y[0], 4);
	return (a * 2654435761u ^ b * 2246822519u) >> 19;     // 13 bits
}

static void
model2d_find_twins(int num_tris)
{
	model2d_num_twins = 0;
	for (int k = 0; k < MODEL2D_TWIN_HASH; k++)
		model2d_twin_hash[k] = -1;
	for (int t = 0; t < num_tris; t++) {
		model2d_twin[t] = model2d_twin_of[t] = -1;
		if (model2d_tris[t].blend)
			continue;
		uint32_t h = model2d_tri_hash(model2d_tris + t);
		while (model2d_twin_hash[h] >= 0)
			h = (h + 1) & (MODEL2D_TWIN_HASH - 1);
		model2d_twin_hash[h] = t;
	}
	for (int t = 0; t < num_tris; t++) {
		const model2d_tri_t *tri = model2d_tris + t;
		if (!tri->blend)
			continue;
		for (uint32_t h = model2d_tri_hash(tri); model2d_twin_hash[h] >= 0; h = (h + 1) & (MODEL2D_TWIN_HASH - 1)) {
			const int o = model2d_twin_hash[h];
			const model2d_tri_t *ot = model2d_tris + o;
			if (model2d_twin_of[o] < 0 && !memcmp(ot->x, tri->x, sizeof(tri->x)) && !memcmp(ot->y, tri->y, sizeof(tri->y)) &&
			    !memcmp(ot->iz, tri->iz, sizeof(tri->iz))) {
				model2d_twin[t] = o;
				model2d_twin_of[o] = t;
				model2d_num_twins++;
				break;
			}
		}
	}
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

	uint64_t tu = Sys_Microseconds(), tn;
	for (int s = 0; s < g->nx * g->ny; s++)
		model2d_vis[s] = -1;
	for (int t = 0; t < num_tris; t++) {
		model2d_shown[t] = false;
		model2d_stamp[t] = 0;
		model2d_indeg[t] = 0;
		model2d_done[t] = false;
		model2d_conflict[t] = 0;
	}
	for (int i = 0; i < num_tris; i++)
		model2d_rank[model2d_order[i]] = i;

	model2d_num_edges = 0;
	model2d_edges_full = false;
	tn = Sys_Microseconds(); model2d_us[0] = tn - tu; tu = tn;
	for (int t = 0; t < num_tris; t++)
		if (!model2d_tris[t].blend)
			model2d_raster(g, t);
	model2d_has_blend = false;
	for (int t = 0; t < num_tris && !model2d_has_blend; t++)
		model2d_has_blend = model2d_tris[t].blend;
	if (model2d_has_blend && model2d_exact)
		for (int s = 0; s < g->nx * g->ny; s++)
			model2d_blend_top[0][s] = model2d_blend_top[1][s] = -1;
	if (model2d_has_blend)
		model2d_find_twins(num_tris);
	else
		model2d_num_twins = 0;
	for (int t = 0; t < num_tris; t++)
		if (model2d_tris[t].blend && (!model2d_num_twins || model2d_twin[t] < 0))
			model2d_raster_blend(g, t);
	tn = Sys_Microseconds(); model2d_us[1] = tn - tu; tu = tn;
	if (model2d_edges_full)
		return;     // painter's order, as before
	for (int s = 0; s < g->nx * g->ny; s++)
		if (model2d_vis[s] >= 0)
			model2d_shown[model2d_vis[s]] = true;
	// a twin out of the sort, shown with its twin
	if (model2d_num_twins)
		for (int t = 0; t < num_tris; t++)
			if (model2d_tris[t].blend && model2d_twin[t] >= 0) {
				model2d_shown[t] = model2d_shown[model2d_twin[t]];
				model2d_done[t] = true;
			}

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
	const int to_sort = num_tris - model2d_num_twins;
	for (int t = 0; t < num_tris; t++)
		if (model2d_indeg[t] == 0 && !model2d_done[t])
			model2d_heap_push(&heap_n, t);
	while (out < to_sort) {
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
	for (int t = 0; t < num_tris; t++)
		model2d_place[t] = -1;
	for (int i = 0; i < out; i++)
		model2d_place[model2d_sorted[i]] = i;
	if (model2d_num_twins)
		for (int t = 0; t < num_tris; t++)
			if (model2d_tris[t].blend && model2d_twin[t] >= 0)
				model2d_place[t] = model2d_place[model2d_twin[t]];
	/* An order pair the drawing order broke (a cycle: triangles through each
	   other), between two hiding triangles: both marked, as those met both ways
	   round in model2d_raster. */
	for (int e = 0; e < model2d_num_edges; e++) {
		const int f = model2d_edge_from[e], to = model2d_edge_to[e];
		if (!model2d_tris[f].blend && !model2d_tris[to].blend && model2d_place[f] > model2d_place[to])
			model2d_conflict[f] = model2d_conflict[to] = 1;
	}
	/* KEPT, THOUGH HIDDEN (etl_hud_models_cache; review_day/fixes/head14): an order
	   used again for a few frames is drawn with triangles that have moved a little
	   since, and one hidden when it was resolved may by then show at the edge of
	   what hid it. So a hidden triangle that was seen at a sample and whose place
	   keeps all its pairs is drawn as well (under what hides it). */
	int n = 0;
	for (int i = 0; i < out; i++) {
		const int t = model2d_sorted[i];
		bool draw_it = !drop_hidden || model2d_shown[t];
		if (!draw_it && model2d_keep_hidden && model2d_succ_start[t + 1] > model2d_succ_start[t] && !model2d_conflict[t]) {
			draw_it = true;
			for (int k = model2d_succ_start[t]; k < model2d_succ_start[t + 1] && draw_it; k++)
				draw_it = model2d_place[model2d_succ[k]] > i;
		}
		if (draw_it) {
			model2d_order[n++] = t;
			if (model2d_num_twins && !model2d_tris[t].blend && model2d_twin_of[t] >= 0)
				model2d_order[n++] = model2d_twin_of[t];
		}
	}
	*count = n;

	/* EXACT TO THE PIXEL (MODEL2D_SCENE_EXACT; review_day/fixes/head13). One order
	   per pair of triangles cannot be right on both sides of a line where two
	   triangles pass through each other: the HUD head's "look up" idle (head.md3
	   frames 80-106) tips the forehead into the helmet's brim, and the forehead
	   showed over the brim in steps, triangle by triangle - GL1's depth buffer
	   cuts it along the line where they meet, the brim whole. So the order is
	   played over the samples once more (what the queue will leave on top of
	   each pixel centre), and every run of pixels in a row where that is not the
	   nearest triangle is noted: the nearest one is drawn again there, cut to
	   those pixels (model2d_emit_runs), as a depth test would leave it, and the
	   blended triangles shown there after it (head14: the blood was wiped there).
	   Only where every pixel has its sample.
	   ONLY WHERE IT CAN BE WRONG (head14): a farther triangle can end on top of a
	   sample only if a triangle there was met both ways round or had an order
	   pair broken (model2d_conflict: every other pair on the sample is kept, and
	   they chain the sample's triangles up to its nearest). So the order is
	   played over the box of the marked triangles only - none marked: none. */
	model2d_num_patches = 0;
	model2d_num_overs = 0;
	model2d_patch_px = 0;
	model2d_patches_full = false;
	model2d_paint_box[0] = model2d_paint_box[1] = 0;
	model2d_paint_box[2] = model2d_paint_box[3] = -1;
	tn = Sys_Microseconds(); model2d_us[2] = tn - tu; tu = tn;
	model2d_us[3] = model2d_us[4] = 0;
	if (!model2d_exact || g->step != 1 || g->unit != 1.f)
		return;
	/* the marked triangles' boxes (they gather at a few places: the temples
	   where the helmet's liner meets the face, the eyes in their lids, the brim
	   in the "look up" idle), their union's box, and a mask of them in it */
	int box[4] = { g->nx, g->ny, -1, -1 }, num_rects = 0;
	for (int t = 0; t < num_tris; t++) {
		if (!model2d_conflict[t] || model2d_tris[t].blend)
			continue;
		int r[4];
		model2d_tri_box(g, t, r);
		if (r[0] > r[2] || r[1] > r[3])
			continue;
		if (num_rects < MODEL2D_MAX_RECTS)
			memcpy(model2d_rect[num_rects], r, sizeof(r));
		num_rects++;
		box[0] = min(box[0], r[0]);
		box[1] = min(box[1], r[1]);
		box[2] = max(box[2], r[2]);
		box[3] = max(box[3], r[3]);
	}
	memcpy(model2d_paint_box, box, sizeof(box));
	if (box[0] > box[2] || box[1] > box[3])
		return;
	const bool masked = num_rects <= MODEL2D_MAX_RECTS;
	for (int j = box[1]; j <= box[3]; j++) {
		for (int i = box[0]; i <= box[2]; i++)
			model2d_paint[j * g->nx + i] = -1;
		memset(model2d_mask + j * g->nx + box[0], !masked, box[2] - box[0] + 1);
	}
	if (masked)
		for (int k = 0; k < num_rects; k++)
			for (int j = model2d_rect[k][1]; j <= model2d_rect[k][3]; j++)
				memset(model2d_mask + j * g->nx + model2d_rect[k][0], 1, model2d_rect[k][2] - model2d_rect[k][0] + 1);
	for (int i = 0; i < n; i++) {
		const int t = model2d_order[i];
		if (model2d_tris[t].blend)
			continue;
		// only one that reaches a marked box
		if (masked) {
			int r[4], k;
			model2d_tri_box(g, t, r);
			for (k = 0; k < num_rects; k++)
				if (r[0] <= model2d_rect[k][2] && r[2] >= model2d_rect[k][0] && r[1] <= model2d_rect[k][3] && r[3] >= model2d_rect[k][1])
					break;
			if (k == num_rects)
				continue;
		}
		model2d_raster_paint(g, t, box);
	}
	tn = Sys_Microseconds(); model2d_us[3] = tn - tu; tu = tn;
	for (int j = box[1]; j <= box[3]; j++) {
		const int *vis = model2d_vis + j * g->nx, *paint = model2d_paint + j * g->nx;
		const uint8_t *mask = model2d_mask + j * g->nx;
		for (int i = box[0]; i <= box[2]; ) {
			const int want = vis[i];
			if (want < 0 || paint[i] == want || !mask[i]) {
				i++;
				continue;
			}
			int e = i + 1;
			while (e <= box[2] && vis[e] == want && paint[e] != want && mask[e])
				e++;
			if (model2d_num_patches >= MODEL2D_MAX_PATCHES) {
				model2d_patches_full = true;
				goto runs_done;
			}
			model2d_patch[model2d_num_patches].tri = want;
			model2d_patch[model2d_num_patches].row = j;
			model2d_patch[model2d_num_patches].i0 = i;
			model2d_patch[model2d_num_patches].i1 = e;
			model2d_num_patches++;
			model2d_patch_px += e - i;
			// the blended ones shown on it there, in their drawing order: its twin
			if (model2d_num_twins && model2d_twin_of[want] >= 0 && model2d_num_overs < MODEL2D_MAX_OVERS) {
				model2d_run_t *o = model2d_over + model2d_num_overs++;
				o->tri = model2d_twin_of[want];
				o->row = j;
				o->i0 = i;
				o->i1 = e;
			}
			// and the others
			if (model2d_has_blend) {
				const int first = model2d_num_overs;
				for (int layer = 0; layer < 2; layer++) {
					const int *top = model2d_blend_top[layer] + j * g->nx;
					for (int a = i; a < e; ) {
						const int b = top[a];
						if (b < 0) {
							a++;
							continue;
						}
						int z = a + 1;
						while (z < e && top[z] == b)
							z++;
						if (model2d_num_overs < MODEL2D_MAX_OVERS) {
							model2d_run_t *o = model2d_over + model2d_num_overs++;
							o->tri = b;
							o->row = j;
							o->i0 = a;
							o->i1 = z;
							// insertion by place: a few runs per patch
							for (int q = model2d_num_overs - 1; q > first && model2d_place[model2d_over[q - 1].tri] > model2d_place[o->tri]; q--) {
								const model2d_run_t tmp = model2d_over[q - 1];
								model2d_over[q - 1] = model2d_over[q];
								model2d_over[q] = tmp;
								o = model2d_over + q - 1;
							}
						}
						a = z;
					}
				}
			}
			i = e;
		}
	}
runs_done:
	model2d_us[4] = Sys_Microseconds() - tu;
}

/* etl_hud_models_stats 4 (review_day/fixes/head14): how many samples a drawing
   order with its patches leaves with another triangle on top than the nearest one
   in model2d_vis (this frame's, freshly resolved) - the opaque triangles painted
   in that order over every sample, then each patch's triangle where it covers the
   sample. A check only: as slow as a resolve. */
static bool
model2d_covers(const model2d_grid_t *g, int t, int i, int j)
{
	const model2d_tri_t *tri = model2d_tris + t;
	float px[3], py[3];
	for (int k = 0; k < 3; k++) {
		px[k] = tri->x[k] / g->unit - g->x0 - 0.5f;
		py[k] = tri->y[k] / g->unit - g->y0 - 0.5f;
	}
	const float area = (px[1] - px[0]) * (py[2] - py[0]) - (py[1] - py[0]) * (px[2] - px[0]);
	if (fabsf(area) < 1e-8f)
		return false;
	const float inv = 1.f / area, x = (float)i, y = (float)j;
	const float w0 = ((py[1] - py[2]) * x + (px[2] - px[1]) * y + (px[1] * py[2] - py[1] * px[2])) * inv;
	const float w1 = ((py[2] - py[0]) * x + (px[0] - px[2]) * y + (px[2] * py[0] - py[2] * px[0])) * inv;
	return w0 >= -1e-6f && w1 >= -1e-6f && 1.f - w0 - w1 >= -1e-6f;
}

static int
model2d_check(const model2d_grid_t *g, const int *order, int count, const model2d_run_t *patches, int num_patches)
{
	if (g->step != 1)
		return -1;
	const int box[4] = { 0, 0, g->nx - 1, g->ny - 1 };
	for (int s = 0; s < g->nx * g->ny; s++)
		model2d_paint[s] = -1;
	for (int k = 0; k < count; k++)
		if (!model2d_tris[order[k]].blend)
			model2d_raster_paint(g, order[k], box);
	for (int k = 0; k < num_patches; k++)
		for (int i = patches[k].i0; i < patches[k].i1; i++)
			if (model2d_covers(g, patches[k].tri, i, patches[k].row))
				model2d_paint[patches[k].row * g->nx + i] = patches[k].tri;
	int wrong = 0;
	for (int s = 0; s < g->nx * g->ny; s++)
		wrong += model2d_paint[s] != model2d_vis[s];
	return wrong;
}

// runs of pixels in rows (model2d_resolve's patches, the blended ones over them),
// each its triangle cut to those pixels
static void
model2d_emit_runs(const model2d_grid_t *g, const model2d_run_t *runs, int num)
{
	const bool had_clip = clip_enable;
	const clipRect_t saved = clip_rect;
	for (int k = 0; k < num; k++) {
		clipRect_t r;
		r.left = g->x0 + runs[k].i0;
		r.right = g->x0 + runs[k].i1;
		r.top = g->y0 + runs[k].row;
		r.bottom = r.top + 1;
		if (had_clip) {
			r.left = max(r.left, saved.left);
			r.right = min(r.right, saved.right);
			r.top = max(r.top, saved.top);
			r.bottom = min(r.bottom, saved.bottom);
			if (r.left >= r.right || r.top >= r.bottom)
				continue;
		}
		clip_rect = r;
		clip_enable = true;
		enqueue_triangle_clipped(model2d_tris + runs[k].tri);
	}
	clip_rect = saved;
	clip_enable = had_clip;
}

/* WHAT WAS RESOLVED, KEPT (etl_hud_models_cache; review_day/fixes/head14). The
   HUD head costs ~1-2 ms of main-thread CPU a frame to resolve at 1080p (review
   of head13), and four times the samples at 4K, while from one frame to the next
   its corners move by a fraction of a pixel (an idle animation at 10 frames a
   second, the view fixed). Kept per scene box: the key (models, skins, flags, the
   sample grid, the clip), the triangles' ids and corners when resolved, and the
   result (order, patches, blended runs over them). Used again while the key and
   the ids are the same and no corner has moved more than etl_hud_models_cache
   pixels; drawn with this frame's triangles. */
#define MODEL2D_CACHE_SLOTS     2
#define MODEL2D_CACHE_ENTS      16
typedef struct {
	int             num_ents, flags, regseq;
	struct { qhandle_t model, skin; int flags; } ents[MODEL2D_CACHE_ENTS];
	int             x0, y0, nx, ny, step;
	float           unit;
	int             clip, clip_l, clip_r, clip_t, clip_b;
} model2d_key_t;

typedef struct {
	bool            valid, edges_full;
	unsigned        used;
	float           last_drift;     // the last frame's drift from what was resolved
	model2d_key_t   key;
	int             num_tris, count, num_patches, num_overs, patch_px;
	uint32_t        ids[MODEL2D_MAX_TRIS];
	float           xy[MODEL2D_MAX_TRIS][6];
	int             order[MODEL2D_MAX_TRIS];
	model2d_run_t   patches[MODEL2D_MAX_PATCHES], overs[MODEL2D_MAX_OVERS];
} model2d_cache_t;

static model2d_cache_t  model2d_cache[MODEL2D_CACHE_SLOTS];
static unsigned         model2d_cache_clock;
/* A triangle turning to face the camera, or away, at an outline changes the list
   from one frame to the next (in most frames). Both lists are in id order, so they
   are matched one to one (model2d_cache_map: the kept one's -> this frame's, -1
   gone). One that has turned away is left out of the kept order; one that has
   just turned to face the camera is still edge-on - at most MODEL2D_CACHE_NEW of
   them, each under MODEL2D_CACHE_NEW_AREA pixels - and is drawn first, under the
   rest. More, or larger: resolved again. */
#define MODEL2D_CACHE_NEW       64
#define MODEL2D_CACHE_NEW_AREA  2.0f
static int              model2d_cache_map[MODEL2D_MAX_TRIS];
static int              model2d_cache_new[MODEL2D_CACHE_NEW];

bool
R_DrawModelScene2D_RTX(float x, float y, float w, float h, float fov_x, float fov_y,
                       const entity_t *ents, int num_ents, int flags)
{
	const int light = (flags & MODEL2D_SCENE_ET_LIGHT) ? MODEL2D_LIGHT_ET : MODEL2D_LIGHT_Q3;
	const uint64_t t0 = Sys_Microseconds();
	int num_tris = 0;
	bool any = false;
	for (int e = 0; e < num_ents; e++) {
		const int n = model2d_collect(x, y, w, h, fov_x, fov_y, ents + e, light, num_tris,
		                              (flags & MODEL2D_SCENE_BLEND) != 0, (flags & MODEL2D_SCENE_EXACT) != 0, flags);
		if (n < 0)
			continue;
		any = true;
		for (int t = num_tris; t < n; t++)
			model2d_tris[t].id |= (uint32_t)(e & 255) << 24;
		num_tris = n;
	}
	if (!any || draw.alpha_scale == 0.f || num_tris == 0)
		return any;
	// (painter's order, model2d_resolve's start: sorted below where resolved)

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

	/* EXACT NOT POSSIBLE: a sample every few pixels (a box over 512 pixels) or a 2D
	   scale - said once (review of head13: it did nothing, silently) */
	if ((flags & MODEL2D_SCENE_EXACT) && (g.step != 1 || g.unit != 1.f)) {
		static bool warned;
		if (!warned) {
			warned = true;
			Com_WPrintf("R_DrawModelScene2D: exact pixels skipped (box %d x %d px, a sample every %d px, 2D scale %.2f): "
			            "drawing order only (said once)\n", pw, ph, g.step, g.unit);
		}
	}

	// the kept result (etl_hud_models_cache)
	const float keep_px = cvar_etl_hud_models_cache ? cvar_etl_hud_models_cache->value : 0.f;
	model2d_cache_t *c = NULL;
	bool hit = false;
	int num_new = 0, num_gone = 0;
	float drift = -1.f;
	model2d_keep_hidden = keep_px > 0.f;
	if (keep_px > 0.f && num_ents <= MODEL2D_CACHE_ENTS) {
		model2d_key_t key;
		memset(&key, 0, sizeof(key));
		key.num_ents = num_ents;
		key.flags = flags;
		key.regseq = registration_sequence;
		for (int e = 0; e < num_ents; e++) {
			key.ents[e].model = ents[e].model;
			key.ents[e].skin = ents[e].skin;
			key.ents[e].flags = ents[e].flags;
		}
		key.x0 = g.x0; key.y0 = g.y0; key.nx = g.nx; key.ny = g.ny; key.step = g.step; key.unit = g.unit;
		key.clip = clip_enable;
		if (clip_enable) {
			key.clip_l = clip_rect.left; key.clip_r = clip_rect.right;
			key.clip_t = clip_rect.top; key.clip_b = clip_rect.bottom;
		}
		for (int k = 0; k < MODEL2D_CACHE_SLOTS && !c; k++)
			if (model2d_cache[k].valid && !memcmp(&model2d_cache[k].key, &key, sizeof(key)))
				c = &model2d_cache[k];
		if (!c) {
			c = &model2d_cache[0];
			for (int k = 1; k < MODEL2D_CACHE_SLOTS; k++)
				if (!model2d_cache[k].valid || model2d_cache[k].used < c->used)
					c = &model2d_cache[k];
			c->valid = false;
			c->key = key;
		}
		c->used = ++model2d_cache_clock;
		if (c->valid) {
			const float area_max = MODEL2D_CACHE_NEW_AREA * 2.f * g.unit * g.unit;
			int i = 0, j = 0;
			float d = 0.f;
			bool ok = true;
			num_new = num_gone = 0;
			while (ok && (i < c->num_tris || j < num_tris)) {
				if (j == num_tris || (i < c->num_tris && c->ids[i] < model2d_tris[j].id)) {
					model2d_cache_map[i++] = -1;
					num_gone++;
				} else if (i == c->num_tris || model2d_tris[j].id < c->ids[i]) {
					const model2d_tri_t *tri = model2d_tris + j;
					const float a2 = fabsf((tri->x[1] - tri->x[0]) * (tri->y[2] - tri->y[0]) - (tri->y[1] - tri->y[0]) * (tri->x[2] - tri->x[0]));
					if (num_new >= MODEL2D_CACHE_NEW || a2 > area_max)
						ok = false;
					else
						model2d_cache_new[num_new++] = j++;
				} else {
					const model2d_tri_t *tri = model2d_tris + j;
					const float *o = c->xy[i];
					for (int k = 0; k < 3; k++)
						d = max(d, max(fabsf(tri->x[k] - o[k]), fabsf(tri->y[k] - o[3 + k])));
					model2d_cache_map[i++] = j++;
				}
			}
			/* SETTLED: the head has stopped (an animation's last frame held, the
			   limbo panel's still head) where it is not what was resolved - resolved
			   once more, so a head that stands still is exact (review_day/fixes/
			   head14: kept, a held pose showed the order of a few frames before for
			   as long as it was held) */
			if (ok) {
				drift = d / g.unit;
				hit = drift <= keep_px && !(drift > 0.01f && fabsf(drift - c->last_drift) < 1e-4f);
			}
			c->last_drift = hit ? drift : 0.f;
		}
	}

	const uint64_t t1 = Sys_Microseconds();
	int count = num_tris;
	model2d_num_edges = 0;
	model2d_edges_full = false;
	model2d_num_patches = 0;
	model2d_num_overs = 0;
	model2d_patch_px = 0;
	model2d_patches_full = false;
	model2d_exact = (flags & MODEL2D_SCENE_EXACT) != 0;
	model2d_paint_box[0] = model2d_paint_box[1] = 0;
	model2d_paint_box[2] = model2d_paint_box[3] = -1;
	static int painter[MODEL2D_MAX_TRIS];
	const bool check = cvar_etl_hud_models_stats && cvar_etl_hud_models_stats->integer > 3;
	if (!hit || check)
		qsort(model2d_order, num_tris, sizeof(model2d_order[0]), model2d_cmp);
	if (check)
		memcpy(painter, model2d_order, sizeof(int) * num_tris);
	if (hit) {
		count = 0;
		for (int k = 0; k < num_new; k++)
			model2d_order[count++] = model2d_cache_new[k];
		for (int k = 0; k < c->count; k++)
			if (model2d_cache_map[c->order[k]] >= 0)
				model2d_order[count++] = model2d_cache_map[c->order[k]];
		model2d_edges_full = c->edges_full;
		for (int k = 0; k < c->num_patches; k++)
			if (model2d_cache_map[c->patches[k].tri] >= 0) {
				model2d_patch[model2d_num_patches] = c->patches[k];
				model2d_patch[model2d_num_patches++].tri = model2d_cache_map[c->patches[k].tri];
			}
		for (int k = 0; k < c->num_overs; k++)
			if (model2d_cache_map[c->overs[k].tri] >= 0) {
				model2d_over[model2d_num_overs] = c->overs[k];
				model2d_over[model2d_num_overs++].tri = model2d_cache_map[c->overs[k].tri];
			}
		model2d_patch_px = c->patch_px;
	} else {
		model2d_resolve(&g, num_tris, &count);
		if (c) {
			c->valid = true;
			c->last_drift = 0.f;
			c->num_tris = num_tris;
			for (int t = 0; t < num_tris; t++) {
				const model2d_tri_t *tri = model2d_tris + t;
				c->ids[t] = tri->id;
				for (int k = 0; k < 3; k++) {
					c->xy[t][k] = tri->x[k];
					c->xy[t][3 + k] = tri->y[k];
				}
			}
			c->count = count;
			memcpy(c->order, model2d_order, sizeof(int) * count);
			c->edges_full = model2d_edges_full;
			c->num_patches = model2d_num_patches;
			memcpy(c->patches, model2d_patch, sizeof(model2d_run_t) * model2d_num_patches);
			c->num_overs = model2d_num_overs;
			memcpy(c->overs, model2d_over, sizeof(model2d_run_t) * model2d_num_overs);
			c->patch_px = model2d_patch_px;
		}
	}
	const uint64_t t2 = Sys_Microseconds();
	int wrong = -2;
	if (check && !model2d_edges_full) {
		// what will be drawn, kept aside; a fresh resolve for the truth; restored
		static int s_order[MODEL2D_MAX_TRIS];
		static model2d_run_t s_patch[MODEL2D_MAX_PATCHES], s_over[MODEL2D_MAX_OVERS];
		const int s_count = count, s_np = model2d_num_patches, s_no = model2d_num_overs, s_px = model2d_patch_px;
		memcpy(s_order, model2d_order, sizeof(int) * count);
		memcpy(s_patch, model2d_patch, sizeof(model2d_run_t) * s_np);
		memcpy(s_over, model2d_over, sizeof(model2d_run_t) * s_no);
		memcpy(model2d_order, painter, sizeof(int) * num_tris);
		int fresh = num_tris;
		model2d_resolve(&g, num_tris, &fresh);
		if (!model2d_edges_full)
			wrong = model2d_check(&g, s_order, s_count, s_patch, s_np);
		memcpy(model2d_order, s_order, sizeof(int) * s_count);
		memcpy(model2d_patch, s_patch, sizeof(model2d_run_t) * s_np);
		memcpy(model2d_over, s_over, sizeof(model2d_run_t) * s_no);
		count = s_count;
		model2d_num_patches = s_np;
		model2d_num_overs = s_no;
		model2d_patch_px = s_px;
		model2d_edges_full = hit ? c->edges_full : model2d_edges_full;
	}
	const int queued = num_stretch_pics;
	model2d_emit(count);
	if (!model2d_edges_full) {
		model2d_emit_runs(&g, model2d_patch, model2d_num_patches);
		model2d_emit_runs(&g, model2d_over, model2d_num_overs);
	}
	const uint64_t t3 = Sys_Microseconds();
	/* MORE ORDER PAIRS THAN THERE IS ROOM FOR: the scene falls back to painter's
	   order (the helmet's liner over the face again). Said, at most every 5 s
	   (review of combo, M4: it was silent). */
	if (model2d_edges_full && !hit) {
		static unsigned last_warn;
		const unsigned now = Sys_Milliseconds();
		if (!last_warn || now - last_warn > 5000) {
			last_warn = now;
			Com_WPrintf("R_DrawModelScene2D: more than %d order pairs (%d triangles, %d x %d samples, step %d): drawn in painter's order\n",
			            MODEL2D_MAX_EDGES, num_tris, g.nx, g.ny, g.step);
		}
	}
	if (cvar_etl_hud_models_stats && cvar_etl_hud_models_stats->integer > 0)
		Com_Printf("model2d scene: box %.0f %.0f %.0f %.0f, %d models, %d tris, %d drawn, %d quads, grid %d x %d step %d, "
		           "%d pairs%s, %d patches %d px%s %d over, paint %d x %d, %s drift %.2f new %d gone %d, wrong %d, us collect %u resolve %u emit %u\n",
		           x, y, w, h, num_ents, num_tris, count, num_stretch_pics - queued, g.nx, g.ny, g.step,
		           hit ? 0 : model2d_num_edges, model2d_edges_full ? " (FULL)" : "",
		           model2d_num_patches, model2d_patch_px, model2d_patches_full ? " (FULL)" : "", model2d_num_overs,
		           hit ? 0 : max(model2d_paint_box[2] - model2d_paint_box[0] + 1, 0), hit ? 0 : max(model2d_paint_box[3] - model2d_paint_box[1] + 1, 0),
		           !c ? "nocache" : hit ? "hit" : "miss", drift, num_new, num_gone, wrong,
		           (unsigned)(t1 - t0), (unsigned)(t2 - t1), (unsigned)(t3 - t2));
	if (cvar_etl_hud_models_stats && cvar_etl_hud_models_stats->integer > 2 && !hit)
		Com_Printf("model2d resolve us: clear %u raster %u order %u paint %u runs %u\n", (unsigned)model2d_us[0],
		           (unsigned)model2d_us[1], (unsigned)model2d_us[2], (unsigned)model2d_us[3], (unsigned)model2d_us[4]);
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
