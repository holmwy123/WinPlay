/*
 * PadPilot game library (Windows): finds installed games and downloads art.
 *   Steam  - libraryfolders.vdf + appmanifest_*.acf
 *   Epic   - ProgramData manifests
 *   GOG    - registry
 *   Custom - [Library] section of PadPilot.ini  (Name=C:\path\to\game.exe)
 * Art: Steam's public image CDN for Steam games, SteamGridDB (with your free API key) for everything else.
 */
#define WIN32_LEAN_AND_MEAN
#ifndef UNICODE
#define UNICODE
#endif
#include <windows.h>
#include <dwmapi.h>
#include <winhttp.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include <ctype.h>
#include "library.h"
#include "accounts.h"

static HostGame *games; static int nGames, capGames;
static wchar_t   g_dataDir[MAX_PATH], g_artDir[MAX_PATH], g_playedIni[MAX_PATH];
static volatile LONG g_artGen = 1;
static HANDLE    g_artThread;
static CRITICAL_SECTION g_cs; static BOOL g_csInit;

/* ------------------------------------------------------------------ */
static void to_utf8(const wchar_t *w, char *out, int cap) { if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, NULL, NULL)) out[0] = 0; }
static void to_wide(const char *s, wchar_t *out, int cap) { if (!MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap)) out[0] = 0; }
static void lower_w(wchar_t *s) { for (; *s; s++) *s = towlower(*s); }

static char *read_file(const wchar_t *path, DWORD *len) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    DWORD sz = GetFileSize(h, NULL), rd = 0;
    if (sz == INVALID_FILE_SIZE || sz > 8 * 1024 * 1024) { CloseHandle(h); return NULL; }
    char *b = (char *)malloc(sz + 1);
    if (b && !ReadFile(h, b, sz, &rd, NULL)) { free(b); b = NULL; }
    CloseHandle(h);
    if (b) { b[rd] = 0; if (len) *len = rd; }
    return b;
}

/* "key"  "value" (VDF) or "key": "value" (JSON). Returns pointer after the match or NULL. */
static const char *get_str(const char *buf, const char *key, char *out, int cap) {
    char pat[96]; snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = buf;
    while ((p = strstr(p, pat)) != NULL) {
        const char *q = p + strlen(pat);
        while (*q == ' ' || *q == '\t' || *q == ':' || *q == '\r' || *q == '\n') q++;
        if (*q != '"') { p = q; continue; }
        q++; int n = 0;
        while (*q && *q != '"' && n < cap - 1) {
            if (*q == '\\' && q[1]) { q++; out[n++] = *q == 'n' ? '\n' : *q; q++; continue; }
            out[n++] = *q++;
        }
        out[n] = 0;
        return *q ? q + 1 : q;
    }
    out[0] = 0; return NULL;
}

/* [Genres3] id = "Genre|Play style" (either part may be empty) */
static void copy_s(char *d, const char *src, size_t cap) { size_t n = strlen(src); if (n >= cap) n = cap - 1; memcpy(d, src, n); d[n] = 0; }
/* "survival & crafting" -> "Survival & Crafting", "co-op" -> "Co-Op"; small words stay lower inside */
static void title_case(char *t) {
    static const char *small[] = { "a", "an", "and", "of", "the", "to", "in", "on", "or", "for", "with", "vs" };
    BOOL first = TRUE;
    for (char *w = t; *w; ) {
        while (*w == ' ') w++;
        char *e = w; while (*e && *e != ' ') e++;
        size_t n = (size_t)(e - w); BOOL isSmall = FALSE;
        for (size_t i = 0; i < sizeof small / sizeof *small; i++) if (strlen(small[i]) == n && !_strnicmp(w, small[i], n)) isSmall = TRUE;
        if (!first && isSmall) { for (char *c = w; c < e; c++) *c = (char)tolower((unsigned char)*c); }
        else for (char *c = w; c < e; c++) if (c == w || c[-1] == '-' || c[-1] == '/') *c = (char)toupper((unsigned char)*c);
        if (n) first = FALSE;
        w = e;
    }
}
static BOOL tool_by_name(const char *name);
static void load_genre(const wchar_t *wid, LGame *g) {
    wchar_t v[96]; GetPrivateProfileStringW(L"Genres4", wid, L"", v, 96, g_playedIni);
    char u[192]; to_utf8(v, u, sizeof u);
    char *bar = strchr(u, '|'); if (bar) *bar++ = 0;
    copy_s(g->genre, u, sizeof g->genre); copy_s(g->style, bar ? bar : "", sizeof g->style);
    title_case(g->genre); title_case(g->style);
    if (!g->genre[0] && tool_by_name(g->name)) copy_s(g->genre, "Tools", sizeof g->genre);
}

static void url_encode(const char *s, wchar_t *out, int cap);
static HostGame *add_game(void) {
    if (nGames == capGames) {
        int nc = capGames ? capGames * 2 : 2048;     /* room up front: other threads read the list, so it shouldn't move */
        HostGame *ng = (HostGame *)realloc(games, sizeof(HostGame) * nc);
        if (!ng) return NULL;
        games = ng; capGames = nc;
    }
    HostGame *g = &games[nGames++]; ZeroMemory(g, sizeof *g);
    return g;
}
static BOOL have_name(const char *name) {
    for (int i = 0; i < nGames; i++) if (_stricmp(games[i].g.name, name) == 0) return TRUE;
    return FALSE;
}

/* ------------------------------------------------------------------ */
/*  Steam                                                              */
/* ------------------------------------------------------------------ */
static BOOL steam_skip(int appid, const char *name) {
    static const int ids[] = { 228980, 1070560, 1391110, 1628350, 1493710, 2180100, 250820, 1826330, 3658110, 1161040, 1113280 };
    for (size_t i = 0; i < sizeof ids / sizeof *ids; i++) if (ids[i] == appid) return TRUE;
    static const char *words[] = { "Redistributable", "Steam Linux Runtime", "Proton ", "SteamVR", "Dedicated Server", "Soundtrack", " SDK", "Steamworks" };
    for (size_t i = 0; i < sizeof words / sizeof *words; i++) if (strstr(name, words[i])) return TRUE;
    return FALSE;
}
static void scan_steam(void) {
    wchar_t steam[MAX_PATH]; DWORD sz = sizeof steam;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, NULL, steam, &sz) != ERROR_SUCCESS) return;
    for (wchar_t *p = steam; *p; p++) if (*p == L'/') *p = L'\\';
    wchar_t vdfPath[MAX_PATH]; swprintf(vdfPath, MAX_PATH, L"%ls\\steamapps\\libraryfolders.vdf", steam);
    char *vdf = read_file(vdfPath, NULL);
    /* library list: the Steam folder itself plus every "path" entry */
    wchar_t libs[32][MAX_PATH]; int nLibs = 0;
    wcscpy(libs[nLibs++], steam);
    if (vdf) {
        const char *p = vdf; char val[MAX_PATH * 2];
        while (nLibs < 32 && (p = get_str(p, "path", val, sizeof val)) != NULL) {
            wchar_t w[MAX_PATH]; to_wide(val, w, MAX_PATH);
            BOOL dup = FALSE; for (int i = 0; i < nLibs; i++) if (_wcsicmp(libs[i], w) == 0) dup = TRUE;
            if (!dup && w[0]) wcscpy(libs[nLibs++], w);
        }
        free(vdf);
    }
    for (int l = 0; l < nLibs; l++) {
        wchar_t pat[MAX_PATH]; swprintf(pat, MAX_PATH, L"%ls\\steamapps\\appmanifest_*.acf", libs[l]);
        WIN32_FIND_DATAW fd; HANDLE fh = FindFirstFileW(pat, &fd);
        if (fh == INVALID_HANDLE_VALUE) continue;
        do {
            wchar_t fp[MAX_PATH]; swprintf(fp, MAX_PATH, L"%ls\\steamapps\\%ls", libs[l], fd.cFileName);
            char *acf = read_file(fp, NULL); if (!acf) continue;
            char appid[32], name[256], dir[MAX_PATH];
            get_str(acf, "appid", appid, sizeof appid); get_str(acf, "name", name, sizeof name); get_str(acf, "installdir", dir, sizeof dir);
            free(acf);
            int id = atoi(appid);
            if (!id || !name[0] || steam_skip(id, name) || have_name(name)) continue;
            HostGame *g = add_game(); if (!g) break;
            snprintf(g->g.id, sizeof g->g.id, "steam:%d", id);
            strncpy(g->g.name, name, sizeof g->g.name - 1); strcpy(g->g.source, "Steam");
            g->steamAppId = id;
            wcsncpy(g->manifest, fp, MAX_PATH - 1);
            swprintf(g->launch, 1024, L"steam://rungameid/%d", id);
            wchar_t wdir[MAX_PATH]; to_wide(dir, wdir, MAX_PATH);
            swprintf(g->installDir, MAX_PATH, L"%ls\\steamapps\\common\\%ls\\", libs[l], wdir); lower_w(g->installDir);
        } while (FindNextFileW(fh, &fd));
        FindClose(fh);
    }
}

/* ---- Steam games you own but haven't installed ----
   Steam keeps library artwork for every game in your library (installed or not) in appcache\librarycache
   (one folder per app, or <appid>_*.jpg files in older clients). appcache\appinfo.vdf (binary) gives each app's
   name and type, so only real games are listed (no DLC, soundtracks, tools, demos). Read on a background
   thread (appinfo.vdf can be a few hundred MB), only again when Steam changes it. */
typedef struct { int appid; char name[256]; } OwnedGame;
static OwnedGame *g_owned; static int g_nOwned; static volatile LONG g_ownedChanged;
static CRITICAL_SECTION g_ownedCs; static BOOL g_ownedCsInit;
static int cmp_int(const void *a, const void *b) { int x = *(const int *)a, y = *(const int *)b; return x < y ? -1 : x > y; }
static int steam_cache_ids(const wchar_t *steam, int **out) {
    int cap = 1024, n = 0; int *ids = (int *)malloc(sizeof(int) * cap); if (!ids) return 0;
    wchar_t pat[MAX_PATH]; swprintf(pat, MAX_PATH, L"%ls\\appcache\\librarycache\\*", steam);
    WIN32_FIND_DATAW fd; HANDLE fh = FindFirstFileW(pat, &fd);
    if (fh != INVALID_HANDLE_VALUE) {
        do {
            if (fd.cFileName[0] < L'0' || fd.cFileName[0] > L'9') continue;
            int id = _wtoi(fd.cFileName); if (id <= 0) continue;
            if (n == cap) { int *ni = (int *)realloc(ids, sizeof(int) * (cap *= 2)); if (!ni) break; ids = ni; }
            ids[n++] = id;
        } while (FindNextFileW(fh, &fd));
        FindClose(fh);
    }
    qsort(ids, (size_t)n, sizeof(int), cmp_int);
    int m = 0; for (int i = 0; i < n; i++) if (!m || ids[m - 1] != ids[i]) ids[m++] = ids[i];
    *out = ids; return m;
}
/* binary KeyValues (appinfo.vdf v28 / v29) */
typedef struct { const BYTE *p, *end; int v29; const char **strs; int nStrs; } KVR;
static const char *kv_key(KVR *r) {
    if (r->v29) { if (r->p + 4 > r->end) return NULL; DWORD i = *(const DWORD *)r->p; r->p += 4; return (int)i < r->nStrs ? r->strs[i] : ""; }
    const char *k = (const char *)r->p; while (r->p < r->end && *r->p) r->p++; if (r->p < r->end) r->p++; return k;
}
/* walks one section; fills name/type when inside appinfo > common */
static BOOL kv_walk(KVR *r, int depth, int inCommon, char *name, int ncap, char *type, int tcap) {
    while (r->p < r->end) {
        BYTE t = *r->p++;
        if (t == 0x08) return TRUE;                                   /* end of section */
        const char *k = kv_key(r); if (!k) return FALSE;
        switch (t) {
        case 0x00: if (!kv_walk(r, depth + 1, (depth == 1 && !_stricmp(k, "common")), name, ncap, type, tcap)) return FALSE; break;
        case 0x01: { const char *v = (const char *)r->p; while (r->p < r->end && *r->p) r->p++; if (r->p < r->end) r->p++;
                     if (inCommon) { if (!_stricmp(k, "name")) copy_s(name, v, ncap); else if (!_stricmp(k, "type")) copy_s(type, v, tcap); }
                     break; }
        case 0x02: case 0x03: case 0x04: case 0x06: r->p += 4; break;
        case 0x07: case 0x0A: r->p += 8; break;
        case 0x05: while (r->p + 1 < r->end && (r->p[0] || r->p[1])) r->p += 2; r->p += 2; break;   /* wide string */
        default: return FALSE;
        }
    }
    return FALSE;
}
static void steam_read_owned(void) {
    wchar_t steam[MAX_PATH]; DWORD sz = sizeof steam;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, NULL, steam, &sz) != ERROR_SUCCESS) return;
    for (wchar_t *q = steam; *q; q++) if (*q == L'/') *q = L'\\';
    int *ids = NULL; int nIds = steam_cache_ids(steam, &ids);
    wchar_t ap[MAX_PATH]; swprintf(ap, MAX_PATH, L"%ls\\appcache\\appinfo.vdf", steam);
    HANDLE f = CreateFileW(ap, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    OwnedGame *res = NULL; int nRes = 0;
    if (f != INVALID_HANDLE_VALUE && nIds) {
        LARGE_INTEGER fsz; GetFileSizeEx(f, &fsz);
        HANDLE mp = CreateFileMappingW(f, NULL, PAGE_READONLY, 0, 0, NULL);
        const BYTE *b = mp ? (const BYTE *)MapViewOfFile(mp, FILE_MAP_READ, 0, 0, 0) : NULL;
        if (b && fsz.QuadPart > 16) {
            const BYTE *end = b + fsz.QuadPart, *p = b;
            DWORD magic = *(const DWORD *)p; p += 8;                 /* magic, universe */
            int v29 = magic == 0x07564429, v28 = magic == 0x07564428;
            const char **strs = NULL; int nStrs = 0;
            if (v29) {
                LONGLONG off = *(const LONGLONG *)p; p += 8;
                if (off > 0 && off + 4 <= fsz.QuadPart) {
                    const BYTE *sp = b + off; DWORD cnt = *(const DWORD *)sp; sp += 4;
                    strs = (const char **)malloc(sizeof(char *) * (cnt ? cnt : 1));
                    for (DWORD i = 0; strs && i < cnt && sp < end; i++) { strs[nStrs++] = (const char *)sp; while (sp < end && *sp) sp++; sp++; }
                }
            }
            res = (OwnedGame *)calloc((size_t)nIds, sizeof(OwnedGame));
            if ((v29 || v28) && res) {
                while (p + 8 <= end) {
                    DWORD appid = *(const DWORD *)p; if (!appid) break;
                    DWORD size = *(const DWORD *)(p + 4);
                    const BYTE *data = p + 8, *next = data + size;
                    if (next > end) break;
                    if (bsearch(&appid, ids, (size_t)nIds, sizeof(int), cmp_int)) {
                        /* infoState 4, lastUpdated 4, token 8, sha1 20, change 4, binary sha1 20 = 60 bytes, then KeyValues */
                        KVR r = { data + 60, next, v29, strs, nStrs };
                        char name[256] = "", type[24] = "";
                        kv_walk(&r, 0, 0, name, sizeof name, type, sizeof type);
                        if (name[0] && !_stricmp(type, "game")) { res[nRes].appid = (int)appid; copy_s(res[nRes].name, name, sizeof res[nRes].name); nRes++; }
                    }
                    p = next;
                }
            }
            free(strs);
        }
        if (b) UnmapViewOfFile(b);
        if (mp) CloseHandle(mp);
        CloseHandle(f);
    }
    free(ids);
    EnterCriticalSection(&g_ownedCs);
    BOOL same = nRes == g_nOwned && (!nRes || !memcmp(res, g_owned, sizeof(OwnedGame) * (size_t)nRes));
    if (!same) { free(g_owned); g_owned = res; g_nOwned = nRes; InterlockedExchange(&g_ownedChanged, 1); } else free(res);
    LeaveCriticalSection(&g_ownedCs);
}
static DWORD WINAPI owned_thread(LPVOID u) {
    (void)u;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    FILETIME seen = { 0 };
    for (;;) {
        wchar_t steam[MAX_PATH]; DWORD sz = sizeof steam;
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, NULL, steam, &sz) == ERROR_SUCCESS) {
            wchar_t ap[MAX_PATH]; swprintf(ap, MAX_PATH, L"%ls/appcache/appinfo.vdf", steam);
            WIN32_FILE_ATTRIBUTE_DATA a;
            if (GetFileAttributesExW(ap, GetFileExInfoStandard, &a) && CompareFileTime(&a.ftLastWriteTime, &seen)) { seen = a.ftLastWriteTime; steam_read_owned(); }
        }
        Sleep(60000);                                                 /* Steam rewrites it now and then */
    }
    return 0;
}
BOOL library_owned_changed(void) { return InterlockedExchange(&g_ownedChanged, 0) != 0; }
void library_notify_owned_changed(void) { InterlockedExchange(&g_ownedChanged, 1); }
/* Epic games you own but haven't installed (after signing in to Epic in Settings > Accounts) */
static void scan_epic_owned(void) {
    static EpicOwned own[2000]; int n = acct_epic_owned(own, 2000);
    for (int i = 0; i < n; i++) {
        char id[128]; snprintf(id, sizeof id, "epic:%.80s", own[i].app); BOOL have = FALSE;
        for (int k = 0; k < nGames && !have; k++) if (!strcmp(games[k].g.id, id)) have = TRUE;
        if (have || have_name(own[i].title)) continue;
        HostGame *g = add_game(); if (!g) break;
        snprintf(g->g.id, sizeof g->g.id, "%s", id);
        copy_s(g->g.name, own[i].title, sizeof g->g.name); strcpy(g->g.source, "Epic");
        g->notInstalled = TRUE;
        wchar_t wns[64], wit[64], wapp[96]; to_wide(own[i].ns, wns, 64); to_wide(own[i].cat, wit, 64); to_wide(own[i].app, wapp, 96);
        swprintf(g->launch, 1024, L"com.epicgames.launcher://apps/%ls%%3A%ls%%3A%ls?action=install", wns, wit, wapp);
    }
}
static void scan_steam_owned(void) {
    if (!g_ownedCsInit) return;
    EnterCriticalSection(&g_ownedCs);
    for (int i = 0; i < g_nOwned; i++) {
        int id = g_owned[i].appid; BOOL have = FALSE;
        for (int k = 0; k < nGames && !have; k++) if (games[k].steamAppId == id) have = TRUE;
        if (have || steam_skip(id, g_owned[i].name) || have_name(g_owned[i].name)) continue;
        HostGame *g = add_game(); if (!g) break;
        snprintf(g->g.id, sizeof g->g.id, "steam:%d", id);
        copy_s(g->g.name, g_owned[i].name, sizeof g->g.name); strcpy(g->g.source, "Steam");
        g->steamAppId = id; g->notInstalled = TRUE;
        swprintf(g->launch, 1024, L"steam://install/%d", id);
    }
    LeaveCriticalSection(&g_ownedCs);
}

