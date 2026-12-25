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

/* THE CUT-OUT TEST, ON ITS OWN (2026-12-05).

   pt_logic_masked - is this hit on an alpha-tested surface solid or a hole -
   and the two helpers it needs, moved out of path_tracer_hit_shaders.h so a
   shader that is not a path tracer pass can run the SAME test. That header
   declares the particle/beam/sprite buffers on set 0, which the fog passes'
   layouts do not have. This one declares nothing: it needs constants.h,
   utils.glsl (perturb_tex_coord), global_ubo.h, vertex_buffer.h and
   global_textures.h included first.

   First user outside the path tracer: the fog's light ray (fog_medium.glsl
   fog_light_blocked, pt_fog_masked). Matt, Doom 3 admin: a light under a floor
   grate (textures/base_floor/sflgratetrans1, alphaTest 0.5) lit the panels
   above through the holes, but no fog came up through them - the fog's ray
   was forced opaque and took the grate for a solid sheet. */

#ifndef MASKED_TEST_H
#define MASKED_TEST_H

void get_model_index_and_prim_offset(int instanceID, int geometryIndex, out int model_index, out uint prim_offset)
{
	model_index = instance_buffer.tlas_instance_model_indices[instanceID];
	if (model_index >= 0)
	{
		model_index += geometryIndex;
		prim_offset = instance_buffer.model_instances[model_index].render_prim_offset;
	}
	else
	{
		// a per-frame dynamic BLAS. Built from clusters (pt_clusters, vkpt/clusters.h),
		// each cluster is a geometry of PT_CLUSTER_TRIANGLES triangles of the run and
		// the primitive index counts within it; built whole, it is one geometry (0) -
		// as every other BLAS without a model index is
		prim_offset = instance_buffer.tlas_instance_prim_offsets[instanceID]
		            + uint(geometryIndex) * PT_CLUSTER_TRIANGLES;
	}
}

/* A Quake III shader's cut-out moves with its stage. The mask is the colour
   stage's alpha (material.c, apply_q3_shader), but that stage draws its image
   through tcMods: q3dm11's fan (textures/sfx/fan: clampmap, tcMod rotate 256,
   alphaFunc GE128) turned its blades while the holes stayed put, so the slime
   showed through the spinning blades and the gaps came out black (Matt,
   2026-11-18: "the mask needs to spin too"). So: the mask is read where the
   program's first alpha-tested stage reads its image - its matrices
   (re-written each frame), its turb, its clamp - as q3_stage_coords does. */
void q3_mask_coords(uint material_id, vec3 position, inout vec2 tex_coord)
{
	if (!Q3_SHADERS)
		return;
	uint prog = light_buffer.material_table[(material_id & MATERIAL_INDEX_MASK) * MATERIAL_UINTS + 9] >> 16;
	if (prog == 0u)
		return;

	uint base = prog - 1u;
	uint num_stages = min(floatBitsToUint(light_buffer.q3_stages[base].x) & 0xffu, uint(Q3P_MAX_STAGES));
	for (uint i = 0u; i < num_stages; i++)
	{
		uint o = base + 1u + i * uint(Q3P_STAGE_VEC4S);
		uvec4 info = floatBitsToUint(light_buffer.q3_stages[o]);
		uint flags = info.x >> 16;
		if (((info.y >> 8) & 3u) == 0u ||
			(flags & (Q3P_STAGE_LIGHTMAP | Q3P_STAGE_WHITE | Q3P_STAGE_ENV | Q3P_STAGE_NO_IMAGE)) != 0u)
			continue;

		vec4 m1 = light_buffer.q3_stages[o + 1u];     // a1 b1 c1 d1
		vec4 m12 = light_buffer.q3_stages[o + 2u];    // e1 f1 a2 b2
		vec4 m2 = light_buffer.q3_stages[o + 3u];     // c2 d2 e2 f2
		vec2 st = vec2(m1.x * tex_coord.x + m1.y * tex_coord.y + m12.x, m1.z * tex_coord.x + m1.w * tex_coord.y + m12.y);
		if ((flags & Q3P_STAGE_TURB) != 0u)
		{
			float amp = uintBitsToFloat(info.z);
			float now = uintBitsToFloat(info.w);
			st.x += sin(2.0 * M_PI * ((position.x + position.z) * (1.0 / 1024.0) + now)) * amp;
			st.y += sin(2.0 * M_PI * (position.y * (1.0 / 1024.0) + now)) * amp;
		}
		st = vec2(m12.z * st.x + m12.w * st.y + m2.z, m2.x * st.x + m2.y * st.y + m2.w);
		if ((flags & Q3P_STAGE_CLAMP) != 0u)
			st = clamp(st, vec2(0), vec2(1));
		tex_coord = st;
		return;
	}
}

