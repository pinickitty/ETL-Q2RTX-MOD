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

#include "vkpt.h"
#include "material.h"
#include "q3deform.h"
#include "conversion.h"
#include "common/q3shader.h"

/* QUAKE III SURFACES THAT MOVE (deformVertexes wave / bulge / move).

   Quake III moved these vertices on the CPU every frame (RB_DeformTessGeometry):
   q3dm4's spine tubes pulse along their length (bulge), banners and flags ripple
   (wave), the bot lamps bob (move). The path tracer's world is one static
   acceleration structure, so instead each such shader's world faces are taken
   out of it (bsp_mesh.c collect_surfaces hands their triangles here) and drawn
   as a MODEL built in memory: the deformation evaluated at a number of frames
   over one period and stored as vertex-animation frames, plus an entity each
   frame that picks the two frames either side of the time
   (vkpt_q3_deform_entities). The animated-model path does the rest, on both
   renderers: the per-frame acceleration structure, the motion vectors DLSS
   needs, the material.

   A model's meshes are one per (material, cluster): a model instance has ONE
   cluster for its light list (fill_model_instance), and a tube crossing a room
   crosses several.

   A "move" deform is not baked into the frames. It shifts every vertex of the
   shader by the same amount, so it is the entity's ORIGIN instead, evaluated
   at the frame's time (Q3Shader_MoveOffset, the clock client q3lamps.c moves
   the skull lamps' light with). The frames then only have to cover the waves
   that bend the surface. Baked together, the skull lamp jets' 9 Hz wave
   (bot_flare2: wave 100 sin 0 1 0 9) shared one 20 s loop with the lamp's
   10 s / 20 s bob. The loop was capped at DEFORM_MAX_FRAMES, which sampled the
   wave at 6.4 frames a second and aliased it down to a slow wobble (Matt,
   2026-11-18). Quake III ran a wave after a move on the moved position, so its
   spread phase drifted with the bob (+-2% of the jets' frequency); that is
   dropped. A shader that only moves (the skull, pipe and wings) is one still
   frame.

   The shading follows the motion. Each frame's normal is the face's own plus
   how far the deformation has tipped the surface there - the smoothed face
   normal now minus the same at rest - which Quake III never did: its lightmap
   could not move.

   A light moves along when its shader only moves (one still frame): q3dm16's
   ceiling lamps (bot_lampx) have their tile, bot_light (q3map_surfacelight
   200), on the same bob as the brackets round it, and with the tile left in
   the world the fixture swam away from its light (Matt, 2026-11-22). The
   world's light polys for its faces are made as ever, then handed to the model
   (vkpt_q3_deform_take_lights) and carried by the origin as a model's lights.
   A light whose surface also bends would need its polys per frame: it stays.

   Collision is untouched; as in Quake III the deformation is only drawn. Not
   moved: liquids, lights that bend, see-through surfaces other than pure
   additive glows (the bot lamps' jets), brush models. pt_q3_deform 0
   (read at map load) leaves them all in the world, still, as before.

   THE CORNERS' OWN LIGHT goes along. An Enemy Territory cut-out the game
   lights by its corners alone, and a tuft of its foliage, carry that light in
   the spare half of each corner's custom field (bsp_mesh.c create_poly
   corner_fade, constants.h THE CORNER CHANNEL), which q3_compose.glsl reads
   back through the visibility buffer. A model's triangles have the same half
   free beside their motion, so each vertex keeps its corner's
   (maliasmesh_t.corner_w): vertex_buffer.c puts it in the model's triangles,
   instance_geometry.comp carries it into the frame's, and a swaying tree or
   plant is lit as the game lights it while it sways: without it raid_final's
   trees swayed at the trace's dark level (2026-12-17). Only those two lights
   come: the half's other uses - the vertex alpha, a decal's or a pane's light
   - a moved face never had here, and still has not.

   THE QUADS THAT TURN (pt_q3_autosprite2, read at map load; 0 = they stand
   still in the world, as before). deformVertexes autosprite2 turns each quad
   of the shader round its long axis to face the eye (GL1 Autosprite2Deform):
   stiglitz_b1's 485 hillside trees (textures/stiglitz/tree1_dark/_med/_light)
   are single upright cards 128 wide, compiled facing x or y. Left as they
   were built, the camera of the map's first view sees the copse by the
   waterfall at 53-65% of its width and the second view's tree by the roof at
   31%: tall dark slivers where the game draws round crowns. An upright axis
   turns with the view's yaw alone (the axis crossed with the view direction
   is level whatever the pitch), so the turn is baked like a wave: TURN_FRAMES
   frames over a whole turn of the yaw, frame k with the view looking along
   yaw 360 k / TURN_FRAMES, and the entity picks the two either side of the
   view's yaw instead of the time. Each quad is turned round the middle of
   its own diagonal so that the face's own front looks back along the view -
   which is where GL1's re-projection puts it too (its texture is never seen
   mirrored). A quad whose long axis does not stand upright, or a triangle
   that is not half a rectangle, stays as it was built. Lights and shaders
   that also wave are left alone. The world's faces come cut at its leaves
   (bsp_q3.c clip_world_to_leaves): a piece of a card is not half of ITS
   rectangle, so it takes its card's middle and front from the face
   (mface_t.q3_turn, A CARD CUT IN PIECES STILL TURNS WHOLE there), and all
   the pieces of a card turn round that one axis, together. stiglitz_b1 had
   208 of its 485 cards cut, which tore as they turned (2026-12-19). */

#ifndef Vector2Copy
#define Vector2Copy(a, b)       ((b)[0] = (a)[0], (b)[1] = (a)[1])
#endif

#define DEFORM_MAX_MODELS       16
#define DEFORM_MAX_MESHES       255     // entity_hash_t.mesh is 8 bits
#define DEFORM_STEPS_PER_CYCLE  16      // frames per period of the fastest wave
#define DEFORM_MIN_FRAMES       8
#define DEFORM_MAX_FRAMES       128
#define DEFORM_MAX_PERIOD       60.f    // seconds; past it two waves share no period
#define DEFORM_ENTITY_ID        0x3ffe  // entity_hash_t.entity is 14 bits; the model tells them apart
#define DEFORM_WELD_GRID        8.f     // positions closer than 1/8 unit smooth together
#define TURN_FRAMES             64      // frames over a whole turn of the view's yaw (THE QUADS THAT TURN)