/* Steam keeps "LastPlayed" and "Playtime" (minutes) per game in userdata\<id>\config\localconfig.vdf,
   under UserLocalConfigStore > Software > Valve > Steam > apps > <appid>. */
static void apply_steam_stat(int appid, long long last, int minutes) {
    for (int i = 0; i < nGames; i++) if (games[i].steamAppId == appid) {
        if (last > games[i].g.lastPlayed) games[i].g.lastPlayed = last;
        if (minutes > games[i].g.playMinutes) games[i].g.playMinutes = minutes;
    }
}
static void parse_localconfig(const char *b) {
    char stack[12][64]; int depth = 0; char key[128] = ""; BOOL haveKey = FALSE;
    const char *p = b;
    while (*p) {
        if (*p == '/' && p[1] == '/') { while (*p && *p != '\n') p++; continue; }
        if (*p == '{') { if (depth < 12) { strncpy(stack[depth], haveKey ? key : "", 63); stack[depth][63] = 0; } depth++; haveKey = FALSE; p++; continue; }
        if (*p == '}') { if (depth > 0) depth--; haveKey = FALSE; p++; continue; }
        if (*p == '"') {
            p++; char str[128]; int n = 0;
            while (*p && *p != '"') { if (*p == '\\' && p[1]) p++; if (n < 127) str[n++] = *p; p++; }
            str[n] = 0; if (*p) p++;
            if (!haveKey) { strcpy(key, str); haveKey = TRUE; }
            else {
                /* value: are we inside ...\Software\Valve\Steam\apps\<appid>? */
                if (depth == 6 && !_stricmp(stack[1], "Software") && !_stricmp(stack[2], "Valve") &&
                    !_stricmp(stack[3], "Steam") && !_stricmp(stack[4], "apps")) {
                    int appid = atoi(stack[5]);
                    if (appid) {
                        if (!_stricmp(key, "LastPlayed")) apply_steam_stat(appid, _atoi64(str), 0);
                        else if (!_stricmp(key, "Playtime")) apply_steam_stat(appid, 0, atoi(str));
                    }
                }
                haveKey = FALSE;
            }
            continue;
        }
        p++;
    }
}
static void scan_steam_stats(void) {
    wchar_t steam[MAX_PATH]; DWORD sz = sizeof steam;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, NULL, steam, &sz) != ERROR_SUCCESS) return;
    for (wchar_t *q = steam; *q; q++) if (*q == L'/') *q = L'\\';
    wchar_t pat[MAX_PATH]; swprintf(pat, MAX_PATH, L"%ls\\userdata\\*", steam);
    WIN32_FIND_DATAW fd; HANDLE fh = FindFirstFileW(pat, &fd);
    if (fh == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
        wchar_t fp[MAX_PATH]; swprintf(fp, MAX_PATH, L"%ls\\userdata\\%ls\\config\\localconfig.vdf", steam, fd.cFileName);
        char *b = read_file(fp, NULL);
        if (b) { parse_localconfig(b); free(b); }
    } while (FindNextFileW(fh, &fd));
    FindClose(fh);
}

/* ------------------------------------------------------------------ */
/*  Epic                                                               */
/* ------------------------------------------------------------------ */
static void scan_epic(void) {
    wchar_t pd[MAX_PATH]; if (!GetEnvironmentVariableW(L"ProgramData", pd, MAX_PATH)) wcscpy(pd, L"C:\\ProgramData");
    wchar_t pat[MAX_PATH]; swprintf(pat, MAX_PATH, L"%ls\\Epic\\EpicGamesLauncher\\Data\\Manifests\\*.item", pd);
    WIN32_FIND_DATAW fd; HANDLE fh = FindFirstFileW(pat, &fd);
    if (fh == INVALID_HANDLE_VALUE) return;
    do {
        wchar_t fp[MAX_PATH]; swprintf(fp, MAX_PATH, L"%ls\\Epic\\EpicGamesLauncher\\Data\\Manifests\\%ls", pd, fd.cFileName);
        char *js = read_file(fp, NULL); if (!js) continue;
        char name[256], loc[MAX_PATH * 2], ns[128], item[128], app[128], incomplete[16];
        get_str(js, "DisplayName", name, sizeof name); get_str(js, "InstallLocation", loc, sizeof loc);
        get_str(js, "CatalogNamespace", ns, sizeof ns); get_str(js, "CatalogItemId", item, sizeof item); get_str(js, "AppName", app, sizeof app);
        BOOL isGame = strstr(js, "\"games\"") != NULL;
        BOOL partial = strstr(js, "\"bIsIncompleteInstall\": true") != NULL || strstr(js, "\"bIsIncompleteInstall\":true") != NULL;
        (void)incomplete;
        free(js);
        if (!name[0] || !app[0] || !isGame || partial || have_name(name)) continue;
        HostGame *g = add_game(); if (!g) break;
        snprintf(g->g.id, sizeof g->g.id, "epic:%.80s", app);
        strncpy(g->g.name, name, sizeof g->g.name - 1); strcpy(g->g.source, "Epic");
        wchar_t wns[128], wit[128], wapp[128]; to_wide(ns, wns, 128); to_wide(item, wit, 128); to_wide(app, wapp, 128);
        swprintf(g->launch, 1024, L"com.epicgames.launcher://apps/%ls%%3A%ls%%3A%ls?action=launch&silent=true", wns, wit, wapp);
        to_wide(loc, g->installDir, MAX_PATH); for (wchar_t *p = g->installDir; *p; p++) if (*p == L'/') *p = L'\\';
        if (g->installDir[0] && g->installDir[wcslen(g->installDir) - 1] != L'\\') wcscat(g->installDir, L"\\");
        lower_w(g->installDir);
    } while (FindNextFileW(fh, &fd));
    FindClose(fh);
}

