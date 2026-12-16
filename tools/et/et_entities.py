"""List a map's entities of given classnames, optionally near a point.
usage: python -I tools/et/et_entities.py <pk3> <map> <classname[,classname]> [x y z radius]"""
import sys, zipfile, struct, re
pk3, mapname, classes = sys.argv[1], sys.argv[2], sys.argv[3].split(',')
near = [float(v) for v in sys.argv[4:8]] if len(sys.argv) >= 8 else None
d = zipfile.ZipFile(pk3).read('maps/%s.bsp' % mapname)
o, l = struct.unpack_from('<ii', d, 8)
text = d[o:o + l].split(b'\0')[0].decode('latin1')
count = {}
for block in re.findall(r'\{([^{}]*)\}', text):
    kv = dict(re.findall(r'"([^"]*)"\s+"([^"]*)"', block))
    c = kv.get('classname', '')
    count[c] = count.get(c, 0) + 1
    if c not in classes:
        continue
    if near and 'origin' in kv:
        p = [float(v) for v in kv['origin'].split()]
        if max(abs(p[i] - near[i]) for i in range(3)) > near[3]:
            continue
    print('  '.join('%s=%s' % (k, v) for k, v in kv.items()))
print('counts:', ', '.join('%s %d' % (k, count[k]) for k in sorted(count) if k in classes or k in ('dlight', 'corona', 'light', 'lightJunior')))
