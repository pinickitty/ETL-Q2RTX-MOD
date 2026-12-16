"""The camera each ET map's levelshot is taken from (client levelshot.c LS_FindCameras): the first
info_player_intermission, aimed at its target when it has one. Prints: map x y z pitch yaw.
Run with python -I; reads the pk3 files only."""
import glob, math, re, struct, sys, zipfile

def cameras(etmain, view=0):
    """view above 0: the map's Nth info_limbo_camera instead (levelshot.c LS_LimboCamera)"""
    out = {}
    for pk in sorted(glob.glob(etmain + '/*.pk3')):
        z = zipfile.ZipFile(pk)
        for n in z.namelist():
            if not n.lower().endswith('.bsp'):
                continue
            d = z.read(n)
            off, ln = struct.unpack('<II', d[8:16])
            ents = [dict(re.findall(r'"([^"]*)"\s+"([^"]*)"', b))
                    for b in re.findall(r'\{([^{}]*)\}', d[off:off + ln].decode('latin-1'))]
            def vec(s):
                try:
                    v = [float(x) for x in s.split()]
                    return v if len(v) == 3 else None
                except ValueError:
                    return None
            cam = None
            if view > 0:
                limbo = []
                for e in ents:
                    if e.get('classname') != 'info_limbo_camera' or not vec(e.get('origin', '')):
                        continue
                    o = vec(e['origin'])
                    a = vec(e.get('angles', '')) or [0.0, float(e.get('angle', 0) or 0), 0.0]
                    if e.get('target'):
                        a = None
                        for t in ents:
                            if t.get('targetname') == e['target'] and vec(t.get('origin', '')):
                                dx, dy, dz = (p - q for p, q in zip(vec(t['origin']), o))
                                a = [-math.degrees(math.atan2(dz, math.hypot(dx, dy))), math.degrees(math.atan2(dy, dx)), 0.0]
                                break
                    if a:
                        limbo.append((o, a))
                if limbo:
                    cam = limbo[(view - 1) % len(limbo)]
            for cls, lift in (() if cam else (('info_player_intermission', 0), ('info_player_deathmatch', 31), ('info_player_start', 31))):
                for e in ents:
                    if e.get('classname') != cls or not vec(e.get('origin', '')):
                        continue
                    o = vec(e['origin'])
                    a = vec(e.get('angles', '')) or [0.0, float(e.get('angle', 0) or 0), 0.0]
                    if cls == 'info_player_intermission' and e.get('target'):
                        for t in ents:
                            if t.get('targetname') == e['target'] and vec(t.get('origin', '')):
                                dx, dy, dz = (p - q for p, q in zip(vec(t['origin']), o))
                                a = [-math.degrees(math.atan2(dz, math.hypot(dx, dy))), math.degrees(math.atan2(dy, dx)), 0.0]
                                break
                    o[2] += lift
                    cam = (o, a)
                    break
                if cam:
                    break
            if cam:
                out[n.split('/')[-1][:-4]] = cam
    return out

if __name__ == '__main__':
    for m, (o, a) in cameras(sys.argv[1], int(sys.argv[2]) if len(sys.argv) > 2 else 0).items():
        print('%s %.1f %.1f %.1f %.2f %.2f' % (m, o[0], o[1], o[2], a[0], a[1]))