/* ------------------------------------------------------------------ */
/*  GOG                                                                */
/* ------------------------------------------------------------------ */
static void scan_gog(void) {
    HKEY root;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\GOG.com\\Games", 0, KEY_READ, &root) != ERROR_SUCCESS &&
        RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\GOG.com\\Games", 0, KEY_READ, &root) != ERROR_SUCCESS) return;
    wchar_t sub[128];
    for (DWORD i = 0; ; i++) {
        DWORD n = 128; if (RegEnumKeyExW(root, i, sub, &n, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        wchar_t name[256] = L"", exe[MAX_PATH] = L"", path[MAX_PATH] = L"", wd[MAX_PATH] = L"", dep[64] = L"";
        DWORD s;
        s = sizeof name; RegGetValueW(root, sub, L"gameName", RRF_RT_REG_SZ, NULL, name, &s);
        s = sizeof exe;  RegGetValueW(root, sub, L"exe", RRF_RT_REG_SZ, NULL, exe, &s);
        s = sizeof path; RegGetValueW(root, sub, L"path", RRF_RT_REG_SZ, NULL, path, &s);
        s = sizeof wd;   RegGetValueW(root, sub, L"workingDir", RRF_RT_REG_SZ, NULL, wd, &s);
        s = sizeof dep;  RegGetValueW(root, sub, L"dependsOn", RRF_RT_REG_SZ, NULL, dep, &s);
        if (!name[0] || !exe[0] || dep[0]) continue;
        char un[256]; to_utf8(name, un, sizeof un);
        if (have_name(un)) continue;
        HostGame *g = add_game(); if (!g) break;
        char sid[64]; to_utf8(sub, sid, sizeof sid);
        snprintf(g->g.id, sizeof g->g.id, "gog:%s", sid);
        strncpy(g->g.name, un, sizeof g->g.name - 1); strcpy(g->g.source, "GOG");
        wcsncpy(g->launch, exe, 1023); wcsncpy(g->workdir, wd[0] ? wd : path, MAX_PATH - 1);
        wcsncpy(g->installDir, path, MAX_PATH - 2);
        if (g->installDir[0] && g->installDir[wcslen(g->installDir) - 1] != L'\\') wcscat(g->installDir, L"\\");
        lower_w(g->installDir);
    }
    RegCloseKey(root);
}

/* ------------------------------------------------------------------ */
/*  Ubisoft Connect: HKLM\SOFTWARE\Ubisoft\Launcher\Installs\<id>       */
/* ------------------------------------------------------------------ */
static void scan_ubisoft(void) {
    HKEY root;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Ubisoft\\Launcher\\Installs", 0, KEY_READ, &root) != ERROR_SUCCESS &&
        RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Ubisoft\\Launcher\\Installs", 0, KEY_READ, &root) != ERROR_SUCCESS) return;
    wchar_t sub[64];
    for (DWORD i = 0; ; i++) {
        DWORD n = 64; if (RegEnumKeyExW(root, i, sub, &n, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        wchar_t dir[MAX_PATH] = L"", name[256] = L""; DWORD sz = sizeof dir;
        if (RegGetValueW(root, sub, L"InstallDir", RRF_RT_REG_SZ, NULL, dir, &sz) != ERROR_SUCCESS || !dir[0]) continue;
        for (wchar_t *c = dir; *c; c++) if (*c == L'/') *c = L'\\';
        if (GetFileAttributesW(dir) == INVALID_FILE_ATTRIBUTES) continue;       /* uninstalled, key left behind */
        /* the friendly name lives in the uninstall entry "Uplay Install <id>" */
        wchar_t uk[200]; swprintf(uk, 200, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Uplay Install %ls", sub);
        sz = sizeof name;
        if (RegGetValueW(HKEY_LOCAL_MACHINE, uk, L"DisplayName", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6432KEY, NULL, name, &sz) != ERROR_SUCCESS) {
            sz = sizeof name;
            if (RegGetValueW(HKEY_LOCAL_MACHINE, uk, L"DisplayName", RRF_RT_REG_SZ, NULL, name, &sz) != ERROR_SUCCESS) name[0] = 0;
        }
        if (!name[0]) {                                     /* fall back to the folder name */
            size_t L = wcslen(dir); while (L && dir[L - 1] == L'\\') dir[--L] = 0;
            const wchar_t *b = wcsrchr(dir, L'\\'); wcsncpy(name, b ? b + 1 : dir, 255);
        }
        char un[256]; to_utf8(name, un, sizeof un);
        if (have_name(un)) continue;                        /* same game already found on Steam */
        HostGame *g = add_game(); if (!g) break;
        char sid[64]; to_utf8(sub, sid, sizeof sid);
        snprintf(g->g.id, sizeof g->g.id, "ubi:%s", sid);
        strncpy(g->g.name, un, sizeof g->g.name - 1); strcpy(g->g.source, "Ubisoft");
        swprintf(g->launch, 1024, L"uplay://launch/%ls/0", sub);
        wcsncpy(g->installDir, dir, MAX_PATH - 2);
        if (g->installDir[0] && g->installDir[wcslen(g->installDir) - 1] != L'\\') wcscat(g->installDir, L"\\");
        lower_w(g->installDir);
    }
    RegCloseKey(root);
}

/* ------------------------------------------------------------------ */
/*  Xbox app / Game Pass (installed games only)                        */
/*  <drive>:\XboxGames\<Game>\Content\MicrosoftGame.config             */
/* ------------------------------------------------------------------ */
static BOOL xml_attr(const char *xml, const char *tag, const char *attr, char *out, int cap) {
    const char *t = strstr(xml, tag); out[0] = 0;
    if (!t) return FALSE;
    const char *end = strchr(t, '>'); if (!end) return FALSE;
    char pat[64]; snprintf(pat, sizeof pat, " %s=\"", attr);
    const char *a = strstr(t, pat);
    if (!a || a > end) return FALSE;
    a += strlen(pat); int n = 0;
    while (*a && *a != '"' && n < cap - 1) out[n++] = *a++;
    out[n] = 0;
    return n > 0;
}
/* package family name (Name_PublisherId) for launching through Windows, if the package is registered */
static BOOL xbox_family_name(const char *identity, wchar_t *out, int cap) {
    HKEY k; out[0] = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages",
                      0, KEY_READ, &k) != ERROR_SUCCESS) return FALSE;
    wchar_t wid[256], prefix[260]; to_wide(identity, wid, 256); swprintf(prefix, 260, L"%ls_", wid);
    size_t pl = wcslen(prefix); wchar_t sub[512];
    for (DWORD i = 0; ; i++) {
        DWORD n = 512; if (RegEnumKeyExW(k, i, sub, &n, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        if (_wcsnicmp(sub, prefix, pl) == 0) {
            wchar_t *pub = wcsrchr(sub, L'_');           /* full name: Name_Version_Arch_Resource_PublisherId */
            if (pub && pub[1]) { swprintf(out, cap, L"%ls%ls", prefix, pub + 1); break; }
        }
    }
    RegCloseKey(k);
    return out[0] != 0;
}
static void scan_xbox_folder(const wchar_t *root) {
    wchar_t pat[MAX_PATH]; swprintf(pat, MAX_PATH, L"%ls\\*", root);
    WIN32_FIND_DATAW fd; HANDLE fh = FindFirstFileW(pat, &fd);
    if (fh == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
        wchar_t dir[MAX_PATH], cfgPath[MAX_PATH], content[MAX_PATH];
        swprintf(dir, MAX_PATH, L"%ls\\%ls", root, fd.cFileName);
        swprintf(content, MAX_PATH, L"%ls\\Content", dir);
        swprintf(cfgPath, MAX_PATH, L"%ls\\MicrosoftGame.config", content);
        if (GetFileAttributesW(cfgPath) == INVALID_FILE_ATTRIBUTES) {
            wcscpy(content, dir); swprintf(cfgPath, MAX_PATH, L"%ls\\MicrosoftGame.config", dir);
        }
        char *xml = read_file(cfgPath, NULL);
        if (!xml) continue;
        char identity[256], exe[MAX_PATH], appId[128], disp[256];
        xml_attr(xml, "<Identity", "Name", identity, sizeof identity);
        xml_attr(xml, "<Executable ", "Name", exe, sizeof exe);
        xml_attr(xml, "<Executable ", "Id", appId, sizeof appId);
        xml_attr(xml, "<ShellVisuals", "DefaultDisplayName", disp, sizeof disp);
        char storeId[32] = "";
        { const char *si = strstr(xml, "<StoreId>"); if (si) { si += 9; int n = 0; while (*si && *si != '<' && n < 31) storeId[n++] = *si++; storeId[n] = 0; } }
        free(xml);
        char name[256];
        if (disp[0] && strncmp(disp, "ms-resource", 11) != 0) strcpy(name, disp);
        else to_utf8(fd.cFileName, name, sizeof name);                  /* folder name is the game's name */
        if (!name[0] || have_name(name)) continue;
        if (strstr(name, "Gaming Services") || strstr(name, "Xbox App")) continue;
        HostGame *g = add_game(); if (!g) break;
        snprintf(g->g.id, sizeof g->g.id, "xbox:%.80s", identity[0] ? identity : name);
        strncpy(g->g.name, name, sizeof g->g.name - 1); strcpy(g->g.source, "Xbox");
        strcpy(g->storeId, storeId);
        wchar_t pfn[300];
        if (identity[0] && xbox_family_name(identity, pfn, 300))
            swprintf(g->launch, 1024, L"shell:AppsFolder\\%ls!%hs", pfn, appId[0] ? appId : "Game");
        else if (exe[0]) {
            wchar_t wexe[MAX_PATH]; to_wide(exe, wexe, MAX_PATH);
            swprintf(g->launch, 1024, L"%ls\\%ls", content, wexe);
            wcsncpy(g->workdir, content, MAX_PATH - 1);
        } else { nGames--; continue; }
        swprintf(g->installDir, MAX_PATH, L"%ls\\", dir); lower_w(g->installDir);
    } while (FindNextFileW(fh, &fd));
    FindClose(fh);
}
static void scan_xbox(const wchar_t *ini) {
    DWORD drives = GetLogicalDrives();
    for (int d = 0; d < 26; d++) {
        if (!(drives & (1u << d))) continue;
        wchar_t root[8]; swprintf(root, 8, L"%c:\\", L'A' + d);
        UINT type = GetDriveTypeW(root);
        if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE) continue;
        wchar_t xg[32]; swprintf(xg, 32, L"%c:\\XboxGames", L'A' + d);
        if (GetFileAttributesW(xg) != INVALID_FILE_ATTRIBUTES) scan_xbox_folder(xg);
    }
    /* (installed games are scanned below first, so they win over the owned list) */
    /* games installed to a custom folder in the Xbox app: [Library] XboxFolders=D:\Games;E:\Xbox */
    wchar_t extra[2048]; GetPrivateProfileStringW(L"Xbox", L"ExtraFolders", L"", extra, 2048, ini);
    for (wchar_t *ctx = NULL, *tok = wcstok(extra, L";", &ctx); tok; tok = wcstok(NULL, L";", &ctx)) {
        while (*tok == L' ') tok++;
        size_t n = wcslen(tok); while (n && (tok[n-1] == L' ' || tok[n-1] == L'\\')) tok[--n] = 0;
        if (*tok) scan_xbox_folder(tok);
    }
    /* Xbox games you own but haven't installed: [Xbox] OwnedGames=Forza Horizon 5;Microsoft Flight Simulator 2024
       Choosing one opens its page in the Xbox app so you can install it. */
    wchar_t owned[4096]; GetPrivateProfileStringW(L"Xbox", L"OwnedGames", L"", owned, 4096, ini);
    for (wchar_t *ctx = NULL, *tok = wcstok(owned, L";", &ctx); tok; tok = wcstok(NULL, L";", &ctx)) {
        while (*tok == L' ') tok++;
        size_t n = wcslen(tok); while (n && tok[n-1] == L' ') tok[--n] = 0;
        if (!*tok) continue;
        char un[256]; to_utf8(tok, un, sizeof un);
        if (have_name(un)) continue;                    /* it's installed: already listed */
        HostGame *g = add_game(); if (!g) break;
        unsigned hh = 2166136261u; for (const char *c = un; *c; c++) hh = (hh ^ (unsigned char)tolower((unsigned char)*c)) * 16777619u;
        snprintf(g->g.id, sizeof g->g.id, "xboxowned:%08x", hh);
        strncpy(g->g.name, un, sizeof g->g.name - 1); strcpy(g->g.source, "Xbox \xC2\xB7 Not installed");
        wchar_t wid[96], sid[32]; to_wide(g->g.id, wid, 96);
        GetPrivateProfileStringW(L"StoreIds", wid, L"", sid, 32, g_playedIni);      /* found earlier by the art downloader */
        if (sid[0]) { to_utf8(sid, g->storeId, sizeof g->storeId); swprintf(g->launch, 1024, L"msxbox://game/?productId=%ls", sid); }
        else { wchar_t q[700]; url_encode(un, q, 700); swprintf(g->launch, 1024, L"ms-windows-store://search/?query=%ls", q); }
    }
}

/* ------------------------------------------------------------------ */
/*  Custom ([Library] in PadPilot.ini)                                 */
/* ------------------------------------------------------------------ */
static void scan_custom(const wchar_t *ini) {
    static wchar_t buf[32768];
    DWORD n = GetPrivateProfileSectionW(L"Library", buf, 32768, ini);
    if (!n) return;
    for (wchar_t *p = buf; *p; p += wcslen(p) + 1) {
        if (*p == L';') continue;
        wchar_t *eq = wcschr(p, L'='); if (!eq) continue;
        *eq = 0; wchar_t *name = p, *target = eq + 1;
        while (*target == L' ' || *target == L'"') target++;
        size_t tl = wcslen(target); while (tl && (target[tl - 1] == L' ' || target[tl - 1] == L'"')) target[--tl] = 0;
        if (!*name || !*target) { *eq = L'='; continue; }
        char un[256]; to_utf8(name, un, sizeof un);
        HostGame *g = add_game(); if (!g) { *eq = L'='; break; }
        unsigned h = 2166136261u; for (const char *c = un; *c; c++) h = (h ^ (unsigned char)*c) * 16777619u;
        snprintf(g->g.id, sizeof g->g.id, "custom:%08x", h);
        strncpy(g->g.name, un, sizeof g->g.name - 1); strcpy(g->g.source, "Custom");
        wcsncpy(g->launch, target, 1023);
        if (wcschr(target, L'\\') && !wcsstr(target, L"://")) {
            wcsncpy(g->workdir, target, MAX_PATH - 1);
            wchar_t *sl = wcsrchr(g->workdir, L'\\'); if (sl) sl[1] = 0;
            wcscpy(g->installDir, g->workdir); lower_w(g->installDir);
        }
        *eq = L'=';
    }
}

/* ------------------------------------------------------------------ */
static int cmp_games(const void *a, const void *b) {
    const HostGame *x = (const HostGame *)a, *y = (const HostGame *)b;
    int hx = (x->g.flags & GF_HIDDEN) != 0, hy = (y->g.flags & GF_HIDDEN) != 0;
    if (hx != hy) return hx ? 1 : -1;                       /* hidden games last (they're left off Home) */
    if (x->notInstalled != y->notInstalled) return x->notInstalled ? 1 : -1;   /* not installed after installed */
    int fx = (x->g.flags & GF_FAVORITE) != 0, fy = (y->g.flags & GF_FAVORITE) != 0;
    if (fx != fy) return fx ? -1 : 1;                       /* favourites first */
    int px = x->g.playMinutes > 0, py = y->g.playMinutes > 0;
    if (px != py) return px ? -1 : 1;                       /* played games first, never-played at the end */
    if (px && x->g.lastPlayed != y->g.lastPlayed) return x->g.lastPlayed > y->g.lastPlayed ? -1 : 1;
    return _stricmp(x->g.name, y->g.name);
}

void library_init(void) {
    if (!g_csInit) { InitializeCriticalSection(&g_cs); g_csInit = TRUE; }
    wchar_t la[MAX_PATH]; if (!GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH)) GetTempPathW(MAX_PATH, la);
    swprintf(g_dataDir, MAX_PATH, L"%ls\\WinPlay", la);
    if (GetFileAttributesW(g_dataDir) == INVALID_FILE_ATTRIBUTES) {   /* art + play history from before the rename */
        wchar_t old[MAX_PATH]; swprintf(old, MAX_PATH, L"%ls\\PadPilot", la); MoveFileW(old, g_dataDir);
    }
    CreateDirectoryW(g_dataDir, NULL);
    swprintf(g_artDir, MAX_PATH, L"%ls\\art", g_dataDir); CreateDirectoryW(g_artDir, NULL);
    swprintf(g_playedIni, MAX_PATH, L"%ls\\played.ini", g_dataDir);
    if (!g_ownedCsInit) { InitializeCriticalSection(&g_ownedCs); g_ownedCsInit = TRUE; CloseHandle(CreateThread(NULL, 0, owned_thread, NULL, 0, NULL)); }
    acct_init();
}
void library_lock(void) { EnterCriticalSection(&g_cs); }
void library_unlock(void) { LeaveCriticalSection(&g_cs); }

void library_scan(const wchar_t *ini) {
    EnterCriticalSection(&g_cs);
    nGames = 0;
    scan_custom(ini);
    scan_steam(); scan_epic(); scan_gog(); scan_ubisoft(); scan_xbox(ini);
    scan_epic_owned();      /* after everything installed, so only what's missing is added */
    scan_steam_owned();
    for (int i = 0; i < nGames; i++) {
        wchar_t wid[96], v[32]; to_wide(games[i].g.id, wid, 96);
        GetPrivateProfileStringW(L"Played", wid, L"0", v, 32, g_playedIni);
        games[i].g.lastPlayed = _wtoi64(v);
        GetPrivateProfileStringW(L"Playtime", wid, L"0", v, 32, g_playedIni);   /* minutes PadPilot timed itself */
        games[i].g.playMinutes = _wtoi(v);
        load_genre(wid, &games[i].g);
        games[i].g.flags = GetPrivateProfileIntW(L"GameOptions", wid, 0, g_playedIni) & ~GF_NOTINSTALLED;
        if (games[i].notInstalled) games[i].g.flags |= GF_NOTINSTALLED;
    }
    scan_steam_stats();     /* Steam's own numbers win where they're bigger / newer */
    for (int i = 0; i < nGames; i++) if (!strncmp(games[i].g.id, "epic:", 5)) {   /* Epic's playtime, the same way */
        int m = acct_epic_minutes(games[i].g.id + 5); if (m > games[i].g.playMinutes) games[i].g.playMinutes = m;
    }
    qsort(games, (size_t)nGames, sizeof(HostGame), cmp_games);
    LeaveCriticalSection(&g_cs);
}
void library_refresh_genres(void) {
    EnterCriticalSection(&g_cs);
    for (int i = 0; i < nGames; i++) {
        wchar_t wid[96]; to_wide(games[i].g.id, wid, 96);
        load_genre(wid, &games[i].g);
    }
    LeaveCriticalSection(&g_cs);
}
int library_update_state(int i, double *done, double *total) {
    HostGame *g = library_get(i); *done = *total = 0;
    if (!g || !g->manifest[0]) return 0;
    char *acf = read_file(g->manifest, NULL); if (!acf) return 0;
    char v[40];
    get_str(acf, "StateFlags", v, sizeof v); long long flags = _atoi64(v);
    get_str(acf, "BytesToDownload", v, sizeof v); double toDl = (double)_atoi64(v);
    get_str(acf, "BytesDownloaded", v, sizeof v); double dl = (double)_atoi64(v);
    get_str(acf, "BytesToStage", v, sizeof v); double toSt = (double)_atoi64(v);
    get_str(acf, "BytesStaged", v, sizeof v); double st = (double)_atoi64(v);
    free(acf);
    if (flags == 4) return 0;                                   /* fully installed, nothing pending */
    /* Steam's StateFlags: 256 update running, 512 paused, 262144 adding files, 524288 preallocating,
       1048576 downloading, 2097152 staging, 4194304 committing */
    BOOL running = (flags & (256 | 262144 | 524288 | 1048576 | 2097152 | 4194304)) && !(flags & 512);
    if (toDl > 0 && dl < toDl) { *done = dl; *total = toDl; return running ? 2 : (flags & 512) ? 5 : 4; }
    if (toSt > 0 && st < toSt) { *done = st; *total = toSt; return running ? 3 : 4; }
    if (flags & 2) return 1;                                    /* update required, not started */
    return 0;
}
/* Steam must be closed: mark these games "high priority" so Steam updates them as soon as it starts */
int library_steam_prioritize(const int *idx, int n) {
    int done = 0;
    for (int k = 0; k < n; k++) {
        HostGame *g = library_get(idx[k]); if (!g || !g->manifest[0]) continue;
        DWORD len = 0; char *acf = read_file(g->manifest, &len); if (!acf) continue;
        size_t cap = len + 256; char *out = (char *)malloc(cap); if (!out) { free(acf); continue; }
        const char *p = strstr(acf, "\"AutoUpdateBehavior\"");
        if (p) {                                            /* replace the value */
            const char *q1 = strchr(p + 20, '"'); const char *q2 = q1 ? strchr(q1 + 1, '"') : NULL;
            if (!q1 || !q2) { free(out); free(acf); continue; }
            size_t a = (size_t)(q1 + 1 - acf);
            memcpy(out, acf, a); out[a] = '2'; memcpy(out + a + 1, q2, len - (size_t)(q2 - acf)); len = (DWORD)(a + 1 + len - (size_t)(q2 - acf));
        } else {                                            /* add it after StateFlags */
            const char *sf = strstr(acf, "\"StateFlags\""); const char *nl = sf ? strchr(sf, '\n') : NULL;
            if (!nl) { free(out); free(acf); continue; }
            size_t a = (size_t)(nl + 1 - acf); const char *ins = "\t\"AutoUpdateBehavior\"\t\t\"2\"\n";
            memcpy(out, acf, a); memcpy(out + a, ins, strlen(ins)); memcpy(out + a + strlen(ins), acf + a, len - a); len = (DWORD)(len + strlen(ins));
        }
        wchar_t tmp[MAX_PATH]; swprintf(tmp, MAX_PATH, L"%ls.padpilot", g->manifest);
        HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD w; BOOL ok = WriteFile(h, out, len, &w, NULL) && w == len; CloseHandle(h);
            if (ok && MoveFileExW(tmp, g->manifest, MOVEFILE_REPLACE_EXISTING)) done++; else DeleteFileW(tmp);
        }
        free(out); free(acf);
    }
    return done;
}
int library_count(void) { return nGames; }
HostGame *library_get(int i) { return (i >= 0 && i < nGames) ? &games[i] : NULL; }

void library_add_playtime(const char *id, int minutes) {
    if (!id || !id[0] || minutes <= 0 || !strncmp(id, "steam:", 6)) return;   /* Steam counts its own */
    wchar_t wid[96], v[32]; to_wide(id, wid, 96);
    GetPrivateProfileStringW(L"Playtime", wid, L"0", v, 32, g_playedIni);
    swprintf(v, 32, L"%d", _wtoi(v) + minutes);
    WritePrivateProfileStringW(L"Playtime", wid, v, g_playedIni);
}
/* sessions.txt, one line per session: id  start  minutes  fps  temp  battery  achievements  device (tab separated) */
void library_add_session(const char *id, const LibSession *s) {
    if (!id || !id[0] || !s) return;
    wchar_t p[MAX_PATH]; swprintf(p, MAX_PATH, L"%ls\\sessions.txt", g_dataDir);
    FILE *f = _wfopen(p, L"ab"); if (!f) return;
    fprintf(f, "%s\t%lld\t%d\t%d\t%d\t%d\t%d\t%s\n", id, s->start, s->minutes, s->fps, s->temp, s->battery, s->ach, s->device);
    fclose(f);
}
int library_sessions(int i, LibSession *out, int max) {
    HostGame *g = library_get(i); if (!g || max <= 0) return 0;
    char id[96]; snprintf(id, sizeof id, "%s", g->g.id);
    wchar_t p[MAX_PATH]; swprintf(p, MAX_PATH, L"%ls\\sessions.txt", g_dataDir);
    FILE *f = _wfopen(p, L"rb"); if (!f) return 0;
    enum { KEEP = 64 }; LibSession ring[KEEP]; int n = 0;            /* the last 64 of this game's (the file is oldest first) */
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char lid[96] = ""; LibSession s; memset(&s, 0, sizeof s);
        int k = sscanf(line, "%95[^\t]\t%lld\t%d\t%d\t%d\t%d\t%d\t%63[^\r\n]", lid, &s.start, &s.minutes, &s.fps, &s.temp, &s.battery, &s.ach, s.device);
        if (k < 7 || strcmp(lid, id)) continue;
        if (k < 8) s.device[0] = 0;
        ring[n % KEEP] = s; n++;
    }
    fclose(f);
    int have = n < KEEP ? n : KEEP, outN = 0;
    for (int k = 0; k < have && outN < max; k++) out[outN++] = ring[(n - 1 - k) % KEEP];   /* newest first */
    return outN;
}
void library_mark_played(int i) {
    HostGame *g = library_get(i); if (!g) return;
    long long now = (long long)time(NULL);
    g->g.lastPlayed = now;
    wchar_t wid[96], v[32]; to_wide(g->g.id, wid, 96); swprintf(v, 32, L"%lld", now);
    WritePrivateProfileStringW(L"Played", wid, v, g_playedIni);
}

/* ------------------------------------------------------------------ */
/*  Art cache                                                          */
/* ------------------------------------------------------------------ */
static void art_file(const char *id, int kind, const wchar_t *ext, wchar_t *out) {
    wchar_t wid[96]; to_wide(id, wid, 96);
    for (wchar_t *p = wid; *p; p++) if (*p == L':' || *p == L'/' || *p == L'\\' || *p == L'?' || *p == L'*') *p = L'_';
    swprintf(out, MAX_PATH, L"%ls\\%ls_%ls.%ls", g_artDir, wid, kind ? L"hero" : L"cover", ext);
}
unsigned art_generation(void) { return (unsigned)g_artGen; }
const char *art_path(int i, int kind) {
    static char out[2][MAX_PATH * 3];
    HostGame *g = library_get(i); if (!g) return NULL;
    wchar_t p[MAX_PATH]; art_file(g->g.id, kind, L"img", p);
    if (GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES) return NULL;
    to_utf8(p, out[kind ? 1 : 0], sizeof out[0]);
    return out[kind ? 1 : 0];
}

static HINTERNET g_http;
static char *http_get(const wchar_t *url, const wchar_t *headers, DWORD *outLen) {
    if (!g_http) {
        g_http = WinHttpOpen(L"PadPilot/2.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!g_http) return NULL;
        WinHttpSetTimeouts(g_http, 6000, 6000, 10000, 20000);
    }
    URL_COMPONENTS uc; ZeroMemory(&uc, sizeof uc); uc.dwStructSize = sizeof uc;
    wchar_t host[256], path[2048]; uc.lpszHostName = host; uc.dwHostNameLength = 256; uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
    wchar_t extra[1024]; uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 1024;
    if (!WinHttpCrackUrl(url, 0, 0, &uc)) return NULL;
    wchar_t full[3072]; swprintf(full, 3072, L"%ls%ls", path, extra);
    HINTERNET con = WinHttpConnect(g_http, host, uc.nPort, 0); if (!con) return NULL;
    HINTERNET req = WinHttpOpenRequest(con, L"GET", full, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                       uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    char *buf = NULL; DWORD len = 0, cap = 0;
    if (req && WinHttpSendRequest(req, headers ? headers : WINHTTP_NO_ADDITIONAL_HEADERS, headers ? (DWORD)-1L : 0, NULL, 0, 0, 0) &&
        WinHttpReceiveResponse(req, NULL)) {
        DWORD status = 0, ss = sizeof status;
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &ss, NULL);
        if (status == 200) {
            for (;;) {
                DWORD avail = 0; if (!WinHttpQueryDataAvailable(req, &avail) || !avail) break;
                if (len + avail + 1 > cap) {
                    cap = (len + avail + 1) * 2; if (cap > 24 * 1024 * 1024) { free(buf); buf = NULL; len = 0; break; }
                    char *nb = (char *)realloc(buf, cap); if (!nb) { free(buf); buf = NULL; len = 0; break; } buf = nb;
                }
                DWORD rd = 0; if (!WinHttpReadData(req, buf + len, avail, &rd) || !rd) break;
                len += rd;
            }
            if (buf) buf[len] = 0;
        }
    }
    if (req) WinHttpCloseHandle(req);
    WinHttpCloseHandle(con);
    if (buf && !len) { free(buf); buf = NULL; }
    if (outLen) *outLen = len;
    return buf;
}
static BOOL is_image(const char *b, DWORD n) {
    const unsigned char *u = (const unsigned char *)b;
    return n > 8 && ((u[0] == 0xFF && u[1] == 0xD8) || (u[0] == 0x89 && u[1] == 'P' && u[2] == 'N' && u[3] == 'G'));
}
static BOOL save_image(const wchar_t *url, const wchar_t *dest) {
    DWORD n = 0; char *b = http_get(url, NULL, &n);
    if (!b) return FALSE;
    BOOL ok = FALSE;
    if (is_image(b, n)) {
        wchar_t tmp[MAX_PATH]; swprintf(tmp, MAX_PATH, L"%ls.part", dest);
        HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD w; ok = WriteFile(h, b, n, &w, NULL) && w == n; CloseHandle(h);
            if (ok) ok = MoveFileExW(tmp, dest, MOVEFILE_REPLACE_EXISTING); else DeleteFileW(tmp);
        }
    }
    free(b);
    if (ok) InterlockedIncrement(&g_artGen);
    return ok;
}
/* first "url":"..." in a SteamGridDB response */
static BOOL sgdb_first_url(const char *json, wchar_t *out) {
    char u[1024]; if (!get_str(json, "url", u, sizeof u) || !u[0]) return FALSE;
    to_wide(u, out, 1024); return TRUE;
}
static char *sgdb_get(const wchar_t *key, const wchar_t *endpoint) {
    wchar_t url[1200], hdr[300];
    swprintf(url, 1200, L"https://www.steamgriddb.com/api/v2/%ls", endpoint);
    swprintf(hdr, 300, L"Authorization: Bearer %ls\r\n", key);
    return http_get(url, hdr, NULL);
}
/* search-friendly name: "LEGO Dimensions Recomp" -> "LEGO Dimensions" (ports / recomps use the original game's art) */
static void search_name(const char *in, char *out, size_t cap) {
    copy_s(out, in, cap);
    static const char *tails[] = { " Recompiled", " Recomp", " PC Port", " Port", " (PC)", " PC", " Launcher", " - Shortcut" };
    for (int again = 1; again; ) {
        again = 0;
        size_t n = strlen(out);
        for (size_t k = 0; k < sizeof tails / sizeof *tails; k++) {
            size_t t = strlen(tails[k]);
            if (n > t + 2 && !_stricmp(out + n - t, tails[k])) { out[n - t] = 0; again = 1; break; }
        }
    }
}
static void url_encode(const char *s, wchar_t *out, int cap) {
    int n = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p && n < cap - 4; p++) {
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '-' || *p == '_' || *p == '.') out[n++] = *p;
        else { swprintf(out + n, 4, L"%%%02X", *p); n += 3; }
    }
    out[n] = 0;
}

