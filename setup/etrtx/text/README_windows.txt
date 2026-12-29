ETL-RTX @VERSION@ for Windows
=============================

Wolfenstein: Enemy Territory as ET: Legacy 2.86.2 plays it (its own engine, rules, bots and network code), drawn by the
Quake II RTX path tracer, with NVIDIA DLSS. Free of charge, not for sale.

The setup downloaded the game data from its official sources and checked every file (sha256): ET's pak0-2 (from your
ET install or ET: Legacy's mirror), NVIDIA's Quake II RTX 1.7.0 media (NVIDIA's GitHub release), ET: Legacy 2.86.2's
mod and Omni-Bot (etlegacy.com), the texture packs and 19 maps (the project's server). Run the setup again at any time:
it only fetches what is missing or damaged. Every source, licence and the manual way: INSTALL.md.

Needs: Windows 10 (1803 or newer) or 11, 64-bit; an NVIDIA RTX graphics card and a current driver (Vulkan comes with
the driver); about 5 GB of disk.

Start
-----
Start menu "ETL-RTX", or in this folder:
    play.bat                     etl_adlernest, 6 Omni-Bots
    play.bat pirates             another map
    walk.bat venice              no bots, no time limit: look around
    set BOTS=12 & play.bat etl_ice      more bots (BOTS=0: none)
    set FULLSCREEN=0 & set GEO=1920x1080 & play.bat     in a window
    set DLSS=2 & play.bat        DLSS Balanced (more speed); DLSS=3 Quality is the default
    play_online.bat 185.250.36.194:28001      join a server (here: the project's test server ETRTX TEST 1)

The very FIRST start takes about 5 to 15 minutes before the map appears, depending on your PC: NVIDIA's driver prepares
the path tracer's shaders for your card. The window stands still meanwhile. That is normal: let it run, do not close it.
Later starts are quick. After an update of this game or of the NVIDIA driver, the long wait can come once more.

Allow q2rtx.exe in the Windows firewall when asked (online play; ET's client uses UDP port 27985 here, set NETPORT=...
to change).

Your identity on servers is ET's key etlengine\etlhome\etmain\etkey (made on the first start). To keep the GUID of
your usual ET: Legacy, copy its etmain\etkey there before the first join.

Maps (play.bat <name>)
  ET's own (pak0): oasis, battery, goldrush, fueldump, radar, railgun
  ET: Legacy remakes: etl_adlernest, etl_base, etl_beach, etl_bergen, etl_braundorf, etl_frostbite, etl_ice,
    etl_sp_delivery, etl_supply, etl_warbell
  Community maps: bremen_final, caen2, erdenberg_ga, et_mor, et_village, pirates, raid_final, venice

Problems: see INSTALL.md ("Troubleshooting"). Game log: %LOCALAPPDATA%\ETL-RTX\baseq2\logs\ ;
ET's: etlengine\etlhome\legacy*\etconsole.log. Licences: licences\README.txt; makers: CREDITS.txt.
Source: https://github.com/pinickitty/ETL-Q2RTX-MOD (@REV@).
