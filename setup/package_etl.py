#!/usr/bin/env python3
"""
Package this project's own files for Enemy Territory play.

    python setup/package_etl.py                  (writes dist/ETL-Q2RTX-<version>-win64.zip
                                                  and dist/ETL-Q2RTX-<version>-media.zip)
    python setup/package_etl.py --out dist/x.zip --media-out dist/x-media.zip

Run from the repository root after a build. The zips go in dist/ (git-ignored).

WHAT GOES IN is setup/package_release.py's release (read its notes), plus ET's:

  * everything package_release.build_manifest picks: q2rtx.exe, the game DLL,
    the shaders, every file git tracks under baseq2/ (maps/et.cfg and
    maps/et/*.cfg, ET's look), baseq3/, rerelease/ and id1/, the docs.
  * etlengine/etlengine.dll: ET: Legacy 2.86.2's engine as this project builds
    it (src/etl/etlengine.cmake). Not its PDB, not etlhost.exe (a test host).
  * ET: Legacy's licence, COPYING.txt from the ET: Legacy source tree the DLL
    was built from (--etl-source), as licenses/etlegacy/COPYING.txt.
  * ETL-ASSETS.md and a generated README-FIRST.txt: what to add, and where
    from.
  * the stock Quake II RTX media (q2rtx_media.pkz, blue_noise.pkz) in the
    second zip, as package_release.py splits it: the path tracer needs
    blue_noise.pkz to run at all.

Unlike package_release.py, the parts this tree may not have built are
optional here and only reported: phonon.dll (Steam Audio), nvflow.dll and
nvflowext.dll (NVIDIA Flow), the Doom 3 DLLs, the Direct3D 12 shaders and
q2rtxded.exe. q2rtx.exe imports none of them; it loads each when it is there.

WHAT NEVER GOES IN (refused by name, wherever it turns up):

  * game data: every .pak, .pk3, .pk4, and every .pkz but the three named
    above (shaders.pkz and the two media packs). So no ET pack, no ET: Legacy
    or eG pack, no 4x AI Upscale pack, no derived PBR pack.
  * the folders a player fills: etmain/, legacy/, legacy_eg/ and
    etlengine/etlhome/ (ET's config, logs, downloads, Omni-Bot, etl.db and
    etkey live there).
  * etl.db and etkey by name, NVIDIA's DLSS DLLs and Microsoft's Agility SDK
    runtime (package_release.is_vendor_runtime).
"""

import argparse
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import package_release as pr  # noqa: E402

TOP = 'ETL-Q2RTX'

ETL_REQUIRED = ['etlengine/etlengine.dll']
ETL_DOCS = ['ETL-ASSETS.md']
KEEP_PKZ = ('baseq2/shaders.pkz',) + tuple(pr.MEDIA)
PLAYER_FOLDERS = ('etmain/', 'legacy/', 'legacy_eg/', 'etlengine/etlhome/')
PRIVATE_NAMES = ('etl.db', 'etkey')

# package_release's required files this tree may not have: optional here
OPTIONAL_HERE = ('phonon.dll', 'nvflow.dll', 'nvflowext.dll', 'q2rtxded.exe',
                 'baseq2/shader_d3d12/', 'licenses/steam-audio/', 'licenses/nvidia-flow/',
                 'licenses/doom3/') + tuple(pr.REQUIRED_D3)

README = """\
ETL-Q2RTX: Wolfenstein: Enemy Territory (ET: Legacy 2.86.2), path traced
=========================================================================

This zip holds this project's own files only: the executable, ET: Legacy's
engine as etlengine/etlengine.dll, the shaders, the map settings and the docs.
No game data is included. Extract this zip and the -media zip into one folder,
then add your own files: Quake II's paks (the engine will not start without
them, even for ET) and ET's data from an ET: Legacy 2.86.2 install:

  baseq2/      pak0.pak, pak1.pak, pak2.pak from your copy of Quake II
  etmain/      pak0.pk3, pak1.pk3, pak2.pk3, the etl_*.pk3 map packs,
               and if you want HD textures z_et_4x_AI_UpScale.pk3
  legacy/      legacy_v2.86.2.pk3
  legacy_eg/   the eG mod's pack and qagame_mp_x64.dll (the default mod)
  etlengine/etlhome/omni-bot/   ET: Legacy's legacy/omni-bot folder, for bots

ETL-ASSETS.md says where each one comes from and lists the licences, and
readme.md's "Enemy Territory: Legacy support" section covers playing:

  q2rtx.exe +set deathmatch 1 +set etl_game 1 +map et/goldrush

Needs an RTX graphics card and the Vulkan path tracer (vid_rtx 1).

q2rtx.exe is GPL v2 (license.txt). etlengine.dll is ET: Legacy's code under
the GPL v3 (licenses/etlegacy/COPYING.txt); the two are separate programs
that talk through a plain-C interface. ET's game data is id Software's and
is not redistributable.
"""


