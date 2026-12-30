/*
 * etl_capture.c - the renderer boundary of etlengine.dll (STEP3-PLAN.md 3d,
 * ET-LEGACY-RTX-PLAN.md Step 4a).
 *
 * Written for Q2RTX; compiled only into etlengine.dll. ET: Legacy's client
 * reaches its renderer through one table, refexport_t
 * (src/renderercommon/tr_public.h), which client/cl_main.c CL_InitRef gets
 * from GetRefAPI. etlengine_targets.cmake builds the GL1 renderer statically
 * with its GetRefAPI renamed ETE_GL1_GetRefAPI, so the client's call lands
 * here: this GetRefAPI takes the GL1 renderer's table and hands the client a
 * copy of it with the scene calls wrapped.
 *
 * Every call still goes to GL1 as before (its front end keeps the world,
 * the PVS, marks and the MDM skeletons; with the null GL it draws nothing).
 * The SCENE calls are also copied, as plain structs, into the scene export of
 * inc/etl/etlengine.h v2:
 *   BeginFrame            a new scene starts
 *   ClearScene            the view markers move up (as GL1's)
 *   AddRefEntityToScene   an entity: names, kind, the MDM skeleton
 *                         (sys/etl_tr_access.c), the tag it hangs on
 *   AddPoly(s)ToScene, AddPolyBufferToScene    polys
 *   AddLightToScene, AddCoronaToScene          lights, coronas
 *   SetFog, SetGlobalFog  fog calls, in order
 *   RenderScene           a view: the refdef, and the entities, polys,
 *                         lights and coronas added since the last view
 *   EndFrame              the scene is published (export scene())
 *   LoadWorld             the world's name
 *   RemapShader           the level's shader remaps
 *   LerpTag               a query; remembered, so an entity put where a tag
 *                         query put it is known to hang on that tag
 *   Shutdown              the published scene is withdrawn (the hunk goes)
 * Two scenes: the one being built and the one published, swapped at EndFrame.
 *   SetColor, DrawStretchPic, DrawRotatedPic, DrawStretchPicGradient,
 *   Add2dPolys            the 2D calls (version 6), in order
 */

#include "../qcommon/q_shared.h"            /* ET: Legacy src/qcommon, through src/sys on the include path */
#include "../renderercommon/tr_public.h"
#include "etl/etlengine.h"

/* the GL1 renderer's own GetRefAPI (renderer/tr_init.c, renamed) */
refexport_t *ETE_GL1_GetRefAPI(int apiVersion, refimport_t *rimp);

/* inside the renderer: sys/etl_tr_access.c */
int ETE_R_ModelType(int handle);
int ETE_R_AssetCount(int kind);
const char *ETE_R_AssetName(int kind, int handle);
void ETE_R_Sun(float color[3], float dir[3]);
int ETE_R_MDMBones(const refEntity_t *refent, float (*out)[12], int max);
void ETE_R_SceneCounts(int out[6]);
void ETE_R_ScreenSize(int *width, int *height);
int ETE_MenuUp(void);   /* sys/etl_nullgl.c */

static refexport_t ete_gl1;     /* GL1's table, as it gave it */
static refexport_t ete_re;      /* what the client calls */

/* ---- the scene being built and the one published ---- */

#define ETE_MAX_VIEWS       64
#define ETE_MAX_ENTITIES    4096
#define ETE_MAX_BONES       32768       /* 256 MDM entities of 128 bones */
#define ETE_MAX_POLYS       16384
#define ETE_MAX_VERTS       131072
#define ETE_MAX_INDEXES     262144
#define ETE_MAX_LIGHTS      256
#define ETE_MAX_CORONAS     256
#define ETE_MAX_FOG_CALLS   64
#define ETE_MAX_TAGS        2048
#define ETE_MAX_REMAPS      256
#define ETE_MAX_DECALS      256
#define ETE_MAX_DRAW2D      16384
#define ETE_MAX_DRAW2D_VERTS 16384

typedef struct
{
	int     parent_model;
	vec3_t  parent_origin;
	vec3_t  at;                 /* where the tag is in the world */
	char    name[MAX_QPATH];
} ete_tag_query_t;

typedef struct
{
	ete_view_t      views[ETE_MAX_VIEWS];
	ete_entity_t    entities[ETE_MAX_ENTITIES];
	ete_bone_t      bones[ETE_MAX_BONES];
	ete_poly_t      polys[ETE_MAX_POLYS];
	ete_poly_vert_t verts[ETE_MAX_VERTS];
	int             indexes[ETE_MAX_INDEXES];
	ete_light_t     lights[ETE_MAX_LIGHTS];
	ete_corona_t    coronas[ETE_MAX_CORONAS];
	ete_fog_call_t  fog_calls[ETE_MAX_FOG_CALLS];
	ete_tag_query_t tags[ETE_MAX_TAGS];
	short           entity_tag[ETE_MAX_ENTITIES];   /* the tag query an entity matched, -1 none */
	ete_decal_t     decals[ETE_MAX_DECALS];
	int             num_decals;
	ete_draw2d_t    draw2d[ETE_MAX_DRAW2D];
	ete_poly_vert_t draw2d_verts[ETE_MAX_DRAW2D_VERTS];
	int             num_draw2d, num_draw2d_verts, dropped_draw2d;
	int             num_views, num_entities, num_bones, num_polys, num_verts, num_indexes;
	int             num_lights, num_coronas, num_fog_calls, num_tags;
	/* what the next view starts at (GL1's r_firstScene*) */
	int             first_entity, first_poly, first_light, first_corona;
	int             dropped_entities, dropped_polys, dropped_bones;
	ete_scene_t     scene;
} ete_frame_t;

static qboolean ETE_Near(const float *a, const float *b);
static int      ETE_Weather(void);
static int      ETE_RainChoice(void);
static int      ETE_SmokeChoice(void);
static qboolean ETE_RainHidden(void);
static qboolean ETE_RainDrop(qhandle_t shader);

static ete_frame_t ete_frames[2];
static int         ete_building;            /* index of the frame being built */
static int         ete_published = -1;      /* index of the published one, -1 none */
static int         ete_serial;

