# Enemy Territory test harness

Tools used to tune and check the ET maps against stock ET: Legacy. Windows
(PowerShell) for the game runs, plain Python 3 (`python -I`) for reading map files.

## Folder layout they expect

The repo sits inside a work folder that also holds what is never committed:

    <work folder>\
      ETL-Q2RTX-MOD\        this repo (any name), with the build and etmain\
        tools\et\           these scripts
      evidence\             pictures, sheets, logs (ref\, ref_vN\, trial\, compare\)
      etl_ref\              a clean stock ET: Legacy install, own home folder
      DLSS\                 the DLSS SDK, for build_q2rtx_pdb.bat

## The main ones

| Script | Does |
|---|---|
| `run_levelshots.ps1` | runs `q2rtx.exe` on maps with the levelshots tool, stops it by PID |
| `trial_shots.ps1` | our pictures with settings changed, then side-by-side sheets |
| `etl_ref_shots.ps1` | stock ET: Legacy's pictures from the same cameras |
| `brightness.ps1` | ours / stock brightness per map |
| `img_diff.ps1` | which views changed between two runs, and where |
| `extra_shots.ps1`, `et_extra_cams.txt` | cameras 6 to 9 of each map |
| `reshoot_all.ps1` | all ten cameras on all 16 maps, stock then ours |
| `build_q2rtx_pdb.bat` | Release build with a .pdb, 4 compile jobs, one project at a time |
| `et_media_pack.py` | `classify <game folder> <out folder>`: what each surface of the maps and models is made of, and on what evidence; `build`: normal and roughness maps from ET's pictures, packed into `etmain/q2rtx_et_media.pkz` (Step 9; needs numpy and Pillow) |
| `et_tuned_materials.py` | `<etmain> baseq2/maps/et`: the hand-tuned materials of the maps played most (plan 11.6): polished floors, varnished wood, steel - `baseq2/maps/et/<map>.mat`, entries marked `tuned_shine 1` (offline only, `pt_q3_tuned_shine`) |
| `et_vision.py` | asks InvokeAI's LLaVA about the surfaces whose names say nothing, for `classify` (optional; needs Pillow) |
| `et_*.py`, `tga_look.py` | read-only map file checks (lights, sky, sun, lightmaps, entities) |

`etl_ref_shots.ps1` also needs `tools\et\limbo_menu_template.jpg`: a stock
screenshot with ET's team (limbo) menu open, which it uses to keep the shot
without the menu. It is ET's own art, so it is not committed (`*.jpg` is ignored):
copy yours in, or take one in stock ET: Legacy with the limbo menu up.

One game at a time, below-normal priority, a timeout on every run.