static cvar_t *cvar_pt_q3_deform = NULL;
static cvar_t *cvar_pt_q3_deform_mb = NULL;
static cvar_t *cvar_pt_q3_autosprite2 = NULL;

typedef struct {
	vec3_t                  pos[3];
	vec2_t                  uv[3];
	vec3_t                  normal[3];
	vec3_t                  tangent[3];
	const pbr_material_t    *material;
	const q3shader_t        *shader;
	int                     cluster;
	uint32_t                texture_flags;  // the face's, as collect_surfaces made them (TEXTURE_FLAG_ET_FOLIAGE)
	uint16_t                corner_w[3];    // its corners' own light, as halves; 0 = none (THE CORNERS' OWN LIGHT)
	// THE QUADS THAT TURN: whether it does, the middle of its quad it turns
	// round, and the yaw its face's own front looks along (radians)
	bool                    turns;
	vec3_t                  pivot;
	float                   front;
} deform_tri_t;

static deform_tri_t *s_tris = NULL;
static int s_num_tris = 0, s_alloc_tris = 0;
static bool s_collecting = false;
static bool s_turning = false;     // pt_q3_autosprite2 at this map's load

typedef struct {
	model_t                 *model;
	const maliasmesh_t      *meshes;    // what the slot held when built: still ours?
	float                   period;     // seconds the frames cover; 0 = one still frame
	int                     *clusters;  // per mesh, in the model's hunk
	int                     num_deforms;
	q3deform_t              deforms[Q3S_MAX_DEFORMS];  // the shader's, for its move (the origin)
	const q3shader_t        *shader;
	// its faces' light polys at rest (vkpt_q3_deform_take_lights), Z memory the
	// model's light_polys points at
	light_poly_t            *lights;
	int                     num_lights;
	// TEXTURE_FLAG_ET_FOLIAGE when every face it took is an Enemy Territory
	// foliage tuft (build_model), for its instances (vkpt_q3_deform_texture_flags)
	uint32_t                texture_flags;
	// its frames are a turn of the view's yaw, not a period of time (THE
	// QUADS THAT TURN)
	bool                    turns;
} deform_model_t;

static deform_model_t s_models[DEFORM_MAX_MODELS];
static int s_num_models = 0;

static bool model_alive(const deform_model_t *dm);

static void register_cvars(void)
{
	if (cvar_pt_q3_deform)
		return;

	// 1 = Quake III surfaces with deformVertexes wave/bulge/move move; 0 = drawn
	// still in the world, as before. Read at map load.
	cvar_pt_q3_deform = Cvar_Get("pt_q3_deform", "1", 0);

	// Most memory one moving shader's frames may take on the GPU, in MB; fewer
	// frames (coarser motion) past it. Read at map load.
	cvar_pt_q3_deform_mb = Cvar_Get("pt_q3_deform_mb", "48", 0);

	// 1 = autosprite2 quads turn round their long axis to face the eye, as
	// in the game (THE QUADS THAT TURN); 0 = they stand as built, as before.
	// Read at map load.
	cvar_pt_q3_autosprite2 = Cvar_Get("pt_q3_autosprite2", "0", 0);
}

void vkpt_q3_deform_reset(void)
{
	// the models themselves go with the map, through MOD_FreeUnused; their
	// light polys are ours, so a model still about lets go of them first
	for (int i = 0; i < s_num_models; i++)
	{
		deform_model_t *dm = s_models + i;
		if (dm->lights && model_alive(dm) && dm->model->light_polys == dm->lights)
		{
			dm->model->light_polys = NULL;
			dm->model->num_light_polys = 0;
		}
		Z_Free(dm->lights);
	}
	memset(s_models, 0, sizeof(s_models));
	s_num_models = 0;

	Z_Free(s_tris);
	s_tris = NULL;
	s_num_tris = s_alloc_tris = 0;
	s_collecting = false;
	s_turning = false;
}

void vkpt_q3_deform_begin(const bsp_t *bsp)
{
	register_cvars();
	vkpt_q3_deform_reset();
	s_collecting = bsp && bsp->q3 && cvar_pt_q3_deform->integer != 0;
	s_turning = s_collecting && cvar_pt_q3_autosprite2->integer != 0;
}

/*
=================
THE DEFORMATIONS, as RB_DeformTessGeometry applies them
=================
*/

// The time one deform repeats over; 0 if it does not move.
static float deform_period(const q3deform_t *d)
{
	switch (d->type)
	{
	case Q3DEFORM_WAVE:
	case Q3DEFORM_MOVE:
		if (d->wave.func == Q3WAVE_NONE || d->wave.func == Q3WAVE_NOISE)
			return 0.f;
		if (d->wave.freq == 0.f || d->wave.amp == 0.f)
			return 0.f;
		if (d->type == Q3DEFORM_MOVE && VectorLength(d->move) == 0.f)
			return 0.f;
		return 1.f / fabsf(d->wave.freq);
	case Q3DEFORM_BULGE:
		if (d->bulge_speed == 0.f || d->bulge_height == 0.f)
			return 0.f;
		return 2.f * (float)M_PI / fabsf(d->bulge_speed);
	}
	return 0.f;
}

static bool shader_moves(const q3shader_t *q3)
{
	for (int i = 0; i < q3->num_deforms; i++)
		if (deform_period(&q3->deforms[i]) > 0.f)
			return true;
	return false;
}

// autosprite2, and no other move (THE QUADS THAT TURN)
static bool shader_turns(const q3shader_t *q3)
{
	return s_turning && q3->deform_autosprite2 && !shader_moves(q3);
}

// The period the vertex-animation frames have to cover for one deform: a move
// is the entity's origin, not the frames' (see the top of the file).
static float frame_period(const q3deform_t *d)
{
	return (d->type == Q3DEFORM_MOVE) ? 0.f : deform_period(d);
}

