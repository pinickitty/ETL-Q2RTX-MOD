"""The Enemy Territory media pack: our PBR additions to ET's own art (plan Step 9).

Stage 1, here: WHAT EVERY SURFACE IS MADE OF. Walks every shader and plain
texture the maps and the models draw, names each one's material and says what
that rests on. Later stages make normal, roughness and glow maps from it.

Reads the pk3s only and needs nothing but Python 3:

    python -I et_media_pack.py classify <game folder> <out folder>

<game folder> holds etmain/ and legacy/. Written to <out folder>:
    et_materials.csv    a line a surface: material, evidence, use
    et_review.csv       the ones to look at: no evidence, or evidence that disagrees
and a summary on the screen.

The evidence, best first:
    script    the shader's own surfaceparm (metalsteps, woodsteps, glass...)
    map       the same, as compiled into the map file's surfaces
    light     q3map_surfacelight: it glows (kept beside the material)
    look      a name that says what the eye sees where the steps say what is
              underfoot: a mountain with grass steps, a picture on a wooden board
    name      a word in the shader's, then its picture's name
    default   a map's solid surface with no steps of its own: the game plays the
              stone step there, so "masonry" (stone, concrete or plaster, which of
              them not known; they are alike in how they shine)
(Not evidence, though it looks it: the letter in id's names, "wall_c03",
"door_m01". Against the steps, "m" is metal 66 times and wood 43.)
The steps name the sound underfoot, which the mapper chose per surface, so they
say "metal" of a painted crate too: how metallic a surface LOOKS is for the
picture to say, in a later stage.

Nothing made from ET's pictures goes into git or a release: this tool may.
"""
import collections
import csv
import os
import re
import struct
import sys
import zipfile

# surfaceparm -> material, and the flag q3map2 compiles it to (ET: Legacy surfaceflags.h)
STEPS = {
    "metalsteps": ("metal", 0x1000), "woodsteps": ("wood", 0x40000), "grasssteps": ("grass", 0x80000),
    "gravelsteps": ("gravel", 0x100000), "glass": ("glass", 0x200000), "snowsteps": ("snow", 0x400000),
    "roofsteps": ("roof", 0x800000), "rubble": ("rubble", 0x1000000), "carpetsteps": ("carpet", 0x2000000),
}
LIQUID = {"water": "water", "slime": "water", "lava": "lava"}
SURF_SKY, SURF_NODRAW = 0x4, 0x80

# a word of a name -> material. First hit wins, so the telling ones come first:
# "metal_door_wood" is rare, "wood_m05a" and "concrete_metal_trim" are not.
WORDS = [
    ("effect", "fog vortex haze mist smoke flame fire beam flare corona blood bullet cweb fx tracer spark glow"),
    ("water", "water ocean sea river pool siwa_water"),
    ("glass", "glass window windows pane mirror lens"),
    ("foliage", "leaf leaves tree trees palm pine fir bush hedge ivy vine branch branches plant plants foliage fern shrub "
                "weed weeds reed flower bark trunk bodark"),
    ("snow", "snow ice icy icicle icicles frost"),
    ("grass", "grass lawn"),
    ("metal", "metal steel iron rust rusty rusted corrugated girder girders grate grating rail rails pipe pipes tin copper brass "
              "chrome machine machinery radiator hinge rivet rivets barbed barbwire wire chain cable tank truck train "
              "locomotive panzer gun weapon weapons rifle pistol mg mg42 mortar barrel vent duct ladder gauge generator "
              "transformer engine fan bolt lock safe vault helmet antenna radar boiler valve crane crate_metal shutter "
              "locker knife grenade ammo dynamite wrench pliers axle wheel whl "
              "shovel sword armor shield bell bomb kar98 gpg40 luger silncer mp34 mp40 thompson sten garand bullet cartridge "
              "churchill jagdpanther sherman pak75 silverware truss tools weldtanks flagpole biped bars panel panels"),
    ("wood", "wood wooden plank planks timber door doors crate crates box_wood log logs chair table desk shelf "
             "bookshelf furniture parquet pallet bench cabinet beam beams board boards"),
    ("roof", "roof shingle shingles rooftile slate"),
    ("brick", "brick bricks"),
    ("tile", "tile tiles mosaic bathroom ceramic vase"),
    ("concrete", "concrete cement bunker asphalt road street pavement sidewalk curb"),
    ("plaster", "plaster stucco wallpaper ceiling paint painted drywall"),
    ("gravel", "gravel pebble pebbles ballast"),
    ("sand", "sand desert dune dunes beach"),
    ("dirt", "dirt mud muddy ground earth soil track tracks terrain terrain1"),
    ("rock", "rock rocks stone stones cliff cliffs cave mountain boulder marble granite cobble cobblestone cobblestones wall walls"),
    ("cloth", "cloth fabric canvas tarp flag banner curtain curtains carpet rug net netting camo tent sandbag sandbags "
              "backpack strap cap fieldkit uniform jacket pants bedding mattress pillow blanket couch sofa sack bag bags rope leather"),
    ("paper", "paper poster posters book books map maps document documents sign signs label newspaper painting picture"),
    ("skin", "head face skin hands hand hair eye teeth gibs"),
    ("lamp", "lamp lamps light lights bulb lantern neon candle sconce pendant"),
    ("plaster", "house building"),
]
WORD_OF = {}
for _m, _w in WORDS:
    for _x in _w.split():
        WORD_OF.setdefault(_x, _m)
