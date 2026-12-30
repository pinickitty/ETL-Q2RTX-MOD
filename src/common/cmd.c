/*
Copyright (C) 1997-2001 Id Software, Inc.

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program; if not, write to the Free Software Foundation, Inc.,
51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
*/
// cmd.c -- Quake script command processing module

#include "shared/shared.h"
#include "shared/list.h"
#include "common/cmd.h"
#include "common/common.h"
#include "common/cvar.h"
#include "common/error.h"
#include "common/files.h"
#include "common/prompt.h"
#include "common/utils.h"
#include "client/client.h"

#ifdef _WINDOWS
#include <Windows.h>
#endif

#define Cmd_Malloc(size)        Z_TagMalloc(size, TAG_CMD)
#define Cmd_CopyString(string)  Z_TagCopyString(string, TAG_CMD)

/*
=============================================================================

                        COMMAND BUFFER

=============================================================================
*/

char            cmd_buffer_text[CMD_BUFFER_SIZE];
cmdbuf_t        cmd_buffer;

// points to the buffer current command is executed from
cmdbuf_t        *cmd_current;

// Whether the current "spawnpoint" section applies - see Cmd_Spawnpoint_f.
// Cleared while the lines being executed are inside a section that was ruled
// out.  Cbuf_Execute sets it back when the buffer runs dry, which both scopes a
// cfg's sections to that cfg and makes an unterminated one impossible to wedge
// the console with.
static bool cmd_spawnpoint_section = true;

/*
============
Cmd_Wait_f

Causes execution of the remainder of the command buffer to be delayed until
next frame.  This allows commands like:
bind g "impulse 5 ; +attack ; wait ; -attack ; impulse 2"
============
*/
static void Cmd_Wait_f(void)
{
    int count = atoi(Cmd_Argv(1));
    cmd_current->waitCount += max(count, 1);
}

/*
============
Cbuf_Init
============
*/
void Cbuf_Init(void)
{
    memset(&cmd_buffer, 0, sizeof(cmd_buffer));
    cmd_buffer.from = FROM_CONSOLE;
    cmd_buffer.text = cmd_buffer_text;
    cmd_buffer.maxsize = sizeof(cmd_buffer_text);
    cmd_buffer.exec = Cmd_ExecuteString;
}

/*
============
Cbuf_AddText

Adds command text at the end of the buffer
============
*/
void Cbuf_AddText(cmdbuf_t *buf, const char *text)
{
    size_t l = strlen(text);

    if (buf->cursize + l > buf->maxsize) {
        Com_WPrintf("%s: overflow\n", __func__);
        return;
    }
    memcpy(buf->text + buf->cursize, text, l);
    buf->cursize += l;
}

/*
============
Cbuf_InsertText

Adds command text at the beginning of command buffer.
Adds a \n to the text.
============
*/
void Cbuf_InsertText(cmdbuf_t *buf, const char *text)
{
    size_t l = strlen(text);

// add the entire text of the file
    if (!l) {
        return;
    }
    if (buf->cursize + l + 1 > buf->maxsize) {
        Com_WPrintf("%s: overflow\n", __func__);
        return;
    }

    memmove(buf->text + l + 1, buf->text, buf->cursize);
    memcpy(buf->text, text, l);
    buf->text[l] = '\n';
    buf->cursize += l + 1;
}

/*
============
Cbuf_Execute
============
*/
void Cbuf_Execute(cmdbuf_t *buf)
{
    int     i;
    char    *text;
    char    line[MAX_STRING_CHARS];
    int     quotes;

    while (buf->cursize) {
        if (buf->waitCount > 0) {
            // skip out while text still remains in buffer, leaving it
            // for next frame (counter is decremented externally now)
            return;
        }

// find a \n or ; line break
        text = buf->text;

        quotes = 0;
        for (i = 0; i < buf->cursize; i++) {
            if (text[i] == '"')
                quotes++;
            if (!(quotes & 1) && text[i] == ';')
                break;    // don't break if inside a quoted string
            if (text[i] == '\n')
                break;
        }

        // check for overflow
        i = min(i, sizeof(line) - 1);
        memcpy(line, text, i);
        line[i] = 0;

// delete the text from the command buffer and move remaining commands down
// this is necessary because commands (exec, alias) can insert data at the
// beginning of the text buffer
        if (i == buf->cursize) {
            buf->cursize = 0;
        } else {
            i++;
            buf->cursize -= i;
            memmove(text, text + i, buf->cursize);
        }

// execute the command line
        cmd_current = buf;
        buf->exec(buf, line);
    }

    buf->aliasCount = 0;        // don't allow infinite alias loops

    // The buffer has run dry, so whatever cfg opened a "spawnpoint" section is
    // done with; the next thing through here is unrelated - a line the player
    // typed, most likely.  A "wait" leaves text behind and so does NOT land
    // here, which is what lets a section span one.
    cmd_spawnpoint_section = true;
}

/*
==============================================================================

                        SCRIPT COMMANDS

==============================================================================
*/

#define ALIAS_HASH_SIZE    64

#define FOR_EACH_ALIAS_HASH(alias, hash) \
    LIST_FOR_EACH(cmdalias_t, alias, &cmd_aliasHash[hash], hashEntry)
#define FOR_EACH_ALIAS(alias) \
    LIST_FOR_EACH(cmdalias_t, alias, &cmd_alias, listEntry)

typedef struct cmdalias_s {
    list_t  hashEntry;
    list_t  listEntry;
    char    *value;
    char    name[1];
} cmdalias_t;

static list_t   cmd_alias;
static list_t   cmd_aliasHash[ALIAS_HASH_SIZE];

/*
===============
Cmd_AliasFind
===============
*/
static cmdalias_t *Cmd_AliasFind(const char *name)
{
    unsigned hash;
    cmdalias_t *alias;

    hash = Com_HashString(name, ALIAS_HASH_SIZE);
    FOR_EACH_ALIAS_HASH(alias, hash) {
        if (!strcmp(name, alias->name)) {
            return alias;
        }
    }

    return NULL;
}

char *Cmd_AliasCommand(const char *name)
{
    cmdalias_t *a;

    a = Cmd_AliasFind(name);
    if (!a) {
        return NULL;
    }

    return a->value;
}

void Cmd_AliasSet(const char *name, const char *cmd)
{
    cmdalias_t  *a;
    unsigned    hash;
    size_t      len;

    // if the alias already exists, reuse it
    a = Cmd_AliasFind(name);
    if (a) {
        Z_Free(a->value);
        a->value = Cmd_CopyString(cmd);
        return;
    }

    len = strlen(name);
    a = Cmd_Malloc(sizeof(cmdalias_t) + len);
    memcpy(a->name, name, len + 1);
    a->value = Cmd_CopyString(cmd);

    List_Append(&cmd_alias, &a->listEntry);

    hash = Com_HashString(name, ALIAS_HASH_SIZE);
    List_Append(&cmd_aliasHash[hash], &a->hashEntry);
}

void Cmd_Alias_g(genctx_t *ctx)
{
    cmdalias_t *a;

    FOR_EACH_ALIAS(a)
        Prompt_AddMatch(ctx, a->name);
}


/*
===============
Cmd_Alias_f

Creates a new command that executes a command string (possibly ; seperated)
===============
*/
void Cmd_Alias_f(void)
{
    cmdalias_t  *a;
    char        *s, *cmd;

    if (Cmd_Argc() < 2) {
        if (LIST_EMPTY(&cmd_alias)) {
            Com_Printf("No alias commands registered.\n");
            return;
        }
        Com_Printf("Registered alias commands:\n");
        FOR_EACH_ALIAS(a) {
            Com_Printf("\"%s\" = \"%s\"\n", a->name, a->value);
        }
        return;
    }

    s = Cmd_Argv(1);
    if (Cmd_Exists(s)) {
        Com_Printf("\"%s\" already defined as a command\n", s);
        return;
    }

    if (Cvar_Exists(s, true)) {
        Com_Printf("\"%s\" already defined as a cvar\n", s);
        return;
    }

    if (Cmd_Argc() < 3) {
        a = Cmd_AliasFind(s);
        if (a) {
            Com_Printf("\"%s\" = \"%s\"\n", a->name, a->value);
        } else {
            Com_Printf("\"%s\" is undefined\n", s);
        }
        return;
    }

    // copy the rest of the command line
    cmd = Cmd_ArgsFrom(2);
    Cmd_AliasSet(s, cmd);
}

static void Cmd_UnAlias_f(void)
{
    static const cmd_option_t options[] = {
        { "h", "help", "display this message" },
        { "a", "all", "delete everything" },
        { NULL }
    };
    char *s;
    cmdalias_t *a, *n;
    unsigned hash;
    int c;

    while ((c = Cmd_ParseOptions(options)) != -1) {
        switch (c) {
        case 'h':
            Com_Printf("Usage: %s [-ha] [name]\n", Cmd_Argv(0));
            Cmd_PrintHelp(options);
            return;
        case 'a':
            LIST_FOR_EACH_SAFE(cmdalias_t, a, n, &cmd_alias, listEntry) {
                Z_Free(a->value);
                Z_Free(a);
            }
            for (hash = 0; hash < ALIAS_HASH_SIZE; hash++) {
                List_Init(&cmd_aliasHash[hash]);
            }
            List_Init(&cmd_alias);
            Com_Printf("Removed all alias commands.\n");
            return;
        default:
            return;
        }
    }

    if (!cmd_optarg[0]) {
        Com_Printf("Missing alias name.\n"
                   "Try %s --help for more information.\n",
                   Cmd_Argv(0));
        return;
    }

    s = Cmd_Argv(1);
    a = Cmd_AliasFind(s);
    if (!a) {
        Com_Printf("\"%s\" is undefined.\n", s);
        return;
    }

    List_Remove(&a->listEntry);
    List_Remove(&a->hashEntry);

    Z_Free(a->value);
    Z_Free(a);
}

#if USE_CLIENT
void Cmd_WriteAliases(qhandle_t f)
{
    cmdalias_t *a;

    FOR_EACH_ALIAS(a) {
        FS_FPrintf(f, "alias \"%s\" \"%s\"\n", a->name, a->value);
    }
}
#endif

static void Cmd_Alias_c(genctx_t *ctx, int argnum)
{
    if (argnum == 1) {
        Cmd_Alias_g(ctx);
    } else {
        Com_Generic_c(ctx, argnum - 2);
    }
}

static void Cmd_UnAlias_c(genctx_t *ctx, int argnum)
{
    if (argnum == 1) {
        Cmd_Alias_g(ctx);
    }
}

/*
=============================================================================

MESSAGE TRIGGERS

=============================================================================
*/

#define FOR_EACH_TRIGGER(trig) \
    LIST_FOR_EACH(cmd_trigger_t, trig, &cmd_triggers, entry)
#define FOR_EACH_TRIGGER_SAFE(trig, next) \
    LIST_FOR_EACH_SAFE(cmd_trigger_t, trig, next, &cmd_triggers, entry)

typedef struct {
    list_t  entry;
    char    *match;
    char    *command;
} cmd_trigger_t;

static list_t    cmd_triggers;

static cmd_trigger_t *find_trigger(const char *command, const char *match)
{
    cmd_trigger_t *trigger;

    FOR_EACH_TRIGGER(trigger) {
        if (!strcmp(trigger->command, command) && !strcmp(trigger->match, match)) {
            return trigger;
        }
    }

    return NULL;
}

static void list_triggers(void)
{
    cmd_trigger_t *trigger;

    if (LIST_EMPTY(&cmd_triggers)) {
        Com_Printf("No current message triggers\n");
        return;
    }

    Com_Printf("Current message triggers:\n");
    FOR_EACH_TRIGGER(trigger) {
        Com_Printf("\"%s\" = \"%s\"\n", trigger->command, trigger->match);
    }
}

/*
============
Cmd_Trigger_f
============
*/
static void Cmd_Trigger_f(void)
{
    cmd_trigger_t *trigger;
    const char *command, *match;
    size_t cmdlen, matchlen;

    if (Cmd_Argc() == 1) {
        list_triggers();
        return;
    }

    if (Cmd_Argc() < 3) {
        Com_Printf("Usage: %s <command> <match>\n", Cmd_Argv(0));
        return;
    }

    command = Cmd_Argv(1);
    match = Cmd_ArgsFrom(2);

    // don't create the same trigger twice
    if (find_trigger(command, match)) {
        return;
    }

    cmdlen = strlen(command) + 1;
    matchlen = strlen(match) + 1;
    if (matchlen < 4) {
        Com_Printf("Match string is too short\n");
        return;
    }

    trigger = Z_Malloc(sizeof(*trigger) + cmdlen + matchlen);
    trigger->command = (char *)(trigger + 1);
    trigger->match = trigger->command + cmdlen;
    memcpy(trigger->command, command, cmdlen);
    memcpy(trigger->match, match, matchlen);
    List_Append(&cmd_triggers, &trigger->entry);
}

