/*
etlhost - the headless test host for the ET: Legacy engine DLL (STEP3-PLAN.md 3b, 2026-12-11)

Loads etlengine.dll (etlengine.so on Linux) from beside itself, starts ET: Legacy with the null GL (no
window) and no sound, runs it on the clock for a while and prints everything
the engine says, so a map's scripts, entities and game code can be checked
without the game or any window. The shape of src/doom3/host/d3host.c.

    etlhost [-base <dir>] [-home <dir>] [-seconds <n>] [-hz <n>] [-sound] [-net]
            [-scene <file> [-scene-every <n>]] [-cmd <at> <text>]... [+cmd args]...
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
-hz      pace the frames as a screen with vsync at <n> Hz does, and count the
         refreshes missed after the first 3 s (the map's first frames are
         slow): what a stutter in the game would be. Default: as fast as ET
         runs
-sound   keep ET's sound (default s_initsound 0)
-net     keep ET's network (default net_enabled 0: a devmap runs over the
         loopback; no socket is opened, so nothing meets a real game - the
         user's own etl.exe holds UDP 27960, 3b's first run met it)
-cmd     a console line at <at> seconds after init: -cmd 5 "status"
-scene   (4a) write the scene export (etlengine.h v2) to <file>, one text
         record per new scene: views, every entity with its model, skin and
         shader names, origin, angles, frames, flags, tag and skeleton, polys
         by shader, lights, coronas, fog calls, remaps. At the end a census of
         the models seen goes to the file and stdout
-scene-every  write every n-th scene only (default 1); the census counts all

The rest goes to the engine's command line as it is. At the end the host
sends "serverinfo" and runs one more frame, so the log shows what map and
game the server ran.

Exit code: 0 ran the whole time, 1 the engine quit, 2 fatal error, 3 crash.

Written fresh for Q2RTX: it only uses inc/etl/etlengine.h. A test tool must
never put anything on the screen, so every Windows error box is switched off
and a crash is printed and ends the process.
*/

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#define ENGINE_FILE "etlengine.dll"
#else
#define _GNU_SOURCE
#include <dlfcn.h>
#include <execinfo.h>
#include <limits.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#define MAX_PATH PATH_MAX
#define ENGINE_FILE "etlengine.so"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <signal.h>
#include <math.h>

#include "etl/etlengine.h"

#define HZ_SETTLE 3.0   /* -hz counts from here, s */

#ifdef _WIN32
static double clock_start;
static double clock_scale;

static double now_seconds(void)
{
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * clock_scale - clock_start;
}

static void clock_init(void)
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    clock_scale = 1.0 / (double)f.QuadPart;
    clock_start = (double)c.QuadPart * clock_scale;
}
#else
static double clock_start;

static double clock_raw(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void clock_init(void)
{
    clock_start = clock_raw();
}

static double now_seconds(void)
{
    return clock_raw() - clock_start;
}
#endif

static void host_print(const char *text)
{
    fputs(text, stdout);
    fflush(stdout);
}

#ifdef _WIN32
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
#else
/* ---- crashes: the signal and the stack, printed (addr2line -e etlengine.so
   names an offset's line) ---- */

static void on_crash(int sig, siginfo_t *info, void *context)
{
    void *stack[32];
    char line[128];
    int n;

    (void)context;
    n = snprintf(line, sizeof(line), "\netlhost: CRASH: signal %d at address %p\n", sig, info->si_addr);
    if (write(STDOUT_FILENO, line, (size_t)n) < 0)
        _exit(3);
    n = backtrace(stack, 32);
    backtrace_symbols_fd(stack, n, STDOUT_FILENO);
    _exit(3);
}

static void no_dialogs(void)
{
    static char alt_stack[1 << 16];     /* a stack overflow leaves none */
    static const int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };
    struct sigaction sa;
    stack_t ss;
    void *warm[1];
    size_t i;

    backtrace(warm, 1);     /* loads libgcc now, not in the handler */
    memset(&ss, 0, sizeof(ss));
    ss.ss_sp = alt_stack;
    ss.ss_size = sizeof(alt_stack);
    sigaltstack(&ss, NULL);
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = on_crash;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;
    for (i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++)
        sigaction(sigs[i], &sa, NULL);
}
#endif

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

