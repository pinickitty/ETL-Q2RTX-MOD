"""Does a map's sun (its sky shader's q3map_sun / q3map_sunExt) agree with its bake?

    python -I tools/et/et_sun_audit.py <etmain dir> <map> [<map> ...]

For each map: the sky shaders its file uses, the sun each states (colour,
strength, bearing, height above the horizon), and the light grid's own answer -
the direction the compiler's directed light comes from, weighted by how strong
it is, over the grid points that are lit most by it (outdoors, in the sun). On a
map lit by its sun the two agree within a few degrees; a large gap means the
renderer's traced sun would throw shadows the lightmaps do not have.

Also the grid's directed light colour there (brightest channel 1), to set
against the stated colour. Reads only: the pk3s in <etmain dir> (alphabetical,
as the game loads them; a later pk3's shader of the same name is listed too).
"""
import math
import os
import re
import struct
import sys
import zipfile


def shader_texts(etmain):
    texts = {}  # name -> [(pk3, body)]
    bsps = {}
    for pk in sorted(os.listdir(etmain)):
        if not pk.lower().endswith('.pk3'):
            continue
        try:
            z = zipfile.ZipFile(os.path.join(etmain, pk))
        except zipfile.BadZipFile:
            continue
        for n in z.namelist():
            ln = n.lower()
            if ln.startswith('maps/') and ln.endswith('.bsp'):
                bsps[os.path.basename(ln)[:-4]] = (pk, n)
            if not (ln.startswith('scripts/') and ln.endswith('.shader')):
                continue
            t = z.read(n).decode('latin-1')
            t = re.sub(r'//[^\n]*', '', t)
            i = 0
            while True:
                m = re.compile(r'([^\s{}]+)\s*\{').search(t, i)
                if not m:
                    break
                depth, j = 1, m.end()
                while j < len(t) and depth:
                    depth += {'{': 1, '}': -1}.get(t[j], 0)
                    j += 1
                texts.setdefault(m.group(1).lower(), []).append((pk, t[m.end():j - 1]))
                i = j
    return texts, bsps


def suns(body):
    out = []
    for m in re.finditer(r'q3map_sun(ext)?\s+([^\n]+)', body, re.I):
        v = m.group(2).split()
        try:
            f = [float(x) for x in v[:6]]
        except ValueError:
            continue
        if len(f) == 6:
            out.append(dict(ext=bool(m.group(1)), rgb=f[0:3], intensity=f[3], deg=f[4] % 360, elev=f[5],
                            dev=float(v[6]) if m.group(1) and len(v) > 6 else 0.0))
    return out


def grid_sun(data, lumps):
    ents = data[lumps[0][0]:lumps[0][0] + lumps[0][1]].decode('latin-1')
    ws = ents[:ents.index('}')]
    m = re.search(r'"gridsize"\s+"([^"]+)"', ws)
    gs = [float(v) for v in m.group(1).split()] if m else [64.0, 64.0, 128.0]
    go, gl = lumps[15]
    pts = []
    for k in range(gl // 8):
        g = data[go + 8 * k: go + 8 * k + 8]
        d = max(g[3], g[4], g[5])
        if d > 0:
            pts.append((d, g))
    if not pts:
        return None
    pts.sort(key=lambda p: -p[0])
    top = pts[:max(50, len(pts) // 10)]   # the most lit tenth: out in the sun
    v = [0.0, 0.0, 0.0]
    col = [0.0, 0.0, 0.0]
    amb = [0.0, 0.0, 0.0]
    for d, g in top:
        lng = g[6] * 2 * math.pi / 256
        lat = g[7] * 2 * math.pi / 256
        n = (math.cos(lat) * math.sin(lng), math.sin(lat) * math.sin(lng), math.cos(lng))
        for i in range(3):
            v[i] += n[i] * d
            col[i] += g[3 + i]
            amb[i] += g[i]
    L = math.sqrt(sum(x * x for x in v)) or 1
    tot = sum(d for d, g in top)
    spread = L / tot   # 1 = every point lit from one way
    n = [x / L for x in v]
    deg = math.degrees(math.atan2(n[1], n[0])) % 360
    elev = math.degrees(math.asin(max(-1, min(1, n[2]))))
    pk = max(col) or 1
    pa = max(amb) or 1
    return dict(deg=deg, elev=elev, spread=spread, rgb=[c / pk for c in col], points=len(top), gridsize=gs,
                directed=pk / len(top), ambient=pa / len(top), amb_rgb=[a / pa for a in amb])


def angle(a_deg, a_el, b_deg, b_el):
    def d(az, el):
        az, el = math.radians(az), math.radians(el)
        return (math.cos(el) * math.cos(az), math.cos(el) * math.sin(az), math.sin(el))
    u, w = d(a_deg, a_el), d(b_deg, b_el)
    return math.degrees(math.acos(max(-1, min(1, sum(u[i] * w[i] for i in range(3))))))


def main():
    etmain = sys.argv[1]
    texts, bsps = shader_texts(etmain)
    for name in sys.argv[2:]:
        if name not in bsps:
            print('%s: no bsp found' % name)
            continue
        pk, n = bsps[name]
        data = zipfile.ZipFile(os.path.join(etmain, pk)).read(n)
        lumps = [struct.unpack_from('<ii', data, 8 + 8 * i) for i in range(17)]
        so, sl = lumps[1]
        used = [data[so + i * 72: so + i * 72 + 64].split(b'\0')[0].decode('latin-1').lower() for i in range(sl // 72)]
        flags = [struct.unpack_from('<ii', data, so + i * 72 + 64) for i in range(sl // 72)]
        print('== %s (%s)' % (name, pk))
        stated = []
        for s, (sflags, contents) in zip(used, flags):
            defs = texts.get(s, [])
            if not (sflags & 0x4) and not any(re.search(r'surfaceparm\s+sky', b, re.I) for _, b in defs):
                continue
            for p, b in defs:
                ss = suns(b)
                sh = re.search(r'sunshader\s+(\S+)', b, re.I)
                sl_ = re.search(r'q3map_skylight\s+([^\n]+)', b, re.I)
                print('  sky %s [%s] sunshader %s skylight %s' % (s, p, sh.group(1) if sh else '-',
                                                                  sl_.group(1).strip() if sl_ else '-'))
                for u in ss:
                    print('    %s rgb %.2f %.2f %.2f  intensity %g  bearing %.0f  elevation %.0f%s' % (
                        'q3map_sunExt' if u['ext'] else 'q3map_sun', *u['rgb'], u['intensity'], u['deg'], u['elev'],
                        '  deviation %g' % u['dev'] if u['ext'] else ''))
                stated += ss
            if not defs:
                print('  sky %s: no shader text found' % s)
        g = grid_sun(data, lumps)
        if g:
            print('  grid (most lit %d points, gridsize %s): from bearing %.0f elevation %.0f, one-way %.2f, '
                  'directed rgb %.2f %.2f %.2f (%.0f), ambient %.0f rgb %.2f %.2f %.2f' % (
                      g['points'], ' '.join('%g' % x for x in g['gridsize']), g['deg'], g['elev'], g['spread'],
                      *g['rgb'], g['directed'], g['ambient'], *g['amb_rgb']))
            for u in stated:
                print('    stated sun vs grid: %.0f deg apart' % angle(u['deg'], u['elev'], g['deg'], g['elev']))
        if not stated:
            print('  NO SUN STATED')


if __name__ == '__main__':
    main()
