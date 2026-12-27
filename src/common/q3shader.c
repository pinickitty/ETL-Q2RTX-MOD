/*
Copyright (C) 2026 Matt Stewart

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

//
// q3shader.c -- reading Quake III Arena's scripts/*.shader (see q3shader.h)
//
// The scripts are indexed when they are first needed - each shader name and
// where its body starts - and a shader is parsed the first time something
// looks it up. That keeps a Quake II session from paying anything for the
// ~2000 shaders Quake III ships when no Quake III map is ever loaded.
//
// When two scripts define the same name, the one read LAST wins, which is
// what Quake III itself does (ScanAndLoadShaderFiles concatenates the files in
// reverse so the later ones are found first). FS_ListFiles names each script
// once and FS_LoadFile reads the highest-priority copy, so a pak that replaces
// gfx.shader wholesale replaces it here too.
//

#include "shared/shared.h"
#include "common/common.h"
#include "common/cmd.h"
#include "common/cvar.h"
#include "common/files.h"
#include "common/utils.h"
#include "common/zone.h"
#include "common/q3shader.h"
#include "format/bsp3.h"

#define Q3S_HASH_SIZE   2048

typedef struct q3entry_s {
    struct q3entry_s    *hash_next;
    char                name[MAX_QPATH];
    int                 file;       // index into q3_files
    const char          *body;      // the '{' that opens the shader
    int                 line;
    q3shader_t          *parsed;    // NULL until first looked up
} q3entry_t;

typedef struct {
    char    path[MAX_QPATH];
    char    *text;
    bool    downloaded;     // from a pak a Quake III server sent: adds, never replaces
} q3file_t;

// Two indexes: Quake III's scripts and Enemy Territory's. The two games give
// different shaders the same names (scripts/common.shader, textures/common/*),
// and only one game's scripts are on the path at a time (files.c FS_SEARCH_ET),
// so each is read under its own mode and kept: going from one game's map to
// the other's frees nothing, and a pointer handed out stays good.
#define Q3RTX_HASH_SIZE 256

// one name's lines in a .rtxshader side file
typedef struct q3rtxentry_s {
    struct q3rtxentry_s *hash_next;
    char                name[MAX_QPATH];
    q3rtx_t             rtx;
} q3rtxentry_t;

typedef struct {
    q3file_t    *files;
    int         num_files, max_files;
    q3entry_t   *hash[Q3S_HASH_SIZE];
    int         num_shaders;
    bool        loaded;
    // scripts/*.rtxshader (RTX KEYWORDS), and which have been read
    q3rtxentry_t *rtx_hash[Q3RTX_HASH_SIZE];
    char        (*rtx_files)[MAX_QPATH];
    int         num_rtx_files;
} q3universe_t;

static q3universe_t q3_universe[2];     // [1]: Enemy Territory's (FS_ETMode)

#define Q3U             (&q3_universe[FS_ETMode() ? 1 : 0])
#define q3_files        (Q3U->files)
#define q3_num_files    (Q3U->num_files)
#define q3_max_files    (Q3U->max_files)
#define q3_hash         (Q3U->hash)
#define q3_num_shaders  (Q3U->num_shaders)
#define q3_loaded       (Q3U->loaded)

/*
===============================================================================

TOKENS

Quake III's COM_ParseExt: whitespace and both kinds of C comment are skipped, a
"quoted string" is one token, and when a line break is not allowed the token
comes back empty at the end of the line - which is how a directive with a
variable number of arguments knows it has run out of them.

===============================================================================
*/

static char q3_token[MAX_TOKEN_CHARS];
static int  q3_line;
static const char *rtx_parse_file = "";     // the script parse_shader reads, for the RTX keywords' messages

static const char *skip_whitespace(const char *data, bool *newlines)
{
    int c;

    while ((c = *(const unsigned char *)data) <= ' ') {
        if (!c)
            return NULL;
        if (c == '\n') {
            q3_line++;
            *newlines = true;
        }
        data++;
    }

    return data;
}

static const char *q3_parse(const char **data_p, bool allow_line_breaks)
{
    const char  *data = *data_p;
    bool        newlines = false;
    int         len = 0, c;

    q3_token[0] = 0;

    if (!data) {
        *data_p = NULL;
        return q3_token;
    }

    while (1) {
        const char *line_end = data;    // where this stretch of whitespace starts

        data = skip_whitespace(data, &newlines);
        if (!data) {
            *data_p = NULL;
            return q3_token;
        }
        if (newlines && !allow_line_breaks) {
            /* STOP AT THE LINE BREAK, NOT PAST IT. Every directive is followed
               by skip_rest_of_line, which then ends THIS line. Left past the
               break, a directive that reads to the end of its line - animMap's
               frame list, above all - had skip_rest_of_line throw away the
               NEXT line: an animMap stage's blendFunc GL_ONE GL_ONE. Every
               animated flame then drew as an opaque card over its own black
               background, and q3dm1's computer disc as its "III" letters on
               black over the disc (Matt, 2026-11-16). */
            while (*line_end != '\n')
                line_end++;
            for (const char *p = line_end; p < data; p++) {
                if (*p == '\n')
                    q3_line--;  // skip_rest_of_line and the next token count them again
            }
            *data_p = line_end;
            return q3_token;
        }

        c = *data;
        if (c == '/' && data[1] == '/') {
            data += 2;
            while (*data && *data != '\n')
                data++;
        } else if (c == '/' && data[1] == '*') {
            data += 2;
            while (*data && !(*data == '*' && data[1] == '/')) {
                if (*data == '\n')
                    q3_line++;
                data++;
            }
            if (*data)
                data += 2;
        } else {
            break;
        }
    }

    if (c == '\"') {
        data++;
        while (1) {
            c = *data++;
            if (c == '\"' || !c)
                break;
            if (c == '\n')
                q3_line++;
            if (len < MAX_TOKEN_CHARS - 1)
                q3_token[len++] = c;
        }
        q3_token[len] = 0;
        *data_p = c ? data : data - 1;
        return q3_token;
    }

    do {
        if (len < MAX_TOKEN_CHARS - 1)
            q3_token[len++] = c;
        data++;
        c = *(const unsigned char *)data;
    } while (c > ' ');

    q3_token[len] = 0;
    *data_p = data;
    return q3_token;
}

// Skips what is left of the current line.
static void skip_rest_of_line(const char **data_p)
{
    const char *p = *data_p;

    if (!p)
        return;

    while (*p && *p != '\n')
        p++;
    if (*p) {
        p++;
        q3_line++;
    }
    *data_p = p;
}

// Skips a { } block whose '{' has already been read, nested blocks included.
static void skip_braced_section(const char **data_p, int depth)
{
    const char *tok;

    do {
        tok = q3_parse(data_p, true);
        if (!tok[0] && !*data_p)
            return;
        if (tok[1] == 0) {
            if (tok[0] == '{')
                depth++;
            else if (tok[0] == '}')
                depth--;
        }
    } while (depth > 0 && *data_p);
}

/*
===============================================================================

INDEX

===============================================================================
*/

static void strip_extension_lower(const char *in, char *out, size_t size)
{
    Q_strlcpy(out, in, size);
    Q_strlwr(out);

    char *dot = strrchr(out, '.');
    char *slash = strrchr(out, '/');
    if (dot && (!slash || dot > slash))
        *dot = 0;

    for (char *p = out; *p; p++)
        if (*p == '\\')
            *p = '/';
}

static void rtx_scan_scripts(bool added_later);
static void rtx_free_scripts(bool free_them);

static q3entry_t *find_entry(const char *name)
{
    unsigned hash = Com_HashString(name, Q3S_HASH_SIZE);

    for (q3entry_t *e = q3_hash[hash]; e; e = e->hash_next)
        if (!strcmp(e->name, name))
            return e;

    return NULL;
}

static void index_file(int file_index)
{
    const char *p = q3_files[file_index].text;
    char name[MAX_QPATH];

    q3_line = 1;

    while (p) {
        const char *tok = q3_parse(&p, true);
        if (!tok[0])
            break;

        // a stray '{' or '}' between shaders: skip it rather than taking it
        // as a name, so one malformed script cannot shift every shader after it
        if (!strcmp(tok, "{")) {
            skip_braced_section(&p, 1);
            continue;
        }
        if (!strcmp(tok, "}"))
            continue;

        strip_extension_lower(tok, name, sizeof(name));
        int line = q3_line;

        const char *body = p;
        tok = q3_parse(&p, true);
        if (strcmp(tok, "{")) {
            Com_DPrintf("%s:%d: expected '{' after shader '%s', found '%s'\n",
                        q3_files[file_index].path, q3_line, name, tok);
            continue;
        }

        // the opening brace is what the parser starts from
        body = p - 1;
        while (body > q3_files[file_index].text && *body != '{')
            body--;

        skip_braced_section(&p, 1);

        q3entry_t *e = find_entry(name);
        // a downloaded map's script (files.c FS_SEARCH_DOWNLOADED): its own
        // shaders only - its copy of one defined already would change how
        // every other map looks
        if (e && q3_files[file_index].downloaded)
            continue;
        if (!e) {
            unsigned hash = Com_HashString(name, Q3S_HASH_SIZE);
            e = Z_TagMallocz(sizeof(*e), TAG_GENERAL);
            Q_strlcpy(e->name, name, sizeof(e->name));
            e->hash_next = q3_hash[hash];
            q3_hash[hash] = e;
            q3_num_shaders++;
        }

        // a later script replaces an earlier definition
        e->file = file_index;
        e->body = body;
        e->line = line;
    }
}

void Q3Shader_Load(void)
{
    int num_files = 0;
    void **list;

    if (q3_loaded)
        return;
    q3_loaded = true;

    list = FS_ListFiles("scripts", ".shader", 0, &num_files);
    if (!list || !num_files) {
        if (list)
            FS_FreeList(list);
        return;
    }

    /* Team Arena (files.c, FS_SEARCH_TEAMARENA) shares thirteen script NAMES
       with Quake III - models.shader, gfx.shader, sfx.shader, ctf.shader... -
       and an ordinary lookup finds Quake III's, which lacks the shaders Team
       Arena added to its copy. So each script's Team Arena copy is read too
       ("missionpack/scripts/<name>"), kept where it differs from the one the
       lookup found, and indexed FIRST: a shader both define stays Quake III's
       (a later script replaces an earlier definition, index_file), and the
       ones only Team Arena's copy has are there for its maps and models. */
    q3_max_files = num_files * 2;
    q3_files = Z_TagMallocz(sizeof(q3file_t) * q3_max_files, TAG_GENERAL);

    char **ta_text = Z_TagMallocz(sizeof(char *) * num_files, TAG_GENERAL);
    int *ta_len = Z_TagMallocz(sizeof(int) * num_files, TAG_GENERAL);
    for (int i = 0; i < num_files; i++) {
        char *buf = NULL;
        int len = FS_LoadFile(va("missionpack/scripts/%s", (const char *)list[i]), (void **)&buf);
        if (buf && len > 0) {
            ta_text[i] = buf;
            ta_len[i] = len;
        } else if (buf) {
            FS_FreeFile(buf);
        }
    }

    // the scripts an ordinary lookup finds, after the Team Arena copies
    q3file_t *plain = Z_TagMallocz(sizeof(q3file_t) * num_files, TAG_GENERAL);
    int *plain_len = Z_TagMallocz(sizeof(int) * num_files, TAG_GENERAL);
    for (int i = 0; i < num_files; i++) {
        char *buf = NULL;

        Q_concat(plain[i].path, sizeof(plain[i].path), "scripts/", (const char *)list[i]);
        int len = FS_LoadFile(plain[i].path, (void **)&buf);
        if (!buf || len <= 0) {
            if (buf)
                FS_FreeFile(buf);
            continue;
        }
        // FS_LoadFile terminates the buffer
        plain[i].text = buf;
        plain[i].downloaded = FS_FromDownloadedPak(plain[i].path);
        plain_len[i] = len;
    }

    int ta_kept = 0;
    for (int i = 0; i < num_files; i++) {
        if (!ta_text[i])
            continue;
        // the same file (a script only Team Arena has): once is enough
        if (plain[i].text && plain_len[i] == ta_len[i] && !memcmp(plain[i].text, ta_text[i], ta_len[i])) {
            FS_FreeFile(ta_text[i]);
            continue;
        }
        q3file_t *f = &q3_files[q3_num_files++];
        Q_concat(f->path, sizeof(f->path), "missionpack/scripts/", (const char *)list[i]);
        f->text = ta_text[i];
        ta_kept++;
    }
    // the downloaded maps' scripts last (index_file: they only add)
    for (int i = 0; i < num_files; i++)
        if (plain[i].text && !plain[i].downloaded)
            q3_files[q3_num_files++] = plain[i];
    for (int i = 0; i < num_files; i++)
        if (plain[i].text && plain[i].downloaded)
            q3_files[q3_num_files++] = plain[i];

    Z_Free(plain);
    Z_Free(plain_len);
    Z_Free(ta_text);
    Z_Free(ta_len);
    FS_FreeList(list);

    for (int i = 0; i < q3_num_files; i++)
        index_file(i);
    if (ta_kept)
        Com_DPrintf("Quake III shaders: %d Team Arena copies of shared scripts read first\n", ta_kept);

    Com_DPrintf("Indexed %d Quake III shaders from %d scripts\n", q3_num_shaders, q3_num_files);

    rtx_scan_scripts(false);
}

