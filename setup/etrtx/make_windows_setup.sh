#!/bin/bash
# make_windows_setup.sh: the Windows downloader setup of ETL-RTX: ETL-RTX-<version>-windows-x64-setup.exe (NSIS).
# Programs, launchers, licences only; the setup fetches the data on the player's PC (etrtx_manifest.json).
#
#   SRC=<this repository>  ART=<the Windows build: q2rtx.exe, q2rtxded.exe, baseq2/, etlengine/etlengine.dll,
#   license.txt, notice.txt - the "ET for Windows" artifact layout>  ETLSRC=<ET: Legacy source at v2.86.2>
#   DLSS=<NVIDIA DLSS SDK (lib/Windows_x86_64/rel)>  VERSION=<name>  OUT=<folder for the .exe>
#   MAKENSIS=<makensis program (one path), default makensis>  PYTHON=<python 3, default python3>
#   bash setup/etrtx/make_windows_setup.sh        (Linux with NSIS, or Git Bash on Windows)
set -euo pipefail
: "${SRC:?}" "${ART:?}" "${ETLSRC:?}" "${DLSS:?}" "${VERSION:?}" "${OUT:?}"
MAKENSIS=${MAKENSIS:-makensis}
E=$SRC/setup/etrtx
MAN=${MANIFEST:-$E/etrtx_manifest.json}   # MANIFEST: another manifest, for the self-test only
# left out of the release (kept in git): the six blood sounds of unknown origin (baseq2/sound/blood/mk1-*; ET does not
# need them, the client then plays no Quake II blood sound), and the test maps' per-map settings (those maps are in no build)
NOT_RELEASED=(sound/blood/mk1-00332.mp3 sound/blood/mk1-00332.wav sound/blood/mk1-00333.mp3 sound/blood/mk1-00333.wav
              sound/blood/mk1-00334.mp3 sound/blood/mk1-00334.wav maps/et/capuzzo.cfg maps/et/stiglitz_b1.cfg)
W=$(mktemp -d); S=$W/stage
trap 'rm -rf "$W"' EXIT
REV=$(git -C "$SRC" rev-parse --short=8 HEAD 2>/dev/null || echo unknown)
crlf(){ sed 's/\r*$/\r/' "$1" > "$2"; }
winpath(){ if command -v cygpath >/dev/null 2>&1; then cygpath -w "$1"; else echo "$1"; fi; }
mkdir -p "$S"/{tools,licences,legacy_eg,etlengine/etlhome/omni-bot/et/user}

cp "$ART/q2rtx.exe" "$ART/q2rtxded.exe" "$S/"
cp -r "$ART/baseq2" "$S/baseq2"
for f in "${NOT_RELEASED[@]}"; do rm -f "$S/baseq2/$f"; done; rmdir "$S/baseq2/sound/blood" 2>/dev/null || true
cp "$ART/etlengine/etlengine.dll" "$S/etlengine/"
cp "$DLSS"/lib/Windows_x86_64/rel/nvngx_dlss.dll "$DLSS"/lib/Windows_x86_64/rel/nvngx_dlssd.dll \
   "$DLSS"/lib/Windows_x86_64/rel/nvngx_dlssg.dll "$S/"
crlf "$E/text/omni-bot.cfg" "$S/etlengine/etlhome/omni-bot/et/user/omni-bot.cfg"
for f in play.bat walk.bat play_online.bat; do crlf "$E/windows/$f" "$S/$f"; done
crlf "$E/windows/query_map.ps1" "$S/tools/query_map.ps1"
sed "s/@VERSION@/$VERSION/g; s/@REV@/$REV/g" "$E/text/README_windows.txt" | sed 's/\r*$/\r/' > "$S/README.txt"
crlf "$E/text/CREDITS.txt" "$S/CREDITS.txt"
crlf "$SRC/INSTALL.md" "$S/INSTALL.md"
crlf "$E/text/legacy_eg_README.txt" "$S/legacy_eg/README.txt"
cp "$MAN" "$S/etrtx_manifest.json"
L=$S/licences; mkdir -p "$L"/{q2rtx,etlegacy,enemy-territory,nvidia-dlss}
crlf "$E/text/licences_README.txt" "$L/README.txt"
cp "$ART/license.txt" "$ART/notice.txt" "$L/q2rtx/"
cp "$ETLSRC/COPYING.txt" "$L/etlegacy/"
cp "$ETLSRC/misc/wininstaller/EULA_Wolfenstein_Enemy_Territory.txt" "$L/enemy-territory/"
cp "$DLSS/LICENSE.txt" "$L/nvidia-dlss/LICENSE.txt"
printf 'ETL-RTX %s (ETL-Q2RTX-MOD %s), ET: Legacy engine v2.86.2, Windows x64, made %s. Data: fetched by the setup\r\n' \
  "$VERSION" "$REV" "$(date -u +%F)" > "$S/VERSION.txt"

bad=$(cd "$S" && find . \( -iname '*.pk3' -o -iname '*.pkz' -o -name etkey -o -name etl.db -o -name 'etconfig*.cfg' \
        -o -name '*.log' -o -path './baseq2/sound/blood/mk1-*' -o -iname '*capuzzo*' -o -iname '*italyfp3*' \
        -o -iname '*stiglitz*' -o -iname '*teuthonia*' \) ! -path ./baseq2/shaders.pkz -print)
[ -z "$bad" ] || { echo "REFUSED, would ship: $bad"; exit 1; }

${PYTHON:-python3} -I "$E/tools/manifest_export.py" "$MAN" nsh windows > "$W/etrtx_files.nsh"
mkdir -p "$OUT"
EXE=$OUT/ETL-RTX-$VERSION-windows-x64-setup.exe
"$MAKENSIS" -V2 "-DVERSION=$VERSION" "-DSTAGE=$(winpath "$S")" "-DFILESNSH=$(winpath "$W/etrtx_files.nsh")" \
  "-DOUTEXE=$(winpath "$EXE")" "$(winpath "$E/windows/etrtx_setup.nsi")"
echo "$EXE $(stat -c %s "$EXE") bytes"
