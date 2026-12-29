/*
 * etl_menu.c - our lines in ET's own options menu: the rain's (2026-12-27) and
 * the lit smoke's (2026-12-29).
 *
 * Written for Q2RTX; compiled only into etlengine.dll. The rain the engine adds
 * (etl_capture.c RAIN) is switched by the cvar etl_rain, q2rtx's lit smoke by its
 * pt_q3_smoke_light. Players see ET's menus only, the legacy mod's offline and
 * eG's online, and a pk3 of ours with a changed menu would be left out on a pure
 * server. So the lines are added here,
 * in memory, as the engine reads the menu file for the ui: every .menu file is
 * read through trap_PC_LoadSource -> botlib PC_LoadSourceHandle -> l_precomp.c
 * LoadSourceFile -> LoadScriptFile. etlengine_targets.cmake compiles l_precomp.c
 * with LoadScriptFile named ETE_LoadScriptFile (ETE L_PRECOMP), which is this
 * file's: it calls the real one (l_script.c, unchanged) and gives back the
 * script as it is, except for ui/options_customise_hud.menu (OPTIONS -> VIEW,
 * the same file in the legacy mod and in eG). No file changes, so the pure
 * checks (the pk3s' checksums) are as stock's.
 *
 * In that file's "IN-GAME DISPLAY" box, right under ET's own
 * "Atmospheric Effects:" (cg_atmosphericEffects, which is left as it is: the
 * maps' own snow and rain), comes
 *
 *     Rain (RTX):  Yes / No      etl_rain
 *
 * ET's YESNO as its neighbours, in the next row: the box is made one row
 * taller (#define <BOX>_H SUBWINDOW_OPTION_COMPUTE_H(n) + 1) and every row
 * below it moves one down. The boxes under it are placed from <BOX>_H and
 * follow. The engine's etl_rain is the host's: q2rtx sets it at the start and
 * whenever its own changes, and reads it back from the scene (rain_choice,
 * etlengine.h version 8) to keep and save it.
 *
 * And in its "GEOLOCATION" box, the last of the left column, under ET's
 * "Share Location:" (cg_allowGeoIP), in the one row still free above the
 * buttons:
 *
 *     Lit smoke (RTX):  Yes / No      pt_q3_smoke_light
 *
 * the same way: the box one row taller, the line its last row. That cvar is
 * q2rtx's too (smoke_choice, version 9): offline only, and online q2rtx keeps
 * it at 0 here whatever is clicked (src/client/etl.c etl_smoke_choice_frame).
 * cg_allowGeoIP stands twice in that file (FIRETEAM's "Name Align:" has it by
 * ET's mistake), so the line is looked for in its own box; and as the column is
 * full with it, the line is added only where it fits (ETE_MenuFits).
 *
 * Each line is added by itself: a menu that does not have what one of them needs
 * (another version) gets the other one still, and is left as it is where
 * neither fits, with one line in the console.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../qcommon/q_shared.h"
#include "../qcommon/qcommon.h"
#include "../botlib/l_script.h"

script_t *ETE_LoadScriptFile(const char *filename);

#define ETE_MENU_FILE   "ui/options_customise_hud.menu"
#define ETE_MENU_ROW    "SUBWINDOW_OPTION_COMPUTE_Y("
#define ETE_MENU_BOX    "SUBWINDOW_OPTION_COMPUTE_H("
#define ETE_MENU_START  "SUBWINDOW_OPTION_Y_START"
#define ETE_MENU_PAD    "SUBWINDOW_OPTION_Y_PADDING"
#define ETE_MENU_EDITS  64

/* a line of ours: a YESNO in the row under ET's own YESNO of the cvar <under> */
typedef struct
{
	const char *under;      /* ET's cvar, in quotes */
	const char *box;        /* its box's <BOX>_Y; NULL: any, but the cvar only once in the file */
	const char *label, *cvar, *help;
} ete_menu_line_t;

