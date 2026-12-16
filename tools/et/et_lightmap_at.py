"""The baked light of an Enemy Territory map's surfaces near a place.

    python -I tools/et/et_lightmap_at.py <pk3> <map> "x,y,z" [radius] [most]
    python -I tools/et/et_lightmap_at.py <pk3> <map> view "u,v;u,v;..." [camera]

The second form: what the map's picture shows at those places of it (fractions
of its width and height, as tools/et/px.ps1 takes them) - the first surface along
each line of sight from the camera, and its baked light. [camera]: 0 (default)
the first intermission camera, N the Nth limbo camera, or "x,y,z,pitch,yaw";
as the game's level shots are taken (90 degrees across, 4:3).

For every surface with a triangle within <radius> (default 96) of the place:
its shader, how far, which way it faces, and its lightmap's colour at the
nearest point - in the compiler's numbers, where 64 is full light (the game
shows the lightmap four times over). Nearest first, <most> lines (default 24).
A map whose lightmaps are kept outside the file (maps/<map>/lm_NNNN.tga) is
read from there. Reads only; one thread.
"""
import math
import re
import struct
import sys
import zipfile


def closest_on_triangle(p, a, b, c):
    # Ericson, Real-Time Collision Detection 5.1.5; returns the point and its weights
    ab = [b[i] - a[i] for i in range(3)]
    ac = [c[i] - a[i] for i in range(3)]
    ap = [p[i] - a[i] for i in range(3)]
    dot = lambda u, v: u[0] * v[0] + u[1] * v[1] + u[2] * v[2]
    d1, d2 = dot(ab, ap), dot(ac, ap)
    if d1 <= 0 and d2 <= 0:
        return (1.0, 0.0, 0.0)
    bp = [p[i] - b[i] for i in range(3)]
    d3, d4 = dot(ab, bp), dot(ac, bp)
    if d3 >= 0 and d4 <= d3:
        return (0.0, 1.0, 0.0)
    vc = d1 * d4 - d3 * d2
    if vc <= 0 and d1 >= 0 and d3 <= 0:
        v = d1 / (d1 - d3)
        return (1 - v, v, 0.0)
    cp = [p[i] - c[i] for i in range(3)]
    d5, d6 = dot(ab, cp), dot(ac, cp)
    if d6 >= 0 and d5 <= d6:
        return (0.0, 0.0, 1.0)
    vb = d5 * d2 - d1 * d6
    if vb <= 0 and d2 >= 0 and d6 <= 0:
        w = d2 / (d2 - d6)
        return (1 - w, 0.0, w)
    va = d3 * d6 - d5 * d4
    if va <= 0 and (d4 - d3) >= 0 and (d5 - d6) >= 0:
        w = (d4 - d3) / ((d4 - d3) + (d5 - d6))
        return (0.0, 1 - w, w)
    denom = va + vb + vc
    if denom == 0:
        return (1.0, 0.0, 0.0)
    v, w = vb / denom, vc / denom
    return (1 - v - w, v, w)


def read_tga(data):
    idlen, cmap, kind = data[0], data[1], data[2]
    w, h, bpp, desc = struct.unpack_from('<HHBB', data, 12)
    if kind != 2 or bpp not in (24, 32):
        return None
    step = bpp // 8
    off = 18 + idlen
    rows = []
    for y in range(h):
        row = []
        for x in range(w):
            o = off + (y * w + x) * step
            row.append((data[o + 2], data[o + 1], data[o]))
        rows.append(row)
    if not (desc & 0x20):
        rows.reverse()
    return w, h, rows


def entities(text):
    out = []
    for m in re.finditer(r'[{]([^{}]*)[}]', text):
        out.append(dict(re.findall(r'"([^"]*)"[ ]+"([^"]*)"', m.group(1))))
    return out


def camera_of(ents, which):
    """origin, pitch, yaw of the camera a level shot is taken from"""
    parts = re.split(r'[, ]+', which.strip())
    if len(parts) == 5:
        v = [float(x) for x in parts]
        return v[0:3], v[3], v[4]
    n = int(which)
    cls = 'info_limbo_camera' if n > 0 else 'info_player_intermission'
    cams = []
    for e in ents:
        if e.get('classname') != cls or 'origin' not in e:
            continue
        org = [float(x) for x in e['origin'].split()]
        pitch, yaw = 0.0, float(e.get('angle', 0))
        if 'angles' in e:
            a3 = [float(x) for x in e['angles'].split()]
            pitch, yaw = a3[0], a3[1]
        if e.get('target'):
            aim = [t for t in ents if t.get('targetname') == e['target'] and 'origin' in t]
            if aim:
                to = [float(x) for x in aim[0]['origin'].split()]
                d = [to[k] - org[k] for k in range(3)]
                yaw = math.degrees(math.atan2(d[1], d[0]))
                pitch = -math.degrees(math.atan2(d[2], math.hypot(d[0], d[1])))
            elif n > 0:
                continue
        cams.append((org, pitch, yaw))
    if not cams:
        raise SystemExit('no such camera')
    return cams[(n - 1) % len(cams)] if n > 0 else cams[0]