def version(repo):
    r = subprocess.run(['git', '-C', repo, 'describe', '--tags', '--always', '--dirty'],
                       capture_output=True, text=True)
    return r.stdout.strip() or 'local'


def refused_reason(arc):
    a = arc.replace('\\', '/')
    low = a.lower()
    if low.endswith(('.pak', '.pk3', '.pk4')):
        return 'game archive'
    if low.endswith('.pkz') and a not in KEEP_PKZ:
        return 'pkz pack that is not this project\'s'
    if a.startswith(PLAYER_FOLDERS):
        return 'player folder'
    if os.path.basename(low) in PRIVATE_NAMES:
        return 'private file'
    if pr.is_vendor_runtime(a):
        return 'vendor runtime'
    return None


def build(repo, etl_source):
    members, missing, skipped, refused = pr.build_manifest(repo)

    # the parts this tree may not have: optional
    really_missing = [m for m in missing if not m.startswith(OPTIONAL_HERE)]
    optional_absent = [m for m in missing if m.startswith(OPTIONAL_HERE)]

    seen = {arc for _, arc in members}
    for f in ETL_REQUIRED + ETL_DOCS:
        disk = os.path.join(repo, f)
        if os.path.isfile(disk):
            if f not in seen:
                members.append((disk, f))
                seen.add(f)
        else:
            really_missing.append(f)

    lic = os.path.join(etl_source, 'COPYING.txt')
    if os.path.isfile(lic):
        members.append((lic, 'licenses/etlegacy/COPYING.txt'))
    else:
        really_missing.append('licenses/etlegacy/COPYING.txt (no COPYING.txt in --etl-source %s)' % etl_source)

    kept = []
    for disk, arc in members:
        why = refused_reason(arc)
        if why:
            refused.append('%s (%s)' % (arc, why))
        else:
            kept.append((disk, arc))
    return kept, really_missing, optional_absent, skipped, refused


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--repo', default='.')
    ap.add_argument('--etl-source', default=None,
                    help='the ET: Legacy source tree etlengine.dll was built from '
                         '(for its COPYING.txt); default ../extern/legacy_eg_tag')
    ap.add_argument('--out')
    ap.add_argument('--media-out')
    args = ap.parse_args()

    repo = os.path.abspath(args.repo)
    etl_source = os.path.abspath(args.etl_source or os.path.join(repo, '..', 'extern', 'legacy_eg_tag'))
    ver = version(repo)
    dist = os.path.join(repo, 'dist')
    out = args.out or os.path.join(dist, '%s-%s-win64.zip' % (TOP, ver))
    media_out = args.media_out or os.path.join(dist, '%s-%s-media.zip' % (TOP, ver))
    for p in (out, media_out):
        os.makedirs(os.path.dirname(os.path.abspath(p)), exist_ok=True)

    members, missing, optional_absent, skipped, refused = build(repo, etl_source)

    if refused:
        print('left out (never packaged):')
        for r in refused:
            print('   ' + r)
    if optional_absent:
        print('not built in this tree, left out:')
        for m in optional_absent:
            print('   ' + m)
    if skipped:
        print('%d tracked path(s) absent from the working tree, skipped' % len(skipped))
    if missing:
        print('ABORT - required files absent:', file=sys.stderr)
        for m in missing:
            print('   ' + m, file=sys.stderr)
        return 1

    # the zips: package_release's writer, under our own top folder and readme
    pr.TOP = TOP
    pr.readme_text = lambda: README.replace('\n', '\r\n').encode('ascii')
    media = [m for m in members if m[1] in pr.MEDIA]
    main_members = [m for m in members if m[1] not in pr.MEDIA]
    ok = pr.write_package(out, main_members, True)
    ok = pr.write_package(media_out, media, False) and ok

    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