#ifdef _WIN32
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

static int full_path(const char *path, char *out, size_t size)
{
    return GetFullPathNameA(path, (DWORD)size, out, NULL) != 0;
}

static void make_folder(const char *path)
{
    CreateDirectoryA(path, NULL);
}

static void *load_engine(const char *path)
{
    HMODULE dll = LoadLibraryA(path);
    if (!dll) {
        fprintf(stdout, "etlhost: cannot load %s (error %lu)\n", path, GetLastError());
        return NULL;
    }
    return (void *)dll;
}

static void *engine_symbol(void *dll, const char *name)
{
    return (void *)GetProcAddress((HMODULE)dll, name);
}
#else
static void folder_of_this_program(char *out, size_t size)
{
    char *slash;
    ssize_t n = readlink("/proc/self/exe", out, size - 1);
    out[n > 0 ? n : 0] = '\0';
    slash = strrchr(out, '/');
    if (slash)
        slash[1] = '\0';
}

/* absolute, links resolved; the last part need not exist yet */
static int full_path(const char *path, char *out, size_t size)
{
    char real[PATH_MAX], parent[PATH_MAX];
    const char *name;
    char *slash;
    size_t len;

    if (realpath(path, real))
        return snprintf(out, size, "%s", real) < (int)size;
    if (snprintf(parent, sizeof(parent), "%s", path) >= (int)sizeof(parent))
        return 0;
    len = strlen(parent);
    while (len > 1 && parent[len - 1] == '/')
        parent[--len] = '\0';
    slash = strrchr(parent, '/');
    name = slash ? slash + 1 : parent;
    if (!strcmp(name, "..") || !strcmp(name, "."))
        return 0;
    if (!slash) {
        if (!realpath(".", real))
            return 0;
    } else {
        *slash = '\0';
        if (!realpath(slash == parent ? "/" : parent, real))
            return 0;
    }
    return snprintf(out, size, "%s/%s", strcmp(real, "/") ? real : "", name) < (int)size;
}

/* the user's own ET: Legacy folders are never a home path here: ~/.etlegacy
   (sys_unix.c Sys_DefaultHomePath), an install's etmain */
static int is_users_et_folder(const char *path)
{
    char full[MAX_PATH + 1];
    if (!full_path(path, full, MAX_PATH))
        return 1;
    strcat(full, "/");
    return strstr(full, "/.etlegacy/") || strstr(full, "/etlegacy/etmain/") || strstr(full, "/etlegacy/legacy/");
}

static void make_folder(const char *path)
{
    mkdir(path, 0777);
}

static void *load_engine(const char *path)
{
    void *dll = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!dll)
        fprintf(stdout, "etlhost: cannot load %s (%s)\n", path, dlerror());
    return dll;
}

static void *engine_symbol(void *dll, const char *name)
{
    return dlsym(dll, name);
}
#endif

/* ---- the scene dump (4a) ---- */

static FILE *scene_file;
static int scene_every = 1;
static int scene_last_serial, scene_count, scene_world_serial = -1, scene_remap_serial = -1;
static int scene_assets_listed[3];
static const char *model_type_name(int t);

/* the assets registered since the last record: every name, once */
static void scene_assets(const ete_export_t *ete, FILE *o)
{
    static const char *kinds[3] = { "model", "shader", "skin" };
    int k, h, n;
    for (k = 0; k < 3; k++) {
        n = ete->asset_count(k);
        if (n < scene_assets_listed[k])     /* the renderer started over (vid_restart, new level) */
            scene_assets_listed[k] = 0;
        for (h = scene_assets_listed[k] ? scene_assets_listed[k] : 1; h < n; h++) {
            const char *name = ete->asset_name(k, h);
            if (k == ETE_ASSET_MODEL)
                fprintf(o, " asset %s %d %s \"%s\"\n", kinds[k], h, model_type_name(ete->model_type(h)), name ? name : "");
            else
                fprintf(o, " asset %s %d \"%s\"\n", kinds[k], h, name ? name : "");
        }
        scene_assets_listed[k] = n;
    }
}

