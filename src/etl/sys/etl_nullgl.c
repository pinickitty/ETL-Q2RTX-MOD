/*
 * etl_nullgl.c - etlengine.dll's window and OpenGL: none (STEP3-PLAN.md 3b).
 *
 * Written for Q2RTX; compiled only into etlengine.dll. It stands in for
 * ET: Legacy's src/sdl/sdl_glimp.c (the SDL window and its GL context, the
 * GLimp_* calls client/cl_main.c hands the renderer in refimport_t), which
 * etlengine_targets.cmake leaves out.
 *
 * THE NULL GL. Inside Q2RTX the path tracer draws ET, so the GL1 renderer's
 * back end must run without drawing anything, while its FRONT END (models,
 * shaders, skins, marks, LerpTag, the scene lists) runs for real, because that
 * is what the host takes (sys/etl_capture.c). Doom 3 does the same
 * (src/doom3/sys/d3e_nullgl.cpp).
 *
 * ET's renderer reaches GL two ways:
 *   1. GL 1.1, called straight from opengl32.dll: every call compiles to an
 *      indirect call through the import table slot __imp_<name>. This file
 *      DEFINES those slots, one per function the DLL imports (the list is
 *      `dumpbin /imports etlengine.dll` of the 3a build: 70 gl* and 2 wgl*),
 *      so the linker takes ours and etlengine.dll does not import
 *      opengl32.dll at all - no driver, no context, no window. A function the
 *      renderer starts to use later shows up as an OPENGL32.dll import again
 *      (check with dumpbin after a guest update) and must be added here.
 *   2. Everything newer through GLEW (bundled, static), whose glewInit asks
 *      wglGetProcAddress for each function of each extension the version
 *      string and extension string offer. Ours answers every gl* name with
 *      ete_gl_zero: a function that returns 0, which an x64 call may take with
 *      any arguments (the caller cleans up). wgl* names get NULL, so GLEW's
 *      WGL part takes its "crippled" path and asks for nothing more.
 *
 * ON LINUX a GL 1.1 call is a call to the function of that name in libGL.so, so
 * this file defines functions of those names (the same macros below), and
 * etlengine_targets.cmake takes libGL out of the link and makes an unresolved
 * name an error: a GL function missing here stops the link. GLEW asks
 * glXGetProcAddressARB, and its GLX part first wants glX functions, then a
 * display. So glX* names are answered as gl* ones are: glXGetCurrentDisplay
 * then returns no display, GLEW_ERROR_NO_GLX_DISPLAY, which the renderer lets
 * pass (tr_common_opengl.c RE_InitOpenGlSubsystems). A NULL instead would be
 * GLEW_ERROR_GLX_VERSION_11_ONLY, which it does not.
 *
 * What the renderer is told (glGetString): OpenGL 2.1, and four extensions
 * only - GL_ARB_multitexture (its two-texture path; no state of ours depends
 * on it), GL_EXT_texture_env_add, GL_ARB_texture_non_power_of_two (so no
 * image is resampled to a power of two on the CPU for nothing), and
 * GL_ARB_shader_objects: nothing tests it, but GLEW only fills an extension's
 * function pointers when it is offered, and RE_Shutdown's
 * R_ShutdownShaderPrograms calls glUseProgramObjectARB(0) whether shader
 * programs started or not - a call through NULL (3b, first run). Not offered,
 * on purpose: GL_ARB_fragment_program (R_InitShaderPrograms then skips the
 * gamma shader, whose compile status ete_gl_zero would report as failed),
 * GL_ARB_framebuffer_object (R_InitFBO skips), texture compression,
 * anisotropy.
 *
 * Every image is still decoded and "uploaded" (to nothing): the front end
 * needs each shader's image sizes, and this keeps the renderer's own code
 * path. glGenTextures hands out numbers that count up.
 */

#include <stdint.h>
#include <string.h>

#include "../client/client.h"   /* ET: Legacy src/client (through src/sys on the include path): re, glconfig_t */
#include "sys_local.h"          /* the GLimp_* prototypes */

/* ET's own menus or its console have the keys (ete_scene_t.menu_up; here because this
   file sees the client's cls) */
int ETE_MenuUp(void)
{
	return (cls.keyCatchers & (KEYCATCH_UI | KEYCATCH_CONSOLE)) ? 1 : 0;
}

/* ---------------------------------------------------------------------
   the GL functions
   --------------------------------------------------------------------- */

typedef unsigned int  ete_glenum;
typedef int           ete_glint;
typedef int           ete_glsizei;
typedef unsigned int  ete_gluint;
typedef float         ete_glfloat;