static char        ete_world[MAX_QPATH];
static int         ete_world_serial;
static ete_remap_t ete_remaps[ETE_MAX_REMAPS];
static int         ete_num_remaps;
static int         ete_remap_serial;

static const char *ETE_Name(int kind, int handle)
{
	const char *name;

	if (handle <= 0)
	{
		return "";
	}
	name = ETE_R_AssetName(kind, handle);
	return name ? name : "";
}

static void ETE_ResetFrame(ete_frame_t *f)
{
	f->num_views        = f->num_entities = f->num_bones = f->num_polys = f->num_verts = f->num_indexes = 0;
	f->num_lights       = f->num_coronas = f->num_fog_calls = f->num_tags = 0;
	f->num_decals       = 0;
	f->num_draw2d       = f->num_draw2d_verts = f->dropped_draw2d = 0;
	f->first_entity     = f->first_poly = f->first_light = f->first_corona = 0;
	f->dropped_entities = f->dropped_polys = f->dropped_bones = 0;
}

/* ---- the wrapped calls ---- */

static void ETE_BeginFrame(void)
{
	ETE_ResetFrame(&ete_frames[ete_building]);
	ete_gl1.BeginFrame();
}

static void ETE_EndFrame(int *frontEndMsec, int *backEndMsec)
{
	ete_frame_t *f = &ete_frames[ete_building];
	ete_scene_t *s = &f->scene;
	int         i, j;

	/* parents added after their parts (an ammo stand after its boxes) */
	for (i = 0; i < f->num_entities; i++)
	{
		ete_entity_t          *e = &f->entities[i];
		const ete_tag_query_t *q;

		if (e->tag_parent >= 0 || f->entity_tag[i] < 0)
		{
			continue;
		}
		q = &f->tags[f->entity_tag[i]];
		for (j = 0; j < f->num_entities; j++)
		{
			if (j != i && f->entities[j].model == q->parent_model && ETE_Near(f->entities[j].origin, q->parent_origin))
			{
				e->tag_parent = j;
				break;
			}
		}
	}

	Com_Memset(s, 0, sizeof(*s));
	s->serial       = ++ete_serial;
	s->world_serial = ete_world_serial;
	s->world        = ete_world;
	ETE_R_Sun(s->sun_color, s->sun_dir);
	s->remap_serial     = ete_remap_serial;
	s->num_views        = f->num_views;
	s->views            = f->views;
	s->num_entities     = f->num_entities;
	s->entities         = f->entities;
	s->num_bones        = f->num_bones;
	s->bones            = f->bones;
	s->num_polys        = f->num_polys;
	s->polys            = f->polys;
	s->num_poly_verts   = f->num_verts;
	s->poly_verts       = f->verts;
	s->num_poly_indexes = f->num_indexes;
	s->poly_indexes     = f->indexes;
	s->num_lights       = f->num_lights;
	s->lights           = f->lights;
	s->num_coronas      = f->num_coronas;
	s->coronas          = f->coronas;
	s->num_fog_calls    = f->num_fog_calls;
	s->fog_calls        = f->fog_calls;
	s->num_remaps       = ete_num_remaps;
	s->remaps           = ete_remaps;
	s->dropped_entities = f->dropped_entities;
	s->dropped_polys    = f->dropped_polys;
	s->dropped_bones    = f->dropped_bones;
	s->num_decals       = f->num_decals;
	s->decals           = f->decals;
	ETE_R_ScreenSize(&s->screen_width, &s->screen_height);
	s->num_draw2d       = f->num_draw2d;
	s->draw2d           = f->draw2d;
	s->num_draw2d_verts = f->num_draw2d_verts;
	s->draw2d_verts     = f->draw2d_verts;
	s->dropped_draw2d   = f->dropped_draw2d;
	s->weather          = ETE_Weather();
	s->rain_choice      = ETE_RainChoice();
	s->smoke_choice     = ETE_SmokeChoice();
	s->menu_up          = ETE_MenuUp();
	{
		int ref[6];

		ETE_R_SceneCounts(ref);
		s->ref.entities     = ref[0];
		s->ref.polys        = ref[1];
		s->ref.poly_buffers = ref[2];
		s->ref.lights       = ref[3];
		s->ref.coronas      = ref[4];
		s->ref.decals       = ref[5];
	}

	ete_published = ete_building;
	ete_building ^= 1;
	ETE_ResetFrame(&ete_frames[ete_building]);

	ete_gl1.EndFrame(frontEndMsec, backEndMsec);
}

static void ETE_ClearScene(void)
{
	ete_frame_t *f = &ete_frames[ete_building];

	f->first_entity = f->num_entities;
	f->first_poly   = f->num_polys;
	f->first_light  = f->num_lights;
	f->first_corona = f->num_coronas;
	ete_gl1.ClearScene();
}

static void ETE_CopyAxis(float out[3][3], const vec3_t in[3])
{
	int i;

	for (i = 0; i < 3; i++)
	{
		VectorCopy(in[i], out[i]);
	}
}

static qboolean ETE_Near(const float *a, const float *b)
{
	return fabs(a[0] - b[0]) < 0.05f && fabs(a[1] - b[1]) < 0.05f && fabs(a[2] - b[2]) < 0.05f;
}

/* the tag an entity hangs on: the latest tag query of this frame that put
   something exactly where this entity is */
static void ETE_FindTag(ete_frame_t *f, ete_entity_t *e)
{
	int i, j;

	e->tag_parent       = -1;
	e->tag_parent_model = 0;
	e->tag_name         = "";
	f->entity_tag[f->num_entities] = -1;
	for (i = f->num_tags - 1; i >= 0; i--)
	{
		const ete_tag_query_t *q = &f->tags[i];

		if (!ETE_Near(q->at, e->origin))
		{
			continue;
		}
		e->tag_parent_model = q->parent_model;
		e->tag_name         = q->name;
		f->entity_tag[f->num_entities] = (short)i;
		for (j = f->num_entities - 1; j >= 0; j--)
		{
			if (f->entities[j].model == q->parent_model && ETE_Near(f->entities[j].origin, q->parent_origin))
			{
				e->tag_parent = j;
				break;
			}
		}
		return;
	}
}