/*
=================
Q3Shader_AddNewScripts

Scripts that came on the path after the list was read (a map a Quake III
server sent, client/q3live.c): each one not read yet is indexed, for the
shaders no script defined before. Nothing indexed changes - a shader already
looked up stays as it is.
=================
*/
void Q3Shader_AddNewScripts(void)
{
    int num_files = 0, first = q3_num_files;
    void **list;

    if (!q3_loaded) {
        Q3Shader_Load();
        return;
    }
    list = FS_ListFiles("scripts", ".shader", 0, &num_files);
    if (!list)
        return;
    for (int i = 0; i < num_files; i++) {
        char path[MAX_QPATH], *buf = NULL;
        bool known = false;
        int len;

        Q_concat(path, sizeof(path), "scripts/", (const char *)list[i]);
        for (int j = 0; j < q3_num_files && !known; j++)
            known = !Q_stricmp(q3_files[j].path, path);
        if (known)
            continue;
        len = FS_LoadFile(path, (void **)&buf);
        if (!buf || len <= 0) {
            if (buf)
                FS_FreeFile(buf);
            continue;
        }
        if (q3_num_files == q3_max_files) {
            q3_max_files = q3_max_files ? q3_max_files * 2 : 64;
            q3_files = Z_Realloc(q3_files, sizeof(q3file_t) * q3_max_files);
        }
        Q_strlcpy(q3_files[q3_num_files].path, path, sizeof(q3_files[0].path));
        q3_files[q3_num_files].text = buf;
        q3_files[q3_num_files].downloaded = true;     // added after the start: adds only
        q3_num_files++;
    }
    FS_FreeList(list);
    for (int i = first; i < q3_num_files; i++)
        index_file(i);
    if (q3_num_files > first)
        Com_Printf("Quake III shaders: %d new script(s), %d shaders in all\n", q3_num_files - first, q3_num_shaders);
    rtx_scan_scripts(true);
}

/*
=================
Q3Shader_AddModScripts

A mod's pk3 put on the path while Enemy Territory plays (files.c
FS_ETAddHomeMod; eG's legacy_v<version>.pk3 downloaded from a pure server):
its own scripts (m97.shader, ddj_poison.shader...) indexed. It is on the path
as a downloaded pak, so a script it carries a copy of (legacy.shader,
models_weapons2.shader...) is read again only where the copy differs, and
then adds only the shaders not defined yet - a server's pk3 never changes a
stock shader (eG v1.0.7.1's 18 copies are byte for byte legacy_v2.86.2's:
nothing of it is lost). An entry already parsed keeps its parse (pointers
handed out stay good).
=================
*/
void Q3Shader_AddModScripts(void)
{
    int num_files = 0, first = q3_num_files;
    void **list;

    if (!q3_loaded) {
        Q3Shader_Load();
        return;
    }
    list = FS_ListFiles("scripts", ".shader", 0, &num_files);
    if (!list)
        return;
    for (int i = 0; i < num_files; i++) {
        char path[MAX_QPATH], *buf = NULL;
        int last = -1, len;

        Q_concat(path, sizeof(path), "scripts/", (const char *)list[i]);
        for (int j = 0; j < q3_num_files; j++)
            if (!Q_stricmp(q3_files[j].path, path))
                last = j;
        len = FS_LoadFile(path, (void **)&buf);
        if (!buf || len <= 0) {
            if (buf)
                FS_FreeFile(buf);
            continue;
        }
        // the copy read before: nothing new
        if (last >= 0 && strlen(q3_files[last].text) == (size_t)len && !memcmp(q3_files[last].text, buf, len)) {
            FS_FreeFile(buf);
            continue;
        }
        if (q3_num_files == q3_max_files) {
            q3_max_files = q3_max_files ? q3_max_files * 2 : 64;
            q3_files = Z_Realloc(q3_files, sizeof(q3file_t) * q3_max_files);
        }
        Q_strlcpy(q3_files[q3_num_files].path, path, sizeof(q3_files[0].path));
        q3_files[q3_num_files].text = buf;
        q3_files[q3_num_files].downloaded = FS_FromDownloadedPak(path);
        q3_num_files++;
    }
    FS_FreeList(list);
    for (int i = first; i < q3_num_files; i++)
        index_file(i);
    if (q3_num_files > first)
        Com_Printf("Enemy Territory shaders: %d script(s) new or replaced by the mod, %d shaders in all\n",
                   q3_num_files - first, q3_num_shaders);
    rtx_scan_scripts(true);
}

static void free_shader(q3shader_t *s)
{
    if (!s)
        return;
    for (int i = 0; i < s->num_stages; i++)
        if (s->stages[i].frames)
            Z_Free(s->stages[i].frames);
    if (s->rtx)
        Z_Free(s->rtx);
    Z_Free(s);
}

/* (online: the install's files only, common/files.c FS_SetOnlineInstall) the
   scripts read again at the next Q3Shader_Load: what was indexed and parsed is
   let go of WITHOUT being freed - the renderer, the collision map and the lamps
   may still hold a parsed shader until their next load. Once per change of the
   file rule, a few MB. */
void Q3Shader_Forget(void)
{
    if (!q3_loaded)
        return;
    for (int i = 0; i < Q3S_HASH_SIZE; i++)
        q3_hash[i] = NULL;
    q3_files = NULL;
    q3_max_files = 0;
    q3_num_files = 0;
    q3_num_shaders = 0;
    q3_loaded = false;
    rtx_free_scripts(false);
}

void Q3Shader_Shutdown(void)
{
    for (int i = 0; i < Q3S_HASH_SIZE; i++) {
        q3entry_t *e = q3_hash[i];
        while (e) {
            q3entry_t *next = e->hash_next;
            free_shader(e->parsed);
            Z_Free(e);
            e = next;
        }
        q3_hash[i] = NULL;
    }

    for (int i = 0; i < q3_num_files; i++)
        FS_FreeFile(q3_files[i].text);
    if (q3_files)
        Z_Free(q3_files);

    q3_files = NULL;
    q3_max_files = 0;
    q3_num_files = 0;
    q3_num_shaders = 0;
    q3_loaded = false;
    rtx_free_scripts(true);
}

bool Q3Shader_Available(void)
{
    return q3_num_shaders > 0;
}

/*
===============================================================================

RTX KEYWORDS (q3shader.h, MAPPING-RTX.md)

A mapper's q3map_rtx_* lines: in the shader itself, in scripts/<any>.rtxshader (a
texture set, on every map) and in maps/<map>.rtxshader (that map only). The
game and the map compiler skip any line that starts with q3map_ (the game's
tr_shader.c SkipRestOfLine, q3map2 looks for a surfaceparm of that name and
finds none), so the prefix is what keeps a stock player's view unchanged.
Read here; vkpt material.c applies them within the fair-play limits.

===============================================================================
*/

static const char *const rtx_field_names[Q3RTX_NUM_FIELDS] = {
    "q3map_rtx_material", "q3map_rtx_roughness", "q3map_rtx_metalness", "q3map_rtx_specular",
    "q3map_rtx_pbr", "q3map_rtx_basemap", "q3map_rtx_normalmap", "q3map_rtx_roughnessmap",
    "q3map_rtx_metalmap", "q3map_rtx_glowmap", "q3map_rtx_glow", "q3map_rtx_light",
    "q3map_rtx_nolight", "q3map_rtx_nopack", "q3map_rtx_ior", "q3map_rtx_thickness",
};

const char *Q3Shader_RtxFieldName(int field)
{
    return field >= 0 && field < Q3RTX_NUM_FIELDS ? rtx_field_names[field] : "?";
}

// the classes q3map_rtx_material knows (material.c rtx_classes has their numbers)
static const char *const rtx_class_names[] = {
    "metal", "plastic", "wood", "stone", "brick", "concrete", "plaster", "tile",
    "gravel", "dirt", "sand", "snow", "grass", "roof", "carpet", "cloth", "paper", "skin",
    "glass", "water", "mirror",
};

static const char *const rtx_stage_settings[] = {
    "normalmap", "roughnessmap", "metalmap", "roughness", "metalness", "specular", "bumpscale", "glow",
};

// a number, or false (the token is not one, or there is none)
static bool rtx_number(const char *tok, float *out)
{
    char *end;
    if (!tok[0])
        return false;
    *out = strtof(tok, &end);
    return end != tok && !*end && isfinite(*out);
}

static q3rtx_t *rtx_alloc(void)
{
    q3rtx_t *r = Z_TagMallocz(sizeof(*r), TAG_GENERAL);
    r->bump_scale = 1.f;
    return r;
}

/* One q3map_rtx_* line, its keyword read already (`keyword`), the rest of the
   line in *text: into *rtx (made when NULL). Warnings name the file and line,
   for the mapper; nothing is set by a line that does not read. */