static const char *ent_type_name(int t)
{
    static const char *names[] = { "model", "poly", "sprite", "splash", "beam", "rail_core",
                                   "rail_core_taper", "rail_rings", "lightning", "portal" };
    return (t >= 0 && t < (int)(sizeof(names) / sizeof(names[0]))) ? names[t] : "?";
}

static const char *model_type_name(int t)
{
    static const char *names[] = { "none", "brush", "md3", "mds", "mdc", "mdm", "mdx" };
    return (t >= 0 && t < (int)(sizeof(names) / sizeof(names[0]))) ? names[t] : "?";
}

/* pitch, yaw, roll in degrees from axis rows forward, left, up; the scale
   from the forward row's length */
static float axis_angles(const float axis[3][3], float angles[3])
{
    const double r2d = 57.29577951308232;
    double len = sqrt(axis[0][0] * axis[0][0] + axis[0][1] * axis[0][1] + axis[0][2] * axis[0][2]);
    double f[3], l2, u2;
    if (len < 1e-6)
        len = 1;
    f[0] = axis[0][0] / len; f[1] = axis[0][1] / len; f[2] = axis[0][2] / len;
    l2 = axis[1][2] / len;
    u2 = axis[2][2] / len;
    angles[0] = (float)(atan2(-f[2], sqrt(f[0] * f[0] + f[1] * f[1])) * r2d);
    angles[1] = (float)(atan2(f[1], f[0]) * r2d);
    angles[2] = (float)(atan2(l2, u2) * r2d);
    return (float)len;
}

static const char *view_kind(const ete_view_t *v)
{
    if (v->rdflags & ETE_RDF_NOWORLDMODEL)
        return "noworld";
    if (v->rdflags & ETE_RDF_SKYBOXPORTAL)
        return "sky";
    return "world";
}

/* census: every model (or sprite/poly shader) seen, per view kind */
#define CENSUS_MAX 4096
static struct census_s {
    char    key[160];
    int     type, model_type;
    int     scenes;         /* scenes it was in */
    int     max;            /* most at once */
    int     cur, cur_serial;
    float   first_origin[3];
} census[CENSUS_MAX];
static int census_count, census_scenes;

static void census_add(const char *kind, const ete_entity_t *e, int serial)
{
    char key[160];
    unsigned h = 2166136261u;
    int i, n;
    const char *name = e->model_name && e->model_name[0] ? e->model_name :
                       (e->shader_name && e->shader_name[0] ? e->shader_name : "-");
    snprintf(key, sizeof(key), "%s %s %s %s", kind, ent_type_name(e->type), model_type_name(e->model_type), name);
    for (n = 0; key[n]; n++)
        h = (h ^ (unsigned char)key[n]) * 16777619u;
    for (n = 0; n < CENSUS_MAX; n++) {
        struct census_s *c;
        i = (int)((h + (unsigned)n) % CENSUS_MAX);
        c = &census[i];
        if (!c->key[0]) {
            strcpy(c->key, key);
            c->type = e->type;
            c->model_type = e->model_type;
            memcpy(c->first_origin, e->origin, sizeof(c->first_origin));
            census_count++;
        } else if (strcmp(c->key, key))
            continue;
        if (c->cur_serial != serial) {
            c->cur_serial = serial;
            c->cur = 0;
            c->scenes++;
        }
        if (++c->cur > c->max)
            c->max = c->cur;
        return;
    }
}

static int census_cmp(const void *a, const void *b)
{
    return strcmp(((const struct census_s *)a)->key, ((const struct census_s *)b)->key);
}