def ray_triangle(o, d, a, b, c):
    e1 = [b[k] - a[k] for k in range(3)]
    e2 = [c[k] - a[k] for k in range(3)]
    px = (d[1] * e2[2] - d[2] * e2[1], d[2] * e2[0] - d[0] * e2[2], d[0] * e2[1] - d[1] * e2[0])
    det = e1[0] * px[0] + e1[1] * px[1] + e1[2] * px[2]
    if -1e-9 < det < 1e-9:
        return None
    inv = 1.0 / det
    tv = (o[0] - a[0], o[1] - a[1], o[2] - a[2])
    u = (tv[0] * px[0] + tv[1] * px[1] + tv[2] * px[2]) * inv
    if u < 0 or u > 1:
        return None
    q = (tv[1] * e1[2] - tv[2] * e1[1], tv[2] * e1[0] - tv[0] * e1[2], tv[0] * e1[1] - tv[1] * e1[0])
    v = (d[0] * q[0] + d[1] * q[1] + d[2] * q[2]) * inv
    if v < 0 or u + v > 1:
        return None
    t = (e2[0] * q[0] + e2[1] * q[1] + e2[2] * q[2]) * inv
    return (t, 1 - u - v, u, v) if t > 1.0 else None


def main():
    pk3, name = sys.argv[1], sys.argv[2]
    view = sys.argv[3] == 'view'
    if view:
        place, radius, most = [0.0, 0.0, 0.0], 0.0, 0
    else:
        place = [float(v) for v in re.split(r'[, ]+', sys.argv[3].strip())]
        radius = float(sys.argv[4]) if len(sys.argv) > 4 else 96.0
        most = int(sys.argv[5]) if len(sys.argv) > 5 else 24

    z = zipfile.ZipFile(pk3)
    data = z.read('maps/%s.bsp' % name)
    lumps = [struct.unpack_from('<ii', data, 8 + 8 * i) for i in range(17)]

    off, ln = lumps[1]
    shaders = [data[off + i * 72: off + i * 72 + 64].split(bytes(1))[0].decode('latin-1') for i in range(ln // 72)]
    voff, vln = lumps[10]
    ioff, iln = lumps[11]
    soff, sln = lumps[13]
    loff, lln = lumps[14]
    internal = lln // (128 * 128 * 3)
    external = {}

    def lightmap(num, s, t):
        if num < 0:
            return None
        if num < internal:
            x = max(0, min(127, int(s * 128)))
            y = max(0, min(127, int(t * 128)))
            o = loff + num * 128 * 128 * 3 + (y * 128 + x) * 3
            return (data[o], data[o + 1], data[o + 2])
        if num not in external:
            external[num] = None
            try:
                external[num] = read_tga(z.read('maps/%s/lm_%04d.tga' % (name, num)))
            except KeyError:
                pass
        pic = external[num]
        if not pic:
            return None
        w, h, rows = pic
        return rows[max(0, min(h - 1, int(t * h)))][max(0, min(w - 1, int(s * w)))]

    if view:
        ents = entities(data[lumps[0][0]:lumps[0][0] + lumps[0][1]].decode('latin-1'))
        org, pitch, yaw = camera_of(ents, sys.argv[5] if len(sys.argv) > 5 else '0')
        cp, sp = math.cos(math.radians(pitch)), math.sin(math.radians(pitch))
        cy, sy = math.cos(math.radians(yaw)), math.sin(math.radians(yaw))
        fwd = (cp * cy, cp * sy, -sp)
        right = (sy, -cy, 0.0)
        up = (right[1] * fwd[2] - right[2] * fwd[1], right[2] * fwd[0] - right[0] * fwd[2], right[0] * fwd[1] - right[1] * fwd[0])
        tris = []
        for i in range(sln // 104):
            (shader, fog, kind, first_vert, num_verts, first_index, num_indexes, lm_num) = struct.unpack_from('<8i', data, soff + i * 104)
            if kind not in (1, 3) or num_indexes < 3:
                continue
            verts = []
            for v in range(num_verts):
                o = voff + (first_vert + v) * 44
                x, y, zz, s_, t_, ls, lt = struct.unpack_from('<7f', data, o)
                verts.append(((x, y, zz), (ls, lt), data[o + 40: o + 44]))
            idx = struct.unpack_from('<%di' % num_indexes, data, ioff + first_index * 4)
            for tri in range(num_indexes // 3):
                tris.append((verts[idx[tri * 3]], verts[idx[tri * 3 + 1]], verts[idx[tri * 3 + 2]], shader, lm_num))
        print('%s: camera at %.0f %.0f %.0f, pitch %.0f yaw %.0f; 64 = full light' % (name, org[0], org[1], org[2], pitch, yaw))
        for uv in sys.argv[4].split(';'):
            u, v = [float(x) for x in uv.split(',')]
            d = [fwd[k] + right[k] * (2 * u - 1) + up[k] * (1 - 2 * v) * 0.75 for k in range(3)]
            ln_ = math.sqrt(sum(x * x for x in d))
            d = [x / ln_ for x in d]
            hits = []
            for a_, b_, c_, shader, lm_num in tris:
                h = ray_triangle(org, d, a_[0], b_[0], c_[0])
                if h:
                    hits.append((h, a_, b_, c_, shader, lm_num))
            hits.sort(key=lambda h: h[0][0])
            line = '  %.2f,%.2f:' % (u, v)
            shown = 0
            for (t, wa, wb, wc), a_, b_, c_, shader, lm_num in hits:
                sname = shaders[shader] if 0 <= shader < len(shaders) else '?'
                st = (wa * a_[1][0] + wb * b_[1][0] + wc * c_[1][0], wa * a_[1][1] + wb * b_[1][1] + wc * c_[1][1])
                lm = lightmap(lm_num, st[0], st[1])
                q = [org[k] + d[k] * t for k in range(3)]
                if lm:
                    line += ' %4.0f away at %5.0f %5.0f %5.0f lightmap %3d %3d %3d %.2f of full %s' % (t, q[0], q[1], q[2], lm[0], lm[1], lm[2], max(lm) / 64.0, sname)
                    break
                col = [wa * a_[2][k] + wb * b_[2][k] + wc * c_[2][k] for k in range(3)]
                shown += 1
                if shown <= 1:
                    line += ' (through %s, vertex %0.f %0.f %0.f, at %0.f)' % (sname.split('/')[-1], col[0], col[1], col[2], t)
            print(line)
        return

    found = []
    for i in range(sln // 104):
        (shader, fog, kind, first_vert, num_verts, first_index, num_indexes, lm_num) = struct.unpack_from('<8i', data, soff + i * 104)
        if kind not in (1, 3) or num_indexes < 3:
            continue
        verts = []
        near = False
        for v in range(num_verts):
            o = voff + (first_vert + v) * 44
            x, y, zz, s, t, ls, lt, nx, ny, nz = struct.unpack_from('<10f', data, o)
            col = data[o + 40: o + 44]
            verts.append(((x, y, zz), (ls, lt), (nx, ny, nz), col))
        # a quick box test before the triangles
        lo = [min(v[0][k] for v in verts) - radius for k in range(3)]
        hi = [max(v[0][k] for v in verts) + radius for k in range(3)]
        if any(place[k] < lo[k] or place[k] > hi[k] for k in range(3)):
            continue
        best = None
        for tri in range(num_indexes // 3):
            ia, ib, ic = struct.unpack_from('<3i', data, ioff + (first_index + tri * 3) * 4)
            a, b, c = verts[ia], verts[ib], verts[ic]
            wa, wb, wc = closest_on_triangle(place, a[0], b[0], c[0])
            q = [wa * a[0][k] + wb * b[0][k] + wc * c[0][k] for k in range(3)]
            d = math.sqrt(sum((q[k] - place[k]) ** 2 for k in range(3)))
            if d <= radius and (best is None or d < best[0]):
                st = (wa * a[1][0] + wb * b[1][0] + wc * c[1][0], wa * a[1][1] + wb * b[1][1] + wc * c[1][1])
                n = [wa * a[2][k] + wb * b[2][k] + wc * c[2][k] for k in range(3)]
                col = [wa * a[3][k] + wb * b[3][k] + wc * c[3][k] for k in range(3)]
                best = (d, st, n, col, q)
        if best:
            found.append((best[0], shaders[shader] if 0 <= shader < len(shaders) else '?', lm_num, best))

    found.sort(key=lambda f: f[0])
    print('%s: %d surfaces within %.0f of %.0f %.0f %.0f (%d lightmaps in the file); 64 = full light' % (
        name, len(found), radius, place[0], place[1], place[2], internal))
    for d, shader, lm_num, best in found[:most]:
        _, st, n, col, q = best
        lm = lightmap(lm_num, st[0], st[1])
        if lm:
            light = 'lightmap %3d %3d %3d  %.2f of full' % (lm[0], lm[1], lm[2], max(lm) / 64.0)
        else:
            light = 'vertex   %3.0f %3.0f %3.0f  (no lightmap)' % (col[0], col[1], col[2])
        print('  %5.0f away at %6.0f %6.0f %6.0f  faces %5.2f %5.2f %5.2f  %s  %s' % (
            d, q[0], q[1], q[2], n[0], n[1], n[2], light, shader))


if __name__ == '__main__':
    main()
