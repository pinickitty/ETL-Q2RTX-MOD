/*
 * etl_sys.c - etlengine.dll's platform layer: ET: Legacy's engine as a guest
 * DLL behind inc/etl/etlengine.h (STEP3-PLAN.md 3a).
 *
 * Written for Q2RTX; compiled only into etlengine.dll, with ET: Legacy's own
 * sources (GPLv3), never into q2rtx.exe. It stands in for what of
 * src/sys/sys_main.c owns the process (main(), the Com_Frame loop) and for
 * sys_win32_con.c / con_win32.c (the console window; con_tty.c on Linux): see
 * etlengine_targets.cmake. The rest of sys_main.c is compiled as it is, from
 * the copy made at configure time (etl_sys_main.c, ETE SYS_MAIN), with
 * MAIN_MUST_RETURN: its Sys_Exit - the end of a quit or of Sys_Error -
 * longjmps to exit_game, which this file sets around every call into the
 * engine.
 *
 * A guest never puts anything on the screen: no console window, and
 * com_ignorecrash 1, so a start after a crash does not ask "ET:L crashed last
 * time..." in a message box (common.c Com_CheckProfile -> Sys_Dialog).
 */

#include <setjmp.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#define ETE_EXPORT __declspec(dllexport)
#else
/* the one name etlengine.so exports (etlengine.map hides the rest) */
#define ETE_EXPORT __attribute__((visibility("default")))
#endif

#include "sys_local.h"      /* ET: Legacy src/sys (include path) */

#include "etl/etlengine.h"

/* sys_main.c's (MAIN_MUST_RETURN), and two of its functions no header
   declares (MSVC /we4013 makes a call without a prototype an error) */
extern jmp_buf exit_game;
void Sys_SetBinaryPath(const char *path);
void Sys_SetDefaultInstallPath(const char *path);

static const ete_import_t *host;
static int                ete_state = ETE_RUNNING;
static qboolean           ete_started;
static char               ete_error_text[1024];

/* ---------------------------------------------------------------------
   what the generated copy of sys_main.c and the engine call
   --------------------------------------------------------------------- */

/* Sys_Error's text, in place of its error box (ETE SYS_MAIN change 3) */
void ETE_SetError(const char *text)
{
	if (!ete_error_text[0])
	{
		Q_strncpyz(ete_error_text, text, sizeof(ete_error_text));
	}
}

/* the console: the host's print(), no window, no input of its own (the host
   sends commands through command()) */
void CON_Init(void)
{
}

void CON_Shutdown(void)
{
}

char *CON_Input(void)
{
	return NULL;
}

void CON_Print(const char *msg)
{
	if (host && host->print)
	{
		host->print(msg);
	}
}

/* ---------------------------------------------------------------------
   the export
   --------------------------------------------------------------------- */

/* the engine reached Sys_Exit: setjmp's value is its exit code (0 becomes 1:
   Sys_Quit's), Sys_Error's is 3 */
static int ETE_Stopped(int code)
{
	if (code == 1 && !ete_error_text[0])
	{
		ete_state = ETE_QUIT;
	}
	else
	{
		if (!ete_error_text[0])
		{
			Com_sprintf(ete_error_text, sizeof(ete_error_text), "the engine exited with code %d", code);
		}
		ete_state = ETE_FATAL;
	}
	return ete_state;
}

static void ETE_AppendArg(char *line, int size, const char *arg)   /* int: Q_strcat's */
{
	const qboolean quote = (qboolean)(strchr(arg, ' ') != NULL);

	if (quote)
	{
		Q_strcat(line, size, "\"");
	}
	Q_strcat(line, size, arg);
	if (quote)
	{
		Q_strcat(line, size, "\"");
	}
	Q_strcat(line, size, " ");
}

/* sys/etl_fav.c: the host's servers in ET's Favourites (no API change: a console command) */
void ETE_FavInit(void);
void ETE_FavFrame(void);

