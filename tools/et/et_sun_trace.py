# Trace the sun (q3map_sunExt bearing 60, 45 up) from floor points against etl_bergen's solid world brushes.
# usage: python -I tools/et/et_sun_trace.py <pk3>   (map, sun and area are written in the script)
import sys, zipfile, struct, math
from collections import Counter
d = zipfile.ZipFile(sys.argv[1]).read('maps/etl_bergen.bsp')
L = [struct.unpack_from('<ii', d, 8 + i * 8) for i in range(17)]
sh = [(d[L[1][0]+i*72:L[1][0]+i*72+64].split(b'\0')[0].decode('latin1'),) + struct.unpack_from('<ii', d, L[1][0]+i*72+64) for i in range(L[1][1]//72)]
planes = [struct.unpack_from('<4f', d, L[2][0]+i*16) for i in range(L[2][1]//16)]
brushes = [struct.unpack_from('<3i', d, L[8][0]+i*12) for i in range(L[8][1]//12)]
sides = [struct.unpack_from('<2i', d, L[9][0]+i*8) for i in range(L[9][1]//8)]
models = [struct.unpack_from('<6f4i', d, L[7][0]+i*40) for i in range(L[7][1]//40)]
# world brushes only (model 0)
w = models[0]; fb, nb = w[8], w[9]
az, el = math.radians(60), math.radians(45)
sd = (math.cos(el)*math.cos(az), math.cos(el)*math.sin(az), math.sin(el))
def trace(o, dirv, maxd=4000):
    best = (maxd, None)
    for b in range(fb, fb + nb):
        first, n, s = brushes[b]
        if not (sh[s][2] & 1):  # CONTENTS_SOLID
            continue
        t0, t1 = 0.0, best[0]; hit_side = None; ok = True
        for k in range(first, first + n):
            pn, ss = sides[k]
            nx, ny, nz, dist = planes[pn]
            dn = nx*dirv[0] + ny*dirv[1] + nz*dirv[2]
            do = nx*o[0] + ny*o[1] + nz*o[2] - dist
            if abs(dn) < 1e-9:
                if do > 0: ok = False; break
                continue
            t = -do / dn
            if dn < 0:
                if t > t0: t0, hit_side = t, ss
            else:
                if t < t1: t1 = t
            if t0 > t1: ok = False; break
        if ok and t0 < best[0] and t0 > 0.5:
            best = (t0, (sh[s][0], sh[hit_side][0] if hit_side is not None else '?'))
    return best
# find the floor below a point
down = (0, 0, -1)
cnt = Counter(); lit = 0; tot = 0
for x in range(3900, 4500, 40):
    for y in range(-2560, -2200, 40):
        t, what = trace((x, y, 150), down, 600)
        if what is None: continue
        fz = 150 - t + 1
        tot += 1
        t2, w2 = trace((x, y, fz), sd)
        if w2 is None: lit += 1
        else: cnt[(w2[1], round(fz + t2 * sd[2]))] += 1
print('floor points', tot, 'sun reaches', lit)
for k, v in cnt.most_common(12): print(v, k)
print('---')
t, what = trace((4189, -2325, 100), down, 800); fz = 100 - t
print('floor under camera at z', round(fz), what)
cnt = Counter(); lit = []
for x in range(3950, 4450, 8):
    for y in range(-2560, -2250, 8):
        t2, w2 = trace((x, y, fz + 1), sd)
        if w2 is None or w2[0].endswith('/sky') or w2[1].endswith('/sky'): lit.append((x, y))
        else: cnt[w2[1]] += 1
print('points', len(lit) + sum(cnt.values()), 'sun reaches', len(lit), lit[:10])
for k, v in cnt.most_common(8): print(v, k)
