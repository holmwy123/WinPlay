/* update.c - checks GitHub for a newer WinPlay and downloads it (see update.h) */
#include "update.h"
#include "version.h"
#include <winhttp.h>
#include <wincrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define RELEASE_API L"https://api.github.com/repos/holmwy123/winplay/releases/latest"

static wchar_t g_exe[MAX_PATH];
static HANDLE g_ev;
static volatile LONG g_enabled, g_manual, g_msgReady;
static CRITICAL_SECTION g_cs;
static wchar_t g_msgT[96], g_msgS[160];
static wchar_t g_pendVer[32];
static volatile LONG g_pend;
#define CHECK_EVERY_MS (6u * 3600 * 1000)      /* the same rhythm as ArmPlay: at start-up, then every 6 hours while it is open */

BOOL update_pending(wchar_t *ver, int cap) {
    if (!g_pend) return FALSE;
    if (ver && cap > 0) { EnterCriticalSection(&g_cs); wcsncpy(ver, g_pendVer, cap - 1); ver[cap - 1] = 0; LeaveCriticalSection(&g_cs); }
    return TRUE;
}

static void say(const wchar_t *t, const wchar_t *s) {
    EnterCriticalSection(&g_cs);
    wcsncpy(g_msgT, t, 95); g_msgT[95] = 0;
    wcsncpy(g_msgS, s ? s : L"", 159); g_msgS[159] = 0;
    g_msgReady = 1;
    LeaveCriticalSection(&g_cs);
}

BOOL update_take_message(wchar_t *title, int tn, wchar_t *sub, int sn) {
    if (!g_msgReady) return FALSE;
    EnterCriticalSection(&g_cs);
    wcsncpy(title, g_msgT, tn - 1); title[tn - 1] = 0;
    wcsncpy(sub, g_msgS, sn - 1); sub[sn - 1] = 0;
    g_msgReady = 0;
    LeaveCriticalSection(&g_cs);
    return TRUE;
}

/* ---- download (WinHTTP follows GitHub's redirect to the file itself) ---- */
static char *fetch(const wchar_t *url, const wchar_t *headers, DWORD maxBytes, DWORD *outLen) {
    char *buf = NULL; DWORD len = 0, cap = 0;
    HINTERNET ses = WinHttpOpen(L"WinPlay-updater/" WINPLAY_VERSION_W, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) return NULL;
    WinHttpSetTimeouts(ses, 8000, 8000, 15000, 60000);
    URL_COMPONENTS uc; ZeroMemory(&uc, sizeof uc); uc.dwStructSize = sizeof uc;
    wchar_t host[256], path[2048], extra[1024];
    uc.lpszHostName = host; uc.dwHostNameLength = 256; uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 1024;
    HINTERNET con = NULL, req = NULL;
    if (WinHttpCrackUrl(url, 0, 0, &uc) && uc.nScheme == INTERNET_SCHEME_HTTPS) {      /* never plain http */
        wchar_t full[3072]; swprintf(full, 3072, L"%ls%ls", path, extra);
        con = WinHttpConnect(ses, host, uc.nPort, 0);
        if (con) req = WinHttpOpenRequest(con, L"GET", full, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    }
    if (req && WinHttpSendRequest(req, headers ? headers : WINHTTP_NO_ADDITIONAL_HEADERS, headers ? (DWORD)-1L : 0, NULL, 0, 0, 0) &&
        WinHttpReceiveResponse(req, NULL)) {
        DWORD status = 0, ss = sizeof status;
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &ss, NULL);
        if (status == 200) {
            for (;;) {
                DWORD avail = 0; if (!WinHttpQueryDataAvailable(req, &avail) || !avail) break;
                if (len + avail + 1 > cap) {
                    cap = (len + avail + 1) * 2;
                    if (cap > maxBytes + 65536) { free(buf); buf = NULL; len = 0; break; }
                    char *nb = (char *)realloc(buf, cap); if (!nb) { free(buf); buf = NULL; len = 0; break; } buf = nb;
                }
                DWORD rd = 0; if (!WinHttpReadData(req, buf + len, avail, &rd) || !rd) break;
                len += rd;
                if (len > maxBytes) { free(buf); buf = NULL; len = 0; break; }
            }
            if (buf) buf[len] = 0;
        }
    }
    if (req) WinHttpCloseHandle(req);
    if (con) WinHttpCloseHandle(con);
    WinHttpCloseHandle(ses);
    if (buf && !len) { free(buf); buf = NULL; }
    if (outLen) *outLen = len;
    return buf;
}

