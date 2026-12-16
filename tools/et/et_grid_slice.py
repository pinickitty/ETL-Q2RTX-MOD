import sys, zipfile, struct, math, re
pk3, mapname = sys.argv[1], sys.argv[2]
z = zipfile.ZipFile(pk3)
data = z.read('maps/%s.bsp' % mapname)
ident, ver = struct.unpack_from('<4si', data, 0)
lumps = [struct.unpack_from('<ii', data, 8 + 8 * i) for i in range(17)]
ents = data[lumps[0][0]:lumps[0][0] + lumps[0][1]].decode('latin-1')
ws = ents[:ents.index('}')]
m = re.search(r'"gridsize"\s+"([^"]+)"', ws)
gs = [float(v) for v in m.group(1).split()] if m else [64.0, 64.0, 128.0]
mo, ml = lumps[7]
mins = struct.unpack_from('<3f', data, mo); maxs = struct.unpack_from('<3f', data, mo + 12)
org = [gs[i] * math.ceil(mins[i] / gs[i]) for i in range(3)]
mx = [gs[i] * math.floor(maxs[i] / gs[i]) for i in range(3)]
nb = [int((mx[i] - org[i]) / gs[i]) + 1 for i in range(3)]
go, gl = lumps[15]
print(ident, ver, 'gridsize', gs, 'origin', org, 'bounds', nb, 'points', gl // 8, nb[0] * nb[1] * nb[2])
def at(x, y, zz):
    if not (0 <= x < nb[0] and 0 <= y < nb[1] and 0 <= zz < nb[2]): return None
    return data[go + 8 * (x + y * nb[0] + zz * nb[0] * nb[1]): go + 8 * (x + y * nb[0] + zz * nb[0] * nb[1]) + 8]
def idx(p): return [int(round((p[i] - org[i]) / gs[i])) for i in range(3)]
for spec in sys.argv[3:]:
    px, py, pz, span = [float(v) for v in spec.split(',')]
    ix, iy, iz = idx((px, py, pz)); span = int(span)
    for dz in (1, 0, -1):
        print('z = %g: brightest directed channel; rows y from %g up, columns x from %g' % (org[2] + (iz + dz) * gs[2], org[1] + (iy - span) * gs[1], org[0] + (ix - span) * gs[0]))
        for y in range(iy + span, iy - span - 1, -1):
            row = []
            for x in range(ix - span, ix + span + 1):
                g = at(x, y, iz + dz)
                row.append(' .  ' if g is None else '%3d%s' % (max(g[3], g[4], g[5]), '*' if (x, y, dz) == (ix, iy, 0) else ' '))
            print('  y %6g  ' % (org[1] + y * gs[1]) + ''.join(row))