/* The time every deform the frames carry comes back round in (not the moves:
   frame_period), and the shortest single period among them; 0 for a shader that
   only moves. Two waves (protobanner: .2 and .7 Hz) share the shortest whole
   number of both cycles, up to 8 of the first (10 s there); with no such number
   the frames cover the slowest, and the faster one jumps a little where they
   loop. */
static float shader_period(const q3shader_t *q3, float *fastest)
{
	float period = 0.f, fast = 0.f;

	for (int i = 0; i < q3->num_deforms; i++)
	{
		const float p = frame_period(&q3->deforms[i]);
		if (p <= 0.f)
			continue;
		if (fast == 0.f || p < fast)
			fast = p;
		if (period == 0.f)
		{
			period = p;
			continue;
		}

		float common = 0.f;
		for (int m = 1; m <= 8 && m * period <= DEFORM_MAX_PERIOD; m++)
		{
			const float cycles = m * period / p;
			if (cycles >= 0.98f && fabsf(cycles - roundf(cycles)) < 0.02f)
			{
				common = m * period;
				break;
			}
		}
		period = (common > 0.f) ? common : max(period, p);
	}

	*fastest = fast;
	return period;
}

// A vertex moved by the shader's deforms at `time`, each reading the position
// the one before it left (as Quake III's run in place) and the rest normal.
// Moves are left out: they are the entity's origin.
static void deform_point(const q3shader_t *q3, const vec3_t in, const vec3_t normal, const vec2_t st,
                         float time, vec3_t out)
{
	VectorCopy(in, out);

	for (int i = 0; i < q3->num_deforms; i++)
	{
		const q3deform_t *d = &q3->deforms[i];

		switch (d->type)
		{
		case Q3DEFORM_WAVE: {
			// with no frequency Quake III takes the wave once for the whole
			// surface (EvalWaveForm), without the spread
			q3wave_t w = d->wave;
			if (w.freq != 0.f)
				w.phase += (out[0] + out[1] + out[2]) * d->spread;
			VectorMA(out, Q3Shader_EvalWave(&w, time), normal, out);
			break;
		}
		case Q3DEFORM_BULGE: {
			const float s = sinf(st[0] * d->bulge_width + time * d->bulge_speed) * d->bulge_height;
			VectorMA(out, s, normal, out);
			break;
		}
		case Q3DEFORM_MOVE:
			// vkpt_q3_deform_entities puts it in the origin
			break;
		}
	}
}

/*
=================
COLLECTING THE FACES
=================
*/

bool vkpt_q3_deform_wants(const pbr_material_t *material, uint32_t material_id, int surf_flags)
{
	if (!s_collecting || !material)
		return false;

	// a liquid, glass or see-through face is drawn by paths a model does not take
	if (surf_flags & (SURF_WARP | SURF_FLOWING | SURF_SKY | SURF_NODRAW))
		return false;
	/* A see-through glow (q3_additive, alpha 0 on a model too: main.c
	   fill_model_instance) rides along as well, so the flying skull lamps'
	   jets (bot_flare2) stay on the lamp. No light material gets here, see
	   material.c travelling_glow. */
	const bool glow_only = MAT_IsKind(material_id, MATERIAL_KIND_TRANSPARENT) && material->q3_additive;
	if (!MAT_IsKind(material_id, MATERIAL_KIND_REGULAR) && !MAT_IsKind(material_id, MATERIAL_KIND_CHROME) && !glow_only)
		return false;
	// the model draws with the material's own flags, so collect_surfaces must
	// not have changed the face's kind from them
	if ((material->flags & MATERIAL_KIND_MASK) != (material_id & MATERIAL_KIND_MASK))
		return false;

	const q3shader_t *q3 = MAT_Q3Shader(material);
	if (!q3)
		return false;
	// a light that turned would leave its light polys behind
	if (shader_turns(q3))
		return !(material_id & MATERIAL_FLAG_LIGHT);
	if (!shader_moves(q3))
		return false;

	/* A light comes only if the shader just moves: one still frame, so its
	   light polys (vkpt_q3_deform_take_lights) need nothing but the origin. One
	   that bends as well would leave them behind; a light style the model would
	   not draw. */
	if (material_id & MATERIAL_FLAG_LIGHT)
	{
		float fastest = 0.f;
		if (shader_period(q3, &fastest) > 0.f || (material_id & MATERIAL_LIGHT_STYLE_MASK))
			return false;
	}
	return true;
}

// shader/utils.glsl decode_normal, the other half of bsp_mesh.c encode_normal
static void decode_normal(uint32_t enc, vec3_t n)
{
	float x = (float)(enc & 0xffffu) / 65535.f * 2.f - 1.f;
	float y = (float)(enc >> 16) / 65535.f * 2.f - 1.f;
	const float z = 1.f - fabsf(x) - fabsf(y);

	if (z < 0.f)
	{
		const float ox = x;
		x = (1.f - fabsf(y)) * (ox >= 0.f ? 1.f : -1.f);
		y = (1.f - fabsf(ox)) * (y >= 0.f ? 1.f : -1.f);
	}

	VectorSet(n, x, y, z);
	if (VectorNormalize(n) == 0.f)
		VectorSet(n, 0.f, 0.f, 1.f);
}

/* A corner's own light, as the world's triangle has it: the half in the spare
   w of its custom field (custom_zw: z | w << 16; bsp_mesh.c create_poly). Kept
   where it is a cut-out's own light or a foliage tuft's - at or under
   Q3_OWN_LIGHT_BELOW, constants.h - and 0 for any other use of that half. */
static uint16_t corner_own_light(uint32_t custom_zw)
{
	const uint16_t w = (uint16_t)(custom_zw >> 16);
	return (halfToFloat(w) <= (float)Q3_OWN_LIGHT_BELOW) ? w : 0;
}

/* An autosprite2 triangle: half a rectangle, cut along its diagonal. Its
   longest edge is that diagonal, whose middle is the quad's middle; the longer
   of the other two is the quad's long axis. It turns when that axis stands
   upright, within about 8 degrees (THE QUADS THAT TURN); its front is the
   face's normal on the side its corners' normals are, level. */
