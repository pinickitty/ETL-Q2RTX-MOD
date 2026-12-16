import sys, zipfile, struct
pk3, mapname, want = sys.argv[1], sys.argv[2], sys.argv[3]
z = zipfile.ZipFile(pk3)
d = z.read('maps/%s.bsp' % mapname)
lumps = [struct.unpack_from('<ii', d, 8 + i * 8) for i in range(17)]
so, sl = lumps[1]
shaders = []
for i in range(sl // 72):
    name = d[so + i * 72: so + i * 72 + 64].split(b'\0')[0].decode('latin1')
    sf, cf = struct.unpack_from('<ii', d, so + i * 72 + 64)
    shaders.append((name, sf, cf))
vo, vl = lumps[10]
fo, fl = lumps[13]
types = {0: 'bad', 1: 'planar', 2: 'patch', 3: 'trisoup', 4: 'flare', 5: 'foliage'}
n = 0
for i in range(fl // 104):
    sh, fog, typ, fv, nv, fi, ni, lm = struct.unpack_from('<8i', d, fo + i * 104)
    name, sf, cf = shaders[sh]
    if want not in name:
        continue
    al = [d[vo + (fv + k) * 44 + 43] for k in range(nv)]
    xs = [struct.unpack_from('<3f', d, vo + (fv + k) * 44) for k in range(nv)]
    mn = [min(p[a] for p in xs) for a in range(3)]; mx = [max(p[a] for p in xs) for a in range(3)]
    n += 1
    if n <= 12:
        print('%s type %s verts %d idx %d lm %d fog %d surf 0x%x cont 0x%x alpha min %d max %d mean %d  box %d %d %d .. %d %d %d' % (
            name, types.get(typ, typ), nv, ni, lm, fog, sf & 0xffffffff, cf & 0xffffffff, min(al), max(al), sum(al) // max(len(al), 1), *mn, *mx))
print(n, 'surfaces')
