/*
 * etl_nullgl.c - etlengine.dll's window and OpenGL: none (STEP3-PLAN.md 3a).
 *
 * Written for Q2RTX; compiled only into etlengine.dll. It stands in for
 * ET: Legacy's src/sdl/sdl_glimp.c (the SDL window and its GL context, the
 * GLimp_* calls client/cl_main.c hands the renderer in refimport_t), which
 * etlengine_targets.cmake leaves out.
 *
 * The plan (as Doom 3's src/doom3/sys/d3e_nullgl.cpp): a null OpenGL that
 * lets the GL1 renderer's front end run for real - models, shaders, skins,
 * marks, LerpTag - while its back end draws nothing; sys/etl_capture.c takes
 * the scene. That null GL - glConfig, every gl* entry point the renderer and
 * GLEW reach, re.InitOpenGL - is step 3b's.
 *
 * STATE: 3a stub - the symbols the engine links against. GLimp_Init stops the
 * engine with a fatal error that says so, rather than call GL that is not
 * there.
 */

#include "sys_local.h"      /* ET: Legacy src/sys (include path): the GLimp_* prototypes */

void *GLimp_MainWindow(void)
{
	return NULL;            /* no window */
}

void GLimp_Minimize(void)
{
}

void GLimp_FlashWindow(int state)
{
	(void)state;
}

void GLimp_Init(glconfig_t *glConfig, const char *glConfigString)
{
	(void)glConfig;
	(void)glConfigString;
	Com_Error(ERR_FATAL, "etlengine: the null OpenGL is not written yet (src/etl/sys/etl_nullgl.c, STEP3-PLAN.md 3b)");
}

void GLimp_Shutdown(void)
{
}

void GLimp_EndFrame(void)
{
}

void GLimp_SetGamma(unsigned char red[256], unsigned char green[256], unsigned char blue[256])
{
	(void)red;
	(void)green;
	(void)blue;
}

qboolean GLimp_SplashImage(qboolean (*LoadSplashImage)(const char *name, byte *data, unsigned int size, unsigned int width, unsigned int height, uint8_t bytes))
{
	(void)LoadSplashImage;
	return qtrue;           /* nothing to show it on */
}