/* Microsoft Store catalogue: public product data incl. Poster (2:3) and SuperHeroArt (wide) images */
static char *store_product(const char *storeId) {
    wchar_t url[400]; swprintf(url, 400, L"https://displaycatalog.mp.microsoft.com/v7.0/products?bigIds=%hs&market=US&languages=en-US", storeId);
    return http_get(url, NULL, NULL);
}
static BOOL store_lookup_id(const char *name, char *out) {
    wchar_t q[700], url[900]; url_encode(name, q, 700);
    swprintf(url, 900, L"https://displaycatalog.mp.microsoft.com/v7.0/productFamilies/autosuggest?market=US&languages=en-US&query=%ls&productFamilyNames=Games", q);
    char *js = http_get(url, NULL, NULL); out[0] = 0;
    if (!js) return FALSE;
    /* prefer an exact title match, then the first plain "Game" (skips bundles like "Premium Edition" when possible) */
    char firstGame[32] = "", firstAny[32] = "";
    for (const char *p = strstr(js, "\"ProductId\""); p; p = strstr(p + 1, "\"ProductId\"")) {
        const char *b = p; while (b > js && *b != '{') b--;
        const char *e = strchr(p, '}'); if (!e) break;
        char obj[2048]; size_t n = (size_t)(e - b); if (n >= sizeof obj) n = sizeof obj - 1;
        memcpy(obj, b, n); obj[n] = 0;
        char id[32], title[256], type[32];
        get_str(obj, "ProductId", id, sizeof id); get_str(obj, "Title", title, sizeof title); get_str(obj, "Type", type, sizeof type);
        if (!id[0]) continue;
        if (!firstAny[0]) strcpy(firstAny, id);
        if (!_stricmp(title, name)) { strcpy(out, id); break; }
        if (!firstGame[0] && !_stricmp(type, "Game")) strcpy(firstGame, id);
    }
    if (!out[0]) strcpy(out, firstGame[0] ? firstGame : firstAny);
    free(js);
    return out[0] != 0;
}
static BOOL store_image(const char *json, const char *purpose, wchar_t *url) {
    char pat[64]; snprintf(pat, sizeof pat, "\"ImagePurpose\":\"%s\"", purpose);
    const char *p = strstr(json, pat); if (!p) return FALSE;
    const char *objEnd = strchr(p, '}');
    char u[1024]; const char *after = get_str(p, "Uri", u, sizeof u);
    if (!after || (objEnd && after > objEnd + 1) || !u[0]) {
        /* Uri may come before ImagePurpose inside the object: look back to the object's start */
        const char *start = p; while (start > json && *start != '{') start--;
        if (!get_str(start, "Uri", u, sizeof u) || !u[0]) return FALSE;
    }
    swprintf(url, 1024, L"%hs%hs?w=%d", strncmp(u, "//", 2) == 0 ? "https:" : "", u, strcmp(purpose, "Poster") ? 1920 : 600);
    return TRUE;
}

