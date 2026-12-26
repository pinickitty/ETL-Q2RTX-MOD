Licences of the parts of ETL-RTX
================================

This download holds programs only. The installer (install.sh on Linux, the setup on Windows) fetches the data files
listed in etrtx_manifest.json from their own sources; each comes under the licence named here.

q2rtx / q2rtx.exe, the game module in baseq2/, baseq2/shaders.pkz, shader_vkpt, the configs in baseq2/, the launchers,
the installers
    GPL v2 or later: q2rtx/license.txt; third-party notices (Quake II, Q2PRO, Q2VKPT, Yamagi, FSR, ...): q2rtx/notice.txt.
    Source: https://github.com/pinickitty/ETL-Q2RTX-MOD at the commit in VERSION.txt.

etlengine/etlengine.so / etlengine.dll
    ET: Legacy 2.86.2's engine, built by this project (src/etl/etlengine.cmake) from ET: Legacy's tag v2.86.2:
    GPL v3, etlegacy/COPYING.txt; id Software's Wolfenstein: ET source parts also carry the additional terms their file
    headers name. Source: https://github.com/etlegacy/etlegacy (tag v2.86.2) + this project's src/etl/.
    q2rtx and etlengine are separate programs in separate files; they talk only through a plain-C interface
    (inc/etl/etlengine.h). The libraries ET: Legacy bundles into it keep their own licences (ET: Legacy's libs/).

NVIDIA DLSS runtime (libnvidia-ngx-*.so.* on Linux, nvngx_dlss*.dll on Windows)
    Redistributed with this application under the NVIDIA RTX SDKs licence: nvidia-dlss/LICENSE.txt. They are NVIDIA's
    property; only for use with this application; do not reverse engineer them.

Fetched by the installer (not in this download):

etmain/pak0.pk3, pak1.pk3, pak2.pk3
    Wolfenstein: Enemy Territory's data, id Software's, under ET's own licence
    (enemy-territory/EULA_Wolfenstein_Enemy_Territory.txt: free to play, not for sale). Copied from your own install,
    or downloaded on your PC from ET: Legacy's mirror https://mirror.etlegacy.com/etmain/, as ET: Legacy's own
    installer does.

baseq2/q2rtx_media.pkz, baseq2/blue_noise.pkz
    NVIDIA's Quake II RTX 1.7.0 media, unchanged, from NVIDIA's own release archive
    (https://github.com/NVIDIA/Q2RTX/releases/tag/v1.7.0), under the terms of NVIDIA's free Quake II RTX release
    (q2rtx/notice.txt).

legacy/legacy_v2.86.2.pk3, legacy/qagame.mp.x86_64.so / qagame_mp_x64.dll
    ET: Legacy 2.86.2's own mod, unchanged, from etlegacy.com's official package: GPL v3 (etlegacy/COPYING.txt).

etlengine/etlhome/omni-bot/
    Omni-Bot 0.93 as ET: Legacy 2.86.2's package ships it, unchanged: its README.txt (Omni-Bot's own terms).
    et/user/omni-bot.cfg in it is Omni-Bot's own default settings file (shipped so the first local game has bots).

etmain/q2rtx_et_2x.pkz, etmain/q2rtx_et_media.pkz, etmain/q2rtx_et_lights.pkz
    This project's packs: sharpened (2x) copies of pictures from ET and the maps, surface (normal/roughness) maps made
    from them, and map light lists. ET's pictures are used under the Enemy Territory licence, section 2 "Permitted New
    Creations" (enemy-territory/EULA_Wolfenstein_Enemy_Territory.txt): a free modification that operates only with
    Enemy Territory; not to be sold, rented or otherwise commercially used. The maps' pictures are their makers'.

etmain/*.pk3 (the 19 map packs)
    Each is its maker's file, unchanged, with its own readme inside the pack. Shipped free of charge, with credit
    (../CREDITS.txt); taken out at once if a maker objects.
