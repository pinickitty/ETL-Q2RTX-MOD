/*
Copyright (C) 2026

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

/*
ENEMY TERRITORY'S SKELETAL MESH (.mdm), READ AS A DOOM 3 .md5mesh
(2026-12-11, ET Step 4b).

Written fresh from the file layout; no ET code. A player's body in ET is an
.mdm: surfaces whose vertices each hang off one or more bones by an offset
in that bone's own space - the same make as a .md5mesh's weights. Its bones
move as ET's own game poses them (client/etl.c hands those over each frame:
entity_t.joints), so all this needs is the mesh, rewritten here as the text
of a .md5mesh for the MD5 loader (model_md5.c) - skinned on the GPU like
every other skeletal model.

THE BIND POSE. An .md5mesh gives each joint's rest place too, and the GPU
skins a vertex from one rest position: pose x inverse(rest) x position. An
.mdm has no rest pose. It is fitted: a vertex's offsets from its bones only
agree on one point where the bones stand as they did when the mesh was
made, so the bones are moved until they agree - each vertex placed where
its bones put it on average, each bone then turned and moved onto its
vertices (the best rigid fit: the polar part of the cross covariance), and
again. It starts from a pose ET's game gave (R_ETSetMDMPose; otherwise
every bone at the origin) and keeps any rigid move of the whole, which
changes nothing. What is left over is printed (developer 1).

  header    ident "MDMW", version 3, name[64], LOD scale and bias,
            surfaces, their offset, tags, their offset, end
  surface   ident, name[64], shader[64], shader index, min LOD, header
            offset, verts, their offset, triangles, their offset, collapse
            map offset, bone references, their offset, end
  vertex    normal[3], st[2], weight count, then each weight: bone (in the
            game's whole bone list), weight, offset[3]

The surfaces' shaders come from the .skin the game chose (R_ETSkinnedModel)
where it names them, else the surface's own; "nodraw" ones are left out.
Each mesh's shader is written "et:<name>" (vkpt models.c takes it as a
texture path).
*/

#include "shared/shared.h"
#include "common/common.h"
#include "common/files.h"
#include "refresh/refresh.h"
#include "refresh/models.h"
#include "system/system.h"

#define MDM_IDENT       MakeLittleLong('M','D','M','W')
#define MDM_VERSION     3
#define MDM_HEADER      (8 + 64 + 4 * 7)
#define MDM_SURF_HEADER (4 + 64 + 64 + 4 * 11)
#define MDM_MAX_BONES   128
#define MDM_MAX_SURFS   32
#define MDM_FIT_PASSES  400

/* ---- the start poses ET's game gave (client/etl.c) ---- */

#define MDM_POSES       64
static struct {
    char    name[MAX_QPATH];
    int     count;
    float   bones[MDM_MAX_BONES][12];
} mdm_poses[MDM_POSES];
static int mdm_num_poses;
static int mdm_last_pose = -1;      // the one the game gave last (R_ETMDMPoseKnown)
static int mdm_first_pose = -1;     // the session's first (or the one kept): every fit's start with etl_model_bodies 1

/* THE POSE KEPT (etl_model_bodies 1; review_day/fixes/load17, 2026-12-22). On a
   session's first map no body had been posed when the classes' bodies were made
   (client/etl.c etl_model_preload): they waited for the first body the game drew,
   then were made one a frame (19 frames of ~18 ms in the warmup). The first pose
   the game gives in a session is kept in the home folder (MDM_POSE_FILE: the body's
   name, its bone count and 3x4 matrices) and taken, at the next session's start, as
   the pose of another body (A BODY NOT POSED YET) - every ET body is the one
   skeleton, so it is as good a start. 0: none kept or read.
   CHECKED, AND WRITTEN AGAIN WHEN BAD (review_day/fixes/hold19, 2026-12-22): the
   file is "ETBP", its version (MDM_POSE_VERSION), the bone count, the body's name
   and the matrices. It is taken only if its size is exact for its count, every
   number is finite and within 4096 units, and each bone's turn is a rotation (rows
   of unit length at right angles, within 2%). One that is not (damaged, cut short,
   load17's layout without a version) is left out with a warning and written again
   from the game's first good pose this session; one that is good is not written
   again. Since hold19 the file is only the fallback: with etl_model_bodies 1 each
   body starts from its own animation file (THE START FROM THE BODY'S ANIMATIONS,
   below), which needs no pose from the game and no file. */
#define MDM_POSE_FILE       "etl_body_pose.dat"
#define MDM_POSE_MAGIC      MakeLittleLong('E','T','B','P')
#define MDM_POSE_VERSION    2
#define MDM_POSE_HEAD       (12 + MAX_QPATH)    // magic, version, count, name

static enum { POSE_FILE_UNREAD, POSE_FILE_GOOD, POSE_FILE_MISSING, POSE_FILE_BAD } mdm_pose_file;

// count 3x4 matrices: finite, in range, each turn a rotation
static bool mdm_pose_sane(const float (*m)[12], int count)
{
    if (count < 1 || count > MDM_MAX_BONES)
        return false;
    for (int b = 0; b < count; b++) {
        for (int i = 0; i < 12; i++)
            if (!isfinite(m[b][i]) || fabsf(m[b][i]) > 4096)
                return false;
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++) {
                const float d = m[b][i * 4] * m[b][j * 4] + m[b][i * 4 + 1] * m[b][j * 4 + 1] + m[b][i * 4 + 2] * m[b][j * 4 + 2];
                if (fabsf(d - (i == j ? 1.0f : 0.0f)) > 0.02f)
                    return false;
            }
    }
    return true;
}

