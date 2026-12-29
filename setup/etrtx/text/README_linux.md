# ETL-RTX @VERSION@ for Linux: Wolfenstein: Enemy Territory, path traced

Enemy Territory as ET: Legacy 2.86.2 plays it (its own engine, rules, bots and network code), drawn by the Quake II RTX
path tracer, with NVIDIA DLSS. Free of charge, not for sale.

This download holds the programs only. **Run `./install.sh` once**: it fetches the game data (about 3.4 GB; NVIDIA's 1 GB
release archive is unpacked and then deleted) from the official sources, checks every file's sha256, and asks
before downloading. Every source, licence and the manual way: `INSTALL.md`.

## Needs

Linux x86_64 with glibc 2.38 or newer (Ubuntu 24.04, Debian 13, Fedora 39 or newer), the Vulkan loader (`libvulkan1`),
an NVIDIA RTX graphics card and its driver; `curl` or `wget`, `sha256sum`, `tar`; about 5 GB of free disk.

## Install and play

    ./install.sh                 # asks, downloads, checks (run again any time: fetches only what is missing)
    ./install.sh --et-dir ~/et   # take ET's pak0-2.pk3 from your own ET / ET: Legacy folder
    ./play.sh                    # etl_braundorf with 6 Omni-Bots
    ./play.sh pirates            # another map; BOTS=12 ./play.sh etl_supply; WALK=1 ./play.sh venice (no bots)
    ./play_online.sh 185.250.36.194:28001          # a server (here: the project's test server ETRTX TEST 1)

The very first start takes about 5 to 15 minutes before the map appears, depending on your PC: NVIDIA's driver prepares
the path tracer's shaders for your card. The screen stands still meanwhile. That is normal: let it run, do not close it.
Later starts are quick. After an update of this game or of the NVIDIA driver, the long wait can come once more.

Settings: `FULLSCREEN=0 GEO=1920x1080` for a window, `DLSS=2` (Balanced) for more speed, `REFLEX=1` for NVIDIA Reflex.
The path tracer's settings and shader cache go to `~/.local/share/etl-rtx`; ET's own settings, logs and your GUID
(`etlengine/etlhome/etmain/etkey`) stay in this folder. To keep the GUID of your usual ET: Legacy, copy its
`etmain/etkey` there before the first online game.

Maps (`./play.sh <name>`; * = Omni-Bot has navigation, bots play there):
ET's own `oasis`* `battery`* `goldrush`* `fueldump`* `radar`* `railgun`*; ET: Legacy remakes `etl_braundorf`*
`etl_sp_delivery`* `etl_supply`* `etl_warbell`* `etl_adlernest` `etl_base` `etl_beach` `etl_bergen` `etl_frostbite`
`etl_ice`; community maps `bremen_final`* `caen2`* `et_village`* `pirates`* `raid_final`* `venice`* `erdenberg_ga` `et_mor`.

Licences: `licences/README.txt`; makers: `CREDITS.txt`. Source: https://github.com/pinickitty/ETL-Q2RTX-MOD (@REV@).