static void ETE_AddRefEntityToScene(const refEntity_t *re)
{
	ete_frame_t  *f = &ete_frames[ete_building];
	ete_entity_t *e;

	/* GL1 drops these too */
	if (Q_isnan(re->origin[0]) || Q_isnan(re->origin[1]) || Q_isnan(re->origin[2])
	    || (int)re->reType < 0 || re->reType >= RT_MAX_REF_ENTITY_TYPE)
	{
		ete_gl1.AddRefEntityToScene(re);
		return;
	}

	if (f->num_entities >= ETE_MAX_ENTITIES)
	{
		f->dropped_entities++;
	}
	else
	{
		e = &f->entities[f->num_entities];
		Com_Memset(e, 0, sizeof(*e));
		e->type       = (int)re->reType;
		e->renderfx   = re->renderfx;
		e->model      = re->hModel;
		e->model_type = ETE_R_ModelType(re->hModel);
		e->model_name = ETE_Name(0, re->hModel);

		VectorCopy(re->origin, e->origin);
		ETE_CopyAxis(e->axis, re->axis);
		e->scaled = re->nonNormalizedAxes ? 1 : 0;
		VectorCopy(re->oldorigin, e->old_origin);
		VectorCopy(re->lightingOrigin, e->lighting_origin);
		e->shadow_plane = re->shadowPlane;

		e->frame     = re->frame;
		e->old_frame = re->oldframe;
		e->backlerp  = re->backlerp;

		e->frame_model           = re->frameModel;
		e->old_frame_model       = re->oldframeModel;
		e->torso_frame           = re->torsoFrame;
		e->old_torso_frame       = re->oldTorsoFrame;
		e->torso_frame_model     = re->torsoFrameModel;
		e->old_torso_frame_model = re->oldTorsoFrameModel;
		e->torso_backlerp        = re->torsoBacklerp;
		ETE_CopyAxis(e->torso_axis, re->torsoAxis);
		e->first_bone = f->num_bones;
		if (e->model_type == ETE_MODEL_MDM)
		{
			int n = ETE_R_MDMBones(re, (float (*)[12])&f->bones[f->num_bones], ETE_MAX_BONES - f->num_bones);

			if (!n && f->num_bones + 128 > ETE_MAX_BONES)
			{
				f->dropped_bones++;
			}
			e->num_bones  = n;
			f->num_bones += n;
		}

		e->skin_num      = re->skinNum;
		e->custom_skin   = re->customSkin;
		e->skin_name     = ETE_Name(2, re->customSkin);
		e->custom_shader = re->customShader;
		e->shader_name   = ETE_Name(1, re->customShader);
		Com_Memcpy(e->shader_rgba, re->shaderRGBA, 4);
		e->shader_texcoord[0] = re->shaderTexCoord[0];
		e->shader_texcoord[1] = re->shaderTexCoord[1];
		e->shader_time        = re->shaderTime;

		e->radius   = re->radius;
		e->rotation = re->rotation;
		VectorCopy(re->fireRiseDir, e->fire_rise_dir);
		e->fade_start_time   = re->fadeStartTime;
		e->fade_end_time     = re->fadeEndTime;
		e->hilight_intensity = re->hilightIntensity;
		e->reflags           = re->reFlags;
		e->entity_num        = re->entityNum;

		ETE_FindTag(f, e);
		f->num_entities++;
	}

	ete_gl1.AddRefEntityToScene(re);
}

/* one poly; indexes NULL for a convex polygon */
static void ETE_AddPoly(qhandle_t hShader, int numVerts, const polyVert_t *verts)
{
	ete_frame_t *f = &ete_frames[ete_building];
	ete_poly_t  *p;
	int         i;

	if (numVerts <= 0 || !verts)
	{
		return;
	}
	if (f->num_polys >= ETE_MAX_POLYS || f->num_verts + numVerts > ETE_MAX_VERTS)
	{
		f->dropped_polys++;
		return;
	}
	p              = &f->polys[f->num_polys++];
	p->shader      = hShader;
	p->shader_name = ETE_Name(1, hShader);
	p->first_vert  = f->num_verts;
	p->num_verts   = numVerts;
	p->first_index = p->num_indexes = 0;
	for (i = 0; i < numVerts; i++)
	{
		ete_poly_vert_t *v = &f->verts[f->num_verts++];

		VectorCopy(verts[i].xyz, v->xyz);
		v->st[0] = verts[i].st[0];
		v->st[1] = verts[i].st[1];
		Com_Memcpy(v->rgba, verts[i].modulate, 4);
	}
}

static void ETE_AddPolyToScene(qhandle_t hShader, int numVerts, const polyVert_t *verts)
{
	if (ETE_RainDrop(hShader))
	{
		return;
	}
	ETE_AddPoly(hShader, numVerts, verts);
	ete_gl1.AddPolyToScene(hShader, numVerts, verts);
}

static void ETE_AddPolysToScene(qhandle_t hShader, int numVerts, const polyVert_t *verts, int numPolys)
{
	int i;

	if (ETE_RainDrop(hShader))
	{
		return;
	}
	for (i = 0; i < numPolys; i++)
	{
		ETE_AddPoly(hShader, numVerts, verts + i * numVerts);
	}
	ete_gl1.AddPolysToScene(hShader, numVerts, verts, numPolys);
}

