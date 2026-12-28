"""Which sun did the compiler bake a map's shadows with? Read from its lightmaps.

    pyimg/py tools/et/et_sun_shadow_check.py <etmain dir> <map> <bearing> <elevation> [more maps as map,bearing,elevation]

numpy. The map's floors (lightmapped faces turned up) are sampled every few
units and their lightmap's brightness read. For a sun direction, a shadow map
is made from the map's faces (points scattered over every lit face, kept as
the furthest towards the sun per cell): each floor point is in the sun or not.
How well that split agrees with the lightmap - the chance that a sunlit point
is brighter in the lightmap than a shadowed one (AUC, 0.5 = no relation, 1 =
perfect) - is worked out for a sweep of heights at the given bearing and of
bearings at the given height. Where the best of the sweep is the stated sun,
the traced sun throws its shadows where the lightmaps have theirs.
FACING=1: the faces turned to the stated sun instead of the floors (a low sun
lights floors little, so they say little of it).
Reads only.
"""
import math
import os
import re
import struct
import sys
import zipfile

import numpy as np

SPACING = 6.0      # occluder points, units apart
CELL = 8.0         # shadow map cell, units
BIAS = 12.0        # a point lower than this under the cell's furthest counts as shadowed


def read_tga(b):
    idlen, kind = b[0], b[2]
    w, h, bpp, desc = struct.unpack_from('<HHBB', b, 12)
    if kind != 2 or bpp not in (24, 32):
        return None
    a = np.frombuffer(b, np.uint8, w * h * (bpp // 8), 18 + idlen).reshape(h, w, bpp // 8)[..., 2::-1]
    if not (desc & 0x20):
        a = a[::-1]
    return a


def load(etmain, name):
    for pk in sorted(os.listdir(etmain), reverse=True):
        if not pk.lower().endswith('.pk3'):
            continue
        z = zipfile.ZipFile(os.path.join(etmain, pk))
        for n in z.namelist():
            if n.lower() == 'maps/%s.bsp' % name:
                return z, z.read(n)
    raise SystemExit('no ' + name)


def surfaces(z, d, name):
    L = [struct.unpack_from('<ii', d, 8 + 8 * i) for i in range(17)]
    so, sl = L[1]
    sh = [(d[so + i * 72: so + i * 72 + 64].split(b'\0')[0].decode('latin-1').lower(),) +
          struct.unpack_from('<ii', d, so + i * 72 + 64) for i in range(sl // 72)]
    vo, vl = L[10]
    V = np.frombuffer(d, np.float32, vl // 4, vo).reshape(-1, 11)
    io, il = L[11]
    I = np.frombuffer(d, np.int32, il // 4, io)
    fo, fl = L[13]
    F = np.frombuffer(d, np.int32, fl // 4, fo).reshape(-1, 26)
    lo, ll = L[14]
    nint = ll // (128 * 128 * 3)
    lms = [np.frombuffer(d, np.uint8, 128 * 128 * 3, lo + k * 49152).reshape(128, 128, 3) for k in range(nint)]
    ext = {}
    occ, rec = [], []
    for f in F:
        shader, fog, kind, fv, nv, fi, ni, lm = f[:8]
        if kind not in (1, 3) or ni < 3:
            continue
        sname, sflags, contents = sh[shader]
        if sflags & 0x4 or 'sky' in sname:       # SURF_SKY
            continue
        if sflags & 0x80:                        # SURF_NODRAW
            continue
        idx = I[fi:fi + ni] + fv
        tri = V[idx, 0:3].reshape(-1, 3, 3)
        if lm >= 0 or (contents & 1):
            occ.append(tri)
        if lm >= 0 and kind == 1:
            uv = V[idx, 5:7].reshape(-1, 3, 2)
            rec.append((tri, uv, lm))
    def lightmap(k):
        if k < nint:
            return lms[k]
        if k not in ext:
            try:
                ext[k] = read_tga(z.read('maps/%s/lm_%04d.tga' % (name, k)))
            except KeyError:
                ext[k] = None
        return ext[k]
    return np.concatenate(occ), rec, lightmap


def scatter(tris, spacing, rng):
    e1 = tris[:, 1] - tris[:, 0]
    e2 = tris[:, 2] - tris[:, 0]
    area = 0.5 * np.linalg.norm(np.cross(e1, e2), axis=1)
    cnt = np.minimum(np.ceil(area / (spacing * spacing) * 2).astype(np.int64) + 1, 20000)
    which = np.repeat(np.arange(len(tris)), cnt)
    r1 = np.sqrt(rng.random(len(which)))
    r2 = rng.random(len(which))
    a = 1 - r1
    b = r1 * (1 - r2)
    c = r1 * r2
    p = tris[which, 0] * a[:, None] + tris[which, 1] * b[:, None] + tris[which, 2] * c[:, None]
    return p, which, np.stack([a, b, c], 1)


def receivers(rec, lightmap, rng, facing=None):
    """floors (facing None) or every face turned to <facing> by 0.3 and more"""
    pts, lum = [], []
    for tri, uv, lm in rec:
        n = np.cross(tri[:, 1] - tri[:, 0], tri[:, 2] - tri[:, 0])
        nl = np.linalg.norm(n, axis=1) + 1e-9
        # ET's winding: an upward floor's (b-a)x(c-a) points down
        out = -n / nl[:, None]
        up = (out[:, 2] > 0.7) if facing is None else (out @ facing > 0.3)
        if not up.any():
            continue
        img = lightmap(lm)
        if img is None:
            continue
        t, u = tri[up], uv[up]
        p, w, bc = scatter(t, 16.0, rng)
        st = (u[w] * bc[:, :, None]).sum(1)
        h, wd = img.shape[:2]
        x = np.clip((st[:, 0] * wd).astype(int), 0, wd - 1)
        y = np.clip((st[:, 1] * h).astype(int), 0, h - 1)
        pts.append(p + out[up][w] * 2.0)
        lum.append(img[y, x].astype(np.float32) @ np.array([0.299, 0.587, 0.114], np.float32))
    return np.concatenate(pts), np.concatenate(lum)


def sundir(bearing, elev):
    a, e = math.radians(bearing), math.radians(elev)
    return np.array([math.cos(e) * math.cos(a), math.cos(e) * math.sin(a), math.sin(e)])


def auc(lit, lum):
    a, b = lum[lit], lum[~lit]
    if len(a) < 20 or len(b) < 20:
        return float('nan')
    r = np.argsort(np.argsort(np.concatenate([a, b]))).astype(np.float64) + 1
    return (r[:len(a)].sum() - len(a) * (len(a) + 1) / 2) / (len(a) * len(b))


def in_sun(occ_pts, rpts, d):
    u = np.cross(d, [0, 0, 1.0]) if abs(d[2]) < 0.99 else np.array([1.0, 0, 0])
    u /= np.linalg.norm(u)
    v = np.cross(d, u)
    def cells(p):
        return np.floor(p @ u / CELL).astype(np.int64), np.floor(p @ v / CELL).astype(np.int64)
    cu, cv = cells(occ_pts)
    du, dv = cells(rpts)
    u0, v0 = min(cu.min(), du.min()), min(cv.min(), dv.min())
    W = max(cu.max(), du.max()) - u0 + 1
    H = max(cv.max(), dv.max()) - v0 + 1
    depth = np.full(W * H, -1e18)
    np.maximum.at(depth, (cu - u0) * H + (cv - v0), occ_pts @ d)
    return depth[(du - u0) * H + (dv - v0)] <= rpts @ d + BIAS


def main():
    etmain = sys.argv[1]
    jobs = []
    if len(sys.argv) >= 5 and ',' not in sys.argv[2]:
        jobs.append((sys.argv[2], float(sys.argv[3]), float(sys.argv[4])))
        rest = sys.argv[5:]
    else:
        rest = sys.argv[2:]
    for j in rest:
        m, b, e = j.split(',')
        jobs.append((m, float(b), float(e)))
    for name, bearing, elev in jobs:
        rng = np.random.default_rng(1)
        z, d = load(etmain, name)
        occ, rec, lightmap = surfaces(z, d, name)
        opts, _, _ = scatter(occ, SPACING, rng)
        facing = sundir(bearing, elev) if os.environ.get('FACING') else None
        rpts, lum = receivers(rec, lightmap, rng, facing)
        print('== %s: %d occluder points, %d %s points; stated sun bearing %g elevation %g' % (
            name, len(opts), len(rpts), 'sun-facing' if facing is not None else 'floor', bearing, elev))
        res = {}
        def score(b, e):
            key = (round(b % 360, 1), round(e, 1))
            if key not in res:
                lit = in_sun(opts, rpts, sundir(b, e))
                res[key] = (auc(lit, lum), lit.mean())
            return res[key]
        st = score(bearing, elev)
        print('  stated: AUC %.3f (sunlit share %.2f)' % st)
        es = [(score(bearing, e)[0], e) for e in range(4, 89, 4)]
        print('  heights at the stated bearing: ' + ' '.join('%d:%.3f' % (e, a) for a, e in es))
        bs = [(score(bearing + db, elev)[0], bearing + db) for db in range(-60, 61, 10)]
        print('  bearings at the stated height: ' + ' '.join('%d:%.3f' % (b % 360, a) for a, b in bs))
        be = max(es)[1]
        bb = max(bs)[1]
        # one refinement round around the best
        best = max(((score(b, e)[0], b, e) for b in np.arange(bb - 10, bb + 10.1, 5) for e in np.arange(max(2, be - 6), min(88, be + 6.1), 3)))
        print('  BEST bearing %.0f elevation %.0f AUC %.3f | stated %.3f | gap %.0f deg' % (
            best[1] % 360, best[2], best[0], st[0],
            math.degrees(math.acos(min(1, float(sundir(best[1], best[2]) @ sundir(bearing, elev)))))))
        sys.stdout.flush()


if __name__ == '__main__':
    main()
