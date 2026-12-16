@echo off
rem as build_q2rtx.bat, and the linker writes a .pdb of the public symbols
rem (function names), which is what the crash report needs to name a function
set _CL_=/MP4
set LINK=/DEBUG /OPT:REF /OPT:ICF /INCREMENTAL:NO
rem (the repo is two folders up from this script, tools\et\; DLSS beside the repo)
rem (CMake configures itself again when a CMakeLists changes, and without this it
rem loses the DLSS SDK: every vkpt file then fails on nvsdk_ngx_helpers_vk.h)
if not defined DLSS_SDK2_PATH set DLSS_SDK2_PATH=%~dp0..\..\..\DLSS
cd /d "%~dp0..\.."
cmake --build build --config Release -- /m:1 /nr:false /v:minimal > build\build.log 2>&1
>> build\build.log echo BUILD_EXIT=%ERRORLEVEL%
