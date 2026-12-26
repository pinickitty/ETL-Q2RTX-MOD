#!/bin/bash
# install.sh: fetches and checks every data file ETL-RTX needs, into this folder (Linux x86_64).
#
# The download you unpacked holds the programs only. The game data (about 3.6 GB) comes from its own sources, listed
# in etrtx_manifest.json (with sizes, sha256, licences and credits) and in INSTALL.md:
#   - Wolfenstein: Enemy Territory's pak0-2.pk3: copied from an ET / ET: Legacy install on this PC, else from
#     ET: Legacy's mirror https://mirror.etlegacy.com/etmain/
#   - NVIDIA's Quake II RTX 1.7.0 media (q2rtx_media.pkz, blue_noise.pkz): from NVIDIA's own release archive on GitHub
#     (1.0 GB download; only those two files are kept)
#   - ET: Legacy 2.86.2's own mod and Omni-Bot: from etlegacy.com's official Linux package (92 MB)
#   - this project's texture/light packs and the 19 maps: from the project's server 185.250.36.194
# Every file is checked against its sha256 before it is used; nothing is downloaded before you say yes.
#
#   ./install.sh               look what is missing, ask, download, check (run it again any time: it only fetches what
#                              is missing or damaged, and resumes downloads where the server allows)
#   ./install.sh --yes         do not ask (also ETRTX_YES=1)
#   ./install.sh --check       quick look only (sizes), no download, no questions; exit 0 = complete
#   ./install.sh --verify      check every file's sha256 now, no download; exit 0 = complete
#   ./install.sh --local DIR   use files you downloaded yourself (by hand, see INSTALL.md): any data file, archive
#                              or omni-bot folder in DIR is used if its sha256 is right (also ETRTX_LOCAL=DIR)
#   ./install.sh --et-dir DIR  your Wolfenstein: ET / ET: Legacy folder, for pak0-2 (also ET_DIR=DIR)
#   ./install.sh --keep        keep the downloaded archives in downloads/ (default: deleted when done)
set -u
D=$(cd "$(dirname "$0")" && pwd)
LIST=${ETRTX_FILES:-$D/etrtx_files.tsv}            # ETRTX_FILES: another list, for tests only
STAMP=$D/.etrtx_verified
DL=$D/downloads
YES=${ETRTX_YES:-}; MODE=install; LOCAL=${ETRTX_LOCAL:-}; KEEP=0; ETD=${ET_DIR:-}
while [ $# -gt 0 ]; do
  case $1 in
    --yes|-y) YES=1;; --check) MODE=check;; --verify) MODE=verify;; --keep) KEEP=1;;
    --local) LOCAL=${2:-}; shift;; --et-dir) ETD=${2:-}; shift;;
    -h|--help) sed -n '2,25p' "$0"; exit 0;;
    *) echo "install.sh: unknown option $1 (see --help)" >&2; exit 2;;
  esac; shift
done
say(){ echo "install.sh: $*" >&2; }
[ -f "$LIST" ] || { say "missing $LIST"; exit 2; }
command -v sha256sum >/dev/null || { say "sha256sum is needed (coreutils)"; exit 2; }
sizeof(){ stat -Lc %s "$1" 2>/dev/null || echo -1; }
mtimeof(){ stat -Lc %Y "$1" 2>/dev/null || echo 0; }
shaof(){ sha256sum "$1" 2>/dev/null | cut -d' ' -f1; }
mb(){ echo $(( ($1 + 524287) / 1048576 )); }

# --- the list ---------------------------------------------------------------------------------------------------
declare -A A_FILE A_SIZE A_SHA A_RES A_URLS
F_PATH=(); F_SIZE=(); F_SHA=(); F_ET=(); F_ARC=(); F_MEM=(); F_URLS=()
T_PATH=(); T_ARC=(); T_MEM=(); T_N=(); T_CF=(); T_CS=()
while IFS=$'\t' read -r k a b c d e f g; do
  case $k in
    A) A_FILE[$a]=$b; A_SIZE[$a]=$c; A_SHA[$a]=$d; A_RES[$a]=$e; A_URLS[$a]=$f;;
    F) F_PATH+=("$a"); F_SIZE+=("$b"); F_SHA+=("$c"); F_ET+=("$d"); F_ARC+=("$e"); F_MEM+=("$f"); F_URLS+=("$g");;
    T) T_PATH+=("$a"); T_ARC+=("$b"); T_MEM+=("$c"); T_N+=("$d"); T_CF+=("$e"); T_CS+=("$f");;
  esac
done < <(grep -v '^#' "$LIST")