/* ---- genres (for "sort by genre"): Steam store data, Microsoft Store data, or a Steam search by name ---- */
static BOOL g_netFail;
/* One shared list of genres, whichever store the game came from. Steam's own "genre" field says
   "Action" for nearly everything, so the player-voted tags on the store page come first. */
typedef struct { const char *in, *out; } GMap;
static const GMap GENRES[] = {
    { "Horror", "Horror" }, { "Psychological Horror", "Horror" }, { "Survival Horror", "Horror" },
    { "Racing", "Racing" }, { "Driving", "Racing" }, { "Racing & flying", "Racing" }, { "Flight", "Racing" }, { "Racing & Flying", "Racing" },
    { "Sports", "Sports" }, { "Football (Soccer)", "Sports" }, { "Soccer", "Sports" }, { "Basketball", "Sports" }, { "Golf", "Sports" }, { "Skateboarding", "Sports" },
    { "Battle Royale", "Shooter" }, { "Shooter", "Shooter" }, { "FPS", "Shooter" }, { "Third-Person Shooter", "Shooter" }, { "Hero Shooter", "Shooter" }, { "Looter Shooter", "Shooter" }, { "Tactical", "Shooter" },
    { "RPG", "RPG" }, { "Action RPG", "RPG" }, { "JRPG", "RPG" }, { "CRPG", "RPG" }, { "Souls-like", "RPG" }, { "Role playing", "RPG" }, { "Role Playing", "RPG" }, { "MMORPG", "RPG" },
    { "Strategy", "Strategy" }, { "RTS", "Strategy" }, { "Turn-Based Strategy", "Strategy" }, { "Grand Strategy", "Strategy" }, { "4X", "Strategy" }, { "Tower Defense", "Strategy" }, { "MOBA", "Strategy" }, { "Multi-Player Online Battle Arena", "Strategy" },
    { "Survival", "Survival & Crafting" }, { "Open World Survival Craft", "Survival & Crafting" }, { "Crafting", "Survival & Crafting" }, { "Sandbox", "Survival & Crafting" },
    { "Simulation", "Simulation" }, { "Farming Sim", "Simulation" }, { "Life Sim", "Simulation" }, { "City Builder", "Simulation" }, { "Building", "Simulation" }, { "Management", "Simulation" }, { "Automation", "Simulation" },
    { "Platformer", "Platformer" }, { "2D Platformer", "Platformer" }, { "3D Platformer", "Platformer" }, { "Metroidvania", "Platformer" },
    { "Puzzle", "Puzzle" }, { "Puzzle & trivia", "Puzzle" }, { "Fighting", "Fighting" }, { "Beat 'em up", "Fighting" },
    { "Party Game", "Party" }, { "Party", "Party" }, { "Roguelike", "Roguelike" }, { "Roguelite", "Roguelike" }, { "Action Roguelike", "Roguelike" },
    { "Card Game", "Card & Board" }, { "Deckbuilding", "Card & Board" }, { "Board Game", "Card & Board" }, { "Card + board", "Card & Board" },
    { "Rhythm", "Music" }, { "Music", "Music" }, { "Family & kids", "Family" },
    /* broad ones: only used when nothing more specific was found */
    { "Adventure", "Adventure" }, { "Story Rich", "Adventure" }, { "Action-Adventure", "Action" }, { "Action & adventure", "Action" },
    { "Action", "Action" }, { "Hack and Slash", "Action" }, { "Casual", "Casual" },
};
static const char *map_genre(const char *in, BOOL broadOk) {
    for (size_t i = 0; i < sizeof GENRES / sizeof *GENRES; i++) if (!_stricmp(in, GENRES[i].in)) {
        const char *o = GENRES[i].out;
        if (!broadOk && (!strcmp(o, "Action") || !strcmp(o, "Adventure") || !strcmp(o, "Casual"))) return NULL;
        return o;
    }
    return NULL;
}
/* big games that aren't on Steam or the Microsoft Store */
static const struct { const char *name, *genre, *style; } KNOWN[] = {
    { "Fortnite", "Shooter", "Online Multiplayer" }, { "Rocket League", "Sports", "Online Multiplayer" },
    { "Fall Guys", "Party", "Online Multiplayer" }, { "VALORANT", "Shooter", "Online Multiplayer" },
    { "League of Legends", "Strategy", "Online Multiplayer" }, { "Genshin Impact", "RPG", "Co-Op" },
    { "Minecraft", "Survival & Crafting", "Co-Op" }, { "Minecraft Launcher", "Survival & Crafting", "Co-Op" },
    { "Overwatch", "Shooter", "Online Multiplayer" }, { "Overwatch 2", "Shooter", "Online Multiplayer" },
    { "World of Warcraft", "RPG", "Online Multiplayer" }, { "Roblox", "Party", "Online Multiplayer" },
};
static BOOL g_netFail;
/* Steam: categories (single-player, online PvP, co-op...) from the store API, tags from the store page */
/* apps that aren't games: benchmarks, wallpaper / streaming / art tools */
static const char *TOOL_NAMES[] = { "3DMark", "PCMark", "VRMark", "Wallpaper Engine", "Lossless Scaling", "OBS Studio", "Blender", "Aseprite",
    "Soundpad", "VTube Studio", "Krita", "RPG Maker", "GameMaker", "Godot", "Clip Studio", "Voicemod", "MSI Afterburner", "Cheat Engine", "FPS Monitor" };
static BOOL tool_by_name(const char *name) {
    for (size_t i = 0; i < sizeof TOOL_NAMES / sizeof *TOOL_NAMES; i++) if (!_strnicmp(name, TOOL_NAMES[i], strlen(TOOL_NAMES[i]))) return TRUE;
    return strstr(name, "Benchmark") != NULL;
}
static BOOL g_isTool;
static void steam_info(int appid, char *genre, int gcap, char *style, int scap) {
    wchar_t url[256];
    swprintf(url, 256, L"https://store.steampowered.com/api/appdetails?appids=%d&filters=basic,genres,categories&l=english", appid);
    char *js = http_get(url, NULL, NULL);
    if (!js) { g_netFail = TRUE; return; }
    {   /* is it software rather than a game? */
        char ty[32] = ""; get_str(js, "type", ty, sizeof ty);
        static const char *soft[] = { "Utilities", "Software Training", "Design & Illustration", "Video Production", "Audio Production",
                                      "Animation & Modeling", "Photo Editing", "Web Publishing", "Game Development", "Accounting" };
        static const char *play[] = { "Action", "Adventure", "RPG", "Strategy", "Racing", "Sports", "Casual", "Massively Multiplayer" };
        BOOL anySoft = FALSE, anyPlay = FALSE;
        for (size_t k = 0; k < sizeof soft / sizeof *soft; k++) { char pat[64]; snprintf(pat, sizeof pat, "\"description\":\"%s\"", soft[k]); if (strstr(js, pat)) anySoft = TRUE; }
        for (size_t k = 0; k < sizeof play / sizeof *play; k++) { char pat[64]; snprintf(pat, sizeof pat, "\"description\":\"%s\"", play[k]); if (strstr(js, pat)) anyPlay = TRUE; }
        if ((ty[0] && _stricmp(ty, "game") && _stricmp(ty, "dlc") && _stricmp(ty, "demo")) || (anySoft && !anyPlay)) g_isTool = TRUE;
    }
    BOOL single = FALSE, multi = FALSE, onlinePvp = FALSE, mmo = FALSE, coop = FALSE, onlineCoop = FALSE, local = FALSE;
    char steamGenre[64] = "";
    for (const char *p = strstr(js, "\"id\":"); p; p = strstr(p + 1, "\"id\":")) {
        int id = atoi(p + 5 + (p[5] == '"'));
        char d[80] = ""; get_str(p, "description", d, sizeof d);
        if (!d[0]) continue;
        if (!strcmp(d, "Single-player")) single = TRUE;
        else if (!strcmp(d, "Multi-player")) multi = TRUE;
        else if (!strcmp(d, "Online PvP") || !strcmp(d, "Cross-Platform Multiplayer")) onlinePvp = TRUE;
        else if (!strcmp(d, "MMO") || !strcmp(d, "Massively Multiplayer")) mmo = TRUE;
        else if (!strcmp(d, "Online Co-op")) onlineCoop = TRUE;
        else if (!strcmp(d, "Co-op")) coop = TRUE;
        else if (!strcmp(d, "Shared/Split Screen") || !strcmp(d, "Shared/Split Screen PvP") || !strcmp(d, "Shared/Split Screen Co-op")) local = TRUE;
        if (!steamGenre[0] && map_genre(d, FALSE) && id < 100) copy_s(steamGenre, map_genre(d, FALSE), sizeof steamGenre);
    }
    free(js);
    /* the store page's top player tags: "Horror", "Online Co-Op", "Battle Royale"... */
    swprintf(url, 256, L"https://store.steampowered.com/app/%d/?l=english", appid);
    char *html = http_get(url, L"Cookie: birthtime=0; lastagecheckage=1-0-1990; wants_mature_content=1; mature_content=1\r\n", NULL);
    char tagGenre[64] = "", broad[64] = "";
    BOOL tagOnline = FALSE, tagCoop = FALSE, tagSolo = FALSE;
    if (html) {
        const char *p = strstr(html, "InitAppTagModal(");
        const char *end = p ? strchr(p, ']') : NULL;
        int n = 0;
        while (p && end && (p = strstr(p, "\"name\":\"")) && p < end && n < 14) {
            char t[64]; int k = 0; p += 8;
            while (*p && *p != '"' && k < 63) { if (*p == '\\' && p[1]) p++; t[k++] = *p++; }
            t[k] = 0; n++;
            if (!_stricmp(t, "Battle Royale") || !_stricmp(t, "PvP") || !_stricmp(t, "Massively Multiplayer") || !_stricmp(t, "MMORPG") || !_stricmp(t, "Online PvP")) tagOnline = TRUE;
            if (!_stricmp(t, "Online Co-Op") || !_stricmp(t, "Co-op")) tagCoop = TRUE;
            if (!_stricmp(t, "Singleplayer") && n <= 8) tagSolo = TRUE;
            if (n <= 3 && (!_stricmp(t, "Benchmark") || !_stricmp(t, "Utilities") || !_stricmp(t, "Software"))) g_isTool = TRUE;
            if (n <= 10) {
                const char *g = map_genre(t, FALSE);
                if (g && !tagGenre[0]) copy_s(tagGenre, g, sizeof tagGenre);
                const char *b = map_genre(t, TRUE);
                if (b && !broad[0]) copy_s(broad, b, sizeof broad);
            }
        }
        free(html);
    }
    if (!genre[0]) copy_s(genre, tagGenre[0] ? tagGenre : steamGenre[0] ? steamGenre : broad, gcap);
    if (!style[0]) {
        const char *s = NULL;
        if (onlinePvp || mmo || tagOnline) s = "Online Multiplayer";
        else if (onlineCoop || tagCoop) s = "Co-Op";
        else if (coop || local) s = single && !multi ? "Solo" : "Local Multiplayer";
        else if (multi && !single) s = "Online Multiplayer";
        else if (multi) s = tagSolo ? "Solo" : "Online Multiplayer";
        else if (single) s = "Solo";
        if (s) copy_s(style, s, scap);
    }
}
/* Microsoft Store: category + the Xbox Live feature list ("XblOnlineMultiPlayer", "XblOnlineCoop"...) */
static void store_info(const char *storeId, char *genre, int gcap, char *style, int scap) {
    char *js = store_product(storeId); if (!js) return;
    char c[64] = ""; get_str(js, "Category", c, sizeof c);
    if (!genre[0] && c[0]) { const char *g = map_genre(c, TRUE); copy_s(genre, g ? g : c, gcap); }
    if (!style[0]) {
        BOOL online = strstr(js, "XblOnlineMultiPlayer") || strstr(js, "XblOnlinePvP") || strstr(js, "XblCrossPlatformMultiPlayer");
        BOOL ocoop = strstr(js, "XblOnlineCoop") != NULL;
        BOOL local = strstr(js, "XblLocalCoop") || strstr(js, "XblLocalMultiPlayer") || strstr(js, "SharedSplitScreen");
        BOOL single = strstr(js, "SinglePlayer") != NULL;
        const char *s = online ? "Online Multiplayer" : ocoop ? "Co-Op" : local ? "Local Multiplayer" : single ? "Solo" : NULL;
        if (s) copy_s(style, s, scap);
    }
    free(js);
}
static int steam_search_appid(const char *name0) {
    char name[256]; search_name(name0, name, sizeof name);
    wchar_t q[700], url[900]; url_encode(name, q, 700);
    swprintf(url, 900, L"https://store.steampowered.com/api/storesearch/?term=%ls&l=english&cc=US", q);
    char *js = http_get(url, NULL, NULL); if (!js) { g_netFail = TRUE; return 0; }
    const char *p = strstr(js, "\"id\":"); int id = p ? atoi(p + 5) : 0;
    /* only trust it if the first result's name matches */
    char nm[256]; if (p) get_str(p, "name", nm, sizeof nm); else nm[0] = 0;
    free(js);
    return (id && !_stricmp(nm, name)) ? id : 0;
}
static void find_genre(const char *id, const char *name, int appid, const char *storeId) {
    wchar_t wid[96], cur[96]; to_wide(id, wid, 96);
    GetPrivateProfileStringW(L"Genres4", wid, L"", cur, 96, g_playedIni);
    if (cur[0]) return;                                        /* already known */
    char g[64] = "", st[32] = "";
    g_netFail = FALSE; g_isTool = tool_by_name(name);
    for (size_t i = 0; i < sizeof KNOWN / sizeof *KNOWN; i++)
        if (!_stricmp(name, KNOWN[i].name)) { copy_s(g, KNOWN[i].genre, sizeof g); copy_s(st, KNOWN[i].style, sizeof st); }
    if (appid && (!g[0] || !st[0])) steam_info(appid, g, sizeof g, st, sizeof st);
    if (!appid && (!g[0] || !st[0])) {                         /* Xbox / Epic / GOG games: most are on Steam too */
        int sid = steam_search_appid(name);
        if (sid) steam_info(sid, g, sizeof g, st, sizeof st);
    }
    if ((!g[0] || !st[0]) && storeId && storeId[0]) store_info(storeId, g, sizeof g, st, sizeof st);
    if ((!g[0] || !st[0]) && g_netFail && !g_isTool) return;   /* network trouble: try again next time */
    if (g_isTool) { copy_s(g, "Tools", sizeof g); st[0] = 0; }
    char v[128]; snprintf(v, sizeof v, "%s|%s", g[0] ? g : "Other", st);
    wchar_t wv[128]; to_wide(v, wv, 128);
    WritePrivateProfileStringW(L"Genres4", wid, wv, g_playedIni);
    InterlockedIncrement(&g_artGen);
}

