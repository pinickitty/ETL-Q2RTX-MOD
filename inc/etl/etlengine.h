/*
The interface between a host - Q2RTX, or the headless test host etlhost.exe -
and the ET: Legacy engine DLL (etlengine.dll: ET: Legacy 2.86.2's client and
server engine, as legacy_eg tag v2.86.2_eG_v1.0.7.1 has it, behind our own
platform layer, src/etl/sys/etl_sys.c).

Written fresh for Q2RTX. Plain C so either side can include it. Nothing here
comes from ET: Legacy: the engine and everything derived from it stays in the
ET DLLs (licence rule, the same as Doom 3's, user decision 2026-12-11; ET:
Legacy is GPLv3, Q2RTX GPLv2 - the boundary is this plain-C API between
separate binaries).

The engine runs on the host's thread: init, frame, command and shutdown are
called from one thread only.

VERSIONING: strict. ETE_GetAPI returns NULL unless import->api_version is
ETE_API_VERSION exactly. The structs are only ever appended to: a new version
adds fields at the end and says "version n:" beside them; nothing is removed,
reordered or retyped.
*/

#ifndef ETLENGINE_H
#define ETLENGINE_H

#ifdef __cplusplus
extern "C" {
#endif

#define ETE_API_VERSION     1

typedef struct ete_import_s {
    int         api_version;        // ETE_API_VERSION
    // the folder holding etmain/ (and legacy/, legacy_eg/): fs_basepath
    const char  *base_path;
    // configs, logs, downloads; made if missing: fs_homepath. Never the
    // user's own ET: Legacy folders (Documents\ETLegacy)
    const char  *home_path;
    // console text, host thread
    void        (*print)(const char *text);
} ete_import_t;

// what frame() returns
#define ETE_RUNNING     0
#define ETE_QUIT        1           // the engine quit (the "quit" command)
#define ETE_FATAL       (-1)        // a fatal error: error() says it; the engine is dead

typedef struct ete_export_s {
    int         api_version;        // ETE_API_VERSION

    // ET: Legacy's command line, e.g. "+set" "fs_game" "legacy" "+devmap" "oasis".
    // ETE_RUNNING, or ETE_QUIT / ETE_FATAL if the engine stopped while starting
    int         (*init)(int argc, const char **argv);
    // one engine frame (Com_Frame: input, server, client, sound, screen)
    int         (*frame)(void);
    // console text, appended to the command buffer
    void        (*command)(const char *text);
    // the fatal error's text, or ""
    const char  *(*error)(void);
    // writes the config and shuts the engine down; it cannot be started again
    void        (*shutdown)(void);
} ete_export_t;

// etlengine.dll's one export; NULL if the api_version is not this one. The
// engine keeps the import pointer: it must live as long as the engine does.
typedef const ete_export_t *(*ete_get_api_t)(const ete_import_t *import);
#define ETE_GET_API_NAME    "ETE_GetAPI"

#ifdef __cplusplus
}
#endif

#endif // ETLENGINE_H
