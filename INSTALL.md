# Installing ETL-RTX (Wolfenstein: Enemy Territory, path traced)

ETL-RTX plays Wolfenstein: Enemy Territory as ET: Legacy 2.86.2 does (its own engine, rules, bots and network code)
and draws it with the Quake II RTX path tracer and NVIDIA DLSS. It is free of charge and not for sale.

The downloads on this repository's [Releases](https://github.com/pinickitty/ETL-Q2RTX-MOD/releases) page (tags
`etrtx-v*`) hold **programs only**. No game data is on GitHub, neither in git nor in a release. The installers
download every data file from its own source, which is listed below and in
[`setup/etrtx/etrtx_manifest.json`](setup/etrtx/etrtx_manifest.json) (size, sha256, licence and credit of each file),
and they check each file's sha256 before using it.

## What you need

- An **NVIDIA RTX** graphics card (RTX 20 series or newer) and a current NVIDIA driver. There is no fallback for
  other cards. The project was tested on an RTX 4090 with driver 580.
- **Vulkan**: the NVIDIA driver brings it on Windows. On Linux you also need the Vulkan loader, `libvulkan.so.1`
  (package `libvulkan1` on Debian and Ubuntu, `vulkan-loader` on Fedora and Arch).
- **Windows 10 (1803 or newer) or 11, 64-bit.** The setup uses Windows' own `curl.exe` and `tar.exe`.
- Or **Linux x86_64 with glibc 2.38 or newer** (Ubuntu 24.04, Debian 13, Fedora 39 or newer), with `curl` or
  `wget`, `sha256sum` and `tar`.
- About **5 GB of free disk**: 3.4 GB of data, plus NVIDIA's 1 GB archive while it is unpacked, plus the shader cache.
- Internet for the first install. Downloads: about 3.4 GB in all, or 3.1 GB if ET's pak0-2 come from your own ET
  install. The project's server (185.250.36.194) sends at most about 1.6 MB/s per download, so allow half an hour
  or more.

## Windows

1. Download `ETL-RTX-<version>-windows-x64-setup.exe` from the release page. Check it against `SHA256SUMS.txt` if
   you like: `certutil -hashfile ETL-RTX-<version>-windows-x64-setup.exe SHA256`.
2. Run it. Choose a folder you can write to (the default is `C:\Games\ETL-RTX`, **not** Program Files), because ET
   keeps its settings and your GUID inside the folder.
3. The setup installs the programs, then fetches the data. It shows each file and how many MB have arrived so far:
   - ET's `pak0-2.pk3`: copied from your Wolfenstein: ET or ET: Legacy install if the registry names one (as
     ET: Legacy's own installer looks), otherwise downloaded from ET: Legacy's mirror;
   - NVIDIA's `q2rtx_media.pkz` and `blue_noise.pkz`: it downloads NVIDIA's own Quake II RTX 1.7.0 release archive,
     takes out those two files and deletes the archive;
   - ET: Legacy 2.86.2's own mod and Omni-Bot: from etlegacy.com's official Windows package;
   - the project's three packs and the 19 maps: from the project's server.

   A file that is already there and correct is skipped. Run the setup again at any time to repair or finish an
   install. Downloads resume where the server allows it.
4. Start **ETL-RTX - play (6 bots)** from the Start menu, or run `play.bat` in the folder.

Setup options (for example `setup.exe /S /D=D:\Games\ETL-RTX`):

| Option | What it does |
|---|---|
| `/S` | silent install (no questions; a failed download is skipped and reported) |
| `/D=<folder>` | the install folder (must come last, without quotes) |
| `/LOCAL=<folder>` | use data files, archives or an `omni-bot` folder that you downloaded yourself (see "Manual install"); each is checked by sha256 |
| `/ETDIR=<folder>` | your Wolfenstein: ET / ET: Legacy folder, for pak0-2 |
| `/KEEP` | keep the downloaded archives in `<install>\downloads` |
| `/NODATA` | programs only |

## Linux

1. Download `ETL-RTX-<version>-linux-x86_64.tar.gz` and unpack it somewhere you can write:
   `tar xzf ETL-RTX-<version>-linux-x86_64.tar.gz && cd ETL-RTX-<version>-linux-x86_64`
