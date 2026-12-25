"""The map light lists (et_map_lights.py's <map>.lights) packed into one pack of the install.

    python -I et_lights_pack.py <folder of <map>.lights> <out .pkz>

e.g. et_lights_pack.py <run>/etmain/maps/et <run>/etmain/q2rtx_et_lights.pkz. Inside: maps/et/<map>.lights,
what client/dynamiclights.c asks for. Online the renderer reads the install's PACKS and <basedir>/baseq2 only
(common/files.c, ONLINE: THE INSTALL'S FILES ONLY): a loose etmain/maps/et/<map>.lights is not read there, so
the lists must be in this pack. Offline a loose list beside it still wins (etmain's loose folder sits above its
packs): a mapper's work in progress. The files are the maps' makers' work: the pack is built at install time,
never kept in git. Byte-identical copies, sorted, fixed time stamps (the same lists give the same pack).
Needs nothing but Python 3.
"""
import hashlib
import os
import sys
import zipfile


def main(src, out):
    names = sorted(n for n in os.listdir(src) if n.lower().endswith(".lights"))
    tmp = out + ".new"
    with zipfile.ZipFile(tmp, "w", zipfile.ZIP_DEFLATED) as z:
        for n in names:
            with open(os.path.join(src, n), "rb") as f:
                data = f.read()
            zi = zipfile.ZipInfo("maps/et/" + n, date_time=(2026, 12, 24, 0, 0, 0))
            zi.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(zi, data)
            print("%-32s %7d %s" % (n, len(data), hashlib.sha256(data).hexdigest()[:16]))
    os.replace(tmp, out)
    print("%d light lists -> %s (%d bytes)" % (len(names), out, os.path.getsize(out)))


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(*sys.argv[1:])