static void ETE_AddPolyBufferToScene(polyBuffer_t *pb)
{
	ete_frame_t *f = &ete_frames[ete_building];
	ete_poly_t  *p;
	int         i;

	if (pb && ETE_RainDrop(pb->shader))
	{
		return;
	}
	if (pb && pb->numVerts > 0 && pb->numIndicies > 0)
	{
		if (f->num_polys >= ETE_MAX_POLYS || f->num_verts + pb->numVerts > ETE_MAX_VERTS
		    || f->num_indexes + pb->numIndicies > ETE_MAX_INDEXES)
		{
			f->dropped_polys++;
		}
		else
		{
			p              = &f->polys[f->num_polys++];
			p->shader      = pb->shader;
			p->shader_name = ETE_Name(1, pb->shader);
			p->first_vert  = f->num_verts;
			p->num_verts   = pb->numVerts;
			p->first_index = f->num_indexes;
			p->num_indexes = pb->numIndicies;
			for (i = 0; i < pb->numVerts; i++)
			{
				ete_poly_vert_t *v = &f->verts[f->num_verts++];

				VectorCopy(pb->xyz[i], v->xyz);
				v->st[0] = pb->st[i][0];
				v->st[1] = pb->st[i][1];
				Com_Memcpy(v->rgba, pb->color[i], 4);
			}
			for (i = 0; i < pb->numIndicies; i++)
			{
				f->indexes[f->num_indexes++] = (int)pb->indicies[i];
			}
		}
	}
	ete_gl1.AddPolyBufferToScene(pb);
}

static void ETE_AddLightToScene(const vec3_t org, float radius, float intensity, float r, float g, float b,
                                qhandle_t hShader, int flags)
{
	ete_frame_t *f = &ete_frames[ete_building];

	if (f->num_lights < ETE_MAX_LIGHTS)
	{
		ete_light_t *l = &f->lights[f->num_lights++];

		VectorCopy(org, l->origin);
		l->radius    = radius;
		l->intensity = intensity;
		l->color[0]  = r;
		l->color[1]  = g;
		l->color[2]  = b;
		l->shader    = hShader;
		l->flags     = flags;
	}
	ete_gl1.AddLightToScene(org, radius, intensity, r, g, b, hShader, flags);
}

static void ETE_AddCoronaToScene(const vec3_t org, float r, float g, float b, float scale, int id, qboolean visible)
{
	ete_frame_t *f = &ete_frames[ete_building];

	if (f->num_coronas < ETE_MAX_CORONAS)
	{
		ete_corona_t *c = &f->coronas[f->num_coronas++];

		VectorCopy(org, c->origin);
		c->color[0] = r;
		c->color[1] = g;
		c->color[2] = b;
		c->scale    = scale;
		c->id       = id;
		c->visible  = visible ? 1 : 0;
	}
	ete_gl1.AddCoronaToScene(org, r, g, b, scale, id, visible);
}

/* ---- the 2D calls (version 6): kept in order, GL1 gets them too ---- */

static float ete_color2d[4] = { 1.0f, 1.0f, 1.0f, 1.0f };

static void ETE_SetColor(const float *rgba)
{
	if (rgba)
	{
		Vector4Copy(rgba, ete_color2d);
	}
	else
	{
		Vector4Set(ete_color2d, 1.0f, 1.0f, 1.0f, 1.0f);
	}
	ete_gl1.SetColor(rgba);
}

static ete_draw2d_t *ETE_New2D(int kind, float x, float y, float w, float h, float s1, float t1, float s2, float t2,
                               qhandle_t hShader)
{
	ete_frame_t  *f = &ete_frames[ete_building];
	ete_draw2d_t *d;

	if (f->num_draw2d >= ETE_MAX_DRAW2D)
	{
		f->dropped_draw2d++;
		return NULL;
	}
	d = &f->draw2d[f->num_draw2d++];
	Com_Memset(d, 0, sizeof(*d));
	d->kind        = kind;
	d->shader      = hShader;
	d->shader_name = ETE_Name(ETE_ASSET_SHADER, hShader);
	d->x           = x;
	d->y           = y;
	d->w           = w;
	d->h           = h;
	d->s1          = s1;
	d->t1          = t1;
	d->s2          = s2;
	d->t2          = t2;
	Vector4Copy(ete_color2d, d->color);
	d->view = f->num_views;
	return d;
}

static void ETE_DrawStretchPic(float x, float y, float w, float h, float s1, float t1, float s2, float t2, qhandle_t hShader)
{
	ETE_New2D(ETE_2D_PIC, x, y, w, h, s1, t1, s2, t2, hShader);
	ete_gl1.DrawStretchPic(x, y, w, h, s1, t1, s2, t2, hShader);
}

static void ETE_DrawRotatedPic(float x, float y, float w, float h, float s1, float t1, float s2, float t2, qhandle_t hShader,
                               float angle)
{
	ete_draw2d_t *d = ETE_New2D(ETE_2D_ROTATED, x, y, w, h, s1, t1, s2, t2, hShader);

	if (d)
	{
		d->angle = angle;
	}
	ete_gl1.DrawRotatedPic(x, y, w, h, s1, t1, s2, t2, hShader, angle);
}

static void ETE_DrawStretchPicGradient(float x, float y, float w, float h, float s1, float t1, float s2, float t2,
                                       qhandle_t hShader, const float *gradientColor, int gradientType)
{
	ete_draw2d_t *d = ETE_New2D(ETE_2D_GRADIENT, x, y, w, h, s1, t1, s2, t2, hShader);

	if (d)
	{
		if (gradientColor)
		{
			Vector4Copy(gradientColor, d->color2);
		}
		d->gradient_type = gradientType;
	}
	ete_gl1.DrawStretchPicGradient(x, y, w, h, s1, t1, s2, t2, hShader, gradientColor, gradientType);
}

static void ETE_Add2dPolys(polyVert_t *polys, int numverts, qhandle_t hShader)
{
	ete_frame_t *f = &ete_frames[ete_building];

	if (polys && numverts >= 3)
	{
		if (f->num_draw2d_verts + numverts > ETE_MAX_DRAW2D_VERTS)
		{
			f->dropped_draw2d++;
		}
		else
		{
			ete_draw2d_t *d = ETE_New2D(ETE_2D_POLYS, 0, 0, 0, 0, 0, 0, 0, 0, hShader);
			int          i;

			if (d)
			{
				d->first_vert = f->num_draw2d_verts;
				d->num_verts  = numverts;
				for (i = 0; i < numverts; i++)
				{
					ete_poly_vert_t *v = &f->draw2d_verts[f->num_draw2d_verts++];

					VectorCopy(polys[i].xyz, v->xyz);
					v->st[0] = polys[i].st[0];
					v->st[1] = polys[i].st[1];
					Com_Memcpy(v->rgba, polys[i].modulate, 4);
				}
			}
		}
	}
	ete_gl1.Add2dPolys(polys, numverts, hShader);
}