/* How far along its ray the hit being tested is: set by the caller just before
   pt_logic_masked when it knows (the any-hit shader, the ray queries), 0 when
   it does not - then the mask is read at mip 0, as it always was. */
float pt_mask_hit_t = 0.0;

// for a ray query's condition: notes the candidate's distance, always true
bool pt_mask_at(float t)
{
	pt_mask_hit_t = t;
	return true;
}

/* FAR FOLIAGE FADES AND GOES (pt_q3_foliage_cull; Enemy Territory, 2026-12-17).
   An Enemy Territory map's foliage - one small mesh placed on the ground
   hundreds of times by q3map2: radar's and etl_beach's grass
   (models/foliage/grassfoliage1-3), etl_braundorf's, etl_base's and
   etl_supply's undergrowth (models/foliages/foliage01-06) - is thinned out with
   distance by the game and then dropped, by its shader's "distanceCull <inner>
   <outer> <threshold>" (RB_SurfaceFoliage, tr_surface.c). A tuft's distance
   ALONG THE VIEW, times the horizontal field of view over 90 degrees, is z;
   fade = (outer - z) / (outer - inner). Under the threshold the tuft is not
   drawn at all. Over it the fade is the tuft's vertex alpha, which the stage
   (alphaGen vertex, alphaFunc GE128) tests times the picture's own alpha - so
   the half-clear ends of the blades go first, and by a fade of 0.6 a fifth of
   grassfoliage1's solid texels are gone. Every odd place counts 1.25 times as
   far, and every fourth 1.25 times that again, so they do not all go at one
   distance. Ours drew every tuft at every distance: 4099 in radar's first
   view (v0) where the game draws 70, all faded; etl_beach's hill grass to the
   top where the game's is bare past about 1150 units (review_day plants,
   findings 95 and 66).

   Only a face that IS the map's foliage (TEXTURE_FLAG_ET_FOLIAGE, bsp_q3.c
   build_foliage): the game culls nothing else by it, and etl_braundorf's trees
   (branch_small02, distanceCull 3200 4000) and etl_frostbite's weeds are
   misc_models wearing such shaders. Measured from the CAMERA for every ray -
   the eye's, a shadow's, a bounce's, the fog's - not from where the ray left,
   so a tuft that is gone casts no shadow and a tuft that shows is the same
   tuft to every ray. From the hit, not the place's origin: a tuft is about 30
   units, the fade's span 800 to 1800.
   The share of the tuft the game draws there: 1 or more whole, 0 not at all. */
