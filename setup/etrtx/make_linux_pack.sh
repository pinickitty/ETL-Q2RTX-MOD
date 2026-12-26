#!/bin/bash
# make_linux_pack.sh: the Linux downloader package of ETL-RTX: ETL-RTX-<version>-linux-x86_64.tar.gz.
# Programs, launchers, licences and install.sh only; no data (install.sh fetches it, see etrtx_manifest.json).
#
#   SRC=<this repository, built: q2rtx, baseq2/gamex86_64.so, baseq2/shaders.pkz, baseq2/shader_vkpt>
#   ENGINE=<etlengine.so built with src/etl/etlengine.cmake>  ETLSRC=<ET: Legacy source at v2.86.2>
#   DLSS=<NVIDIA DLSS SDK (lib/Linux_x86_64/rel)>  VERSION=<name>  OUT=<folder for the .tar.gz>
#   STRIP=<strip command, default "strip --strip-debug">
#   bash setup/etrtx/make_linux_pack.sh
set -euo pipefail
: "${SRC:?}" "${ENGINE:?}" "${ETLSRC:?}" "${DLSS:?}" "${VERSION:?}" "${OUT:?}"
STRIP=${STRIP:-strip --strip-debug}
E=$SRC/setup/etrtx
MAN=${MANIFEST:-$E/etrtx_manifest.json}   # MANIFEST: another manifest, for the self-test only
NAME=ETL-RTX-$VERSION-linux-x86_64
# left out of the release (kept in git): the six blood sounds of unknown origin (baseq2/sound/blood/mk1-*; ET does not
# need them, the client then plays no Quake II blood sound), and the test maps' per-map settings (those maps are in no build)
NOT_RELEASED=(sound/blood/mk1-00332.mp3 sound/blood/mk1-00332.wav sound/blood/mk1-00333.mp3 sound/blood/mk1-00333.wav
              sound/blood/mk1-00334.mp3 sound/blood/mk1-00334.wav maps/et/capuzzo.cfg maps/et/stiglitz_b1.cfg)
W=$(mktemp -d); P=$W/$NAME
trap 'rm -rf "$W"' EXIT
REV=$(git -C "$SRC" rev-parse --short=8 HEAD 2>/dev/null || echo unknown)
mkdir -p "$P"/{baseq2,etmain,legacy,legacy_eg,etlengine/etlhome/omni-bot/et/user,licences}

# the program, its game module, shaders, NVIDIA's DLSS runtime (q2rtx looks for it beside itself)
cp "$SRC/q2rtx" "$P/"; $STRIP "$P/q2rtx"
cp -P "$DLSS"/lib/Linux_x86_64/rel/libnvidia-ngx-dlss.so.* "$DLSS"/lib/Linux_x86_64/rel/libnvidia-ngx-dlssd.so.* \
      "$DLSS"/lib/Linux_x86_64/rel/libnvidia-ngx-dlssg.so.* "$P/"
( cd "$SRC" && git ls-files -z baseq2 | xargs -0 cp --parents -t "$P" )
cp "$SRC/baseq2/gamex86_64.so" "$SRC/baseq2/shaders.pkz" "$P/baseq2/"; $STRIP "$P/baseq2/gamex86_64.so"
[ -d "$SRC/baseq2/shader_vkpt" ] && cp -r "$SRC/baseq2/shader_vkpt" "$P/baseq2/"
for f in "${NOT_RELEASED[@]}"; do rm -f "$P/baseq2/$f"; done; rmdir "$P/baseq2/sound/blood" 2>/dev/null || true
cp "$ENGINE" "$P/etlengine/etlengine.so"; $STRIP "$P/etlengine/etlengine.so"
# Omni-Bot's own default settings (ET: Legacy's package has none; without it the first local game had no bots)
cp "$E/text/omni-bot.cfg" "$P/etlengine/etlhome/omni-bot/et/user/omni-bot.cfg"

# the installer and its list (made from the manifest), launchers, texts
cp "$E/linux/install.sh" "$E/linux/play.sh" "$E/linux/play_online.sh" "$P/"; chmod 755 "$P"/*.sh
cp "$MAN" "$P/etrtx_manifest.json"
${PYTHON:-python3} -I "$E/tools/manifest_export.py" "$MAN" tsv linux > "$P/etrtx_files.tsv"
sed "s/@VERSION@/$VERSION/g; s/@REV@/$REV/g" "$E/text/README_linux.md" > "$P/README.md"
cp "$SRC/INSTALL.md" "$E/text/CREDITS.txt" "$P/"
cp "$E/text/legacy_eg_README.txt" "$P/legacy_eg/README.txt"
L=$P/licences; mkdir -p "$L"/{q2rtx,etlegacy,enemy-territory,nvidia-dlss}
cp "$E/text/licences_README.txt" "$L/README.txt"
cp "$SRC/license.txt" "$SRC/notice.txt" "$L/q2rtx/"
cp "$ETLSRC/COPYING.txt" "$L/etlegacy/"
cp "$ETLSRC/misc/wininstaller/EULA_Wolfenstein_Enemy_Territory.txt" "$L/enemy-territory/"
cp "$DLSS/LICENSE.txt" "$L/nvidia-dlss/LICENSE.txt"
printf 'ETL-RTX %s (ETL-Q2RTX-MOD %s), ET: Legacy engine v2.86.2, Linux x86_64, made %s. Data: ./install.sh\n' \
  "$VERSION" "$REV" "$(date -u +%F)" > "$P/VERSION.txt"

# nothing of the data may be in it: no pk3/pkz but the build's own shaders.pkz, no ET home files
bad=$(cd "$P" && find . \( -iname '*.pk3' -o -iname '*.pkz' -o -name etkey -o -name etl.db -o -name 'etconfig*.cfg' \
        -o -name '*.log' -o -path './baseq2/sound/blood/mk1-*' -o -iname '*capuzzo*' -o -iname '*italyfp3*' \
        -o -iname '*stiglitz*' -o -iname '*teuthonia*' \) ! -path ./baseq2/shaders.pkz -print)
[ -z "$bad" ] || { echo "REFUSED, would ship: $bad"; exit 1; }
( cd "$P" && find . -type f ! -name SHA256SUMS.txt -print0 | sort -z | xargs -0 sha256sum > SHA256SUMS.txt )
mkdir -p "$OUT"
tar -C "$W" --owner=0 --group=0 -czf "$OUT/$NAME.tar.gz" "$NAME"
echo "$OUT/$NAME.tar.gz $(stat -c %s "$OUT/$NAME.tar.gz") bytes, $(find "$P" -type f | wc -l) files"