static const ete_menu_line_t ete_menu_lines[] =
{
	{ "\"cg_atmosphericEffects\"", NULL, "Rain (RTX):", "etl_rain",
	  "Ray-traced rain and wet ground on maps with no weather of their own" },
	{ "\"cg_allowGeoIP\"", "GEOLOCATION_Y", "Lit smoke (RTX):", "pt_q3_smoke_light",
	  "Smoke takes the light around it. Offline play only, always off online" },
};
#define ETE_MENU_LINES  ((int)(sizeof(ete_menu_lines) / sizeof(ete_menu_lines[0])))

typedef struct
{
	int  at, len;           /* the text replaced: buffer[at .. at+len-1] */
	char text[512];         /* by this */
} ete_menu_edit_t;

static ete_menu_edit_t ete_menu_edits[ETE_MENU_EDITS];
static int             ete_menu_num_edits;

static qboolean ETE_MenuEdit(int at, int len, const char *text)
{
	if (ete_menu_num_edits >= ETE_MENU_EDITS || strlen(text) >= sizeof(ete_menu_edits[0].text))
	{
		return qfalse;
	}
	ete_menu_edits[ete_menu_num_edits].at  = at;
	ete_menu_edits[ete_menu_num_edits].len = len;
	Q_strncpyz(ete_menu_edits[ete_menu_num_edits].text, text, sizeof(ete_menu_edits[0].text));
	ete_menu_num_edits++;
	return qtrue;
}

static int ETE_MenuEditOrder(const void *a, const void *b)
{
	return ((const ete_menu_edit_t *)a)->at - ((const ete_menu_edit_t *)b)->at;
}

static const char *ETE_MenuSpaces(const char *s)
{
	while (*s == ' ' || *s == '\t')
	{
		s++;
	}
	return s;
}

static qboolean ETE_MenuIsName(char c)
{
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}

/* at s: "<name> , <digits> )" - the name's letters and the number's place */
static qboolean ETE_MenuRow(const char *s, const char **name, int *name_len, const char **digits, int *num_digits)
{
	s     = ETE_MenuSpaces(s);
	*name = s;
	while (ETE_MenuIsName(*s))
	{
		s++;
	}
	*name_len = (int)(s - *name);
	s         = ETE_MenuSpaces(s);
	if (!*name_len || *s != ',')
	{
		return qfalse;
	}
	s       = ETE_MenuSpaces(s + 1);
	*digits = s;
	while (*s >= '0' && *s <= '9')
	{
		s++;
	}
	*num_digits = (int)(s - *digits);
	s           = ETE_MenuSpaces(s);
	return *num_digits > 0 && *num_digits < 4 && *s == ')';
}

/* the next "#define" from <s> on that starts its line (the text is the file's own,
   comments and all: one behind a // is none), or NULL */
static const char *ETE_MenuNextDefine(const char *src, const char *s)
{
	const char *p;

	for (s = strstr(s, "#define"); s; s = strstr(s + 1, "#define"))
	{
		for (p = s; p > src && (p[-1] == ' ' || p[-1] == '\t'); p--)
		{
		}
		if (p == src || p[-1] == '\n')
		{
			return s;
		}
	}
	return NULL;
}

/* the value of "#define <name> ...", or NULL: none, or more than one (which holds?) */
static const char *ETE_MenuDefine(const char *src, const char *name, int name_len)
{
	const char *s, *p, *value = NULL;

	for (s = ETE_MenuNextDefine(src, src); s; s = ETE_MenuNextDefine(src, s + 1))
	{
		p = ETE_MenuSpaces(s + 7);
		if (!strncmp(p, name, name_len) && !ETE_MenuIsName(p[name_len]))
		{
			if (value)
			{
				return NULL;
			}
			value = ETE_MenuSpaces(p + name_len);
		}
	}
	return value;
}

/* at *s, after spaces: the word <w> (skipped), and no more letters after it */
static qboolean ETE_MenuWord(const char **s, const char *w, int len)
{
	const char *p = ETE_MenuSpaces(*s);

	if (strncmp(p, w, len) || (ETE_MenuIsName(w[len - 1]) && ETE_MenuIsName(p[len])))
	{
		return qfalse;
	}
	*s = p + len;
	return qtrue;
}