static void census_print(FILE *out)
{
    int i, j, mt, by_type[16][2];
    fprintf(out, "census: %d scenes, %d distinct (view kind, entity kind, model kind, name)\n", census_scenes, census_count);
    fprintf(out, "census: %-8s %-8s %-6s %-60s %7s %4s  first seen at\n", "view", "entity", "model", "name", "scenes", "max");
    memset(by_type, 0, sizeof(by_type));
    for (i = 0; i < CENSUS_MAX; i++) {
        const struct census_s *c = &census[i];
        if (!c->key[0])
            continue;
        mt = (c->model_type >= 0 && c->model_type < 16) ? c->model_type : 0;
        by_type[mt][0]++;
        by_type[mt][1] += c->max;
    }
    qsort(census, CENSUS_MAX, sizeof(census[0]), census_cmp);
    for (i = 0; i < CENSUS_MAX; i++) {
        const struct census_s *c = &census[i];
        char view[16], ent[24], model[8], name[160];
        if (!c->key[0])
            continue;
        if (sscanf(c->key, "%15s %23s %7s %159[^\n]", view, ent, model, name) != 4)
            continue;
        fprintf(out, "census: %-8s %-8s %-6s %-60s %7d %4d  %.0f %.0f %.0f\n", view, ent, model, name,
                c->scenes, c->max, c->first_origin[0], c->first_origin[1], c->first_origin[2]);
    }
    for (j = 0; j < 7; j++)
        if (by_type[j][0])
            fprintf(out, "census: model kind %-6s %4d distinct, sum of their most-at-once %d\n",
                    model_type_name(j), by_type[j][0], by_type[j][1]);
}

/* the export against the stock renderer's own counts (version 5), every scene */
static struct {
    int     scenes, mismatched;
    long    ents, ref_ents, polys, ref_polys, lights, ref_lights, coronas, ref_coronas, decals, ref_decals;
    long    dropped;
    int     first_bad_serial;
} check;

static void check_add(const ete_scene_t *s)
{
    /* every poly buffer becomes polys of the export: compare calls with calls */
    int polys_calls = 0, lights = 0, coronas = 0, i, bad;

    for (i = 0; i < s->num_polys; i++)
        if (!s->polys[i].num_indexes)
            polys_calls++;
    /* as GL1 takes them: a light with a radius and an intensity, a corona
       that is visible (the export keeps every call, with its flag) */
    for (i = 0; i < s->num_lights; i++)
        if (s->lights[i].radius > 0 && s->lights[i].intensity > 0)
            lights++;
    for (i = 0; i < s->num_coronas; i++)
        if (s->coronas[i].visible)
            coronas++;
    check.scenes++;
    check.ents += s->num_entities;          check.ref_ents += s->ref.entities;
    check.polys += polys_calls;             check.ref_polys += s->ref.polys;
    check.lights += lights;                 check.ref_lights += s->ref.lights;
    check.coronas += coronas;               check.ref_coronas += s->ref.coronas;
    check.decals += s->num_decals;          check.ref_decals += s->ref.decals;
    check.dropped += s->dropped_entities + s->dropped_polys + s->dropped_bones;
    /* GL1 adds decals of its own (blob shadows under some models,
       tr_decals.c), so it may have more, never fewer */
    bad = s->num_entities != s->ref.entities || polys_calls != s->ref.polys || lights != s->ref.lights ||
          coronas != s->ref.coronas || s->num_decals > s->ref.decals;
    if (bad && !check.mismatched++)
        check.first_bad_serial = s->serial;
}

static void check_print(FILE *out)
{
    fprintf(out, "check: %d scenes against the stock renderer's counts: %d differ%s\n", check.scenes, check.mismatched,
            check.mismatched ? "" : " (all match)");
    if (check.mismatched)
        fprintf(out, "check: first different scene %d\n", check.first_bad_serial);
    fprintf(out, "check: entities %ld / stock %ld, polys %ld / %ld, lights %ld / %ld, visible coronas %ld / %ld, decals %ld / %ld (stock adds its blob shadows), dropped %ld\n",
            check.ents, check.ref_ents, check.polys, check.ref_polys, check.lights, check.ref_lights, check.coronas,
            check.ref_coronas, check.decals, check.ref_decals, check.dropped);
}