static void turn_setup(deform_tri_t *t)
{
	vec3_t e[3], fn, vn;
	float len[3];

	t->turns = false;
	VectorClear(t->pivot);
	t->front = 0.f;

	for (int i = 0; i < 3; i++)
	{
		VectorSubtract(t->pos[(i + 1) % 3], t->pos[i], e[i]);
		len[i] = VectorLength(e[i]);
	}
	int d = 0;
	for (int i = 1; i < 3; i++)
		if (len[i] > len[d])
			d = i;
	const int a = (d + 1) % 3, b = (d + 2) % 3;    // the sides, meeting at the right angle
	if (!(len[a] > 0.f) || !(len[b] > 0.f))
		return;
	if (fabsf(DotProduct(e[a], e[b])) > 0.02f * len[a] * len[b])
		return;
	const int major = (len[a] >= len[b]) ? a : b;
	if (fabsf(e[major][2]) < 0.99f * len[major])
		return;

	CrossProduct(e[0], e[1], fn);
	VectorAdd(t->normal[0], t->normal[1], vn);
	VectorAdd(vn, t->normal[2], vn);
	if (DotProduct(fn, vn) < 0.f)
		VectorInverse(fn);
	if (!(fn[0] * fn[0] + fn[1] * fn[1] > 0.f))
		return;

	VectorAdd(t->pos[d], t->pos[(d + 1) % 3], t->pivot);
	VectorScale(t->pivot, 0.5f, t->pivot);
	t->front = atan2f(fn[1], fn[0]);
	t->turns = true;
}

void vkpt_q3_deform_collect(const pbr_material_t *material, const VboPrimitive *prims, int count, const mface_t *face)
{
	if (!s_collecting || count <= 0)
		return;

	const q3shader_t *q3 = MAT_Q3Shader(material);
	if (!q3)
		return;

	if (s_num_tris + count > s_alloc_tris)
	{
		s_alloc_tris = max(s_alloc_tris * 2, s_num_tris + count + 1024);
		s_tris = Z_Realloc(s_tris, sizeof(deform_tri_t) * s_alloc_tris);
	}

	for (int i = 0; i < count; i++)
	{
		const VboPrimitive *p = prims + i;
		deform_tri_t *t = s_tris + s_num_tris++;

		VectorCopy(p->pos0, t->pos[0]);
		VectorCopy(p->pos1, t->pos[1]);
		VectorCopy(p->pos2, t->pos[2]);
		Vector2Copy(p->uv0, t->uv[0]);
		Vector2Copy(p->uv1, t->uv[1]);
		Vector2Copy(p->uv2, t->uv[2]);
		for (int c = 0; c < 3; c++)
		{
			decode_normal(p->normals[c], t->normal[c]);
			decode_normal(p->tangents[c], t->tangent[c]);
		}
		t->material = material;
		t->shader = q3;
		t->cluster = p->cluster;
		t->texture_flags = p->texture_flags;
		t->corner_w[0] = corner_own_light(p->custom0[1]);
		t->corner_w[1] = corner_own_light(p->custom1[1]);
		t->corner_w[2] = corner_own_light(p->custom2[1]);
		if (shader_turns(q3) && face && face->q3_turn)
		{
			// its card's, cut or whole (THE QUADS THAT TURN)
			t->turns = face->q3_turn == 1;
			VectorCopy(face->q3_turn_pivot, t->pivot);
			t->front = face->q3_turn_front;
			if (!t->turns)
			{
				VectorClear(t->pivot);
				t->front = 0.f;
			}
		}
		else if (shader_turns(q3))
			turn_setup(t);
		else
		{
			t->turns = false;
			VectorClear(t->pivot);
			t->front = 0.f;
		}
	}
}

/*
=================
BUILDING THE MODELS
=================
*/

// One corner after welding: the mesh's vertex it became, and its smoothing group.
typedef struct {
	int         mesh;
	int         local;      // index in its mesh
	int         smooth;     // smoothing group
	vec3_t      pos, normal, tangent;
	vec2_t      uv;
	uint16_t    corner_w;   // its corner's own light (THE CORNERS' OWN LIGHT)
	bool        turns;      // THE QUADS THAT TURN: its quad's, as deform_tri_t
	vec3_t      pivot;
	float       front;
} weld_vert_t;

typedef struct {
	const pbr_material_t *material;
	int         cluster;
	int         num_verts, num_tris;
	bool        own_light;  // a vertex of it has its corner's own light
} weld_mesh_t;

typedef struct {
	int         key[3];     // the position on the weld grid
	vec3_t      normal;     // the first corner's, for telling hard edges apart
	int         next;
} smooth_group_t;

static uint32_t hash_ints(const int *v, int n)
{
	uint32_t h = 2166136261u;
	for (int i = 0; i < n; i++)
	{
		h ^= (uint32_t)v[i];
		h *= 16777619u;
	}
	return h ^ (h >> 15);
}

static uint32_t hash_floats(const float *v, int n, uint32_t h)
{
	for (int i = 0; i < n; i++)
	{
		uint32_t b;
		memcpy(&b, &v[i], sizeof(b));
		h ^= b;
		h *= 16777619u;
	}
	return h ^ (h >> 13);
}

static int table_size_for(int count)
{
	int size = 1024;
	while (size < count * 2)
		size <<= 1;
	return size;
}