RANK = {m: i for i, (m, _) in reversed(list(enumerate(WORDS)))}
# the folders ET's own art is sorted in, when no word tells
FOLDERS = {"wood": "wood", "metal": "metal", "metals": "metal", "metals_sd": "metal", "wood_sd": "wood",
           "stone": "rock", "terrain": "dirt", "snow_sd": "snow", "snow": "snow", "rock": "rock", "glass": "glass",
           "concrete": "concrete", "liquids": "water", "liquids_sd": "water",
           "players": "cloth", "weapons2": "metal", "tanks_sd": "metal", "etl_tanks": "metal", "etl_plane": "metal",
           "radios_sd": "metal", "electronics": "metal", "vehicles": "metal", "plants_sd": "foliage", "foliage": "foliage",
           "light": "lamp", "hud": "cloth", "decals": "effect", "weaphits": "effect", "fog": "effect"}
# names that are what the eye sees, whatever is underfoot
LOOKS = {"rock": ("grass", "gravel"), "paper": ("wood", "metal"), "foliage": ("wood",), "brick": ("wood",)}
LOOK_WORDS = {"rock": ("mountain", "cliff", "rock"), "paper": ("book", "books", "picture", "poster", "map", "maps",
              "document", "documents"), "foliage": ("ivy", "vine", "leaves", "hedge"), "brick": ("brick", "bricks")}
# endings that tell the game something, not what it is made of
VARIANT = re.compile(r"_(landmine|nofoliage|axis|allied|slick|ladder|nodraw|noimpact|monsterslick)(?=_|$)")
# materials that are the same claim, for judging names against steps
SAME = {frozenset(p) for p in (("rubble", "gravel"), ("rubble", "rock"), ("gravel", "rock"), ("gravel", "dirt"),
        ("grass", "dirt"), ("gravel", "sand"), ("grass", "foliage"), ("carpet", "cloth"), ("roof", "tile"),
        ("gravel", "concrete"), ("rubble", "concrete"), ("rubble", "brick"), ("rubble", "dirt"), ("glass", "lamp"))}
EXTS = (".tga", ".jpg", ".jpeg", ".png")


def noext(n):
    n = n.replace("\\", "/").lower().strip('"')
    head, dot, tail = n.rpartition(".")
    return head if dot and "/" not in tail else n


def shader_blocks(text):
    """(name, body) of each top-level shader"""
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    i, start = 0, re.compile(r"\s*([^\s{}]+)\s*\{")
    while True:
        m = start.match(text, i)
        if not m:
            return
        depth, j = 1, m.end()
        while j < len(text) and depth:
            depth += (text[j] == "{") - (text[j] == "}")
            j += 1
        yield noext(m.group(1)), text[m.end():j - 1]
        i = j