2. Run `./install.sh`. It lists what it will download (size and server), **asks first**, then downloads, checks and
   unpacks. Run it again at any time: it only fetches what is missing or damaged, and it resumes partial downloads.
   - `./install.sh --et-dir /path/to/et` takes ET's pak0-2 from your own ET or ET: Legacy folder. Common places
     (`~/.etlegacy`, `/usr/local/games/enemy-territory`, flatpak, ...) are searched without this option.
   - `./install.sh --local DIR` uses files you downloaded by hand.
   - `./install.sh --yes` does not ask. `./install.sh --verify` checks every file's sha256.
     `./install.sh --check` is a quick size check (`play.sh` runs it on every start).
3. Play: `./play.sh` (etl_braundorf with 6 bots), `./play.sh pirates`, `BOTS=12 ./play.sh etl_supply`, and
   `WALK=1 ./play.sh venice` for no bots.

## Where every file comes from

Paths are relative to the install folder. The sizes, the sha256 of every file and the archive member names are in
the manifest.

| File(s) | Size | Source | Licence / credit |
|---|---|---|---|
| `etmain/pak0.pk3`, `pak1.pk3`, `pak2.pk3` | 218 MB | your own ET / ET: Legacy install, or ET: Legacy's mirror [mirror.etlegacy.com/etmain/](https://mirror.etlegacy.com/etmain/) (MD5 as ET: Legacy's installer checks it) | id Software / Splash Damage, under the Wolfenstein: ET licence (free to play, not for sale) |
| `baseq2/q2rtx_media.pkz`, `baseq2/blue_noise.pkz` | 1.0 GB | members `q2rtx/baseq2/...` of NVIDIA's [`q2rtx-1.7.0-linux.tar.gz`](https://github.com/NVIDIA/Q2RTX/releases/tag/v1.7.0) (1.04 GB, used on Windows too); they are byte-identical to the files this project was made with | NVIDIA, unchanged; NVIDIA's free Quake II RTX release terms (`notice.txt`) |
| `legacy/legacy_v2.86.2.pk3`, `legacy/qagame.mp.x86_64.so` (Linux) / `legacy/qagame_mp_x64.dll` (Windows) | 45 MB / 37 MB | ET: Legacy 2.86.2's official package from [etlegacy.com/download](https://www.etlegacy.com/download): `etlegacy-v2.86.2-x86_64.tar.gz` (Linux) or `etlegacy-v2.86.2-x64.zip` (Windows), checked against the MD5 and SHA-256 published there | ET: Legacy team, GPL v3 |
| `etlengine/etlhome/omni-bot/` | 78 MB, 3192 files | the `legacy/omni-bot` folder of the same ET: Legacy package | Omni-Bot team (Omni-Bot 0.93), its own terms (`README.txt` in the folder) |
| `etmain/q2rtx_et_media.pkz`, `q2rtx_et_2x.pkz`, `q2rtx_et_lights.pkz` | 1.5 GB | the project's server `http://185.250.36.194/etrtx/<file>` | this project: sharpened copies of ET's and the maps' pictures, surface maps and light lists. ET's pictures are used under the ET licence, section 2 "Permitted New Creations" (free, for use only with ET) |
| `etmain/<map>.pk3`, 19 map packs | 0.5 GB | the project's server `http://185.250.36.194/etrtx/<file>` | each is its maker's file, unchanged, with its readme inside; see "Credits" |

The programs come from this repository: `q2rtx` (GPL v2), its game module and shaders, and `etlengine`, which is
ET: Legacy 2.86.2's engine built from ET: Legacy's tag v2.86.2 with `src/etl/etlengine.cmake` (GPL v3). The NVIDIA
DLSS runtime is redistributed under the NVIDIA RTX SDKs licence. Which licence covers which file:
`licences/README.txt` in the download.

Not in any build: the test maps capuzzo, italyfp3, stiglitz and teuthonia, and nothing made only for them: no
map file, light list or per-map settings file of theirs, and none of the sharpened pictures or surface maps made
from their own pictures. A picture they share with the 19 maps here or with ET itself stays in the packs.