static void scene_dump(const ete_export_t *ete, const ete_scene_t *s, double t)
{
    FILE *o = scene_file;
    int i, j, write = (scene_count++ % scene_every) == 0;

    census_scenes++;
    check_add(s);
    for (i = 0; i < s->num_views; i++) {
        const ete_view_t *v = &s->views[i];
        for (j = 0; j < v->num_entities; j++)
            census_add(view_kind(v), &s->entities[v->first_entity + j], s->serial);
    }
    if (!write)
        return;

    fprintf(o, "scene %d t %.3f world \"%s\" views %d ents %d bones %d polys %d verts %d idx %d lights %d coronas %d fog %d remaps %d dropped %d/%d/%d\n",
            s->serial, t, s->world, s->num_views, s->num_entities, s->num_bones, s->num_polys, s->num_poly_verts,
            s->num_poly_indexes, s->num_lights, s->num_coronas, s->num_fog_calls, s->num_remaps,
            s->dropped_entities, s->dropped_polys, s->dropped_bones);
    if (s->world_serial != scene_world_serial) {
        scene_world_serial = s->world_serial;
        fprintf(o, " sun color %.3f %.3f %.3f dir %.3f %.3f %.3f\n", s->sun_color[0], s->sun_color[1], s->sun_color[2],
                s->sun_dir[0], s->sun_dir[1], s->sun_dir[2]);
        fprintf(o, " assets models %d shaders %d skins %d\n", ete->asset_count(ETE_ASSET_MODEL),
                ete->asset_count(ETE_ASSET_SHADER), ete->asset_count(ETE_ASSET_SKIN));
    }
    scene_assets(ete, o);
    if (s->remap_serial != scene_remap_serial) {
        scene_remap_serial = s->remap_serial;
        for (i = 0; i < s->num_remaps; i++)
            fprintf(o, " remap \"%s\" -> \"%s\" at \"%s\"\n", s->remaps[i].old_name, s->remaps[i].new_name, s->remaps[i].offset_time);
    }
    for (i = 0; i < s->num_fog_calls; i++) {
        const ete_fog_call_t *f = &s->fog_calls[i];
        fprintf(o, " fogcall %s var %d %d %d color %.2f %.2f %.2f value %g\n", f->kind == ETE_FOG_SET ? "set" : "global",
                f->var, f->arg1, f->arg2, f->color[0], f->color[1], f->color[2], f->value);
    }
    for (i = 0; i < s->num_views; i++) {
        const ete_view_t *v = &s->views[i];
        float ang[3];
        axis_angles(v->axis, ang);
        fprintf(o, " view %d %s flags 0x%x rect %d %d %d %d fov %.1f %.1f org %.1f %.1f %.1f ang %.1f %.1f %.1f time %d fog %d %.0f..%.0f ents %d polys %d lights %d coronas %d\n",
                i, view_kind(v), v->rdflags, v->x, v->y, v->width, v->height, v->fov_x, v->fov_y,
                v->origin[0], v->origin[1], v->origin[2], ang[0], ang[1], ang[2], v->time,
                v->fog.mode, v->fog.start, v->fog.end, v->num_entities, v->num_polys, v->num_lights, v->num_coronas);
        for (j = 0; j < v->num_entities; j++) {
            int n = v->first_entity + j;
            const ete_entity_t *e = &s->entities[n];
            float sc = axis_angles(e->axis, ang);
            fprintf(o, "  ent %d %s %s \"%s\" org %.1f %.1f %.1f ang %.1f %.1f %.1f",
                    n, ent_type_name(e->type), model_type_name(e->model_type), e->model_name,
                    e->origin[0], e->origin[1], e->origin[2], ang[0], ang[1], ang[2]);
            if (e->scaled)
                fprintf(o, " scale %.3f", sc);
            if (e->renderfx)
                fprintf(o, " rf 0x%x", e->renderfx);
            if (e->type == ETE_ENT_MODEL && e->model_type != ETE_MODEL_MDM && (e->frame || e->old_frame))
                fprintf(o, " frame %d/%d %.2f", e->frame, e->old_frame, e->backlerp);
            if (e->skin_num)
                fprintf(o, " skinnum %d", e->skin_num);
            if (e->skin_name[0])
                fprintf(o, " skin \"%s\"", e->skin_name);
            if (e->shader_name[0])
                fprintf(o, " shader \"%s\"", e->shader_name);
            if (e->shader_rgba[0] || e->shader_rgba[1] || e->shader_rgba[2] || e->shader_rgba[3])
                fprintf(o, " rgba %d,%d,%d,%d", e->shader_rgba[0], e->shader_rgba[1], e->shader_rgba[2], e->shader_rgba[3]);
            if (e->type == ETE_ENT_SPRITE)
                fprintf(o, " radius %.1f rot %.0f", e->radius, e->rotation);
            if (e->tag_name[0])
                fprintf(o, " tag \"%s\" on %d", e->tag_name, e->tag_parent);
            if (e->model_type == ETE_MODEL_MDM) {
                fprintf(o, " legs %d/%d %.2f \"%s\" torso %d/%d %.2f \"%s\" bones %d", e->frame, e->old_frame, e->backlerp,
                        ete->asset_name(ETE_ASSET_MODEL, e->frame_model), e->torso_frame, e->old_torso_frame,
                        e->torso_backlerp, ete->asset_name(ETE_ASSET_MODEL, e->torso_frame_model), e->num_bones);
                if (e->num_bones > 0) {
                    const ete_bone_t *b0 = &s->bones[e->first_bone];
                    const ete_bone_t *bl = &s->bones[e->first_bone + e->num_bones - 1];
                    fprintf(o, " bone0 %.1f %.1f %.1f bone%d %.1f %.1f %.1f", b0->origin[0], b0->origin[1], b0->origin[2],
                            e->num_bones - 1, bl->origin[0], bl->origin[1], bl->origin[2]);
                }
            }
            fputs("\n", o);
        }
        /* polys by shader */
        for (j = 0; j < v->num_polys; j++) {
            const ete_poly_t *p = &s->polys[v->first_poly + j];
            int k, count = 0, verts = 0, seen = 0;
            for (k = 0; k < j && !seen; k++)
                seen = s->polys[v->first_poly + k].shader == p->shader;
            if (seen)
                continue;
            for (k = j; k < v->num_polys; k++)
                if (s->polys[v->first_poly + k].shader == p->shader) {
                    count++;
                    verts += s->polys[v->first_poly + k].num_verts;
                }
            fprintf(o, "  polys \"%s\" %d (%d verts)%s at %.1f %.1f %.1f\n", p->shader_name, count, verts,
                    p->num_indexes ? " buffer" : "", s->poly_verts[p->first_vert].xyz[0],
                    s->poly_verts[p->first_vert].xyz[1], s->poly_verts[p->first_vert].xyz[2]);
        }
        for (j = 0; j < v->num_lights; j++) {
            const ete_light_t *l = &s->lights[v->first_light + j];
            fprintf(o, "  light org %.1f %.1f %.1f radius %.0f intensity %.2f color %.2f %.2f %.2f flags 0x%x\n",
                    l->origin[0], l->origin[1], l->origin[2], l->radius, l->intensity, l->color[0], l->color[1], l->color[2], l->flags);
        }
        for (j = 0; j < v->num_coronas; j++) {
            const ete_corona_t *c = &s->coronas[v->first_corona + j];
            fprintf(o, "  corona org %.1f %.1f %.1f color %.2f %.2f %.2f scale %.2f id %d %s\n", c->origin[0], c->origin[1],
                    c->origin[2], c->color[0], c->color[1], c->color[2], c->scale, c->id, c->visible ? "visible" : "hidden");
        }
    }
}