static int ETE_Init(int argc, const char **argv)
{
	static char line[MAX_STRING_CHARS];
	int         code, i;

	if (ete_started)
	{
		ETE_SetError("init called twice");
		ete_state = ETE_FATAL;
		return ete_state;
	}
	ete_started = qtrue;

	code = setjmp(exit_game);
	if (code)
	{
		return ETE_Stopped(code);
	}

	/* what Sys_PlatformInit does that a guest may: no error boxes. Not
	   Sys_PlatformInit itself: it raises the whole process to
	   HIGH_PRIORITY_CLASS (sys_win32.c Sys_SetProcessProperties), and on
	   Linux takes the process's signals (sys_unix.c), which are the host's */
#ifdef _WIN32
	SetErrorMode(SEM_FAILCRITICALERRORS);
#endif
	Sys_Milliseconds();     /* the time base */

	Sys_SetBinaryPath(host->base_path);
	Sys_SetDefaultInstallPath(host->base_path);
	CON_Init();

	/* the host's folders first, so the command line can still change them */
	line[0] = '\0';
	ETE_AppendArg(line, (int)sizeof(line), "+set");
	ETE_AppendArg(line, (int)sizeof(line), "fs_basepath");
	ETE_AppendArg(line, (int)sizeof(line), host->base_path);
	ETE_AppendArg(line, (int)sizeof(line), "+set");
	ETE_AppendArg(line, (int)sizeof(line), "fs_homepath");
	ETE_AppendArg(line, (int)sizeof(line), host->home_path);
	ETE_AppendArg(line, (int)sizeof(line), "+set");
	ETE_AppendArg(line, (int)sizeof(line), "com_ignorecrash");
	ETE_AppendArg(line, (int)sizeof(line), "1");
	for (i = 0; i < argc; i++)
	{
		if (argv[i])
		{
			ETE_AppendArg(line, (int)sizeof(line), argv[i]);
		}
	}

	Com_Init(line);
	ETE_FavInit();
	return ETE_RUNNING;
}

static int ETE_Frame(void)
{
	int code;

	if (!ete_started || ete_state != ETE_RUNNING)
	{
		return ete_started ? ete_state : ETE_FATAL;
	}

	code = setjmp(exit_game);
	if (code)
	{
		return ETE_Stopped(code);
	}

	ETE_FavFrame();
	Com_Frame();
	ETE_FavFrame();
	return ETE_RUNNING;
}

static void ETE_Command(const char *text)
{
	size_t len;

	if (!ete_started || ete_state != ETE_RUNNING || !text)
	{
		return;
	}
	Cbuf_AddText(text);
	len = strlen(text);
	if (!len || text[len - 1] != '\n')
	{
		Cbuf_AddText("\n");
	}
}

static const char *ETE_Error(void)
{
	return ete_error_text;
}

static void ETE_Shutdown(void)
{
	int code;

	if (!ete_started || ete_state != ETE_RUNNING)
	{
		return;
	}

	code = setjmp(exit_game);
	if (code)
	{
		ETE_Stopped(code);
		return;
	}

	/* the quit command's own path: server, client, Com_Shutdown (writes the
	   config), then Sys_Quit -> Sys_Exit -> back here */
	Com_Quit_f();
}

/* version 2: the scene, sys/etl_capture.c */
const struct ete_scene_s *ETE_Scene(void);
int ETE_AssetCount(int kind);
const char *ETE_AssetName(int kind, int handle);
int ETE_ModelType(int handle);
/* version 3: sys/etl_input.c */
void ETE_Input(const ete_input_t *in);
/* version 6: sys/etl_tr_access.c */
int ETE_R_ImagePixels(const char *name, int *width, int *height, const unsigned char **rgba);

static const ete_export_t ete_export =
{
	ETE_API_VERSION,
	ETE_Init,
	ETE_Frame,
	ETE_Command,
	ETE_Error,
	ETE_Shutdown,
	ETE_Scene,
	ETE_AssetCount,
	ETE_AssetName,
	ETE_ModelType,
	ETE_Input,
	ETE_R_ImagePixels,
};

ETE_EXPORT const ete_export_t *ETE_GetAPI(const ete_import_t *import)
{
	if (!import || import->api_version != ETE_API_VERSION || !import->base_path || !import->home_path)
	{
		return NULL;
	}
	host = import;
	return &ete_export;
}
