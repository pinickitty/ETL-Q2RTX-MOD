/*
 * etl_input.c - etlengine.dll's input: the host's (STEP3-PLAN.md 3b).
 *
 * Written for Q2RTX; compiled only into etlengine.dll. It stands in for
 * ET: Legacy's src/sdl/sdl_input.c, which etlengine_targets.cmake leaves out.
 *
 * WHY NOT SDL'S. sdl_input.c reads keys and the mouse from SDL's events on the
 * game's window, and is started by sdl_glimp.c's GLimp_Init once that window
 * exists. There is no window here (sys/etl_nullgl.c), and the bundled SDL is
 * built without its dummy video driver (libs/CMakeLists.txt SDL_DUMMYVIDEO=OFF),
 * so SDL video cannot even start. Nor should it: inside Q2RTX the window and
 * its input are the host's, as they are Doom 3's (d3engine.h input()). So the
 * engine's input is what the host sends: for now the console text of
 * command(); keys and the mouse join the API in a later version (appended to
 * etlengine.h), fed to the engine as Com_QueueEvent does for SDL's.
 *
 * These are the seven functions sdl_input.c gives the rest of the engine.
 */

#include "sys_local.h"      /* ET: Legacy src/sys (include path): IN_Init... */

void IN_Init(void)
{
	Com_Printf("etlengine: input comes from the host (no SDL input)\n");
}

void IN_Frame(void)
{
}

void IN_Shutdown(void)
{
}

void IN_Restart(void)
{
}

char *IN_GetClipboardData(void)
{
	return NULL;
}

void IN_SetClipboardData(const char *text)
{
	(void)text;
}

qboolean IN_IsNumLockDown(void)
{
	return qfalse;
}
