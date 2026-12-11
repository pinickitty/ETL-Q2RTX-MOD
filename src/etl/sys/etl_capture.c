/*
 * etl_capture.c - the renderer boundary of etlengine.dll (STEP3-PLAN.md).
 *
 * Written for Q2RTX; compiled only into etlengine.dll. ET: Legacy's client
 * reaches its renderer through one table, refexport_t
 * (src/renderercommon/tr_public.h), which client/cl_main.c CL_InitRef gets
 * from GetRefAPI. etlengine_targets.cmake builds the GL1 renderer statically
 * with its GetRefAPI renamed ETE_GL1_GetRefAPI, so the client's call lands
 * here: this GetRefAPI takes the GL1 renderer's table and hands the client a
 * copy of it.
 *
 * The plan: every QUERY passes through to GL1 as it is (LerpTag, ModelBounds,
 * MarkFragments, LightForPoint, inPVS, GetEntityToken, the MDM skeleton calls,
 * RegisterModel / Shader / Skin); the SCENE calls (ClearScene,
 * AddRefEntityToScene, AddPoly(s)ToScene, AddPolyBufferToScene,
 * AddLightToScene, AddCoronaToScene, SetFog / SetGlobalFog, RemapShader,
 * ProjectDecal, RenderScene, and the 2D calls) are captured for the scene
 * export (3d), and still go to GL1 for what its front end keeps.
 *
 * STATE: 3a stub - the hook only: the copy is GL1's table unchanged.
 */

#include "../qcommon/q_shared.h"            /* ET: Legacy src/qcommon, through src/sys on the include path */
#include "../renderercommon/tr_public.h"

/* the GL1 renderer's own GetRefAPI (renderer/tr_init.c, renamed) */
refexport_t *ETE_GL1_GetRefAPI(int apiVersion, refimport_t *rimp);

static refexport_t ete_gl1;     /* GL1's table, as it gave it */
static refexport_t ete_re;      /* what the client calls */

refexport_t *GetRefAPI(int apiVersion, refimport_t *rimp)
{
	refexport_t *gl1 = ETE_GL1_GetRefAPI(apiVersion, rimp);

	if (!gl1)
	{
		return NULL;
	}
	ete_gl1 = *gl1;
	ete_re  = ete_gl1;
	return &ete_re;
}