static void mdm_pose_store(int i)
{
    static bool stored;

    // written when the read found none or a bad one (not again while one is good)
    if (stored || Cvar_VariableInteger("etl_model_bodies") <= 0 ||
        (mdm_pose_file != POSE_FILE_MISSING && mdm_pose_file != POSE_FILE_BAD))
        return;
    const int count = mdm_poses[i].count;
    if (!mdm_pose_sane((const float (*)[12])mdm_poses[i].bones, count))
        return;     // not this one: the next the game gives
    stored = true;
    const size_t len = MDM_POSE_HEAD + sizeof(float) * 12 * count;
    byte *buf = Z_Mallocz(len);
    const uint32_t head[3] = { MDM_POSE_MAGIC, MDM_POSE_VERSION, (uint32_t)count };
    memcpy(buf, head, 12);
    Q_strlcpy((char *)buf + 12, mdm_poses[i].name, MAX_QPATH);
    memcpy(buf + MDM_POSE_HEAD, mdm_poses[i].bones, sizeof(float) * 12 * count);
    if (FS_WriteFile(MDM_POSE_FILE, buf, len) < 0)
        Com_WPrintf("Couldn't write %s\n", MDM_POSE_FILE);
    else if (Cvar_VariableInteger("etl_show"))
        Com_Printf("%s: written (%s), the pose of %s, %d bones\n", MDM_POSE_FILE,
                   mdm_pose_file == POSE_FILE_BAD ? "the one there was bad" : "none there", mdm_poses[i].name, count);
    Z_Free(buf);
}

static void mdm_pose_stored(void)
{
    byte *buf = NULL;
    const char *why = NULL;

    if (mdm_pose_file != POSE_FILE_UNREAD || Cvar_VariableInteger("etl_model_bodies") <= 0 || mdm_num_poses >= MDM_POSES)
        return;
    const int len = FS_LoadFile(MDM_POSE_FILE, (void **)&buf);
    if (len < 0 || !buf) {
        mdm_pose_file = POSE_FILE_MISSING;
        goto done;
    }
    uint32_t head[3] = { 0, 0, 0 };
    if (len >= 12)
        memcpy(head, buf, 12);
    if (len < MDM_POSE_HEAD || head[0] != MDM_POSE_MAGIC)
        why = "not a pose file";
    else if (head[1] != MDM_POSE_VERSION)
        why = "another version";
    else if (head[2] < 1 || head[2] > MDM_MAX_BONES || (size_t)len != MDM_POSE_HEAD + sizeof(float) * 12 * head[2])
        why = "its size is wrong for its bone count";
    else {
        static float m[MDM_MAX_BONES][12];
        memcpy(m, buf + MDM_POSE_HEAD, sizeof(float) * 12 * head[2]);
        if (!mdm_pose_sane((const float (*)[12])m, (int)head[2]))
            why = "a number in it is not finite, out of range or not a rotation";
    }
    if (why) {
        Com_WPrintf("%s: not taken (%s, %d bytes); written again from the game's first pose\n", MDM_POSE_FILE, why, len);
        mdm_pose_file = POSE_FILE_BAD;
        goto done;
    }
    mdm_pose_file = POSE_FILE_GOOD;
    const int i = mdm_num_poses++;
    Q_strlcpy(mdm_poses[i].name, "(kept)", sizeof(mdm_poses[i].name));
    mdm_poses[i].count = (int)head[2];
    memcpy(mdm_poses[i].bones, buf + MDM_POSE_HEAD, sizeof(float) * 12 * head[2]);
    mdm_last_pose = mdm_first_pose = i;
    if (Cvar_VariableInteger("etl_show"))
        Com_Printf("%s: the pose of %.64s kept from an earlier session, %d bones\n", MDM_POSE_FILE, (const char *)buf + 12, (int)head[2]);
done:
    if (buf)
        FS_FreeFile(buf);
}

static bool mdm_mdx_start(void);

void R_ETSetMDMPose(const char *mdm, const float (*bones)[12], int count)
{
    int i;

    if (!mdm || !bones || count < 1 || count > MDM_MAX_BONES)
        return;
    for (i = 0; i < mdm_num_poses; i++)
        if (!FS_pathcmp(mdm_poses[i].name, mdm))
            break;
    if (i == mdm_num_poses) {
        if (i == MDM_POSES)
            return;
        mdm_num_poses++;
    }
    Q_strlcpy(mdm_poses[i].name, mdm, sizeof(mdm_poses[i].name));
    mdm_poses[i].count = count;
    memcpy(mdm_poses[i].bones, bones, sizeof(float) * 12 * count);
    mdm_last_pose = i;
    // the session's first, a copy of its own that later poses of that body leave as it is
    if (mdm_first_pose < 0 && mdm_num_poses < MDM_POSES && Cvar_VariableInteger("etl_model_bodies") > 0) {
        const int f = mdm_num_poses++;
        mdm_poses[f] = mdm_poses[i];
        Q_strlcpy(mdm_poses[f].name, "(first)", sizeof(mdm_poses[f].name));
        mdm_first_pose = f;
    }
    mdm_pose_store(i);
}

