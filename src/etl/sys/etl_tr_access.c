/*
 * etl_tr_access.c - what the scene export (etl_capture.c) needs from inside
 * ET: Legacy's GL1 renderer (4a, 2026-12-11).
 *
 * Written for Q2RTX; compiled only into etlengine.dll, and NOT on its own:
 * etlengine_targets.cmake (ETE TR_MDM) generates a file that #includes the
 * renderer's src/renderer/tr_animation_mdm.c and then this one, and builds it
 * in renderer1 in place of tr_animation_mdm.c. So these functions sit in the
 * same translation unit as the renderer's MDM skeleton code: R_CalcBones and
 * its bones[] are static there, and are reached only this way. The renderer
 * itself is unchanged.
 *
 * Plain reads of the renderer's tables (tr) besides: asset names, a model's
 * kind, the sun from the sky shader.
 */

/* the ETE_MODEL_* numbers of inc/etl/etlengine.h */
int ETE_R_ModelType(int handle)
{
	model_t *mod;

	if (handle <= 0 || handle >= tr.numModels || !tr.models[handle])
	{
		return 0;
	}
	mod = tr.models[handle];
	switch (mod->type)
	{
	case MOD_BRUSH: return 1;
	case MOD_MESH:  return 2;
	case MOD_MDS:   return 3;
	case MOD_MDC:   return 4;
	case MOD_MDM:   return 5;
	case MOD_MDX:   return 6;
	default:        return 0;
	}
}

/* kind: ETE_ASSET_MODEL 0, SHADER 1, SKIN 2 */
int ETE_R_AssetCount(int kind)
{
	switch (kind)
	{
	case 0: return tr.numModels;
	case 1: return tr.numShaders;
	case 2: return tr.numSkins;
	default: return 0;
	}
}

const char *ETE_R_AssetName(int kind, int handle)
{
	if (handle < 0)
	{
		return NULL;
	}
	switch (kind)
	{
	case 0:
		return (handle < tr.numModels && tr.models[handle]) ? tr.models[handle]->name : NULL;
	case 1:
		return (handle < tr.numShaders && tr.shaders[handle]) ? tr.shaders[handle]->name : NULL;
	case 2:
		return (handle < tr.numSkins && tr.skins[handle]) ? tr.skins[handle]->name : NULL;
	default:
		return NULL;
	}
}

void ETE_R_Sun(float color[3], float dir[3])
{
	VectorCopy(tr.sunLight, color);
	VectorCopy(tr.sunDirection, dir);
}

/* an animation handle R_CalcBones can use for this frame: an MDX model
   with that frame */
static mdxHeader_t *ETE_R_Mdx(qhandle_t handle, int frameNum)
{
	model_t *mod;

	if (handle <= 0 || handle >= tr.numModels || !tr.models[handle])
	{
		return NULL;
	}
	mod = tr.models[handle];
	if (mod->type != MOD_MDX || !mod->model.mdx || frameNum < 0 || frameNum >= mod->model.mdx->numFrames)
	{
		return NULL;
	}
	return mod->model.mdx;
}

/*
 * The skeleton of an MDM entity, as the renderer builds it to draw the mesh:
 * every bone of its animation (the MDX of refent->frameModel), each a 3x3
 * axis and a translation (12 floats), in the model's own space. Returns how
 * many were written, 0 if the entity is not an MDM with valid animations.
 */
int ETE_R_MDMBones(const refEntity_t *refent, float (*out)[12], int max)
{
	model_t     *mod;
	mdxHeader_t *mdx, *oldMdx, *torsoMdx, *oldTorsoMdx;
	int         list[MDX_MAX_BONES];
	int         i, n;

	if (refent->hModel <= 0 || refent->hModel >= tr.numModels || !tr.models[refent->hModel])
	{
		return 0;
	}
	mod = tr.models[refent->hModel];
	if (mod->type != MOD_MDM || !mod->model.mdm)
	{
		return 0;
	}
	mdx         = ETE_R_Mdx(refent->frameModel, refent->frame);
	oldMdx      = ETE_R_Mdx(refent->oldframeModel, refent->oldframe);
	torsoMdx    = ETE_R_Mdx(refent->torsoFrameModel, refent->torsoFrame);
	oldTorsoMdx = ETE_R_Mdx(refent->oldTorsoFrameModel, refent->oldTorsoFrame);
	if (!mdx || !oldMdx || !torsoMdx || !oldTorsoMdx)
	{
		return 0;
	}
	/* R_CalcBones reads all four with the leg animation's bone count */
	n = mdx->numBones;
	if (n > MDX_MAX_BONES || oldMdx->numBones != n || torsoMdx->numBones != n || oldTorsoMdx->numBones != n)
	{
		return 0;
	}
	if (n > max)
	{
		return 0;
	}

	/* parents come before their children in ET's MDX files; R_CalcBones
	   also builds a missing parent itself */
	for (i = 0; i < n; i++)
	{
		list[i] = i;
	}
	R_CalcBones(refent, list, n);

	for (i = 0; i < n; i++)
	{
		Com_Memcpy(&out[i][0], bones[i].matrix, sizeof(float) * 9);
		VectorCopy(bones[i].translation, &out[i][9]);
	}
	return n;
}

/* version 5: the frame's counts as GL1 itself kept them (tr_scene.c), read
   before its EndFrame starts the next frame */
extern int r_numentities, r_numpolys, r_numpolybuffers, r_numdlights, r_numcoronas, r_numDecalProjectors;

void ETE_R_SceneCounts(int out[6])
{
	out[0] = r_numentities;
	out[1] = r_numpolys;
	out[2] = r_numpolybuffers;
	out[3] = r_numdlights;
	out[4] = r_numcoronas;
	out[5] = r_numDecalProjectors;
}