/* A LINE IN A BOX OF ITS OWN PLACE (ete_menu_line_t.box): the box <name> (its _Y)
   is the last of its column, and with <rows> rows it ends above the buttons
   (WINDOW_HEIGHT - 22). The column from its top: boxes placed one under the other,
   #define <BOX>_Y (<ABOVE>_Y + <ABOVE>_H + SUBWINDOW_OPTION_Y_PADDING), the first
   at SUBWINDOW_OPTION_Y_START; the numbers are ui/menudef.h's (start 32, padding
   4, SUBWINDOW_OPTION_COMPUTE_H(k) = 4 + 12 * (k + 1)). A column built another way
   is not one we know: no. */
static qboolean ETE_MenuFits(const char *src, const char *name, int name_len, int rows)
{
	const char *s, *v, *eol, *above;
	char       box[MAX_QPATH];
	int        bottom = 4 + 12 * (rows + 1), len, i;

	/* no box placed under it */
	Q_strncpyz(box, name, name_len + 1);
	box[name_len - 1] = 'H';
	for (s = ETE_MenuNextDefine(src, src); s; s = ETE_MenuNextDefine(src, s + 1))
	{
		eol = strchr(s, '\n');
		v   = ETE_MenuSpaces(s + 7);
		while (ETE_MenuIsName(*v))
		{
			v++;    /* (its own name) */
		}
		v = strstr(v, box);
		if (v && (!eol || v < eol) && !ETE_MenuIsName(v[-1]) && !ETE_MenuIsName(v[name_len]))
		{
			return qfalse;
		}
	}

	v = ETE_MenuDefine(src, "WINDOW_HEIGHT", 13);
	if (!v || atoi(v) != 448)
	{
		return qfalse;
	}
	for (i = 0; i < 16; i++)
	{
		v = ETE_MenuDefine(src, name, name_len);
		if (!v)
		{
			return qfalse;
		}
		if (ETE_MenuWord(&v, ETE_MENU_START, (int)strlen(ETE_MENU_START)))
		{
			return (qboolean)(32 + bottom <= 448 - 22);
		}
		if (!ETE_MenuWord(&v, "(", 1))
		{
			return qfalse;
		}
		above = ETE_MenuSpaces(v);
		for (len = 0; ETE_MenuIsName(above[len]); len++)
		{
		}
		if (len < 3 || len >= (int)sizeof(box) || strncmp(above + len - 2, "_Y", 2))
		{
			return qfalse;
		}
		Q_strncpyz(box, above, len + 1);
		box[len - 1] = 'H';
		v            = above + len;
		if (!ETE_MenuWord(&v, "+", 1) || !ETE_MenuWord(&v, box, len) || !ETE_MenuWord(&v, "+", 1)
		    || !ETE_MenuWord(&v, ETE_MENU_PAD, (int)strlen(ETE_MENU_PAD)) || !ETE_MenuWord(&v, ")", 1))
		{
			return qfalse;
		}
		v = ETE_MenuDefine(src, box, len);
		if (!v || strncmp(v, ETE_MENU_BOX, strlen(ETE_MENU_BOX)))
		{
			return qfalse;
		}
		v += strlen(ETE_MENU_BOX);
		if (*v < '0' || *v > '9')
		{
			return qfalse;
		}
		bottom  += 4 + 12 * (atoi(v) + 1) + 4;
		name     = above;
		name_len = len;
	}
	return qfalse;
}

/* is our line in the text already */
static qboolean ETE_MenuHas(const char *src, const ete_menu_line_t *ours)
{
	return (qboolean)(strstr(src, va("\"%s\"", ours->cvar)) != NULL);
}