/* a projected decal (version 4): kept as asked, GL1 projects it too */
static void ETE_ProjectDecal(qhandle_t hShader, int numPoints, vec3_t *points, vec4_t projection, vec4_t color,
                             int lifeTime, int fadeTime)
{
	ete_frame_t *f = &ete_frames[ete_building];

	if ((numPoints == 1 || numPoints == 4) && points && projection && f->num_decals < ETE_MAX_DECALS)
	{
		ete_decal_t *d = &f->decals[f->num_decals++];
		int         i;

		d->shader      = hShader;
		d->shader_name = ETE_Name(ETE_ASSET_SHADER, hShader);
		d->num_points  = numPoints;
		Com_Memset(d->points, 0, sizeof(d->points));
		for (i = 0; i < numPoints; i++)
		{
			VectorCopy(points[i], d->points[i]);
		}
		Vector4Copy(projection, d->projection);
		if (color)
		{
			Vector4Copy(color, d->color);
		}
		else
		{
			Vector4Set(d->color, 1.0f, 1.0f, 1.0f, 1.0f);
		}
		d->life_time = lifeTime;
		d->fade_time = fadeTime;
	}
	ete_gl1.ProjectDecal(hShader, numPoints, points, projection, color, lifeTime, fadeTime);
}

static void ETE_FogCall(int kind, int var, int arg1, int arg2, float r, float g, float b, float value)
{
	ete_frame_t *f = &ete_frames[ete_building];

	if (f->num_fog_calls < ETE_MAX_FOG_CALLS)
	{
		ete_fog_call_t *c = &f->fog_calls[f->num_fog_calls++];

		c->kind     = kind;
		c->var      = var;
		c->arg1     = arg1;
		c->arg2     = arg2;
		c->color[0] = r;
		c->color[1] = g;
		c->color[2] = b;
		c->value    = value;
	}
}

static void ETE_SetFog(int fogvar, int var1, int var2, float r, float g, float b, float density)
{
	ETE_FogCall(ETE_FOG_SET, fogvar, var1, var2, r, g, b, density);
	ete_gl1.SetFog(fogvar, var1, var2, r, g, b, density);
}

static void ETE_SetGlobalFog(qboolean restore, int duration, float r, float g, float b, float depthForOpaque)
{
	ETE_FogCall(ETE_FOG_GLOBAL, restore ? 1 : 0, duration, 0, r, g, b, depthForOpaque);
	ete_gl1.SetGlobalFog(restore, duration, r, g, b, depthForOpaque);
}

static void ETE_RenderScene(const refdef_t *fd)
{
	ete_frame_t *f = &ete_frames[ete_building];

	if (fd && f->num_views < ETE_MAX_VIEWS)
	{
		ete_view_t *v = &f->views[f->num_views++];

		v->x      = fd->x;
		v->y      = fd->y;
		v->width  = fd->width;
		v->height = fd->height;
		v->fov_x  = fd->fov_x;
		v->fov_y  = fd->fov_y;
		VectorCopy(fd->vieworg, v->origin);
		ETE_CopyAxis(v->axis, fd->viewaxis);
		v->time    = fd->time;
		v->rdflags = fd->rdflags;
		Com_Memcpy(v->area_mask, fd->areamask, sizeof(v->area_mask) < sizeof(fd->areamask) ? sizeof(v->area_mask) : sizeof(fd->areamask));

		v->fog.mode             = fd->glfog.mode;
		v->fog.start_time       = fd->glfog.startTime;
		v->fog.finish_time      = fd->glfog.finishTime;
		Com_Memcpy(v->fog.color, fd->glfog.color, sizeof(v->fog.color));
		v->fog.start            = fd->glfog.start;
		v->fog.end              = fd->glfog.end;
		v->fog.end_is_far_plane = fd->glfog.useEndForClip ? 1 : 0;
		v->fog.density          = fd->glfog.density;
		v->fog.registered       = fd->glfog.registered ? 1 : 0;
		v->fog.draw_sky         = fd->glfog.drawsky ? 1 : 0;
		v->fog.clear_screen     = fd->glfog.clearscreen ? 1 : 0;

		v->first_entity = f->first_entity;
		v->num_entities = f->num_entities - f->first_entity;
		v->first_poly   = f->first_poly;
		v->num_polys    = f->num_polys - f->first_poly;
		v->first_light  = f->first_light;
		v->num_lights   = f->num_lights - f->first_light;
		v->first_corona = f->first_corona;
		v->num_coronas  = f->num_coronas - f->first_corona;
	}
	/* as GL1's RE_RenderScene: the next view starts after this one's
	   entities, polys and lights; coronas only move on at ClearScene */
	f->first_entity = f->num_entities;
	f->first_poly   = f->num_polys;
	f->first_light  = f->num_lights;

	ete_gl1.RenderScene(fd);
}