typedef struct { char id[96], name[256]; int appid; char storeId[32]; BOOL owned; } ArtJob;
typedef struct { ArtJob *jobs; int n; wchar_t key[128]; } ArtWork;

static DWORD WINAPI art_thread(LPVOID arg) {
    ArtWork *w = (ArtWork *)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (int i = 0; i < w->n; i++) {
        ArtJob *j = &w->jobs[i];
        for (int kind = 0; kind < 2; kind++) {
            wchar_t dest[MAX_PATH], miss[MAX_PATH]; art_file(j->id, kind, L"img", dest); art_file(j->id, kind, L"miss", miss);
            if (GetFileAttributesW(dest) != INVALID_FILE_ATTRIBUTES) continue;
            if (GetFileAttributesW(miss) != INVALID_FILE_ATTRIBUTES && !w->key[0] && !j->storeId[0] && !j->owned) continue;   /* already tried, nothing new to try */
            BOOL ok = FALSE; wchar_t url[1024];
            if (j->appid) {
                static const wchar_t *cover[] = {
                    L"https://shared.fastly.steamstatic.com/store_item_assets/steam/apps/%d/library_600x900_2x.jpg",
                    L"https://cdn.cloudflare.steamstatic.com/steam/apps/%d/library_600x900_2x.jpg",
                    L"https://cdn.cloudflare.steamstatic.com/steam/apps/%d/library_600x900.jpg" };
                static const wchar_t *hero[] = {
                    L"https://shared.fastly.steamstatic.com/store_item_assets/steam/apps/%d/library_hero.jpg",
                    L"https://cdn.cloudflare.steamstatic.com/steam/apps/%d/library_hero.jpg" };
                const wchar_t **list = kind ? hero : cover; int cnt = kind ? 2 : 3;
                for (int k = 0; k < cnt && !ok; k++) { swprintf(url, 1024, list[k], j->appid); ok = save_image(url, dest); }
            }
            /* Xbox games: Microsoft Store art, no key needed */
            if (!ok && !j->appid && (j->storeId[0] || j->owned)) {
                if (!j->storeId[0] && store_lookup_id(j->name, j->storeId)) {
                    wchar_t wid[96], sid[32]; to_wide(j->id, wid, 96); to_wide(j->storeId, sid, 32);
                    WritePrivateProfileStringW(L"StoreIds", wid, sid, g_playedIni);   /* lets the library open its Xbox page */
                }
                if (j->storeId[0]) {
                    char *js = store_product(j->storeId);
                    if (js) {
                        static const char *coverP[] = { "Poster", "BoxArt" }, *heroP[] = { "SuperHeroArt", "TitledHeroArt", "Screenshot" };
                        const char **list = kind ? heroP : coverP; int cnt = kind ? 3 : 2;
                        for (int k = 0; k < cnt && !ok; k++) if (store_image(js, list[k], url)) ok = save_image(url, dest);
                        free(js);
                    }
                }
            }
            if (!ok && w->key[0]) {
                wchar_t ep[600]; char *js = NULL;
                if (j->appid) {
                    swprintf(ep, 600, kind ? L"heroes/steam/%d?mimes=image/jpeg,image/png&types=static"
                                           : L"grids/steam/%d?dimensions=600x900&mimes=image/jpeg,image/png&types=static", j->appid);
                    js = sgdb_get(w->key, ep);
                }
                if (!js || !strstr(js, "\"url\"")) {
                    free(js); js = NULL;
                    wchar_t q[700]; char sn[256]; search_name(j->name, sn, sizeof sn); url_encode(sn, q, 700);
                    swprintf(ep, 600, L"search/autocomplete/%ls", q);
                    char *sr = sgdb_get(w->key, ep);
                    const char *idp = sr ? strstr(sr, "\"id\":") : NULL;
                    if (idp) {
                        int gid = atoi(idp + 5);
                        swprintf(ep, 600, kind ? L"heroes/game/%d?mimes=image/jpeg,image/png&types=static"
                                               : L"grids/game/%d?dimensions=600x900&mimes=image/jpeg,image/png&types=static", gid);
                        js = sgdb_get(w->key, ep);
                    }
                    free(sr);
                }
                if (js && sgdb_first_url(js, url)) ok = save_image(url, dest);
                free(js);
            }
            if (ok) DeleteFileW(miss);
            else { HANDLE h = CreateFileW(miss, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL); if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
        }
    }
    /* genres last, so cover art never waits on them */
    for (int i = 0; i < w->n; i++) find_genre(w->jobs[i].id, w->jobs[i].name, w->jobs[i].appid, w->jobs[i].storeId);
    free(w->jobs); free(w);
    return 0;
}

void art_start(const wchar_t *sgdbKey) {
    if (g_artThread) {
        if (WaitForSingleObject(g_artThread, 0) != WAIT_OBJECT_0) return;   /* still working */
        CloseHandle(g_artThread); g_artThread = NULL;
    }
    ArtWork *w = (ArtWork *)calloc(1, sizeof *w); if (!w) return;
    EnterCriticalSection(&g_cs);
    w->jobs = (ArtJob *)calloc(nGames > 0 ? (size_t)nGames : 1, sizeof(ArtJob));
    for (int i = 0; w->jobs && i < nGames; i++) {
        strcpy(w->jobs[i].id, games[i].g.id); strcpy(w->jobs[i].name, games[i].g.name); w->jobs[i].appid = games[i].steamAppId;
        strcpy(w->jobs[i].storeId, games[i].storeId); w->jobs[i].owned = strncmp(games[i].g.id, "xboxowned:", 10) == 0;
    }
    w->n = w->jobs ? nGames : 0;
    LeaveCriticalSection(&g_cs);
    if (sgdbKey) wcsncpy(w->key, sgdbKey, 127);
    g_artThread = CreateThread(NULL, 0, art_thread, w, 0, NULL);
    if (!g_artThread) { free(w->jobs); free(w); }
}
BOOL art_busy(void) { return g_artThread && WaitForSingleObject(g_artThread, 0) != WAIT_OBJECT_0; }


/* ------------------------------------------------------------------ */
/*  Steam's developer connection (CEF remote debugging on localhost)   */
/*  Lets PadPilot call Steam's own download commands, like Decky does. */
/* ------------------------------------------------------------------ */
static BOOL steam_dir(wchar_t *out) {
    DWORD sz = MAX_PATH * sizeof(wchar_t); out[0] = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, NULL, out, &sz) != ERROR_SUCCESS) return FALSE;
    for (wchar_t *c = out; *c; c++) if (*c == L'/') *c = L'\\';
    return out[0] != 0;
}
BOOL steamcef_enabled(void) {
    wchar_t d[MAX_PATH], f[MAX_PATH]; if (!steam_dir(d)) return FALSE;
    swprintf(f, MAX_PATH, L"%ls\\.cef-enable-remote-debugging", d);
    return GetFileAttributesW(f) != INVALID_FILE_ATTRIBUTES;
}
BOOL steamcef_enable(void) {
    wchar_t d[MAX_PATH], f[MAX_PATH]; if (!steam_dir(d)) return FALSE;
    swprintf(f, MAX_PATH, L"%ls\\.cef-enable-remote-debugging", d);
    HANDLE h = CreateFileW(f, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    CloseHandle(h); return TRUE;
}
static HINTERNET g_cefSess;
static char *cef_get(const wchar_t *path) {   /* plain HTTP GET on 127.0.0.1:8080 */
    if (!g_cefSess) { g_cefSess = WinHttpOpen(L"PadPilot", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0); if (!g_cefSess) return NULL; WinHttpSetTimeouts(g_cefSess, 1500, 1500, 2000, 3000); }
    HINTERNET con = WinHttpConnect(g_cefSess, L"127.0.0.1", 8080, 0); if (!con) return NULL;
    HINTERNET req = WinHttpOpenRequest(con, L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    char *buf = NULL; DWORD len = 0, cap = 0;
    if (req && WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, NULL, 0, 0, 0) && WinHttpReceiveResponse(req, NULL)) {
        for (;;) {
            DWORD avail = 0; if (!WinHttpQueryDataAvailable(req, &avail) || !avail) break;
            if (len + avail + 1 > cap) { cap = (len + avail + 1) * 2; char *nb = (char *)realloc(buf, cap); if (!nb) break; buf = nb; }
            DWORD rd = 0; if (!WinHttpReadData(req, buf + len, avail, &rd) || !rd) break; len += rd;
        }
        if (buf) buf[len] = 0;
    }
    if (req) WinHttpCloseHandle(req);
    WinHttpCloseHandle(con);
    return buf;
}
BOOL steamcef_up(void) { char *j = cef_get(L"/json"); BOOL ok = j && strstr(j, "webSocketDebuggerUrl"); free(j); return ok; }
/* run JavaScript in Steam's shared context; result = the returned string (or "" ) */
BOOL steamcef_eval(const char *js, char *result, int cap) {
    if (result && cap) result[0] = 0;
    char *list = cef_get(L"/json"); if (!list) return FALSE;
    /* the shared context hosts SteamClient.*: "SharedJSContext" (older) / "Steam Shared Context" (newer) */
    char ws[512] = ""; const char *best = NULL;
    for (const char *p = strstr(list, "\"title\""); p; p = strstr(p + 7, "\"title\"")) {
        char t[256]; get_str(p, "title", t, sizeof t);
        if (strstr(t, "SharedJSContext") || strstr(t, "Shared Context")) { best = p; break; }
    }
    if (best) {
        const char *ob = best; while (ob > list && *ob != '{') ob--;
        get_str(ob, "webSocketDebuggerUrl", ws, sizeof ws);
    }
    free(list);
    const char *path = strstr(ws, "127.0.0.1:8080"); if (!path) path = strstr(ws, "localhost:8080");
    if (!path) return FALSE;
    path = strchr(path, '/'); if (!path) return FALSE;
    wchar_t wpath[512]; to_wide(path, wpath, 512);
    HINTERNET con = WinHttpConnect(g_cefSess, L"127.0.0.1", 8080, 0); if (!con) return FALSE;
    HINTERNET req = WinHttpOpenRequest(con, L"GET", wpath, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    BOOL ok = FALSE;
    if (req && WinHttpSetOption(req, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, NULL, 0) &&
        WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, NULL, 0, 0, 0) && WinHttpReceiveResponse(req, NULL)) {
        HINTERNET wsh = WinHttpWebSocketCompleteUpgrade(req, 0);
        if (wsh) {
            /* {"id":1,"method":"Runtime.evaluate","params":{"expression":"...","returnByValue":true,"awaitPromise":true}} */
            size_t jl = strlen(js); char *esc = (char *)malloc(jl * 2 + 1); size_t n = 0;
            for (size_t k = 0; esc && k < jl; k++) { if (js[k] == '"' || js[k] == '\\') esc[n++] = '\\'; esc[n++] = js[k] == '\n' ? ' ' : js[k]; }
            if (esc) esc[n] = 0;
            size_t ml = n + 160; char *msg = (char *)malloc(ml);
            if (esc && msg) {
                snprintf(msg, ml, "{\"id\":1,\"method\":\"Runtime.evaluate\",\"params\":{\"expression\":\"%s\",\"returnByValue\":true,\"awaitPromise\":true}}", esc);
                if (WinHttpWebSocketSend(wsh, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE, msg, (DWORD)strlen(msg)) == NO_ERROR) {
                    char rb[8192]; DWORD got = 0, tot = 0; WINHTTP_WEB_SOCKET_BUFFER_TYPE bt;
                    while (tot < sizeof rb - 1 && WinHttpWebSocketReceive(wsh, rb + tot, (DWORD)(sizeof rb - 1 - tot), &got, &bt) == NO_ERROR) {
                        tot += got; if (bt == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE || bt == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE || bt == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) break;
                    }
                    rb[tot] = 0;
                    ok = strstr(rb, "\"result\"") != NULL && !strstr(rb, "exceptionDetails");
                    if (result && cap) { const char *v = strstr(rb, "\"value\""); if (v) get_str(v, "value", result, cap); }
                }
            }
            free(esc); free(msg);
            WinHttpWebSocketClose(wsh, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, NULL, 0);
            WinHttpCloseHandle(wsh);
        }
    }
    if (req) WinHttpCloseHandle(req);
    WinHttpCloseHandle(con);
    return ok;
}

/* ---- per-game options ---- */
void library_set_flags(int i, int flags) {
    HostGame *g = library_get(i); if (!g) return;
    g->g.flags = flags;
    wchar_t wid[96], v[16]; to_wide(g->g.id, wid, 96); swprintf(v, 16, L"%d", flags);
    WritePrivateProfileStringW(L"GameOptions", wid, flags ? v : NULL, g_playedIni);
}
void library_resort(void) { EnterCriticalSection(&g_cs); qsort(games, (size_t)nGames, sizeof(HostGame), cmp_games); LeaveCriticalSection(&g_cs); }
int library_find_id(const char *id) { for (int i = 0; i < nGames; i++) if (!strcmp(games[i].g.id, id)) return i; return -1; }
/* genre / style: NULL keeps the current one, "" = automatic (looked up again) */
void library_set_genre(int i, const char *genre, const char *style) {
    HostGame *g = library_get(i); if (!g) return;
    if (genre) copy_s(g->g.genre, genre, sizeof g->g.genre);
    if (style) copy_s(g->g.style, style, sizeof g->g.style);
    wchar_t wid[96]; to_wide(g->g.id, wid, 96);
    if ((genre && !genre[0]) || (style && !style[0])) {         /* automatic: forget it and look it up again */
        WritePrivateProfileStringW(L"Genres4", wid, NULL, g_playedIni);
        g->g.genre[0] = g->g.style[0] = 0;
        return;
    }
    char v[128]; snprintf(v, sizeof v, "%s|%s", g->g.genre, g->g.style);
    wchar_t wv[128]; to_wide(v, wv, 128); WritePrivateProfileStringW(L"Genres4", wid, wv, g_playedIni);
}
void library_reset_art(int i) {
    HostGame *g = library_get(i); if (!g) return;
    for (int k = 0; k < 2; k++) { wchar_t f[MAX_PATH]; art_file(g->g.id, k, L"img", f); DeleteFileW(f); art_file(g->g.id, k, L"miss", f); DeleteFileW(f); }
    InterlockedIncrement(&g_artGen);
}

/* ---- art picker: every cover / background we can find for one game ---- */
#define MAX_OPTS 40
typedef struct { wchar_t full[1024], preview[1024]; char label[32]; char path[600]; } ArtOpt;
static ArtOpt g_opts[MAX_OPTS]; static int g_nOpts; static volatile LONG g_optsDone, g_optSession;
static int g_optGame, g_optKind; static char g_optId[96], g_optName[256]; static int g_optAppid; static char g_optStore[32];
static wchar_t g_optKey[128];
static volatile LONG g_changeSeq; static volatile LONG g_changeIdx = -1;
static void opt_add(const wchar_t *full, const wchar_t *preview, const char *label) {
    if (g_nOpts >= MAX_OPTS) return;
    for (int i = 0; i < g_nOpts; i++) if (!wcscmp(g_opts[i].full, full)) return;
    ArtOpt *o = &g_opts[g_nOpts]; ZeroMemory(o, sizeof *o);
    wcsncpy(o->full, full, 1023); wcsncpy(o->preview, preview ? preview : full, 1023); copy_s(o->label, label, sizeof o->label);
    EnterCriticalSection(&g_cs); g_nOpts++; LeaveCriticalSection(&g_cs);
}
static void sgdb_list(const char *js, const char *label) {
    for (const char *p = js ? strstr(js, "\"url\"") : NULL; p && g_nOpts < MAX_OPTS; p = strstr(p + 5, "\"url\"")) {
        char u[1024], t[1024]; get_str(p, "url", u, sizeof u); get_str(p, "thumb", t, sizeof t);
        if (!u[0]) continue;
        wchar_t wu[1024], wt[1024]; to_wide(u, wu, 1024); to_wide(t[0] ? t : u, wt, 1024);
        opt_add(wu, wt, label);
    }
}
static DWORD WINAPI opts_thread(LPVOID arg) {
    LONG session = (LONG)(INT_PTR)arg; int kind = g_optKind;
    wchar_t dir[MAX_PATH]; swprintf(dir, MAX_PATH, L"%ls\\choices", g_artDir); CreateDirectoryW(dir, NULL);
    wchar_t url[1024];
    if (g_optAppid) {
        if (kind == 0) swprintf(url, 1024, L"https://shared.fastly.steamstatic.com/store_item_assets/steam/apps/%d/library_600x900_2x.jpg", g_optAppid);
        else swprintf(url, 1024, L"https://shared.fastly.steamstatic.com/store_item_assets/steam/apps/%d/library_hero.jpg", g_optAppid);
        opt_add(url, NULL, "Steam");
    }
    if (g_optStore[0]) {
        char *js = store_product(g_optStore);
        if (js) {
            static const char *coverP[] = { "Poster", "BoxArt" }, *heroP[] = { "SuperHeroArt", "TitledHeroArt", "Screenshot" };
            const char **list = kind ? heroP : coverP; int cnt = kind ? 3 : 2;
            for (int k = 0; k < cnt; k++) if (store_image(js, list[k], url)) opt_add(url, NULL, "Xbox");
            free(js);
        }
    }
    if (g_optKey[0]) {
        wchar_t ep[600]; char *js = NULL;
        const wchar_t *what = kind ? L"heroes" : L"grids", *dims = kind ? L"" : L"dimensions=600x900&";
        if (g_optAppid) { swprintf(ep, 600, L"%ls/steam/%d?%lsmimes=image/jpeg,image/png&types=static", what, g_optAppid, dims); js = sgdb_get(g_optKey, ep); }
        if (!js || !strstr(js, "\"url\"")) {
            free(js); js = NULL;
            wchar_t q[700]; char sn[256]; search_name(g_optName, sn, sizeof sn); url_encode(sn, q, 700); swprintf(ep, 600, L"search/autocomplete/%ls", q);
            char *sr = sgdb_get(g_optKey, ep); const char *idp = sr ? strstr(sr, "\"id\":") : NULL;
            if (idp) { swprintf(ep, 600, L"%ls/game/%d?%lsmimes=image/jpeg,image/png&types=static", what, atoi(idp + 5), dims); js = sgdb_get(g_optKey, ep); }
            free(sr);
        }
        sgdb_list(js, "SteamGridDB"); free(js);
    }
    /* download the small previews one by one; the picker shows each as it lands */
    for (int i = 0; i < g_nOpts && g_optSession == session; i++) {
        wchar_t f[MAX_PATH]; swprintf(f, MAX_PATH, L"%ls\\%ld_%d.img", dir, session, i);
        if (save_image(g_opts[i].preview, f) || save_image(g_opts[i].full, f)) {
            char u8[600]; to_utf8(f, u8, sizeof u8);
            EnterCriticalSection(&g_cs); copy_s(g_opts[i].path, u8, sizeof g_opts[i].path); LeaveCriticalSection(&g_cs);
        } else { EnterCriticalSection(&g_cs); copy_s(g_opts[i].path, "-", sizeof g_opts[i].path); LeaveCriticalSection(&g_cs); }
    }
    if (g_optSession == session) InterlockedExchange(&g_optsDone, 1);
    return 0;
}
void art_options_begin(int game, int kind, const wchar_t *key) {
    HostGame *g = library_get(game); if (!g) return;
    LONG session = InterlockedIncrement(&g_optSession);
    /* clear old previews */
    wchar_t pat[MAX_PATH], dir[MAX_PATH]; swprintf(dir, MAX_PATH, L"%ls\\choices", g_artDir); swprintf(pat, MAX_PATH, L"%ls\\*.img", dir);
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) { do { wchar_t f[MAX_PATH]; swprintf(f, MAX_PATH, L"%ls\\%ls", dir, fd.cFileName); DeleteFileW(f); } while (FindNextFileW(h, &fd)); FindClose(h); }
    EnterCriticalSection(&g_cs); g_nOpts = 0; LeaveCriticalSection(&g_cs);
    g_optsDone = 0; g_optGame = game; g_optKind = kind;
    copy_s(g_optId, g->g.id, sizeof g_optId); copy_s(g_optName, g->g.name, sizeof g_optName);
    g_optAppid = g->steamAppId; copy_s(g_optStore, g->storeId, sizeof g_optStore);
    if (!g_optStore[0]) { wchar_t wid[96], sid[32]; to_wide(g->g.id, wid, 96); GetPrivateProfileStringW(L"StoreIds", wid, L"", sid, 32, g_playedIni); to_utf8(sid, g_optStore, sizeof g_optStore); }
    wcsncpy(g_optKey, key ? key : L"", 127);
    HANDLE t = CreateThread(NULL, 0, opts_thread, (LPVOID)(INT_PTR)session, 0, NULL); if (t) CloseHandle(t);
}
int art_options(LArtOpt *out, int max, BOOL *done) {
    EnterCriticalSection(&g_cs);
    int n = g_nOpts < max ? g_nOpts : max;
    for (int i = 0; i < n; i++) { copy_s(out[i].path, g_opts[i].path, sizeof out[i].path); copy_s(out[i].label, g_opts[i].label, sizeof out[i].label); }
    LeaveCriticalSection(&g_cs);
    *done = g_optsDone != 0;
    return n;
}
static DWORD WINAPI choose_thread(LPVOID arg) {
    int i = (int)(INT_PTR)arg;
    wchar_t dest[MAX_PATH]; art_file(g_optId, g_optKind, L"img", dest);
    if (save_image(g_opts[i].full, dest)) {
        wchar_t miss[MAX_PATH]; art_file(g_optId, g_optKind, L"miss", miss); DeleteFileW(miss);
        InterlockedExchange(&g_changeIdx, library_find_id(g_optId)); InterlockedIncrement(&g_changeSeq);
    }
    return 0;
}
void art_choose(int i) {
    if (i < 0 || i >= g_nOpts) return;
    HANDLE t = CreateThread(NULL, 0, choose_thread, (LPVOID)(INT_PTR)i, 0, NULL); if (t) CloseHandle(t);
}
int art_changed(unsigned *seq) {
    unsigned cur = (unsigned)g_changeSeq;
    if (cur == *seq) return -1;
    *seq = cur; return (int)g_changeIdx;
}