static void rtx_parse_line(q3rtx_t **rtx, q3rtx_t *fixed, const char *keyword, const char **text,
                           const char *file, int line, const char *shader)
{
    const char *k = keyword + 10;
    char where[MAX_QPATH];
    int field = -1;
    float v;

    Q_snprintf(where, sizeof(where), "%s:%d", file, line);

    for (int i = 0; i < Q3RTX_NUM_FIELDS; i++)
        if (!Q_stricmp(keyword, rtx_field_names[i]))
            field = i;
    if (field < 0 && Q_stricmp(k, "stage")) {
        Com_WPrintf("%s: unknown keyword %s on %s, skipped (MAPPING-RTX.md lists them)\n", where, keyword, shader);
        return;
    }

    q3rtx_t *r = fixed ? fixed : *rtx ? *rtx : (*rtx = rtx_alloc());

    if (field < 0) {
        // q3map_rtx_stage <n> <setting> <value>
        char stage_tok[16], setting[16];
        Q_strlcpy(stage_tok, q3_parse(text, false), sizeof(stage_tok));
        Q_strlcpy(setting, q3_parse(text, false), sizeof(setting));
        const char *value = q3_parse(text, false);
        bool known = false;
        for (int i = 0; i < (int)q_countof(rtx_stage_settings); i++)
            known |= !Q_stricmp(setting, rtx_stage_settings[i]);
        // (a number where the setting is one: "nan" would reach the GPU as it is)
        float number;
        const bool is_path = !Q_stricmp(setting, "normalmap") || !Q_stricmp(setting, "roughnessmap") || !Q_stricmp(setting, "metalmap");
        if (!rtx_number(stage_tok, &v) || v < 0 || v >= Q3S_MAX_STAGES || v != (int)v || !known || !value[0]
            || (!is_path && (!rtx_number(value, &number) || number < 0))) {
            Com_WPrintf("%s: %s on %s: expected <stage 0-%d> <normalmap|roughnessmap|metalmap|roughness|"
                        "metalness|specular|bumpscale|glow> <value>, skipped\n", where, keyword, shader, Q3S_MAX_STAGES - 1);
            return;
        }
        q3rtx_stage_t *sl = NULL;
        for (int i = 0; i < r->num_stage_lines; i++)
            if (r->stage_lines[i].stage == (int)v && !Q_stricmp(r->stage_lines[i].setting, setting))
                sl = &r->stage_lines[i];
        if (!sl) {
            if (r->num_stage_lines == Q3RTX_MAX_STAGE_LINES) {
                Com_WPrintf("%s: more than %d q3map_rtx_stage lines on %s, skipped\n", where, Q3RTX_MAX_STAGE_LINES, shader);
                return;
            }
            sl = &r->stage_lines[r->num_stage_lines++];
        }
        sl->stage = (int)v;
        Q_strlcpy(sl->setting, setting, sizeof(sl->setting));
        Q_strlcpy(sl->value, value, sizeof(sl->value));
        Q_strlcpy(sl->where, where, sizeof(sl->where));
        Q_strlwr(sl->setting);
        return;
    }

    switch (field) {
    case Q3RTX_MATERIAL: {
        const char *tok = q3_parse(text, false);
        bool known = false;
        for (int i = 0; i < (int)q_countof(rtx_class_names); i++)
            known |= !Q_stricmp(tok, rtx_class_names[i]);
        if (!known) {
            Com_WPrintf("%s: q3map_rtx_material '%s' on %s is not a class (metal, plastic, wood, stone, brick, "
                        "concrete, plaster, tile, gravel, dirt, sand, snow, grass, roof, carpet, cloth, paper, skin, "
                        "glass, water, mirror), skipped\n", where, tok, shader);
            return;
        }
        Q_strlcpy(r->material, tok, sizeof(r->material));
        Q_strlwr(r->material);
    } break;
    case Q3RTX_ROUGHNESS: case Q3RTX_METALNESS: case Q3RTX_SPECULAR: case Q3RTX_GLOW:
    case Q3RTX_IOR: case Q3RTX_THICKNESS: {
        const char *tok = q3_parse(text, false);
        if (!rtx_number(tok, &v) || v < 0) {
            Com_WPrintf("%s: %s on %s needs a number from 0 up, got '%s', skipped\n", where, keyword, shader, tok);
            return;
        }
        if (field == Q3RTX_ROUGHNESS) r->roughness = v;
        else if (field == Q3RTX_METALNESS) r->metalness = v;
        else if (field == Q3RTX_SPECULAR) r->specular = v;
        else if (field == Q3RTX_GLOW) r->glow = v;
        else if (field == Q3RTX_IOR) r->ior = v;
        else r->thickness = v;
        if (field == Q3RTX_IOR || field == Q3RTX_THICKNESS)
            Com_Printf("%s: %s on %s: read, not used yet (a later version)\n", where, keyword, shader);
    } break;
    case Q3RTX_BASEMAP: case Q3RTX_NORMALMAP: case Q3RTX_ROUGHNESSMAP: case Q3RTX_METALMAP: case Q3RTX_GLOWMAP: {
        char path[MAX_QPATH];
        Q_strlcpy(path, q3_parse(text, false), sizeof(path));
        if (!path[0]) {
            Com_WPrintf("%s: %s on %s needs a picture's path, skipped\n", where, keyword, shader);
            return;
        }
        if (field == Q3RTX_NORMALMAP) {
            const char *tok = q3_parse(text, false);
            if (tok[0]) {
                if (!rtx_number(tok, &v) || v < 0) {
                    Com_WPrintf("%s: q3map_rtx_normalmap on %s: the strength '%s' is not a number, 1 used\n", where, shader, tok);
                    v = 1.f;
                }
                r->bump_scale = v;
            } else {
                r->bump_scale = 1.f;
            }
        }
        char *dest = field == Q3RTX_BASEMAP ? r->basemap : field == Q3RTX_NORMALMAP ? r->normalmap :
                     field == Q3RTX_ROUGHNESSMAP ? r->roughnessmap : field == Q3RTX_METALMAP ? r->metalmap : r->glowmap;
        Q_strlcpy(dest, path, MAX_QPATH);
    } break;
    case Q3RTX_LIGHT: {
        const char *tok = q3_parse(text, false);
        if (!rtx_number(tok, &v) || v < 0) {
            Com_WPrintf("%s: q3map_rtx_light on %s needs a strength (q3map_surfacelight's units), got '%s', skipped\n",
                        where, shader, tok);
            return;
        }
        vec3_t c;
        int n = 0;
        while (n < 3) {
            tok = q3_parse(text, false);
            if (!tok[0] || !rtx_number(tok, &c[n]) || c[n] < 0)
                break;
            n++;
        }
        r->light = v;
        r->has_light_rgb = false;
        if (n == 3) {
            const float peak = max(c[0], max(c[1], c[2]));
            if (peak > 0.f) {
                VectorScale(c, 1.f / peak, r->light_rgb);
                r->has_light_rgb = true;
            }
        } else if (n) {
            Com_WPrintf("%s: q3map_rtx_light on %s: a colour is three numbers (r g b); the shader's own colour used\n",
                        where, shader);
        }
    } break;
    default:    // pbr, nolight, nopack: the word alone
        break;
    }

    r->set |= 1u << field;
    Q_strlcpy(r->where[field], where, sizeof(r->where[field]));
}

// (src) over (dst), field by field; stage lines by stage and setting
static void rtx_merge(q3rtx_t *dst, const q3rtx_t *src)
{
    for (int f = 0; f < Q3RTX_NUM_FIELDS; f++) {
        if (!(src->set & (1u << f)))
            continue;
        switch (f) {
        case Q3RTX_MATERIAL: Q_strlcpy(dst->material, src->material, sizeof(dst->material)); break;
        case Q3RTX_ROUGHNESS: dst->roughness = src->roughness; break;
        case Q3RTX_METALNESS: dst->metalness = src->metalness; break;
        case Q3RTX_SPECULAR: dst->specular = src->specular; break;
        case Q3RTX_GLOW: dst->glow = src->glow; break;
        case Q3RTX_IOR: dst->ior = src->ior; break;
        case Q3RTX_THICKNESS: dst->thickness = src->thickness; break;
        case Q3RTX_BASEMAP: Q_strlcpy(dst->basemap, src->basemap, sizeof(dst->basemap)); break;
        case Q3RTX_NORMALMAP:
            Q_strlcpy(dst->normalmap, src->normalmap, sizeof(dst->normalmap));
            dst->bump_scale = src->bump_scale;
            break;
        case Q3RTX_ROUGHNESSMAP: Q_strlcpy(dst->roughnessmap, src->roughnessmap, sizeof(dst->roughnessmap)); break;
        case Q3RTX_METALMAP: Q_strlcpy(dst->metalmap, src->metalmap, sizeof(dst->metalmap)); break;
        case Q3RTX_GLOWMAP: Q_strlcpy(dst->glowmap, src->glowmap, sizeof(dst->glowmap)); break;
        case Q3RTX_LIGHT:
            dst->light = src->light;
            dst->has_light_rgb = src->has_light_rgb;
            VectorCopy(src->light_rgb, dst->light_rgb);
            break;
        default: break;
        }
        dst->set |= 1u << f;
        Q_strlcpy(dst->where[f], src->where[f], sizeof(dst->where[f]));
    }
    for (int i = 0; i < src->num_stage_lines; i++) {
        const q3rtx_stage_t *sl = &src->stage_lines[i];
        int j;
        for (j = 0; j < dst->num_stage_lines; j++)
            if (dst->stage_lines[j].stage == sl->stage && !strcmp(dst->stage_lines[j].setting, sl->setting))
                break;
        if (j == dst->num_stage_lines) {
            if (j == Q3RTX_MAX_STAGE_LINES)
                continue;
            dst->num_stage_lines++;
        }
        dst->stage_lines[j] = *sl;
    }
}

static q3rtxentry_t *rtx_find(q3rtxentry_t **hash, const char *name)
{
    unsigned h = Com_HashString(name, Q3RTX_HASH_SIZE);
    for (q3rtxentry_t *e = hash[h]; e; e = e->hash_next)
        if (!strcmp(e->name, name))
            return e;
    return NULL;
}

static void rtx_free_hash(q3rtxentry_t **hash)
{
    for (int i = 0; i < Q3RTX_HASH_SIZE; i++) {
        q3rtxentry_t *e = hash[i];
        while (e) {
            q3rtxentry_t *next = e->hash_next;
            Z_Free(e);
            e = next;
        }
        hash[i] = NULL;
    }
}

/* A .rtxshader side file: "<name> { q3map_rtx_... lines }", read whole now.
   (adds_only): a downloaded pak's - it may speak only for the shaders a
   downloaded pak defines, never for a stock texture (as its scripts add and
   never replace: index_file). */
static int rtx_read_side_file(const char *path, const char *text, q3rtxentry_t **hash, bool adds_only)
{
    const char *p = text;
    char name[MAX_QPATH];
    int count = 0;

    q3_line = 1;
    while (p) {
        const char *tok = q3_parse(&p, true);
        if (!tok[0])
            break;
        if (!strcmp(tok, "{")) {
            skip_braced_section(&p, 1);
            continue;
        }
        if (!strcmp(tok, "}"))
            continue;
        strip_extension_lower(tok, name, sizeof(name));
        tok = q3_parse(&p, true);
        if (strcmp(tok, "{")) {
            Com_WPrintf("%s:%d: expected '{' after '%s', found '%s'\n", path, q3_line, name, tok);
            continue;
        }

        q3rtx_t lines;
        memset(&lines, 0, sizeof(lines));
        lines.bump_scale = 1.f;
        while (p) {
            tok = q3_parse(&p, true);
            if (!tok[0] || !strcmp(tok, "}"))
                break;
            if (!strcmp(tok, "{")) {
                Com_WPrintf("%s:%d: a { } stage in %s's entry: a side file holds q3map_rtx_ lines only, skipped\n",
                            path, q3_line, name);
                skip_braced_section(&p, 1);
                continue;
            }
            const int line = q3_line;
            if (!Q_stricmpn(tok, "q3map_rtx_", 10)) {
                char keyword[64];
                Q_strlcpy(keyword, tok, sizeof(keyword));
                rtx_parse_line(NULL, &lines, keyword, &p, path, line, name);
            } else {
                Com_WPrintf("%s:%d: '%s' in %s's entry: a side file holds q3map_rtx_ lines only, skipped\n",
                            path, line, tok, name);
            }
            skip_rest_of_line(&p);
        }

        if (adds_only) {
            q3entry_t *e = find_entry(name);
            if (!e || !q3_files[e->file].downloaded) {
                Com_DPrintf("%s: %s is not one of the downloaded paks' own shaders: its lines skipped\n", path, name);
                continue;
            }
        }
        q3rtxentry_t *e = rtx_find(hash, name);
        if (!e) {
            unsigned h = Com_HashString(name, Q3RTX_HASH_SIZE);
            e = Z_TagMallocz(sizeof(*e), TAG_GENERAL);
            Q_strlcpy(e->name, name, sizeof(e->name));
            e->rtx.bump_scale = 1.f;
            e->hash_next = hash[h];
            hash[h] = e;
        }
        rtx_merge(&e->rtx, &lines);
        count++;
    }
    return count;
}

