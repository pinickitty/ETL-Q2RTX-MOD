"""Check ET map pk3s for what a path-traced renderer needs to know.

Reads only; nothing is extracted to disk.
usage: python -I et_map_check.py <et tr_shader.c> <mod q3shader.c> <pk3 or dir>...
"""
import collections
import os
import re
import struct
import sys
import zipfile

et_src = open(sys.argv[1], encoding="latin-1").read()
mod_src = open(sys.argv[2], encoding="latin-1").read()
ET_KEYS = set(k.lower() for k in re.findall(r'Q_stricmpn?\(\s*token\s*,\s*"([^"]+)"', et_src))
MOD_KEYS = set(k.lower() for k in re.findall(r'"([A-Za-z_0-9$*]+)"', mod_src))

pk3s = []
for a in sys.argv[3:]:
    if os.path.isdir(a):
        pk3s += sorted(os.path.join(a, f) for f in os.listdir(a) if f.lower().endswith(".pk3"))
    else:
        pk3s.append(a)

SURF = 104
LIGHTISH = ("light", "lightJunior", "corona", "dlight")
all_unknown = collections.Counter()
all_missing = collections.Counter()
totals = collections.Counter()


def strip_comments(t):
    return re.sub(r"//[^\n]*", "", t)


def shader_blocks(text):
    """yield (name, body) for each top-level shader in a .shader file"""
    text = strip_comments(text)
    i, n = 0, len(text)
    while i < n:
        m = re.compile(r"\s*([^\s{}]+)\s*\{").match(text, i)
        if not m:
            break
        depth, j = 1, m.end()
        while j < n and depth:
            depth += text[j] == "{"
            depth -= text[j] == "}"
            j += 1
        yield m.group(1).lower(), text[m.end():j - 1]
        i = j


for p in pk3s:
    z = zipfile.ZipFile(p)
    names = z.namelist()
    low = {n.lower(): n for n in names}
    ext = collections.Counter(n.rsplit(".", 1)[-1].lower() for n in names if "." in n.rsplit("/", 1)[-1])
    shaders = {}
    for n in names:
        if n.lower().startswith("scripts/") and n.lower().endswith(".shader"):
            for name, body in shader_blocks(z.read(n).decode("latin-1")):
                shaders[name] = body
    for m in sorted(n for n in names if n.lower().endswith(".bsp")):
        d = z.read(m)
        ident, ver = struct.unpack("<4sI", d[:8])
        lumps = [struct.unpack("<II", d[8 + i * 8:16 + i * 8]) for i in range(17)]
        ents = d[lumps[0][0]:lumps[0][0] + lumps[0][1]].decode("latin-1")
        cls = collections.Counter(re.findall(r'"classname"\s+"([^"]+)"', ents))
        so, sl = lumps[13]
        nsurf = sl // SURF
        types = collections.Counter()
        tris = fol_inst = 0
        used_shader_idx = set()
        for i in range(nsurf):
            s = struct.unpack("<12i", d[so + i * SURF:so + i * SURF + 48])
            pw, ph = struct.unpack("<2i", d[so + i * SURF + 96:so + i * SURF + 104])
            types[s[2]] += 1
            used_shader_idx.add(s[0])
            tris += s[6] // 3
            if s[2] == 5:
                fol_inst += pw
        sho, shl = lumps[1]
        bsp_shaders = [d[sho + i * 72:sho + i * 72 + 64].split(b"\0")[0].decode("latin-1").lower()
                       for i in range(shl // 72)]
        used = {bsp_shaders[i] for i in used_shader_idx if 0 <= i < len(bsp_shaders)}
        vo, vl = lumps[10]
        mins, maxs = [1e9] * 3, [-1e9] * 3
        for i in range(0, vl, 44 * 16):   # sample every 16th vertex
            x = struct.unpack("<3f", d[vo + i:vo + i + 12])
            for k in range(3):
                mins[k] = min(mins[k], x[k]); maxs[k] = max(maxs[k], x[k])
        reach = max(max(abs(v) for v in mins), max(abs(v) for v in maxs))
        base = m.rsplit("/", 1)[-1][:-4].lower()
        ext_lm = [n for n in low if n.startswith("maps/%s/lm_" % base)]
        ws = re.search(r'\{[^{}]*"classname"\s+"worldspawn"[^{}]*\}', ents)
        wkeys = dict(re.findall(r'"(_?fog\w*|fogclip|\w*farplane\w*|_?ambient|sun\w*|_sun\w*)"\s+"([^"]*)"',
                                ws.group(0))) if ws else {}
        # shaders this map uses that are defined in this pk3
        own = {n: shaders[n] for n in used if n in shaders}
        sun = sum(1 for b in own.values() if re.search(r"\bq3map_sun(ext)?\b", b, re.I))
        glow = sum(1 for b in own.values() if re.search(r"\bq3map_surfacelight\b", b, re.I))
        fogsh = sum(1 for b in own.values() if re.search(r"\b(fogvars|skyfogvars|waterfogvars|fogparms)\b", b, re.I))
        kw = collections.Counter()
        for b in own.values():
            for line in b.splitlines():
                t = line.strip().split()
                if t and re.match(r"^[A-Za-z_$][A-Za-z_0-9$]*$", t[0]):
                    kw[t[0].lower()] += 1
        missing = {k: v for k, v in kw.items() if k in ET_KEYS and k not in MOD_KEYS}
        unknown = {k: v for k, v in kw.items() if k not in ET_KEYS and k not in MOD_KEYS
                   and not k.startswith(("q3map_", "qer_"))}
        all_missing.update(missing); all_unknown.update(unknown)
        print(f"\n{os.path.basename(p)} :: {m}  (IBSP v{ver}, {len(d) / 2**20:.0f} MB)")
        print(f"  geometry: {nsurf} surfaces, {tris:,} triangles before patch tessellation "
              f"(planar {types[1]}, patch {types[2]}, trisoup {types[3]}, foliage {types[5]} "
              f"with {fol_inst:,} instances); reach from origin {reach:,.0f} units")
        print(f"  lightmaps: {lumps[14][1] // (128 * 128 * 3)} internal, {len(ext_lm)} external files")
        print("  entities: " + ", ".join(f"{k} {cls.get(k, 0)}" for k in LIGHTISH)
              + f", misc_gamemodel {cls.get('misc_gamemodel', 0)}, script_mover {cls.get('script_mover', 0)}, "
              f"total {sum(cls.values())}")
        print(f"  shaders: {len(used)} used, {len(own)} defined in this pk3; sun {sun}, surfacelight {glow}, fog {fogsh}")
        if wkeys:
            print("  worldspawn:", wkeys)
        if missing:
            print("  ET keywords the mod's parser lacks:", ", ".join(f"{k} x{v}" for k, v in sorted(missing.items())))
        if unknown:
            print("  keywords in neither parser:", ", ".join(f"{k} x{v}" for k, v in sorted(unknown.items())))
        totals["maps"] += 1; totals["light"] += cls.get("light", 0); totals["corona"] += cls.get("corona", 0)
        totals["no_corona"] += cls.get("corona", 0) == 0; totals["sun"] += sun > 0
        totals["has_light"] += cls.get("light", 0) > 0
    print(f"  pk3 contents: " + ", ".join(f"{k} {v}" for k, v in ext.most_common(14)))

print("\n== summary:", dict(totals))
print("== ET keywords missing from the mod, across these maps:", dict(all_missing.most_common()))
print("== keywords in neither parser:", dict(all_unknown.most_common(30)))
