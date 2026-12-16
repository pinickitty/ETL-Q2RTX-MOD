"""The comparison's cameras 6 to 9 for each ET map, as explicit places: map slot x y z pitch yaw.
Slots take the map's next limbo cameras that differ from views 1-5 and from each other
(et_extra_views.py); a map with too few (etl_adlernest has seven) is filled from its
other intermission cameras, aimed at their targets, then a spawn area at eye height.
Run with python -I; writes tools/et/et_extra_cams.txt."""
import os, sys, math, re, struct, zipfile, glob, subprocess
here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.dirname(os.path.dirname(here))
sys.path.insert(0, here)
import et_cameras
etmain = os.path.join(repo, 'etmain')
picks = subprocess.run([sys.executable, '-I', os.path.join(here, 'et_extra_views.py'), etmain], capture_output=True, text=True).stdout.split('\n')
views = {}
lines = []
have = {}
for l in picks:
    if not l.strip(): continue
    m, slot, v = l.split(); v = int(v)
    if v not in views: views[v] = et_cameras.cameras(etmain, v)
    o, a = views[v][m]
    lines.append('%s %s %.0f %.0f %.0f %.2f %.2f' % (m, slot, o[0], o[1], o[2], a[0], a[1]))
    have[m] = have.get(m, 0) + 1

def ents_of(m):
    for pk in glob.glob(etmain + '/*.pk3'):
        z = zipfile.ZipFile(pk)
        n = 'maps/%s.bsp' % m
        if n in z.namelist():
            d = z.read(n); off, ln = struct.unpack('<II', d[8:16])
            return [dict(re.findall(r'"([^"]*)"\s+"([^"]*)"', b)) for b in re.findall(r'\{([^{}]*)\}', d[off:off + ln].decode('latin-1'))]
    return []
vec = lambda s: [float(x) for x in s.split()]
for m in sorted(views[6]):
    if have.get(m, 0) >= 4: continue
    ents = ents_of(m); extra = []
    inter = [e for e in ents if e.get('classname') == 'info_player_intermission']
    for e in inter[1:]:
        o = vec(e['origin']); a = [0.0, float(e.get('angle', 0) or 0)]
        for t in ents:
            if e.get('target') and t.get('targetname') == e['target'] and 'origin' in t:
                dx, dy, dz = (p - q for p, q in zip(vec(t['origin']), o))
                a = [-math.degrees(math.atan2(dz, math.hypot(dx, dy))), math.degrees(math.atan2(dy, dx))]
                break
        extra.append((o, a))
    groups = {}
    for e in ents:
        if e.get('classname') in ('team_CTF_redspawn', 'team_CTF_bluespawn') and 'origin' in e:
            groups.setdefault(e.get('targetname', e['classname']), []).append(e)
    for g, es in sorted(groups.items()):
        xs = [vec(e['origin']) for e in es]
        c = [sum(p[i] for p in xs) / len(xs) for i in range(3)]
        c[2] += 40
        extra.append((c, [0.0, float(es[0].get('angle', 0) or 0)]))
    slot = 6 + have.get(m, 0)
    for o, a in extra:
        if slot > 9: break
        lines.append('%s %d %.0f %.0f %.0f %.2f %.2f' % (m, slot, o[0], o[1], o[2], a[0], a[1]))
        slot += 1
open(os.path.join(here, 'et_extra_cams.txt'), 'w').write('\n'.join(lines) + '\n')
print(len(lines), 'cameras'); print('\n'.join(l for l in lines if l.startswith('etl_adlernest')))
