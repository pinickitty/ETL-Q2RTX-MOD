# THE ET: LEGACY ENGINE DLL - hooked into ET: Legacy's own CMake project (2026-12-11, STEP3-PLAN.md 3a)
#
# ET: Legacy's CMakeLists.txt builds the engine as an executable that owns the
# process (etl.exe: src/sys/sys_main.c main() and its Com_Frame loop). Q2RTX
# needs it as a guest DLL behind our platform layer (sys/etl_sys.c), as Doom 3's
# d3engine.dll is (src/doom3/d3engine.cmake). Rather than copy ET: Legacy's
# source lists and compiler settings, or edit the guest tree, configure ET:
# Legacy's project with this file as its CMAKE_PROJECT_INCLUDE; it defers
# etlengine_targets.cmake to the end of ET: Legacy's CMakeLists, when
# COMMON_SRC, CLIENT_SRC, renderer1 and the *_libraries targets exist.
#
# The guest is legacy_eg at tag v2.86.2_eG_v1.0.7.1 (ET: Legacy 2.86.2), a
# detached worktree used read-only: extern/legacy_eg_tag (its libs/ submodule
# checked out; nothing else in it is written). The build folder is outside it:
#
#   cmake -G "Visual Studio 17 2022" -A x64
#     -S D:/Claude_Projects/q2rtx_ET/extern/legacy_eg_tag
#     -B D:/Claude_Projects/q2rtx_ET/build/etlengine
#     -DCMAKE_PROJECT_INCLUDE=D:/Claude_Projects/q2rtx_ET/Q2RTX-MOD/src/etl/etlengine.cmake
#
#   build (ask first; 4 threads, below-normal priority):
#   set _CL_=/MP4 & cmake --build <build> --config RelWithDebInfo --target etlengine -- /m:1
#
# ON LINUX (2026-12-16) the same file makes etlengine.so, from ET: Legacy's own
# tag v2.86.2 (--recurse-submodules) or eG's, and any generator:
#
#   cmake -G Ninja -S <etlegacy> -B <build> -DCMAKE_BUILD_TYPE=RelWithDebInfo
#     -DCMAKE_PROJECT_INCLUDE=<this repository>/src/etl/etlengine.cmake
#   cmake --build <build> --target etlengine etlhost -j4
#
# Out comes etlengine.dll. It is ET: Legacy code, so it is never part of
# q2rtx.exe (licence rule, user decision 2026-12-11). The game code (eG's
# qagame/cgame/ui) is built by eG's own script, not here (BUILD_MOD OFF).

# CMake includes this after EVERY project() call: once
if(ETE_PROJECT_INCLUDED)
	return()
endif()
set(ETE_PROJECT_INCLUDED ON)

# (a deferred call's arguments are read when it runs, by then
# CMAKE_CURRENT_LIST_DIR is ET: Legacy's: the path is kept in a variable now)
set(ETE_TARGETS_FILE "${CMAKE_CURRENT_LIST_DIR}/etlengine_targets.cmake")
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL include "${ETE_TARGETS_FILE}")

# ET: Legacy's options, set before its option() calls read them (this file runs
# right after its project()). FORCE: these are what etlengine.dll is, not
# defaults a cache may change.
#   - the client engine only (it holds the server too: listen server, devmap);
#     no etlded, no mod (eG builds its own game DLLs)
#   - 64-bit (CROSS_COMPILE32 is ON by default on Windows)
#   - the GL1 renderer linked in statically: no USE_RENDERER_DLOPEN, so
#     cl_main.c's CL_InitRef calls GetRefAPI directly, and sys/etl_capture.c
#     is that GetRefAPI (etlengine_targets.cmake renames renderer1's)
#   - nothing that reaches out on its own: no auto-update, no IRC
#   - no console window (FEATURE_WINDOWS_CONSOLE is etl.exe's alone anyway)
foreach(ete_on BUILD_CLIENT FEATURE_RENDERER1)
	set(${ete_on} ON CACHE BOOL "" FORCE)
endforeach()
foreach(ete_off BUILD_SERVER BUILD_MOD CROSS_COMPILE32 RENDERER_DYNAMIC FEATURE_RENDERER2 FEATURE_RENDERER_GLES
		FEATURE_RENDERER_VULKAN FEATURE_AUTOUPDATE FEATURE_IRC_CLIENT FEATURE_IRC_SERVER FEATURE_WINDOWS_CONSOLE
		INSTALL_EXTRA)
	set(${ete_off} OFF CACHE BOOL "" FORCE)
endforeach()
# everything static goes into a shared library: position-independent code
# (nothing to MSVC; needed on Linux)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
	set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()
