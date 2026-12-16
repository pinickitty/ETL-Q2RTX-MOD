"""Four more distinct limbo cameras per ET map, for the comparison's cameras 6 to 9.
Views 1-5 are taken as they are (et_cameras.py view N); slots 6-9 take the next cameras
in order whose place and aim differ from every view already used, so a map with two
camera entities at one spot does not get the same picture twice. Prints:
map slot view  (one line each). Run with python -I."""
import os, sys
here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.dirname(os.path.dirname(here))
sys.path.insert(0, here)
import et_cameras
etmain = sys.argv[1] if len(sys.argv) > 1 else os.path.join(repo, 'etmain')
views = {v: et_cameras.cameras(etmain, v) for v in range(1, 40)}
maps = sorted(views[1])
for m in maps:
    used = []
    def key(v):
        c = views[v].get(m)
        return tuple(round(x) for x in list(c[0]) + list(c[1])[:2]) if c else None
    for v in range(1, 6):
        used.append(key(v))
    slot = 6
    for v in range(6, 40):
        k = key(v)
        if k is None or k in used:
            continue
        used.append(k)
        print(m, slot, v)
        slot += 1
        if slot > 9:
            break
    if slot <= 9:
        print(m, 'short', slot - 6, file=sys.stderr)
