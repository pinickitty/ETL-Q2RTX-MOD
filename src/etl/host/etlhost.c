/*
etlhost - the headless test host for the ET: Legacy engine DLL (STEP3-PLAN.md 3b, 2026-12-11)

Loads etlengine.dll from beside itself, starts ET: Legacy with the null GL (no
window) and no sound, runs it on the clock for a while and prints everything
the engine says, so a map's scripts, entities and game code can be checked
without the game or any window. The shape of src/doom3/host/d3host.c.

    etlhost [-base <dir>] [-home <dir>] [-seconds <n>] [-sound] [-net]
            [-cmd <at> <text>]... [+cmd args]...
    etlhost -seconds 20 +set fs_game legacy_eg +devmap oasis

With bots (3c): Omni-Bot is a server-side fake client, so it needs no network.
It writes into its own folder (et/user/omni-bot.cfg on its first run), so it
runs from a copy in the home path, never from an ET: Legacy install:

    etlhost -seconds 60 -cmd 5 "bot maxbots 6" +set fs_game legacy_eg
            +set omnibot_enable 1 +set omnibot_path <home>/omni-bot +map oasis

-base    fs_basepath: the folder holding etmain/ (and legacy/, legacy_eg/);
         read only. Default: the folder above this program's (Q2RTX-MOD, when
         the program is in Q2RTX-MOD/etlengine/)
-home    fs_homepath: configs, logs, the game DLLs ET extracts from pk3s.
         Default: etlhome/ beside this program. Never the user's own ET: Legacy
         folders: a home path under Documents\ETLegacy or %APPDATA% is refused
-seconds how long to run once init is done (default 30)
-sound   keep ET's sound (default s_initsound 0)
-net     keep ET's network (default net_enabled 0: a devmap runs over the
         loopback; no socket is opened, so nothing meets a real game - the
         user's own etl.exe holds UDP 27960, 3b's first run met it)
-cmd     a console line at <at> seconds after init: -cmd 5 "status"

The rest goes to the engine's command line as it is. At the end the host
sends "serverinfo" and runs one more frame, so the log shows what map and
game the server ran.

Exit code: 0 ran the whole time, 1 the engine quit, 2 fatal error, 3 crash.

Written fresh for Q2RTX: it only uses inc/etl/etlengine.h. A test tool must
never put anything on the screen, so every Windows error box is switched off
and a crash is printed and ends the process.
*/

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <signal.h>
#include <dbghelp.h>

#include "etl/etlengine.h"

static double clock_start;
static double clock_scale;

static double now_seconds(void)
{
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * clock_scale - clock_start;
}

static void host_print(const char *text)
{
    fputs(text, stdout);
    fflush(stdout);
}

/* ---- crashes: printed, never a box (as d3host) ---- */

static void print_frame(HANDLE proc, DWORD64 addr)
{
    char module_name[MAX_PATH] = "?";
    HMODULE module = NULL;
    const char *base_name;
    union {
        SYMBOL_INFO info;
        char        space[sizeof(SYMBOL_INFO) + 256];
    } sym;
    DWORD64 disp = 0;
    IMAGEHLP_LINE64 line;
    DWORD line_disp = 0;

    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)(ULONG_PTR)addr, &module))
        GetModuleFileNameA(module, module_name, sizeof(module_name));
    base_name = strrchr(module_name, '\\');
    base_name = base_name ? base_name + 1 : module_name;

    memset(&sym, 0, sizeof(sym));
    sym.info.SizeOfStruct = sizeof(SYMBOL_INFO);
    sym.info.MaxNameLen = 255;
    memset(&line, 0, sizeof(line));
    line.SizeOfStruct = sizeof(line);

    fprintf(stdout, "etlhost:   %s+0x%llX", base_name, (unsigned long long)(addr - (DWORD64)(ULONG_PTR)module));
    if (SymFromAddr(proc, addr, &disp, &sym.info))
        fprintf(stdout, " %s+0x%llX", sym.info.Name, (unsigned long long)disp);
    if (SymGetLineFromAddr64(proc, addr, &line_disp, &line))
        fprintf(stdout, " (%s:%lu)", line.FileName, (unsigned long)line.LineNumber);
    fputs("\n", stdout);
}

static struct {
    HANDLE  proc, thread;
    CONTEXT ctx;
} walk_job;

static void walk_stack(HANDLE proc, CONTEXT ctx)
{
    STACKFRAME64 sf;
    int i;

    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
    SymInitialize(proc, NULL, TRUE);

    /* a call through a NULL function pointer: start from the caller */
    if (ctx.Rip == 0 && ctx.Rsp) {
        ctx.Rip = *(const DWORD64 *)(ULONG_PTR)ctx.Rsp;
        ctx.Rsp += 8;
        fputs("etlhost:   (called a NULL function pointer)\n", stdout);
    }

    memset(&sf, 0, sizeof(sf));
    sf.AddrPC.Offset = ctx.Rip;
    sf.AddrPC.Mode = AddrModeFlat;
    sf.AddrFrame.Offset = ctx.Rbp;
    sf.AddrFrame.Mode = AddrModeFlat;
    sf.AddrStack.Offset = ctx.Rsp;
    sf.AddrStack.Mode = AddrModeFlat;
    for (i = 0; i < 24; i++) {
        if (!sf.AddrPC.Offset)
            break;
        print_frame(proc, sf.AddrPC.Offset);
        if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, proc, walk_job.thread, &sf, &ctx, NULL,
                         SymFunctionTableAccess64, SymGetModuleBase64, NULL))
            break;
    }
}