/* A BODY NOT POSED YET (client/etl.c etl_model_preload, review_day/fixes/preload15):
   the classes' bodies are made at a map's start, before the game has drawn them.
   Every ET body is the one skeleton (animations/human_base: 53 bones), so the pose
   the game gave another body is the start its fit takes - as good a start as its
   own (from nothing the fit stops 3-7x further off: 0.42-0.68 units against
   0.05-0.20). True once the game has posed any body this run. A body the game
   draws is given its own pose first (etl_model), so that one is as before.
   Only with etl_model_preload > 0; 0: from nothing, as before. */
bool R_ETMDMPoseKnown(void)
{
    if (mdm_mdx_start())
        return true;    // every body from its animation file (THE START FROM THE BODY'S ANIMATIONS)
    if (mdm_last_pose < 0)
        mdm_pose_stored();
    return mdm_last_pose >= 0;
}

static const float (*mdm_pose(const char *mdm, int *count))[12]
{
    for (int i = 0; i < mdm_num_poses; i++) {
        if (!FS_pathcmp(mdm_poses[i].name, mdm)) {
            *count = mdm_poses[i].count;
            return (const float (*)[12])mdm_poses[i].bones;
        }
    }
    *count = 0;
    return NULL;
}

/* ---- reading ---- */

static uint32_t rd32(const byte *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static float rdf(const byte *p)
{
    union { uint32_t u; float f; } v;
    v.u = rd32(p);
    return v.f;
}

static bool in_range(uint64_t ofs, uint64_t size, uint64_t len)
{
    return ofs <= len && size <= len - ofs;
}

bool MOD_IsMDM(const byte *data, size_t len)
{
    return len >= MDM_HEADER && rd32(data) == MDM_IDENT;
}

/* THE START FROM THE BODY'S ANIMATIONS (etl_model_bodies 1; review_day/fixes/hold19,
   2026-12-22). Every ET body is posed from one skeleton's animation file,
   MDM_MDX_FILE (the players' animation group, animations/human_base.anim, names
   it first): its bones (name, parent, distance from it) and, per frame, each
   bone's turn (pitch, yaw, roll) and the way it lies from its parent (pitch, yaw),
   in 1/65536 of a turn, and the root's place. A frame read from it is a pose as
   the game would give one (checked against a pose the game gave: the legs, which
   take no torso turn, agree to 0.001-0.005 in each matrix entry; the whole
   is moved a little, which the fit keeps as it is). So no pose from the game is
   needed: each body starts from the frame of that file (every MDM_MDX_STRIDE-th)
   its offsets agree on best before the fit - for ET's bodies a frame standing at
   rest, 0.45-0.59 units apart against 3.2-4.1 from the game's first pose - and the
   fit then ends nearer than ever: naked.mdm 0.046 and the Allied bodies 0.044
   (from the game's own pose 0.090-0.187, from the session's first 0.143-0.144),
   the Axis 0.157 (0.177-0.239, 0.224), the Axis medic 0.050 as before
   (fixes/hold19 logs/fit_*.txt). The same file gives the same start in every
   session, so a body's fit is the same each time. If the file is missing or not
   one this reads, the start is the kept pose or the game's first, as before. */
#define MDM_MDX_FILE        "animations/human/base/body.mdx"
#define MDM_MDX_IDENT       MakeLittleLong('M','D','X','W')
#define MDM_MDX_VERSION     2
#define MDM_MDX_HEADER      (8 + 64 + 4 * 6)
#define MDM_MDX_BONE        (64 + 4 * 4)
#define MDM_MDX_STRIDE      8

static struct {
    int     state;          // 0 not read, 1 read, -1 not one this reads
    int     num_bones, num_frames;  // frames kept: every MDM_MDX_STRIDE-th
    float   (*poses)[12];   // num_frames x num_bones
} mdm_mdx;

static bool mdm_mdx_load(void)
{
    byte *buf = NULL;

    if (mdm_mdx.state)
        return mdm_mdx.state > 0;
    const int len = FS_LoadFile(MDM_MDX_FILE, (void **)&buf);
    if (len < 0 || !buf)
        return false;   // not found now (not an ET map yet?): asked again later
    mdm_mdx.state = -1;
    if (len < MDM_MDX_HEADER || rd32(buf) != MDM_MDX_IDENT || rd32(buf + 4) != MDM_MDX_VERSION)
        goto done;
    const uint32_t nf = rd32(buf + 72), nb = rd32(buf + 76), ofs_frames = rd32(buf + 80), ofs_bones = rd32(buf + 84);
    const uint64_t frame_size = 52 + 12 * (uint64_t)nb;
    if (nf < 1 || nb < 1 || nb > MDM_MAX_BONES || !in_range(ofs_bones, (uint64_t)nb * MDM_MDX_BONE, len) ||
        !in_range(ofs_frames, frame_size * nf, len))
        goto done;
    int parent[MDM_MAX_BONES];
    float dist[MDM_MAX_BONES];
    for (uint32_t b = 0; b < nb; b++) {
        parent[b] = (int)rd32(buf + ofs_bones + b * MDM_MDX_BONE + 64);
        dist[b] = rdf(buf + ofs_bones + b * MDM_MDX_BONE + 72);
        if (parent[b] >= (int)b || (b == 0) != (parent[b] < 0) || !isfinite(dist[b]))
            goto done;      // each bone after its parent, one root
    }
    const int kept = (nf + MDM_MDX_STRIDE - 1) / MDM_MDX_STRIDE;
    mdm_mdx.poses = Z_Malloc(sizeof(*mdm_mdx.poses) * nb * kept);
    for (int k = 0; k < kept; k++) {
        const byte *fr = buf + ofs_frames + frame_size * k * MDM_MDX_STRIDE;
        float (*pose)[12] = mdm_mdx.poses + nb * k;
        for (uint32_t b = 0; b < nb; b++) {
            const byte *c = fr + 52 + 12 * b;
            vec3_t angles, axis[3], way, t;
            for (int i = 0; i < 3; i++)
                angles[i] = (int16_t)(c[i * 2] | (c[i * 2 + 1] << 8)) * (360.0f / 65536);
            AnglesToAxis(angles, axis);
            if (parent[b] < 0) {
                for (int i = 0; i < 3; i++)
                    t[i] = rdf(fr + 40 + i * 4);    // the frame's root place
            } else {
                const vec3_t lie = { (int16_t)(c[8] | (c[9] << 8)) * (360.0f / 65536),
                                     (int16_t)(c[10] | (c[11] << 8)) * (360.0f / 65536), 0 };
                AngleVectors(lie, way, NULL, NULL);
                for (int i = 0; i < 3; i++)
                    t[i] = pose[parent[b]][i * 4 + 3] + dist[b] * way[i];
            }
            for (int i = 0; i < 3; i++) {
                pose[b][i * 4 + 0] = axis[i][0];
                pose[b][i * 4 + 1] = axis[i][1];
                pose[b][i * 4 + 2] = axis[i][2];
                pose[b][i * 4 + 3] = t[i];
            }
        }
    }
    for (int k = 0; k < kept; k++) {
        if (!mdm_pose_sane((const float (*)[12])(mdm_mdx.poses + nb * k), (int)nb)) {
            Z_Free(mdm_mdx.poses);
            mdm_mdx.poses = NULL;
            goto done;
        }
    }
    mdm_mdx.num_bones = (int)nb;
    mdm_mdx.num_frames = kept;
    mdm_mdx.state = 1;
    if (Cvar_VariableInteger("etl_show"))
        Com_Printf("%s: %d bones, %u frames (%d read): the bodies' start\n", MDM_MDX_FILE, (int)nb, nf, kept);
done:
    if (mdm_mdx.state < 0)
        Com_WPrintf("%s is not an animation file this reads: the bodies start from the game's pose\n", MDM_MDX_FILE);
    FS_FreeFile(buf);
    return mdm_mdx.state > 0;
}

// etl_model_bodies 1 and the file read
static bool mdm_mdx_start(void)
{
    return Cvar_VariableInteger("etl_model_bodies") == 1 && mdm_mdx_load();
}

typedef struct {
    int     bone;
    float   weight;
    vec3_t  offset;
} mdm_weight_t;

typedef struct {
    vec2_t  st;
    int     first, count;   // weights
} mdm_vert_t;

typedef struct {
    char    shader[MAX_QPATH];
    int     first_vert, num_verts;
    int     first_tri, num_tris;
} mdm_surf_t;

/* ---- the skin: "surface,shader" lines, the shader maybe in quotes ---- */

static bool mdm_skin_shader(const char *skin_text, const char *surface, char *out, size_t size)
{
    const size_t want = strlen(surface);

    for (const char *line = skin_text; line && *line; ) {
        const char *eol = strchr(line, '\n');
        while (*line == ' ' || *line == '\t')
            line++;
        const char *comma = strchr(line, ',');
        if (comma && (!eol || comma < eol) && (size_t)(comma - line) == want && !Q_strncasecmp(line, surface, want)) {
            const char *v = comma + 1;
            size_t n = 0;
            while (*v == ' ' || *v == '\t' || *v == '"')
                v++;
            while (v[n] && v[n] != '\n' && v[n] != '\r' && v[n] != ' ' && v[n] != '\t' && v[n] != '"')
                n++;
            if (n > 0 && n < size) {
                memcpy(out, v, n);
                out[n] = 0;
                return true;
            }
        }
        line = eol ? eol + 1 : NULL;
    }
    return false;
}

/* ---- the fit ---- */

typedef struct {
    float   r[3][3];    // rows: out = r * in + t
    vec3_t  t;
} mdm_bone_t;

static void mdm_xform(const mdm_bone_t *b, const vec3_t in, vec3_t out)
{
    for (int i = 0; i < 3; i++)
        out[i] = b->r[i][0] * in[0] + b->r[i][1] * in[1] + b->r[i][2] * in[2] + b->t[i];
}

static float det3(const float m[3][3])
{
    return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1])
         - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
         + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}