float q3_foliage_fade(Triangle triangle, vec2 bary)
{
	if (!Q3_SHADERS || global_ubo.pt_q3_foliage_cull <= 0.0 || (triangle.texture_flags & TEXTURE_FLAG_ET_FOLIAGE) == 0u)
		return 1.0;

	const uint row = (triangle.material_id & MATERIAL_INDEX_MASK) * MATERIAL_UINTS;
	const vec2 range = unpackHalf2x16(light_buffer.material_table[row + 14]);  // inner, outer
	if (range.y <= range.x)
		return 1.0;     // the shader has no distanceCull

	const vec3 hit = triangle.positions * vec3(1.0 - bary.x - bary.y, bary.x, bary.y);
	// P[0][0] is 1 / tan(half the horizontal field of view): the game's fovScale
	const float fov_scale = atan(1.0 / max(abs(global_ubo.P[0][0]), 1e-3)) * (360.0 / M_PI / 90.0);
	float z = dot(hit - global_ubo.cam_pos.xyz, normalize(global_ubo.invV[2].xyz)) * fov_scale;
	// the game's spread: odd places 1.25 times as far, the fourth 1.5625 (none
	// on a moving shader's model, q3deform.c FOLIAGE THAT WAVES)
	const uint place = (triangle.texture_flags >> TEXTURE_FLAG_ET_FOLIAGE_SPREAD_SHIFT) & 3u;
	if ((place & 1u) != 0u)
		z *= (place == 3u) ? 1.5625 : 1.25;
	z /= global_ubo.pt_q3_foliage_cull;

	const float fade = (range.y - z) / (range.y - range.x);
	const float threshold = unpackHalf2x16(light_buffer.material_table[row + 15]).x;
	return (fade < threshold) ? 0.0 : max(fade, 0.0);
}

/* THE FLOOR (pt_mask_floor, global_ubo.h FAR WIRE AS BOLD AS THE GAME'S;
   review_day/fixes/look49, 2026-12-25). A full-detail ("nomipmaps") cut-out -
   fueldump's barbed wire (textures/alpha/barb_wire), oasis' and goldrush's
   cables (props_sd/wires, wires01), the fences - drawn by the game with one
   sample per pixel: where its wire is thinner than a pixel, a pixel is either
   all wire or none, bold dark dots along it. Ours samples it at a new place
   each frame and DLSS / Ray Reconstruction average those into a pale grey
   line, fainter than the game's (fixes/look47: 5-12% less cover on fueldump's
   wire at 800-1500 units, 17-25% on oasis' cables), and a player behind it is
   easier to see. So, while online, a hole within half the floor's width of
   wire counts as wire: a line is at least pt_mask_floor display pixels wide.
   Only where a texel is smaller than a pixel: close up nothing changes. The
   footprint along each of the texture's axes apart (a strip's picture is
   stretched along it; measured as one, its fine side would be underrated).
   NOT for geometry thinner than a pixel: a ray that misses the face never
   gets here (oasis' cables, props_sd/wires01 - 5-unit strips - did not change
   with the floor at all, look49). Taps on a grid
   over the floor's box, at most 5 x 5, a texel apart up to two texels out,
   then sparser (a tap then takes any wire within a texel). Read
   from the camera's distance to the hit, for every ray, so a wire is the
   same wire to the eye, its shadow and the fog. */