/* ---- RAIN on maps without weather of their own (2026-12-19) ----
 *
 * The client game's rain and snow (cgame cg_atmospheric.c) come from the
 * worldspawn's "atmosphere" key, which it reads (cg_spawn.c SP_worldspawn)
 * from the level's entity string token by token through GetEntityToken: the
 * renderer's copy of the string (tr_bsp.c R_GetEntityToken). Only the client
 * game reads that copy - the server and its game (qagame) parse their own
 * (sv_game.c, the collision map's) - so a key added here is seen by the
 * client game alone: its rain is drawn, nothing the server knows changes.
 *
 * At LoadWorld it is decided, from two cvars the host sets (src/client/etl.c
 * etl_rain_push: q2rtx's etl_rain and etl_rain_skip, under the same names in
 * ET's console), whether this map gets rain:
 *   etl_rain       given (0 or 1): maps with no "atmosphere" of their own get
 *                  the rain, shown while it is 1 and hidden while 0, switched
 *                  at once (THE SWITCH below; ET's options menu: etl_menu.c);
 *                  not given (etlhost): none
 *   etl_rain_skip  map names (spaces or commas between) that never do: the
 *                  snow and desert maps
 * A map with its own "atmosphere" key (radar's rain, railgun's and warbell's
 * snow), whatever its value, is passed through as it is.
 *
 * The rain is radar's own, the one stock map that rains, with one addition:
 * H=512, the cgame's "lower the ceiling" (cg_atmospheric.c
 * CG_ParticleGenerate, baseHeightOffset). A drop starts anywhere between the
 * ground and the map's sky; where the sky is high above the play, as on
 * battery, most drops fell far above the eye, out of the picture. H keeps
 * each start at most 512 units above the eye, as the stock snow presets do
 * (H=512, H=608). battery view 1 (2026-12-19, etl_rain_width 8 to make the
 * drops countable): 570 -> 900 drops drawn a frame, 5600 -> 13200 pixels
 * of rain on the screen.
 * It falls only where the map's tracemap (maps/<map>_tracemap.tga) has sky
 * above: under a roof it does not (BG_GetSkyHeightAtPoint); with no
 * tracemap there is none.
 * cg_atmosphericEffects 0 (realshot.sh, the test pictures) turns it off as it
 * turns radar's off.
 * The value is ETE_RAIN_ATMOSPHERE (etl/etlengine.h) unless etl_rain_atmosphere
 * (the host's, 2026-12-20) gives another at the map's load: the same keys,
 * read by the client game (cg_atmospheric.c CG_EffectParse):
 *   T  RAIN (or SNOW)
 *   D  drops, at rest and in a gust (most 4000)
 *   W  a drop's half-width at its base, units, at rest and in a gust
 *   BV GV  the wind at rest and in a gust, x and y, units a second (the fall
 *      itself is fixed: 880 units a second, a drop 50 to 250 long)
 *   B C G  seconds at rest, changing, in a gust (least and most)
 *   H  the most a drop starts above the eye
 * One that does not start with "T=" (empty, a space) is the default. */

static refimport_t ete_ri;          /* the client's services to its renderer (its cvars, its print) */
static char        ete_rain_value[ETE_RAIN_ATMOSPHERE_MAX + 1];    /* this map's "atmosphere" */

enum
{
	ETE_RAIN_START,         /* the next token is the stream's first: the worldspawn's '{' */
	ETE_RAIN_WORLDSPAWN,    /* in the worldspawn's keys and values */
	ETE_RAIN_VALUE,         /* "atmosphere" was given in place of its '}': the value next */
	ETE_RAIN_CLOSE,         /* ... and then that '}' */
	ETE_RAIN_OWN,           /* the map's own "atmosphere" was the last token: its value next */
	ETE_RAIN_PAST           /* past the worldspawn: the rest as it is */
};
static qboolean ete_rain_add;       /* this map gets rain */
static qboolean ete_rain_added;     /* ... and its worldspawn was given it (none of its own) */
/* THE SWITCH (2026-12-27, sys/etl_menu.c: "Rain (RTX):" in ET's options menu):
   etl_rain, the host's; "" when the host gave none (etlhost). Read every frame:
   0 during a map with the rain added hides its drops (gfx/misc/raindrop polys,
   cg_atmospheric.c) and its weather (the wet ground dries); 1 shows them again.
   The client game still moves its drops meanwhile. Snow and the maps' own rain
   are never touched. ete_scene_t.rain_choice (version 8) gives it back to the
   host, which keeps and saves it. */
static cvar_t   *ete_rain_cvar;
/* THE WEATHER (ETE_WEATHER_*, ete_scene_t.weather, 2026-12-26: the renderer's wet
   surfaces, pt_wet): this map's "atmosphere" - the rain added here, or the map's
   own (radar's rain, railgun's and warbell's snow), read from its T= as the
   client game reads it - known once the client game has walked the worldspawn;
   and whether the map has a tracemap, without which no drop falls */
static int      ete_weather_kind;
static qboolean ete_weather_tracemap;
static int      ete_rain_state = ETE_RAIN_START;
static int      ete_rain_tokens;    /* the worldspawn's tokens after its '{': even, a key comes next */

/* is <map> one of the names in <list> (spaces or commas between) */
static qboolean ETE_RainSkipped(const char *map, const char *list)
{
	char        name[MAX_QPATH];
	const char *s = list;

	while (*s)
	{
		int len = 0;

		while (*s == ' ' || *s == ',' || *s == '\t')
		{
			s++;
		}
		while (*s && *s != ' ' && *s != ',' && *s != '\t')
		{
			if (len < (int)sizeof(name) - 1)
			{
				name[len++] = *s;
			}
			s++;
		}
		name[len] = '\0';
		if (len && !Q_stricmp(name, map))
		{
			return qtrue;
		}
	}
	return qfalse;
}

/* an "atmosphere" value's weather: its T= (cg_atmospheric.c CG_EffectParse) */
static int ETE_WeatherOf(const char *value)
{
	const char *t = value ? strstr(value, "T=") : NULL;

	if (!t)
	{
		return ETE_WEATHER_NONE;
	}
	if (!Q_stricmpn(t + 2, "RAIN", 4))
	{
		return ETE_WEATHER_RAIN;
	}
	if (!Q_stricmpn(t + 2, "SNOW", 4))
	{
		return ETE_WEATHER_SNOW;
	}
	return ETE_WEATHER_NONE;
}

static cvar_t *ETE_RainCvar(void)
{
	if (!ete_rain_cvar && ete_ri.Cvar_Get)
	{
		ete_rain_cvar = ete_ri.Cvar_Get("etl_rain", "", 0);
	}
	return ete_rain_cvar;
}

/* the rain added to this map, switched off (etl_rain 0) */
static qboolean ETE_RainHidden(void)
{
	return (qboolean)(ete_rain_added && ete_rain_cvar && !ete_rain_cvar->integer);
}

/* a drop of the rain added here while it is switched off: not drawn (GL1 neither) */
static qboolean ETE_RainDrop(qhandle_t shader)
{
	return (qboolean)(ETE_RainHidden() && shader > 0 && !Q_stricmp(ETE_Name(1, shader), "gfx/misc/raindrop"));
}