## Manual install (without the installer)

1. Unpack the Linux `.tar.gz`, or run the Windows setup with `/NODATA`. That gives the programs and the folder layout.
2. Download into one folder, for example `dl/`:
   - `https://mirror.etlegacy.com/etmain/pak0.pk3`, `pak1.pk3` and `pak2.pk3`, or copy them from your ET install's
     `etmain`;
   - `https://github.com/NVIDIA/Q2RTX/releases/download/v1.7.0/q2rtx-1.7.0-linux.tar.gz`;
   - Linux: `https://www.etlegacy.com/download/file/785` saved as `etlegacy-v2.86.2-x86_64.tar.gz`; Windows:
     `https://www.etlegacy.com/download/file/793` saved as `etlegacy-v2.86.2-x64.zip`;
   - `http://185.250.36.194/etrtx/<file>` for the three `q2rtx_et_*.pkz` and the 19 map `.pk3` files listed in the
     manifest.
3. Then either let the installer place and check them: `./install.sh --local dl` or `setup.exe /LOCAL=C:\path\dl`.
   Or place them by hand:
   - `pak0-2.pk3`, `q2rtx_et_*.pkz` and the map `.pk3` files go to `etmain/`;
   - from NVIDIA's archive, `q2rtx/baseq2/q2rtx_media.pkz` and `q2rtx/baseq2/blue_noise.pkz` go to `baseq2/`:
     `tar -xzf q2rtx-1.7.0-linux.tar.gz q2rtx/baseq2/q2rtx_media.pkz q2rtx/baseq2/blue_noise.pkz`
     (Windows: `tar -xf ...` in a command prompt);
   - from ET: Legacy's package (top folder `etlegacy-v2.86.2-x86_64/` or `etlegacy-v2.86.2-x64/`), copy
     `legacy/legacy_v2.86.2.pk3` and `legacy/qagame.mp.x86_64.so` (Windows: `legacy/qagame_mp_x64.dll`) to `legacy/`,
     and the contents of `legacy/omni-bot/` to `etlengine/etlhome/omni-bot/`. Keep the `et/user/omni-bot.cfg` that is
     already there: it gives the first local game its bots.
4. Check: `./install.sh --verify` (Linux), or compare `sha256sum` / `certutil -hashfile <file> SHA256` with the
   manifest.

## Joining the test servers

- **ETRTX TEST 1**: `185.250.36.194:28001` (ET: Legacy 2.86.2, public, with bots).
  Linux: `./play_online.sh 185.250.36.194:28001`. Windows: `play_online.bat 185.250.36.194:28001`.
- Any ET: Legacy 2.86.2 server works (protocol 84). ET downloads the server's mod pack on the first join. eG
  servers are the default (`MOD=legacy` for a server that runs ET: Legacy's own mod; `PASSWORD=...` for a join
  password).
- Online, the picture settings are fixed to the release's values, the same for everyone (fair play).
- Your identity is ET's key `etlengine/etlhome/etmain/etkey`, which is made on the first start. To keep the GUID of
  your usual ET: Legacy, copy its `etmain/etkey` there before you first join a server.

## Troubleshooting

- **The first start stands still for about 5 to 15 minutes.** That is normal: NVIDIA's driver prepares the path
  tracer's shaders for your card before the map appears. How long depends on your PC. The window shows the console and
  does not move meanwhile: let it run, do not close it. Later starts are quick. After an update of this game or of the
  NVIDIA driver, the long wait can come once more. Do not delete the shader cache
  (`~/.local/share/etl-rtx/shadercache`, or `%LOCALAPPDATA%\ETL-RTX` on Windows).
- **pak0-2 missing**: the installer did not find ET's data and could not download it. Run it again, or point it at
  your ET install (`--et-dir` / `/ETDIR=`), or copy `pak0.pk3`, `pak1.pk3` and `pak2.pk3` from any ET or ET: Legacy
  `etmain` folder into `etmain/`. Their MD5: pak0 `9558347f477bfbdc65b06768ce2e31d1`, pak1
  `2502d531f5505d920ee1129baf392925`, pak2 `256da2aa10c43728f36515ddad1aa582`.