static void build_model(const q3shader_t *q3, const int *tri_index, int num_tris)
{
	if (s_num_models >= DEFORM_MAX_MODELS)
	{
		Com_WPrintf("q3deform: more than %d moving shaders; %s drawn still\n", DEFORM_MAX_MODELS, q3->name);
		return;
	}

	float fastest = 0.f;
	float period = shader_period(q3, &fastest);
	const double per_frame = (double)num_tris * sizeof(VboPrimitive);
	const bool turning = shader_turns(q3);

	// only moves (the skull lamp's body): one still frame, carried by the origin
	int frames = 1;
	if (turning)
	{
		// a turn of the view's yaw, not a period of time
		const double budget = max(1.0, (double)cvar_pt_q3_deform_mb->value) * 1024.0 * 1024.0;
		frames = TURN_FRAMES;
		if (per_frame * frames > budget)
			frames = max(DEFORM_MIN_FRAMES, (int)(budget / per_frame));
		period = 0.f;
	}
	else if (period > 0.f && fastest > 0.f)
	{
		frames = (int)ceilf(DEFORM_STEPS_PER_CYCLE * period / fastest);
		frames = max(DEFORM_MIN_FRAMES, min(DEFORM_MAX_FRAMES, frames));

		// the GPU keeps every frame of every triangle (VboPrimitive each)
		const double budget = max(1.0, (double)cvar_pt_q3_deform_mb->value) * 1024.0 * 1024.0;
		if (per_frame * frames > budget)
			frames = max(DEFORM_MIN_FRAMES, (int)(budget / per_frame));
	}
	else
	{
		period = 0.f;
	}

	/* MESHES: one per (material, cluster). Past DEFORM_MAX_MESHES a triangle joins
	   the first mesh of its material, lit from that mesh's cluster. */
	weld_mesh_t *meshes = Z_Mallocz(sizeof(weld_mesh_t) * DEFORM_MAX_MESHES);
	int num_meshes = 0;
	int *tri_mesh = Z_Malloc(sizeof(int) * num_tris);

	for (int i = 0; i < num_tris; i++)
	{
		const deform_tri_t *t = s_tris + tri_index[i];
		int m, same_material = -1;
		for (m = 0; m < num_meshes; m++)
		{
			if (meshes[m].material != t->material)
				continue;
			if (same_material < 0)
				same_material = m;
			if (meshes[m].cluster == t->cluster)
				break;
		}
		if (m == num_meshes)
		{
			if (num_meshes < DEFORM_MAX_MESHES)
			{
				meshes[m].material = t->material;
				meshes[m].cluster = t->cluster;
				num_meshes++;
			}
			else
			{
				m = (same_material >= 0) ? same_material : 0;
			}
		}
		tri_mesh[i] = m;
		meshes[m].num_tris++;
	}

	/* WELDING. A mesh's vertex is a corner with the same position, texture
	   coordinate, normal and tangent (bit for bit: a curve's tessellated corners
	   are shared exactly) - and own light: two faces' corners that meet with
	   different light stay two vertices, which the deformation moves alike. A
	   smoothing group is a position on the weld grid with normals within ~37
	   degrees - so a hard edge keeps two - and it is what a frame's face normals
	   are averaged over, across meshes. */
	const int max_verts = num_tris * 3;
	weld_vert_t *verts = Z_Malloc(sizeof(weld_vert_t) * max_verts);
	int num_verts = 0;
	int *corner_vert = Z_Malloc(sizeof(int) * max_verts);

	const int vert_table_size = table_size_for(max_verts);
	int *vert_head = Z_Malloc(sizeof(int) * vert_table_size);
	int *vert_next = Z_Malloc(sizeof(int) * max_verts);
	memset(vert_head, 0xff, sizeof(int) * vert_table_size);

	smooth_group_t *groups = Z_Malloc(sizeof(smooth_group_t) * max_verts);
	int num_groups = 0;
	int *group_head = Z_Malloc(sizeof(int) * vert_table_size);
	memset(group_head, 0xff, sizeof(int) * vert_table_size);

	for (int i = 0; i < num_tris; i++)
	{
		const deform_tri_t *t = s_tris + tri_index[i];
		const int m = tri_mesh[i];

		for (int c = 0; c < 3; c++)
		{
			uint32_t h = hash_floats(t->pos[c], 3, 2166136261u ^ (uint32_t)m);
			h = hash_floats(t->uv[c], 2, h);
			h = hash_floats(t->normal[c], 3, h);
			h = hash_floats(t->tangent[c], 3, h);
			h = (h ^ t->corner_w[c]) * 16777619u;
			if (t->turns)
				h = hash_floats(t->pivot, 3, h);
			const int bucket = (int)(h & (uint32_t)(vert_table_size - 1));

			int v;
			for (v = vert_head[bucket]; v >= 0; v = vert_next[v])
			{
				const weld_vert_t *w = verts + v;
				if (w->mesh == m && VectorCompare(w->pos, t->pos[c]) && w->uv[0] == t->uv[c][0] && w->uv[1] == t->uv[c][1]
					&& VectorCompare(w->normal, t->normal[c]) && VectorCompare(w->tangent, t->tangent[c])
					&& w->corner_w == t->corner_w[c]
					&& w->turns == t->turns && VectorCompare(w->pivot, t->pivot))
					break;
			}

			if (v < 0)
			{
				v = num_verts++;
				weld_vert_t *w = verts + v;
				w->mesh = m;
				w->local = meshes[m].num_verts++;
				VectorCopy(t->pos[c], w->pos);
				VectorCopy(t->normal[c], w->normal);
				VectorCopy(t->tangent[c], w->tangent);
				Vector2Copy(t->uv[c], w->uv);
				w->corner_w = t->corner_w[c];
				w->turns = t->turns;
				VectorCopy(t->pivot, w->pivot);
				w->front = t->front;
				if (w->corner_w)
					meshes[m].own_light = true;
				vert_next[v] = vert_head[bucket];
				vert_head[bucket] = v;

				// its smoothing group
				int key[3];
				for (int k = 0; k < 3; k++)
					key[k] = (int)floorf(w->pos[k] * DEFORM_WELD_GRID + 0.5f);
				const int gbucket = (int)(hash_ints(key, 3) & (uint32_t)(vert_table_size - 1));
				int g;
				for (g = group_head[gbucket]; g >= 0; g = groups[g].next)
				{
					if (groups[g].key[0] == key[0] && groups[g].key[1] == key[1] && groups[g].key[2] == key[2]
						&& DotProduct(groups[g].normal, w->normal) > 0.8f)
						break;
				}
				if (g < 0)
				{
					g = num_groups++;
					VectorCopy(key, groups[g].key);
					VectorCopy(w->normal, groups[g].normal);
					groups[g].next = group_head[gbucket];
					group_head[gbucket] = g;
				}
				w->smooth = g;
			}

			corner_vert[i * 3 + c] = v;
		}
	}

	Z_Free(vert_head);
	Z_Free(vert_next);
	Z_Free(group_head);

	/* THE MODEL, its hunk sized exactly (each allocation is rounded to 64). */
	size_t hunk = 4096;
	hunk += ALIGN(sizeof(maliasmesh_t) * num_meshes, 64);
	hunk += ALIGN(sizeof(maliasframe_t) * frames, 64);
	hunk += ALIGN(sizeof(int) * num_meshes, 64);
	for (int m = 0; m < num_meshes; m++)
	{
		const size_t nv = (size_t)meshes[m].num_verts * frames;
		hunk += ALIGN(sizeof(int) * meshes[m].num_tris * 3, 64);
		hunk += ALIGN(sizeof(vec3_t) * nv, 64) * 3;      // positions, normals, tangents
		hunk += ALIGN(sizeof(vec2_t) * nv, 64);          // tex_coords
		if (meshes[m].own_light)
			hunk += ALIGN(sizeof(uint16_t) * meshes[m].num_verts, 64);  // corner_w, one for every frame
	}

	char name[MAX_QPATH];
	const char *short_name = q3->name;
	if (!Q_strncasecmp(short_name, "textures/", 9))
		short_name += 9;
	Q_concat(name, sizeof(name), "q3deform/", short_name);

	model_t *model = MOD_AllocProcedural(name, hunk);
	if (!model)
	{
		Com_WPrintf("q3deform: no free model slot for %s; not drawn\n", q3->name);
		goto done;
	}
	if (model - r_models >= MAX_RMODELS)
	{
		// past the slots that get a vertex buffer (model_vertex_data)
		Com_WPrintf("q3deform: model slot %d for %s has no vertex buffer; not drawn\n",
			(int)(model - r_models), q3->name);
		goto fail;
	}

	model->numframes = frames;
	model->nummeshes = num_meshes;
	model->meshes = MOD_Malloc(sizeof(maliasmesh_t) * num_meshes);
	model->frames = MOD_Malloc(sizeof(maliasframe_t) * frames);
	int *clusters = MOD_Malloc(sizeof(int) * num_meshes);
	if (!model->meshes || !model->frames || !clusters)
		goto fail;

	for (int m = 0; m < num_meshes; m++)
	{
		maliasmesh_t *mesh = model->meshes + m;
		const size_t nv = (size_t)meshes[m].num_verts * frames;

		mesh->numverts = meshes[m].num_verts;
		mesh->numtris = meshes[m].num_tris;
		mesh->numindices = meshes[m].num_tris * 3;
		mesh->indices = MOD_Malloc(sizeof(int) * mesh->numindices);
		mesh->positions = MOD_Malloc(sizeof(vec3_t) * nv);
		mesh->normals = MOD_Malloc(sizeof(vec3_t) * nv);
		mesh->tangents = MOD_Malloc(sizeof(vec3_t) * nv);
		mesh->tex_coords = MOD_Malloc(sizeof(vec2_t) * nv);
		if (!mesh->indices || !mesh->positions || !mesh->normals || !mesh->tangents || !mesh->tex_coords)
			goto fail;
		if (meshes[m].own_light && !(mesh->corner_w = MOD_Malloc(sizeof(uint16_t) * mesh->numverts)))
			goto fail;
		mesh->materials[0] = (pbr_material_t *)meshes[m].material;
		mesh->numskins = 1;
		clusters[m] = meshes[m].cluster;
		meshes[m].num_tris = 0;     // counts again as the indices go in
	}

	// the triangles, in the world's winding
	for (int i = 0; i < num_tris; i++)
	{
		const int m = tri_mesh[i];
		maliasmesh_t *mesh = model->meshes + m;
		int *idx = mesh->indices + meshes[m].num_tris * 3;
		for (int c = 0; c < 3; c++)
			idx[c] = verts[corner_vert[i * 3 + c]].local;
		meshes[m].num_tris++;
	}

	// each vertex's own light, the same in every frame (THE CORNERS' OWN LIGHT)
	for (int v = 0; v < num_verts; v++)
	{
		maliasmesh_t *mesh = model->meshes + verts[v].mesh;
		if (mesh->corner_w)
			mesh->corner_w[verts[v].local] = verts[v].corner_w;
	}

	/* THE FRAMES. Frame k is the deformation at k/frames of the period. Each
	   triangle's face normal is turned to the side its corners' normals face
	   (decided at rest, kept for every frame), summed - area-weighted - into its
	   corners' smoothing groups; a corner's normal is then its own plus how far
	   its group has turned from rest. */
	{
		vec3_t *moved = Z_Malloc(sizeof(vec3_t) * num_verts);
		vec3_t *rest_sum = Z_Mallocz(sizeof(vec3_t) * num_groups);
		vec3_t *sum = Z_Malloc(sizeof(vec3_t) * num_groups);
		float *side = Z_Malloc(sizeof(float) * num_tris);

		for (int i = 0; i < num_tris; i++)
		{
			const weld_vert_t *a = verts + corner_vert[i * 3 + 0];
			const weld_vert_t *b = verts + corner_vert[i * 3 + 1];
			const weld_vert_t *c = verts + corner_vert[i * 3 + 2];
			vec3_t e1, e2, fn, vn;
			VectorSubtract(b->pos, a->pos, e1);
			VectorSubtract(c->pos, a->pos, e2);
			CrossProduct(e1, e2, fn);
			VectorAdd(a->normal, b->normal, vn);
			VectorAdd(vn, c->normal, vn);
			side[i] = (DotProduct(fn, vn) >= 0.f) ? 1.f : -1.f;
			VectorScale(fn, side[i], fn);
			VectorAdd(rest_sum[a->smooth], fn, rest_sum[a->smooth]);
			VectorAdd(rest_sum[b->smooth], fn, rest_sum[b->smooth]);
			VectorAdd(rest_sum[c->smooth], fn, rest_sum[c->smooth]);
		}
		for (int g = 0; g < num_groups; g++)
			VectorNormalize(rest_sum[g]);

		for (int f = 0; f < frames; f++)
		{
			const float time = period * (float)f / (float)frames;
			maliasframe_t *frame = model->frames + f;
			ClearBounds(frame->bounds[0], frame->bounds[1]);
			VectorSet(frame->scale, 1.f, 1.f, 1.f);

			if (turning)
			{
				/* THE QUADS THAT TURN: the view looking along this yaw, each
				   quad turned round its middle so its front looks back at it */
				const float yaw = 2.f * (float)M_PI * (float)f / (float)frames;

				for (int v = 0; v < num_verts; v++)
				{
					const weld_vert_t *w = verts + v;
					maliasmesh_t *mesh = model->meshes + w->mesh;
					const int at = f * mesh->numverts + w->local;
					vec3_t p, n, t;

					VectorCopy(w->pos, p);
					VectorCopy(w->normal, n);
					VectorCopy(w->tangent, t);
					if (w->turns)
					{
						const float turn = yaw + (float)M_PI - w->front;
						const float cs = cosf(turn), sn = sinf(turn);
						const float x = p[0] - w->pivot[0], y = p[1] - w->pivot[1];
						p[0] = w->pivot[0] + cs * x - sn * y;
						p[1] = w->pivot[1] + sn * x + cs * y;
						const float nx = n[0], tx = t[0];
						n[0] = cs * nx - sn * n[1];
						n[1] = sn * nx + cs * n[1];
						t[0] = cs * tx - sn * t[1];
						t[1] = sn * tx + cs * t[1];
					}

					VectorCopy(p, mesh->positions[at]);
					VectorCopy(n, mesh->normals[at]);
					VectorCopy(t, mesh->tangents[at]);
					Vector2Copy(w->uv, mesh->tex_coords[at]);
					AddPointToBounds(p, frame->bounds[0], frame->bounds[1]);
				}

				frame->radius = RadiusFromBounds(frame->bounds[0], frame->bounds[1]);
				continue;
			}

			for (int v = 0; v < num_verts; v++)
				deform_point(q3, verts[v].pos, verts[v].normal, verts[v].uv, time, moved[v]);

			memset(sum, 0, sizeof(vec3_t) * num_groups);
			for (int i = 0; i < num_tris; i++)
			{
				const int ia = corner_vert[i * 3 + 0], ib = corner_vert[i * 3 + 1], ic = corner_vert[i * 3 + 2];
				vec3_t e1, e2, fn;
				VectorSubtract(moved[ib], moved[ia], e1);
				VectorSubtract(moved[ic], moved[ia], e2);
				CrossProduct(e1, e2, fn);
				VectorScale(fn, side[i], fn);
				VectorAdd(sum[verts[ia].smooth], fn, sum[verts[ia].smooth]);
				VectorAdd(sum[verts[ib].smooth], fn, sum[verts[ib].smooth]);
				VectorAdd(sum[verts[ic].smooth], fn, sum[verts[ic].smooth]);
			}
			for (int g = 0; g < num_groups; g++)
				VectorNormalize(sum[g]);

			for (int v = 0; v < num_verts; v++)
			{
				const weld_vert_t *w = verts + v;
				maliasmesh_t *mesh = model->meshes + w->mesh;
				const int at = f * mesh->numverts + w->local;

				vec3_t n, t;
				VectorSubtract(sum[w->smooth], rest_sum[w->smooth], n);
				VectorAdd(n, w->normal, n);
				if (VectorNormalize(n) == 0.f)
					VectorCopy(w->normal, n);

				VectorMA(w->tangent, -DotProduct(w->tangent, n), n, t);
				if (VectorNormalize(t) == 0.f)
					VectorCopy(w->tangent, t);

				VectorCopy(moved[v], mesh->positions[at]);
				VectorCopy(n, mesh->normals[at]);
				VectorCopy(t, mesh->tangents[at]);
				Vector2Copy(w->uv, mesh->tex_coords[at]);
				AddPointToBounds(moved[v], frame->bounds[0], frame->bounds[1]);
			}

			frame->radius = RadiusFromBounds(frame->bounds[0], frame->bounds[1]);
		}

		Z_Free(moved);
		Z_Free(rest_sum);
		Z_Free(sum);
		Z_Free(side);
	}

	Hunk_End(&model->hunk);

	deform_model_t *dm = s_models + s_num_models++;
	dm->model = model;
	dm->meshes = model->meshes;
	dm->period = period;
	dm->clusters = clusters;
	dm->num_deforms = min(q3->num_deforms, Q3S_MAX_DEFORMS);
	memcpy(dm->deforms, q3->deforms, sizeof(dm->deforms));
	dm->shader = q3;
	dm->lights = NULL;
	dm->num_lights = 0;
	dm->turns = turning;

	/* FOLIAGE THAT WAVES. A model's triangles carry no flags of their own
	   (vertex_buffer.c writes 0), so an Enemy Territory foliage tuft's
	   (TEXTURE_FLAG_ET_FOLIAGE, bsp_mesh.c) goes on the model's instances,
	   when every face it took is one - and every face of a foliage shader is:
	   etl_braundorf's, etl_base's and etl_supply's undergrowth
	   (models/foliages/foliage01-06, deformVertexes wave 15) is these models.
	   The places' numbers are not kept: they would split each cluster's mesh
	   in four, past DEFORM_MAX_MESHES on a map like etl_braundorf. So every
	   tuft of one lasts as far as the game's even places do; the game drops
	   its odd places sooner. Each tuft's own light comes along in its corners
	   (THE CORNERS' OWN LIGHT, at the top). */
	dm->texture_flags = TEXTURE_FLAG_ET_FOLIAGE;
	int own_tris = 0;
	for (int i = 0; i < num_tris; i++)
	{
		const deform_tri_t *t = s_tris + tri_index[i];
		dm->texture_flags &= t->texture_flags;
		if (t->corner_w[0] || t->corner_w[1] || t->corner_w[2])
			own_tris++;
	}

	int turn_tris = 0;
	for (int i = 0; i < num_tris; i++)
		if (s_tris[tri_index[i]].turns)
			turn_tris++;

	Com_DPrintf("q3deform: %s: %d triangles (%d with their own light), %d meshes, %d frames over %.2f s, %.1f MB%s\n",
		q3->name, num_tris, own_tris, num_meshes, frames, period, per_frame * frames / (1024.0 * 1024.0),
		dm->texture_flags ? ", foliage" : "");
	if (turning)
		Com_Printf("q3deform: %s: %d of %d triangles turn to face the eye (autosprite2), %d frames\n",
			q3->name, turn_tris, num_tris, frames);
	goto done;

fail:
	if (model - r_models < MAX_RMODELS)
		Com_WPrintf("q3deform: out of memory building %s; not drawn\n", q3->name);
	Hunk_Free(&model->hunk);
	memset(model, 0, sizeof(*model));

done:
	Z_Free(meshes);
	Z_Free(tri_mesh);
	Z_Free(verts);
	Z_Free(corner_vert);
	Z_Free(groups);
}