static void Cmd_UnTrigger_f(void)
{
    cmd_trigger_t *trigger, *next;
    const char *command, *match;

    if (Cmd_Argc() == 1) {
        list_triggers();
        return;
    }

    if (LIST_EMPTY(&cmd_triggers)) {
        Com_Printf("No current message triggers\n");
        return;
    }

    if (Cmd_Argc() == 2) {
        if (!Q_stricmp(Cmd_Argv(1), "all")) {
            int count = 0;

            FOR_EACH_TRIGGER_SAFE(trigger, next) {
                Z_Free(trigger);
                count++;
            }

            Com_Printf("Removed %d trigger%s\n", count, count == 1 ? "" : "s");
            List_Init(&cmd_triggers);
            return;
        }

        Com_Printf("Usage: %s <command> <match>\n", Cmd_Argv(0));
        return;
    }

    command = Cmd_Argv(1);
    match = Cmd_ArgsFrom(2);

    trigger = find_trigger(command, match);
    if (!trigger) {
        Com_Printf("Can't find trigger \"%s\" = \"%s\"\n", command, match);
        return;
    }

    List_Remove(&trigger->entry);
    Z_Free(trigger);
}

/*
============
Cmd_ExecTrigger
============
*/
void Cmd_ExecTrigger(const char *string)
{
    cmd_trigger_t *trigger;
    char *match;

    // execute matching triggers
    FOR_EACH_TRIGGER(trigger) {
        match = Cmd_MacroExpandString(trigger->match, false);
        if (match && Com_WildCmp(match, string)) {
            Cbuf_AddText(&cmd_buffer, trigger->command);
            Cbuf_AddText(&cmd_buffer, "\n");
        }
    }
}

/*
=============================================================================

                    BRANCHING

=============================================================================
*/

/*
============
Cmd_If_f
============
*/
static void Cmd_If_f(void)
{
    char *a, *b, *op;
    bool numeric;
    bool matched;
    int i, j;

    if (Cmd_Argc() < 5) {
        Com_Printf("Usage: if <expr> <op> <expr> [then] <command> [else <command>]\n");
        return;
    }

    a = Cmd_Argv(1);
    op = Cmd_Argv(2);
    b = Cmd_Argv(3);

    numeric = COM_IsFloat(a) && COM_IsFloat(b);
    if (!strcmp(op, "==")) {
        matched = numeric ? atof(a) == atof(b) : !strcmp(a, b);
    } else if (!strcmp(op, "!=") || !strcmp(op, "<>")) {
        matched = numeric ? atof(a) != atof(b) : strcmp(a, b);
    } else if (!strcmp(op, "<")) {
        if (!numeric) {
error:
            Com_Printf("Can't use '%s' with non-numeric expression(s)\n", op);
            return;
        }
        matched = atof(a) < atof(b);
    } else if (!strcmp(op, "<=")) {
        if (!numeric)
            goto error;
        matched = atof(a) <= atof(b);
    } else if (!strcmp(op, ">")) {
        if (!numeric)
            goto error;
        matched = atof(a) > atof(b);
    } else if (!strcmp(op, ">=")) {
        if (!numeric)
            goto error;
        matched = atof(a) >= atof(b);
    } else if (!Q_stricmp(op, "isin")) {
        matched = strstr(b, a) != NULL;
    } else if (!Q_stricmp(op, "!isin")) {
        matched = strstr(b, a) == NULL;
    } else if (!Q_stricmp(op, "isini")) {
        matched = Q_stristr(b, a) != NULL;
    } else if (!Q_stricmp(op, "!isini")) {
        matched = Q_stristr(b, a) == NULL;
    } else if (!Q_stricmp(op, "eq")) {
        matched = !Q_stricmp(a, b);
    } else if (!Q_stricmp(op, "ne")) {
        matched = Q_stricmp(a, b);
    } else {
        Com_Printf("Unknown operator '%s'\n", op);
        Com_Printf("Valid are: ==, != or <>, <, <=, >, >=, [!]isin[i], eq, ne\n");
        return;
    }

    // skip over optional 'then'
    i = 4;
    if (!Q_stricmp(Cmd_Argv(i), "then")) {
        i++;
    }

    // scan out branch 1 argument range
    for (j = i; i < Cmd_Argc(); i++) {
        if (!Q_stricmp(Cmd_Argv(i), "else")) {
            break;
        }
    }

    if (matched) {
        // execute branch 1
        if (i > j) {
            Cbuf_InsertText(cmd_current, Cmd_ArgsRange(j, i - 1));
        }
    } else {
        // execute branch 2
        if (++i < Cmd_Argc()) {
            Cbuf_InsertText(cmd_current, Cmd_ArgsFrom(i));
        }
    }
}

/*
============
Cmd_OpenURL_f
============
*/
static void Cmd_OpenURL_f(void)
{
	if (Cmd_Argc() != 2)
	{
		Com_Printf("openurl expects a single argument that is the URL to open");
		return;
	}

	const char* url = Cmd_Argv(1);
	if (Q_stricmpn(url, "http://", 7) && Q_stricmpn(url, "https://", 8))
	{
		Com_Printf("the URL must start with http:// or https://");
		return;
	}


#ifdef __linux__
    pid_t pid = fork();
    if (pid == 0) {
	const char* args[] = { "xdg-open", url, NULL};
	execv("/usr/bin/xdg-open", (char* const*)args);
	exit(0);
    }
#elif _WINDOWS
	ShellExecuteA(0, 0, url, 0, 0, SW_SHOW);
#endif
}

/*
=============================================================================

                    MACRO EXECUTION

=============================================================================
*/

#define MACRO_HASH_SIZE    64

static cmd_macro_t  *cmd_macros;
static cmd_macro_t  *cmd_macroHash[MACRO_HASH_SIZE];

/*
============
Cmd_FindMacro
============
*/
cmd_macro_t *Cmd_FindMacro(const char *name)
{
    cmd_macro_t *macro;
    unsigned hash;

    hash = Com_HashString(name, MACRO_HASH_SIZE);
    for (macro = cmd_macroHash[hash]; macro; macro = macro->hashNext) {
        if (!strcmp(macro->name, name)) {
            return macro;
        }
    }

    return NULL;
}

void Cmd_Macro_g(genctx_t *ctx)
{
    cmd_macro_t *m;

    for (m = cmd_macros; m; m = m->next)
        Prompt_AddMatch(ctx, m->name);
}

/*
============
Cmd_AddMacro
============
*/
void Cmd_AddMacro(const char *name, xmacro_t function)
{
    cmd_macro_t *macro;
    unsigned hash;

// fail if the macro is a variable name
    if (Cvar_Exists(name, false)) {
        Com_WPrintf("%s: %s already defined as a cvar\n", __func__, name);
        return;
    }

// fail if the macro already exists
    macro = Cmd_FindMacro(name);
    if (macro) {
        if (macro->function != function) {
            Com_WPrintf("%s: %s already defined\n", __func__, name);
        }
        return;
    }

    macro = Cmd_Malloc(sizeof(cmd_macro_t));
    macro->name = name;
    macro->function = function;
    macro->next = cmd_macros;
    cmd_macros = macro;

    hash = Com_HashString(name, MACRO_HASH_SIZE);
    macro->hashNext = cmd_macroHash[hash];
    cmd_macroHash[hash] = macro;
}


/*
=============================================================================

                    COMMAND EXECUTION

=============================================================================
*/

#define CMD_HASH_SIZE    128

#define FOR_EACH_CMD_HASH(cmd, hash) \
    LIST_FOR_EACH(cmd_function_t, cmd, &cmd_hash[hash], hashEntry)
#define FOR_EACH_CMD(cmd) \
    LIST_FOR_EACH(cmd_function_t, cmd, &cmd_functions, listEntry)

typedef struct cmd_function_s {
    list_t          hashEntry;
    list_t          listEntry;

    xcommand_t      function;
    xcompleter_t    completer;
    char            *name;
} cmd_function_t;

static list_t   cmd_functions;      // possible commands to execute
static list_t   cmd_hash[CMD_HASH_SIZE];

static int      cmd_argc;
static char     *cmd_argv[MAX_STRING_TOKENS]; // pointers to cmd_data[]
static char     *cmd_null_string = "";

// complete command string, left untouched
static char     cmd_string[MAX_STRING_CHARS];
static int      cmd_string_len;

// offsets of individual tokens into cmd_string
static int      cmd_offsets[MAX_STRING_TOKENS];

// sequence of NULL-terminated, normalized tokens
static char     cmd_data[MAX_STRING_CHARS];

// normalized command arguments
static char     cmd_args[MAX_STRING_CHARS];

int             cmd_optind;
char            *cmd_optarg;
char            *cmd_optopt;

from_t Cmd_From(void)
{
    return cmd_current->from;
}

int Cmd_ArgOffset(int arg)
{
    if (arg < 0) {
        return 0;
    }
    if (arg >= cmd_argc) {
        return cmd_string_len;
    }
    return cmd_offsets[arg];
}

int Cmd_FindArgForOffset(int offset)
{
    int i;

    if (offset > cmd_string_len)
        return cmd_argc;

    for (i = 1; i < cmd_argc; i++) {
        if (offset < cmd_offsets[i]) {
            break;
        }
    }
    return i - 1;
}

/*
============
Cmd_Argc
============
*/
int Cmd_Argc(void)
{
    return cmd_argc;
}

/*
============
Cmd_Argv
============
*/
char *Cmd_Argv(int arg)
{
    if (arg < 0 || arg >= cmd_argc) {
        return cmd_null_string;
    }
    return cmd_argv[arg];
}

/*
============
Cmd_ArgvBuffer
============
*/
size_t Cmd_ArgvBuffer(int arg, char *buffer, size_t size)
{
    return Q_strlcpy(buffer, Cmd_Argv(arg), size);
}

/*
============
Cmd_Args

Returns a single string containing argv(1) to argv(argc()-1)
============
*/
char *Cmd_Args(void)
{
    return Cmd_ArgsFrom(1);
}

char *Cmd_RawArgs(void)
{
    return Cmd_RawArgsFrom(1);
}

char *Cmd_RawString(void)
{
    return cmd_string;
}

/*
============
Cmd_ArgsBuffer
============
*/
size_t Cmd_ArgsBuffer(char *buffer, size_t size)
{
    return Q_strlcpy(buffer, Cmd_Args(), size);
}

/*
============
Cmd_ArgsFrom

Returns a single string containing argv(from) to argv(argc()-1)
============
*/
char *Cmd_ArgsFrom(int from)
{
    return Cmd_ArgsRange(from, cmd_argc - 1);
}

char *Cmd_ArgsRange(int from, int to)
{
    int i;

    if (from < 0 || from >= cmd_argc) {
        return cmd_null_string;
    }

    if (to > cmd_argc - 1) {
        to = cmd_argc - 1;
    }

    cmd_args[0] = 0;
    for (i = from; i < to; i++) {
        strcat(cmd_args, cmd_argv[i]);
        strcat(cmd_args, " ");
    }
    strcat(cmd_args, cmd_argv[i]);

    return cmd_args;
}

char *Cmd_RawArgsFrom(int from)
{
    if (from < 0 || from >= cmd_argc) {
        return cmd_null_string;
    }

    return cmd_string + cmd_offsets[from];
}

void Cmd_Shift(void)
{
    int i;

    if (cmd_argc < 1) {
        return;
    }

    cmd_argc--;
    for (i = 0; i < cmd_argc; i++) {
        cmd_offsets[i] = cmd_offsets[i + 1];
        cmd_argv[i] = cmd_argv[i + 1];
    }

    cmd_offsets[i] = 0;
    cmd_argv[i] = NULL;
}

int Cmd_ParseOptions(const cmd_option_t *opt)
{
    const cmd_option_t *o;
    char *s, *p;

    cmd_optopt = cmd_null_string;

    if (cmd_optind == cmd_argc) {
        cmd_optarg = cmd_null_string;
        return -1; // no more arguments
    }

    s = cmd_argv[cmd_optind];
    if (*s != '-') {
        cmd_optarg = s;
        return -1; // non-option argument
    }
    cmd_optopt = s++;

    if (*s == '-') {
        s++;
        if (*s == 0) {
            if (++cmd_optind < cmd_argc) {
                cmd_optarg = cmd_argv[cmd_optind];
            } else {
                cmd_optarg = cmd_null_string;
            }
            return -1; // special terminator
        }

        // check for long option argument
        if ((p = strchr(s, '=')) != NULL) {
            *p = 0;
        }

        // parse long option
        for (o = opt; o->sh; o++) {
            if (!strcmp(o->lo, s)) {
                break;
            }
        }
        if (!o->sh) {
            goto unknown;
        }

        // parse long option argument
        if (p) {
            if (o->sh[1] != ':') {
                Com_Printf("%s does not take an argument.\n", cmd_argv[cmd_optind]);
                Cmd_PrintHint();
                return '!';
            }
            cmd_optarg = p + 1;
        }
    } else {
        // parse short option
        for (o = opt; o->sh; o++) {
            if (o->sh[0] == *s) {
                break;
            }
        }
        if (!o->sh || s[1]) {
            goto unknown;
        }
        p = NULL;
    }

    // parse option argument
    if (!p && o->sh[1] == ':') {
        if (cmd_optind + 1 == cmd_argc) {
            Com_Printf("Missing argument to %s.\n", cmd_argv[cmd_optind]);
            Cmd_PrintHint();
            return ':';
        }
        cmd_optarg = cmd_argv[++cmd_optind];
    }

    cmd_optind++;
    return o->sh[0];

unknown:
    Com_Printf("Unknown option: %s.\n", cmd_argv[cmd_optind]);
    Cmd_PrintHint();
    return '?';
}

