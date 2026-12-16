"""An Enemy Territory map's own lights, out of its .map source, for the renderer.

    python -I et_map_lights.py <game folder> <map> <source.map> <out folder> [entity numbers to leave out]

writes <out folder>/<map>.lights (client dynamiclights.c THE MAP'S OWN LIGHTS
says what is in it). The game looks for it as maps/et/<map>.lights, so put it in
etmain/maps/et/. <game folder> holds etmain/, with the released map in a pk3:
a light inside one of its brushes is moved to the nearest open point.

A map's lights are its maker's work: the files stay out of git and of a release
unless the maker agrees.

THE RULES are q3map2's for Enemy Territory (light.c CreateEntityLights,
LightContributionToSample), checked against what seven released maps hold:
- "lightJunior" lights players and models only, not the world: left out;
- spawnflag 16 (no light grid) lights nothing at all - the compiler deletes such
  a light as it does the grid, before the walls: left out;
- with a target a spot light, 1 / distance^2 x cosine, whatever its flags;
- else spawnflag 1 the same without a cone;
- else linear: 0.9375 x light - fade x distance, with no cosine unless flag 2;
- "_color" over its largest part, black is white; light 300 where none is given;
- a light in a brush is nudged by two units a few ways, and one that still ends
  in a brush is thrown away (light_ydnar.c SetupEnvelopes). What is left is then
  moved to open space here, or a ray tracer would lose it behind its own brush.
Needs nothing but Python 3.
"""
import collections
import math
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import et_media_pack as pack

KEY = re.compile(r'^\s*"([^"]+)"\s+"([^"]*)"')
SOLID, TRANSLUCENT = 0x1, 0x20000000


def map_entities(path):
    out, depth, cur = [], 0, None
    with open(path, encoding="latin-1") as f:
        for line in f:
            s = line.strip()
            if s == "{":
                depth += 1
                if depth == 1:
                    cur = {}
            elif s == "}":
                if depth == 1:
                    out.append(cur)
                depth -= 1
            elif depth == 1:
                m = KEY.match(line)
                if m:
                    cur[m[1].lower()] = m[2]
    return out


def number(e, *keys):
    """the first of the keys there is, as atof reads it; 0 for none"""
    for k in keys:
        if k in e:
            m = re.match(r"\s*[-+]?(\d+\.?\d*|\.\d+)(e[-+]?\d+)?", e[k], re.I)
            return float(m[0]) if m else 0.0
    return 0.0


def vector(s):
    v = [float(x) for x in s.split()[:3]]
    return v if len(v) == 3 else None