static DWORD WINAPI walk_thread(LPVOID unused)
{
    (void)unused;
    __try {
        walk_stack(walk_job.proc, walk_job.ctx);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        fputs("etlhost:   (the stack walk faulted)\n", stdout);
    }
    fflush(stdout);
    return 0;
}

static LONG WINAPI on_crash(EXCEPTION_POINTERS *ep)
{
    const EXCEPTION_RECORD *er = ep->ExceptionRecord;
    HANDLE proc = GetCurrentProcess();
    HANDLE walker;

    /* the fault itself first, with no heap and no CRT stream */
    {
        char line[512];
        char module_name[MAX_PATH] = "?";
        HMODULE module = NULL;
        DWORD written;
        int n;
        fflush(stdout);
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)er->ExceptionAddress, &module))
            GetModuleFileNameA(module, module_name, sizeof(module_name));
        n = wsprintfA(line, "\r\netlhost: CRASH: exception 0x%08lX at %s+0x%lX, thread %lu, %s address %p\r\n",
                      (unsigned long)er->ExceptionCode, module_name,
                      (unsigned long)((const char *)er->ExceptionAddress - (const char *)module),
                      GetCurrentThreadId(),
                      er->NumberParameters >= 2 ? (er->ExceptionInformation[0] == 8 ? "executing" :
                      er->ExceptionInformation[0] ? "writing" : "reading") : "-",
                      er->NumberParameters >= 2 ? (void *)er->ExceptionInformation[1] : NULL);
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line, (DWORD)n, &written, NULL);
    }

    /* the walk on a thread of its own: after a stack overflow this one has no stack left */
    walk_job.proc = proc;
    walk_job.ctx = *ep->ContextRecord;
    DuplicateHandle(proc, GetCurrentThread(), proc, &walk_job.thread, 0, FALSE, DUPLICATE_SAME_ACCESS);
    walker = CreateThread(NULL, 1 << 20, walk_thread, NULL, 0, NULL);
    if (walker)
        WaitForSingleObject(walker, 20000);
    fflush(stdout);
    ExitProcess(3);
    return EXCEPTION_EXECUTE_HANDLER;
}

static void on_abort(int sig)
{
    (void)sig;
    fprintf(stdout, "\netlhost: abort() at %.1f s\n", now_seconds());
    fflush(stdout);
    ExitProcess(3);
}

static void no_dialogs(void)
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _set_error_mode(_OUT_TO_STDERR);
    signal(SIGABRT, on_abort);
    SetUnhandledExceptionFilter(on_crash);
}

/* ---- timed console lines ---- */

#define MAX_CMDS 64
static struct {
    double      at;
    const char  *text;
    int         sent;
} cmds[MAX_CMDS];
static int num_cmds;

static void run_cmds(const ete_export_t *ete, double t)
{
    int i;
    for (i = 0; i < num_cmds; i++) {
        if (!cmds[i].sent && t >= cmds[i].at) {
            cmds[i].sent = 1;
            fprintf(stdout, "etlhost: %.1f s: %s\n", t, cmds[i].text);
            ete->command(cmds[i].text);
        }
    }
}

/* ---- paths ---- */

static void folder_of_this_program(char *out, size_t size)
{
    char *slash;
    GetModuleFileNameA(NULL, out, (DWORD)size);
    slash = strrchr(out, '\\');
    if (slash)
        slash[1] = '\0';
}

/* the user's own ET: Legacy folders are never a home path here */
static int is_users_et_folder(const char *path)
{
    char full[MAX_PATH], lower[MAX_PATH];
    size_t i;
    if (!GetFullPathNameA(path, sizeof(full), full, NULL))
        return 1;
    for (i = 0; full[i] && i < sizeof(lower) - 1; i++)
        lower[i] = (char)((full[i] == '/') ? '\\' : tolower((unsigned char)full[i]));
    lower[i] = '\0';
    /* ET: Legacy's own home (Documents\ETLegacy), an install's etmain, anything in AppData */
    return strstr(lower, "\\documents\\etlegacy") || strstr(lower, "\\etlegacy\\etmain") ||
           strstr(lower, "\\appdata\\");
}