void vkpt_q3_deform_build(void)
{
	if (!s_collecting)
		return;
	s_collecting = false;

	if (s_num_tris > 0)
	{
		int *order = Z_Malloc(sizeof(int) * s_num_tris);
		bool *taken = Z_Mallocz(sizeof(bool) * s_num_tris);
		int moved = 0;

		// one model per shader, its triangles in the order they came
		for (int i = 0; i < s_num_tris; i++)
		{
			if (taken[i])
				continue;
			const q3shader_t *q3 = s_tris[i].shader;
			int n = 0;
			for (int j = i; j < s_num_tris; j++)
			{
				if (!taken[j] && s_tris[j].shader == q3)
				{
					taken[j] = true;
					order[n++] = j;
				}
			}
			build_model(q3, order, n);
			moved += n;
		}

		Com_Printf("Quake III deformVertexes: %d triangles move, as %d model(s)\n", moved, s_num_models);

		Z_Free(order);
		Z_Free(taken);
	}

	Z_Free(s_tris);
	s_tris = NULL;
	s_num_tris = s_alloc_tris = 0;
}

/*
=================
EVERY FRAME
=================
*/

static bool model_alive(const deform_model_t *dm)
{
	return dm->model && dm->model->type == MOD_ALIAS && dm->model->meshes == dm->meshes;
}