/* etl_rain now: 0 or 1, -1 if the host gave none (ete_scene_t.rain_choice) */
static int ETE_RainChoice(void)
{
	cvar_t *rain = ETE_RainCvar();

	if (!rain || !rain->string[0])
	{
		return -1;
	}
	return rain->integer ? 1 : 0;
}

/* THE LIT SMOKE'S SWITCH (2026-12-29, sys/etl_menu.c: "Lit smoke (RTX):" in ET's
   options menu): pt_q3_smoke_light, the host's, only handed back to it - 0 or 1,
   -1 if the host gave none (ete_scene_t.smoke_choice) */
static int ETE_SmokeChoice(void)
{
	static cvar_t *smoke;

	if (!smoke && ete_ri.Cvar_Get)
	{
		smoke = ete_ri.Cvar_Get("pt_q3_smoke_light", "", 0);
	}
	if (!smoke || !smoke->string[0])
	{
		return -1;
	}
	return smoke->value > 0.f ? 1 : 0;
}

/* the weather the client game draws now: the map's, unless cg_atmosphericEffects
   is 0 (realshot.sh's test pictures, a player's own choice) or no drop can fall */
static int ETE_Weather(void)
{
	if (!ete_weather_kind || !ete_weather_tracemap || !ete_ri.Cvar_VariableIntegerValue || ETE_RainHidden())
	{
		return ETE_WEATHER_NONE;
	}
	return ete_ri.Cvar_VariableIntegerValue("cg_atmosphericEffects") ? ete_weather_kind : ETE_WEATHER_NONE;
}

/* a new world: whether it gets rain (the cvars are read now) */
static void ETE_RainWorld(const char *world)
{
	char       map[MAX_QPATH];
	const char *base = world ? world : "";
	const char *s;
	char       *dot;
	cvar_t     *rain, *skip, *value;

	Q_strncpyz(ete_rain_value, ETE_RAIN_ATMOSPHERE, sizeof(ete_rain_value));
	ete_rain_state  = ETE_RAIN_START;
	ete_rain_tokens = 0;
	ete_rain_add    = qfalse;
	ete_rain_added  = qfalse;
	ete_weather_kind     = ETE_WEATHER_NONE;
	ete_weather_tracemap = qfalse;
	if (!ete_ri.Cvar_Get)
	{
		return;
	}

	/* "maps/oasis.bsp" -> "oasis" */
	for (s = base; *s; s++)
	{
		if (*s == '/' || *s == '\\')
		{
			base = s + 1;
		}
	}
	Q_strncpyz(map, base, sizeof(map));
	dot = strrchr(map, '.');
	if (dot)
	{
		*dot = '\0';
	}

	/* none unless the host gives etl_rain (etlhost, the headless test host, does
	   not); given, the rain is added whether it is 0 or 1 now: shown or hidden
	   every frame (ETE_RainHidden), so the menu's switch works during the map */
	rain = ETE_RainCvar();
	skip = ete_ri.Cvar_Get("etl_rain_skip", "", 0);
	ete_rain_add = (qboolean)(map[0] && rain && rain->string[0] && !(skip && ETE_RainSkipped(map, skip->string)));
	value = ete_ri.Cvar_Get("etl_rain_atmosphere", "", 0);
	if (value && !Q_stricmpn(value->string, "T=", 2))
	{
		Q_strncpyz(ete_rain_value, value->string, sizeof(ete_rain_value));
	}
	/* the drops fall only where the tracemap says sky is above (BG_GetSkyHeightAtPoint);
	   FS_ReadFile with no buffer gives the length, from a pk3 too */
	if (map[0] && ete_ri.FS_ReadFile)
	{
		ete_weather_tracemap = (qboolean)(ete_ri.FS_ReadFile(va("maps/%s_tracemap.tga", map), NULL) > 0);
	}
}

/* the entity string's tokens to the client game, with the rain's key added
 * to the worldspawn at its end, unless it has an "atmosphere" of its own */
static qboolean ETE_GetEntityToken(char *buffer, size_t size)
{
	qboolean more;

	switch (ete_rain_state)
	{
	case ETE_RAIN_VALUE:
		Q_strncpyz(buffer, ete_rain_value, size);
		ete_rain_state = ETE_RAIN_CLOSE;
		return qtrue;
	case ETE_RAIN_CLOSE:
		Q_strncpyz(buffer, "}", size);
		ete_rain_state = ETE_RAIN_PAST;
		ete_rain_added = qtrue;
		ete_weather_kind = ETE_WeatherOf(ete_rain_value);
		return qtrue;
	default:
		break;
	}

	more = ete_gl1.GetEntityToken(buffer, size);
	if (!more)
	{
		/* the end: GL1 has gone back to the start of the string */
		ete_rain_state  = ETE_RAIN_START;
		ete_rain_tokens = 0;
		return more;
	}

	switch (ete_rain_state)
	{
	case ETE_RAIN_START:
		ete_rain_tokens = 0;
		/* (the worldspawn's keys are walked whether or not rain is added: the
		   map's own "atmosphere" says its weather) */
		ete_rain_state  = !strcmp(buffer, "{") ? ETE_RAIN_WORLDSPAWN : ETE_RAIN_PAST;
		break;
	case ETE_RAIN_OWN:
		ete_weather_kind = ETE_WeatherOf(buffer);
		ete_rain_state   = ETE_RAIN_PAST;
		break;
	case ETE_RAIN_WORLDSPAWN:
		if (!(ete_rain_tokens & 1))     /* a key, or the worldspawn's end */
		{
			if (!strcmp(buffer, "}"))
			{
				if (!ete_rain_add)
				{
					ete_rain_state = ETE_RAIN_PAST;     /* no rain added, none of its own */
				}
				else if (size > sizeof("atmosphere"))
				{
					Q_strncpyz(buffer, "atmosphere", size);
					ete_rain_state = ETE_RAIN_VALUE;
					if (ete_ri.Printf)
					{
						ete_ri.Printf(PRINT_ALL, "etl_rain: rain on %s, %s (etl_rain 0/1 or the menu's \"Rain (RTX):\" switches it; "
						              "etl_rain_skip for none)\n", ete_world, ete_rain_cvar && ete_rain_cvar->integer ? "shown" : "hidden");
						if (strcmp(ete_rain_value, ETE_RAIN_ATMOSPHERE))
						{
							ete_ri.Printf(PRINT_ALL, "etl_rain: atmosphere \"%s\" (etl_rain_atmosphere)\n", ete_rain_value);
						}
					}
				}
				else
				{
					ete_rain_state = ETE_RAIN_PAST;
				}
				break;
			}
			if (!Q_stricmp(buffer, "atmosphere"))
			{
				ete_rain_state = ETE_RAIN_OWN;      /* weather of its own: its value next */
				break;
			}
		}
		ete_rain_tokens++;
		break;
	default:
		break;
	}
	return more;
}

