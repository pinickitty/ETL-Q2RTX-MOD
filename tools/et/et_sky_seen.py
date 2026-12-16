"""What a place on an Enemy Territory map sees of its sky, from the map file.

    python -I tools/et/et_sky_seen.py <pk3> <map> "x,y,z" ["nx,ny,nz"] [rays]

From the place (lifted 2 units along the facing, default straight up), <rays>
lines of sight (default 100) spread as a matt surface gathers light, each to
the first surface it meets: the share that ends on a sky surface, on nothing
at all (it leaves the map between surfaces), on a cut-out or see-through
shader (leaves, grates: "surfaceparm trans" by name is not in the file, so
these are told by having no lightmap), and on solid surfaces. The path tracer
takes the sky's light only from lines that end on a sky surface; the game's
compiler lit a point from every direction nothing solid stood in.
Reads only; one thread; plain Python, about ten seconds a place.
"""
import importlib.util
import math
import os
import re
import struct
import sys
import zipfile

spec = importlib.util.spec_from_file_location('et_lightmap_at', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'et_lightmap_at.py'))
lm = importlib.util.module_from_spec(spec)
spec.loader.exec_module(lm)


def main():
    pk3, name = sys.argv[1], sys.argv[2]
    place = [float(v) for v in re.split(r'[, ]+', sys.argv[3].strip())]
    n = [float(v) for v in re.split(r'[, ]+', sys.argv[4].strip())] if len(sys.argv) > 4 else [0.0, 0.0, 1.0]
    rays = int(sys.argv[5]) if len(sys.argv) > 5 else 100
    ln = math.sqrt(sum(v * v for v in n))
    n = [v / ln for v in n]
    org = [place[k] + n[k] * 2.0 for k in range(3)]

    z = zipfile.ZipFile(pk3)
    data = z.read('maps/%s.bsp' % name)
    lumps = [struct.unpack_from('<ii', data, 8 + 8 * i) for i in range(17)]
    off, sz = lumps[1]
    shaders = []
    for i in range(sz // 72):
        nm = data[off + i * 72: off + i * 72 + 64].split(bytes(1))[0].decode('latin-1')
        surf, cont = struct.unpack_from('<ii', data, off + i * 72 + 64)
        shaders.append((nm, surf, cont))
    voff = lumps[10][0]
    ioff = lumps[11][0]
    soff, sln = lumps[13]

    tris = []
    for i in range(sln // 104):
        (shader, fog, kind, first_vert, num_verts, first_index, num_indexes, lm_num) = struct.unpack_from('<8i', data, soff + i * 104)
        if kind not in (1, 3) or num_indexes < 3:
            continue
        verts = [struct.unpack_from('<3f', data, voff + (first_vert + v) * 44) for v in range(num_verts)]
        # only what stands on the facing's side of the place
        if max((v[0] - org[0]) * n[0] + (v[1] - org[1]) * n[1] + (v[2] - org[2]) * n[2] for v in verts) <= 0:
            continue
        nm, surf, cont = shaders[shader] if 0 <= shader < len(shaders) else ('?', 0, 0)
        sky = bool(surf & 0x4)                       # SURF_SKY
        thin = bool(cont & 0x20000000) or lm_num < 0 and not sky   # translucent, or a model's unlit skin
        idx = struct.unpack_from('<%di' % num_indexes, data, ioff + first_index * 4)
        for t in range(num_indexes // 3):
            tris.append((verts[idx[t * 3]], verts[idx[t * 3 + 1]], verts[idx[t * 3 + 2]], 0 if sky else 2 if thin else 1, nm))

    # a frame round the facing
    a = [1.0, 0.0, 0.0] if abs(n[0]) < 0.9 else [0.0, 1.0, 0.0]
    t1 = [n[1] * a[2] - n[2] * a[1], n[2] * a[0] - n[0] * a[2], n[0] * a[1] - n[1] * a[0]]
    l1 = math.sqrt(sum(v * v for v in t1))
    t1 = [v / l1 for v in t1]
    t2 = [n[1] * t1[2] - n[2] * t1[1], n[2] * t1[0] - n[0] * t1[2], n[0] * t1[1] - n[1] * t1[0]]

    count = {'sky': 0, 'nothing': 0, 'cut-out': 0, 'solid': 0}
    through = 0
    solid_names = {}
    side = max(1, int(round(math.sqrt(rays))))
    total = side * side
    for i in range(side):
        for j in range(side):
            # cosine-weighted, one line a cell
            u, v = (i + 0.5) / side, (j + 0.5) / side
            r, phi = math.sqrt(u), 2 * math.pi * v
            x, y, zc = r * math.cos(phi), r * math.sin(phi), math.sqrt(max(0.0, 1 - u))
            d = [t1[k] * x + t2[k] * y + n[k] * zc for k in range(3)]
            best = None
            best_solid = None
            for tri in tris:
                h = lm.ray_triangle(org, d, tri[0], tri[1], tri[2])
                if not h:
                    continue
                if best is None or h[0] < best[0]:
                    best = (h[0], tri[3], tri[4])
                if tri[3] != 2 and (best_solid is None or h[0] < best_solid[0]):
                    best_solid = (h[0], tri[3], tri[4])
            if best is None:
                count['nothing'] += 1
            elif best[1] == 0:
                count['sky'] += 1
            elif best[1] == 2:
                count['cut-out'] += 1
                # what stands behind the leaves
                if best_solid is None or best_solid[1] == 0:
                    through += 1
            else:
                count['solid'] += 1
                solid_names[best[2]] = solid_names.get(best[2], 0) + 1
    print('%s at %.0f %.0f %.0f facing %.2f %.2f %.2f, %d lines:' % (name, place[0], place[1], place[2], n[0], n[1], n[2], total))
    print('  sky surface %.2f, nothing %.2f, cut-out or see-through first %.2f (of those, open sky behind: %.2f of all), solid %.2f' % (
        count['sky'] / total, count['nothing'] / total, count['cut-out'] / total, through / total, count['solid'] / total))
    top = sorted(solid_names.items(), key=lambda kv: -kv[1])[:4]
    print('  solid: ' + ', '.join('%s %.2f' % (k, v / total) for k, v in top))


if __name__ == '__main__':
    main()