void Cmd_PrintUsage(const cmd_option_t *opt, const char *suffix)
{
    Com_Printf("Usage: %s [-", cmd_argv[0]);
    while (opt->sh) {
        Com_Printf("%c", opt->sh[0]);
        if (opt->sh[1] == ':') {
            Com_Printf(":");
        }
        opt++;
    }
    if (suffix) {
        Com_Printf("] %s\n", suffix);
    } else {
        Com_Printf("]\n");
    }
}

void Cmd_PrintHelp(const cmd_option_t *opt)
{
    char buffer[32];

    Com_Printf("\nAvailable options:\n");
    while (opt->sh) {
        if (opt->sh[1] == ':') {
            Q_concat(buffer, sizeof(buffer), opt->lo, "=<", opt->sh + 2, ">");
        } else {
            Q_strlcpy(buffer, opt->lo, sizeof(buffer));
        }
        Com_Printf("-%c | --%-16.16s | %s\n", opt->sh[0], buffer, opt->help);
        opt++;
    }
    Com_Printf("\n");
}

void Cmd_PrintHint(void)
{
    Com_Printf("Try '%s --help' for more information.\n", cmd_argv[0]);
}

void Cmd_Option_c(const cmd_option_t *opt, xgenerator_t g, genctx_t *ctx, int argnum)
{
    int i;

    for (i = 1; i < argnum; i++) {
        if (!strcmp(cmd_argv[i], "--")) {
            if (g)
                g(ctx);
            return;
        }
    }

    if (ctx->partial[0] != '-' && g) {
        g(ctx);
    } else for (; opt->sh; opt++) {
        Prompt_AddMatch(ctx, va("--%s", opt->lo));
        Prompt_AddMatch(ctx, va("-%c", opt->sh[0]));
    }
}

static char *parse_macro(char *out, const char *in)
{
    // skip leading spaces
    while (*in && *in <= ' ')
        in++;

    if (*in == '{') { // allow ${variable} syntax
        in++;
        if (*in == '$') // allow ${$variable} syntax
            in++;
        while (*in) {
            if (*in == '}') {
                in++;
                break;
            }
            *out++ = *in++;
        }
    } else {
        // parse single word
        while (*in > ' ') {
            if (*in == '$') {   // allow $var$ syntax
                in++;
                break;
            }
            *out++ = *in++;
        }
    }

    *out = 0;
    return (char *)in;
}

static char *expand_positional(const char *buf)
{
    int     arg1, arg2;
    char    *s;

    if (!strcmp(buf, "@"))
        return Cmd_Args();

    // parse {arg1-arg2} format for ranges
    arg1 = strtoul(buf, &s, 10);
    if (s[0] == '-') {
        if (s[1]) {
            arg2 = strtoul(s + 1, &s, 10);
            if (s[0])
                return NULL; // second part is not a number
        } else {
            arg2 = cmd_argc - 1;
        }
        return Cmd_ArgsRange(arg1, arg2);
    }

    if (s[0] == 0)
        return Cmd_Argv(arg1);

    return NULL; // first part is not a number
}

static char *expand_normal(char *buf, int remaining)
{
    cmd_macro_t     *macro;
    cvar_t          *var;

    // check for macros first
    macro = Cmd_FindMacro(buf);
    if (macro) {
        macro->function(buf, remaining);
        return buf;
    }

    // than variables
    var = Cvar_FindVar(buf);
    if (var && !(var->flags & CVAR_PRIVATE))
        return var->string;

    // then keywords
    if (!strcmp(buf, "qt"))
        return strcpy(buf, "\"");

    if (!strcmp(buf, "sc"))
        return strcpy(buf, ";");

    return strcpy(buf, "");
}

/*
======================
Cmd_MacroExpandString
======================
*/
char *Cmd_MacroExpandString(const char *text, bool aliasHack)
{
    int         i, j, k, len, count, remaining;
    bool        inquote;
    char        *end, *scan, *start, *result;
    static char expanded[MAX_STRING_CHARS];
    char        buffer[MAX_STRING_CHARS];

    len = strlen(text);
    if (len >= MAX_STRING_CHARS) {
        Com_Printf("Line exceeded %i chars, discarded.\n", MAX_STRING_CHARS);
        return NULL;
    }

    scan = (char *)text;
    inquote = false;
    count = 0;

    for (i = 0; i < len; i++) {
        if (scan[i] == '"')
            inquote ^= 1;
        if (inquote)
            continue;    // don't expand inside quotes
        if (scan[i] != '$')
            continue;

        // copy off text into static buffer
        if (scan != expanded)
            scan = memcpy(expanded, text, len + 1);

        // scan out the complete macro
        start = scan + i + 1;

        if (*start == 0)
            break;    // end of string

        // allow $$ escape syntax
        if (*start == '$') {
            memmove(scan + i, start, len - i);
            len--;
            continue;
        }
        
        end = parse_macro(buffer, start);
        if (!buffer[0])
            continue;

        k = end - start + 1;
        remaining = MAX_STRING_CHARS - len + k;
        
        result = aliasHack ? expand_positional(buffer) : expand_normal(buffer, remaining);
        if (!result)
            continue;
        
        j = strlen(result);
        if (j >= remaining) {
            Com_Printf("Expanded line exceeded %i chars, discarded.\n", MAX_STRING_CHARS);
            return NULL;
        }

        if (++count == 100) {
            Com_Printf("Macro expansion loop, discarded.\n");
            return NULL;
        }

        memmove(scan + i + j, scan + i + k, len - i - k);
        memcpy(scan + i, result, j);

        // rescan after variable expansion, but not positional or macro expansion
        i += (aliasHack || result == buffer ? j : 0) - 1;
        len += j - k;

        scan[len] = 0;
    }

    if (inquote) {
        Com_Printf("Line has unmatched quote, discarded.\n");
        return NULL;
    }

    return scan;
}

/*
============
Cmd_TokenizeString

Parses the given string into command line tokens.
$Cvars will be expanded unless they are in a quoted token
============
*/
void Cmd_TokenizeString(const char *text, bool macroExpand)
{
    int     i, len;
    char    *data, *dest;

// clear the args from the last string
    for (i = 0; i < cmd_argc; i++) {
        cmd_argv[i] = NULL;
        cmd_offsets[i] = 0;
    }

    cmd_argc = 0;
    cmd_string[0] = 0;
    cmd_string_len = 0;
    cmd_optind = 1;
    cmd_optarg = cmd_optopt = cmd_null_string;

    if (!text[0]) {
        return;
    }

// macro expand the text
    if (macroExpand) {
        text = Cmd_MacroExpandString(text, false);
        if (!text) {
            return;
        }
    }

// strip off any trailing whitespace
    len = strlen(text);
    while (len > 0 && text[len - 1] <= ' ') {
        len--;
    }
    if (len >= MAX_STRING_CHARS) {
        Com_Printf("Line exceeded %i chars, discarded.\n", MAX_STRING_CHARS);
        return;
    }

// copy off text
// use memmove because text may overlap with cmd_string
    memmove(cmd_string, text, len);
    cmd_string[len] = 0;
    cmd_string_len = len;

    dest = cmd_data;
    data = cmd_string;
    while (cmd_argc < MAX_STRING_TOKENS) {
// skip whitespace up to a /n
        while (*data <= ' ') {
            if (*data == 0) {
                return; // end of text
            }
            if (*data == '\n') {
                return; // a newline seperates commands in the buffer
            }
            data++;
        }

// add new argument
        cmd_offsets[cmd_argc] = data - cmd_string;
        cmd_argv[cmd_argc] = dest;
        cmd_argc++;

// parse quoted string
        if (*data == '\"') {
            data++;
            while (*data != '\"') {
                if (*data == 0) {
                    *dest = 0;
                    return; // end of data
                }
                *dest++ = *data++;
            }
            data++;
            *dest++ = 0;
            continue;
        }

// parse reqular token
        while (*data > ' ') {
            if (*data == '\"') {
                break;
            }
            *dest++ = *data++;
        }
        *dest++ = 0;
    }
}

/*
============
Cmd_Find
============
*/
static cmd_function_t *Cmd_Find(const char *name)
{
    cmd_function_t *cmd;
    unsigned hash;

    hash = Com_HashString(name, CMD_HASH_SIZE);
    FOR_EACH_CMD_HASH(cmd, hash) {
        if (!strcmp(cmd->name, name)) {
            return cmd;
        }
    }

    return NULL;
}

static void Cmd_LinkCommand(cmd_function_t *cmd)
{
    cmd_function_t *cur;
    unsigned hash;

    FOR_EACH_CMD(cur)
        if (strcmp(cmd->name, cur->name) < 0)
            break;
    List_Append(&cur->listEntry, &cmd->listEntry);

    hash = Com_HashString(cmd->name, CMD_HASH_SIZE);
    List_Append(&cmd_hash[hash], &cmd->hashEntry);
}

static void Cmd_RegCommand(const cmdreg_t *reg)
{
    cmd_function_t *cmd;

// fail if the command is a variable name
    if (Cvar_Exists(reg->name, false)) {
        Com_WPrintf("%s: %s already defined as a cvar\n", __func__, reg->name);
        return;
    }

// fail if the command already exists
    cmd = Cmd_Find(reg->name);
    if (cmd) {
        if (cmd->function) {
            Com_WPrintf("%s: %s already defined\n", __func__, reg->name);
            return;
        }
        cmd->function = reg->function;
        cmd->completer = reg->completer;
        return;
    }

    cmd = Cmd_Malloc(sizeof(*cmd));
    cmd->name = (char *)reg->name;
    cmd->function = reg->function;
    cmd->completer = reg->completer;

    Cmd_LinkCommand(cmd);
}

/*
============
Cmd_AddCommand
============
*/
void Cmd_AddCommand(const char *name, xcommand_t function)
{
    cmdreg_t reg = { .name = name, .function = function };
    Cmd_RegCommand(&reg);
}

void Cmd_Register(const cmdreg_t *reg)
{
    for (; reg->name; reg++)
        Cmd_RegCommand(reg);
}

void Cmd_Deregister(const cmdreg_t *reg)
{
    for (; reg->name; reg++)
        Cmd_RemoveCommand(reg->name);
}

/*
============
Cmd_RemoveCommand
============
*/
void Cmd_RemoveCommand(const char *name)
{
    cmd_function_t *cmd;

    cmd = Cmd_Find(name);
    if (!cmd) {
        Com_DPrintf("%s: %s not added\n", __func__, name);
        return;
    }

    List_Remove(&cmd->listEntry);
    List_Remove(&cmd->hashEntry);
    Z_Free(cmd);
}

/*
============
Cmd_Exists
============
*/
bool Cmd_Exists(const char *name)
{
    return Cmd_Find(name);
}

xcommand_t Cmd_FindFunction(const char *name)
{
    cmd_function_t *cmd = Cmd_Find(name);

    return cmd ? cmd->function : NULL;
}

xcompleter_t Cmd_FindCompleter(const char *name)
{
    cmd_function_t *cmd = Cmd_Find(name);

    return cmd ? cmd->completer : NULL;
}

void Cmd_Command_g(genctx_t *ctx)
{
    cmd_function_t *cmd;

    FOR_EACH_CMD(cmd)
        Prompt_AddMatch(ctx, cmd->name);
}

static bool fair_lock_refuses_command(void);    // (fair play online: Cmd_FairLock below)