// the rotation nearest m (its polar part); false if m is too thin to say
static bool polar3(const float m[3][3], float r[3][3])
{
    float x[3][3], scale = 0;

    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            scale += m[i][j] * m[i][j];
    if (scale <= 0)
        return false;
    scale = 1.0f / sqrtf(scale / 3);
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            x[i][j] = m[i][j] * scale;
    if (det3(x) < 1e-4f)
        return false;   // flat, a line, or a mirror

    for (int it = 0; it < 30; it++) {
        // x = (x + inverse(x) transposed) / 2
        const float d = det3(x);
        float it_[3][3];
        if (fabsf(d) < 1e-8f)
            return false;
        // inverse transposed = cofactor matrix / det
        it_[0][0] = (x[1][1] * x[2][2] - x[1][2] * x[2][1]) / d;
        it_[0][1] = -(x[1][0] * x[2][2] - x[1][2] * x[2][0]) / d;
        it_[0][2] = (x[1][0] * x[2][1] - x[1][1] * x[2][0]) / d;
        it_[1][0] = -(x[0][1] * x[2][2] - x[0][2] * x[2][1]) / d;
        it_[1][1] = (x[0][0] * x[2][2] - x[0][2] * x[2][0]) / d;
        it_[1][2] = -(x[0][0] * x[2][1] - x[0][1] * x[2][0]) / d;
        it_[2][0] = (x[0][1] * x[1][2] - x[0][2] * x[1][1]) / d;
        it_[2][1] = -(x[0][0] * x[1][2] - x[0][2] * x[1][0]) / d;
        it_[2][2] = (x[0][0] * x[1][1] - x[0][1] * x[1][0]) / d;
        float change = 0;
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++) {
                const float n = 0.5f * (x[i][j] + it_[i][j]);
                change += fabsf(n - x[i][j]);
                x[i][j] = n;
            }
        if (change < 1e-6f)
            break;
    }
    memcpy(r, x, sizeof(x));
    return det3(r) > 0.5f;
}