/* ---- tiny JSON reading: the string after "key": ---- */
static BOOL json_str(const char *from, const char *key, char *out, size_t cap) {
    char k[64]; snprintf(k, sizeof k, "\"%s\"", key);
    const char *p = strstr(from, k); if (!p) return FALSE;
    p += strlen(k);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return FALSE; p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '"') return FALSE; p++;
    size_t n = 0; while (*p && *p != '"' && n + 1 < cap) out[n++] = *p++;
    out[n] = 0;
    return *p == '"';
}

static BOOL parse_ver(const char *s, int v[3]) {
    if (*s == 'v' || *s == 'V') s++;
    v[0] = v[1] = v[2] = 0;
    return sscanf(s, "%d.%d.%d", &v[0], &v[1], &v[2]) >= 2;
}
static BOOL is_newer(const int a[3], int maj, int min, int pat) {
    if (a[0] != maj) return a[0] > maj;
    if (a[1] != min) return a[1] > min;
    return a[2] > pat;
}

static BOOL sha256_hex(const BYTE *b, DWORD n, char hex[65]) {
    HCRYPTPROV pr = 0; HCRYPTHASH h = 0; BYTE d[32]; DWORD dl = 32; BOOL ok = FALSE;
    if (CryptAcquireContextW(&pr, NULL, NULL, PROV_RSA_AES, CRYPT_VERIFYCONTEXT)) {
        if (CryptCreateHash(pr, CALG_SHA_256, 0, 0, &h)) {
            if (CryptHashData(h, b, n, 0) && CryptGetHashParam(h, HP_HASHVAL, d, &dl, 0) && dl == 32) {
                for (int i = 0; i < 32; i++) sprintf(hex + i * 2, "%02x", d[i]);
                hex[64] = 0; ok = TRUE;
            }
            CryptDestroyHash(h);
        }
        CryptReleaseContext(pr, 0);
    }
    return ok;
}

/* "...\WinPlay.exe" -> "...\WinPlay.update.exe" (the same name the swap code in padpilot.c watches for) */
static BOOL update_path(wchar_t *out) {
    wcscpy(out, g_exe);
    wchar_t *d = wcsrchr(out, L'.'); if (!d) return FALSE;
    wcscpy(d, L".update.exe");
    return TRUE;
}