void Cmd_ExecuteCommand(cmdbuf_t *buf)
{
    cmd_function_t  *cmd;
    cmdalias_t      *a;
    cvar_t          *v;
    char            *text;

    // execute the command line
    if (!cmd_argc) {
        return;         // no tokens
    }

    cmd_current = buf;

    // Inside a "spawnpoint" section that does not match the entrance the player
    // used, nothing runs but the section markers themselves.  See Cmd_Spawnpoint_f.
    if (!cmd_spawnpoint_section && Q_stricmp(cmd_argv[0], "spawnpoint"))
        return;

    // check functions
    cmd = Cmd_Find(cmd_argv[0]);
    if (cmd) {
        if (cmd->function) {
            if (fair_lock_refuses_command())
                return;     // a command that changes the picture, while online
            cmd->function();
        } else if (!CL_ForwardToServer()) {
            Com_Printf("Can't \"%s\", not connected\n", cmd_argv[0]);
        }
        return;
    }

    // check aliases
    a = Cmd_AliasFind(cmd_argv[0]);
    if (a) {
        if (buf->aliasCount >= ALIAS_LOOP_COUNT) {
            Com_WPrintf("Runaway alias loop\n");
            return;
        }
        text = Cmd_MacroExpandString(a->value, true);
        if (text) {
            buf->aliasCount++;
            Cbuf_InsertText(buf, text);
        }
        return;
    }

    // check variables
    v = Cvar_FindVar(cmd_argv[0]);
    if (v) {
        Cvar_Command(v);
        return;
    }

    // send it as a server command if we are connected
    if (!CL_ForwardToServer()) {
        Com_Printf("Unknown command \"%s\"\n", cmd_argv[0]);
    }
}

/*
============
Cmd_ExecuteString

A complete command line has been parsed, so try to execute it
============
*/
void Cmd_ExecuteString(cmdbuf_t *buf, const char *text)
{
    Cmd_TokenizeString(text, true);
    Cmd_ExecuteCommand(buf);
}

int Cmd_ExecuteFile(const char *path, unsigned flags)
{
    char *f;
    int len, ret;
    cmdbuf_t *buf;

    len = FS_LoadFileEx(path, (void **)&f, flags, TAG_FILESYSTEM);
    if (!f) {
        return len;
    }

    // check for binary file
    if (memchr(f, 0, len)) {
        ret = Q_ERR_INVALID_FORMAT;
        goto finish;
    }

    // sanity check file size after stripping off comments
    len = COM_Compress(f);
    if (len > CMD_BUFFER_SIZE) {
        ret = Q_ERR(EFBIG);
        goto finish;
    }

    // FIXME: always insert into main command buffer,
    // no matter where command came from?
    buf = &cmd_buffer;

    // check for exec loop
    if (++buf->aliasCount > ALIAS_LOOP_COUNT) {
        ret = Q_ERR_RUNAWAY_LOOP;
        goto finish;
    }

    // check for overflow
    if (buf->cursize + len + 1 > buf->maxsize) {
        ret = Q_ERR_STRING_TRUNCATED;
        goto finish;
    }

    // everything ok, execute it
    Com_Printf("Execing %s\n", path);
    Cbuf_InsertText(buf, f);
    ret = Q_ERR_SUCCESS;

finish:
    FS_FreeFile(f);
    return ret;
}

/*
===============
Cmd_Exec_f
===============
*/
static void Cmd_Exec_f(void)
{
    char    buffer[MAX_QPATH];
    int     ret;

    if (Cmd_Argc() != 2) {
        Com_Printf("%s <filename> : execute a script file\n", Cmd_Argv(0));
        return;
    }

    if (FS_NormalizePathBuffer(buffer, Cmd_Argv(1), sizeof(buffer)) >= sizeof(buffer)) {
        ret = Q_ERR(ENAMETOOLONG);
        goto fail;
    }

    if (buffer[0] == 0) {
        ret = Q_ERR_NAMETOOSHORT;
        goto fail;
    }

    ret = Cmd_ExecuteFile(buffer, 0);

    // try with .cfg extension
    if (ret == Q_ERR(ENOENT) && COM_CompareExtension(buffer, ".cfg") && strlen(buffer) < sizeof(buffer) - 4) {
        strcat(buffer, ".cfg");
        ret = Cmd_ExecuteFile(buffer, 0);
    }

fail:
    if (ret) {
        Com_Printf("Couldn't exec %s: %s\n", buffer, Q_ErrorString(ret));
    }
}

void Cmd_Config_g(genctx_t *ctx)
{
    FS_File_g(NULL, "*.cfg", FS_SEARCH_SAVEPATH | FS_SEARCH_BYFILTER | FS_SEARCH_STRIPEXT, ctx);
}

static void Cmd_Exec_c(genctx_t *ctx, int argnum)
{
    if (argnum == 1) {
        Cmd_Config_g(ctx);
    }
}

/*
===============
Cmd_Echo_f

Just prints the rest of the line to the console
===============
*/
static void Cmd_Echo_f(void)
{
    Com_Printf("%s\n", Cmd_Args());
}

static const cmd_option_t o_echo[] = {
    { "h", "help", "display this message" },
    { "e", "escapes", "enable interpretation of backslash escapes" },
    { "c:color", "color", "print text in this color" },
    { "n", "no-newline", "do not output the trailing newline" },
    { NULL }
};

static void Cmd_EchoEx_c(genctx_t *ctx, int argnum)
{
    Cmd_Option_c(o_echo, NULL, ctx, argnum);
}

static char *unescape_string(char *dst, const char *src)
{
    int c1, c2;
    char *p = dst;

    while (*src) {
        if (src[0] == '\\' && src[1]) {
            switch (src[1]) {
            case 'a': *p++ = '\a'; break;
            case 'b': *p++ = '\b'; break;
            case 't': *p++ = '\t'; break;
            case 'n': *p++ = '\n'; break;
            case 'v': *p++ = '\v'; break;
            case 'f': *p++ = '\f'; break;
            case 'r': *p++ = '\r'; break;
            case '\\': *p++ = '\\'; break;
            case 'x':
                if ((c1 = Q_charhex(src[2])) == -1) {
                    break;
                }
                if ((c2 = Q_charhex(src[3])) == -1) {
                    break;
                }
                *p++ = (c1 << 4) | c2;
                src += 2;
                break;
            default:
                *p++ = src[1];
                break;
            }
            src += 2;
        } else {
            *p++ = *src++;
        }
    }
    *p = 0;

    return dst;
}

static void Cmd_EchoEx_f(void)
{
    char buffer[MAX_STRING_CHARS], *s;
    bool escapes = false;
    color_index_t color = COLOR_NONE;
    const char *newline = "\n";
    int c;

    while ((c = Cmd_ParseOptions(o_echo)) != -1) {
        switch (c) {
        case 'h':
            Cmd_PrintUsage(o_echo, "[text]");
            Com_Printf("Print a line of text into the console.\n");
            Cmd_PrintHelp(o_echo);
            return;
        case 'e':
            escapes = true;
            break;
        case 'c':
            color = Com_ParseColor(cmd_optarg, COLOR_NONE);
            break;
        case 'n':
            newline = "";
            break;
        default:
            return;
        }
    }

    s = COM_StripQuotes(Cmd_RawArgsFrom(cmd_optind));
    if (escapes) {
        s = unescape_string(buffer, s);
    }

    Com_SetColor(color);
    Com_Printf("%s%s", s, newline);
    Com_SetColor(COLOR_NONE);
}

/*
============
Cmd_List_f
============
*/
static void Cmd_List_f(void)
{
    cmd_function_t  *cmd;
    int             i, total;
    char            *filter = NULL;

    if (cmd_argc > 1) {
        filter = cmd_argv[1];
    }

    i = total = 0;
    FOR_EACH_CMD(cmd) {
        total++;
        if (filter && !Com_WildCmp(filter, cmd->name)) {
            continue;
        }
        Com_Printf("%s\n", cmd->name);
        i++;
    }
    Com_Printf("%i of %i commands\n", i, total);
}

/*
============
Cmd_MacroList_f
============
*/
static void Cmd_MacroList_f(void)
{
    cmd_macro_t     *macro;
    int             i, total;
    char            *filter = NULL;
    char            buffer[MAX_QPATH];

    if (cmd_argc > 1) {
        filter = cmd_argv[1];
    }

    i = 0;
    for (macro = cmd_macros, total = 0; macro; macro = macro->next, total++) {
        if (filter && !Com_WildCmp(filter, macro->name)) {
            continue;
        }
        macro->function(buffer, sizeof(buffer));
        Com_Printf("%-16s %s\n", macro->name, buffer);
        i++;
    }
    Com_Printf("%i of %i macros\n", i, total);
}

static void Cmd_Text_f(void)
{
    Cbuf_AddText(cmd_current, Cmd_Args());
    Cbuf_AddText(cmd_current, "\n");
}

static void Cmd_Complete_f(void)
{
    cmd_function_t *cmd;
    char *name;
    size_t len;

    if (cmd_argc < 2) {
        Com_Printf("Usage: %s <command>", cmd_argv[0]);
        return;
    }

    name = cmd_argv[1];

// fail if the command is a variable name
    if (Cvar_Exists(name, true)) {
        Com_Printf("%s is already defined as a cvar\n", name);
        return;
    }

// fail if the command already exists
    cmd = Cmd_Find(name);
    if (cmd) {
        //Com_Printf("%s is already defined\n", name);
        return;
    }

    len = strlen(name) + 1;
    cmd = Cmd_Malloc(sizeof(*cmd) + len);
    cmd->name = (char *)(cmd + 1);
    memcpy(cmd->name, name, len);
    cmd->function = NULL;
    cmd->completer = NULL;

    Cmd_LinkCommand(cmd);
}

/*
===============
mapcvar

"mapcvar <name> <value>" - set a cvar for the CURRENT MAP ONLY, remembering what
it was so the next map load puts it back.

This is what a per-map maps/<name>.cfg actually wants. The alternative already in
the tree is to set the cvar in the map's cfg and "reset" it in maps/default.cfg,
but reset restores the cvar's COMPILED-IN DEFAULT, not the player's value - so a
player running cl_fog 2 everywhere would silently be dropped to cl_fog 0 by every
map that touched it. mapcvar restores what they actually had.

Restoring happens in Cmd_RestoreMapCvars, called on map load immediately before
maps/default.cfg and maps/<name>.cfg are exec'd, so:

  - a map whose cfg sets it        -> gets its value
  - the next map, cfg silent       -> back to the player's value
  - the same cvar set twice in one map's cfg -> latched once, at the value the
    player had on entry, not at the intermediate one

Only the FIRST mapcvar for a given cvar in a given map latches, which is what
makes that last case work.
===============
*/
// (128 since 2026-12-09: maps/et.cfg alone sets 33, and the last of them was set but never put back;
// 512 since 2026-12-24: et.cfg passed 128 and the last 8 escaped the online fair-play hold)
#define MAX_MAP_CVARS 512

typedef struct {
    char name[64];
    char saved[256];
} map_cvar_t;

static map_cvar_t  map_cvars[MAX_MAP_CVARS];
static int         num_map_cvars;

// the server's, for one game (Cmd_SetGameCvar)
#define MAX_GAME_CVARS 4

static map_cvar_t  game_cvars[MAX_GAME_CVARS];
static int         num_game_cvars;

/*
=================
Cmd_HoldMapCvars / Cmd_MapCvarHeld

FAIR PLAY (2026-12-11, Enemy Territory Step 7): while the game is played
online, the cvars the map's cfg set (maps/et.cfg: the fog, the exposure, the
light floors, a model's own light) are held at those values - a set from the
menu or the console is refused - so no one turns the map's fog off or lifts
its dark rooms against other players. ET's own sv_cvar rules are kept inside
its engine (cgame); these are the renderer's, which no ET server can see.
client/etl.c says when (etl_fair_play).

Under the online lock (Cmd_FairLock below) they are held always, whatever
etl.c said last: the lock starts with the map's registration, etl.c speaks at
ET's first frame after the load, and a default typed or bound in between ("set
pt_q3_light_curve 0") was taken - the lock lets defaults through - and stayed
for the game (2026-12-29, fixes/fairlock_late).
=================
*/
static bool map_cvars_held;
static bool fair_locked;    // (Cmd_FairLock below)

void Cmd_HoldMapCvars(bool hold)
{
    map_cvars_held = hold;
}

bool Cmd_MapCvarHeld(const char *name)
{
    if (!map_cvars_held && !fair_locked)
        return false;
    // (and the switch itself, until the game is left)
    if (!Q_stricmp(name, "etl_fair_play"))
        return true;
    for (int i = 0; i < num_map_cvars; i++)
        if (!Q_stricmp(map_cvars[i].name, name))
            return true;
    return false;
}