// scripts/*.rtxshader not read yet (added_later: a pak put on after the start, adds only)
static void rtx_scan_scripts(bool added_later)
{
    int num_files = 0;
    void **list = FS_ListFiles("scripts", ".rtxshader", 0, &num_files);
    if (!list)
        return;
    for (int i = 0; i < num_files; i++) {
        char path[MAX_QPATH], *buf = NULL;
        bool known = false;
        Q_concat(path, sizeof(path), "scripts/", (const char *)list[i]);
        for (int j = 0; j < Q3U->num_rtx_files && !known; j++)
            known = !Q_stricmp(Q3U->rtx_files[j], path);
        if (known)
            continue;
        Q3U->rtx_files = Z_Realloc(Q3U->rtx_files, sizeof(*Q3U->rtx_files) * (Q3U->num_rtx_files + 1));
        Q_strlcpy(Q3U->rtx_files[Q3U->num_rtx_files++], path, MAX_QPATH);
        const int len = FS_LoadFile(path, (void **)&buf);
        if (buf && len > 0) {
            const int n = rtx_read_side_file(path, buf, Q3U->rtx_hash, added_later || FS_FromDownloadedPak(path));
            Com_Printf("RTX keywords: %d entr%s from %s\n", n, n == 1 ? "y" : "ies", path);
        }
        if (buf)
            FS_FreeFile(buf);
    }
    FS_FreeList(list);
}

static void rtx_free_scripts(bool free_them)
{
    if (free_them)
        rtx_free_hash(Q3U->rtx_hash);
    else
        memset(Q3U->rtx_hash, 0, sizeof(Q3U->rtx_hash));
    if (free_them && Q3U->rtx_files)
        Z_Free(Q3U->rtx_files);
    Q3U->rtx_files = NULL;
    Q3U->num_rtx_files = 0;
}

// the current map's maps/<map>.rtxshader
static q3rtxentry_t *rtx_map_hash[Q3RTX_HASH_SIZE];
static char rtx_map_file[MAX_QPATH];

void Q3Shader_RtxMapChanged(const char *map)
{
    rtx_free_hash(rtx_map_hash);
    rtx_map_file[0] = 0;
    if (!map || !map[0])
        return;

    // in the map's pak as maps/<map>.rtxshader; a mapper's loose file in
    // etmain/maps/ (offline only: files.c, the install's files online)
    const char *base = COM_SkipPath(map);
    char name[MAX_QPATH];
    strip_extension_lower(base, name, sizeof(name));
    const char *tries[2] = { va("maps/%s.rtxshader", name), NULL };
    char second[MAX_QPATH];
    Q_snprintf(second, sizeof(second), "maps/et/%s.rtxshader", name);
    tries[1] = second;
    char first[MAX_QPATH];
    Q_strlcpy(first, tries[0], sizeof(first));
    tries[0] = first;

    for (int i = 0; i < 2; i++) {
        char *buf = NULL;
        const int len = FS_LoadFile(tries[i], (void **)&buf);
        if (buf && len > 0) {
            const int n = rtx_read_side_file(tries[i], buf, rtx_map_hash, false);
            Q_strlcpy(rtx_map_file, tries[i], sizeof(rtx_map_file));
            Com_Printf("RTX keywords: %d entr%s from %s\n", n, n == 1 ? "y" : "ies", tries[i]);
        }
        if (buf)
            FS_FreeFile(buf);
        if (rtx_map_file[0])
            break;
    }
}

bool Q3Shader_RtxFor(const char *name, q3rtx_t *out)
{
    char key[MAX_QPATH];

    memset(out, 0, sizeof(*out));
    out->bump_scale = 1.f;
    if (!name || !name[0])
        return false;
    strip_extension_lower(name, key, sizeof(key));

    // the shader's own lines, under the side files'
    const q3shader_t *s = Q3Shader_Find(key);
    if (s && s->rtx)
        rtx_merge(out, s->rtx);
    const q3rtxentry_t *e = rtx_find(Q3U->rtx_hash, key);
    if (e)
        rtx_merge(out, &e->rtx);
    e = rtx_find(rtx_map_hash, key);
    if (e)
        rtx_merge(out, &e->rtx);
    return out->set || out->num_stage_lines;
}

// the lines (rtx) holds, as a shader would state them
static void rtx_print(const q3rtx_t *r)
{
    for (int f = 0; f < Q3RTX_NUM_FIELDS; f++) {
        if (!(r->set & (1u << f)))
            continue;
        char value[256] = "";
        switch (f) {
        case Q3RTX_MATERIAL: Q_strlcpy(value, r->material, sizeof(value)); break;
        case Q3RTX_ROUGHNESS: Q_snprintf(value, sizeof(value), "%g", r->roughness); break;
        case Q3RTX_METALNESS: Q_snprintf(value, sizeof(value), "%g", r->metalness); break;
        case Q3RTX_SPECULAR: Q_snprintf(value, sizeof(value), "%g", r->specular); break;
        case Q3RTX_GLOW: Q_snprintf(value, sizeof(value), "%g", r->glow); break;
        case Q3RTX_IOR: Q_snprintf(value, sizeof(value), "%g", r->ior); break;
        case Q3RTX_THICKNESS: Q_snprintf(value, sizeof(value), "%g", r->thickness); break;
        case Q3RTX_BASEMAP: Q_strlcpy(value, r->basemap, sizeof(value)); break;
        case Q3RTX_NORMALMAP: Q_snprintf(value, sizeof(value), "%s %g", r->normalmap, r->bump_scale); break;
        case Q3RTX_ROUGHNESSMAP: Q_strlcpy(value, r->roughnessmap, sizeof(value)); break;
        case Q3RTX_METALMAP: Q_strlcpy(value, r->metalmap, sizeof(value)); break;
        case Q3RTX_GLOWMAP: Q_strlcpy(value, r->glowmap, sizeof(value)); break;
        case Q3RTX_LIGHT:
            if (r->has_light_rgb)
                Q_snprintf(value, sizeof(value), "%g %g %g %g", r->light, r->light_rgb[0], r->light_rgb[1], r->light_rgb[2]);
            else
                Q_snprintf(value, sizeof(value), "%g", r->light);
            break;
        default: break;
        }
        Com_Printf("  %s%s%s    // %s\n", rtx_field_names[f], value[0] ? " " : "", value, r->where[f]);
    }
    for (int i = 0; i < r->num_stage_lines; i++)
        Com_Printf("  q3map_rtx_stage %d %s %s    // %s\n", r->stage_lines[i].stage, r->stage_lines[i].setting,
                   r->stage_lines[i].value, r->stage_lines[i].where);
}

/*
===============================================================================

PARSING

===============================================================================
*/

static int blend_factor(const char *s)
{
    static const struct { const char *name; int factor; } factors[] = {
        { "GL_ONE", Q3BF_ONE },
        { "GL_ZERO", Q3BF_ZERO },
        { "GL_DST_COLOR", Q3BF_DST_COLOR },
        { "GL_ONE_MINUS_DST_COLOR", Q3BF_ONE_MINUS_DST_COLOR },
        { "GL_SRC_ALPHA", Q3BF_SRC_ALPHA },
        { "GL_ONE_MINUS_SRC_ALPHA", Q3BF_ONE_MINUS_SRC_ALPHA },
        { "GL_DST_ALPHA", Q3BF_DST_ALPHA },
        { "GL_ONE_MINUS_DST_ALPHA", Q3BF_ONE_MINUS_DST_ALPHA },
        { "GL_SRC_COLOR", Q3BF_SRC_COLOR },
        { "GL_ONE_MINUS_SRC_COLOR", Q3BF_ONE_MINUS_SRC_COLOR },
        { "GL_SRC_ALPHA_SATURATE", Q3BF_SRC_ALPHA_SATURATE },
    };

    for (int i = 0; i < q_countof(factors); i++)
        if (!Q_stricmp(s, factors[i].name))
            return factors[i].factor;

    return Q3BF_NONE;
}

static q3blend_t classify_blend(int src, int dst)
{
    if (src == Q3BF_ONE && dst == Q3BF_ZERO)
        return Q3BLEND_OPAQUE;

    // anything whose destination term keeps all of what is behind it adds light
    if (dst == Q3BF_ONE)
        return Q3BLEND_ADD;

    if ((src == Q3BF_DST_COLOR || src == Q3BF_ZERO) &&
        (dst == Q3BF_ZERO || dst == Q3BF_SRC_COLOR || dst == Q3BF_SRC_ALPHA || dst == Q3BF_ONE_MINUS_DST_ALPHA))
        return Q3BLEND_FILTER;

    if ((src == Q3BF_SRC_ALPHA && dst == Q3BF_ONE_MINUS_SRC_ALPHA) ||
        (src == Q3BF_ONE_MINUS_SRC_ALPHA && dst == Q3BF_SRC_ALPHA) ||
        (src == Q3BF_ONE && dst == Q3BF_ONE_MINUS_SRC_ALPHA))
        return Q3BLEND_BLEND;

    return Q3BLEND_OTHER;
}

static void parse_blendfunc(q3stage_t *stage, const char **text)
{
    const char *tok = q3_parse(text, false);

    // the shorthands, spelled out the way the GL renderer does
    if (!Q_stricmp(tok, "add")) {
        stage->src_blend = Q3BF_ONE;
        stage->dst_blend = Q3BF_ONE;
    } else if (!Q_stricmp(tok, "filter")) {
        stage->src_blend = Q3BF_DST_COLOR;
        stage->dst_blend = Q3BF_ZERO;
    } else if (!Q_stricmp(tok, "blend")) {
        stage->src_blend = Q3BF_SRC_ALPHA;
        stage->dst_blend = Q3BF_ONE_MINUS_SRC_ALPHA;
    } else {
        stage->src_blend = blend_factor(tok);
        stage->dst_blend = blend_factor(q3_parse(text, false));
    }
    stage->blend = classify_blend(stage->src_blend, stage->dst_blend);
}

// A number; tolerates a parenthesis glued to it, "(0.5" or "0.5)".
static float parse_float(const char **text)
{
    const char *tok = q3_parse(text, false);
    while (*tok == '(')
        tok++;
    return tok[0] ? (float)atof(tok) : 0.f;
}

// "( a b c )", or the same without the parentheses.
static int parse_numbers(const char **text, float *out, int count)
{
    int n = 0;
    while (n < count) {
        const char *tok = q3_parse(text, false);
        if (!tok[0])
            break;
        while (*tok == '(')
            tok++;
        if (!tok[0] || *tok == ')')
            continue;
        out[n++] = (float)atof(tok);
    }
    return n;
}

static int wave_func(const char *s)
{
    if (!Q_stricmp(s, "sin"))             return Q3WAVE_SIN;
    if (!Q_stricmp(s, "triangle"))        return Q3WAVE_TRIANGLE;
    if (!Q_stricmp(s, "square"))          return Q3WAVE_SQUARE;
    if (!Q_stricmp(s, "sawtooth"))        return Q3WAVE_SAWTOOTH;
    if (!Q_stricmp(s, "inversesawtooth")) return Q3WAVE_INVSAWTOOTH;
    if (!Q_stricmp(s, "noise"))           return Q3WAVE_NOISE;
    return Q3WAVE_NONE;
}

// "func base amplitude phase frequency"
static void parse_wave(const char **text, q3wave_t *wave)
{
    wave->func = wave_func(q3_parse(text, false));
    wave->base = parse_float(text);
    wave->amp = parse_float(text);
    wave->phase = parse_float(text);
    wave->freq = parse_float(text);
}

/* "deformVertexes <kind> ...", read after the kind, as ParseDeform reads it:
     wave <div> <func> <base> <amp> <phase> <freq>
     bulge <width> <height> <speed>
     move <x> <y> <z> <func> <base> <amp> <phase> <freq>
   Only these move a surface over time; the rest leave nothing here. */
