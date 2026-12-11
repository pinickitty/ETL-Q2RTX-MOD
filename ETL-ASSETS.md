# Game data for the ET: Legacy build

This repository holds no game data. No `.pk3` file is committed (`.gitignore` has `*.pk3`),
including any that upstream may carry. Put the files below in `etmain/` next to the executable.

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

## The ET: Legacy maps

The ten `etl_*_v*.pk3` map packs are ET: Legacy's own remakes of the classic maps. Get them from ET: Legacy
(the links above) and put them in `etmain/` as well.
