"""Which cut-out (alphaFunc) surfaces of each ET map cast shadows in ET's own baked light.
q3map2 (light_trace.c): a surface with "surfaceparm trans" casts none unless it also has
alphashadow or lightfilter; foliage surfaces (type 5) are never in the shadow tree.
Run with python -I; reads the pk3 files only."""
import glob, re, struct, sys, zipfile

def load(etmain):
    shaders, bsps = {}, {}
    for pk in sorted(glob.glob(etmain + '/*.pk3')):
        z = zipfile.ZipFile(pk)
        for n in z.namelist():
            l = n.lower()
            if l.endswith('.shader'):
                t = re.sub(r'//[^\n]*', '', z.read(n).decode('latin-1'))
                i, depth, name, start = 0, 0, None, 0
                toks = re.finditer(r'[{}]|[^\s{}]+', t)
                last = None
                for m in toks:
                    s = m.group(0)
                    if s == '{':
                        if depth == 0:
                            name, start = last, m.end()
                        depth += 1
                    elif s == '}':
                        depth -= 1
                        if depth == 0 and name:
                            shaders[name.lower().replace(chr(92), '/')] = t[start:m.start()].lower()
                    elif depth == 0:
                        last = s
            elif l.endswith('.bsp'):
                bsps[l.split('/')[-1][:-4]] = z.read(n)
    return shaders, bsps

def main(etmain):
    shaders, bsps = load(etmain)
    print('map: cut-out surfaces  [casts in ET | no shadow in ET (trans)] | foliage surfaces (never cast)')
    for name, d in sorted(bsps.items()):
        lumps = [struct.unpack('<II', d[8 + i * 8:16 + i * 8]) for i in range(17)]
        so, sl = lumps[1]
        names = [d[so + i * 72:so + i * 72 + 64].split(b'\0')[0].decode('latin-1').lower() for i in range(sl // 72)]
        fo, fl = lumps[13]
        cast = nocast = fol = 0
        ex_cast, ex_no = {}, {}
        for i in range(fl // 104):
            sh, fog, typ = struct.unpack('<iii', d[fo + i * 104:fo + i * 104 + 12])
            nidx = struct.unpack('<i', d[fo + i * 104 + 24:fo + i * 104 + 28])[0]
            if typ == 5:
                fol += 1
                continue
            body = shaders.get(names[sh])
            if not body or 'alphafunc' not in body:
                continue
            trans = re.search(r'surfaceparm\s+trans\b', body) is not None
            keep = 'alphashadow' in body or 'lightfilter' in body
            if trans and not keep:
                nocast += nidx // 3; ex_no[names[sh]] = ex_no.get(names[sh], 0) + nidx // 3
            else:
                cast += nidx // 3; ex_cast[names[sh]] = ex_cast.get(names[sh], 0) + nidx // 3
        top = lambda e: ', '.join('%s %d' % kv for kv in sorted(e.items(), key=lambda kv: -kv[1])[:3])
        print('%s: casts %d tris | none %d tris | foliage surfaces %d' % (name, cast, nocast, fol))
        if '-v' in sys.argv:
            print('   casts: ' + top(ex_cast)); print('   none:  ' + top(ex_no))

main(sys.argv[1])