/* the text with that line of ours (malloc'd, its length in *out_len), or NULL to leave it as it is */
static char *ETE_MenuPatch(const char *src, int len, const ete_menu_line_t *ours, int *out_len)
{
	const char *cvar = NULL, *line, *end, *row, *name, *digits, *label, *label_end, *s;
	char       box[MAX_QPATH], num[16], insert[512], eol[3];
	int        name_len, num_digits, n, k = -1, moved = 0, size, i, o, from;
	char       *out;

	ete_menu_num_edits = 0;
	if (ETE_MenuHas(src, ours))
	{
		return NULL;    /* (a menu with its own line already) */
	}

	/* ET's own line, one only (in that box, if one is named):
	   YESNO(..., SUBWINDOW_OPTION_COMPUTE_Y(<BOX>_Y, n), ..., _("Atmospheric Effects:"), ..., "cg_atmosphericEffects", _("...")) */
	for (s = strstr(src, ours->under); s; s = strstr(s + 1, ours->under))
	{
		if (ours->box)
		{
			for (line = s; line > src && line[-1] != '\n'; line--)
			{
			}
			row = strstr(line, ETE_MENU_ROW);
			if (!row || row > s || !ETE_MenuRow(row + strlen(ETE_MENU_ROW), &name, &name_len, &digits, &num_digits)
			    || name_len != (int)strlen(ours->box) || strncmp(name, ours->box, name_len))
			{
				continue;
			}
		}
		if (cvar)
		{
			return NULL;
		}
		cvar = s;
	}
	if (!cvar)
	{
		return NULL;
	}
	for (line = cvar; line > src && line[-1] != '\n'; line--)
	{
	}
	end = strchr(cvar, '\n');
	end = end ? end + 1 : src + len;
	if (strncmp(ETE_MenuSpaces(line), "YESNO(", 6))
	{
		return NULL;
	}
	row = strstr(line, ETE_MENU_ROW);
	if (!row || row > cvar || !ETE_MenuRow(row + strlen(ETE_MENU_ROW), &name, &name_len, &digits, &num_digits)
	    || name_len < 3 || name_len >= (int)sizeof(box) || strncmp(name + name_len - 2, "_Y", 2))
	{
		return NULL;
	}
	n = atoi(digits);
	label = strstr(digits, "_(\"");
	if (!label || label > cvar)
	{
		return NULL;
	}
	label_end = strstr(label + 3, "\")");
	if (!label_end || label_end > cvar)
	{
		return NULL;
	}
	label_end += 2;

	/* the box: #define <BOX>_H SUBWINDOW_OPTION_COMPUTE_H(k), one row more */
	Q_strncpyz(box, name, name_len + 1);
	box[name_len - 1] = 'H';
	for (s = ETE_MenuNextDefine(src, src); s; s = ETE_MenuNextDefine(src, s + 1))
	{
		const char *p = ETE_MenuSpaces(s + 7);

		if (strncmp(p, box, name_len) || ETE_MenuIsName(p[name_len]))
		{
			continue;
		}
		p = ETE_MenuSpaces(p + name_len);
		if (strncmp(p, ETE_MENU_BOX, strlen(ETE_MENU_BOX)))
		{
			return NULL;
		}
		p += strlen(ETE_MENU_BOX);
		{
			const char *q = p;

			while (*q >= '0' && *q <= '9')
			{
				q++;
			}
			if (q == p || q - p > 3 || *ETE_MenuSpaces(q) != ')' || k >= 0)
			{
				return NULL;
			}
			k = atoi(p);
			Com_sprintf(num, sizeof(num), "%d", k + 1);
			if (!ETE_MenuEdit((int)(p - src), (int)(q - p), num))
			{
				return NULL;
			}
		}
	}
	if (k < n || (ours->box && !ETE_MenuFits(src, name, name_len, k + 1)))
	{
		return NULL;
	}

	/* every row of the box below ET's line one down */
	for (s = strstr(src, ETE_MENU_ROW); s; s = strstr(s + 1, ETE_MENU_ROW))
	{
		const char *rn, *rd;
		int        rn_len, rd_len, m;

		if (!ETE_MenuRow(s + strlen(ETE_MENU_ROW), &rn, &rn_len, &rd, &rd_len) || rn_len != name_len
		    || strncmp(rn, name, name_len))
		{
			continue;
		}
		m = atoi(rd);
		if (m > n)
		{
			Com_sprintf(num, sizeof(num), "%d", m + 1);
			if (!ETE_MenuEdit((int)(rd - src), rd_len, num))
			{
				return NULL;
			}
			moved++;
		}
	}

	/* the new line, after ET's: its start (the X, the row one down, the width
	   and height, its label's font as ET's line has them) and our cvar */
	if (end[-1] != '\n')
	{
		return NULL;    /* (the file's last line: not where it is) */
	}
	Q_strncpyz(eol, end - 2 >= line && end[-2] == '\r' ? "\r\n" : "\n", sizeof(eol));
	if ((label - line) + (cvar - label_end)
	    + (int)(strlen(ours->label) + strlen(ours->cvar) + strlen(ours->help)) + 40 >= (int)sizeof(insert))
	{
		return NULL;
	}
	Com_sprintf(insert, sizeof(insert), "%.*s%d%.*s_(\"%s\")%.*s\"%s\", _(\"%s\"))%s",
	            (int)(digits - line), line, n + 1, (int)(label - (digits + num_digits)), digits + num_digits,
	            ours->label, (int)(cvar - label_end), label_end, ours->cvar, ours->help, eol);
	if (!ETE_MenuEdit((int)(end - src), 0, insert))
	{
		return NULL;
	}

	/* the text with the edits, in order */
	qsort(ete_menu_edits, ete_menu_num_edits, sizeof(ete_menu_edits[0]), ETE_MenuEditOrder);
	size = len + 1;
	for (i = 0; i < ete_menu_num_edits; i++)
	{
		size += (int)strlen(ete_menu_edits[i].text);
	}
	out = (char *)malloc(size);
	if (!out)
	{
		return NULL;
	}
	for (i = 0, o = 0, from = 0; i < ete_menu_num_edits; i++)
	{
		const ete_menu_edit_t *e = &ete_menu_edits[i];
		int                   l  = (int)strlen(e->text);

		if (e->at < from)
		{
			free(out);
			return NULL;    /* (two edits over one place) */
		}
		memcpy(out + o, src + from, e->at - from);
		o += e->at - from;
		memcpy(out + o, e->text, l);
		o   += l;
		from = e->at + e->len;
	}
	memcpy(out + o, src + from, len - from);
	o       += len - from;
	out[o]   = '\0';
	*out_len = o;
	Com_DPrintf("etl_menu: %s: \"%s\" (%s) under row %d, %d rows moved down\n", ETE_MENU_FILE, ours->label,
	            ours->cvar, n, moved);
	return out;
}