/*
=================
Cmd_FairLock / Cmd_FairLockMapStart / Cmd_FairLockFrame / Cmd_FairLockRefuses

FAIR PLAY ONLINE, THE PICTURE (2026-12-24, Enemy Territory Step 7; client/etl.c
says when: online, and in a build with CONFIG_ETL_FAIR_LOCK always, with no
switch of the player's). The map hold above covers only what maps/et.cfg and
the map's own cfg set. Everything else of our renderer and client that could
show a player MORE than stock ET shows him is held at its default while the
game is online. An ALLOW-LIST (lock41): every pt_*, tm_*, flt_*, cl_*, etl_*,
map_*, sky*, sun*, r_*, bloom*, physical_sky*, gr_*, light_*, ... cvar is held
unless it is named free below - a new cvar is held from the day it is added.
Free: the player's own quality, speed and display settings that show nothing
more (the DLSS mode, Reflex and frame pacing, ReSTIR / SHARC quality, the
texture lod bias, HDR display calibration, the resolution and vid_*, the fast
load switches), and input, sound, network, the console and the HUD.

 - A set from the console, the menu, a bind, toggle/inc/seta/reset, or made by
   the callback of such a set (sky_type's), is refused ("... is held").
 - The lock starts when the map's registration starts (vkpt main.c, before the
   cfgs, the bake, the lamps: Cmd_FairLockMapStart), so a value read only at
   load is the default too. A value the player brought in (q2config.cfg, the
   command line, a cfg of theirs) is put back to the default then - also for a
   cvar they made before the code registered it (Cmd_FairLockRegistered) - and
   returned when the game is left; q2config.cfg keeps the player's own value
   (Cvar_WriteVariables, Cmd_GetFairLockSaved).
 - The map's cfgs come from the game's own install only (Cmd_ExecMapCfg,
   files.c FS_SetInstallOnly): a maps/et.cfg or maps/et/<map>.cfg in the
   player's home is not run, and "mapcvar" outside the install's cfgs is
   refused for held cvars.
 - Kept as they are (LOCK_KEEP: not put back, no change taken): what says
   online and the switches, and sky_type (the player's own sky preset; ET's maps
   hold their own skybox, sky_use_map_skybox in et.cfg).
 - The screen's gamma (tm_gamma, ET's r_gamma: global_ubo.h) may move within
   stock's own range, 0.5 to 3 (ET: Legacy's tr_image.c clamps r_gamma there,
   its menu slider goes 1 to 3, and a server's sv_cvar rules never reach our
   renderer); the map cfg's 1.3 comes back with every map, as offline.
 - HDR (vid_hdr 1): online the screen shows the SDR picture - the same tone
   curve, clip and gamma - at a game brightness of 80 to 480 nits
   (tm_hdr_paper_white), nothing above it (refresh/vkpt/hdr_display.c; the
   peak, the highlight settings and tm_hdr_highlights then do nothing).
 - pt_num_bounce_rays may go down, not up. vid_rtx is free, but a renderer started
   online is a path tracer (client/refresh.c): not the GL or software one.
The renderer's own sets (FROM_CODE: the map's sun, a trusted cfg's mapcvar)
are left alone: only a value the player set is put back.
=================
*/
enum { LOCK_FREE, LOCK_EQ, LOCK_MAX, LOCK_KEEP, LOCK_RANGE, LOCK_RR };

typedef struct {
    const char  *pattern;   // a name, or a prefix ending in '*'
    int         kind;
    float       min, max;   // LOCK_RANGE
} fair_lock_rule_t;

// first match wins; no match = free (input, sound, network, console, HUD ...)
static const fair_lock_rule_t fair_lock_rules[] = {
    // 1. held, though a free prefix below would take them: debug views, the neural
    //    filter's tone, denoiser bypass and the effects' composite, brightness clamps
    { "pt_dlss5*", LOCK_EQ },
    { "pt_dlss_debug*", LOCK_EQ },
    { "pt_dlss_bypass_denoiser", LOCK_EQ },
    { "pt_dlss_particle_layer", LOCK_EQ },
    { "pt_dlss_fg_show", LOCK_EQ },
    { "pt_dlss_fg_compare", LOCK_EQ },
    { "pt_dlss_fg_debug", LOCK_EQ },
    { "pt_dlss_fg_dump", LOCK_EQ },
    { "pt_dlss_fg_indicator", LOCK_EQ },
    { "pt_restir_debug", LOCK_EQ },
    { "pt_restir_max_w", LOCK_EQ },
    { "pt_sharc_scale", LOCK_EQ },
    { "pt_sharc_clamp", LOCK_EQ },
    { "tm_hdr_sdr_gamma", LOCK_EQ },        // (0 lifts near-black in HDR)
    { "tm_hdr_calibrate", LOCK_EQ },
    { "tm_hdr_saturation_scale", LOCK_EQ }, // (colour the SDR picture does not have)
    { "tm_hdr_mode", LOCK_EQ },             // (0: the 2021 mapping, the whole frame at the peak)
    // 2. kept as they are while online
    { "etl_connect", LOCK_KEEP },
    { "etl_fair_lock", LOCK_KEEP },
    { "etl_fair_play", LOCK_KEEP },
    { "sky_type", LOCK_KEEP },
    // 3. the screen's gamma, in stock's range
    { "tm_gamma", LOCK_RANGE, 0.5f, 3.0f },
    //    HDR's game brightness, in an SDR screen's range (Windows' SDR content
    //    brightness, 80 to 480 nits); online HDR shows the SDR picture at it
    //    (refresh/vkpt/hdr_display.c, plan 11.5)
    { "tm_hdr_paper_white", LOCK_RANGE, 80.0f, 480.0f },
    //    the radiance cache: off or on (0-2); 3 and up are its debug views (global_ubo.h)
    { "pt_sharc", LOCK_RANGE, 0.0f, 2.0f },
    //    RAY RECONSTRUCTION ON where the card has it (lock43, the user's choice
    //    2026-12-24): without it ET's smoke and gas are laid over the picture as
    //    light and come out thinner over bright ground (fixes/parity41 F1). So
    //    online, with pt_dlss_dldn_available 1, pt_dlss_dldn is 1 and pt_dlss is a
    //    DLSS mode (0, no DLSS, becomes 5 = DLAA: the same full render size). Without
    //    RR (another card, no DLL) both are free as before.
    { "pt_dlss", LOCK_RR },
    { "pt_dlss_dldn", LOCK_RR },
    // 4. FREE: quality, speed, display, frame pacing, the fast loads
    { "pt_dlssdn", LOCK_FREE },
    { "pt_dlss_fg", LOCK_FREE },
    { "pt_dlss_fg_fifo_pacing", LOCK_FREE },
    { "pt_dlss_fg_force_novsync", LOCK_FREE },
    { "pt_dlss_fg_min_base", LOCK_FREE },
    { "pt_dlss_fg_pace_to_refresh", LOCK_FREE },
    { "pt_dlss_fg_queue", LOCK_FREE },
    { "pt_dlss_fg_ready_wait", LOCK_FREE },
    { "pt_dlss_fg_stats", LOCK_FREE },
    { "pt_dlss_fg_timeline", LOCK_FREE },
    { "pt_dlss_fg_vblank_offset", LOCK_FREE },
    { "pt_texture_lod_bias", LOCK_FREE },
    { "pt_reflex*", LOCK_FREE },
    { "pt_vrr", LOCK_FREE },
    { "pt_wait_gpu_before_input", LOCK_FREE },
    { "pt_restir*", LOCK_FREE },
    { "pt_sharc*", LOCK_FREE },
    { "pt_fog_froxel_grid", LOCK_FREE },
    { "pt_fog_froxel_slices", LOCK_FREE },
    { "pt_fog_froxel_dyn_split", LOCK_FREE },
    { "pt_q3_lightmap_budget", LOCK_FREE },
    { "pt_cpu_threads", LOCK_FREE },
    { "pt_light_copy_threads", LOCK_FREE },
    { "pt_ser", LOCK_FREE },
    { "pt_tlas_fast_trace", LOCK_FREE },
    { "pt_blas_fast_trace", LOCK_FREE },
    { "pt_image_cache", LOCK_FREE },
    { "pt_image_prefetch", LOCK_FREE },
    { "pt_model_upload_shared", LOCK_FREE },
    { "pt_mesh_material_memo", LOCK_FREE },
    { "pt_world_pvs_keep", LOCK_FREE },
    { "pt_init_fast", LOCK_FREE },
    { "pt_build_notice", LOCK_FREE },
    { "pt_build_cold", LOCK_FREE },
    { "pt_shader_version", LOCK_FREE },
    { "pt_film_grain*", LOCK_FREE },        // (these show less, never more)
    { "pt_motion_blur*", LOCK_FREE },
    { "pt_chromatic_aberration*", LOCK_FREE },
    { "pt_crt*", LOCK_FREE },
    { "pt_dof", LOCK_FREE },
    { "pt_aperture*", LOCK_FREE },
    { "pt_focus", LOCK_FREE },
    { "pt_light_stats*", LOCK_FREE },       // (numbers on the screen)
    { "pt_accumulation_stats", LOCK_FREE },
    { "pt_flow_stats", LOCK_FREE },
    { "pt_blood_stats", LOCK_FREE },
    { "pt_reflex_stats", LOCK_FREE },
    { "tm_hdr_*", LOCK_FREE },              // HDR display calibration (paper white = the monitor's brightness)
    { "cl_et_load_threads", LOCK_FREE },
    { "map_fail_console", LOCK_FREE },
    { "r_maxfps", LOCK_FREE },
    { "viewsize", LOCK_FREE },              // (Q2RTX's render resolution scale, which the DLSS mode sets)
    // input, network, the HUD, sound, cinematics, control - Quake II's cl_*
    { "cl_anglespeedkey", LOCK_FREE },
    { "cl_async", LOCK_FREE },
    { "cl_attract_*", LOCK_FREE },
    { "cl_autopause", LOCK_FREE },
    { "cl_autoswitch", LOCK_FREE },
    { "cl_batchcmds", LOCK_FREE },
    { "cl_beginmapcmd", LOCK_FREE },
    { "cl_changemapcmd", LOCK_FREE },
    { "cl_disconnectcmd", LOCK_FREE },
    { "cl_chat_*", LOCK_FREE },
    { "cl_cinematics", LOCK_FREE },
    { "cl_hd_cinematics*", LOCK_FREE },
    { "cl_cpustats*", LOCK_FREE },
    { "cl_demo*", LOCK_FREE },
    { "cl_footsteps", LOCK_FREE },
    { "cl_footstep_materials", LOCK_FREE },
    { "cl_blood_sound*", LOCK_FREE },
    { "cl_forwardspeed", LOCK_FREE },
    { "cl_sidespeed", LOCK_FREE },
    { "cl_upspeed", LOCK_FREE },
    { "cl_yawspeed", LOCK_FREE },
    { "cl_pitchspeed", LOCK_FREE },
    { "cl_run", LOCK_FREE },
    { "cl_fuzzhack", LOCK_FREE },
    { "cl_http_*", LOCK_FREE },
    { "cl_instantpacket", LOCK_FREE },
    { "cl_itemwheel*", LOCK_FREE },
    { "cl_lat_stats*", LOCK_FREE },
    { "cl_maxfps", LOCK_FREE },
    { "cl_maxpackets", LOCK_FREE },
    { "cl_nodelta", LOCK_FREE },
    { "cl_packetdup", LOCK_FREE },
    { "cl_predict", LOCK_FREE },
    { "cl_protocol", LOCK_FREE },
    { "cl_rollhack", LOCK_FREE },
    { "cl_timeout", LOCK_FREE },
    { "cl_unfocused_fullspeed", LOCK_FREE },
    { "cl_warn_on_fps_rounding", LOCK_FREE },
    { "cl_weaponbar*", LOCK_FREE },
    { "cl_q3_allow_download", LOCK_FREE },
    { "cl_q3_hud*", LOCK_FREE },
    { "cl_rerelease_hud", LOCK_FREE },
    // ET's game: what it starts, where it joins, its scripts, logs and speed switches
    { "etl_bots", LOCK_FREE },
    { "etl_devmap", LOCK_FREE },
    { "etl_engine_dir", LOCK_FREE },
    { "etl_follow_wait", LOCK_FREE },
    { "etl_fs_game", LOCK_FREE },
    { "etl_game", LOCK_FREE },
    { "etl_input", LOCK_FREE },
    { "etl_load_hold", LOCK_FREE },
    { "etl_local_server", LOCK_FREE },     // (where a local game's server runs; read at the engine's start, offline only)
    { "etl_net_port", LOCK_FREE },
    { "etl_password", LOCK_FREE },
    { "etl_password_file", LOCK_FREE },     // (client/etl.c etl_favorites: the player's servers in ET's browser; no picture)
    { "etl_favorites", LOCK_FREE },
    { "etl_restart_keep", LOCK_FREE },
    { "etl_script*", LOCK_FREE },
    { "etl_sound", LOCK_FREE },
    { "etl_close_limbo", LOCK_FREE },
    { "etl_reconnect*", LOCK_FREE },        // (the stuck-map watchdog: client/etl.c etl_reconnect_watch; no picture)
    // (etl_fxlog, etl_fxlog_all, etl_dlights_log - every effect quad and dynamic light
    // of the frame printed - are held: "etl_*" below; lock43)
    { "etl_rain*", LOCK_FREE },             // (our added rain; none = stock's picture)
    { "etl_2d_preload", LOCK_FREE },
    { "etl_model_preload", LOCK_FREE },
    { "etl_fx_preload", LOCK_FREE },
    { "etl_2d_wait_gpu", LOCK_FREE },
    { "etl_hud_models_cache", LOCK_FREE },
    { "etl_hud_models_stats", LOCK_FREE },
    // 5. HELD: everything else of the picture
    { "pt_num_bounce_rays", LOCK_MAX },
    { "pt_*", LOCK_EQ },
    { "tm_*", LOCK_EQ },
    { "flt_*", LOCK_EQ },
    { "cl_*", LOCK_EQ },
    { "etl_*", LOCK_EQ },
    { "map_*", LOCK_EQ },
    { "sky*", LOCK_EQ },
    { "sun*", LOCK_EQ },
    { "r_*", LOCK_EQ },
    { "bloom*", LOCK_EQ },
    { "physical_sky*", LOCK_EQ },
    { "gr_*", LOCK_EQ },                    // god rays
    { "light_*", LOCK_EQ },
    { "mat_*", LOCK_EQ },
    { "flow_*", LOCK_EQ },
    { "levelshot_*", LOCK_EQ },
    { "cpu_bench_*", LOCK_EQ },
    { "loc_*", LOCK_EQ },
    { "d3_*", LOCK_EQ },
    { "gun_*", LOCK_EQ },
    { "bob_*", LOCK_EQ },
    { "run_pitch", LOCK_EQ },
    { "run_roll", LOCK_EQ },
    { "scr_draw2d", LOCK_EQ },
    { "fov", LOCK_EQ },
    { "hand", LOCK_EQ },
    { "timescale", LOCK_EQ },
    { "fixedtime", LOCK_EQ },
    { "z_perturb", LOCK_EQ },
};