class Shader:
    def __init__(self, name, body):
        self.name = name
        self.parms = [p.lower() for p in re.findall(r"(?im)^\s*surfaceparm\s+(\S+)", body)]
        self.light = bool(re.search(r"(?im)^\s*q3map_surfacelight\s+[1-9]", body))
        self.images, self.blends = [], []
        for stage in re.findall(r"\{([^{}]*)\}", body):
            m = re.search(r"(?im)^\s*(?:clampmap|map)\s+(\S+)", stage) or re.search(r"(?im)^\s*animmap\s+\S+\s+(\S+)", stage)
            if m and not m.group(1).startswith(("$", "*")):
                self.images.append(noext(m.group(1)))
                b = re.search(r"(?im)^\s*blendfunc\s+(.+)", stage)
                self.blends.append(b.group(1).strip().lower() if b else "")
        m = re.search(r"(?im)^\s*implicit(?:map|mask|blend)\s+(\S+)", body)
        if m:
            self.images.insert(0, name if m.group(1) == "-" else noext(m.group(1)))
            self.blends.insert(0, "")


def read_packs(game):
    """files by lower-case name, the later pack winning, as the engine mounts them"""
    files, packs = {}, []
    for sub in ("etmain", "legacy"):
        d = os.path.join(game, sub)
        if not os.path.isdir(d):
            continue
        for f in sorted(os.listdir(d), key=str.lower):
            if f.lower().endswith(".pk3"):
                z = zipfile.ZipFile(os.path.join(d, f))
                packs.append(z)
                for n in z.namelist():
                    if not n.endswith("/"):
                        files[n.lower()] = (z, n)
    return files, packs