// moves (bones) until the vertices' offsets agree; returns the RMS disagreement
typedef struct {
    double  W, so[3], sp[3], spo[3][3];
    int     n;
} mdm_acc_t;

static float mdm_fit(mdm_bone_t *bones, int num_bones, const mdm_vert_t *verts, int num_verts,
                     const mdm_weight_t *weights, vec3_t *pos, int passes)
{
    float rms = 0;
    mdm_acc_t *acc = Z_Malloc(sizeof(*acc) * num_bones);

    for (int pass = 0; pass <= passes; pass++) {
        // each vertex where its bones put it, on average
        double err = 0;
        int nerr = 0;
        for (int v = 0; v < num_verts; v++) {
            const mdm_vert_t *vt = &verts[v];
            float wsum = 0;
            VectorClear(pos[v]);
            for (int k = 0; k < vt->count; k++) {
                const mdm_weight_t *w = &weights[vt->first + k];
                vec3_t p;
                mdm_xform(&bones[w->bone], w->offset, p);
                VectorMA(pos[v], w->weight, p, pos[v]);
                wsum += w->weight;
            }
            if (wsum > 0)
                VectorScale(pos[v], 1.0f / wsum, pos[v]);
            for (int k = 0; k < vt->count && vt->count > 1; k++) {
                const mdm_weight_t *w = &weights[vt->first + k];
                vec3_t p;
                mdm_xform(&bones[w->bone], w->offset, p);
                err += DistanceSquared(p, pos[v]);
                nerr++;
            }
        }
        rms = nerr ? (float)sqrt(err / nerr) : 0;
        if (pass == passes)
            break;

        // each bone onto its vertices: the best rigid move from its offsets
        memset(acc, 0, sizeof(*acc) * num_bones);
        for (int v = 0; v < num_verts; v++) {
            const mdm_vert_t *vt = &verts[v];
            for (int k = 0; k < vt->count; k++) {
                const mdm_weight_t *w = &weights[vt->first + k];
                mdm_acc_t *a = &acc[w->bone];
                if (w->weight <= 0)
                    continue;
                a->W += w->weight;
                a->n++;
                for (int i = 0; i < 3; i++) {
                    a->so[i] += w->weight * w->offset[i];
                    a->sp[i] += w->weight * pos[v][i];
                    for (int j = 0; j < 3; j++)
                        a->spo[i][j] += w->weight * pos[v][i] * w->offset[j];
                }
            }
        }
        for (int b = 0; b < num_bones; b++) {
            const mdm_acc_t *a = &acc[b];
            if (a->n < 1 || a->W <= 0)
                continue;
            float m[3][3], r[3][3];
            vec3_t mo, mp;
            for (int i = 0; i < 3; i++) {
                mo[i] = (float)(a->so[i] / a->W);
                mp[i] = (float)(a->sp[i] / a->W);
            }
            for (int i = 0; i < 3; i++)
                for (int j = 0; j < 3; j++)
                    m[i][j] = (float)(a->spo[i][j] - a->W * mp[i] * mo[j]);
            if (a->n >= 3 && polar3(m, r))
                memcpy(bones[b].r, r, sizeof(r));
            // and where it stands, turned as it is
            for (int i = 0; i < 3; i++)
                bones[b].t[i] = mp[i] - (bones[b].r[i][0] * mo[0] + bones[b].r[i][1] * mo[1] + bones[b].r[i][2] * mo[2]);
        }
    }
    Z_Free(acc);
    return rms;
}

