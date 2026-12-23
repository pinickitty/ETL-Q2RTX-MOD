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
ENEMY TERRITORY'S COMPRESSED MD3 (.mdc), READ AS AN MD3 (2026-12-11, ET
Step 4b).

Written fresh from the file layout; no ET code. Many of ET's map objects
and weapons are .mdc: an MD3 whose surfaces keep a few whole ("base")
frames and give the others as small offsets from the base frame before
them. Nothing here draws one: the file is rewritten as the MD3 it was made
from, in memory, and the MD3 loader takes it from there.

  header    ident "IDPC", version 2, name[64], flags, frames, tags,
            surfaces, skins, then the offsets of the frames (MD3's frame
            records), tag names (64 bytes each), tags (per frame: per tag
            int16 xyz in MD3 units, int16 angles in 360/32700 degrees),
            surfaces, end
  surface   ident, name[64], flags, compressed frames, base frames,
            shaders, verts, triangles, then the offsets (from the surface)
            of the triangles (3 int32), shaders (MD3's), st (2 floats),
            base vertexes (MD3's: int16 xyz, 2 normal bytes, per base
            frame), compressed vertexes (one uint32 per vertex per
            compressed frame: 8 bits an axis, 127 = 0, 0.05 units a step;
            the top 8 bits a normal from a table), each frame's base frame
            (int16) and compressed frame (int16, -1 for a base frame), end

A compressed frame's vertex is its base frame's plus the offset. Its normal
is taken from the base frame (the table is not carried here): the path
tracer's smooth shading on a moving part barely shows the difference.
*/

#include "shared/shared.h"
#include "common/common.h"
#include "common/cvar.h"
#include "common/files.h"
#include "format/md3.h"
#include "refresh/models.h"

#define MDC_IDENT       MakeLittleLong('I','D','P','C')
#define MDC_VERSION     2
#define MDC_HEADER      (4 * 2 + 64 + 4 * 10)
#define MDC_SURF_HEADER (4 + 64 + 4 * 14)
#define MDC_ANGLE_SCALE (360.0f / 32700.0f)

static uint32_t rd32(const byte *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int16_t rd16(const byte *p)
{
    return (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static bool in_file(uint64_t ofs, uint64_t size, uint64_t len)
{
    return ofs <= len && size <= len - ofs;
}

bool MOD_IsMDC(const byte *data, size_t len)
{
    return len >= MDC_HEADER && rd32(data) == MDC_IDENT;
}

/*
The .mdc in *data (len bytes) as an MD3: *data and *len are replaced with a
Z_Malloc'd MD3 and the file freed. False (data untouched) if it is not one
this reads.
*/
bool MOD_ConvertMDC(byte **data, int *len)
{
    const byte  *src = *data;
    const uint64_t srclen = (uint64_t)*len;

    if (!MOD_IsMDC(src, srclen) || rd32(src + 4) != MDC_VERSION)
        return false;

    const byte  *h = src + 8 + 64;
    const uint32_t flags = rd32(h + 0);
    const uint32_t num_frames = rd32(h + 4);
    const uint32_t num_tags = rd32(h + 8);
    const uint32_t num_surfs = rd32(h + 12);
    const uint32_t num_skins = rd32(h + 16);
    const uint32_t ofs_frames = rd32(h + 20);
    const uint32_t ofs_tagnames = rd32(h + 24);
    const uint32_t ofs_tags = rd32(h + 28);
    const uint32_t ofs_surfs = rd32(h + 32);

    if (num_frames < 1 || num_frames > MD3_MAX_FRAMES || num_surfs > MD3_MAX_MESHES || num_tags > MD3_MAX_TAGS)
        return false;
    if (!in_file(ofs_frames, (uint64_t)num_frames * sizeof(dmd3frame_t), srclen) ||
        !in_file(ofs_tagnames, (uint64_t)num_tags * 64, srclen) ||
        !in_file(ofs_tags, (uint64_t)num_tags * num_frames * 12, srclen))
        return false;

    // first pass: check every surface and add up the MD3's size
    uint64_t outlen = sizeof(dmd3header_t) + (uint64_t)num_frames * sizeof(dmd3frame_t) +
                      (uint64_t)num_frames * num_tags * sizeof(dmd3tag_t);
    uint64_t off = ofs_surfs;
    for (uint32_t s = 0; s < num_surfs; s++) {
        if (!in_file(off, MDC_SURF_HEADER, srclen))
            return false;
        const byte *sh = src + off + 4 + 64 + 4;
        const uint32_t ncomp = rd32(sh + 0), nbase = rd32(sh + 4), nshaders = rd32(sh + 8);
        const uint32_t nverts = rd32(sh + 12), ntris = rd32(sh + 16);
        const uint32_t o_tris = rd32(sh + 20), o_shaders = rd32(sh + 24), o_st = rd32(sh + 28);
        const uint32_t o_xyz = rd32(sh + 32), o_comp = rd32(sh + 36), o_fbase = rd32(sh + 40);
        const uint32_t o_fcomp = rd32(sh + 44), o_end = rd32(sh + 48);

        if (nverts < 1 || nverts > MD3_MAX_VERTS || ntris < 1 || ntris > MD3_MAX_TRIANGLES ||
            nshaders > MD3_MAX_SKINS || nbase < 1 || o_end < MDC_SURF_HEADER || !in_file(off, o_end, srclen))
            return false;
        if (!in_file(o_tris, (uint64_t)ntris * 12, o_end) || !in_file(o_shaders, (uint64_t)nshaders * 68, o_end) ||
            !in_file(o_st, (uint64_t)nverts * 8, o_end) || !in_file(o_xyz, (uint64_t)nverts * nbase * 8, o_end) ||
            !in_file(o_comp, (uint64_t)nverts * ncomp * 4, o_end) || !in_file(o_fbase, (uint64_t)num_frames * 2, o_end) ||
            !in_file(o_fcomp, (uint64_t)num_frames * 2, o_end))
            return false;
        // every frame's base and compressed frame in range
        for (uint32_t f = 0; f < num_frames; f++) {
            const int b = rd16(src + off + o_fbase + f * 2), c = rd16(src + off + o_fcomp + f * 2);
            if (b < 0 || (uint32_t)b >= nbase || (c >= 0 && (uint32_t)c >= ncomp))
                return false;
        }
        outlen += sizeof(dmd3mesh_t) + (uint64_t)nshaders * sizeof(dmd3skin_t) + (uint64_t)ntris * 12 +
                  (uint64_t)nverts * sizeof(dmd3coord_t) + (uint64_t)num_frames * nverts * sizeof(dmd3vertex_t);
        off += o_end;
    }
    if (outlen > INT_MAX)
        return false;

    byte *out = Z_Mallocz((size_t)outlen);
    size_t dst = 0;

    dmd3header_t oh;
    memset(&oh, 0, sizeof(oh));
    oh.ident = LittleLong(MD3_IDENT);
    oh.version = LittleLong(MD3_VERSION);
    memcpy(oh.filename, src + 8, 64);
    oh.filename[63] = 0;
    oh.flags = LittleLong(flags);
    oh.num_frames = LittleLong(num_frames);
    oh.num_tags = LittleLong(num_tags);
    oh.num_meshes = LittleLong(num_surfs);
    oh.num_skins = LittleLong(num_skins);
    dst = sizeof(oh);

    // frames: the same records as an MD3's
    oh.ofs_frames = LittleLong((uint32_t)dst);
    memcpy(out + dst, src + ofs_frames, num_frames * sizeof(dmd3frame_t));
    dst += num_frames * sizeof(dmd3frame_t);

    // tags: names once, then each frame's angles back to an axis
    oh.ofs_tags = LittleLong((uint32_t)dst);
    for (uint32_t f = 0; f < num_frames; f++) {
        for (uint32_t t = 0; t < num_tags; t++) {
            const byte *in = src + ofs_tags + (f * num_tags + t) * 12;
            dmd3tag_t tag;
            vec3_t angles, axis[3];

            memset(&tag, 0, sizeof(tag));
            memcpy(tag.name, src + ofs_tagnames + t * 64, 64);
            tag.name[63] = 0;
            for (int k = 0; k < 3; k++) {
                tag.origin[k] = LittleFloat(rd16(in + k * 2) * MD3_XYZ_SCALE);
                angles[k] = rd16(in + 6 + k * 2) * MDC_ANGLE_SCALE;
            }
            AnglesToAxis(angles, axis);
            for (int a = 0; a < 3; a++)
                for (int k = 0; k < 3; k++)
                    tag.axis[a][k] = LittleFloat(axis[a][k]);
            memcpy(out + dst, &tag, sizeof(tag));
            dst += sizeof(tag);
        }
    }

    // surfaces
    oh.ofs_meshes = LittleLong((uint32_t)dst);
    off = ofs_surfs;
    for (uint32_t s = 0; s < num_surfs; s++) {
        const byte *surf = src + off;
        const byte *sh = surf + 4 + 64 + 4;
        const uint32_t nbase = rd32(sh + 4), nshaders = rd32(sh + 8);
        const uint32_t nverts = rd32(sh + 12), ntris = rd32(sh + 16);
        const uint32_t o_tris = rd32(sh + 20), o_shaders = rd32(sh + 24), o_st = rd32(sh + 28);
        const uint32_t o_xyz = rd32(sh + 32), o_comp = rd32(sh + 36), o_fbase = rd32(sh + 40);
        const uint32_t o_fcomp = rd32(sh + 44), o_end = rd32(sh + 48);
        const size_t mesh_start = dst;
        dmd3mesh_t mh;

        (void)nbase;
        memset(&mh, 0, sizeof(mh));
        mh.ident = LittleLong(MD3_IDENT);
        memcpy(mh.name, surf + 4, 64);
        mh.name[63] = 0;
        mh.flags = LittleLong(rd32(surf + 4 + 64));
        mh.num_frames = LittleLong(num_frames);
        mh.num_skins = LittleLong(nshaders);
        mh.num_verts = LittleLong(nverts);
        mh.num_tris = LittleLong(ntris);
        dst += sizeof(mh);

        mh.ofs_skins = LittleLong((uint32_t)(dst - mesh_start));
        memcpy(out + dst, surf + o_shaders, nshaders * sizeof(dmd3skin_t));
        dst += nshaders * sizeof(dmd3skin_t);

        mh.ofs_indexes = LittleLong((uint32_t)(dst - mesh_start));
        memcpy(out + dst, surf + o_tris, ntris * 12);
        dst += ntris * 12;

        mh.ofs_tcs = LittleLong((uint32_t)(dst - mesh_start));
        memcpy(out + dst, surf + o_st, nverts * sizeof(dmd3coord_t));
        dst += nverts * sizeof(dmd3coord_t);

        mh.ofs_verts = LittleLong((uint32_t)(dst - mesh_start));
        /* A COMPRESSED FRAME'S NEGATIVE CORNERS (etl_mdc_signed; 2026-12-23,
           review_day/fixes/black23). LittleShort is (uint16_t)(x) here
           (shared.h), so a base vertex at -1 read as 65535: plus the offset,
           clamped to 32767 - 512 units out, 8 m. Every compressed frame of an
           .mdc with a corner below 0 on any axis drew triangles to that far
           point. etl_supply's office chair (chair_office3.mdc, ET: props_chair)
           knocked over by a grenade plays its fall up to frame 27 (15 of
           frames 1-27 are compressed): dark walls of triangles across the
           room for ~2.3 s; frame 0 and the base frames were right, so a chair
           at rest was. Five more .mdc in the installed paks have such frames
           (pak0's hiback5 and sidechair3 chairs, weaphits/bullet; et_village's
           waving curtain 2curt_lghtwind, 203 frames). 1: the base corner
           read as the signed number it is (ET: tr_mesh.c LerpCMeshVertexes).
           0: as before. Read at the model's load (a model loaded already
           keeps its frames until it is loaded again: the next map). */
        static cvar_t *mdc_signed;
        if (!mdc_signed)
            mdc_signed = Cvar_Get("etl_mdc_signed", "0", 0);
        const bool signed_base = mdc_signed->integer > 0;
        for (uint32_t f = 0; f < num_frames; f++) {
            const int b = rd16(surf + o_fbase + f * 2), c = rd16(surf + o_fcomp + f * 2);
            const byte *base = surf + o_xyz + (size_t)b * nverts * 8;
            const byte *comp = c >= 0 ? surf + o_comp + (size_t)c * nverts * 4 : NULL;

            for (uint32_t v = 0; v < nverts; v++) {
                dmd3vertex_t vert;
                memcpy(&vert, base + v * 8, sizeof(vert));
                if (comp) {
                    const uint32_t ofs = rd32(comp + v * 4);
                    for (int k = 0; k < 3; k++) {
                        // a step is 0.05 units, an MD3 unit 1/64
                        const float d = ((float)((ofs >> (8 * k)) & 255) - 127.0f) * 0.05f / MD3_XYZ_SCALE;
                        int p = (signed_base ? (int)(int16_t)LittleShort(vert.point[k]) : (int)LittleShort(vert.point[k])) + (int)Q_rint(d);
                        p = p < -32768 ? -32768 : p > 32767 ? 32767 : p;
                        vert.point[k] = LittleShort((int16_t)p);
                    }
                }
                memcpy(out + dst, &vert, sizeof(vert));
                dst += sizeof(vert);
            }
        }

        mh.meshsize = LittleLong((uint32_t)(dst - mesh_start));
        memcpy(out + mesh_start, &mh, sizeof(mh));
        off += o_end;
    }

    oh.ofs_end = LittleLong((uint32_t)dst);
    memcpy(out, &oh, sizeof(oh));

    FS_FreeFile(*data);
    *data = out;
    *len = (int)dst;
    return true;
}