int main(int argc, char **argv)
{
    char here[MAX_PATH], dll_path[MAX_PATH], base_default[MAX_PATH], home_default[MAX_PATH];
    const char *base = NULL, *home = NULL;
    double seconds = 30, t = 0, slowest = 0, init_s;
    double hz = 0, next_tick = 0;
    long missed = 0;
    int sound = 0, net = 0, i, state, code;
    long frames = 0;
    const char *engine_argv[256];
    int engine_argc = 0;
    void *dll;
    ete_get_api_t get_api;
    static ete_import_t import;
    const ete_export_t *ete;
    const char *scene_path = NULL;

    no_dialogs();
    setvbuf(stdout, NULL, _IOFBF, 1 << 16);
    clock_init();

    folder_of_this_program(here, sizeof(here));
    snprintf(dll_path, sizeof(dll_path), "%s" ENGINE_FILE, here);
    snprintf(base_default, sizeof(base_default), "%s..", here);
    snprintf(home_default, sizeof(home_default), "%setlhome", here);

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-base") && i + 1 < argc)
            base = argv[++i];
        else if (!strcmp(argv[i], "-home") && i + 1 < argc)
            home = argv[++i];
        else if (!strcmp(argv[i], "-seconds") && i + 1 < argc)
            seconds = atof(argv[++i]);
        else if (!strcmp(argv[i], "-hz") && i + 1 < argc)
            hz = atof(argv[++i]);
        else if (!strcmp(argv[i], "-sound"))
            sound = 1;
        else if (!strcmp(argv[i], "-net"))
            net = 1;
        else if (!strcmp(argv[i], "-scene") && i + 1 < argc)
            scene_path = argv[++i];
        else if (!strcmp(argv[i], "-scene-every") && i + 1 < argc) {
            scene_every = atoi(argv[++i]);
            if (scene_every < 1)
                scene_every = 1;
        }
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
        if (!full_path(base ? base : base_default, base_full, sizeof(base_full)) ||
            !full_path(home ? home : home_default, home_full, sizeof(home_full))) {
            fprintf(stdout, "etlhost: no such base or home folder\n");
            return 2;
        }
        base = base_full;
        home = home_full;
    }
    if (is_users_et_folder(home)) {
        fprintf(stdout, "etlhost: refusing home path %s: it is (or is under) the user's own ET: Legacy folders\n", home);
        return 2;
    }
    make_folder(home);

    dll = load_engine(dll_path);
    if (!dll)
        return 2;
    get_api = (ete_get_api_t)engine_symbol(dll, ETE_GET_API_NAME);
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

    if (scene_path) {
        scene_file = fopen(scene_path, "w");
        if (!scene_file) {
            fprintf(stdout, "etlhost: cannot write %s\n", scene_path);
            return 2;
        }
        setvbuf(scene_file, NULL, _IOFBF, 1 << 20);
    }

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
        if (scene_file && state == ETE_RUNNING) {
            const ete_scene_t *sc = ete->scene();
            if (sc && sc->serial != scene_last_serial) {
                scene_last_serial = sc->serial;
                scene_dump(ete, sc, t);
            }
        }
        took = now_seconds() - before;
        if (hz > 0) {
            /* a screen with vsync: the frame is shown at the next refresh, and
               each refresh it was too late for repeats the one before */
            double now = now_seconds();
            if (next_tick == 0)
                next_tick = now;
            next_tick += 1.0 / hz;
            while (next_tick < now) {
                next_tick += 1.0 / hz;
                if (t >= HZ_SETTLE)
                    missed++;
            }
            while (now_seconds() < next_tick)
                ;
        }
        if (took > slowest)
            slowest = took;
        frames++;
    }

    if (state == ETE_RUNNING) {
        /* what the server ran, for the log */
        ete->command("serverinfo");
        state = ete->frame();
    }

    if (scene_file) {
        census_print(scene_file);
        census_print(stdout);
        check_print(scene_file);
        check_print(stdout);
        fclose(scene_file);
        scene_file = NULL;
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
    if (hz > 0 && t > HZ_SETTLE)
        fprintf(stdout, "etlhost: at %.0f Hz: %ld refreshes missed, %.1f a second (from %.0f s on)\n",
                hz, missed, missed / (t - HZ_SETTLE), HZ_SETTLE);
    fprintf(stdout, "etlhost: %ld frames in %.1f s (slowest %.0f ms), exit %d\n", frames, t, slowest * 1000, code);
    fflush(stdout);
    return code;
}