/* ------------------------------------------------------------------ */
/*  Is a process from this game's folder running? returns its PID      */
/* ------------------------------------------------------------------ */
#include <tlhelp32.h>
static BOOL pid_in_dir(DWORD pid, const wchar_t *dir, size_t dl) {
    if (pid == GetCurrentProcessId()) return FALSE;
    HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!ph) return FALSE;
    wchar_t path[MAX_PATH]; DWORD n = MAX_PATH; BOOL in = FALSE;
    if (QueryFullProcessImageNameW(ph, 0, path, &n)) { lower_w(path); in = wcsncmp(path, dir, dl) == 0; }
    CloseHandle(ph);
    return in;
}
DWORD library_find_running(const wchar_t *dir) {
    if (!dir || !dir[0]) return 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe = { sizeof pe }; DWORD found = 0; size_t dl = wcslen(dir);
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !found; ok = Process32NextW(snap, &pe))
        if (pid_in_dir(pe.th32ProcessID, dir, dl)) found = pe.th32ProcessID;
    CloseHandle(snap);
    return found;
}
/* once a minute: every non-Steam game that's running (however it was started) gets a minute of playtime.
   Steam keeps its own count, so Steam games are skipped; skipId = the game PadPilot is already timing. */
void library_tick_playtime(const char *skipId) {
    int cand[512], nc = 0;
    EnterCriticalSection(&g_cs);
    for (int i = 0; i < nGames && nc < 512; i++) {
        HostGame *g = &games[i];
        if (!g->installDir[0] || !strncmp(g->g.id, "steam:", 6) || (skipId && !strcmp(skipId, g->g.id))) continue;
        if (wcslen(g->installDir) < 8) continue;                 /* never match a whole drive */
        cand[nc++] = i;
    }
    LeaveCriticalSection(&g_cs);
    if (!nc) return;
    BOOL hit[512] = { 0 };
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe = { sizeof pe };
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        if (pe.th32ProcessID == GetCurrentProcessId() || pe.th32ProcessID < 8) continue;
        HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID); if (!ph) continue;
        wchar_t path[MAX_PATH]; DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(ph, 0, path, &n)) {
            lower_w(path);
            for (int k = 0; k < nc; k++) if (!hit[k] && !wcsncmp(path, games[cand[k]].installDir, wcslen(games[cand[k]].installDir))) hit[k] = TRUE;
        }
        CloseHandle(ph);
    }
    CloseHandle(snap);
    long long now = (long long)time(NULL);
    for (int k = 0; k < nc; k++) if (hit[k]) {
        HostGame *g = &games[cand[k]];
        library_add_playtime(g->g.id, 1); g->g.playMinutes += 1; g->g.lastPlayed = now;
        wchar_t wid[96], v[32]; to_wide(g->g.id, wid, 96); swprintf(v, 32, L"%lld", now);
        WritePrivateProfileStringW(L"Played", wid, v, g_playedIni);
    }
}
typedef struct { const wchar_t *dir; size_t dl; DWORD pid; } WinFind;
static BOOL CALLBACK find_win_cb(HWND h, LPARAM lp) {
    WinFind *f = (WinFind *)lp;
    if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
    RECT r; if (!GetWindowRect(h, &r) || r.right - r.left < 320 || r.bottom - r.top < 240) return TRUE;
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    if (pid && pid_in_dir(pid, f->dir, f->dl)) { f->pid = pid; return FALSE; }
    return TRUE;
}
/* "visible" windows Windows has hidden from the screen (cloaked: other virtual desktops, some games' spare
   windows, suspended apps) don't count: lining things up with one of those put black over the real game */
static BOOL win_cloaked(HWND h) {
    DWORD c = 0;
    return SUCCEEDED(DwmGetWindowAttribute(h, 14 /* DWMWA_CLOAKED */, &c, sizeof c)) && c != 0;
}
typedef struct { const wchar_t *dir; size_t dl; HWND best; LONG area; HWND lowest; DWORD okPid[8]; int nOk; DWORD noPid[32]; int nNo; } WinBig;
static BOOL big_pid_ok(WinBig *f, DWORD pid) {      /* remembers answers during one pass: one process check per program */
    for (int i = 0; i < f->nOk; i++) if (f->okPid[i] == pid) return TRUE;
    for (int i = 0; i < f->nNo; i++) if (f->noPid[i] == pid) return FALSE;
    BOOL in = pid_in_dir(pid, f->dir, f->dl);
    if (in) { if (f->nOk < 8) f->okPid[f->nOk++] = pid; } else if (f->nNo < 32) f->noPid[f->nNo++] = pid;
    return in;
}
static BOOL CALLBACK big_win_cb(HWND h, LPARAM lp) {
    WinBig *f = (WinBig *)lp;
    if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
    RECT r; if (!GetWindowRect(h, &r) || r.right - r.left < 160 || r.bottom - r.top < 100) return TRUE;
    if (win_cloaked(h)) return TRUE;
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    if (!pid || !big_pid_ok(f, pid)) return TRUE;
    LONG a = (r.right - r.left) * (r.bottom - r.top);
    if (a > f->area) { f->best = h; f->area = a; }
    f->lowest = h;                       /* windows come top to bottom: the last one is the game's lowest */
    return TRUE;
}
/* biggest + lowest-on-screen window of the game in one pass */
HWND library_game_windows(const wchar_t *dir, HWND *lowest) {
    if (lowest) *lowest = NULL;
    if (!dir || !dir[0]) return NULL;
    WinBig f; ZeroMemory(&f, sizeof f); f.dir = dir; f.dl = wcslen(dir);
    EnumWindows(big_win_cb, (LPARAM)&f);
    if (lowest) *lowest = f.lowest;
    return f.best;
}
/* the game's biggest visible window right now (its loading splash, or the game itself) */
HWND library_game_window(const wchar_t *dir) {
    if (!dir || !dir[0]) return NULL;
    return library_game_windows(dir, NULL);
}

/* PID of a process from `dir` that has a real, visible window (i.e. the game is on screen) */
DWORD library_find_window(const wchar_t *dir) {
    if (!dir || !dir[0]) return 0;
    WinFind f = { dir, wcslen(dir), 0 };
    EnumWindows(find_win_cb, (LPARAM)&f);
    return f.pid;
}

/* ------------------------------------------------------------------ */
/*  Steam achievements, read from Steam's own cache on this PC         */
/* ------------------------------------------------------------------ */
/* Steam keeps, for every game played on this PC, the achievement list (Steam\appcache\stats\
   UserGameStatsSchema_<appid>.bin) and your progress (UserGameStats_<account>_<appid>.bin), both binary
   KeyValues. Read straight from there: no sign-in, no API key, works offline. Icons come from Steam's CDN once
   and are kept in WinPlay's art folder. */