#define ETE_GL_VENDOR                     0x1F00
#define ETE_GL_RENDERER                   0x1F01
#define ETE_GL_VERSION                    0x1F02
#define ETE_GL_EXTENSIONS                 0x1F03
#define ETE_GL_SHADING_LANGUAGE_VERSION   0x8B8C
#define ETE_GL_MAX_TEXTURE_SIZE           0x0D33
#define ETE_GL_MAX_TEXTURE_UNITS          0x84E2
#define ETE_GL_PACK_ALIGNMENT             0x0D05
#define ETE_GL_UNPACK_ALIGNMENT           0x0CF5
#define ETE_GL_VIEWPORT                   0x0BA2

static intptr_t ete_gl_zero(void)
{
	return 0;
}

static const unsigned char *ete_glGetString(ete_glenum name)
{
	switch (name)
	{
	case ETE_GL_VENDOR:
		return (const unsigned char *)"Q2RTX";
	case ETE_GL_RENDERER:
		return (const unsigned char *)"etlengine null GL";
	case ETE_GL_VERSION:
		return (const unsigned char *)"2.1 etlengine null GL";
	case ETE_GL_EXTENSIONS:
		return (const unsigned char *)"GL_ARB_multitexture GL_EXT_texture_env_add GL_ARB_texture_non_power_of_two GL_ARB_shader_objects";
	case ETE_GL_SHADING_LANGUAGE_VERSION:
		return (const unsigned char *)"1.20";
	default:
		return (const unsigned char *)"";
	}
}

static void ete_glGetIntegerv(ete_glenum pname, ete_glint *params)
{
	if (!params)
	{
		return;
	}
	switch (pname)
	{
	case ETE_GL_MAX_TEXTURE_SIZE:
		params[0] = 8192;
		break;
	case ETE_GL_MAX_TEXTURE_UNITS:
		params[0] = 8;
		break;
	case ETE_GL_PACK_ALIGNMENT:
	case ETE_GL_UNPACK_ALIGNMENT:
		params[0] = 4;
		break;
	case ETE_GL_VIEWPORT:
		params[0] = 0;
		params[1] = 0;
		params[2] = cls.glconfig.vidWidth;
		params[3] = cls.glconfig.vidHeight;
		break;
	default:
		params[0] = 0;   /* one value: every query the renderer makes besides the above returns one */
		break;
	}
}

static void ete_glGetFloatv(ete_glenum pname, ete_glfloat *params)
{
	(void)pname;
	if (params)
	{
		params[0] = 0.f;
	}
}

static ete_gluint ete_texture_count;

static void ete_glGenTextures(ete_glsizei n, ete_gluint *textures)
{
	ete_glsizei i;

	for (i = 0; textures && i < n; i++)
	{
		textures[i] = ++ete_texture_count;
	}
}

#ifdef _WIN32
static void *ete_wglGetProcAddress(const char *name)
{
	if (!name || !strncmp(name, "wgl", 3))
	{
		return NULL;
	}
	return (void *)ete_gl_zero;
}
#else
static void *ete_glXGetProcAddressARB(const unsigned char *name)
{
	const char *n = (const char *)name;

	if (!n)
	{
		return NULL;
	}
	/* GLEW reads the version and extension strings through this one too */
	if (!strcmp(n, "glGetString"))
	{
		return (void *)ete_glGetString;
	}
	if (!strcmp(n, "glGetIntegerv"))
	{
		return (void *)ete_glGetIntegerv;
	}
	if (!strcmp(n, "glGetFloatv"))
	{
		return (void *)ete_glGetFloatv;
	}
	if (!strcmp(n, "glGenTextures"))
	{
		return (void *)ete_glGenTextures;
	}
	return (void *)ete_gl_zero;
}
#endif

/* The import table slots (see 1. above). The renderer's and GLEW's calls
   read the function's address from __imp_<name>; defined here, they are this
   DLL's own data and opengl32.lib is never pulled in for them. */
#ifdef _WIN32
#define ETE_GL(name)        void *__imp_ ## name = (void *)ete_gl_zero;
#define ETE_GL_OWN(name)    void *__imp_ ## name = (void *)ete_ ## name;
#else
/* functions of those names: the link takes them, there is no libGL in it */
#define ETE_GL(name)        extern __typeof__(ete_gl_zero) name __attribute__((alias("ete_gl_zero")));
#define ETE_GL_OWN(name)    extern __typeof__(ete_ ## name) name __attribute__((alias("ete_" #name)));
#endif

ETE_GL_OWN(glGetString)
ETE_GL_OWN(glGetIntegerv)
ETE_GL_OWN(glGetFloatv)
ETE_GL_OWN(glGenTextures)
#ifdef _WIN32
ETE_GL_OWN(wglGetProcAddress)
#else
ETE_GL_OWN(glXGetProcAddressARB)
#endif