bool pt_mask_floor_hit(Triangle triangle, vec2 bary, uint mask_texture, vec2 tex_coord)
{
	// texels per world unit along the texture's own two axes, on the triangle:
	// a cable is a long thin strip, its picture stretched along it and fine
	// across it - the floor widens it across
	const vec3 e1 = triangle.positions[1] - triangle.positions[0];
	const vec3 e2 = triangle.positions[2] - triangle.positions[0];
	const vec2 d1 = triangle.tex_coords[1] - triangle.tex_coords[0];
	const vec2 d2 = triangle.tex_coords[2] - triangle.tex_coords[0];
	const float g11 = dot(e1, e1), g12 = dot(e1, e2), g22 = dot(e2, e2);
	const float det = g11 * g22 - g12 * g12;
	if (det <= 1e-8)
		return false;
	// the gradient of u (and of v) in the triangle's plane: g . e1 = d1, g . e2 = d2
	const vec2 au = vec2(g22 * d1.x - g12 * d2.x, g11 * d2.x - g12 * d1.x) / det;
	const vec2 av = vec2(g22 * d1.y - g12 * d2.y, g11 * d2.y - g12 * d1.y) / det;
	const vec2 size = vec2(global_textureSize(mask_texture, 0));
	const vec2 per_unit = vec2(length(au.x * e1 + au.y * e2), length(av.x * e1 + av.y * e2)) * size;
	const vec3 hit = triangle.positions * vec3(1.0 - bary.x - bary.y, bary.x, bary.y);
	const float dist = length(hit - global_ubo.cam_pos.xyz);
	// one DISPLAY pixel's height there (the game's pixel; P[1][1] = 1 / tan(half the vertical fov))
	const float pixel = dist * 2.0 / (max(abs(global_ubo.P[1][1]), 1e-3) * float(max(global_ubo.unscaled_height, 1)));
	// texels out each way along each axis, to make the floor's width
	const vec2 r = min(0.5 * (global_ubo.pt_mask_floor * pixel * per_unit - 1.0), vec2(4.0));
	if (max(r.x, r.y) <= 0.05)
		return false;
	const vec2 rr = max(r, vec2(0.0));
	const ivec2 n = clamp(ivec2(ceil(2.0 * rr)) + 1, ivec2(1), ivec2(5));
	const vec2 step = vec2(n.x > 1 ? 2.0 * rr.x / float(n.x - 1) : 0.0, n.y > 1 ? 2.0 * rr.y / float(n.y - 1) : 0.0);
	const float level = max(step.x, step.y) <= 1.0 ? 0.5 : 0.02;
	const vec2 texel = 1.0 / size;
	for (int i = 0; i < n.x; i++)
		for (int j = 0; j < n.y; j++)
		{
			const vec2 o = vec2(n.x > 1 ? -rr.x + step.x * float(i) : 0.0, n.y > 1 ? -rr.y + step.y * float(j) : 0.0);
			if (global_textureLod(mask_texture, tex_coord + o * texel, 0).x >= level)
				return true;
		}
	return false;
}

