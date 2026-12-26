@echo off
rem play.bat [map] [more q2rtx settings]: a local ET match with Omni-Bots, drawn by the path tracer
rem (the Windows twin of game.sh / play.sh).
rem   play.bat                    etl_adlernest with 6 bots
rem   play.bat pirates            another map (its .bsp name, without maps/ and .bsp)
rem   set BOTS=12 ^& play.bat etl_ice   more bots; BOTS=0 for none
rem   walk.bat venice             no bots and no time limit: look around a map in peace
rem Settings (set them before starting): BOTS (6), WALK (0), FULLSCREEN (1; 0 = window), GEO (window size, e.g. 1920x1080),
rem DLSS (3 = Quality; 2 = Balanced; 0 = off), LODB (texture sharpness, -0.25), REFLEX (1 = NVIDIA Reflex on; 0 = off),
rem ETLRTX_HOME (the path tracer's settings and shader cache; default %LOCALAPPDATA%\ETL-RTX).
rem ET's own settings, logs and your ET GUID (etkey) are kept in etlengine\etlhome\ inside this folder.
setlocal EnableExtensions
set "D=%~dp0"
set "D=%D:~0,-1%"
set "DF=%D:\=/%"
set "M=etl_adlernest"
set "X=%~1"
if defined X if not "%X:~0,1%"=="+" (set "M=%~1" & shift)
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
if not defined BOTS set "BOTS=6"
if not defined FULLSCREEN set "FULLSCREEN=1"
if not defined DLSS set "DLSS=3"
if not defined LODB set "LODB=-0.25"
if not defined REFLEX set "REFLEX=1"
set "A=1 cg_atmosphericEffects 1"
if "%WALK%"=="1" (set "BOTS=0" & set "A=1 cg_atmosphericEffects 1|5 timelimit 0|70 timelimit 0|80 timelimit 0|130 timelimit 0|300 timelimit 0|800 timelimit 0")
set "G="
if defined GEO set "G=+set vid_geometry %GEO%+0+0"
cd /d "%D%"
"%D%\q2rtx.exe" +set basedir "%DF%" +set homedir "%HF%" +set vid_fullscreen %FULLSCREEN% %G% ^
 +set pt_dlss %DLSS% +set pt_dlss_dldn 1 +set pt_texture_lod_bias %LODB% +set pt_reflex %REFLEX% ^
 +set pt_init_fast 1 +set pt_image_cache 2048 +set pt_image_prefetch 1 +set cl_et_load_threads 8 +set pt_model_upload_shared 1 ^
 +set pt_mesh_material_memo 1 +set pt_world_pvs_keep 1 +set cl_et_map_lights 1 ^
 +set etl_game 1 +set etl_fs_game legacy +set etl_bots %BOTS% +set etl_devmap 1 +set etl_script "%A%" %REST% +map et/%M%
endlocal