script_t *ETE_LoadScriptFile(const char *filename)
{
	script_t   *script = LoadScriptFile(filename);
	const int  want    = (int)strlen(ETE_MENU_FILE);
	int        have, len, i;
	char       *text = NULL, *next, left[128];
	qboolean   known = qfalse;
	script_t   *again;

	if (!script || !filename)
	{
		return script;
	}
	have = (int)strlen(filename);
	if (have < want || Q_stricmp(filename + have - want, ETE_MENU_FILE)
	    || (have > want && filename[have - want - 1] != '/' && filename[have - want - 1] != '\\'))
	{
		return script;
	}

	/* each line by itself, on the text as the one before left it */
	len     = script->length;
	left[0] = '\0';
	for (i = 0; i < ETE_MENU_LINES; i++)
	{
		const ete_menu_line_t *ours = &ete_menu_lines[i];
		const char            *src  = text ? text : script->buffer;

		if (strstr(src, ours->under))
		{
			known = qtrue;
		}
		if (ETE_MenuHas(src, ours))
		{
			continue;
		}
		next = ETE_MenuPatch(src, len, ours, &len);
		if (next)
		{
			free(text);
			text = next;
			continue;
		}
		Q_strcat(left, sizeof(left), va("%s\"%s\"", left[0] ? " and " : "", ours->label));
	}
	if (left[0])
	{
		/* (stock ET 2.60's own menu, etmain/pak0.pk3, has neither of ET's lines:
		   a pure server's connection reads it before the mod's pk3 is in the path) */
		if (known)
		{
			Com_Printf("etl_menu: %s %swithout %s: not the menu it is made for\n", ETE_MENU_FILE,
			           text ? "" : "left as it is, ", left);
		}
		else
		{
			Com_DPrintf("etl_menu: %s left as it is (none of the lines ours go under)\n", ETE_MENU_FILE);
		}
	}
	if (!text)
	{
		return script;
	}
	again = LoadScriptMemory(text, len, script->filename);
	free(text);
	if (!again)
	{
		return script;
	}
	FreeScript(script);
	return again;
}