bool vkpt_q3_deform_take_lights(const pbr_material_t *material, const light_poly_t *lights, int count)
{
	const q3shader_t *q3 = material ? MAT_Q3Shader(material) : NULL;
	if (!q3 || !lights || count <= 0)
		return false;

	for (int i = 0; i < s_num_models; i++)
	{
		deform_model_t *dm = s_models + i;
		// one still frame (vkpt_q3_deform_wants): main.c model_light_polys then
		// reads the one set for every frame
		if (dm->shader != q3 || !model_alive(dm) || dm->model->numframes != 1)
			continue;

		dm->lights = Z_Realloc(dm->lights, sizeof(light_poly_t) * (dm->num_lights + count));
		memcpy(dm->lights + dm->num_lights, lights, sizeof(light_poly_t) * count);
		for (int k = 0; k < count; k++)
		{
			light_poly_t *light = dm->lights + dm->num_lights + k;
			light->cluster = -1;        // instance_model_lights finds it where the lamp is
			light->q3_glow_key = 0;
			light->q3_glow_frame = 0;
		}
		dm->num_lights += count;

		// at rest in world space, as the model's frame is: the entity's
		// matrix is the move alone
		dm->model->light_polys = dm->lights;
		dm->model->num_light_polys = dm->num_lights;
		return true;
	}
	return false;
}