int main(int argc, char **argv)
{
    char here[MAX_PATH], dll_path[MAX_PATH], base_default[MAX_PATH], home_default[MAX_PATH];
    const char *base = NULL, *home = NULL;
    double seconds = 30, t = 0, slowest = 0, init_s;
    int sound = 0, net = 0, i, state, code;
    long frames = 0;
    const char *engine_argv[256];
    int engine_argc = 0;
    HMODULE dll;
    ete_get_api_t get_api;
    static ete_import_t import;
    const ete_export_t *ete;

    no_dialogs();
    setvbuf(stdout, NULL, _IOFBF, 1 << 16);
    {
        LARGE_INTEGER f, c;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&c);
        clock_scale = 1.0 / (double)f.QuadPart;
        clock_start = (double)c.QuadPart * clock_scale;
    }

    folder_of_this_program(here, sizeof(here));
    snprintf(dll_path, sizeof(dll_path), "%setlengine.dll", here);
    snprintf(base_default, sizeof(base_default), "%s..", here);
    snprintf(home_default, sizeof(home_default), "%setlhome", here);

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-base") && i + 1 < argc)
            base = argv[++i];
        else if (!strcmp(argv[i], "-home") && i + 1 < argc)
            home = argv[++i];
        else if (!strcmp(argv[i], "-seconds") && i + 1 < argc)
            seconds = atof(argv[++i]);
        else if (!strcmp(argv[i], "-sound"))
            sound = 1;
        else if (!strcmp(argv[i], "-net"))
            net = 1;
        else if (!strcmp(argv[i], "-cmd") && i + 2 < argc) {
            if (num_cmds < MAX_CMDS) {
                cmds[num_cmds].at = atof(argv[i + 1]);
                cmds[num_cmds].text = argv[i + 2];
                num_cmds++;
            }
            i += 2;
        } else if (engine_argc < (int)(sizeof(engine_argv) / sizeof(engine_argv[0])) - 8)   /* room for the defaults below */
            engine_argv[engine_argc++] = argv[i];
    }
    if (!sound) {
        engine_argv[engine_argc++] = "+set";
        engine_argv[engine_argc++] = "s_initsound";
        engine_argv[engine_argc++] = "0";
    }
    if (!net) {
        engine_argv[engine_argc++] = "+set";
        engine_argv[engine_argc++] = "net_enabled";
        engine_argv[engine_argc++] = "0";
    }
    engine_argv[engine_argc] = NULL;

    {
        static char base_full[MAX_PATH], home_full[MAX_PATH];
        GetFullPathNameA(base ? base : base_default, sizeof(base_full), base_full, NULL);
        GetFullPathNameA(home ? home : home_default, sizeof(home_full), home_full, NULL);
        base = base_full;
        home = home_full;
    }
    if (is_users_et_folder(home)) {
        fprintf(stdout, "etlhost: refusing home path %s: it is (or is under) the user's own ET: Legacy folders\n", home);
        return 2;
    }
    CreateDirectoryA(home, NULL);

    dll = LoadLibraryA(dll_path);
    if (!dll) {
        fprintf(stdout, "etlhost: cannot load %s (error %lu)\n", dll_path, GetLastError());
        return 2;
    }
    get_api = (ete_get_api_t)GetProcAddress(dll, ETE_GET_API_NAME);
    import.api_version = ETE_API_VERSION;
    import.base_path = base;
    import.home_path = home;
    import.print = host_print;
    ete = get_api ? get_api(&import) : NULL;
    if (!ete) {
        fprintf(stdout, "etlhost: %s has no %s for API version %d\n", dll_path, ETE_GET_API_NAME, ETE_API_VERSION);
        return 2;
    }

    fprintf(stdout, "etlhost: base %s, home %s, %.0f s\netlhost: command line:", base, home, seconds);
    for (i = 0; i < engine_argc; i++)
        fprintf(stdout, " %s", engine_argv[i]);
    fputs("\n", stdout);
    fflush(stdout);

    state = ete->init(engine_argc, engine_argv);
    init_s = now_seconds();
    fprintf(stdout, "etlhost: init done in %.1f s, state %d\n", init_s, state);

    while (state == ETE_RUNNING) {
        double before = now_seconds(), took;
        t = before - init_s;
        if (t >= seconds)
            break;
        run_cmds(ete, t);
        state = ete->frame();
        took = now_seconds() - before;
        if (took > slowest)
            slowest = took;
        frames++;
    }

    if (state == ETE_RUNNING) {
        /* what the server ran, for the log */
        ete->command("serverinfo");
        state = ete->frame();
    }

    if (state == ETE_FATAL) {
        fprintf(stdout, "etlhost: FATAL at %.1f s: %s\n", t, ete->error());
        code = 2;
    } else if (state == ETE_QUIT) {
        fprintf(stdout, "etlhost: the engine quit at %.1f s\n", t);
        code = 1;
    } else {
        ete->shutdown();
        code = 0;
    }
    fprintf(stdout, "etlhost: %ld frames in %.1f s (slowest %.0f ms), exit %d\n", frames, t, slowest * 1000, code);
    fflush(stdout);
    return code;
}