static const fair_lock_rule_t *fair_lock_rule(const char *name)
{
    for (int i = 0; i < q_countof(fair_lock_rules); i++) {
        const char *p = fair_lock_rules[i].pattern;
        size_t n = strlen(p);
        if (p[n - 1] == '*' ? !Q_strncasecmp(name, p, n - 1) : !Q_stricmp(name, p))
            return &fair_lock_rules[i];
    }
    return NULL;
}

static int fair_lock_kind(const char *name)
{
    const fair_lock_rule_t *r = fair_lock_rule(name);
    return r ? r->kind : LOCK_FREE;
}

// would this value show more than the default? (numbers compared as numbers: "1" is "1.0")
static bool fair_lock_violates(const fair_lock_rule_t *r, const char *value, const char *def)
{
    char *e1, *e2;
    double v = strtod(value, &e1), d = strtod(def, &e2);
    bool numbers = e1 != value && !*e1 && e2 != def && !*e2;

    if (!r || r->kind == LOCK_FREE || r->kind == LOCK_KEEP)
        return false;
    if (r->kind == LOCK_RR) {
        if (Cvar_VariableInteger("pt_dlss_dldn_available") != 1)
            return false;   // no Ray Reconstruction on this card: free
        char *e;
        long x = strtol(value, &e, 10);
        if (e == value || *e)
            return true;
        return !Q_stricmp(r->pattern, "pt_dlss_dldn") ? x != 1 : x == 0;
    }
    if (r->kind == LOCK_RANGE) {
        char *e;
        double x = strtod(value, &e);
        if (e != value && !*e)
            return x < r->min || x > r->max;
        return strcmp(value, def) != 0;
    }
    if (r->kind == LOCK_MAX && numbers)
        return v > d;
    if (numbers)
        return v != d;
    return strcmp(value, def) != 0;
}

// the value a held cvar is put back to: its default, or for Ray Reconstruction on, or - the
// screen's own brightness and gamma - the nearest the range has to the player's `cur`: HDR's
// game brightness at 500 (the menu's old end) is 480 online, not the default 203. (Not
// pt_sharc: a debug view of it is no wish for its neighbour.)
static const char *fair_lock_target(const fair_lock_rule_t *r, const cvar_t *var, const char *cur)
{
    static char nearest[32];

    if (r->kind == LOCK_RR)
        return !Q_stricmp(r->pattern, "pt_dlss_dldn") ? "1" : "5";    // (5: DLAA)
    if (r->kind == LOCK_RANGE && !Q_strncasecmp(r->pattern, "tm_", 3)) {
        char *e;
        const double x = strtod(cur, &e);
        if (e != cur && !*e && (x < r->min || x > r->max)) {    // (not a nan: the default)
            Q_snprintf(nearest, sizeof(nearest), "%g", x < r->min ? r->min : r->max);
            return nearest;
        }
    }
    return var->default_string;
}

#define MAX_LOCK_SAVED  1024

static bool         fair_lock_map_locked;   // this map's registration ran under the lock
static bool         (*fair_lock_wanted)(void);  // client/etl.c: online (and the lock on)
static cvar_t       **lock_cvars;
static const fair_lock_rule_t **lock_rules;
static int          num_lock_cvars, max_lock_cvars;
static int          lock_scanned = -1;  // cvar_created when the list was made
static map_cvar_t   lock_saved[MAX_LOCK_SAVED];
static int          num_lock_saved;
static int          lock_reset_count;   // put back since the lock started (the first few are printed)
static int          lock_blank_count;   // held at "" until registered

void Cmd_SetFairLockQuery(bool (*wanted)(void))
{
    fair_lock_wanted = wanted;
}

bool Cmd_FairLocked(void)
{
    return fair_locked;
}

bool Cmd_FairLockMapLocked(void)
{
    return fair_locked && fair_lock_map_locked;
}

static void fair_lock_scan(void)
{
    int n = 0;
    for (cvar_t *var = cvar_vars; var; var = var->next)
        n++;
    if (n > max_lock_cvars) {
        Z_Free(lock_cvars);
        Z_Free(lock_rules);
        max_lock_cvars = n + 256;
        lock_cvars = Z_Malloc(max_lock_cvars * sizeof(lock_cvars[0]));
        lock_rules = Z_Malloc(max_lock_cvars * sizeof(lock_rules[0]));
    }
    num_lock_cvars = 0;
    for (cvar_t *var = cvar_vars; var; var = var->next) {
        const fair_lock_rule_t *r = fair_lock_rule(var->name);
        if (!r || r->kind == LOCK_FREE || r->kind == LOCK_KEEP || (var->flags & CVAR_ROM))
            continue;
        lock_cvars[num_lock_cvars] = var;
        lock_rules[num_lock_cvars++] = r;
    }
    lock_scanned = cvar_created;
}

static void fair_lock_save(cvar_t *var, const char *cur)
{
    if (Cmd_GetFairLockSaved(var->name))
        return;
    if (num_lock_saved == MAX_LOCK_SAVED) {
        Com_WPrintf("etl_fair_lock: more than %d of your settings put back; %s will not come back after the game\n",
                    MAX_LOCK_SAVED, var->name);
        return;
    }
    Q_strlcpy(lock_saved[num_lock_saved].name, var->name, sizeof(lock_saved[0].name));
    Q_strlcpy(lock_saved[num_lock_saved].saved, cur, sizeof(lock_saved[0].saved));
    num_lock_saved++;
}

static void fair_lock_unsave(const char *name)
{
    for (int i = 0; i < num_lock_saved; i++) {
        if (!Q_stricmp(lock_saved[i].name, name)) {
            lock_saved[i] = lock_saved[--num_lock_saved];
            return;
        }
    }
}

// a held cvar of the player's that shows more: to its default (its value kept for after the game)
static void fair_lock_put_back(cvar_t *var, const fair_lock_rule_t *r)
{
    const char *cur = var->latched_string ? var->latched_string : var->string;
    const char *saved = Cmd_GetFairLockSaved(var->name);

    // held at "" while it was not registered (Cmd_FairLockFrame): the player's own value decides
    if (!*cur && saved) {
        if (!fair_lock_violates(r, saved, var->default_string)) {
            char theirs[sizeof(lock_saved[0].saved)];
            Q_strlcpy(theirs, saved, sizeof(theirs));
            fair_lock_unsave(var->name);    // theirs is the default: nothing to put back, nothing to return
            Cvar_SetByVar(var, theirs, FROM_CODE);
            var->player_set = false;
            return;
        }
        cur = saved;
    }
    if (!fair_lock_violates(r, cur, var->default_string)) {
        var->player_set = false;    // (theirs, but showing nothing more: checked once)
        return;
    }
    if (Cmd_GetMapCvarSaved(var->name)) {
        var->player_set = false;    // the map's cfg set it: the map hold has it
        return;
    }
    fair_lock_save(var, cur);
    const char *to = fair_lock_target(r, var, cur);
    if (++lock_reset_count <= 40)
        Com_Printf("etl_fair_lock: %s \"%s\" -> \"%s\" while online%s\n", var->name, cur, to,
                   r->kind == LOCK_RR ? " (Ray Reconstruction on)" : "");
    Cvar_SetByVar(var, to, FROM_CODE);
    var->player_set = false;
}

// (a directive inside a macro's arguments - Com_Printf is one - is not portable C)
#if ETL_FAIR_LOCK_ONLINE
#define FAIR_LOCK_HOW   " (built in: always online)"
#else
#define FAIR_LOCK_HOW   " (etl_fair_lock 1)"
#endif

void Cmd_FairLock(bool lock)
{
    if (lock == fair_locked)
        return;
    fair_locked = lock;
    if (lock) {
        lock_reset_count = lock_blank_count = 0;
        fair_lock_scan();
        Com_Printf("etl_fair_lock: online - %d picture cvars held at their defaults%s\n", num_lock_cvars,
                   FAIR_LOCK_HOW);
        Cmd_FairLockFrame();
        return;
    }
    // left the game: the player's own values back
    fair_lock_map_locked = false;
    for (int i = 0; i < num_lock_saved; i++) {
        cvar_t *var = Cvar_FindVar(lock_saved[i].name);
        if (!var)
            continue;
        // under a map's mapcvar now: theirs comes back with the map's restore (and q2config.cfg)
        if (Cmd_SetMapCvarSaved(lock_saved[i].name, lock_saved[i].saved))
            continue;
        Cvar_SetByVar(var, lock_saved[i].saved, FROM_CODE);
        var->player_set = true;
    }
    if (num_lock_saved)
        Com_Printf("etl_fair_lock: %d of your own picture settings back\n", num_lock_saved);
    num_lock_saved = 0;
    if (lock_reset_count > 40)
        Com_Printf("etl_fair_lock: (%d were put back in all)\n", lock_reset_count);
}

/* a map's registration starts (vkpt main.c, after Cmd_RestoreMapCvars, before
   the cfgs, the bake and the lamps): online, the lock starts here, and every
   value of the player's that shows more is put back now, so that what is read
   only at load (cl_et_lamp_scale, cl_et_bake_*, map_et_*, pt_q3_bake_*) is the
   default too */
static bool lock_registering;   // inside a map's registration: Ray Reconstruction's switches wait for the frame

void Cmd_FairLockMapStart(const char *map)
{
    if (fair_lock_wanted && fair_lock_wanted() && !Q_strncasecmp(map, "et/", 3)) {
        lock_registering = true;
        Cmd_FairLock(true);
        fair_lock_map_locked = true;
        Cmd_FairLockFrame();
        lock_registering = false;
        if (lock_blank_count)
            Com_Printf("etl_fair_lock: %d of your settings not registered yet: held at \"\" until they are\n", lock_blank_count);
        lock_blank_count = 0;
        /* DLSS off (pt_dlss 0) on a card with Ray Reconstruction: DLSS is made only
           when the renderer starts with a mode on (vkpt main.c DLSSConstructor), so
           pt_dlss cannot just be set - the next frame's DLSS pass would find no DLSS
           (DLSS.c DLSSApply: a fatal error; lock43 rr_launch). The renderer is started
           once more (as a DLSS mode picked in the menu does), and CL_InitRefresh puts
           pt_dlss to DLAA before it starts (Cmd_FairLockStartDLSS). */
        if (Cmd_FairLockDLSSOff()) {
            Com_Printf("etl_fair_lock: DLSS is off (pt_dlss 0) - Ray Reconstruction needs it: the renderer starts again with DLAA\n");
            Cbuf_AddText(&cmd_buffer, "vid_restart\n");
        }
    } else {
        fair_lock_map_locked = false;
    }
}

// every frame while online, and at a map's start: a value the player set that shows more goes back to the default
void Cmd_FairLockFrame(void)
{
    if (!fair_locked)
        return;
    if (lock_scanned != cvar_created)
        fair_lock_scan();   // cvars made since (a renderer restart, a new subsystem)

    for (int i = 0; i < num_lock_cvars; i++) {
        cvar_t *var = lock_cvars[i];
        // (Ray Reconstruction is held ON, not at a default: looked at whoever set it -
        // pt_dlss_dldn from the frame, not inside a map's registration; pt_dlss only as
        // the renderer starts: Cmd_FairLockStartDLSS)
        if (lock_rules[i]->kind == LOCK_RR) {
            if (lock_registering || !Q_stricmp(var->name, "pt_dlss"))
                continue;
        } else if (!var->player_set) {
            continue;
        }
        if (var->flags & CVAR_CUSTOM) {
            /* made by the player before any code registered it: its default is not
               known yet. Read unregistered, a cvar is "" (Cvar_VariableValue); held
               there until it is registered (Cmd_FairLockRegistered) */
            if (var->string[0]) {
                fair_lock_save(var, var->string);
                Cvar_SetByVar(var, "", FROM_CODE);
                lock_blank_count++;
            }
            var->player_set = true;     // (still the player's: looked at again when registered)
            continue;
        }
        fair_lock_put_back(var, lock_rules[i]);
    }
}