// a rotation (rows, out = r * in) as the md5mesh's quaternion: x y z, w <= 0
static void mdm_quat(const float r[3][3], float q[4])
{
    const float tr = r[0][0] + r[1][1] + r[2][2];

    if (tr > 0) {
        const float s = sqrtf(tr + 1.0f) * 2;
        q[3] = 0.25f * s;
        q[0] = (r[2][1] - r[1][2]) / s;
        q[1] = (r[0][2] - r[2][0]) / s;
        q[2] = (r[1][0] - r[0][1]) / s;
    } else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) {
        const float s = sqrtf(1.0f + r[0][0] - r[1][1] - r[2][2]) * 2;
        q[3] = (r[2][1] - r[1][2]) / s;
        q[0] = 0.25f * s;
        q[1] = (r[0][1] + r[1][0]) / s;
        q[2] = (r[0][2] + r[2][0]) / s;
    } else if (r[1][1] > r[2][2]) {
        const float s = sqrtf(1.0f + r[1][1] - r[0][0] - r[2][2]) * 2;
        q[3] = (r[0][2] - r[2][0]) / s;
        q[0] = (r[0][1] + r[1][0]) / s;
        q[1] = 0.25f * s;
        q[2] = (r[1][2] + r[2][1]) / s;
    } else {
        const float s = sqrtf(1.0f + r[2][2] - r[0][0] - r[1][1]) * 2;
        q[3] = (r[1][0] - r[0][1]) / s;
        q[0] = (r[0][2] + r[2][0]) / s;
        q[1] = (r[1][2] + r[2][1]) / s;
        q[2] = 0.25f * s;
    }
    const float len = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    const float sign = q[3] > 0 ? -1.0f : 1.0f;
    for (int i = 0; i < 4; i++)
        q[i] = len > 0 ? q[i] * sign / len : 0;
}

/* ---- the text ---- */

typedef struct {
    char    *data;
    size_t  len, size;
} mdm_text_t;

static void q_printf(2, 3) mdm_out(mdm_text_t *t, const char *fmt, ...)
{
    va_list ap;

    if (t->size - t->len < 256) {
        t->size = t->size * 2 + 4096;
        char *n = Z_Malloc(t->size);
        if (t->data) {
            memcpy(n, t->data, t->len);
            Z_Free(t->data);
        }
        t->data = n;
    }
    va_start(ap, fmt);
    const int n = Q_vsnprintf(t->data + t->len, t->size - t->len, fmt, ap);
    va_end(ap);
    if (n > 0)
        t->len += min((size_t)n, t->size - t->len - 1);
}

/*
The .mdm in *data (len bytes) as a .md5mesh's text: *data and *len replaced
(Z_Malloc'd, NUL ended) and the file freed. (source) is its path (the start
pose's key), (name) the name it is registered under (its skin's). False
(data untouched) if it is not one this reads.
*/
// the fits made (ONE FIT PER BODY, MOD_ConvertMDM)
#define MDM_FITS        32
static struct {
    uint64_t    key;
    int         num_bones;
    float       before, after;
    int         frame;          // of the animations' kept frames, -1 none
    mdm_bone_t  bones[MDM_MAX_BONES];
} mdm_fits[MDM_FITS];
static int mdm_fits_count;