static void parse_deform(q3shader_t *s, const char *kind, const char **text)
{
    q3deform_t d = { 0 };

    if (!Q_stricmp(kind, "wave")) {
        float div = parse_float(text);
        d.type = Q3DEFORM_WAVE;
        d.spread = (div != 0.f) ? 1.f / div : 100.f;   // Quake III's answer to div 0
        parse_wave(text, &d.wave);
    } else if (!Q_stricmp(kind, "bulge")) {
        d.type = Q3DEFORM_BULGE;
        d.bulge_width = parse_float(text);
        d.bulge_height = parse_float(text);
        d.bulge_speed = parse_float(text);
    } else if (!Q_stricmp(kind, "move")) {
        d.type = Q3DEFORM_MOVE;
        d.move[0] = parse_float(text);
        d.move[1] = parse_float(text);
        d.move[2] = parse_float(text);
        parse_wave(text, &d.wave);
    } else {
        return;
    }

    if (s->num_deforms < Q3S_MAX_DEFORMS)
        s->deforms[s->num_deforms++] = d;
}

static void add_tcmod(q3stage_t *stage, const q3tcmod_t *mod)
{
    if (stage->num_tcmods < Q3S_MAX_TCMODS)
        stage->tcmods[stage->num_tcmods++] = *mod;
}

static void parse_tcmod(q3stage_t *stage, const char **text)
{
    const char *tok = q3_parse(text, false);
    q3tcmod_t mod = { 0 };

    if (!Q_stricmp(tok, "scroll")) {
        mod.type = Q3TCMOD_SCROLL;
        mod.v[0] = stage->scroll[0] = parse_float(text);
        mod.v[1] = stage->scroll[1] = parse_float(text);
    } else if (!Q_stricmp(tok, "scale")) {
        mod.type = Q3TCMOD_SCALE;
        mod.v[0] = stage->scale[0] = parse_float(text);
        mod.v[1] = stage->scale[1] = parse_float(text);
    } else if (!Q_stricmp(tok, "rotate")) {
        mod.type = Q3TCMOD_ROTATE;
        mod.v[0] = stage->rotate = parse_float(text);
    } else if (!Q_stricmp(tok, "stretch")) {
        mod.type = Q3TCMOD_STRETCH;
        parse_wave(text, &mod.wave);
    } else if (!Q_stricmp(tok, "transform")) {
        mod.type = Q3TCMOD_TRANSFORM;
        for (int i = 0; i < 6; i++)
            mod.v[i] = parse_float(text);
    } else if (!Q_stricmp(tok, "turb")) {
        // "turb base amp phase freq", base unused; some scripts leave it out
        float v[4];
        int n = parse_numbers(text, v, 4);
        mod.type = Q3TCMOD_TURB;
        mod.wave.func = Q3WAVE_SIN;
        if (n == 4) {
            mod.wave.base = v[0];
            mod.wave.amp = v[1];
            mod.wave.phase = v[2];
            mod.wave.freq = v[3];
        } else if (n == 3) {
            mod.wave.amp = v[0];
            mod.wave.phase = v[1];
            mod.wave.freq = v[2];
        }
        stage->turb = true;
    } else {
        return;     // entityTranslate and the like: nothing a map surface uses
    }

    add_tcmod(stage, &mod);
}

static void parse_rgbgen(q3stage_t *stage, const char **text)
{
    const char *tok = q3_parse(text, false);

    if (!Q_stricmp(tok, "wave")) {
        stage->rgbgen = Q3RGB_WAVE;
        stage->rgbgen_wave = true;
        parse_wave(text, &stage->rgb_wave);
    } else if (!Q_stricmp(tok, "const") || !Q_stricmp(tok, "constant")) {
        stage->rgbgen = Q3RGB_CONST;
        parse_numbers(text, stage->rgb_const, 3);
    } else if (!Q_stricmp(tok, "identity") || !Q_stricmp(tok, "identityLighting")) {
        stage->rgbgen = Q3RGB_IDENTITY;
    } else if (!Q_stricmp(tok, "vertex") || !Q_stricmp(tok, "exactVertex") ||
               !Q_stricmp(tok, "lightingDiffuse")) {
        stage->rgbgen = Q3RGB_LIGHTING;
        stage->rgbgen_diffuse = !Q_stricmp(tok, "lightingDiffuse");
    } else if (!Q_stricmp(tok, "oneMinusVertex")) {
        stage->rgbgen = Q3RGB_ONE_MINUS_LIGHTING;
    } else if (!Q_stricmp(tok, "entity") || !Q_stricmp(tok, "oneMinusEntity")) {
        stage->rgbgen_entity = true;    // still the default: white on a map surface
    }
}

static void parse_alphagen(q3stage_t *stage, const char **text)
{
    const char *tok = q3_parse(text, false);

    if (!Q_stricmp(tok, "wave")) {
        stage->alphagen = Q3ALPHAGEN_WAVE;
        parse_wave(text, &stage->alpha_wave);
    } else if (!Q_stricmp(tok, "const") || !Q_stricmp(tok, "constant")) {
        stage->alphagen = Q3ALPHAGEN_CONST;
        stage->alpha_const = parse_float(text);
    } else if (!Q_stricmp(tok, "lightingSpecular")) {
        stage->alphagen = Q3ALPHAGEN_ZERO;
    } else if (!Q_stricmp(tok, "vertex")) {
        stage->alphagen = Q3ALPHAGEN_VERTEX;
    } else if (!Q_stricmp(tok, "oneMinusVertex")) {
        stage->alphagen = Q3ALPHAGEN_ONE_MINUS_VERTEX;
    } else if (!Q_stricmp(tok, "entity") || !Q_stricmp(tok, "oneMinusEntity")) {
        stage->alphagen_entity = true;  // still the default: the texture's alpha on a map surface
    }
    // portal (alpha by distance): left as the texture's alpha
}

static void parse_stage(q3shader_t *s, q3stage_t *stage, const char **text)
{
    stage->scale[0] = stage->scale[1] = 1.f;
    stage->blend = Q3BLEND_OPAQUE;
    stage->src_blend = Q3BF_NONE;
    stage->dst_blend = Q3BF_NONE;

    while (1) {
        const char *tok = q3_parse(text, true);
        if (!tok[0]) {
            Com_DPrintf("%s: no matching '}' in a stage\n", s->name);
            return;
        }
        if (!strcmp(tok, "}"))
            return;

        // (mapNoComp, animMapNoComp: Enemy Territory's image for when textures
        // are not compressed, which they never are here; mapComp and
        // animMapComp, the compressed ones, fall through and are skipped)
        if (!Q_stricmp(tok, "map") || !Q_stricmp(tok, "clampmap") || !Q_stricmp(tok, "mapnocomp")) {
            if (!Q_stricmp(tok, "clampmap"))
                stage->clamp = true;
            tok = q3_parse(text, false);
            if (!Q_stricmp(tok, "$lightmap"))
                stage->lightmap = true;
            else if (!Q_stricmp(tok, "$whiteimage"))
                stage->white = true;
            Q_strlcpy(stage->map, tok, sizeof(stage->map));
        } else if (!Q_stricmp(tok, "lightmap")) {
            // Enemy Territory's other way to write it, "lightmap $lightmap" (radar's
            // terrain), or a lightmap's own file (2026-12-17)
            tok = q3_parse(text, false);
            if (!Q_stricmp(tok, "$whiteimage"))
                stage->white = true;
            else
                stage->lightmap = true;
            Q_strlcpy(stage->map, tok, sizeof(stage->map));
        } else if (!Q_stricmp(tok, "animmap") || !Q_stricmp(tok, "animmapnocomp")) {
            if (stage->frames) {
                Z_Free(stage->frames);
                stage->num_frames = 0;
            }
            stage->anim_freq = parse_float(text);
            stage->frames = Z_TagMallocz(sizeof(*stage->frames) * Q3S_MAX_ANIMFRAMES, TAG_GENERAL);
            while (1) {
                tok = q3_parse(text, false);
                if (!tok[0])
                    break;
                if (stage->num_frames < Q3S_MAX_ANIMFRAMES)
                    Q_strlcpy(stage->frames[stage->num_frames++], tok, MAX_QPATH);
            }
            if (stage->num_frames)
                Q_strlcpy(stage->map, stage->frames[0], sizeof(stage->map));
        } else if (!Q_stricmp(tok, "videomap")) {
            stage->video = true;
            tok = q3_parse(text, false);
            Q_strlcpy(stage->map, tok, sizeof(stage->map));
        } else if (!Q_stricmp(tok, "blendfunc")) {
            parse_blendfunc(stage, text);
        } else if (!Q_stricmp(tok, "alphafunc")) {
            tok = q3_parse(text, false);
            stage->alpha_test = true;
            if (!Q_stricmp(tok, "GT0"))
                stage->alpha_func = Q3ALPHA_GT0;
            else if (!Q_stricmp(tok, "LT128"))
                stage->alpha_func = Q3ALPHA_LT128;
            else
                stage->alpha_func = Q3ALPHA_GE128;
        } else if (!Q_stricmp(tok, "tcgen") || !Q_stricmp(tok, "texgen")) {
            tok = q3_parse(text, false);
            if (!Q_stricmp(tok, "environment")) {
                stage->env_map = true;
                stage->tcgen = Q3TCGEN_ENVIRONMENT;
            } else if (!Q_stricmp(tok, "lightmap")) {
                stage->tcgen = Q3TCGEN_LIGHTMAP;
            } else if (!Q_stricmp(tok, "vector")) {
                stage->tcgen = Q3TCGEN_VECTOR;
            }
        } else if (!Q_stricmp(tok, "rgbgen")) {
            parse_rgbgen(stage, text);
        } else if (!Q_stricmp(tok, "alphagen")) {
            parse_alphagen(stage, text);
        } else if (!Q_stricmp(tok, "tcmod")) {
            parse_tcmod(stage, text);
        } else if (!Q_stricmp(tok, "detail")) {
            stage->detail = true;
        } else if (!Q_stricmp(tok, "depthwrite")) {
            stage->depth_write = true;
        } else if (!Q_stricmp(tok, "depthfunc")) {
            tok = q3_parse(text, false);
            stage->depth_equal = !Q_stricmp(tok, "equal");
        } else if (!Q_stricmpn(tok, "q3map_rtx_", 10)) {
            // the game fails the whole shader over an unknown stage keyword:
            // grey for every player without RTX (MAPPING-RTX.md, the one rule)
            Com_WPrintf("%s:%d: %s inside a stage of %s: ignored, and the game without RTX rejects this shader "
                        "and shows its missing-shader picture - put q3map_rtx_ lines outside the { } stages\n",
                        rtx_parse_file, q3_line, tok, s->name);
        }

        // whatever is left of the line - wave parameters and so on
        skip_rest_of_line(text);
    }
}

static int surfaceparm_flags(const char *name, int *contents, bool *trans)
{
    static const struct { const char *name; int surface; int contents; } parms[] = {
        { "water",          0,                      Q3_CONTENTS_WATER },
        { "slime",          0,                      Q3_CONTENTS_SLIME },
        { "lava",           0,                      Q3_CONTENTS_LAVA },
        { "playerclip",     0,                      Q3_CONTENTS_PLAYERCLIP },
        { "monsterclip",    0,                      Q3_CONTENTS_MONSTERCLIP },
        { "nodrop",         0,                      (int)Q3_CONTENTS_NODROP },
        { "nonsolid",       Q3_SURF_NONSOLID,       0 },
        { "origin",         0,                      Q3_CONTENTS_ORIGIN },
        { "trans",          0,                      Q3_CONTENTS_TRANSLUCENT },
        { "detail",         0,                      Q3_CONTENTS_DETAIL },
        { "structural",     0,                      Q3_CONTENTS_STRUCTURAL },
        { "areaportal",     0,                      Q3_CONTENTS_AREAPORTAL },
        { "clusterportal",  0,                      Q3_CONTENTS_CLUSTERPORTAL },
        { "donotenter",     0,                      Q3_CONTENTS_DONOTENTER },
        { "fog",            0,                      Q3_CONTENTS_FOG },
        { "sky",            Q3_SURF_SKY,            0 },
        { "lightfilter",    Q3_SURF_LIGHTFILTER,    0 },
        { "alphashadow",    Q3_SURF_ALPHASHADOW,    0 },
        { "hint",           Q3_SURF_HINT,           0 },
        { "slick",          Q3_SURF_SLICK,          0 },
        { "noimpact",       Q3_SURF_NOIMPACT,       0 },
        { "nomarks",        Q3_SURF_NOMARKS,        0 },
        { "ladder",         Q3_SURF_LADDER,         0 },
        { "nodamage",       Q3_SURF_NODAMAGE,       0 },
        { "metalsteps",     Q3_SURF_METALSTEPS,     0 },
        { "flesh",          Q3_SURF_FLESH,          0 },
        { "nosteps",        Q3_SURF_NOSTEPS,        0 },
        { "nodraw",         Q3_SURF_NODRAW,         0 },
        { "pointlight",     Q3_SURF_POINTLIGHT,     0 },
        { "nolightmap",     Q3_SURF_NOLIGHTMAP,     0 },
        { "nodlight",       Q3_SURF_NODLIGHT,       0 },
        { "dust",           Q3_SURF_DUST,           0 },
    };

    for (int i = 0; i < q_countof(parms); i++) {
        if (!Q_stricmp(name, parms[i].name)) {
            *contents |= parms[i].contents;
            if (!Q_stricmp(name, "trans"))
                *trans = true;
            return parms[i].surface;
        }
    }

    return 0;
}