/* (cvar.c get_engine_cvar) the code registers a cvar that existed already - the
   player made it (launch line, q2config.cfg) before the code that reads it
   ran. Online its default is known only now: put back at once, before the
   caller reads it (map_et_*, pt_q3_bake_* are registered at their first use, in
   the map's load). */
void Cmd_FairLockRegistered(cvar_t *var)
{
    if (!fair_locked || (var->flags & CVAR_ROM))
        return;
    const fair_lock_rule_t *r = fair_lock_rule(var->name);
    if (!r || r->kind == LOCK_FREE || r->kind == LOCK_KEEP)
        return;
    if (var->player_set)        // (made by a set or a cfg of the player's: Cvar_SetEx)
        fair_lock_put_back(var, r);
}

// online with Ray Reconstruction on the card, but DLSS off: the renderer must start with a DLSS mode
bool Cmd_FairLockDLSSOff(void)
{
    if (!fair_locked || Cvar_VariableInteger("pt_dlss_dldn_available") != 1)
        return false;
    cvar_t *var = Cvar_FindVar("pt_dlss");
    return var && !(var->flags & CVAR_CUSTOM) && fair_lock_violates(fair_lock_rule("pt_dlss"), var->string, var->default_string);
}

/* (client/refresh.c CL_InitRefresh) the renderer is about to start: online with RR
   on the card and DLSS off, pt_dlss to DLAA (5: the same full render size as no
   DLSS) now, so DLSS is made with it. The player's own value comes back when the
   game is left. Returns true if it was changed. */
bool Cmd_FairLockStartDLSS(void)
{
    if (!Cmd_FairLockDLSSOff())
        return false;
    cvar_t *var = Cvar_FindVar("pt_dlss");
    fair_lock_save(var, var->string);
    Com_Printf("etl_fair_lock: pt_dlss \"%s\" -> \"5\" (DLAA) while online (Ray Reconstruction on)\n", var->string);
    Cvar_SetByVar(var, "5", FROM_CODE);
    var->player_set = false;
    return true;
}

// a set from the player (or made by the callback of one) that the lock does not take
bool Cmd_FairLockRefuses(cvar_t *var, const char *value)
{
    if (!fair_locked)
        return false;
    const fair_lock_rule_t *r = fair_lock_rule(var->name);
    if (!r)
        return false;
    if (r->kind == LOCK_KEEP)
        return strcmp(value, var->latched_string ? var->latched_string : var->string) != 0;
    return fair_lock_violates(r, value, var->default_string);
}

/* (cvar.c) the player chose this value himself, in the menu or the console, and the
   lock lets it be - a gamma or an HDR brightness within its range, a DLSS mode, fewer
   bounces: it is his new value, and the one kept for after the game is out of date
   (2026-12-30: it came back over his choice as he left, and into q2config.cfg) */
void Cmd_FairLockAccepted(cvar_t *var)
{
    if (fair_locked)
        fair_lock_unsave(var->name);
}

// the map hold gives way for this value (tm_gamma within stock's r_gamma range)
bool Cmd_FairLockInRange(cvar_t *var, const char *value)
{
    if (!fair_locked)
        return false;
    const fair_lock_rule_t *r = fair_lock_rule(var->name);
    return r && r->kind == LOCK_RANGE && !fair_lock_violates(r, value, var->default_string);
}

const char *Cmd_GetFairLockSaved(const char *name)
{
    for (int i = 0; i < num_lock_saved; i++)
        if (!Q_stricmp(lock_saved[i].name, name))
            return lock_saved[i].saved;
    return NULL;
}

/*
=================
THE COMMANDS THAT CHANGE THE PICTURE (lock43)

The cvar lock above cannot see a console command that changes the picture by
itself - a material edited live, a light of the player's own, the map's fog
taken away, another sky, a debug view. Online every command named here is
refused where commands are run (Cmd_ExecuteCommand): typed, bound, from a
menu, an alias, a cfg of the player's (exec, autoexec.cfg) or the launch
line. The game's own map cfgs (Cmd_ExecMapCfg, from the install) may still
use them. Online is the lock, or - before the first map, while autoexec.cfg
and the launch line run - a server to join (etl_connect). One list: a name, or
a prefix ending in '*', and the first words that only print and stay free.
=================
*/
typedef struct {
    const char  *pattern;
    const char  *free_words;    // space-separated first arguments that stay free, or NULL
    const char  *what;
} fair_lock_cmd_t;

static const fair_lock_cmd_t fair_lock_cmds[] = {
    { "mat",                "help which",   "edits or shows a material (mat view albedo ...)" },
    { "light",              NULL,           "places or edits a light of your own" },
    { "probe_trigger",      NULL,           "the light editor's trigger probe" },
    { "flow",               NULL,           "edits the map's water and lava flow" },
    { "fog",                NULL,           "edits a fog volume" },
    { "fog_debug",          NULL,           "the fog's debug print" },
    { "q1fog",              NULL,           "overrides the map's fog" },
    { "sky",                NULL,           "another sky" },
    { "next_sun",           NULL,           "another sun" },
    { "show_pvs",           NULL,           "a debug view of what is visible from where" },
    { "camera",             NULL,           "the view's position (debug)" },
    { "reload_shader",      NULL,           "rebuilds the renderer's shaders from files" },
    { "reload_textures",    NULL,           "reloads the textures from files" },
    { "q3shader_reload",    NULL,           "reloads the Quake III shader scripts from files" },
    { "d3mat_reload",       NULL,           "reloads the Doom 3 materials from files" },
    { "draw",               NULL,           "draws a value on the screen" },
    { "undraw",             NULL,           "(draw's pair)" },
    { "levelshot*",         NULL,           "the level-shot camera" },
    { "timerefresh",        NULL,           "turns the view all round" },
    { "d3_*",               NULL,           "Doom 3's debug commands" },
    { "d3model_normals",    NULL,           "a Doom 3 model's normals (debug)" },
    { "cpu_bench",          NULL,           "the CPU ray tracer's views" },
    { "bloodtrace",         NULL,           "a blood debug view" },
    { "puttest",            NULL,           "a test model in the world" },
    { "gun_model",          NULL,           "another view weapon model" },
    { "gun_next",           NULL,           "another view weapon frame" },
    { "gun_prev",           NULL,           "another view weapon frame" },
    { "+zoom",              NULL,           "Quake III's zoom" },
    { "link",               NULL,           "points one file path at another (a texture swapped for another)" },
    { "softlink",           NULL,           "(link, without replacing)" },
};
static const int num_fair_lock_cmds = q_countof(fair_lock_cmds);

static const fair_lock_cmd_t *fair_lock_cmd_rule(const char *name)
{
    for (int i = 0; i < q_countof(fair_lock_cmds); i++) {
        const char *p = fair_lock_cmds[i].pattern;
        size_t n = strlen(p);
        if (p[n - 1] == '*' ? !Q_strncasecmp(name, p, n - 1) : !Q_stricmp(name, p))
            return &fair_lock_cmds[i];
    }
    return NULL;
}

// online for fair play: the lock is on, or it will be at the first map
bool Cmd_FairLockOnline(void)
{
    if (fair_locked)
        return true;
    if (fair_lock_wanted)
        return fair_lock_wanted();
    // (before client/etl.c is up: autoexec.cfg, the launch line)
    if (!*Cvar_VariableString("etl_connect"))
        return false;
#if ETL_FAIR_LOCK_ONLINE
    return true;
#else
    return Cvar_VariableInteger("etl_fair_lock") > 0;
#endif
}

/* ONLINE: THE INSTALL'S FILES ONLY (user 2026-12-24; common/files.c
   FS_SetOnlineInstall): while Cmd_FairLockOnline says online - the lock's own
   test, so from the launch line's etl_connect, or ET's network once open, to the
   end of the session, as the picture commands - the file system reads the
   install's textures, materials, shader scripts, models, light lists, map cfgs
   and shaders only. Every frame (client/etl.c CL_ETL_Frame) and at the file
   system's start. Returns, when it changes, how many files read before came from
   where the new state reads nothing (the caller has them read again); else 0. */
unsigned Cmd_FairLockFiles(void)
{
    return FS_SetOnlineInstall(Cmd_FairLockOnline());
}

// "fairlock_list [-a] [prefix]": what the lock does with each cvar (held / free / kept / range), default and value
static void Cmd_FairLockList_f(void)
{
    static const char *const kinds[] = { "free", "held", "max", "kept", "range", "RR on" };
    int argi = 1, counts[6] = { 0 };

    // "fairlock_list -c": the commands refused online
    if (Cmd_Argc() > 1 && !strcmp(Cmd_Argv(1), "-c")) {
        for (int i = 0; i < num_fair_lock_cmds; i++)
            Com_Printf("fairlock cmd   %-16s %s%s%s\n", fair_lock_cmds[i].pattern, fair_lock_cmds[i].what,
                       fair_lock_cmds[i].free_words ? "; free: " : "",
                       fair_lock_cmds[i].free_words ? fair_lock_cmds[i].free_words : "");
        Com_Printf("fairlock: %d commands refused online%s\n", num_fair_lock_cmds,
                   Cmd_FairLockOnline() ? " - ONLINE" : " - not online");
        return;
    }
    bool all = Cmd_Argc() > argi && !strcmp(Cmd_Argv(argi), "-a");
    if (all)
        argi++;
    const char *prefix = Cmd_Argc() > argi ? Cmd_Argv(argi) : "";

    for (cvar_t *var = cvar_vars; var; var = var->next) {
        int kind = fair_lock_kind(var->name);
        if ((var->flags & CVAR_ROM) && kind != LOCK_FREE)
            kind = LOCK_FREE;
        counts[kind]++;
        if (*prefix && Q_strncasecmp(var->name, prefix, strlen(prefix)))
            continue;
        if (!all && kind != LOCK_FREE && !(var->flags & CVAR_CUSTOM) && !strcmp(var->string, var->default_string))
            continue;
        Com_Printf("fairlock %-5s %s%s \"%s\" (default \"%s\")\n", kinds[kind], var->name,
                   (var->flags & CVAR_CUSTOM) ? " [unregistered]" : "", var->string, var->default_string);
    }
    Com_Printf("fairlock: %d held, %d held up to their default, %d kept, %d in a range, %d held at Ray Reconstruction on (RR %s), %d free; %d commands refused (fairlock_list -c)%s\n",
               counts[LOCK_EQ], counts[LOCK_MAX], counts[LOCK_KEEP], counts[LOCK_RANGE], counts[LOCK_RR],
               Cvar_VariableInteger("pt_dlss_dldn_available") == 1 ? "available" : "not available: free", counts[LOCK_FREE],
               num_fair_lock_cmds,
               fair_locked ? " - LOCKED (online)" : " - not locked");
}

/* THE MAP'S CFGS (vkpt main.c): online from the game's own install only. A
   maps/et.cfg or maps/et/<map>.cfg in the player's home (or ET's) is a text
   file anyone can write: offline it is run as ever, online the install's copy
   is run instead, or none. Their "mapcvar" lines are the map's (map_cfg_running);
   one typed by the player, or from any other cfg, is refused online for a held
   cvar (Cmd_MapCvar_f). */
static bool map_cfg_running;

static bool fair_lock_refuses_command(void)
{
    const fair_lock_cmd_t *c = fair_lock_cmd_rule(cmd_argv[0]);
    if (!c || map_cfg_running || !Cmd_FairLockOnline())
        return false;
    if (c->free_words && cmd_argc > 1) {
        const char *w = c->free_words, *arg = cmd_argv[1];
        size_t n = strlen(arg);
        while (*w) {
            const char *e = strchr(w, ' ');
            size_t len = e ? (size_t)(e - w) : strlen(w);
            if (len == n && !Q_strncasecmp(w, arg, n))
                return false;
            w += len + (e ? 1 : 0);
        }
    }
    Com_Printf("etl_fair_lock: \"%s\" %s - not while playing online\n", cmd_argv[0], c->what);
    return true;
}

