#!/bin/bash
# play_online.sh <host:port> [map] [more q2rtx settings]: join an ET: Legacy 2.86.2 server running the eG mod (legacy_eg).
#   ./play_online.sh 203.0.113.5:27960
#   PASSWORD=secret ./play_online.sh 203.0.113.5:27960      a server with a join password
#   MOD=legacy ./play_online.sh host:port                    a server running ET: Legacy's own mod instead
# The server's current map is asked first (one getstatus packet; needs python3). If the server does not answer, give the
# map as the second argument. On the first join ET downloads the server's mod pack into etlengine/etlhome/<mod>/; the
# path tracer draws its models from there (fs_et_home_mod 1). Online, the picture settings are held at the release's
# values (fair play): the same for everyone.
# Your identity on servers is ET's key etlengine/etlhome/etmain/etkey (made on the first start). To keep the GUID of your
# usual ET: Legacy, copy its etmain/etkey there before the first join.
# Settings (environment): PASSWORD, MOD (legacy_eg), NETPORT (27985: ET's client port, not 27960 so it can run beside a
# normal ET: Legacy), FULLSCREEN, GEO, DLSS, LODB, REFLEX, ETLRTX_HOME as play.sh.
D=$(cd "$(dirname "$0")" && pwd)
SV=$1; [ -n "$SV" ] || { echo "usage: $0 <host:port> [map] [q2rtx settings]"; exit 2; }; shift
case "${1:-}" in ""|+*) FALLBACK=;; *) FALLBACK=$1; shift;; esac
H=${ETLRTX_HOME:-${XDG_DATA_HOME:-$HOME/.local/share}/etl-rtx}
# the data files (ET's pak0-2, NVIDIA's media, the packs and maps) are not in the download: install.sh fetches and
# checks them (it asks first). A quick look on every start; the full install only when something is missing.
"$D/install.sh" --check 2>/dev/null || "$D/install.sh" || { echo "data files are missing - run ./install.sh (INSTALL.md)."; exit 1; }
m=$(python3 -I -c '
import socket, sys, re
h, p = sys.argv[1].rsplit(":", 1); s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.settimeout(2)
try:
    s.sendto(b"\xff\xff\xff\xffgetstatus\n", (h, int(p))); d = s.recv(65536).decode("latin-1")
    m = re.search(r"\\mapname\\([^\\\n]*)", d); print(m.group(1) if m and re.fullmatch(r"[A-Za-z0-9_\-]+", m.group(1)) else "")
except Exception: print("")' "$SV" 2>/dev/null)
[ -n "$m" ] || m=$FALLBACK
[ -n "$m" ] || { echo "$SV did not answer and no map was given"; exit 1; }
PW=(); [ -n "${PASSWORD:-}" ] && PW=(+set etl_password "$PASSWORD")
G=(); [ -n "${GEO:-}" ] && G=(+set vid_geometry "$GEO+0+0")
mkdir -p "$H/shadercache"
export __GL_SHADER_DISK_CACHE=1 __GL_SHADER_DISK_CACHE_PATH="$H/shadercache" __GL_SHADER_DISK_CACHE_SKIP_CLEANUP=1
echo "joining $SV (map $m, mod ${MOD:-legacy_eg})"
cd "$D" || exit 1
exec ./q2rtx +set basedir "$D" +set homedir "$H" +set vid_fullscreen ${FULLSCREEN:-1} "${G[@]}" \
  +set pt_dlss ${DLSS:-3} +set pt_dlss_dldn 1 +set pt_texture_lod_bias ${LODB:--0.25} +set pt_reflex ${REFLEX:-0} \
  +set pt_init_fast 1 +set pt_image_cache 2048 +set pt_image_prefetch 1 +set cl_et_load_threads 8 +set pt_model_upload_shared 1 \
  +set pt_mesh_material_memo 1 +set pt_world_pvs_keep 1 +set cl_et_map_lights 1 \
  +set etl_game 1 +set etl_fs_game ${MOD:-legacy_eg} +set etl_connect "$SV" "${PW[@]}" +set fs_et_home_mod 1 \
  +set etl_net_port ${NETPORT:-27985} +set etl_script_after_game 1 +set etl_script "1 cg_atmosphericEffects 1" "$@" +map et/$m