static int parse_sort(const char *tok)
{
    if (!Q_stricmp(tok, "portal"))      return 1;
    if (!Q_stricmp(tok, "sky"))         return 2;
    if (!Q_stricmp(tok, "opaque"))      return 3;
    if (!Q_stricmp(tok, "decal"))       return 4;
    if (!Q_stricmp(tok, "seeThrough"))  return 5;
    if (!Q_stricmp(tok, "banner"))      return 6;
    if (!Q_stricmp(tok, "underwater"))  return 8;
    if (!Q_stricmp(tok, "additive"))    return 9;
    if (!Q_stricmp(tok, "nearest"))     return 16;
    return atoi(tok);
}

// Which stage is the colour, which glows, and what kind of surface that adds up
// to. Quake III draws the stages in order, each blended over the last; what a
// path tracer needs is the one image that is the surface's ALBEDO (what the
// lightmap multiplied) and the one that is LIGHT (what was added on top).
static void q3_analyze(q3shader_t *s)
{
    s->diffuse_stage = -1;
    s->emissive_stage = -1;

    // the first stage that is drawn at all decides whether the surface covers
    // what is behind it - with $lightmap first it always does
    const q3stage_t *first = s->num_stages ? &s->stages[0] : NULL;
    s->translucent = first && first->blend != Q3BLEND_OPAQUE;

    bool any_solid = false;
    for (int i = 0; i < s->num_stages; i++) {
        const q3stage_t *st = &s->stages[i];

        if (st->lightmap || st->white || st->video || !st->map[0])
            continue;

        if (st->blend == Q3BLEND_ADD) {
            // a reflection map is a highlight, not a light
            if (s->emissive_stage < 0 && !st->env_map)
                s->emissive_stage = i;
            continue;
        }

        if (st->env_map)
            continue;

        /* A stage that only darkens what is behind it (GL_ZERO ...), over a
           glow already found and no colour yet: the rim of Enemy Territory's
           rain rings (models/foliage/raincircle*: sprites/wake.tga added, then
           the same image turned round and subtracted). It is no colour of the
           surface's own - taken for one, radar's puddles were squares of white
           blocks. Alone or first it still is one (dark_cutout, below). */
        if (st->src_blend == Q3BF_ZERO && s->emissive_stage >= 0 && s->diffuse_stage < 0)
            continue;

        any_solid = true;

        if (s->diffuse_stage < 0) {
            s->diffuse_stage = i;
            continue;
        }

        // An opaque glow image drawn first, with the real surface blended over
        // it (base_light/runway): the glow is q3map_lightimage, so the colour
        // is the layer on top of it.
        const q3stage_t *cur = &s->stages[s->diffuse_stage];
        if (s->light_image[0] && !Q_stricmp(cur->map, s->light_image) &&
            (st->blend == Q3BLEND_BLEND || st->blend == Q3BLEND_FILTER)) {
            if (s->emissive_stage < 0)
                s->emissive_stage = s->diffuse_stage;
            s->diffuse_stage = i;
        }
    }

    s->additive = s->translucent && !any_solid && s->emissive_stage >= 0;

    if (s->diffuse_stage >= 0)
        s->alpha_test = s->stages[s->diffuse_stage].alpha_test;

    // What moves: anything that scrolls, turns, warps, flips frames or pulses.
    for (int i = 0; i < s->num_stages; i++) {
        const q3stage_t *st = &s->stages[i];
        if (st->num_tcmods > 0 || st->num_frames > 1 ||
            st->rgbgen == Q3RGB_WAVE || st->alphagen == Q3ALPHAGEN_WAVE)
            s->animated = true;
    }

    // A dark cut-out: the whole shader one still image that only darkens what
    // is behind it, by its colour - models/mapobjects/tree2/branch2 (TA's
    // mpterra1/2 trees), white twigs on black. Quake III showed black twigs
    // against the sky; drawn as the image, they were white twigs on dark,
    // see-through cards (Matt, 2026-11-26).
    {
        int images = 0;
        for (int i = 0; i < s->num_stages; i++) {
            const q3stage_t *st = &s->stages[i];
            if (!st->lightmap && !st->white && !st->video && st->map[0])
                images++;
        }
        s->dark_cutout = first && images == 1 && s->diffuse_stage == 0 && !s->animated &&
                         !first->env_map && !s->sky && !s->portal &&
                         first->src_blend == Q3BF_ZERO && first->dst_blend == Q3BF_ONE_MINUS_SRC_COLOR;
    }

    // Chrome: an opaque reflection map first, then nothing but light added on
    // top or the lightmap multiplied in (chrome_metal). The reflection map is
    // Quake III faking a mirror finish, which a path tracer has for real.
    if (first && first->env_map && !first->lightmap && first->blend == Q3BLEND_OPAQUE &&
        !s->sky && !s->portal) {
        bool rest_ok = true;
        for (int i = 1; i < s->num_stages; i++) {
            const q3stage_t *st = &s->stages[i];
            if (st->blend != Q3BLEND_ADD && st->blend != Q3BLEND_FILTER)
                rest_ok = false;
        }
        s->chrome = rest_ok;
    }

    // Fake effects, drawn for real by the path tracer and so not drawn at all:
    //  - a lens flare: an additive sprite ("flare" in its name or image) - the
    //    lamp it sits on is a light already;
    //  - a light shaft: additive, non-solid cards ("beam") standing in for the
    //    volumetric light the fog draws from the lamp itself.
    //  Not a glow that travels with its lamp and is no sprite: bot_flare2, the
    //  jets streaming down from the flying skull lamps (q3dm16/17/19,
    //  q3tourney6) - cards moved by "deformVertexes move" with the lamp, part
    //  of its look. Its sprite, bot_flare (autoSprite), stays a fake: the
    //  client puts a spot light where it was (q3lamps.c).
    if (s->additive) {
        bool all_add = true;
        bool flare = Q_stristr(s->name, "flare") != NULL && !Q3Shader_IsTravellingGlow(s);
        bool beam = Q_stristr(s->name, "beam") != NULL;
        for (int i = 0; i < s->num_stages; i++) {
            const q3stage_t *st = &s->stages[i];
            if (st->blend != Q3BLEND_ADD)
                all_add = false;
            if (Q_stristr(st->map, "flare") && !Q3Shader_IsTravellingGlow(s))
                flare = true;
            if (Q_stristr(st->map, "beam"))
                beam = true;
        }
        /* (2026-12-11) NOT IN ENEMY TERRITORY: its light shafts are kept and
           drawn as the game draws them, added on. Nothing here draws them for
           real - etl_beach's three searchlight beams over the bunkers (world
           cards of textures/sfx/beam_dusty2, camera 8) were simply missing.
           map_et_light_shafts 0 drops them as in Quake III. */
        const bool et_shaft = beam && !flare && FS_ETMode() &&
                              Cvar_Get("map_et_light_shafts", "1", 0)->integer;
        if (all_add && (flare || (beam && !et_shaft && (s->surface_flags & Q3_SURF_NONSOLID))))
            s->fake_effect = true;
    }

    /* A HAZE SHEET (Enemy Territory; etl_adlernest's _fog_yellow and _fog_grey
       over the pit under the bridge): a sheet nothing collides with, see-
       through, whose first image fades by the map's vertex alpha - mist painted
       in the air, thinning to nothing at its edges. Like the flares above it is
       the rasteriser's stand-in for something the path tracer has for real
       (the map's fog); drawn, it was a bright slab of cloud (Nick, 2026-12-09:
       "water is also not rendered well in etl_adlernest" - the map has none). */
    /* (2026-12-10: DRAWN AGAIN by default, map_q3_haze_sheets 1. The bright
       slab was the light of the day before - with the game's own light
       arithmetic (pt_light_exact, tm_gamma_encoded) the sheet comes out as the
       game shows it, an orange glow over the pit: the pit's floor 93 73 65
       against the game's 96 88 81, and 22 23 19 without it; the view 0.99 of
       the game's brightness against 0.93. Of the 16 maps' 96 views it changes
       that one and a strip of etl_bergen's sea. 0 = not drawn, as on the 9th.) */
    if (s->translucent && !s->alpha_test && (s->surface_flags & Q3_SURF_NONSOLID) &&
        !(s->content_flags & Q3_CONTENTS_SOLID) && !Cvar_Get("map_q3_haze_sheets", "1", 0)->integer) {
        for (int i = 0; i < s->num_stages; i++) {
            const q3stage_t *st = &s->stages[i];
            if (st->lightmap || st->white || st->video || !st->map[0])
                continue;
            if ((st->alphagen == Q3ALPHAGEN_VERTEX || st->alphagen == Q3ALPHAGEN_ONE_MINUS_VERTEX) &&
                (st->blend == Q3BLEND_ADD || st->blend == Q3BLEND_BLEND))
                s->fake_effect = true;
            break;
        }
    }

    // Nothing to draw: no colour, no glow - and no reflection map either. A
    // shader of reflection maps alone has neither a colour nor a glow stage
    // (q3_analyze counts a reflection as neither), but it is the whole of
    // Quake III's glass (glass01, the kmlamp_white bulb, the q3dm7 lamp
    // globe) and of the electric tube round q3dm0's tesla coil
    // (proto_zzztblu3). Dropping those left the lamps with no bulb and the
    // windows empty. vkpt material.c draws them: still ones as clear glass,
    // moving ones as a glow over what is behind them.
    bool any_env = false;
    for (int i = 0; i < s->num_stages; i++) {
        const q3stage_t *st = &s->stages[i];
        if (st->env_map && st->map[0] && !st->lightmap && !st->white && !st->video)
            any_env = true;
    }

    s->no_draw = (s->surface_flags & Q3_SURF_NODRAW) ||
                 (s->content_flags & Q3_CONTENTS_FOG) ||
                 s->fake_effect ||
                 (s->diffuse_stage < 0 && s->emissive_stage < 0 && !any_env && !s->sky);
}

/*
===============================================================================

WAVES

Quake III's tables (tr_init.c R_InitFunctionTables) are 1024 entries indexed by
(phase + time * frequency) * 1024, wrapped; the same values computed directly.

===============================================================================
*/

// smooth 1D value noise in -1..1, standing in for R_NoiseGet4f
static float wave_noise(float x)
{
    float i = floorf(x);
    float f = x - i;
    unsigned a = (unsigned)(int)i * 2654435761u;
    unsigned b = (unsigned)((int)i + 1) * 2654435761u;
    float va = (float)((a >> 8) & 0xffff) / 32767.5f - 1.f;
    float vb = (float)((b >> 8) & 0xffff) / 32767.5f - 1.f;
    f = f * f * (3.f - 2.f * f);
    return va + (vb - va) * f;
}

