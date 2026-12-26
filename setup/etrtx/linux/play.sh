#!/bin/bash
# play.sh [map] [more q2rtx settings]: a local ET match with Omni-Bots, drawn by the path tracer.
#   ./play.sh                    etl_braundorf with 6 bots (the map list is in README.md)
#   ./play.sh pirates            another map (its .bsp name, without maps/ and .bsp)
#   BOTS=12 ./play.sh etl_supply more bots; BOTS=0 for none
#   WALK=1 ./play.sh venice      no bots and no time limit: look around a map in peace
# Settings (environment): BOTS, WALK, FULLSCREEN (1; 0 = window), GEO (window size, e.g. 1920x1080), DLSS (3 = Quality;
# 2 = Balanced; 0 = off), LODB (texture sharpness, -0.25), REFLEX (0; 1 = NVIDIA Reflex on), ETLRTX_HOME (settings folder).
# ET's own settings, logs and your ET GUID (etkey) are kept in etlengine/etlhome/ inside this folder; the path tracer's
# settings and shader cache in ETLRTX_HOME (default ~/.local/share/etl-rtx).
D=$(cd "$(dirname "$0")" && pwd)
m=${1:-etl_braundorf}; [ $# -gt 0 ] && shift
H=${ETLRTX_HOME:-${XDG_DATA_HOME:-$HOME/.local/share}/etl-rtx}
# the data files (ET's pak0-2, NVIDIA's media, the packs and maps) are not in the download: install.sh fetches and
# checks them (it asks first). A quick look on every start; the full install only when something is missing.
"$D/install.sh" --check 2>/dev/null || "$D/install.sh" || { echo "data files are missing - run ./install.sh (INSTALL.md)."; exit 1; }
mkdir -p "$H"
A="1 cg_atmosphericEffects 1"; B=${BOTS:-6}
[ "${WALK:-0}" = 1 ] && { B=0; A="$A|5 timelimit 0|70 timelimit 0|80 timelimit 0|130 timelimit 0|300 timelimit 0|800 timelimit 0"; }
G=(); [ -n "${GEO:-}" ] && G=(+set vid_geometry "$GEO+0+0")
export __GL_SHADER_DISK_CACHE=1 __GL_SHADER_DISK_CACHE_PATH="$H/shadercache" __GL_SHADER_DISK_CACHE_SKIP_CLEANUP=1
mkdir -p "$H/shadercache"; cd "$D" || exit 1
exec ./q2rtx +set basedir "$D" +set homedir "$H" +set vid_fullscreen ${FULLSCREEN:-1} "${G[@]}" \
  +set pt_dlss ${DLSS:-3} +set pt_dlss_dldn 1 +set pt_texture_lod_bias ${LODB:--0.25} +set pt_reflex ${REFLEX:-0} \
  +set pt_init_fast 1 +set pt_image_cache 2048 +set pt_image_prefetch 1 +set cl_et_load_threads 8 +set pt_model_upload_shared 1 \
  +set pt_mesh_material_memo 1 +set pt_world_pvs_keep 1 +set cl_et_map_lights 1 \
  +set etl_game 1 +set etl_fs_game legacy +set etl_bots $B +set etl_devmap 1 +set etl_script "$A" "$@" +map et/$m