# a file is good: right size and (sha256 right, or verified before with this size and time and nothing changed since)
stamped(){ [ -f "$STAMP" ] && grep -qxF "$1	$2	$(mtimeof "$D/$1")	$3" "$STAMP"; }
stamp(){ local p=$1; { [ -f "$STAMP" ] && awk -F'\t' -v p="$p" '$1 != p' "$STAMP"; printf '%s\t%s\t%s\t%s\n' "$p" "$2" "$(mtimeof "$D/$p")" "$3"; } > "$STAMP.new"; mv -f "$STAMP.new" "$STAMP"; }
good(){ # path size sha
  [ "$(sizeof "$D/$1")" = "$2" ] || return 1
  [ $MODE = check ] && return 0
  [ $MODE = install ] && stamped "$1" "$2" "$3" && return 0
  [ "$(shaof "$D/$1")" = "$3" ] || { say "$1 is damaged or not the right file (sha256 differs)"; return 1; }
  stamp "$1" "$2" "$3"
}
tree_good(){ # i
  local p=${T_PATH[$1]}
  [ -d "$D/$p" ] || return 1
  [ "$(find "$D/$p" -type f | wc -l)" -ge "${T_N[$1]}" ] || return 1
  [ $MODE = check ] && return 0
  [ "$(shaof "$D/$p/${T_CF[$1]}")" = "${T_CS[$1]}" ]
}
# put src (checked) at path: copy to .part, then move
place(){ # src path sha
  mkdir -p "$(dirname "$D/$2")" && cp -f "$1" "$D/$2.part" || return 1
  [ "$(shaof "$D/$2.part")" = "$3" ] || { rm -f "$D/$2.part"; return 1; }
  mv -f "$D/$2.part" "$D/$2" && stamp "$2" "$(sizeof "$D/$2")" "$3"
}