float Q3Shader_EvalWave(const q3wave_t *wave, float time)
{
    if (!wave)
        return 0.f;

    if (wave->func == Q3WAVE_NOISE)
        return wave->base + wave_noise((time + wave->phase) * wave->freq) * wave->amp;

    float x = wave->phase + time * wave->freq;
    x -= floorf(x);     // 0..1, one period

    float v;
    switch (wave->func) {
    case Q3WAVE_SIN:
        v = sinf(x * 2.f * (float)M_PI);
        break;
    case Q3WAVE_TRIANGLE:
        // 0 -> 1 -> 0 -> -1 -> 0 over the period
        if (x < 0.25f)      v = x * 4.f;
        else if (x < 0.5f)  v = 1.f - (x - 0.25f) * 4.f;
        else if (x < 0.75f) v = -(x - 0.5f) * 4.f;
        else                v = -1.f + (x - 0.75f) * 4.f;
        break;
    case Q3WAVE_SQUARE:
        v = x < 0.5f ? 1.f : -1.f;
        break;
    case Q3WAVE_SAWTOOTH:
        v = x;
        break;
    case Q3WAVE_INVSAWTOOTH:
        v = 1.f - x;
        break;
    default:
        return wave->base;
    }

    return wave->base + v * wave->amp;
}

static bool move_deform_moves(const q3deform_t *d)
{
    return d->type == Q3DEFORM_MOVE && VectorLength(d->move) > 0.f &&
           d->wave.amp != 0.f && d->wave.freq != 0.f &&
           d->wave.func != Q3WAVE_NONE && d->wave.func != Q3WAVE_NOISE;
}

bool Q3Shader_Travels(const q3shader_t *s)
{
    if (!s)
        return false;
    for (int i = 0; i < s->num_deforms; i++)
        if (move_deform_moves(&s->deforms[i]))
            return true;
    return false;
}

bool Q3Shader_IsTravellingGlow(const q3shader_t *s)
{
    return s && s->additive && !s->deform_autosprite && Q3Shader_Travels(s);
}

void Q3Shader_MoveOffset(const q3deform_t *deforms, int num_deforms, float time, vec3_t out)
{
    VectorClear(out);
    for (int i = 0; i < num_deforms; i++) {
        const q3deform_t *d = &deforms[i];
        if (d->type == Q3DEFORM_MOVE)
            VectorMA(out, Q3Shader_EvalWave(&d->wave, time), d->move, out);
    }
}

/* The image q3map2 takes a surface light's colour from when the script names
   none (shaders.c ParseShaderFile, "digest any images"; vkpt material.c THE
   LIGHT ITS COMPILER CAST): the first a stage draws - map, clampMap, animMap's
   first frame - never $lightmap, $whiteimage or *white, and only while the
   script has given no qer_editorimage, q3map_lightimage or implicit* line yet.
   The compiler reads the script in order, so a qer_editorimage after the
   stages comes too late to stop it. (Its mapComp, which is skipped here, it
   would take as well: no surface light seen so far draws one.) */
static void note_light_stage_image(q3shader_t *s, const q3stage_t *st)
{
    if (s->light_stage_image[0] || s->editor_image[0] || s->light_image[0] || s->implicit)
        return;
    if (st->lightmap || st->white || st->video || !st->map[0] || st->map[0] == '$' || st->map[0] == '*')
        return;
    Q_strlcpy(s->light_stage_image, st->map, sizeof(s->light_stage_image));
}

static q3shader_t *parse_shader(const q3entry_t *e)
{
    q3shader_t *s = Z_TagMallocz(sizeof(*s), TAG_GENERAL);
    const char *text = e->body;
    const char *tok;

    Q_strlcpy(s->name, e->name, sizeof(s->name));
    Q_strlcpy(s->file, q3_files[e->file].path, sizeof(s->file));
    s->line = e->line;
    s->cull = Q3CULL_FRONT;

    q3_line = e->line;
    rtx_parse_file = q3_files[e->file].path;

    tok = q3_parse(&text, true);
    if (strcmp(tok, "{"))
        return s;

    while (1) {
        tok = q3_parse(&text, true);
        if (!tok[0]) {
            Com_DPrintf("%s: no concluding '}'\n", s->name);
            break;
        }
        if (!strcmp(tok, "}"))
            break;

        if (!strcmp(tok, "{")) {
            if (s->num_stages < Q3S_MAX_STAGES) {
                parse_stage(s, &s->stages[s->num_stages], &text);
                note_light_stage_image(s, &s->stages[s->num_stages]);
                s->num_stages++;
            } else {
                skip_braced_section(&text, 1);
            }
            continue;
        }

        if (!Q_stricmpn(tok, "q3map_rtx_", 10)) {
            // RTX KEYWORDS: before the rest, so no other q3map_ line takes one
            char keyword[64];
            Q_strlcpy(keyword, tok, sizeof(keyword));
            rtx_parse_line(&s->rtx, NULL, keyword, &text, q3_files[e->file].path, q3_line, s->name);
        } else if (!Q_stricmpn(tok, "rtx_", 4)) {
            // the prefix left off: the game rejects the whole shader
            Com_WPrintf("%s:%d: %s on %s: write q3map_%s - without the q3map_ prefix the game without RTX "
                        "rejects this shader and shows its missing-shader picture\n",
                        q3_files[e->file].path, q3_line, tok, s->name, tok);
        } else if (!Q_stricmp(tok, "surfaceparm")) {
            tok = q3_parse(&text, false);
            s->surface_flags |= surfaceparm_flags(tok, &s->content_flags, &s->trans);
        } else if (!Q_stricmp(tok, "q3map_surfacelight")) {
            s->surface_light = parse_float(&text);
        } else if (!Q_stricmp(tok, "q3map_lightimage")) {
            tok = q3_parse(&text, false);
            Q_strlcpy(s->light_image, tok, sizeof(s->light_image));
        } else if (!Q_stricmp(tok, "q3map_lightrgb")) {
            // the colour its light is cast in, whatever its pictures are
            // (vkpt material.c THE LIGHT ITS COMPILER CAST): q3map2 keeps it
            // with its brightest channel 1 (ColorNormalize), and all 0 as white
            vec3_t c;
            c[0] = parse_float(&text);
            c[1] = parse_float(&text);
            c[2] = parse_float(&text);
            const float peak = max(c[0], max(c[1], c[2]));
            if (peak > 0.f)
                VectorScale(c, 1.f / peak, s->light_rgb);
            else
                VectorSet(s->light_rgb, 1.f, 1.f, 1.f);
            s->has_light_rgb = true;
        } else if (!Q_stricmp(tok, "qer_editorimage")) {
            tok = q3_parse(&text, false);
            Q_strlcpy(s->editor_image, tok, sizeof(s->editor_image));
        } else if (!Q_stricmp(tok, "q3map_sun") || !Q_stricmp(tok, "q3map_sunext")) {
            // q3map_sunExt is q3map_sun with two more numbers. An Enemy
            // Territory sky often has both - the sunExt that lit the map and a
            // q3map_sun of strength 0 kept for the sun's flare - and a
            // compiler takes every one as a sun of its own: the brightest is
            // the one here, whichever line comes first.
            const bool ext = !Q_stricmp(tok, "q3map_sunext");
            vec3_t c;
            float intensity, degrees, elevation, deviance = 0.f;
            int samples = 0;
            c[0] = parse_float(&text);
            c[1] = parse_float(&text);
            c[2] = parse_float(&text);
            VectorNormalize(c);
            intensity = parse_float(&text);
            degrees = parse_float(&text);
            elevation = parse_float(&text);
            if (ext) {
                deviance = parse_float(&text);
                samples = (int)parse_float(&text);
            }
            // every sun's light on level ground, for the suns that are not
            // the brightest (a moon's fill light, a second sun): q3stages.c
            // counts them with the sky's light
            if (intensity > 0.f && elevation > 0.f)
                s->sun_ground += max(c[0], max(c[1], c[2])) * intensity * sinf(elevation * (float)M_PI / 180.f);
            if (!s->has_sun || intensity > s->sun_intensity) {
                VectorCopy(c, s->sun_color);
                s->sun_intensity = intensity;
                s->sun_degrees = degrees;
                s->sun_elevation = elevation;
                s->sun_deviance = deviance;
                s->sun_samples = samples;
            }
            s->has_sun = true;
        } else if (!Q_stricmp(tok, "q3map_skylight")) {
            const float amount = parse_float(&text);
            parse_float(&text);     // the compiler's sample count
            s->sky_light = max(s->sky_light, amount);
        } else if (!Q_stricmp(tok, "q3map_baseshader")) {
            /* THE BASE'S LIGHTFILTER (2026-12-17; material.c WATER THE LIGHT CAME
               THROUGH). The compiler takes a q3map_baseshader's surfaceparms as
               the shader's own: battery's ocean_0, ocean_0to1 and ocean_1 say
               "surfaceparm lightfilter" only through textures/battery/ocean_base,
               and the map's shader lump has the bit on all three (0x8000). That
               bit alone is taken from it. The base's other surfaceparms (trans,
               nonsolid, pointlight on ocean_base) were never read from it, and
               every see-through and kind rule here was tuned without them.
               A base that names its own shader, or a chain of them, goes no
               deeper than a few steps. */
            static int base_depth;
            char key[MAX_QPATH];
            tok = q3_parse(&text, false);
            strip_extension_lower(tok, key, sizeof(key));
            q3entry_t *base = find_entry(key);
            if (base && base != e && base_depth < 4) {
                const int line = q3_line;
                base_depth++;
                if (!base->parsed)
                    base->parsed = parse_shader(base);
                base_depth--;
                q3_line = line;
                s->surface_flags |= base->parsed->surface_flags & Q3_SURF_LIGHTFILTER;
            }
        } else if (!Q_stricmpn(tok, "implicit", 8)) {
            if (!Q_stricmp(tok, "implicitBlend"))
                s->implicit = Q3IMPLICIT_BLEND;
            else if (!Q_stricmp(tok, "implicitMask"))
                s->implicit = Q3IMPLICIT_MASK;
            else
                s->implicit = Q3IMPLICIT_MAP;
            tok = q3_parse(&text, false);
            if (tok[0] && strcmp(tok, "-"))
                Q_strlcpy(s->implicit_map, tok, sizeof(s->implicit_map));
            else
                s->implicit_map[0] = 0;     // the shader's own name
        } else if (!Q_stricmp(tok, "fogvars") || !Q_stricmp(tok, "skyfogvars") || !Q_stricmp(tok, "waterfogvars")) {
            q3etfog_t *fog = &s->et_fog[!Q_stricmp(tok, "fogvars") ? Q3ETFOG_MAP :
                                        !Q_stricmp(tok, "skyfogvars") ? Q3ETFOG_SKY : Q3ETFOG_WATER];
            vec3_t c;
            int n = 0;
            while (n < 3) {
                tok = q3_parse(&text, false);
                if (!tok[0])
                    break;
                if (!strcmp(tok, "(") || !strcmp(tok, ")"))
                    continue;
                c[n++] = (float)atof(tok[0] == '(' ? tok + 1 : tok);
            }
            if (n == 3) {
                tok = q3_parse(&text, false);
                if (!strcmp(tok, ")"))
                    tok = q3_parse(&text, false);
                if (tok[0]) {
                    VectorCopy(c, fog->color);
                    fog->value = (float)atof(tok);
                    fog->set = true;
                }
            }
        } else if (!Q_stricmp(tok, "polygonoffset")) {
            s->polygon_offset = true;
        } else if (!Q_stricmp(tok, "nofog")) {
            s->no_fog = true;
        } else if (!Q_stricmp(tok, "distancecull")) {
            // Enemy Territory (its tr_shader.c): "distanceCull <inner> <outer>
            // <threshold>", read as the game reads it - a number left out is
            // 0, and the whole is dropped unless outer is past inner
            for (int i = 0; i < 3; i++)
                s->distance_cull[i] = parse_float(&text);
            if (s->distance_cull[1] - s->distance_cull[0] <= 0.f)
                VectorClear(s->distance_cull);
        } else if (!Q_stricmp(tok, "skyparms")) {
            tok = q3_parse(&text, false);
            if (strcmp(tok, "-"))
                Q_strlcpy(s->sky_farbox, tok, sizeof(s->sky_farbox));
            tok = q3_parse(&text, false);
            s->sky_cloud_height = (tok[0] && strcmp(tok, "-")) ? (float)atof(tok) : 512.f;
            s->sky = true;
        } else if (!Q_stricmp(tok, "sunshader")) {
            // Enemy Territory: a shader drawn as a square in the sky where the
            // q3map_sun is (tr_sky.c RB_DrawSun) - a sun or a moon picture
            tok = q3_parse(&text, false);
            Q_strlcpy(s->sun_shader, tok, sizeof(s->sun_shader));
        } else if (!Q_stricmp(tok, "cull")) {
            tok = q3_parse(&text, false);
            if (!Q_stricmp(tok, "none") || !Q_stricmp(tok, "twosided") || !Q_stricmp(tok, "disable"))
                s->cull = Q3CULL_NONE;
            else if (!Q_stricmp(tok, "back") || !Q_stricmp(tok, "backside") || !Q_stricmp(tok, "backsided"))
                s->cull = Q3CULL_BACK;
        } else if (!Q_stricmp(tok, "nomipmaps") || !Q_stricmp(tok, "nomipmap")) {
            s->nomipmaps = true;
        } else if (!Q_stricmp(tok, "portal")) {
            s->portal = true;
            s->sort = 1;
        } else if (!Q_stricmp(tok, "sort")) {
            s->sort = parse_sort(q3_parse(&text, false));
        } else if (!Q_stricmp(tok, "deformvertexes")) {
            tok = q3_parse(&text, false);
            if (!Q_stricmpn(tok, "autosprite", 10)) {
                s->deform_autosprite = true;
                if (!Q_stricmp(tok, "autosprite2"))
                    s->deform_autosprite2 = true;
            } else {
                s->deform_wave = true;
                parse_deform(s, tok, &text);
            }
        } else if (!Q_stricmp(tok, "fogparms")) {
            // "( r g b ) distance", or the older form without the parentheses
            vec3_t c;
            int n = 0;
            while (n < 3) {
                tok = q3_parse(&text, false);
                if (!tok[0])
                    break;
                if (!strcmp(tok, "(") || !strcmp(tok, ")"))
                    continue;
                c[n++] = (float)atof(tok);
            }
            if (n == 3) {
                tok = q3_parse(&text, false);
                if (!strcmp(tok, ")"))
                    tok = q3_parse(&text, false);
                VectorCopy(c, s->fog_color);
                s->fog_distance = (float)atof(tok);
                s->has_fog = true;
            }
        }

        skip_rest_of_line(&text);
    }

    // Enemy Territory's implicit mapping (its SetImplicitShaderStages): one
    // stage of one image, in place of whatever stages the script has - a sky
    // and a fog volume are the two it leaves alone.
    if (s->implicit && !s->sky && !(s->content_flags & Q3_CONTENTS_FOG)) {
        q3stage_t *stage = &s->stages[0];

        for (int i = 0; i < s->num_stages; i++)
            if (s->stages[i].frames)
                Z_Free(s->stages[i].frames);
        memset(s->stages, 0, sizeof(s->stages));
        s->num_stages = 1;

        Q_strlcpy(stage->map, s->implicit_map[0] ? s->implicit_map : s->name, sizeof(stage->map));
        stage->scale[0] = stage->scale[1] = 1.f;
        stage->blend = Q3BLEND_OPAQUE;
        stage->src_blend = Q3BF_NONE;
        stage->dst_blend = Q3BF_NONE;
        // (all three write depth in the game, implicitBlend too: etlegacy tr_shader.c)
        stage->depth_write = true;
        if (s->implicit == Q3IMPLICIT_MASK) {
            stage->alpha_test = true;
            stage->alpha_func = Q3ALPHA_GE128;
        } else if (s->implicit == Q3IMPLICIT_BLEND) {
            stage->src_blend = Q3BF_SRC_ALPHA;
            stage->dst_blend = Q3BF_ONE_MINUS_SRC_ALPHA;
            stage->blend = Q3BLEND_BLEND;
        }
        // masked and blended ones are two sided unless the script says otherwise
        if (s->implicit != Q3IMPLICIT_MAP && s->cull == Q3CULL_FRONT)
            s->cull = Q3CULL_NONE;
    }

    q3_analyze(s);
    return s;
}