bool pt_logic_masked(int primitiveID, int instanceID, int geometryIndex, uint instanceCustomIndex, vec2 bary)
{
	int model_index;
	uint prim_offset;
	get_model_index_and_prim_offset(instanceID, geometryIndex, model_index, prim_offset);

	uint prim = primitiveID + prim_offset;
	uint buffer_idx = instanceCustomIndex;

	Triangle triangle = load_and_transform_triangle(model_index, buffer_idx, prim);

	/* THE BURN AWAY (vkpt main.c d3_burn_instance): a dead Doom 3 monster's
	   skin is gone where its burn picture's alpha is under the edge level; at
	   or over it, its skin or the fire at the hole's edge (get_material). The
	   picture is laid as the skin is, read at its finest, as Doom 3's
	   alphaTest read it. */
	if (triangle.instance_index != ~0u)
	{
		/* (Not an Enemy Territory model's own light, which uses the same fields
		   - main.c q3_model_light_instance, constants.h Q3_MODEL_LIGHT_FLAG.
		   Taken for a burn, its light values were read as a burn picture and an
		   edge, and every cut-out surface of every ET model was cut away whole:
		   goldrush's Jagdpanther had no road wheels or sprockets, 2026-12-17.) */
		const uint burn = instance_buffer.model_instances[triangle.instance_index].instance_pad0;
		if (burn != 0u && (burn & Q3_MODEL_LIGHT_FLAG) == 0u)
		{
			const vec3 bw = vec3(1.0 - bary.x - bary.y, bary.x, bary.y);
			const vec2 burn_st = triangle.tex_coords * bw;
			const float edge = uintBitsToFloat(instance_buffer.model_instances[triangle.instance_index].instance_pad2);
			float level = global_textureLod(burn & 0xffffu, burn_st, 0).a;
			/* THE BLOODY MELT (bit 30; client doom3.c d3_melt): mixed toward
			   1 - the height over the floor it lies on, so it goes from the top
			   down (pt_d3_melt_height; get_material wets the edge) */
			if ((burn & 0x40000000u) != 0u)
			{
				const float z0 = instance_buffer.model_instances[triangle.instance_index].melt_z0;
				const float height = max(instance_buffer.model_instances[triangle.instance_index].melt_height, 1.0);
				const float z = (triangle.positions * bw).z;
				level = mix(level, 1.0 - clamp((z - z0) / height, 0.0, 1.0), clamp(global_ubo.pt_d3_melt_height, 0.0, 1.0));
			}
			if (level < edge)
				return false;
		}
	}

	// a far foliage tuft the game no longer draws (FAR FOLIAGE FADES AND GOES)
	const float foliage_fade = q3_foliage_fade(triangle, bary);
	if (foliage_fade <= 0.0)
		return false;

	MaterialInfo minfo = get_material_info(triangle.material_id);

	if (minfo.mask_texture == 0)
		return true;

	vec2 tex_coord = triangle.tex_coords * vec3(1.0 - bary.x - bary.y, bary.x, bary.y);

	perturb_tex_coord(triangle.material_id, triangle.texture_flags, global_ubo.time, tex_coord);
	q3_mask_coords(triangle.material_id, triangle.positions * vec3(1.0 - bary.x - bary.y, bary.x, bary.y), tex_coord);

	/* THE MIP (pt_mask_lod): the texels one pixel covers at this distance, from
	   the triangle's own texel density. Read at mip 0, a far leaf was solid or
	   a hole by the one texel the ray landed on, and flickered as the camera's
	   jitter moved it. The mask is hard 0/1 at mip 0, so a coarser mip is the
	   share of the footprint that is solid: solid from a half up. */
	float mask_lod = 0.0;
	// (not a "nomipmaps" cut-out - a lattice, a net: read at full detail, as
	// the game draws it, or one less than half wire goes clean away)
	const bool full_detail = (light_buffer.material_table[(triangle.material_id & MATERIAL_INDEX_MASK) * MATERIAL_UINTS + 13]
		& MATERIAL_W13_MASK_FULL_DETAIL) != 0u;
	if (global_ubo.pt_mask_lod > 0.0 && pt_mask_hit_t > 0.0 && !full_detail)
	{
		const vec3 e1 = triangle.positions[1] - triangle.positions[0];
		const vec3 e2 = triangle.positions[2] - triangle.positions[0];
		const vec2 d1 = triangle.tex_coords[1] - triangle.tex_coords[0];
		const vec2 d2 = triangle.tex_coords[2] - triangle.tex_coords[0];
		const float world_area = length(cross(e1, e2));
		const float uv_area = abs(d1.x * d2.y - d1.y * d2.x);
		const vec2 size = vec2(global_textureSize(minfo.mask_texture, 0));
		if (world_area > 1e-6 && uv_area > 0.0)
		{
			const float texels_per_unit = sqrt(uv_area * size.x * size.y / world_area);
			// one pixel's height at that distance: P[1][1] is 1 / tan(half the vertical field of view)
			const float pixel = pt_mask_hit_t * 2.0 / (max(abs(global_ubo.P[1][1]), 1e-3) * float(max(global_ubo.height, 1)));
			mask_lod = max(log2(max(pixel * texels_per_unit * global_ubo.pt_mask_lod, 1e-6)), 0.0);
		}
	}

	vec4 mask_value = global_textureLod(minfo.mask_texture, tex_coord, mask_lod);

	/* ... and while it fades, the picture's own alpha times the fade, as the
	   game's alphaFunc GE128 tested it: the mask is that alpha already cut at a
	   half, so it cannot thin. The same mip, the same place (the mask is a
	   copy of the picture). A picture with no alpha reads 1: then the tuft
	   stays whole to a fade of a half and goes there. */
	if (mask_value.x < 0.5 && !(full_detail && global_ubo.pt_mask_floor > 0.0
		&& pt_mask_floor_hit(triangle, bary, minfo.mask_texture, tex_coord)))
		return false;
	if (foliage_fade < 1.0 && minfo.base_texture != 0u)
		return global_textureLod(minfo.base_texture, tex_coord, mask_lod).a * foliage_fade >= 0.5;
	return true;
}

#endif // MASKED_TEST_H
