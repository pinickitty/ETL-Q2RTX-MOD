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
 * engine's input is what the host sends: console text through command(), and
 * since API version 3 keys and the mouse through input() (ETE_Input below),
 * queued as sdl_input.c queues SDL's (Com_QueueEvent).
 *
 * These are the seven functions sdl_input.c gives the rest of the engine,
 * then ETE_Input.
 */

#include "sys_local.h"      /* ET: Legacy src/sys (include path): IN_Init... */
#include "../qcommon/keycodes.h"  /* keyNum_t */
#include "etl/etlengine.h"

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

/* The host's key (etlengine.h ETE_K_*, or ASCII) as the engine's keyNum_t */
static int ETE_EngineKey(int key)
{
	if (key >= 32 && key < 127)
	{
		return key;         /* the engine's keys for these are their characters */
	}
	switch (key)
	{
	case ETE_K_TAB:          return K_TAB;
	case ETE_K_ENTER:        return K_ENTER;
	case ETE_K_ESCAPE:       return K_ESCAPE;
	case ETE_K_BACKSPACE:    return K_BACKSPACE;
	case ETE_K_UPARROW:      return K_UPARROW;
	case ETE_K_DOWNARROW:    return K_DOWNARROW;
	case ETE_K_LEFTARROW:    return K_LEFTARROW;
	case ETE_K_RIGHTARROW:   return K_RIGHTARROW;
	case ETE_K_ALT:          return K_LALT;
	case ETE_K_CTRL:         return K_LCTRL;
	case ETE_K_SHIFT:        return K_LSHIFT;
	case ETE_K_RALT:         return K_RALT;
	case ETE_K_RCTRL:        return K_RCTRL;
	case ETE_K_RSHIFT:       return K_RSHIFT;
	case ETE_K_INS:          return K_INS;
	case ETE_K_DEL:          return K_DEL;
	case ETE_K_PGDN:         return K_PGDN;
	case ETE_K_PGUP:         return K_PGUP;
	case ETE_K_HOME:         return K_HOME;
	case ETE_K_END:          return K_END;
	case ETE_K_KP_HOME:      return K_KP_HOME;
	case ETE_K_KP_UPARROW:   return K_KP_UPARROW;
	case ETE_K_KP_PGUP:      return K_KP_PGUP;
	case ETE_K_KP_LEFTARROW: return K_KP_LEFTARROW;
	case ETE_K_KP_5:         return K_KP_5;
	case ETE_K_KP_RIGHTARROW: return K_KP_RIGHTARROW;
	case ETE_K_KP_END:       return K_KP_END;
	case ETE_K_KP_DOWNARROW: return K_KP_DOWNARROW;
	case ETE_K_KP_PGDN:      return K_KP_PGDN;
	case ETE_K_KP_ENTER:     return K_KP_ENTER;
	case ETE_K_KP_INS:       return K_KP_INS;
	case ETE_K_KP_DEL:       return K_KP_DEL;
	case ETE_K_KP_SLASH:     return K_KP_SLASH;
	case ETE_K_KP_MINUS:     return K_KP_MINUS;
	case ETE_K_KP_PLUS:      return K_KP_PLUS;
	case ETE_K_KP_STAR:      return K_KP_STAR;
	case ETE_K_CAPSLOCK:     return K_CAPSLOCK;
	case ETE_K_PAUSE:        return K_PAUSE;
	case ETE_K_MOUSE1:       return K_MOUSE1;
	case ETE_K_MOUSE2:       return K_MOUSE2;
	case ETE_K_MOUSE3:       return K_MOUSE3;
	case ETE_K_MOUSE4:       return K_MOUSE4;
	case ETE_K_MOUSE5:       return K_MOUSE5;
	case ETE_K_MWHEELDOWN:   return K_MWHEELDOWN;
	case ETE_K_MWHEELUP:     return K_MWHEELUP;
	default:
		break;
	}
	if (key >= ETE_K_F1 && key <= ETE_K_F12)
	{
		return K_F1 + (key - ETE_K_F1);
	}
	return 0;
}

/* version 3: the host's input, for the next frame */
void ETE_Input(const ete_input_t *in)
{
	int key;

	if (!in)
	{
		return;
	}
	switch (in->kind)
	{
	case ETE_INPUT_KEY:
		key = ETE_EngineKey(in->key);
		if (key)
		{
			Com_QueueEvent(Sys_Milliseconds(), SE_KEY, key, in->down ? qtrue : qfalse, 0, NULL);
		}
		break;
	case ETE_INPUT_CHAR:
		if (in->key > 0)
		{
			Com_QueueEvent(Sys_Milliseconds(), SE_CHAR, in->key, 0, 0, NULL);
		}
		break;
	case ETE_INPUT_MOUSE:
		if (in->dx || in->dy)
		{
			Com_QueueEvent(Sys_Milliseconds(), SE_MOUSE, in->dx, in->dy, 0, NULL);
		}
		break;
	default:
		break;
	}
}