- **A download fails or stops**: run the installer again; it resumes. etlegacy.com does not resume, so that
  92 MB / 72 MB file starts again from the beginning. If a source stays down, download the file by hand and use
  `--local` / `/LOCAL=`.
- **"sha256 differs"**: the file is damaged or is not the expected version. The installer deletes it and fetches it
  again.
- **Firewall**: online play needs UDP out to the server and back. ET's client uses UDP port 27985 here (`NETPORT=`
  to change it). On Windows, allow `q2rtx.exe` when the firewall asks. Local games use no network.
- **Windows: "tar.exe is missing"**: Windows 10 older than 1803 has no `tar.exe`. Update Windows, or unpack the two
  archives by hand (see "Manual install").
- **Vulkan errors at start**: update the NVIDIA driver. An RTX card is required.
- **Logs**: the path tracer writes to `~/.local/share/etl-rtx/baseq2/logs/` (`%LOCALAPPDATA%\ETL-RTX\baseq2\logs\`)
  and ET writes to `etlengine/etlhome/legacy*/etconsole.log`.

## Credits

- **Quake II RTX**: NVIDIA Corporation (GPL v2), based on Quake II (id Software), Q2PRO (Andrey Nazarov), Q2VKPT
  (Christoph Schied) and others. <https://github.com/NVIDIA/Q2RTX>
- **ET: Legacy** 2.86.2: the ET: Legacy team (GPL v3). <https://www.etlegacy.com>,
  <https://github.com/etlegacy/etlegacy>
- **Wolfenstein: Enemy Territory**: Splash Damage and id Software (the game data, pak0-2).
- **Omni-Bot** 0.93: the Omni-Bot team, as ET: Legacy ships it.
- **eG**: the eG mod, which eG servers send for online play.
- **NVIDIA DLSS**: NVIDIA Corporation.
- **Maps** (each the maker's own file, unchanged):
  - ET: Legacy remakes by Cedric 'kemon' Easton and the ET: Legacy asset team (<https://www.etlegacy.com>,
    <https://github.com/realkemon>):
    - etl_adlernest (original by DerSaidin)
    - etl_base (RTCW's Base and Brewdog by crumbs)
    - etl_beach (Nerve Software)
    - etl_bergen (Detoeni and the Wolf Project)
    - etl_braundorf (Brevik)
    - etl_frostbite (Moonkey)
    - etl_ice (id Software)
    - etl_supply (ginc)
    - etl_warbell (McNite)
    - etl_sp_delivery: Special Delivery, overhauled by Aciz (original by Apple & GW, TE version by jump3r, eiM & Snake)
  - Community maps:
    - Bremen by DerSaidin (Andrew Browne), reworked by Sid & Etch (<http://www.adversus.com.au/>)
    - Caen 2 (the maker is not named in the pack)
    - Erdenberg Greater Access by Pinn
    - Marrakech Streets (et_mor, with et_mor_palms) by Fix
    - Village (the maker is not named in the pack)
    - Pirates by FireFly (<http://www.wolfplayer.nl>)
    - Raid by Magic (<http://www.magics-territory.com>)
    - Venice by Kevin "chavo one" Ferree (<http://chavo-one.com>)

  The maps are shared free of charge and credited. If a maker objects, their map is taken out at once.
- **This port**: <https://github.com/pinickitty/ETL-Q2RTX-MOD>

## For maintainers: making a release

`.github/workflows/et-release.yml` builds both downloaders and publishes them when a tag `etrtx-v*` is pushed. It
builds q2rtx and etlengine for Windows (MSVC) and Linux (Debian 13 container), packs them with
`setup/etrtx/make_windows_setup.sh` and `setup/etrtx/make_linux_pack.sh`, and attaches the setup `.exe`, the Linux
`.tar.gz` and `SHA256SUMS.txt` to a GitHub Release. No data file goes into a release. When a data file changes,
upload the new file to the server, update `setup/etrtx/etrtx_manifest.json` (size and sha256), and check it with
`python3 setup/etrtx/tools/check_manifest.py setup/etrtx/etrtx_manifest.json` (HEAD and range reads only).