def read_bsp(data):
    """{shader: (surfaces, area, flags)} of what a map draws"""
    ident, ver = struct.unpack_from("<4si", data)
    if ident != b"IBSP" or ver not in (46, 47):
        raise ValueError("not an idTech 3 map")
    lump = [struct.unpack_from("<ii", data, 8 + 8 * i) for i in range(17)]
    shaders = [struct.unpack_from("<64sii", data, lump[1][0] + 72 * i) for i in range(lump[1][1] // 72)]
    vo, io, so = lump[10][0], lump[11][0], lump[13][0]
    out = {}
    for s in range(lump[13][1] // 104):
        sh, _fog, kind, fv, nv, fi, ni = struct.unpack_from("<7i", data, so + 104 * s)
        pw, ph = struct.unpack_from("<ii", data, so + 104 * s + 96)
        pos = [struct.unpack_from("<3f", data, vo + 44 * (fv + k)) for k in range(nv)]
        if kind == 2:       # a patch: its control net, near enough for an area
            tri = [t for y in range(ph - 1) for x in range(pw - 1)
                   for a in [y * pw + x] for t in ((a, a + 1, a + pw), (a + 1, a + pw + 1, a + pw))]
        else:
            ix = struct.unpack_from("<%di" % ni, data, io + 4 * fi)
            tri = [ix[k:k + 3] for k in range(0, ni - 2, 3)]
        area = 0.0
        for a, b, c in tri:
            p, q, r = pos[a], pos[b], pos[c]
            u = [q[i] - p[i] for i in range(3)]
            v = [r[i] - p[i] for i in range(3)]
            n = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
            area += 0.5 * (n[0] ** 2 + n[1] ** 2 + n[2] ** 2) ** 0.5
        name = noext(shaders[sh][0].split(b"\0")[0].decode("latin-1"))
        got = out.setdefault(name, [0, 0.0, 0])
        got[0] += 1
        got[1] += area
        got[2] |= shaders[sh][1]
    return out


def model_surfaces(files):
    """{shader: how many models and skins name it}"""
    out = collections.Counter()
    for low, (z, n) in files.items():
        if low.endswith(".skin"):
            for line in z.read(n).decode("latin-1").splitlines():
                if "," in line:
                    s = line.split(",", 1)[1].split("//")[0].strip().strip('"')
                    if "/" in s and not s.lower().endswith((".md3", ".mdc", ".mdm", ".mdx")):
                        out[noext(s)] += 1
        elif low.endswith((".md3", ".mdc")):
            d = z.read(n)
            ident = d[:4]
            try:
                if ident == b"IDP3":
                    ns, off = struct.unpack_from("<i", d, 84)[0], struct.unpack_from("<i", d, 100)[0]
                elif ident == b"IDPC":     # its tag names come first: the surfaces' offset is one later
                    ns, off = struct.unpack_from("<i", d, 84)[0], struct.unpack_from("<i", d, 104)[0]
                else:
                    continue
                for _ in range(ns):
                    # both: ident, name[64], flags, then counts with numShaders third (md3) or fourth (mdc)
                    if ident == b"IDP3":
                        nsh, osh, end = (struct.unpack_from("<i", d, off + o)[0] for o in (76, 92, 104))
                    else:
                        nsh, osh, end = (struct.unpack_from("<i", d, off + o)[0] for o in (80, 96, 120))
                    if not (0 <= nsh <= 256 and end > 0):
                        raise struct.error("bad surface")
                    for k in range(nsh):
                        s = d[off + osh + 68 * k:off + osh + 68 * k + 64].split(b"\0")[0].decode("latin-1")
                        if s.strip():
                            out[noext(s)] += 1
                    off += end
            except struct.error:
                print("unreadable model:", low)
    return out


def words(name):
    """the words of a path's last part, then of its folders"""
    parts = VARIANT.sub("", name).split("/")
    split = lambda t: [w for w in re.split(r"[^a-z]+", re.sub(r"(?<=[a-z])(?=\d)|(?<=\d)(?=[a-z])", "_", t)) if len(w) > 1]
    return split(parts[-1]), parts[1:-1]


def by_name(name):
    last, folders = words(name)
    hits = [WORD_OF[w] for w in last if w in WORD_OF]
    if not hits:        # run-together names: "bankwall", "stonewall", "metaldoor"
        for w in last:
            hits += [m for k, m in WORD_OF.items() if len(k) >= 5 and (w.startswith(k) or w.endswith(k))]
    if hits:
        return min(hits, key=RANK.get), "name"
    for f in reversed(folders):
        if f in FOLDERS:
            return FOLDERS[f], "folder"
    return None, ""


def same(a, b):
    return a == b or frozenset((a, b)) in SAME


def classify(game, outdir):
    files, _ = read_packs(game)
    if not files:
        sys.exit("no pk3 files in %s/etmain or legacy" % game)
    shaders = {}
    for low in sorted(files):
        if low.startswith("scripts/") and low.endswith(".shader"):
            z, n = files[low]
            for name, body in shader_blocks(z.read(n).decode("latin-1")):
                shaders.setdefault(name, Shader(name, body))   # the first one wins, as in the engine

    use, maps = {}, 0
    for low in sorted(files):
        if low.startswith("maps/") and low.endswith(".bsp"):
            z, n = files[low]
            maps += 1
            mapname = low[5:-4]
            for name, (cnt, area, flags) in read_bsp(z.read(n)).items():
                u = use.setdefault(name, {"maps": {}, "flags": 0, "models": 0})
                u["maps"][mapname] = area
                u["flags"] |= flags
    for name, cnt in model_surfaces(files).items():
        use.setdefault(name, {"maps": {}, "flags": 0, "models": 0})["models"] = cnt

    rows, agree, clash = [], collections.Counter(), collections.Counter()
    for name in sorted(use):
        u, sh = use[name], shaders.get(name)
        parms = sh.parms if sh else []
        if "sky" in parms or (u["flags"] & (SURF_SKY | SURF_NODRAW)) or "nodraw" in parms or name in ("noshader", ""):
            continue
        images = [i for i in (sh.images if sh else [name])]
        have = [i for i in images if any(i + e in files for e in EXTS)]
        step = next((STEPS[p][0] for p in parms if p in STEPS), None)
        src = "script" if step else ""
        liquid = next((LIQUID[p] for p in parms if p in LIQUID), None)
        if liquid:
            step, src = liquid, "script"
        if not step:
            step = next((m for m, f in STEPS.values() if u["flags"] & f), None)
            src = "map" if step else ""
        guess, how = by_name(name)
        if not guess:
            for i in images:
                guess, how = by_name(i)
                if guess:
                    how = "picture's " + how
                    break
        final, why = step or guess or "", src or how
        if step and guess and step in LOOKS.get(guess, ()) and set(words(name)[0]) & set(LOOK_WORDS[guess]):
            final, why = guess, "look"
        if not final and u["maps"] and not name.startswith("models/"):
            if not any(p in ("trans", "nonsolid") for p in parms) and not (sh and sh.blends and sh.blends[0]):
                final, why = "masonry", "default"
            else:
                final, why = "effect", "see-through"
        if step and guess and how == "name":
            (agree if same(step, guess) else clash)[(step, guess)] += 1
        rows.append({
            "name": name, "material": final, "evidence": why, "by_steps": step or "", "by_name": guess or "",
            "glows": int(bool(sh and sh.light)), "scripted": int(bool(sh)), "stages": len(images),
            "maps": len(u["maps"]), "area": round(sum(u["maps"].values())), "models": u["models"],
            "missing_picture": int(not have), "pictures": " ".join(dict.fromkeys(images)),
        })

    os.makedirs(outdir, exist_ok=True)
    def write(fn, rr):
        with open(os.path.join(outdir, fn), "w", newline="", encoding="utf-8") as f:
            w = csv.DictWriter(f, list(rows[0]))
            w.writeheader()
            w.writerows(rr)
    write("et_materials.csv", rows)
    review = [r for r in rows if not r["material"] or (r["evidence"] != "look" and r["by_steps"] and r["by_name"] and not same(r["by_steps"], r["by_name"]))]
    write("et_review.csv", sorted(review, key=lambda r: (-r["area"], -r["models"], r["name"])))

    area = sum(r["area"] for r in rows) or 1
    print("%d maps, %d surfaces to class (%d on maps, %d on models), %d shader scripts read"
          % (maps, len(rows), sum(r["maps"] > 0 for r in rows), sum(r["models"] > 0 for r in rows), len(shaders)))
    print("\n%-22s %8s %12s" % ("evidence", "surfaces", "map area"))
    for e in ("script", "map", "look", "name", "folder", "picture's name", "picture's folder", "default", "see-through", ""):
        rr = [r for r in rows if r["evidence"] == e]
        print("%-22s %8d %11.1f%%" % (e or "NONE", len(rr), 100 * sum(r["area"] for r in rr) / area))
    print("\n%-22s %8s %12s %8s" % ("material", "surfaces", "map area", "models"))
    for m, _ in collections.Counter(r["material"] for r in rows).most_common():
        rr = [r for r in rows if r["material"] == m]
        print("%-22s %8d %11.1f%% %8d" % (m or "UNKNOWN", len(rr), 100 * sum(r["area"] for r in rr) / area, sum(r["models"] > 0 for r in rr)))
    a, c = sum(agree.values()), sum(clash.values())
    print("\nnames checked against the steps, where a surface has both: %d of %d agree (%.0f%%)" % (a, a + c, 100 * a / max(a + c, 1)))
    for (s, g), k in clash.most_common(12):
        print("    steps say %-8s name says %-9s %4d" % (s, g, k))
    print("\nglowing: %d   picture not found: %d   to review: %d" % (
        sum(r["glows"] for r in rows), sum(r["missing_picture"] for r in rows), len(review)))


if __name__ == "__main__":
    if len(sys.argv) != 4 or sys.argv[1] != "classify":
        sys.exit(__doc__)
    classify(sys.argv[2], sys.argv[3])
