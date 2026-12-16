"""What lights each ET map in its own compile: the sky shader's sun and sky light, and the
worldspawn's ambient keys. Run with python -I; reads the pk3 files only."""
import glob, re, struct, sys, zipfile

def main(etmain):
    shaders, bsps = {}, {}
    for pk in sorted(glob.glob(etmain + '/*.pk3')):
        z = zipfile.ZipFile(pk)
        for n in z.namelist():
            l = n.lower()
            if l.endswith('.shader'):
                t = re.sub(r'//[^\n]*', '', z.read(n).decode('latin-1'))
                depth, name, start, last = 0, None, 0, None
                for m in re.finditer(r'[{}]|[^\s{}]+', t):
                    s = m.group(0)
                    if s == '{':
                        if depth == 0:
                            name, start = last, m.end()
                        depth += 1
                    elif s == '}':
                        depth -= 1
                        if depth == 0 and name:
                            shaders[name.lower()] = t[start:m.start()]
                    elif depth == 0:
                        last = s
            elif l.endswith('.bsp'):
                bsps[l.split('/')[-1][:-4]] = z.read(n)
    for name, d in sorted(bsps.items()):
        lumps = [struct.unpack('<II', d[8 + i * 8:16 + i * 8]) for i in range(17)]
        eo, el = lumps[0]
        world = dict(re.findall(r'"([^"]*)"\s+"([^"]*)"', re.search(r'\{([^{}]*)\}', d[eo:eo + el].decode('latin-1')).group(1)))
        so, sl = lumps[1]
        names = [d[so + i * 72:so + i * 72 + 64].split(b'\0')[0].decode('latin-1').lower() for i in range(sl // 72)]
        lo, ll = lumps[14]
        lm = d[lo:lo + ll]
        step = max(1, len(lm) // 60000) * 3
        px = [(lm[i], lm[i + 1], lm[i + 2]) for i in range(0, len(lm) - 2, step)]
        lit = [p for p in px if max(p) > 2]
        avg = [sum(p[k] for p in lit) / max(len(lit), 1) for k in range(3)]
        print('%s: lightmap average %.0f %.0f %.0f (%d%% unlit); worldspawn %s' % (name, avg[0], avg[1], avg[2],
              100 - 100 * len(lit) // max(len(px), 1),
              {k: v for k, v in world.items() if k.lower() in ('ambient', '_ambient', '_minlight', '_color', '_fog', 'fogclip', 'farplanedist', '_minvertexlight', '_mingridlight', 'gridsize', '_lightmapscale')}))
        for n in names:
            b = shaders.get(n)
            if b and re.search(r'surfaceparm\s+sky', b, re.I):
                keys = re.findall(r'^\s*((?:q3map_sun\w*|q3map_skylight|q3map_surfacelight|q3map_lightrgb|sunshader|skyparms|q3map_lightimage|fogvars|skyfogvars)\b[^\n]*)', b, re.I | re.M)
                print('   sky %s: %s' % (n, '; '.join(k.strip() for k in keys)))

main(sys.argv[1])
