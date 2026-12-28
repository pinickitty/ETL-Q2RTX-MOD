"""Hand-tuned materials for the maps played most (plan 11.6): baseq2/maps/et/<map>.mat.
    python -I tools/et/et_tuned_materials.py <etmain folder> <out folder (baseq2/maps/et)>

The surfaces that cover most of each map's stock camera views (traced from the five
cameras of the 28-map check, review_day/fixes/materials116/share) that are polished,
varnished or metal, set by hand: how rough, how strong their shine, and "tuned_shine 1"
so that, offline, their shine is held to pt_q3_tuned_shine of their light instead of the
map's shine limit (global_ubo.h HAND-TUNED SURFACES SHINE, OFFLINE). Online the map's
limit holds them as every other surface, and the values below then change ~nothing.

Each entry is the generated pack's (et.mat in etmain/q2rtx_et_media.pkz, tools/et/
et_media_pack.py) with the tuned lines over it: a map's own entry replaces the pack's
whole (material.c sort_and_deduplicate_materials), so its normal map is copied in.
"roughness" drops the pack's roughness map (whose least is 0.3: a floor under it could
only make the surface rougher) for one roughness all over; the normal map stays.
Rough masonry, plaster, terrain, roofs, cloth and foliage are left as the pack has them.
Glass: none among the surfaces that matter on these maps (and the glass shader has no
thickness or IOR per material yet). Reads only ET's files; writes the .mat files.
"""
import glob
import os
import struct
import sys
import zipfile

MAPS = ("etl_braundorf", "etl_bergen", "etl_adlernest", "etl_supply", "etl_warbell", "goldrush", "radar", "oasis")

# texture -> (roughness, specular_factor, why). The pack's: roughness 0.3-1 from the
# picture, specular_factor 0.08 (stone) - 0.12 (metal). specular_factor scales the
# Fresnel reflection (brdf.glsl schlick_fresnel): 1 = a clean dielectric (F0 0.04).
TUNED = {
    # floors
    "textures/egypt_floor_sd/marblefloor_c04": (0.12, 1.0, "polished marble floor (goldrush bank)"),
    "textures/xlab_floor/xfloor_c05": (0.22, 0.8, "sealed lab floor tiles (supply)"),
    "textures/xlab_props/xpanel_c02dm": (0.3, 0.6, "painted metal floor panel (adlernest)"),
    "textures/castle_floor/floor_c04c": (0.38, 0.5, "worn stone floor tiles, foot-polished"),
    "textures/desert_sd/floor_inside_1": (0.38, 0.5, "indoor stone floor (goldrush)"),
    "textures/egypt_floor_sd/afloor_m02": (0.38, 0.5, "indoor stone floor (goldrush)"),
    "textures/bunker_sd/concrete_c07bcmp_sand": (0.45, 0.4, "sealed bunker concrete floor (adlernest)"),
    "textures/miltary_wall/concrete_c07bcmp": (0.5, 0.35, "concrete floor and yard (bergen, radar)"),
    # varnished / waxed wood
    "textures/castle_wood/cwood_mo2s1": (0.32, 0.6, "plank floor (supply, radar, warbell)"),
    "textures/wood/wood_m08": (0.32, 0.6, "plank floor and ceiling (adlernest, supply, warbell)"),
    "textures/wood/wood_m02": (0.35, 0.5, "plank floor and beams (radar, adlernest)"),
    # steel, painted or bare (metalness stays 0: ET's pictures have their light painted in)
    "textures/bunker_sd/girder03": (0.35, 0.6, "steel girders"),
    "textures/metal_misc/diamond_m_01": (0.28, 0.7, "diamond plate floor"),
    "textures/metal_misc/diamond_m03": (0.28, 0.7, "diamond plate"),
    "textures/metals_sd/grate_b": (0.35, 0.6, "steel floor grate"),
    "textures/miltary_door/mdoor_m01": (0.38, 0.55, "painted steel door"),
    "textures/battery_wall/metal_trim1": (0.35, 0.6, "steel trim"),
    "textures/metal_misc/ametal_m03": (0.35, 0.6, "steel sheet (radar)"),
    "textures/xlab_wall/xmetal_c03": (0.35, 0.6, "steel wall plate"),
    "textures/swf/metal_m01": (0.35, 0.6, "steel pipes and tanks (supply)"),
    "textures/railgun_props/tug_side": (0.38, 0.55, "painted steel tug (adlernest)"),
}
PACK = "q2rtx_et_media.pkz"


def bsp_shaders(etmain, name):
    for pk in sorted(glob.glob(os.path.join(etmain, "*.pk3"))):
        z = zipfile.ZipFile(pk)
        if "maps/%s.bsp" % name in z.namelist():
            d = z.read("maps/%s.bsp" % name)
            off, ln = struct.unpack_from("<ii", d, 8 + 8)
            return {d[off + i * 72: off + i * 72 + 64].split(b"\0")[0].decode("latin-1").lower() for i in range(ln // 72)}
    sys.exit("no %s.bsp in %s" % (name, etmain))


def pack_entries(etmain):
    text = zipfile.ZipFile(os.path.join(etmain, PACK)).read("et.mat").decode("utf-8")
    out, cur = {}, None
    for line in text.splitlines():
        if line.endswith(":") and not line.startswith(("\t", "#")):
            cur = out.setdefault(line[:-1], [])
        elif line.startswith("\t") and cur is not None:
            cur.append(line.strip())
        elif not line.strip():
            cur = None
    return out


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    etmain, outdir = sys.argv[1], sys.argv[2]
    pack = pack_entries(etmain)
    for m in MAPS:
        used = bsp_shaders(etmain, m)
        lines = ["# %s: hand-tuned materials (plan 11.6). Made by tools/et/et_tuned_materials.py, do not edit:" % m,
                 "# change its TUNED table and run it again. Offline only (pt_q3_tuned_shine)."]
        for name in sorted(t for t in TUNED if t in used):
            rough, spec, why = TUNED[name]
            base = pack.get(name)
            if base is None or any(l.startswith("stage") for l in base):
                print("%s: %s left out (%s)" % (m, name, "not in the pack" if base is None else "drawn stage by stage"))
                continue
            keep = [l for l in base if l.split()[0] in ("texture_normals", "metalness_factor")]
            lines += ["", "# " + why, name + ":"] + ["\t" + l for l in keep] + [
                "\ttexture_roughness 0", "\troughness_override %g" % rough, "\tspecular_factor %g" % spec, "\ttuned_shine 1"]
        with open(os.path.join(outdir, m + ".mat"), "w", newline="\n") as f:
            f.write("\n".join(lines) + "\n")
        print("%s: %d tuned" % (m, sum(l.endswith(":") and not l.startswith("#") for l in lines)))


if __name__ == "__main__":
    main()