class Solid:
    """whether a point is inside a brush of the released map that stops light"""
    def __init__(self, d):
        lump = [struct.unpack_from("<ii", d, 8 + 8 * i) for i in range(17)]
        read = lambda i, f: [x for x in struct.iter_unpack(f, d[lump[i][0]:lump[i][0] + lump[i][1] // struct.calcsize(f) * struct.calcsize(f)])]
        contents = [x[2] for x in read(1, "<64sii")]
        planes, sides, brushes = read(2, "<4f"), read(9, "<ii"), read(8, "<3i")
        first, num = struct.unpack_from("<ii", d, lump[7][0] + 32)      # the world's own
        self.planes, self.nodes, self.leafs = planes, read(3, "<9i"), read(4, "<12i")
        self.boxes = []
        for f, n, sh in brushes[first:first + num]:
            if n < 4 or not contents[sh] & SOLID or contents[sh] & TRANSLUCENT:
                continue
            p = [planes[sides[f + k][0]] for k in range(n)]
            self.boxes.append(p)        # q3map2 writes the six of its box first: the test ends early

    def __call__(self, o, near=0.0):
        x, y, z = o
        return any(all(a * x + b * y + c * z - w <= near for a, b, c, w in p) for p in self.boxes)

    def shut(self, o):
        """as the compiler asks it: outside every part of the map, or in a brush"""
        n = 0
        while n >= 0:
            p, front, back = self.nodes[n][:3]
            a, b, c, w = self.planes[p]
            n = front if a * o[0] + b * o[1] + c * o[2] - w >= 0.0 else back
        return self.leafs[-1 - n][0] < 0 or self(o, 0.125)

    def nudged(self, o):
        """where the compiler has a light put at o; None: it throws it away"""
        if not self.shut(o):
            return o
        shut = True
        for x in (0, 0, 2, -2):
            for y in (0, 0, 2, -2):
                for z in (0, 0, 2, -2):         # (each step from where the last good one left it: as it is there)
                    to = [o[0] + x, o[1] + y, o[2] + z]
                    shut = self.shut(to)
                    if not shut:
                        o = to
        return None if shut else o


def lights(entities, inside, leave_out, count):
    at = {}
    for e in entities:
        if "targetname" in e and vector(e.get("origin", "")):
            at.setdefault(e["targetname"].lower(), vector(e["origin"]))
    near = sorted(((x, y, z) for x in range(-16, 17, 2) for y in range(-16, 17, 2) for z in range(-16, 17, 2)),
                  key=lambda t: t[0] ** 2 + t[1] ** 2 + t[2] ** 2)
    for i, e in enumerate(entities):
        name, o = e.get("classname", "").lower(), vector(e.get("origin", ""))
        if not name.startswith("light") or not o:
            continue
        flags = int(number(e, "spawnflags"))
        light = (number(e, "_light", "light") or 300.0) * (number(e, "scale") or 1.0)
        color = vector(e["_color"]) if "_color" in e else None
        if not color or max(color) <= 0:
            color = [1.0, 1.0, 1.0]
        why = ("for players and models only" if name.startswith("lightjunior") else "no-grid" if flags & 16
               else "left out by hand" if i in leave_out else "dark" if light <= 0 else None)
        if why:
            count[why] += 1
            continue
        color = [max(c, 0.0) / max(color) for c in color]
        aim = at.get(e.get("target", "").lower()) if e.get("target") else None
        if aim:
            d = [b - a for a, b in zip(o, aim)]
            dist = math.sqrt(sum(x * x for x in d))
            way = [x / dist for x in d] if dist else [0.0, 0.0, 0.0]
            dist = dist or 64.0
            tail = "S %.6g  %.5f %.5f %.5f  %.5g %.5g" % (7500 * light, *way, ((number(e, "radius") or 64.0) + 16) / dist, dist)
            if not any(way):
                count["aimed at itself"] += 1
                continue
        elif flags & 1:
            tail = "Q %.6g" % (7500 * light)
        else:
            if 0.9375 * light <= 1:
                count["too weak"] += 1
                continue
            tail = "L %.6g %.4g %d" % (0.9375 * light, number(e, "fade") or 1.0, flags >> 1 & 1)
        o = inside.nudged(o)
        if not o:
            count["thrown away by the compiler"] += 1
            print("   entity %d: in a brush, thrown away by the compiler" % i)
            continue
        if inside(o):
            move = next((m for m in near if not inside([a + b for a, b in zip(o, m)])), None)
            if not move:
                count["deep in a brush"] += 1
                continue
            o = [a + b for a, b in zip(o, move)]
            count["moved out of a brush"] += 1
        count["in all"] += 1
        count[{"S": "spots", "Q": "inverse square", "L": "linear"}[tail[0]]] += 1
        yield "%.6g %.6g %.6g  %.4g %.4g %.4g  %s" % (*o, *color, tail)


def main(game, name, source, out, *skip):
    files, _ = pack.read_packs(game)
    bsp = files.get("maps/%s.bsp" % name.lower())
    if not bsp:
        sys.exit("no maps/%s.bsp in the pk3s of %s" % (name, game))
    count = collections.Counter()
    got = list(lights(map_entities(source), Solid(bsp[0].read(bsp[1])), {int(s) for s in skip}, count))
    os.makedirs(out, exist_ok=True)
    name = name.lower()         # (the game looks for it so)
    path = os.path.join(out, name + ".lights")
    with open(path, "w", newline="\n") as f:
        f.write("// %s: the map's own lights (tools/et/et_map_lights.py). Its maker's work: not to be passed on.\n"
                "// x y z  r g b  L units fade angle | Q strength | S strength  dx dy dz  k D\n" % name)
        f.write("".join(s + "\n" for s in got))
    print("%-14s" % name, ", ".join("%s %d" % kv for kv in count.most_common()))


if __name__ == "__main__":
    if len(sys.argv) < 5:
        sys.exit(__doc__)
    main(*sys.argv[1:])