static void check(BOOL manual) {
    DWORD n = 0;
    char *json = fetch(RELEASE_API, L"Accept: application/vnd.github+json\r\n", 1024 * 1024, &n);
    if (!json) { if (manual) say(L"Couldn't Check for Updates", L"Couldn't reach GitHub. Try again later"); return; }
    char tag[64]; int v[3];
    if (!json_str(json, "tag_name", tag, sizeof tag) || !parse_ver(tag, v)) {
        free(json); if (manual) say(L"Couldn't Check for Updates", L"No release found yet"); return;
    }
    if (!is_newer(v, WINPLAY_VER_MAJOR, WINPLAY_VER_MINOR, WINPLAY_VER_PATCH)) {
        free(json); if (manual) say(L"WinPlay Is Up to Date", L"You have " WINPLAY_VERSION_W); return;
    }
    wchar_t wtag[64]; { int i = 0; const char *t = (tag[0] == 'v' || tag[0] == 'V') ? tag + 1 : tag; while (t[i] && i < 60) { wtag[i] = (wchar_t)(unsigned char)t[i]; i++; } wtag[i] = 0; }

    EnterCriticalSection(&g_cs); wcsncpy(g_pendVer, wtag, 31); g_pendVer[31] = 0; LeaveCriticalSection(&g_cs); g_pend = 1;
    /* the WinPlay.exe attached to the release, and the SHA-256 GitHub recorded for it */
    char url[600] = "", digest[100] = "";
    const char *p = strstr(json, "\"assets\""); if (!p) p = json;
    for (;;) {
        const char *u = strstr(p, "\"browser_download_url\""); if (!u) break;
        char cand[600];
        if (json_str(u, "browser_download_url", cand, sizeof cand)) {
            size_t cl = strlen(cand);
            if (cl > 12 && !strcmp(cand + cl - 12, "/WinPlay.exe")) {
                strcpy(url, cand);
                const char *d = NULL, *q = p;
                while ((q = strstr(q, "\"digest\"")) != NULL && q < u) { d = q; q++; }
                if (d) json_str(d, "digest", digest, sizeof digest);
                break;
            }
        }
        p = u + 20;
    }
    free(json);

    wchar_t upd[MAX_PATH];
    if (!update_path(upd)) return;
    if (GetFileAttributesW(upd) != INVALID_FILE_ATTRIBUTES) {          /* one is already waiting to go in */
        if (manual) say(L"WinPlay Update Ready", L"Switches over when you're not in a game");
        return;
    }
    if (!url[0]) { if (manual) { wchar_t s[96]; swprintf(s, 96, L"%ls is on the Releases page", wtag); say(L"WinPlay Update Available", s); } return; }
    if (strncmp(digest, "sha256:", 7) != 0 || strlen(digest) != 7 + 64) {
        /* no checksum to check the download against: don't swap in anything unchecked, just say */
        wchar_t s[96]; swprintf(s, 96, L"%ls is on the Releases page", wtag);
        say(L"WinPlay Update Available", s); return;
    }
    wchar_t wurl[640]; { int i2 = 0; while (url[i2] && i2 < 630) { wurl[i2] = (wchar_t)(unsigned char)url[i2]; i2++; } wurl[i2] = 0; }
    DWORD len = 0;
    char *exe = fetch(wurl, L"Accept: application/octet-stream\r\n", 32u * 1024 * 1024, &len);
    if (!exe) { if (manual) say(L"Couldn't Download the Update", L"Try again later"); return; }
    char hex[65];
    BOOL ok = len > 300000 && (unsigned char)exe[0] == 'M' && (unsigned char)exe[1] == 'Z' &&      /* a real program... */
              sha256_hex((const BYTE *)exe, len, hex) && _stricmp(hex, digest + 7) == 0;            /* ...exactly what GitHub lists */
    if (ok) {
        wchar_t part[MAX_PATH + 8]; swprintf(part, MAX_PATH + 8, L"%ls.part", upd);
        HANDLE h = CreateFileW(part, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        ok = FALSE;
        if (h != INVALID_HANDLE_VALUE) {
            DWORD w = 0; BOOL wr = WriteFile(h, exe, len, &w, NULL) && w == len;
            CloseHandle(h);
            if (wr) ok = MoveFileExW(part, upd, MOVEFILE_REPLACE_EXISTING); else DeleteFileW(part);
        }
    }
    free(exe);
    if (!ok) { if (manual) say(L"Couldn't Download the Update", L"The file didn't check out"); return; }
    { wchar_t s2[96]; swprintf(s2, 96, L"%ls switches in when you're not in a game", wtag); say(L"WinPlay Update Ready", s2); }
}

static DWORD WINAPI worker(LPVOID arg) {
    (void)arg;
    DWORD wait = 25000;                                  /* first look shortly after WinPlay starts */
    for (;;) {
        DWORD r = WaitForSingleObject(g_ev, wait);
        BOOL manual = InterlockedExchange(&g_manual, 0) != 0;
        if (r == WAIT_TIMEOUT && !g_enabled) { wait = CHECK_EVERY_MS; continue; }
        check(manual);
        wait = CHECK_EVERY_MS;
    }
    return 0;
}

void update_init(const wchar_t *exePath, BOOL enabled) {
    if (g_ev) { update_set_enabled(enabled); return; }
    InitializeCriticalSection(&g_cs);
    wcsncpy(g_exe, exePath, MAX_PATH - 1);
    g_enabled = enabled ? 1 : 0;
    g_ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    HANDLE t = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    if (t) CloseHandle(t);
}
void update_set_enabled(BOOL enabled) { g_enabled = enabled ? 1 : 0; }
void update_check_now(void) { if (!g_ev) return; g_manual = 1; SetEvent(g_ev); }
