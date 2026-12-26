@echo off
rem play_online.bat <host:port> [map] [more q2rtx settings]: join an ET: Legacy 2.86.2 server running the eG mod (legacy_eg)
rem (the Windows twin of game_eg_online.sh / play_online.sh).
rem   play_online.bat 203.0.113.5:27960
rem   set PASSWORD=secret ^& play_online.bat 203.0.113.5:27960     a server with a join password
rem   (or put the password on the first line of eg_password.txt beside this file; never shared)
rem   set MOD=legacy ^& play_online.bat host:port                   a server running ET: Legacy's own mod instead
rem The server's current map is asked first (one getstatus packet, tools\query_map.ps1). If the server does not answer,
rem give the map as the second argument. On the first join ET downloads the server's mod pack into etlengine\etlhome\<mod>\;
rem the path tracer draws its models from there (fs_et_home_mod 1). Online the picture settings are held at the release's
rem values (fair play). Your identity on servers is ET's key etlengine\etlhome\etmain\etkey (made on the first start); to
rem keep the GUID of your usual ET: Legacy, copy its etmain\etkey there before the first join.
rem Settings: PASSWORD, MOD (legacy_eg), NETPORT (27985), FULLSCREEN, GEO, DLSS, LODB, REFLEX, ETLRTX_HOME as play.bat.
setlocal EnableExtensions
set "D=%~dp0"
set "D=%D:~0,-1%"
set "DF=%D:\=/%"
set "SV=%~1"
if not defined SV (echo usage: play_online.bat ^<host:port^> [map] [q2rtx settings] & pause & exit /b 2)
shift
set "FALLBACK="
set "X=%~1"
if defined X if not "%X:~0,1%"=="+" (set "FALLBACK=%~1" & shift)
set "REST="
:args
if "%~1"=="" goto argsdone
set REST=%REST% %1
shift
goto args
:argsdone
if not defined ETLRTX_HOME set "ETLRTX_HOME=%LOCALAPPDATA%\ETL-RTX"
set "HF=%ETLRTX_HOME:\=/%"
for %%p in (etmain\pak0.pk3 etmain\pak1.pk3 etmain\pak2.pk3 baseq2\q2rtx_media.pkz baseq2\blue_noise.pkz etmain\q2rtx_et_media.pkz legacy\legacy_v2.86.2.pk3) do if not exist "%D%\%%p" (echo Missing: %D%\%%p - run the ETL-RTX setup again: it fetches and checks what is missing. See README.txt and INSTALL.md. & pause & exit /b 1)
if not exist "%ETLRTX_HOME%" mkdir "%ETLRTX_HOME%"
set "M="
for /f "usebackq delims=" %%m in (`powershell -NoProfile -ExecutionPolicy Bypass -File "%D%\tools\query_map.ps1" "%SV%"`) do set "M=%%m"
if not defined M set "M=%FALLBACK%"
if not defined M (echo %SV% did not answer and no map was given & pause & exit /b 1)
if not defined PASSWORD if exist "%D%\eg_password.txt" set /p PASSWORD=<"%D%\eg_password.txt"
set "PW="
if defined PASSWORD set PW=+set etl_password "%PASSWORD%"
if not defined MOD set "MOD=legacy_eg"
if not defined NETPORT set "NETPORT=27985"
if not defined FULLSCREEN set "FULLSCREEN=1"
if not defined DLSS set "DLSS=3"
if not defined LODB set "LODB=-0.25"
if not defined REFLEX set "REFLEX=1"
set "G="
if defined GEO set "G=+set vid_geometry %GEO%+0+0"
echo joining %SV% (map %M%, mod %MOD%)
cd /d "%D%"
"%D%\q2rtx.exe" +set basedir "%DF%" +set homedir "%HF%" +set vid_fullscreen %FULLSCREEN% %G% ^
 +set pt_dlss %DLSS% +set pt_dlss_dldn 1 +set pt_texture_lod_bias %LODB% +set pt_reflex %REFLEX% ^
 +set pt_init_fast 1 +set pt_image_cache 2048 +set pt_image_prefetch 1 +set cl_et_load_threads 8 +set pt_model_upload_shared 1 ^
 +set pt_mesh_material_memo 1 +set pt_world_pvs_keep 1 +set cl_et_map_lights 1 ^
 +set etl_game 1 +set etl_fs_game %MOD% +set etl_connect "%SV%" %PW% +set fs_et_home_mod 1 ^
 +set etl_net_port %NETPORT% +set etl_script_after_game 1 +set etl_script "1 cg_atmosphericEffects 1" %REST% +map et/%M%
endlocal