# --- what is there --------------------------------------------------------------------------------------------
missing=()        # file indexes still missing
for i in "${!F_PATH[@]}"; do good "${F_PATH[$i]}" "${F_SIZE[$i]}" "${F_SHA[$i]}" || missing+=($i); done
tmissing=()
for i in "${!T_PATH[@]}"; do tree_good $i || tmissing+=($i); done
if [ $MODE != install ]; then
  if [ ${#missing[@]} -eq 0 ] && [ ${#tmissing[@]} -eq 0 ]; then
    [ $MODE = verify ] && say "all ${#F_PATH[@]} data files and ${#T_PATH[@]} folder(s) are present and correct."
    exit 0
  fi
  for i in "${missing[@]}"; do say "missing or wrong: ${F_PATH[$i]}"; done
  for i in "${tmissing[@]}"; do say "missing or incomplete: ${T_PATH[$i]}/"; done
  say "run ./install.sh to fetch them (it asks first)."
  exit 1
fi
if [ ${#missing[@]} -eq 0 ] && [ ${#tmissing[@]} -eq 0 ]; then say "all data files are present and correct."; exit 0; fi
mkdir -p "$D/etmain"

# 1. files you downloaded yourself (--local), 2. ET's paks from an ET / ET: Legacy install on this PC
etcands=()
[ -n "$ETD" ] && etcands+=("$ETD/etmain" "$ETD")
etcands+=(/usr/local/games/enemy-territory/etmain /usr/games/enemy-territory/etmain /opt/enemy-territory/etmain
          "$HOME/.etwolf/etmain" "$HOME/.etlegacy/etmain" "$HOME/etlegacy/etmain" /usr/local/games/etlegacy/etmain
          /usr/lib/etlegacy/etmain /usr/share/etlegacy/etmain /opt/etlegacy/etmain
          "$HOME/.var/app/com.etlegacy.ETLegacy/.etlegacy/etmain")
left=()
for i in "${missing[@]}"; do
  p=${F_PATH[$i]}; n=$(basename "$p"); got=
  srcs=(); [ -n "$LOCAL" ] && srcs+=("$LOCAL/$n" "$LOCAL/$p")
  [ "${F_ET[$i]}" = 1 ] && for c in "${etcands[@]}"; do srcs+=("$c/$n"); done
  for s in "${srcs[@]}"; do
    [ -f "$s" ] && [ "$(sizeof "$s")" = "${F_SIZE[$i]}" ] || continue
    [ "$(realpath "$s")" = "$(realpath -m "$D/$p")" ] && continue
    if place "$s" "$p" "${F_SHA[$i]}"; then say "$p: copied from $s"; got=1; break; fi
    say "$s is not the right file (sha256 differs), not used"
  done
  [ -n "$got" ] || left+=($i)
done
tleft=()
for i in "${tmissing[@]}"; do
  p=${T_PATH[$i]}; s=${LOCAL:+$LOCAL/$(basename "$p")}
  if [ -n "$s" ] && [ -f "$s/${T_CF[$i]}" ] && [ "$(shaof "$s/${T_CF[$i]}")" = "${T_CS[$i]}" ] && \
     [ "$(find "$s" -type f | wc -l)" -ge "${T_N[$i]}" ]; then
    mkdir -p "$D/$p" && cp -a "$s/." "$D/$p/" && { say "$p/: copied from $s"; continue; }
  fi
  tleft+=($i)
done

# what has to be downloaded: plain files, and the archives that hold the missing members / folders
declare -A NEEDARC
dfiles=()
for i in "${left[@]}"; do if [ "${F_ARC[$i]}" != - ]; then NEEDARC[${F_ARC[$i]}]=1; else dfiles+=($i); fi; done
for i in "${tleft[@]}"; do NEEDARC[${T_ARC[$i]}]=1; done
# archives already here (downloads/ from an earlier run, or --local)
arcpath=()
declare -A ARCAT
for a in "${!NEEDARC[@]}"; do
  for s in "$DL/${A_FILE[$a]}" ${LOCAL:+"$LOCAL/${A_FILE[$a]}"}; do
    [ -f "$s" ] && [ "$(sizeof "$s")" = "${A_SIZE[$a]}" ] && [ "$(shaof "$s")" = "${A_SHA[$a]}" ] && { ARCAT[$a]=$s; break; }
  done
done
dl_n=0; dl_b=0; lines=
for i in "${dfiles[@]}"; do
  u=${F_URLS[$i]%% *}; h=${u#*://}; h=${h%%/*}
  lines+=$(printf '\n   %-34s %6s MB  from %s' "${F_PATH[$i]}" "$(mb ${F_SIZE[$i]})" "$h"); dl_n=$((dl_n+1)); dl_b=$((dl_b+F_SIZE[$i]))
done
for a in "${!NEEDARC[@]}"; do
  [ -n "${ARCAT[$a]:-}" ] && continue
  u=${A_URLS[$a]%% *}; h=${u#*://}; h=${h%%/*}
  lines+=$(printf '\n   %-34s %6s MB  from %s (archive; only the files needed are kept)' "${A_FILE[$a]}" "$(mb ${A_SIZE[$a]})" "$h")
  dl_n=$((dl_n+1)); dl_b=$((dl_b+A_SIZE[$a]))
done

if [ $dl_n -gt 0 ]; then
  cat >&2 <<EOF

ETL-RTX needs $dl_n download(s), $(mb $dl_b) MB in all, into $D:$lines

Each file is checked against the sha256 in etrtx_manifest.json. Sources and licences: INSTALL.md and
licences/README.txt. ET's pak0-2 are id Software's (ET's licence: free to play, not for sale); to copy them from your
own ET install instead: ./install.sh --et-dir /path/to/et
EOF
  free=$(df -Pk "$D" | awk 'NR==2{print $4}')
  [ -n "$free" ] && [ $((free * 1024)) -lt $((dl_b + 1073741824)) ] && say "warning: only $(mb $((free*1024))) MB free here"
  ans=$YES
  if [ -z "$ans" ]; then
    if [ -t 0 ]; then read -r -p "Download now? [y/N] " ans; else ans=n; say "no terminal to ask: run ./install.sh in a terminal, or ./install.sh --yes"; fi
  fi
  case "$ans" in y|Y|yes|YES|1) ;; *) say "nothing downloaded."; exit 1;; esac
fi
mkdir -p "$DL" || exit 1

if command -v curl >/dev/null 2>&1; then GET=curl; elif command -v wget >/dev/null 2>&1; then GET=wget
else [ $dl_n -gt 0 ] && { say "neither curl nor wget is installed: install one, or download by hand (INSTALL.md) and use --local"; exit 1; }; fi
# fetch url -> out, resuming a .part when the server allows ranges (resume=1); retries
fetch(){ # url out resume
  local url=$1 out=$2 res=$3 rc
  [ "$res" = 1 ] || rm -f "$out"
  for try in 1 2 3; do
    if [ $GET = curl ]; then
      c=(curl -fL --retry 5 --retry-delay 5 --connect-timeout 20 -A etrtx-installer --progress-bar -o "$out")
      [ "$res" = 1 ] && [ -s "$out" ] && c+=(-C -)
      "${c[@]}" "$url"; rc=$?
      [ $rc = 33 ] && { rm -f "$out"; res=0; continue; }          # no ranges after all: start again
      [ $rc = 22 ] && { say "the server refused it (HTTP error)"; return 1; }   # 4xx/5xx after curl's own retries
    else
      c=(wget -q --show-progress --tries=5 --timeout=20 -U etrtx-installer -O "$out")
      [ "$res" = 1 ] && c=(wget -c -q --show-progress --tries=5 --timeout=20 -U etrtx-installer -O "$out")
      "${c[@]}" "$url"; rc=$?
    fi
    [ $rc = 0 ] && return 0
    say "download failed (rc $rc), try $try of 3"; [ "$res" = 1 ] || rm -f "$out"; sleep 3
  done
  return 1
}
# download to downloads/<name>.part and check: size, sha256; then rename
get(){ # name size sha resume urls...
  local n=$1 sz=$2 sh=$3 res=$4; shift 4
  for url in "$@"; do
    say "downloading $n ($(mb $sz) MB) from $url"
    fetch "$url" "$DL/$n.part" "$res" || continue
    [ "$(sizeof "$DL/$n.part")" = "$sz" ] && [ "$(shaof "$DL/$n.part")" = "$sh" ] && { mv -f "$DL/$n.part" "$DL/$n"; return 0; }
    say "$n: wrong size or sha256 after download, not used"; rm -f "$DL/$n.part"
  done
  return 1
}

bad=()
for i in "${dfiles[@]}"; do
  p=${F_PATH[$i]}; n=$(basename "$p")
  # shellcheck disable=SC2086
  if get "$n" "${F_SIZE[$i]}" "${F_SHA[$i]}" 1 ${F_URLS[$i]}; then
    mkdir -p "$(dirname "$D/$p")"; mv -f "$DL/$n" "$D/$p"; stamp "$p" "${F_SIZE[$i]}" "${F_SHA[$i]}"; say "$p OK"
  else bad+=("$p"); fi
done
for a in "${!NEEDARC[@]}"; do
  if [ -z "${ARCAT[$a]:-}" ]; then
    # shellcheck disable=SC2086
    get "${A_FILE[$a]}" "${A_SIZE[$a]}" "${A_SHA[$a]}" "${A_RES[$a]}" ${A_URLS[$a]} && ARCAT[$a]=$DL/${A_FILE[$a]}
  fi
  arc=${ARCAT[$a]:-}
  if [ -z "$arc" ]; then
    for i in "${left[@]}"; do [ "${F_ARC[$i]}" = "$a" ] && bad+=("${F_PATH[$i]}"); done
    for i in "${tleft[@]}"; do [ "${T_ARC[$i]}" = "$a" ] && bad+=("${T_PATH[$i]}/"); done
    continue
  fi
  say "unpacking from ${A_FILE[$a]}"
  X=$(mktemp -d "$DL/x.XXXXXX")
  mems=()
  for i in "${left[@]}"; do [ "${F_ARC[$i]}" = "$a" ] && mems+=("${F_MEM[$i]}"); done
  for i in "${tleft[@]}"; do [ "${T_ARC[$i]}" = "$a" ] && mems+=("${T_MEM[$i]}"); done
  case $arc in
    *.zip) if command -v unzip >/dev/null; then       # a member is a file or a folder: both patterns; 11 = one did not match
             pats=(); for m in "${mems[@]}"; do pats+=("$m" "$m/*"); done
             unzip -q -o "$arc" "${pats[@]}" -d "$X"; rc=$?; [ $rc = 0 ] || [ $rc = 11 ]
           else bsdtar -xf "$arc" -C "$X" "${mems[@]}"; fi;;
    *) tar -xzf "$arc" -C "$X" "${mems[@]}";;
  esac || say "could not unpack ${A_FILE[$a]}"
  for i in "${left[@]}"; do
    [ "${F_ARC[$i]}" = "$a" ] || continue
    p=${F_PATH[$i]}; s=$X/${F_MEM[$i]}
    if [ -f "$s" ] && [ "$(shaof "$s")" = "${F_SHA[$i]}" ]; then
      mkdir -p "$(dirname "$D/$p")"; mv -f "$s" "$D/$p"; stamp "$p" "${F_SIZE[$i]}" "${F_SHA[$i]}"; say "$p OK"
    else say "$p: not in the archive, or its sha256 differs"; bad+=("$p"); fi
  done
  for i in "${tleft[@]}"; do
    [ "${T_ARC[$i]}" = "$a" ] || continue
    p=${T_PATH[$i]}; s=$X/${T_MEM[$i]}
    if [ -f "$s/${T_CF[$i]}" ] && [ "$(shaof "$s/${T_CF[$i]}")" = "${T_CS[$i]}" ]; then
      mkdir -p "$D/$p"; cp -a "$s/." "$D/$p/"; say "$p/ OK ($(find "$s" -type f | wc -l) files)"     # keeps your own files there
    else say "$p/: not in the archive as expected"; bad+=("$p/"); fi
  done
  rm -rf "$X"
  [ $KEEP = 1 ] || [ "$arc" != "$DL/${A_FILE[$a]}" ] || rm -f "$arc"
done
rmdir "$DL" 2>/dev/null

if [ ${#bad[@]} -gt 0 ]; then
  say "NOT complete, still missing: ${bad[*]}"
  say "run ./install.sh again later (it resumes), or download these by hand (INSTALL.md) and use --local DIR."
  exit 1
fi
say "all data files are in place and checked. Start the game with ./play.sh (README.md)."
exit 0