void Cmd_ExecMapCfg(const char *name)
{
    const bool install = fair_locked;
    char path[MAX_QPATH];
    int ret;

    Q_strlcpy(path, name, sizeof(path));    // (a va() string)

    if (install) {
        FS_SetInstallOnly(FS_OUTSIDE_INSTALL);
        const bool home = FS_LoadFileEx(path, NULL, 0, TAG_FILESYSTEM) >= 0;
        FS_SetInstallOnly(FS_IN_INSTALL);
        if (home)
            Com_Printf("etl_fair_lock: the %s in your home is not run while online (%s)\n", path,
                       FS_LoadFileEx(path, NULL, 0, TAG_FILESYSTEM) >= 0 ? "the game's own is" : "the game has none");
    }
    /* online, only the cfg's own lines run as the map's: what the player has queued
       (a map load runs from the command buffer - vid_restart, map - and typed lines
       wait behind it) is set aside, and put back to run after it, as theirs */
    char *pending = NULL;
    size_t pending_len = 0;
    int pending_wait = 0;
    if (install) {
        pending_len = cmd_buffer.cursize;
        if (pending_len) {
            pending = Z_Malloc(pending_len);
            memcpy(pending, cmd_buffer.text, pending_len);
            cmd_buffer.cursize = 0;
        }
        pending_wait = cmd_buffer.waitCount;
        cmd_buffer.waitCount = 0;
    }

    ret = Cmd_ExecuteFile(path, 0);
    if (install)
        FS_SetInstallOnly(FS_ANYWHERE);

    if (ret == Q_ERR_SUCCESS) {
        map_cfg_running = true;
        Cbuf_Execute(&cmd_buffer);
        map_cfg_running = false;
    } else if (ret != Q_ERR(ENOENT)) {
        Com_WPrintf("Couldn't exec %s: %s\n", path, Q_ErrorString(ret));
    }

    if (install) {
        if (pending) {
            if (cmd_buffer.cursize + pending_len <= cmd_buffer.maxsize) {
                memcpy(cmd_buffer.text + cmd_buffer.cursize, pending, pending_len);
                cmd_buffer.cursize += pending_len;
            } else {
                Com_WPrintf("%s: the command buffer is full, %zu bytes of queued commands dropped\n", path, pending_len);
            }
            Z_Free(pending);
        }
        cmd_buffer.waitCount = max(cmd_buffer.waitCount, pending_wait);
    }
}

// a map's latch now holds this as the player's own value (Cmd_FairLock(false))
bool Cmd_SetMapCvarSaved(const char *name, const char *value)
{
    for (int i = 0; i < num_map_cvars; i++) {
        if (!Q_stricmp(map_cvars[i].name, name)) {
            Q_strlcpy(map_cvars[i].saved, value, sizeof(map_cvars[i].saved));
            return true;
        }
    }
    return false;
}

/*
=================
Cmd_GetMapCvarSaved

The value the PLAYER had before the current map overrode it, or NULL if this
cvar is not currently under a per-map override.

Cvar_WriteVariables uses this so an archived cvar is persisted at the player's
own value rather than the map's temporary one.  Without it a per-map override
leaks permanently: q2config.cfg is rewritten on quit (and when the menu closes),
so quitting while stood on a map that ran "mapcvar cl_fog 2" would bake cl_fog 2
in as the player's setting, and from the next launch onward it really would
follow them to every other map.
=================
*/
const char *Cmd_GetMapCvarSaved(const char *name)
{
    for (int i = 0; i < num_map_cvars; i++)
        if (!Q_stricmp(map_cvars[i].name, name))
            return map_cvars[i].saved;

    return NULL;
}

/*
=================
Cmd_ClearMapCvarOverride

The player has just set this cvar themselves, from the menu or the console, so
they now OWN it: the map's override is forgotten, the new value is theirs to
keep, and the next map load must not put the old one back.

Called from Cvar_SetByVar for every set that did not come FROM_CODE - which is
what "mapcvar" itself uses, so a map's own set never clears its own latch.
=================
*/
void Cmd_ClearMapCvarOverride(const char *name)
{
    for (int i = 0; i < num_map_cvars; i++) {
        if (!Q_stricmp(map_cvars[i].name, name)) {
            map_cvars[i] = map_cvars[--num_map_cvars];
            break;
        }
    }

    // and a game's (Cmd_SetGameCvar)
    for (int i = 0; i < num_game_cvars; i++) {
        if (!Q_stricmp(game_cvars[i].name, name)) {
            game_cvars[i] = game_cvars[--num_game_cvars];
            break;
        }
    }
}

void Cmd_RestoreMapCvars(void)
{
    for (int i = 0; i < num_map_cvars; i++) {
        cvar_t *var = Cvar_SetEx(map_cvars[i].name, map_cvars[i].saved, FROM_CODE);
        // the player's value again: online, the lock looks at it before the next map's
        // cfgs run (Cmd_FairLockMapStart)
        if (var)
            var->player_set = true;
    }

    num_map_cvars = 0;
}

/*
=================
Cmd_SetGameCvar / Cmd_RestoreGameCvars

The server's own mapcvar, for cvars the GAME reads when it starts (deathmatch):
mapcvar's restore runs at the client's map load, after the server has already
started the next game with the old value. Set with Cmd_SetGameCvar just before
SV_InitGame; Cmd_RestoreGameCvars puts the player's value back before the next
one. As with mapcvar, the player setting the cvar themselves - even to the same
value, as the menus' "deathmatch 1" does - makes it theirs (Cmd_ClearMapCvarOverride).
=================
*/
void Cmd_SetGameCvar(const char *name, const char *value)
{
    cvar_t *var = Cvar_FindVar(name);
    int i;

    if (!var)
        return;

    for (i = 0; i < num_game_cvars; i++)
        if (!Q_stricmp(game_cvars[i].name, name))
            break;

    if (i == num_game_cvars && num_game_cvars < MAX_GAME_CVARS) {
        Q_strlcpy(game_cvars[i].name, name, sizeof(game_cvars[i].name));
        Q_strlcpy(game_cvars[i].saved, var->latched_string ? var->latched_string : var->string,
                  sizeof(game_cvars[i].saved));
        num_game_cvars++;
    }

    Cvar_SetEx(name, value, FROM_CODE);
}

void Cmd_RestoreGameCvars(void)
{
    for (int i = 0; i < num_game_cvars; i++)
        Cvar_SetEx(game_cvars[i].name, game_cvars[i].saved, FROM_CODE);

    num_game_cvars = 0;
}

static void Cmd_MapCvar_f(void)
{
    const char *name, *value;
    cvar_t     *var;
    bool        latched = false;

    if (Cmd_Argc() < 3) {
        Com_Printf("Usage: mapcvar <name> <value>\n");
        Com_Printf("Sets a cvar until the next map load, then restores it.\n");
        return;
    }

    name  = Cmd_Argv(1);
    // the rest of the line, as "set" takes it: "mapcvar pt_q3_sun_color 255 255
    // 150" is one value of three words. Only exactly one word was taken before,
    // and that line printed the usage and set nothing (Matt's q3dm6 and q3dm5
    // sun colours, 2026-11-17).
    value = Cmd_ArgsFrom(2);

    var = Cvar_FindVar(name);
    if (!var) {
        Com_WPrintf("mapcvar: unknown cvar %s\n", name);
        return;
    }

    // online, typed by the player (not a map's cfg): no way around the holds (Cmd_FairLock)
    if (fair_locked && !map_cfg_running
        && (Cmd_MapCvarHeld(name) || Cmd_FairLockRefuses(var, value))) {
        Com_Printf("mapcvar: %s is held while playing online (etl_fair_lock: only the game's own map cfgs set it).\n", name);
        return;
    }

    // latch the entry value, once per map
    for (int i = 0; i < num_map_cvars; i++) {
        if (!Q_stricmp(map_cvars[i].name, name)) {
            latched = true;
            break;
        }
    }

    if (!latched) {
        if (num_map_cvars >= MAX_MAP_CVARS) {
            Com_WPrintf("mapcvar: too many per-map cvars, %s will NOT be restored\n", name);
        } else {
            Q_strlcpy(map_cvars[num_map_cvars].name, name, sizeof(map_cvars[0].name));
            Q_strlcpy(map_cvars[num_map_cvars].saved, var->string, sizeof(map_cvars[0].saved));
            num_map_cvars++;
        }
    }

    Cvar_SetEx(name, value, FROM_CODE);
}

/*
===============
spawnpoint

"spawnpoint <name> [name...]" divides a map's cfg into SECTIONS, one per
entrance.  Everything below the line runs only when the player arrived through
one of the named spawnpoints; the next "spawnpoint" line starts a new section
and "spawnpoint any" goes back to unconditional.  A cfg that never says
"spawnpoint" is unaffected.

A target_changelevel names its destination "base2$base3b", and by id's own
convention the half after the $ is the level you came FROM - so base2.cfg can
read:

    mapcvar cl_fog 3                    // shared by every entrance
    mapcvar sky_map_sun_elevation -5    // and the default look
    mapcvar sky_map_sun_azimuth 285

    spawnpoint base1                    // walked in from base1
    mapcvar sky_map_sun_azimuth 300

    spawnpoint base3b                   // came back up out of base3
    mapcvar sky_map_sun_elevation -20
    mapcvar sky_map_sun_azimuth 340

Note that a cvar touched in ONE section only is left alone in the others - it
keeps whatever the player had - so anything a section overrides wants a default
above the first section, as sky_map_sun_azimuth has here.

Names:
    <name>      the spawnpoint exactly - base3b.  The map's own spelling works
                too, but must be QUOTED, "base2$base3b", or $base3b is read as
                a cvar; the map half is ignored either way
    <prefix>*   every spawnpoint starting with it, so "base3*" catches base3a
                and base3b both
    none        arrived with no spawnpoint at all - a new game, or "map base2"
    any  / *    end the sections, back to unconditional

The name is printed at map load ("spawnpoint \"base3b\"") so it never has to be
guessed at; "spawnpoint" on its own prints the current one too.

Where the value comes from: SV_SpawnServer publishes the read-only cvar
map_spawnpoint, and CL_ParseServerData clears it for a demo or a remote server,
which cannot tell us.  It survives a savegame load, because the whole map
command is written to server.ssv.
===============
*/
static void Cmd_Spawnpoint_f(void)
{
    const char *here = Cvar_VariableString("map_spawnpoint");
    int         argc = Cmd_Argc();

    if (argc < 2) {
        if (*here)
            Com_Printf("Arrived through spawnpoint \"%s\".\n", here);
        else
            Com_Printf("No spawnpoint - this map was started directly.\n");
        Com_Printf("Usage: spawnpoint <name|prefix*|none|any> [name...]\n");
        Com_Printf("In a map cfg, gates every line below it on the entrance used.\n");
        return;
    }

    cmd_spawnpoint_section = false;

    for (int i = 1; i < argc; i++) {
        const char *want = Cmd_Argv(i);
        const char *dollar = strchr(want, '$');
        size_t      len;

        // "base2$base3b" is how the map itself spells it; take the half that
        // names the entrance and ignore the map, which we are already in.
        if (dollar)
            want = dollar + 1;

        if (!strcmp(want, "*") || !Q_stricmp(want, "any")) {
            cmd_spawnpoint_section = true;      // sections end here
            break;
        }

        if (!Q_stricmp(want, "none")) {
            if (!*here) {
                cmd_spawnpoint_section = true;
                break;
            }
            continue;
        }

        if (!*here)
            continue;               // nothing below can match a real name

        len = strlen(want);
        if (len && want[len - 1] == '*') {
            if (!Q_strncasecmp(want, here, len - 1)) {
                cmd_spawnpoint_section = true;
                break;
            }
            continue;
        }

        if (!Q_stricmp(want, here)) {
            cmd_spawnpoint_section = true;
            break;
        }
    }
}

static const cmdreg_t c_cmd[] = {
    { "mapcvar", Cmd_MapCvar_f },
    { "fairlock_list", Cmd_FairLockList_f },
    { "spawnpoint", Cmd_Spawnpoint_f },
    { "cmdlist", Cmd_List_f },
    { "macrolist", Cmd_MacroList_f },
    { "exec", Cmd_Exec_f, Cmd_Exec_c },
    { "echo", Cmd_Echo_f },
    { "_echo", Cmd_EchoEx_f, Cmd_EchoEx_c },
    { "alias", Cmd_Alias_f, Cmd_Alias_c },
    { "unalias", Cmd_UnAlias_f, Cmd_UnAlias_c },
    { "wait", Cmd_Wait_f },
    { "text", Cmd_Text_f },
    { "complete", Cmd_Complete_f },
    { "trigger", Cmd_Trigger_f },
    { "untrigger", Cmd_UnTrigger_f },
    { "if", Cmd_If_f },
    { "openurl", Cmd_OpenURL_f },

    { NULL }
};

/*
============
Cmd_Init
============
*/
void Cmd_Init(void)
{
    int i;

    List_Init(&cmd_functions);
    for (i = 0; i < CMD_HASH_SIZE; i++) {
        List_Init(&cmd_hash[i]);
    }

    List_Init(&cmd_alias);
    for (i = 0; i < ALIAS_HASH_SIZE; i++) {
        List_Init(&cmd_aliasHash[i]);
    }

    List_Init(&cmd_triggers);

    Cmd_Register(c_cmd);
}