typedef struct BKV { char *key; int type; char *str; long long num; struct BKV *child, *next; } BKV;
static void bkv_free(BKV *n) { while (n) { BKV *nx = n->next; bkv_free(n->child); free(n->key); free(n->str); free(n); n = nx; } }
static BKV *bkv_parse(const unsigned char **p, const unsigned char *end, int depth) {
    BKV *head = NULL, **tail = &head;
    while (*p < end) {
        int t = *(*p)++;
        if (t == 8 || t == 11) break;                                  /* end of this section */
        const unsigned char *k = *p; while (*p < end && **p) (*p)++; if (*p >= end) break;
        BKV *n = (BKV *)calloc(1, sizeof *n); if (!n) break;
        n->type = t; n->key = _strdup((const char *)k); (*p)++;
        if (t == 0) { if (depth < 24) n->child = bkv_parse(p, end, depth + 1); }
        else if (t == 1) { const unsigned char *s = *p; while (*p < end && **p) (*p)++; if (*p >= end) { free(n->key); free(n); break; } n->str = _strdup((const char *)s); (*p)++; }
        else if (t == 2 || t == 4 || t == 6) { if (end - *p < 4) { free(n->key); free(n); break; } int v; memcpy(&v, *p, 4); n->num = v; *p += 4; }
        else if (t == 3) { if (end - *p < 4) { free(n->key); free(n); break; } float f; memcpy(&f, *p, 4); n->num = (long long)f; *p += 4; }
        else if (t == 7 || t == 10) { if (end - *p < 8) { free(n->key); free(n); break; } long long v; memcpy(&v, *p, 8); n->num = v; *p += 8; }
        else { free(n->key); free(n); break; }                         /* a type we don't know: stop safely */
        *tail = n; tail = &n->next;
    }
    return head;
}
static BKV *bkv_load(const wchar_t *path, FILETIME *mt) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return NULL;
    if (mt) GetFileTime(f, NULL, NULL, mt);
    DWORD sz = GetFileSize(f, NULL), rd = 0; if (sz == INVALID_FILE_SIZE || sz > 32 * 1024 * 1024) { CloseHandle(f); return NULL; }
    unsigned char *buf = (unsigned char *)malloc(sz + 1); if (!buf) { CloseHandle(f); return NULL; }
    BOOL ok = ReadFile(f, buf, sz, &rd, NULL); CloseHandle(f);
    BKV *root = NULL; if (ok && rd == sz) { const unsigned char *p = buf; root = bkv_parse(&p, buf + sz, 0); }
    free(buf); return root;
}
static BKV *bkv_get(BKV *n, const char *key) { for (BKV *c = n ? n->child : NULL; c; c = c->next) if (!_stricmp(c->key, key)) return c; return NULL; }
static const char *bkv_text(BKV *n) {           /* a string, or a { english = ... } section */
    if (!n) return "";
    if (n->type == 1) return n->str ? n->str : "";
    if (n->type == 0) { BKV *e = bkv_get(n, "english"); if (e && e->type == 1) return e->str; for (BKV *c = n->child; c; c = c->next) if (c->type == 1 && _stricmp(c->key, "token")) return c->str; }
    return "";
}
static long long bkv_num(BKV *n) { return !n ? 0 : n->type == 1 ? _atoi64(n->str ? n->str : "0") : n->num; }

typedef struct { char name[128], desc[256], icon[128], iconGray[128]; int stat, bit, hidden; int unlocked; long long when; } SAch;
typedef struct { int appid; FILETIME ts, tu; ULONGLONG checked; int n, got; SAch *a; BOOL iconsQueued; } SAchCache;
static SAchCache g_ach[64]; static int g_nAch; static CRITICAL_SECTION g_achCs; static BOOL g_achCsInit;

static BOOL ach_stats_file(const wchar_t *stats, int appid, wchar_t *out) {   /* newest UserGameStats_<account>_<appid>.bin */
    wchar_t pat[MAX_PATH]; swprintf(pat, MAX_PATH, L"%ls\\UserGameStats_*_%d.bin", stats, appid);
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(pat, &fd); if (h == INVALID_HANDLE_VALUE) return FALSE;
    FILETIME best = { 0 }; BOOL found = FALSE;
    do {
        const wchar_t *u = wcsrchr(fd.cFileName, L'_'); if (!u || _wtoi(u + 1) != appid) continue;   /* (the * can swallow digits) */
        if (!found || CompareFileTime(&fd.ftLastWriteTime, &best) > 0) { best = fd.ftLastWriteTime; swprintf(out, MAX_PATH, L"%ls\\%ls", stats, fd.cFileName); found = TRUE; }
    } while (FindNextFileW(h, &fd));
    FindClose(h); return found;
}
static void ach_collect_progress(BKV *n, SAch *a, int na) {   /* every { <stat> = { data, AchievementTimes } } anywhere in the file */
    for (BKV *c = n; c; c = c->next) {
        if (c->type == 0) {
            BKV *d = bkv_get(c, "data");
            if (d && c->key[0] >= '0' && c->key[0] <= '9') {
                int stat = atoi(c->key); long long bits = bkv_num(d); BKV *times = bkv_get(c, "AchievementTimes");
                for (int i = 0; i < na; i++) if (a[i].stat == stat && a[i].bit >= 0 && a[i].bit < 32 && ((bits >> a[i].bit) & 1)) {
                    a[i].unlocked = 1; char bk[16]; snprintf(bk, sizeof bk, "%d", a[i].bit);
                    a[i].when = times ? bkv_num(bkv_get(times, bk)) : 0;
                }
            }
            ach_collect_progress(c->child, a, na);
        }
    }
}
static void ach_icon_path(int appid, const char *icon, wchar_t *out) {
    wchar_t wi[128]; MultiByteToWideChar(CP_UTF8, 0, icon, -1, wi, 128);
    swprintf(out, MAX_PATH, L"%ls\\ach\\%d\\%ls", g_artDir, appid, wi);
}
typedef struct { int appid; int n; char icons[400][128]; } AchIconJob;
static DWORD WINAPI ach_icon_thread(LPVOID u) {
    AchIconJob *j = (AchIconJob *)u;
    wchar_t dir[MAX_PATH]; swprintf(dir, MAX_PATH, L"%ls\\ach", g_artDir); CreateDirectoryW(dir, NULL);
    swprintf(dir, MAX_PATH, L"%ls\\ach\\%d", g_artDir, j->appid); CreateDirectoryW(dir, NULL);
    for (int i = 0; i < j->n; i++) {
        wchar_t path[MAX_PATH]; ach_icon_path(j->appid, j->icons[i], path);
        if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) continue;
        wchar_t url[512], wi[128]; MultiByteToWideChar(CP_UTF8, 0, j->icons[i], -1, wi, 128);
        swprintf(url, 512, L"https://cdn.cloudflare.steamstatic.com/steamcommunity/public/images/apps/%d/%ls", j->appid, wi);
        DWORD len = 0; char *data = http_get(url, NULL, &len);
        if (data && len > 100) {
            wchar_t tmp[MAX_PATH]; swprintf(tmp, MAX_PATH, L"%ls.part", path);
            HANDLE f = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
            if (f != INVALID_HANDLE_VALUE) { DWORD wr = 0; WriteFile(f, data, len, &wr, NULL); CloseHandle(f); MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING); }
        }
        free(data);
    }
    free(j); return 0;
}
static int ach_cmp(const void *x, const void *y) {           /* unlocked first (newest first), then the rest in Steam's order */
    const SAch *a = (const SAch *)x, *b = (const SAch *)y;
    if (a->unlocked != b->unlocked) return b->unlocked - a->unlocked;
    if (a->unlocked && a->when != b->when) return a->when > b->when ? -1 : 1;
    return 0;
}
static SAchCache *ach_load(int appid) {
    SAchCache *c = NULL;
    for (int i = 0; i < g_nAch; i++) if (g_ach[i].appid == appid) { c = &g_ach[i]; break; }
    ULONGLONG now = GetTickCount64();
    if (c && now - c->checked < 15000) return c;                     /* re-read at most every 15 s */
    wchar_t sd[MAX_PATH], stats[MAX_PATH], sf[MAX_PATH], uf[MAX_PATH];
    if (!steam_dir(sd)) return c;
    swprintf(stats, MAX_PATH, L"%ls\\appcache\\stats", sd);
    swprintf(sf, MAX_PATH, L"%ls\\UserGameStatsSchema_%d.bin", stats, appid);
    WIN32_FILE_ATTRIBUTE_DATA fa, fu; BOOL hs = GetFileAttributesExW(sf, GetFileExInfoStandard, &fa), hu = ach_stats_file(stats, appid, uf) && GetFileAttributesExW(uf, GetFileExInfoStandard, &fu);
    if (!c) { if (g_nAch >= 64) { free(g_ach[0].a); memmove(g_ach, g_ach + 1, sizeof g_ach[0] * 63); g_nAch = 63; } c = &g_ach[g_nAch++]; memset(c, 0, sizeof *c); c->appid = appid; }
    c->checked = now;
    if (!hs) { c->n = 0; c->got = 0; return c; }
    if (c->a && !CompareFileTime(&fa.ftLastWriteTime, &c->ts) && (!hu || !CompareFileTime(&fu.ftLastWriteTime, &c->tu))) return c;   /* unchanged */
    BKV *schema = bkv_load(sf, NULL);
    int cap = 0, n = 0; SAch *a = NULL;
    BKV *st = NULL;
    for (BKV *r = schema; r && !st; r = r->next) st = bkv_get(r, "stats");
    for (BKV *s = st ? st->child : NULL; s; s = s->next) {
        BKV *bits = bkv_get(s, "bits"); if (!bits) continue;          /* only achievement blocks have bits */
        int stat = bkv_get(s, "id") ? (int)bkv_num(bkv_get(s, "id")) : atoi(s->key);
        for (BKV *b = bits->child; b; b = b->next) {
            if (n >= cap) { cap = cap ? cap * 2 : 64; SAch *na = (SAch *)realloc(a, sizeof *a * cap); if (!na) break; a = na; }
            SAch *x = &a[n]; memset(x, 0, sizeof *x);
            x->stat = stat; x->bit = bkv_get(b, "bit") ? (int)bkv_num(bkv_get(b, "bit")) : atoi(b->key);
            BKV *d = bkv_get(b, "display");
            snprintf(x->name, sizeof x->name, "%s", bkv_text(bkv_get(d, "name")));
            if (!x->name[0]) snprintf(x->name, sizeof x->name, "%s", bkv_text(bkv_get(b, "name")));
            snprintf(x->desc, sizeof x->desc, "%s", bkv_text(bkv_get(d, "desc")));
            x->hidden = (int)bkv_num(bkv_get(d, "hidden"));
            snprintf(x->icon, sizeof x->icon, "%s", bkv_text(bkv_get(d, "icon")));
            snprintf(x->iconGray, sizeof x->iconGray, "%s", bkv_text(bkv_get(d, "icon_gray")));
            n++;
        }
    }
    bkv_free(schema);
    if (hu) { BKV *u = bkv_load(uf, NULL); ach_collect_progress(u, a, n); bkv_free(u); }
    if (n) qsort(a, (size_t)n, sizeof *a, ach_cmp);
    int got = 0; for (int i = 0; i < n; i++) got += a[i].unlocked;
    free(c->a); c->a = a; c->n = n; c->got = got; c->ts = fa.ftLastWriteTime; if (hu) c->tu = fu.ftLastWriteTime;
    { static int logged[32], nl; BOOL seen = FALSE; for (int i = 0; i < nl; i++) if (logged[i] == appid) seen = TRUE;
      if (!seen && nl < 32) { logged[nl++] = appid; char m[160]; snprintf(m, sizeof m, "achievements: app %d: %d of %d unlocked (progress file %s)\n", appid, got, n, hu ? "found" : "missing"); OutputDebugStringA(m); } }
    if (n && !c->iconsQueued) {                                       /* fetch the icons once */
        c->iconsQueued = TRUE;
        AchIconJob *j = (AchIconJob *)calloc(1, sizeof *j);
        if (j) { j->appid = appid; for (int i = 0; i < n && j->n < 400; i++) { if (a[i].icon[0]) strcpy(j->icons[j->n++], a[i].icon); if (a[i].iconGray[0] && j->n < 400) strcpy(j->icons[j->n++], a[i].iconGray); }
                 HANDLE th = CreateThread(NULL, 0, ach_icon_thread, j, 0, NULL); if (th) CloseHandle(th); else free(j); }
    }
    return c;
}
int library_achievements(int i, LAch *out, int max, int *unlocked) {
    HostGame *g = library_get(i); if (unlocked) *unlocked = 0;
    if (!g) return 0;
    if (!g->steamAppId && !strcmp(g->g.source, "Epic")) {       /* Epic: by the game's namespace (in its launch link) */
        char tmp[1100], ns[64] = ""; WideCharToMultiByte(CP_UTF8, 0, g->launch, -1, tmp, sizeof tmp, NULL, NULL);
        const char *a = strstr(tmp, "apps/"); if (a) { a += 5; const char *e = strstr(a, "%3A"); if (e && e - a < 63) { memcpy(ns, a, (size_t)(e - a)); ns[e - a] = 0; } }
        return ns[0] ? acct_achievements(ACCT_EPIC, ns, g->g.name, out, max, unlocked) : 0;
    }
    if (!g->steamAppId && !strcmp(g->g.source, "Xbox"))          /* Xbox: by store product id, or name */
        return acct_achievements(ACCT_XBOX, g->storeId, g->g.name, out, max, unlocked);
    if (!g->steamAppId) return 0;
    if (!g_achCsInit) { InitializeCriticalSection(&g_achCs); g_achCsInit = TRUE; }
    EnterCriticalSection(&g_achCs);
    SAchCache *c = ach_load(g->steamAppId);
    int n = c ? c->n : 0;
    if (unlocked) *unlocked = c ? c->got : 0;
    for (int k = 0; out && c && k < n && k < max; k++) {
        SAch *a = &c->a[k]; LAch *o = &out[k];
        snprintf(o->name, sizeof o->name, "%s", a->name);
        snprintf(o->desc, sizeof o->desc, "%s", a->desc);
        o->unlocked = a->unlocked != 0; o->hidden = a->hidden != 0; o->when = a->when;
        const char *ic = (!a->unlocked && a->iconGray[0]) ? a->iconGray : a->icon;
        o->icon[0] = 0;
        if (ic[0]) { wchar_t p[MAX_PATH]; ach_icon_path(g->steamAppId, ic, p);
            if (GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES) WideCharToMultiByte(CP_UTF8, 0, p, -1, o->icon, sizeof o->icon, NULL, NULL); }
    }
    LeaveCriticalSection(&g_achCs);
    return n;
}