static uint64_t mdm_hash(uint64_t h, const void *data, size_t len)
{
    const byte *p = data;
    for (size_t i = 0; i < len; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

// the bones as (start) has them (3x4 rows), or all at the origin
static void mdm_bones_set(mdm_bone_t *bones, int num_bones, const float (*start)[12])
{
    for (int b = 0; b < num_bones; b++) {
        for (int i = 0; i < 3; i++) {
            for (int j = 0; j < 3; j++)
                bones[b].r[i][j] = start ? start[b][i * 4 + j] : (i == j);
            bones[b].t[i] = start ? start[b][i * 4 + 3] : 0;
        }
    }
}

bool MOD_ConvertMDM(byte **data, int *len, const char *source, const char *name)
{
    const byte      *src = *data;
    const uint64_t  srclen = (uint64_t)*len;
    mdm_surf_t      surfs[MDM_MAX_SURFS];
    int             num_surfs = 0, num_verts = 0, num_weights = 0, num_tris = 0, max_bone = -1;

    if (!MOD_IsMDM(src, srclen) || rd32(src + 4) != MDM_VERSION)
        return false;

    const uint32_t nsurf = rd32(src + 8 + 64 + 8);
    const uint32_t ofs_surf = rd32(src + 8 + 64 + 12);
    if (nsurf < 1 || nsurf > MDM_MAX_SURFS)
        return false;

    // the skin's text, if it has one
    char *skin_text = NULL;
    const char *skin = MOD_ETSkinFile(name);
    if (skin)
        FS_LoadFile(skin, (void **)&skin_text);

    // first pass: sizes, checks
    uint64_t off = ofs_surf;
    for (uint32_t s = 0; s < nsurf; s++) {
        if (!in_range(off, MDM_SURF_HEADER, srclen))
            goto fail;
        const byte *sh = src + off;
        const uint32_t nv = rd32(sh + 4 + 128 + 12), ov = rd32(sh + 4 + 128 + 16);
        const uint32_t nt = rd32(sh + 4 + 128 + 20), ot = rd32(sh + 4 + 128 + 24);
        const uint32_t oend = rd32(sh + 4 + 128 + 40);
        if (oend < MDM_SURF_HEADER || !in_range(off, oend, srclen) || nv > 65536 || nt > 65536 ||
            !in_range(ot, (uint64_t)nt * 12, oend))
            goto fail;
        uint64_t vo = ov;
        for (uint32_t v = 0; v < nv; v++) {
            if (!in_range(vo, 24, oend))
                goto fail;
            const uint32_t nw = rd32(sh + vo + 20);
            if (nw < 1 || nw > 32 || !in_range(vo + 24, (uint64_t)nw * 20, oend))
                goto fail;
            for (uint32_t k = 0; k < nw; k++) {
                const int b = (int)rd32(sh + vo + 24 + k * 20);
                if (b < 0 || b >= MDM_MAX_BONES)
                    goto fail;
                max_bone = max(max_bone, b);
            }
            num_weights += nw;
            vo += 24 + (uint64_t)nw * 20;
        }
        for (uint32_t t = 0; t < nt * 3; t++)
            if (rd32(sh + ot + t * 4) >= nv)
                goto fail;
        num_verts += nv;
        num_tris += nt;
        off += oend;
    }
    if (num_verts < 3 || num_tris < 1)
        goto fail;

    mdm_vert_t *verts = Z_Mallocz(sizeof(*verts) * num_verts);
    mdm_weight_t *weights = Z_Mallocz(sizeof(*weights) * num_weights);
    int *tris = Z_Mallocz(sizeof(int) * 3 * num_tris);
    vec3_t *pos = Z_Mallocz(sizeof(vec3_t) * num_verts);

    // second pass: read it all
    int vi = 0, wi = 0, ti = 0;
    off = ofs_surf;
    for (uint32_t s = 0; s < nsurf; s++) {
        const byte *sh = src + off;
        const uint32_t nv = rd32(sh + 4 + 128 + 12), ov = rd32(sh + 4 + 128 + 16);
        const uint32_t nt = rd32(sh + 4 + 128 + 20), ot = rd32(sh + 4 + 128 + 24);
        mdm_surf_t *sf = &surfs[num_surfs];
        char surfname[65], own[65];

        memcpy(surfname, sh + 4, 64);
        surfname[64] = 0;
        memcpy(own, sh + 4 + 64, 64);
        own[64] = 0;
        if (!skin_text || !mdm_skin_shader(skin_text, surfname, sf->shader, sizeof(sf->shader)))
            Q_strlcpy(sf->shader, own, sizeof(sf->shader));
        sf->first_vert = vi;
        sf->num_verts = nv;
        sf->first_tri = ti;
        sf->num_tris = nt;

        uint64_t vo = ov;
        for (uint32_t v = 0; v < nv; v++, vi++) {
            const uint32_t nw = rd32(sh + vo + 20);
            verts[vi].st[0] = rdf(sh + vo + 12);
            verts[vi].st[1] = rdf(sh + vo + 16);
            verts[vi].first = wi;
            verts[vi].count = nw;
            for (uint32_t k = 0; k < nw; k++, wi++) {
                const byte *w = sh + vo + 24 + k * 20;
                weights[wi].bone = (int)rd32(w);
                weights[wi].weight = rdf(w + 4);
                for (int i = 0; i < 3; i++)
                    weights[wi].offset[i] = rdf(w + 8 + i * 4);
            }
            vo += 24 + (uint64_t)nw * 20;
        }
        for (uint32_t t = 0; t < nt; t++, ti++)
            for (int i = 0; i < 3; i++)
                tris[ti * 3 + i] = (int)rd32(sh + ot + (t * 3 + i) * 4);

        // a surface the skin hides is left out
        if (!Q_stristr(sf->shader, "nodraw") && sf->shader[0])
            num_surfs++;
        off += rd32(sh + 4 + 128 + 40);
    }

    // the bones: as ET's game had them, then fitted
    int num_bones = max_bone + 1, pose_count;
    const float (*start)[12] = mdm_pose(source, &pose_count);
    bool other = false;
    // etl_model_bodies 1: from a frame of the body's animations (THE START FROM THE BODY'S ANIMATIONS)
    const bool from_mdx = mdm_mdx_start() && mdm_mdx.num_bones > max_bone;
    int mdx_frame = -1;
    /* with etl_model_bodies 1 every body starts from the session's first pose (or
       the one kept), its own too: the same start each time, so a body's fit is
       made once a session (ONE FIT PER BODY below) - when its animations are not read */
    const bool first = !from_mdx && Cvar_VariableInteger("etl_model_bodies") > 0 && mdm_first_pose >= 0 &&
                       mdm_poses[mdm_first_pose].count > max_bone && Cvar_VariableInteger("etl_model_preload") > 0;
    const int another = first ? mdm_first_pose : mdm_last_pose;
    if (from_mdx) {
        start = (const float (*)[12])mdm_mdx.poses;     // frame chosen below
        pose_count = mdm_mdx.num_bones;
        other = true;
    } else if ((!start || first) && another >= 0 && mdm_poses[another].count > max_bone &&
        Cvar_VariableInteger("etl_model_preload") > 0) {
        start = (const float (*)[12])mdm_poses[another].bones;    // another body's (R_ETMDMPoseKnown)
        pose_count = mdm_poses[another].count;
        other = true;
    }
    if (start && pose_count > max_bone)
        num_bones = pose_count;     // as many joints as the game poses
    mdm_bone_t *bones = Z_Mallocz(sizeof(*bones) * num_bones);
    /* ONE FIT PER BODY (etl_model_bodies 1; review_day/fixes/load17): a body is
       made once per skin the game draws it with (naked.mdm ten times, the four
       Axis classes' bodies the same file), and each was fitted again: ~18 ms of
       the ~20 per body. The fitted bones are kept, keyed by the file's bytes and
       the start pose (from the animations: the file's bytes alone, the frame being
       chosen from them), and taken again - the same numbers the fit gives. */
    const bool cache = Cvar_VariableInteger("etl_model_bodies") > 0;
    uint64_t key = 0;
    int slot = -1;
    float before = 0, after = 0;
    const uint64_t fit_t0 = Sys_Microseconds();
    if (cache) {
        key = mdm_hash(14695981039346656037ULL, src, (size_t)srclen);
        key = mdm_hash(key, &num_bones, sizeof(num_bones));
        if (from_mdx)
            key = mdm_hash(key, MDM_MDX_FILE, sizeof(MDM_MDX_FILE));
        else if (start)
            key = mdm_hash(key, start, sizeof(float) * 12 * min(num_bones, pose_count));
        for (int c = 0; c < mdm_fits_count; c++)
            if (mdm_fits[c].key == key && mdm_fits[c].num_bones == num_bones)
                slot = c;
    }
    if (slot >= 0) {
        memcpy(bones, mdm_fits[slot].bones, sizeof(*bones) * num_bones);
        before = mdm_fits[slot].before;
        after = mdm_fits[slot].after;
        mdx_frame = mdm_fits[slot].frame;
    } else {
        if (from_mdx) {
            // the frame whose pose the offsets agree on best
            float best = 0;
            for (int k = 0; k < mdm_mdx.num_frames; k++) {
                mdm_bones_set(bones, num_bones, (const float (*)[12])(mdm_mdx.poses + mdm_mdx.num_bones * k));
                const float d = mdm_fit(bones, num_bones, verts, num_verts, weights, pos, 0);
                if (mdx_frame < 0 || d < best) {
                    best = d;
                    mdx_frame = k;
                }
            }
            start = (const float (*)[12])(mdm_mdx.poses + mdm_mdx.num_bones * mdx_frame);
        }
        mdm_bones_set(bones, num_bones, start);
        before = mdm_fit(bones, num_bones, verts, num_verts, weights, pos, 0);
        after = mdm_fit(bones, num_bones, verts, num_verts, weights, pos, MDM_FIT_PASSES);
        if (cache && num_bones <= MDM_MAX_BONES) {
            const int c = mdm_fits_count < MDM_FITS ? mdm_fits_count++ : (int)(key % MDM_FITS);
            mdm_fits[c].key = key;
            mdm_fits[c].num_bones = num_bones;
            mdm_fits[c].before = before;
            mdm_fits[c].after = after;
            mdm_fits[c].frame = mdx_frame;
            memcpy(mdm_fits[c].bones, bones, sizeof(*bones) * num_bones);
        }
    }
    if (Cvar_VariableInteger("etl_show"))
        Com_Printf("%s (%s): %d bones, %d verts, %d surfaces drawn; bind pose %s from %s: offsets disagree %.3f -> %.3f units%s\n",
                source, name, num_bones, num_verts, num_surfs, slot >= 0 ? "as fitted before" : "fitted",
                from_mdx ? va("its animations' frame %d", mdx_frame * MDM_MDX_STRIDE) :
                other ? (first ? "the session's first pose" : "the game's pose of another body") : start ? "the game's pose" : "nothing", before, after,
                cache ? va(", %.1f ms", (Sys_Microseconds() - fit_t0) / 1000.0) : "");

    // the .md5mesh
    mdm_text_t t = { 0 };
    mdm_out(&t, "MD5Version 10\ncommandline \"%s\"\nnumJoints %d\nnumMeshes %d\njoints {\n", source, num_bones, num_surfs);
    for (int b = 0; b < num_bones; b++) {
        float q[4];
        mdm_quat(bones[b].r, q);
        mdm_out(&t, "\"b%d\" -1 ( %.6f %.6f %.6f ) ( %.7f %.7f %.7f )\n", b,
                bones[b].t[0], bones[b].t[1], bones[b].t[2], q[0], q[1], q[2]);
    }
    mdm_out(&t, "}\n");
    for (int s = 0; s < num_surfs; s++) {
        const mdm_surf_t *sf = &surfs[s];
        int wfirst = verts[sf->first_vert].first, wcount = 0;
        for (int v = 0; v < sf->num_verts; v++)
            wcount += verts[sf->first_vert + v].count;
        mdm_out(&t, "mesh {\nshader \"et:%s\"\nnumverts %d\n", sf->shader, sf->num_verts);
        for (int v = 0; v < sf->num_verts; v++) {
            const mdm_vert_t *vt = &verts[sf->first_vert + v];
            mdm_out(&t, "vert %d ( %.6f %.6f ) %d %d\n", v, vt->st[0], vt->st[1], vt->first - wfirst, vt->count);
        }
        mdm_out(&t, "numtris %d\n", sf->num_tris);
        for (int i = 0; i < sf->num_tris; i++) {
            const int *tr = &tris[(sf->first_tri + i) * 3];
            mdm_out(&t, "tri %d %d %d %d\n", i, tr[0], tr[1], tr[2]);
        }
        mdm_out(&t, "numweights %d\n", wcount);
        for (int w = 0; w < wcount; w++) {
            const mdm_weight_t *wt = &weights[wfirst + w];
            mdm_out(&t, "weight %d %d %.6f ( %.6f %.6f %.6f )\n", w, wt->bone, wt->weight,
                    wt->offset[0], wt->offset[1], wt->offset[2]);
        }
        mdm_out(&t, "}\n");
    }

    Z_Free(verts);
    Z_Free(weights);
    Z_Free(tris);
    Z_Free(pos);
    Z_Free(bones);
    if (skin_text)
        FS_FreeFile(skin_text);
    if (!num_surfs || !t.data) {
        Z_Free(t.data);
        return false;
    }

    FS_FreeFile(*data);
    *data = (byte *)t.data;
    *len = (int)t.len;
    return true;

fail:
    if (skin_text)
        FS_FreeFile(skin_text);
    return false;
}