bool vkpt_q3_deform_model(const model_t *model)
{
	if (!model)
		return false;
	for (int i = 0; i < s_num_models; i++)
		if (s_models[i].model == model && model_alive(s_models + i))
			return true;
	return false;
}

const entity_t *vkpt_q3_deform_entities(const entity_t *entities, int *num_entities, float time, float view_yaw)
{
	static entity_t frame_entities[MAX_ENTITIES];
	static int frame_base = 0;     // how many of them are the client's

	int n;
	bool copied;
	if (entities == frame_entities)
	{
		// the client kept last frame's list (an invalid frame leaves cl.refdef
		// as it was): ours were appended to it, so pick them again from scratch
		n = frame_base;
		copied = true;
	}
	else
	{
		if (s_num_models == 0)
			return entities;
		n = min(*num_entities, MAX_ENTITIES - DEFORM_MAX_MODELS);
		copied = false;
	}

	for (int i = 0; i < s_num_models; i++)
	{
		const deform_model_t *dm = s_models + i;
		if (!model_alive(dm))
			continue;

		if (!copied)
		{
			memcpy(frame_entities, entities, sizeof(entity_t) * n);
			frame_base = n;
			copied = true;
		}

		const int frames = dm->model->numframes;
		int k = 0;
		float backlerp = 0.f;
		if ((dm->turns || dm->period > 0.f) && frames > 1)
		{
			// THE QUADS THAT TURN go round with the view's yaw
			double cycles = dm->turns ? (double)view_yaw / 360.0 : (double)time / (double)dm->period;
			cycles -= floor(cycles);
			const double at = cycles * frames;
			k = (int)at;
			if (k >= frames)
				k = frames - 1;
			backlerp = 1.f - (float)(at - k);   // 0 = frame, 1 = oldframe
		}

		entity_t *e = frame_entities + n++;
		memset(e, 0, sizeof(*e));
		e->model = (qhandle_t)(dm->model - r_models) + 1;
		e->oldframe = k;
		e->frame = (k + 1) % frames;
		e->backlerp = backlerp;
		// the move deforms; oldorigin too, as create_entity_matrix lerps the
		// origin by backlerp
		Q3Shader_MoveOffset(dm->deforms, dm->num_deforms, time, e->origin);
		VectorCopy(e->origin, e->oldorigin);
		e->alpha = 1.f;
		e->scale = 1.f;
		e->id = DEFORM_ENTITY_ID;
	}

	if (!copied)
		return entities;

	*num_entities = n;
	return frame_entities;
}

bool vkpt_q3_deform_mesh_cluster(const model_t *model, const maliasmesh_t *mesh, int *cluster)
{
	for (int i = 0; i < s_num_models; i++)
	{
		const deform_model_t *dm = s_models + i;
		if (dm->model != model || !model_alive(dm))
			continue;
		const ptrdiff_t m = mesh - model->meshes;
		if (m < 0 || m >= model->nummeshes)
			return false;
		*cluster = dm->clusters[m];
		return true;
	}
	return false;
}

uint32_t vkpt_q3_deform_texture_flags(const model_t *model)
{
	for (int i = 0; i < s_num_models; i++)
	{
		const deform_model_t *dm = s_models + i;
		if (dm->model == model && model_alive(dm))
			return dm->texture_flags;
	}
	return 0;
}
