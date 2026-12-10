# Game data for the ET: Legacy build

This repository holds no game data. No `.pk3` file is committed (`.gitignore` has `*.pk3`),
including any that upstream may carry. Put the files below in `etmain/` next to the executable.

## ET: Legacy base packs: `pak0.pk3`, `pak1.pk3`, `pak2.pk3`

These are Wolfenstein: Enemy Territory's own data packs, which ET: Legacy installs.

- ET: Legacy on GitHub: https://github.com/etlegacy/etlegacy
- ET: Legacy home page and downloads: https://www.etlegacy.com/

Install ET: Legacy (2.86.2 is what this project targets) and copy `pak0.pk3`, `pak1.pk3` and `pak2.pk3`
from its `etmain` folder.

## HD textures: `z_hdet2.6.pk3` and `z_axis.pk3`

Splatterladder Wolf:ET HD Pack, Beta 2.6 (textures, weapon and uniform skins only; no game models).

- Download (zip): https://wolffiles.eu/files/sl-hdet26
- The zip `sl-hdet2.6.zip` holds `z_hdet2.6.pk3` (637 MB), `z_axis.pk3` (14 MB) and `READ-ME-INFO.txt`.

Put both `.pk3` files in `etmain/`. They replace the older `z_hdet.pk3`; don't keep both.

## The ET: Legacy maps

The ten `etl_*_v*.pk3` map packs are ET: Legacy's own remakes of the classic maps. Get them from ET: Legacy
(the links above) and put them in `etmain/` as well.