static void ETE_LoadWorld(const char *name)
{
	Q_strncpyz(ete_world, name ? name : "", sizeof(ete_world));
	ete_world_serial++;
	ete_num_remaps = 0;
	ete_remap_serial++;
	ETE_RainWorld(name);
	ete_gl1.LoadWorld(name);
}

static void ETE_RemapShader(const char *oldShader, const char *newShader, const char *offsetTime)
{
	int i;

	if (oldShader && newShader)
	{
		for (i = 0; i < ete_num_remaps; i++)
		{
			if (!Q_stricmp(ete_remaps[i].old_name, oldShader))
			{
				break;
			}
		}
		if (i < ETE_MAX_REMAPS)
		{
			Q_strncpyz(ete_remaps[i].old_name, oldShader, sizeof(ete_remaps[i].old_name));
			Q_strncpyz(ete_remaps[i].new_name, newShader, sizeof(ete_remaps[i].new_name));
			Q_strncpyz(ete_remaps[i].offset_time, offsetTime ? offsetTime : "", sizeof(ete_remaps[i].offset_time));
			if (i == ete_num_remaps)
			{
				ete_num_remaps++;
			}
			ete_remap_serial++;
		}
	}
	ete_gl1.RemapShader(oldShader, newShader, offsetTime);
}

static int ETE_LerpTag(orientation_t *tag, const refEntity_t *refent, const char *tagName, int startIndex)
{
	ete_frame_t *f = &ete_frames[ete_building];
	int         ret = ete_gl1.LerpTag(tag, refent, tagName, startIndex);

	if (ret >= 0 && tag && refent && tagName && f->num_tags < ETE_MAX_TAGS)
	{
		ete_tag_query_t *q = &f->tags[f->num_tags++];
		int             i;

		/* where the client game puts a part on this tag (CG_PositionEntityOnTag) */
		q->parent_model = refent->hModel;
		VectorCopy(refent->origin, q->parent_origin);
		VectorCopy(refent->origin, q->at);
		for (i = 0; i < 3; i++)
		{
			VectorMA(q->at, tag->origin[i], refent->axis[i], q->at);
		}
		Q_strncpyz(q->name, tagName, sizeof(q->name));
	}
	return ret;
}

/* The renderer shuts down (CL_ShutdownAll: a disconnect, a map change, a
 * vid_restart) and the hunk is cleared after it: the names and models the
 * published scene points at go with it. No scene is published until the next
 * EndFrame, so the host never reads one that points at freed memory. */
static void ETE_Shutdown(qboolean destroyWindow)
{
	ete_published = -1;
	ETE_ResetFrame(&ete_frames[0]);
	ETE_ResetFrame(&ete_frames[1]);
	ete_gl1.Shutdown(destroyWindow);
}

/* ---- the export (etl_sys.c's table) ---- */

const ete_scene_t *ETE_Scene(void)
{
	return ete_published >= 0 ? &ete_frames[ete_published].scene : NULL;
}

int ETE_AssetCount(int kind)
{
	return ETE_R_AssetCount(kind);
}

const char *ETE_AssetName(int kind, int handle)
{
	return ETE_R_AssetName(kind, handle);
}

int ETE_ModelType(int handle)
{
	return ETE_R_ModelType(handle);
}

refexport_t *GetRefAPI(int apiVersion, refimport_t *rimp)
{
	refexport_t *gl1 = ETE_GL1_GetRefAPI(apiVersion, rimp);

	if (!gl1)
	{
		return NULL;
	}
	ete_gl1 = *gl1;
	ete_re  = ete_gl1;
	ete_ri  = *rimp;

	ete_re.Shutdown             = ETE_Shutdown;
	ete_re.BeginFrame           = ETE_BeginFrame;
	ete_re.EndFrame             = ETE_EndFrame;
	ete_re.ClearScene           = ETE_ClearScene;
	ete_re.AddRefEntityToScene  = ETE_AddRefEntityToScene;
	ete_re.AddPolyToScene       = ETE_AddPolyToScene;
	ete_re.AddPolysToScene      = ETE_AddPolysToScene;
	ete_re.AddPolyBufferToScene = ETE_AddPolyBufferToScene;
	ete_re.AddLightToScene      = ETE_AddLightToScene;
	ete_re.AddCoronaToScene     = ETE_AddCoronaToScene;
	ete_re.SetFog               = ETE_SetFog;
	ete_re.SetGlobalFog         = ETE_SetGlobalFog;
	ete_re.RenderScene          = ETE_RenderScene;
	ete_re.LoadWorld            = ETE_LoadWorld;
	ete_re.GetEntityToken       = ETE_GetEntityToken;
	ete_re.RemapShader          = ETE_RemapShader;
	ete_re.LerpTag              = ETE_LerpTag;
	ete_re.ProjectDecal         = ETE_ProjectDecal;
	ete_re.SetColor             = ETE_SetColor;
	ete_re.DrawStretchPic       = ETE_DrawStretchPic;
	ete_re.DrawRotatedPic       = ETE_DrawRotatedPic;
	ete_re.DrawStretchPicGradient = ETE_DrawStretchPicGradient;
	ete_re.Add2dPolys           = ETE_Add2dPolys;
	return &ete_re;
}
