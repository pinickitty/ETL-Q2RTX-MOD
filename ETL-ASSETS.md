# Game data for the ET: Legacy build

This repository holds no game data, and neither does a package made with `setup/package_etl.py`. No
`.pk3` file is committed (`.gitignore` has `*.pk3`), including any that upstream may carry. Copy the files
below from your own ET: Legacy 2.86.2 install (or download them from where each section says) into the
folders named, next to `q2rtx.exe`:

```
q2rtx.exe
baseq2/pak0.pak ...              Quake II's own paks: optional, for Quake II itself; ET runs without them
etlengine/etlengine.dll          (this project's build of ET: Legacy's engine: in the package)
etlengine/etlhome/               (ET's own config, logs, downloads and keys; made on first run)
etlengine/etlhome/omni-bot/      Omni-Bot, for bots (below)
etmain/pak0.pk3 pak1.pk3 pak2.pk3, the etl_* map packs, z_et_4x_AI_UpScale.pk3
legacy/legacy_v2.86.2.pk3
legacy_eg/legacy_v2.86.2_eG_v1.0.7.1.pk3, legacy_eg/qagame_mp_x64.dll   (the eG mod, below)
```

Nothing is read from or written to an installed ET: Legacy's own folders while playing: copy the files once.

## ET: Legacy base packs: `pak0.pk3`, `pak1.pk3`, `pak2.pk3`

These are Wolfenstein: Enemy Territory's own data packs, which ET: Legacy installs.

- ET: Legacy on GitHub: https://github.com/etlegacy/etlegacy
- ET: Legacy home page and downloads: https://www.etlegacy.com/

Install ET: Legacy (2.86.2 is what this project targets) and copy `pak0.pk3`, `pak1.pk3` and `pak2.pk3`
from its `etmain` folder.

## ET: Legacy's own pack: `legacy_v2.86.2.pk3`, in `legacy/`

ET: Legacy runs every game with its own pack over `etmain`: its shaders, models, skins and fixed copies
of some of pak0's shader scripts. The stock game reads it from its `legacy` folder, and so does this
build: put it in a `legacy/` folder next to the executable (beside `etmain/`). It is searched above
`etmain`, as in ET: Legacy, and only while an Enemy Territory map is loaded.

Copy `legacy_v2.86.2.pk3` from the `legacy` folder of the ET: Legacy 2.86.2 install. Or build it from
ET: Legacy's source at tag `v2.86.2`: it is that tree's `etmain` folder zipped (plus the game's DLLs,
which this build does not use).

## HD textures: `z_et_4x_AI_UpScale.pk3`

Wolfenstein: ET 4x AI Upscale: the game's own textures, model skins and sprites upscaled four times
(981 pictures, 1.4 GB; pictures only, no shaders or models).

- Download: https://www.moddb.com/mods/wolfenstein-et-4xai-upscale/downloads/wolfenstein-et-4x-ai-upscale

Put `z_et_4x_AI_UpScale.pk3` in `etmain/`, for stock ET: Legacy too when comparing pictures with it.
It replaces the Splatterladder HD Pack (`z_hdet.pk3`, `z_hdet2.6.pk3`, `z_axis.pk3`), which this project
used until 2026-12-10. Don't keep them alongside it: packs load in alphabetical order, so
`z_hdet2.6.pk3` would cover nearly all of it.

## Surface detail: `q2rtx_et_media.pkz` (you make it; optional)

Normal and roughness maps for ET's surfaces, made on your own PC from your own copy of the art:

    python tools/et/et_media_pack.py classify . <a work folder>
    python tools/et/et_media_pack.py build . <the same folder>

It goes into `etmain/` above the pk3s, which stay as they are; ET itself does not read it, so a pure server does
not mind. Delete the file to be without it. It is made from ET's art: not to be passed on. Not yet seen in the game.

Mappers can say what their own surfaces are made of (metal, glass, gloss, lamps, their own normal maps) with
`q3map_rtx_` lines in their shaders, which stock ET and q3map2 skip: see `docs/MAPPING-RTX.md`.

## The ET: Legacy maps

The ten `etl_*_v*.pk3` map packs are ET: Legacy's own remakes of the classic maps. Get them from ET: Legacy
(the links above) and put them in `etmain/` as well.

## The game's mod: eG (`legacy_eg/`)

The game is played with a mod, as on any ET: Legacy server. This port was built and tested with
**eG v1.0.7.1** (`etl_fs_game legacy_eg`, the default), an ET: Legacy 2.86.2 mod. It needs two files in
`legacy_eg/`: its pack `legacy_v2.86.2_eG_v1.0.7.1.pk3` (the client game and menus, which ET extracts
into `etlengine/etlhome/legacy_eg/`) and `qagame_mp_x64.dll`, the server game a local game runs. They come
from eG's release package, which is not published yet. Joining an eG server needs only its pack, and ET
downloads that from the server.

ET: Legacy's own mod should work too, with `+set etl_fs_game legacy`. It needs `legacy/qagame_mp_x64.dll`
from the ET: Legacy 2.86.2 install beside `legacy_v2.86.2.pk3` (`legacy/qagame.mp.x86_64.so` on Linux). It
has been run with bots by the headless test host on Linux, not yet played in the game.

## Bots: Omni-Bot (`etlengine/etlhome/omni-bot/`)

ET: Legacy installs Omni-Bot 0.93 in its `legacy/omni-bot` folder. Copy that whole folder to
`etlengine/etlhome/omni-bot` (`omnibot_et_x64.dll` must end up in `etlengine/etlhome/omni-bot/`). Its maps'
navigation files are in `et/nav`; a map without one has no bots. `etl_bots N` writes the bot count
into `et/user/omni-bot.cfg` there before each game, and changes nothing else in it.

## Licences

| What | Licence | In this repository / a package |
|---|---|---|
| q2rtx.exe and the rest of this project | GPL v2 or later (`license.txt`) | yes |
| `etlengine.dll`: ET: Legacy 2.86.2's engine, built by `src/etl/etlengine.cmake` | GPL v3 (ET: Legacy's `COPYING.txt`, shipped as `licenses/etlegacy/COPYING.txt`); id Software's Wolfenstein: ET source is also under the additional terms its file headers name | the DLL in a package; its source is ET: Legacy's (https://github.com/etlegacy/etlegacy, tag `v2.86.2`) plus this repository's `src/etl/` |
| ET's data (`pak0-2.pk3`) | id Software's, not redistributable | no |
| ET: Legacy's pack, the `etl_*` maps, eG, Omni-Bot | each under its own terms | no |
| 4x AI Upscale textures | its authors' (ModDB page above) | no |

q2rtx.exe and `etlengine.dll` are separate programs in separate files. They talk only through the plain-C
interface in `inc/etl/etlengine.h`, and no ET: Legacy code is compiled into q2rtx.exe.