const q3shader_t *Q3Shader_Find(const char *name)
{
    char key[MAX_QPATH];

    if (!q3_num_shaders || !name || !name[0])
        return NULL;

    strip_extension_lower(name, key, sizeof(key));

    q3entry_t *e = find_entry(key);
    if (!e)
        return NULL;

    if (!e->parsed)
        e->parsed = parse_shader(e);

    return e->parsed;
}

bool Q3Shader_ResolveImage(const char *path, char *out, size_t size)
{
    static const char *const exts[] = { ".tga", ".jpg", ".png" };
    char base[MAX_OSPATH];   // a .mat stage<N>_map may be longer than MAX_QPATH

    if (!path || !path[0] || path[0] == '$' || path[0] == '*')
        return false;

    Q_strlcpy(base, path, sizeof(base));
    for (char *p = base; *p; p++)
        if (*p == '\\')
            *p = '/';

    char *dot = strrchr(base, '.');
    char *slash = strrchr(base, '/');
    if (dot && (!slash || dot > slash))
        *dot = 0;

    for (int i = 0; i < q_countof(exts); i++) {
        char candidate[MAX_OSPATH];
        if (Q_concat(candidate, sizeof(candidate), base, exts[i]) >= sizeof(candidate))
            continue;
        if (FS_FileExists(candidate)) {
            Q_strlcpy(out, candidate, size);
            return true;
        }
    }

    return false;
}

/*
===============================================================================

CONSOLE

===============================================================================
*/

static const char *blend_name(q3blend_t b)
{
    switch (b) {
    case Q3BLEND_OPAQUE: return "opaque";
    case Q3BLEND_FILTER: return "filter";
    case Q3BLEND_BLEND:  return "blend";
    case Q3BLEND_ADD:    return "add";
    default:             return "other";
    }
}

// q3shader <name>: what this renderer made of a shader - for working out why a
// Quake III surface draws the way it does before writing a .mat entry for it.
static void Q3Shader_Print_f(void)
{
    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: %s <shader name>\n"
                   "%d shaders from %d scripts\n", Cmd_Argv(0), q3_num_shaders, q3_num_files);
        return;
    }

    Q3Shader_Load();

    const q3shader_t *s = Q3Shader_Find(Cmd_Argv(1));
    if (!s) {
        q3rtx_t rtx;
        Com_Printf("No script defines '%s' - it would draw as a plain opaque image.\n", Cmd_Argv(1));
        if (Q3Shader_RtxFor(Cmd_Argv(1), &rtx)) {
            Com_Printf("  RTX keywords (scripts/*.rtxshader, then %s):\n",
                       rtx_map_file[0] ? rtx_map_file : "the map's .rtxshader");
            rtx_print(&rtx);
        }
        return;
    }

    Com_Printf("%s  (%s:%d)\n", s->name, s->file, s->line);
    Com_Printf("  surface 0x%x  contents 0x%x  trans %d  cull %d  sort %d  portal %d\n",
               s->surface_flags, s->content_flags, s->trans, s->cull, s->sort, s->portal);
    if (s->surface_light) {
        Com_Printf("  surfacelight %g  lightimage %s\n", s->surface_light, s->light_image);
        Com_Printf("  its light's colour (q3map2): lightRGB %s  editor image %s  first stage image %s\n",
                   s->has_light_rgb ? va("%g %g %g", s->light_rgb[0], s->light_rgb[1], s->light_rgb[2]) : "-",
                   s->editor_image[0] ? s->editor_image : "-", s->light_stage_image[0] ? s->light_stage_image : "-");
    }
    if (s->sky)
        Com_Printf("  sky farbox '%s' cloudheight %g\n", s->sky_farbox, s->sky_cloud_height);
    if (s->sun_shader[0])
        Com_Printf("  sunshader %s\n", s->sun_shader);
    if (s->has_sun)
        Com_Printf("  sun (%g %g %g) x %g at %g deg, elevation %g\n", s->sun_color[0], s->sun_color[1],
                   s->sun_color[2], s->sun_intensity, s->sun_degrees, s->sun_elevation);
    if (s->has_fog)
        Com_Printf("  fog (%g %g %g) distance %g\n", s->fog_color[0], s->fog_color[1], s->fog_color[2], s->fog_distance);
    if (s->has_sun && s->sun_samples)
        Com_Printf("  sunExt: deviance %g, %d samples\n", s->sun_deviance, s->sun_samples);
    if (s->implicit)
        Com_Printf("  implicit %s '%s'\n", s->implicit == Q3IMPLICIT_MASK ? "mask" :
                   s->implicit == Q3IMPLICIT_BLEND ? "blend" : "map", s->implicit_map[0] ? s->implicit_map : "-");
    for (int i = 0; i < Q3ETFOG_COUNT; i++)
        if (s->et_fog[i].set)
            Com_Printf("  %s (%g %g %g) %g\n", i == Q3ETFOG_MAP ? "fogvars" : i == Q3ETFOG_SKY ? "skyfogvars" : "waterfogvars",
                       s->et_fog[i].color[0], s->et_fog[i].color[1], s->et_fog[i].color[2], s->et_fog[i].value);
    if (s->polygon_offset)
        Com_Printf("  polygonOffset\n");
    if (s->distance_cull[1] > s->distance_cull[0])
        Com_Printf("  distanceCull %g %g %g (its foliage only)\n",
                   s->distance_cull[0], s->distance_cull[1], s->distance_cull[2]);
    for (int i = 0; i < s->num_stages; i++) {
        const q3stage_t *st = &s->stages[i];
        Com_Printf("  stage %d: %s  blend %s%s%s%s%s  scroll %g %g  scale %g %g\n", i, st->map,
                   blend_name(st->blend), st->env_map ? " env" : "", st->alpha_test ? " alphatest" : "",
                   st->num_frames ? " anim" : "", st->rgbgen_wave ? " wave" : "",
                   st->scroll[0], st->scroll[1], st->scale[0], st->scale[1]);
    }
    Com_Printf("  -> diffuse stage %d, emissive stage %d%s%s%s%s%s%s%s%s\n", s->diffuse_stage, s->emissive_stage,
               s->translucent ? ", translucent" : "", s->additive ? ", additive" : "",
               s->alpha_test ? ", alpha tested" : "", s->dark_cutout ? ", dark cut-out" : "",
               s->animated ? ", animated" : "",
               s->chrome ? ", chrome" : "", s->fake_effect ? ", fake flare/beam" : "",
               s->no_draw ? ", NOT DRAWN" : "");

    q3rtx_t rtx;
    if (Q3Shader_RtxFor(s->name, &rtx)) {
        Com_Printf("  RTX keywords (the shader's, then scripts/*.rtxshader, then %s):\n",
                   rtx_map_file[0] ? rtx_map_file : "the map's .rtxshader");
        rtx_print(&rtx);
    }
}

static void Q3Shader_Reload_f(void)
{
    Q3Shader_Shutdown();
    Q3Shader_Load();
    Com_Printf("%d Quake III shaders from %d scripts\n", q3_num_shaders, q3_num_files);
}

void Q3Shader_Init(void)
{
    Cmd_AddCommand("q3shader", Q3Shader_Print_f);
    Cmd_AddCommand("q3shader_reload", Q3Shader_Reload_f);
}