ETE_GL(glAlphaFunc)
ETE_GL(glBegin)
ETE_GL(glBindTexture)
ETE_GL(glBlendFunc)
ETE_GL(glCallList)
ETE_GL(glClear)
ETE_GL(glClearColor)
ETE_GL(glClearDepth)
ETE_GL(glClearStencil)
ETE_GL(glClipPlane)
ETE_GL(glColor3f)
ETE_GL(glColor3fv)
ETE_GL(glColor4f)
ETE_GL(glColor4fv)
ETE_GL(glColorMask)
ETE_GL(glColorPointer)
ETE_GL(glCopyTexImage2D)
ETE_GL(glCullFace)
ETE_GL(glDeleteTextures)
ETE_GL(glDepthFunc)
ETE_GL(glDepthMask)
ETE_GL(glDepthRange)
ETE_GL(glDisable)
ETE_GL(glDisableClientState)
ETE_GL(glDrawBuffer)
ETE_GL(glDrawElements)
ETE_GL(glEnable)
ETE_GL(glEnableClientState)
ETE_GL(glEnd)
ETE_GL(glFinish)
ETE_GL(glFogf)
ETE_GL(glFogfv)
ETE_GL(glFogi)
ETE_GL(glGetError)
ETE_GL(glHint)
ETE_GL(glLineWidth)
ETE_GL(glLoadIdentity)
ETE_GL(glLoadMatrixf)
ETE_GL(glMatrixMode)
ETE_GL(glOrtho)
ETE_GL(glPointSize)
ETE_GL(glPolygonMode)
ETE_GL(glPolygonOffset)
ETE_GL(glPopMatrix)
ETE_GL(glPushMatrix)
ETE_GL(glReadPixels)
ETE_GL(glScissor)
ETE_GL(glShadeModel)
ETE_GL(glStencilFunc)
ETE_GL(glStencilMask)
ETE_GL(glStencilOp)
ETE_GL(glTexCoord2f)
ETE_GL(glTexCoord2fv)
ETE_GL(glTexCoordPointer)
ETE_GL(glTexEnvf)
ETE_GL(glTexImage2D)
ETE_GL(glTexParameterf)
ETE_GL(glTexParameterfv)
ETE_GL(glTexParameteri)
ETE_GL(glTexSubImage2D)
ETE_GL(glTranslatef)
ETE_GL(glVertex2f)
ETE_GL(glVertex3f)
ETE_GL(glVertex3fv)
ETE_GL(glVertexPointer)
ETE_GL(glViewport)
#ifdef _WIN32
ETE_GL(wglGetCurrentDC)
#else
ETE_GL(glXGetClientString)
ETE_GL(glXQueryVersion)
#endif

/* ---------------------------------------------------------------------
   the window: none
   --------------------------------------------------------------------- */

void *GLimp_MainWindow(void)
{
	return NULL;
}

void GLimp_Minimize(void)
{
}

void GLimp_FlashWindow(int state)
{
	(void)state;
}

/* What sdl_glimp.c's GLimp_Init does, less the window: the mode (the size
   the 2D and the views are laid out for: r_customwidth x r_customheight, as
   r_mode -1 has it), then the renderer's own GL start-up, which now meets the
   null GL above. No IN_Init: input comes from the host (sys/etl_input.c). */
void GLimp_Init(glconfig_t *glConfig, const char *glConfigString)
{
	cvar_t *width  = Cvar_Get("r_customwidth", "1280", CVAR_ARCHIVE | CVAR_LATCH);
	cvar_t *height = Cvar_Get("r_customheight", "720", CVAR_ARCHIVE | CVAR_LATCH);

	(void)glConfigString;

	glConfig->vidWidth            = width->integer > 0 ? width->integer : 1280;
	glConfig->vidHeight           = height->integer > 0 ? height->integer : 720;
	glConfig->windowWidth         = glConfig->vidWidth;
	glConfig->windowHeight        = glConfig->vidHeight;
	glConfig->windowAspect        = (float)glConfig->vidWidth / (float)glConfig->vidHeight;
	glConfig->displayFrequency    = 60;
	glConfig->isFullscreen        = qfalse;
	glConfig->colorBits           = 32;
	glConfig->depthBits           = 24;
	glConfig->stencilBits         = 8;
	glConfig->deviceSupportsGamma = qfalse;

	Com_Printf("etlengine: null GL, %dx%d, no window\n", glConfig->vidWidth, glConfig->vidHeight);

	if (!re.InitOpenGLSubSystem())
	{
		Com_Error(ERR_FATAL, "etlengine: the renderer refused the null GL");
	}
	re.InitOpenGL();

	Cvar_Get("r_availableModes", "", CVAR_ROM);
}

void GLimp_Shutdown(void)
{
	ete_texture_count = 0;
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
