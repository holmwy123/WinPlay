/* Epic Games and Xbox accounts for WinPlay.

   Sign-in is the "enter a code on your phone" kind, the same as on a console:
     Epic: epicgames.com/activate (Epic's device sign-in, then traded for a normal Epic launcher login, the way
           Legendary / Heroic do it), Xbox: microsoft.com/link (Microsoft's device sign-in).
   The logins are kept encrypted for this Windows account (DPAPI) in %LOCALAPPDATA%\WinPlay\accounts.dat and
   refreshed quietly; WinPlay never sees or stores a password. A log without any tokens goes to
   accounts-log.txt next to WinPlay.exe. */
#include <windows.h>
#include <winhttp.h>
#include <wincrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ctype.h>
#include <stdarg.h>
#include "accounts.h"
#include "library.h"

/* ------------------------------------------------------------------ */
/*  small helpers                                                      */
/* ------------------------------------------------------------------ */
static CRITICAL_SECTION cs; static BOOL csInit;
static wchar_t g_dir[MAX_PATH], g_logPath[MAX_PATH];
static void alog(const char *fmt, ...) {
    if (!g_logPath[0]) return;
    char line[1200]; SYSTEMTIME st; GetLocalTime(&st);
    int n = snprintf(line, sizeof line, "%02d/%02d %02d:%02d:%02d ", st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    va_list ap; va_start(ap, fmt); n += vsnprintf(line + n, sizeof line - n - 3, fmt, ap); va_end(ap);
    if (n > (int)sizeof line - 3) n = (int)sizeof line - 3;
    line[n++] = '\r'; line[n++] = '\n';
    HANDLE f = CreateFileW(g_logPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER sz; if (GetFileSizeEx(f, &sz) && sz.QuadPart > 2 * 1024 * 1024) { CloseHandle(f); DeleteFileW(g_logPath); return; }
    DWORD w; WriteFile(f, line, (DWORD)n, &w, NULL); CloseHandle(f);
}
static void cpy(char *d, const char *s, size_t cap) { if (!cap) return; size_t n = s ? strlen(s) : 0; if (n >= cap) n = cap - 1; if (n) memcpy(d, s, n); d[n] = 0; }
static void url_enc(const char *s, char *out, size_t cap) {
    size_t n = 0; static const char hx[] = "0123456789ABCDEF";
    for (; *s && n + 4 < cap; s++) {
        unsigned char c = (unsigned char)*s;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') out[n++] = (char)c;
        else { out[n++] = '%'; out[n++] = hx[c >> 4]; out[n++] = hx[c & 15]; }
    }
    out[n] = 0;
}
static long long iso_time(const char *s) {      /* "2024-05-01T12:34:56.789Z" -> unix time */
    if (!s || strlen(s) < 19) return 0;
    struct tm t; memset(&t, 0, sizeof t);
    if (sscanf(s, "%d-%d-%dT%d:%d:%d", &t.tm_year, &t.tm_mon, &t.tm_mday, &t.tm_hour, &t.tm_min, &t.tm_sec) != 6) return 0;
    t.tm_year -= 1900; t.tm_mon -= 1;
    long long v = (long long)_mkgmtime(&t);
    return v > 0 && t.tm_year > 80 ? v : 0;     /* (Xbox uses 0001-01-01 for "never") */
}

/* ------------------------------------------------------------------ */
/*  JSON (just enough)                                                 */
/* ------------------------------------------------------------------ */
typedef struct J { int t; char *k, *s; double n; struct J *c, *nx; } J;   /* t: 0 null 1 bool 2 num 3 str 4 arr 5 obj */
static void j_free(J *j) { while (j) { J *nx = j->nx; j_free(j->c); free(j->k); free(j->s); free(j); j = nx; } }
static void j_ws(const char **p) { while (**p == ' ' || **p == '\t' || **p == '\r' || **p == '\n') (*p)++; }
static char *j_string(const char **p) {
    if (**p != '"') return NULL; (*p)++;
    size_t cap = 64, n = 0; char *o = (char *)malloc(cap); if (!o) return NULL;
    while (**p && **p != '"') {
        if (n + 8 > cap) { cap *= 2; char *no = (char *)realloc(o, cap); if (!no) { free(o); return NULL; } o = no; }
        char c = *(*p)++;
        if (c != '\\') { o[n++] = c; continue; }
        c = *(*p)++;
        switch (c) {
        case 'n': o[n++] = '\n'; break; case 't': o[n++] = '\t'; break; case 'r': break; case 'b': case 'f': break;
        case 'u': {
            unsigned cp = 0; for (int i = 0; i < 4 && **p; i++) { char h = *(*p)++; cp = cp * 16 + (h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : 0); }
            if (cp >= 0xD800 && cp < 0xDC00 && (*p)[0] == '\\' && (*p)[1] == 'u') {
                unsigned lo = 0; *p += 2; for (int i = 0; i < 4 && **p; i++) { char h = *(*p)++; lo = lo * 16 + (h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : 0); }
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            }
            if (cp < 0x80) o[n++] = (char)cp;
            else if (cp < 0x800) { o[n++] = (char)(0xC0 | (cp >> 6)); o[n++] = (char)(0x80 | (cp & 63)); }
            else if (cp < 0x10000) { o[n++] = (char)(0xE0 | (cp >> 12)); o[n++] = (char)(0x80 | ((cp >> 6) & 63)); o[n++] = (char)(0x80 | (cp & 63)); }
            else { o[n++] = (char)(0xF0 | (cp >> 18)); o[n++] = (char)(0x80 | ((cp >> 12) & 63)); o[n++] = (char)(0x80 | ((cp >> 6) & 63)); o[n++] = (char)(0x80 | (cp & 63)); }
            break; }
        default: if (c) o[n++] = c; else (*p)--; break;
        }
    }
    if (**p == '"') (*p)++;
    o[n] = 0; return o;
}
static J *j_value(const char **p, int depth) {
    j_ws(p); if (depth > 40) return NULL;
    J *j = (J *)calloc(1, sizeof *j); if (!j) return NULL;
    char c = **p;
    if (c == '{' || c == '[') {
        j->t = c == '{' ? 5 : 4; (*p)++; J **tail = &j->c;
        for (;;) {
            j_ws(p); if (**p == (c == '{' ? '}' : ']')) { (*p)++; break; }
            if (!**p) break;
            char *key = NULL;
            if (c == '{') { key = j_string(p); j_ws(p); if (**p == ':') (*p)++; }
            J *v = j_value(p, depth + 1); if (!v) { free(key); break; }
            v->k = key; *tail = v; tail = &v->nx;
            j_ws(p); if (**p == ',') (*p)++;
        }
    } else if (c == '"') { j->t = 3; j->s = j_string(p); }
    else if (c == 't' || c == 'f') { j->t = 1; j->n = c == 't'; *p += c == 't' ? 4 : 5; }
    else if (c == 'n') { j->t = 0; *p += 4; }
    else { j->t = 2; char *e; j->n = strtod(*p, &e); if (e == *p) { free(j); return NULL; } *p = e; }
    return j;
}
static J *j_parse(const char *s) { if (!s) return NULL; const char *p = s; return j_value(&p, 0); }
static J *jg(J *o, const char *k) { if (!o || o->t != 5) return NULL; for (J *c = o->c; c; c = c->nx) if (c->k && !strcmp(c->k, k)) return c; return NULL; }
static const char *js(J *o, const char *k) { J *v = jg(o, k); return v && v->t == 3 && v->s ? v->s : ""; }
static double jn(J *o, const char *k) { J *v = jg(o, k); return !v ? 0 : v->t == 2 || v->t == 1 ? v->n : v->t == 3 && v->s ? atof(v->s) : 0; }
static BOOL jb(J *o, const char *k) { J *v = jg(o, k); return v && ((v->t == 1 && v->n) || (v->t == 3 && v->s && !_stricmp(v->s, "true"))); }
static J *jpath(J *o, const char *a, const char *b, const char *c) { J *x = jg(o, a); if (b) x = jg(x, b); if (c) x = jg(x, c); return x; }

/* ------------------------------------------------------------------ */
/*  HTTP                                                               */
/* ------------------------------------------------------------------ */
static HINTERNET g_ses;
/* method "GET"/"POST"; headers: "Name: value\r\n..." (UTF-8); body may be NULL. Returns the response (malloc'd) or NULL. */
static char *http(const char *method, const char *url, const char *headers, const char *body, int *status) {
    if (status) *status = 0;
    if (!g_ses) { g_ses = WinHttpOpen(L"WinPlay/2.36", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
                  if (!g_ses) g_ses = WinHttpOpen(L"WinPlay/2.36", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
                  if (!g_ses) return NULL; WinHttpSetTimeouts(g_ses, 8000, 8000, 15000, 20000); }
    wchar_t wurl[4096]; MultiByteToWideChar(CP_UTF8, 0, url, -1, wurl, 4096);
    URL_COMPONENTS uc; ZeroMemory(&uc, sizeof uc); uc.dwStructSize = sizeof uc;
    wchar_t host[256], path[4096]; uc.lpszHostName = host; uc.dwHostNameLength = 256; uc.lpszUrlPath = path; uc.dwUrlPathLength = 4096;
    if (!WinHttpCrackUrl(wurl, 0, 0, &uc)) return NULL;
    HINTERNET con = WinHttpConnect(g_ses, host, uc.nPort, 0); if (!con) return NULL;
    wchar_t wm[8]; MultiByteToWideChar(CP_UTF8, 0, method, -1, wm, 8);
    HINTERNET req = WinHttpOpenRequest(con, wm, path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    char *buf = NULL; DWORD len = 0, cap = 0;
    if (req) {
        static wchar_t wh[8192]; wh[0] = 0;
        if (headers) MultiByteToWideChar(CP_UTF8, 0, headers, -1, wh, 8192);
        DWORD blen = body ? (DWORD)strlen(body) : 0;
        if (WinHttpSendRequest(req, wh[0] ? wh : WINHTTP_NO_ADDITIONAL_HEADERS, wh[0] ? (DWORD)-1L : 0, (LPVOID)body, blen, blen, 0) && WinHttpReceiveResponse(req, NULL)) {
            DWORD st = 0, ss = sizeof st;
            WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &st, &ss, NULL);
            if (status) *status = (int)st;
            for (;;) {
                DWORD avail = 0; if (!WinHttpQueryDataAvailable(req, &avail) || !avail) break;
                if (len + avail + 1 > cap) { cap = (len + avail + 1) * 2; if (cap > 32 * 1024 * 1024) break; char *nb = (char *)realloc(buf, cap); if (!nb) break; buf = nb; }
                DWORD rd = 0; if (!WinHttpReadData(req, buf + len, avail, &rd) || !rd) break;
                len += rd;
            }
            if (buf) buf[len] = 0;
        }
        WinHttpCloseHandle(req);
    }
    WinHttpCloseHandle(con);
    return buf;
}
static BOOL http_file(const char *url, const wchar_t *path) {
    int st = 0; char *b = NULL; DWORD n = 0;
    {   /* binary-safe copy of http() */
        wchar_t wurl[2048]; MultiByteToWideChar(CP_UTF8, 0, url, -1, wurl, 2048);
        URL_COMPONENTS uc; ZeroMemory(&uc, sizeof uc); uc.dwStructSize = sizeof uc;
        wchar_t host[256], p[2048]; uc.lpszHostName = host; uc.dwHostNameLength = 256; uc.lpszUrlPath = p; uc.dwUrlPathLength = 2048;
        if (!g_ses || !WinHttpCrackUrl(wurl, 0, 0, &uc)) return FALSE;
        HINTERNET con = WinHttpConnect(g_ses, host, uc.nPort, 0); if (!con) return FALSE;
        HINTERNET req = WinHttpOpenRequest(con, L"GET", p, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
        DWORD cap = 0;
        if (req && WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, NULL, 0, 0, 0) && WinHttpReceiveResponse(req, NULL)) {
            DWORD s = 0, ss = sizeof s; WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &s, &ss, NULL); st = (int)s;
            for (;;) { DWORD a = 0; if (!WinHttpQueryDataAvailable(req, &a) || !a) break;
                if (n + a > cap) { cap = (n + a) * 2; if (cap > 8 * 1024 * 1024) break; char *nb = (char *)realloc(b, cap); if (!nb) break; b = nb; }
                DWORD rd = 0; if (!WinHttpReadData(req, b + n, a, &rd) || !rd) break; n += rd; }
        }
        if (req) WinHttpCloseHandle(req); WinHttpCloseHandle(con);
    }
    BOOL ok = FALSE;
    if (st == 200 && b && n > 64) {
        wchar_t tmp[MAX_PATH]; swprintf(tmp, MAX_PATH, L"%ls.part", path);
        HANDLE f = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (f != INVALID_HANDLE_VALUE) { DWORD w = 0; WriteFile(f, b, n, &w, NULL); CloseHandle(f); ok = w == n && MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING); }
    }
    free(b); return ok;
}

/* ------------------------------------------------------------------ */
/*  saved logins (DPAPI-encrypted)                                     */
/* ------------------------------------------------------------------ */
typedef struct {
    int state; char name[96], url[160], code[32], msg[160];
    char refresh[4096], access[8192], account[96];      /* Epic: account id; Xbox: xuid */
    double accessExp;                                     /* tick seconds */
    char device[1024]; int interval; double codeExp, nextPoll; char tmpTok[8192];
    double nextSync;
    char xsts[8192], uhs[64]; double xstsExp;             /* Xbox only */
} Acct;
static Acct A[ACCT_N];
static double now_s(void) { return GetTickCount64() / 1000.0; }
static void save_logins(void) {
    char plain[16384]; int n = snprintf(plain, sizeof plain, "epic_refresh=%s\nepic_account=%s\nepic_name=%s\nxbox_refresh=%s\nxbox_account=%s\nxbox_name=%s\n",
        A[0].state == ACCT_IN ? A[0].refresh : "", A[0].state == ACCT_IN ? A[0].account : "", A[0].state == ACCT_IN ? A[0].name : "",
        A[1].state == ACCT_IN ? A[1].refresh : "", A[1].state == ACCT_IN ? A[1].account : "", A[1].state == ACCT_IN ? A[1].name : "");
    DATA_BLOB in = { (DWORD)n, (BYTE *)plain }, out = { 0 };
    wchar_t p[MAX_PATH]; swprintf(p, MAX_PATH, L"%ls\\accounts.dat", g_dir);
    if (CryptProtectData(&in, L"WinPlay accounts", NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        HANDLE f = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_HIDDEN, NULL);
        if (f != INVALID_HANDLE_VALUE) { DWORD w; WriteFile(f, out.pbData, out.cbData, &w, NULL); CloseHandle(f); }
        LocalFree(out.pbData);
    }
    SecureZeroMemory(plain, sizeof plain);
}
static void kv_line(const char *txt, const char *key, char *out, size_t cap) {
    out[0] = 0; size_t kl = strlen(key);
    for (const char *p = txt; p && *p; ) {
        const char *e = strchr(p, '\n'); size_t L = e ? (size_t)(e - p) : strlen(p);
        if (L > kl && !strncmp(p, key, kl) && p[kl] == '=') { size_t v = L - kl - 1; if (v >= cap) v = cap - 1; memcpy(out, p + kl + 1, v); out[v] = 0; return; }
        p = e ? e + 1 : NULL;
    }
}
static void load_logins(void) {
    wchar_t p[MAX_PATH]; swprintf(p, MAX_PATH, L"%ls\\accounts.dat", g_dir);
    HANDLE f = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL); if (f == INVALID_HANDLE_VALUE) return;
    DWORD sz = GetFileSize(f, NULL), rd = 0; BYTE *b = sz && sz < 65536 ? (BYTE *)malloc(sz) : NULL;
    if (b) ReadFile(f, b, sz, &rd, NULL); CloseHandle(f);
    if (!b || rd != sz) { free(b); return; }
    DATA_BLOB in = { sz, b }, out = { 0 };
    if (CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        char *t = (char *)malloc(out.cbData + 1);
        if (t) {
            memcpy(t, out.pbData, out.cbData); t[out.cbData] = 0;
            static const char *pre[2] = { "epic", "xbox" };
            for (int i = 0; i < 2; i++) {
                char k[32];
                snprintf(k, sizeof k, "%s_refresh", pre[i]); kv_line(t, k, A[i].refresh, sizeof A[i].refresh);
                snprintf(k, sizeof k, "%s_account", pre[i]); kv_line(t, k, A[i].account, sizeof A[i].account);
                snprintf(k, sizeof k, "%s_name", pre[i]); kv_line(t, k, A[i].name, sizeof A[i].name);
                if (A[i].refresh[0]) A[i].state = ACCT_IN;
            }
            SecureZeroMemory(t, out.cbData); free(t);
        }
        SecureZeroMemory(out.pbData, out.cbData); LocalFree(out.pbData);
    }
    free(b);
}

/* ------------------------------------------------------------------ */
/*  Epic                                                               */
/* ------------------------------------------------------------------ */
#define EPIC_ACC   "https://account-public-service-prod.ol.epicgames.com/account/api/oauth"
#define EPIC_ACC3  "https://account-public-service-prod03.ol.epicgames.com/account/api/oauth"
/* the Epic launcher's own client (what Legendary / Heroic use), and the Switch client that may do device sign-in */
#define EPIC_LAUNCHER "Authorization: basic MzRhMDJjZjhmNDQxNGUyOWIxNTkyMTg3NmRhMzZmOWE6ZGFhZmJjY2M3Mzc3NDUwMzlkZmZlNTNkOTRmYzc2Y2Y=\r\n"
#define EPIC_SWITCH   "Authorization: basic OThmN2U0MmMyZTNhNGY4NmE3NGViNDNmYmI0MWVkMzk6MGEyNDQ5YTItMDAxYS00NTFlLWFmZWMtM2U4MTI5MDFjNGQ3\r\n"
#define FORM "Content-Type: application/x-www-form-urlencoded\r\n"
static void fail(int w, const char *msg) { EnterCriticalSection(&cs); A[w].state = ACCT_ERROR; cpy(A[w].msg, msg, sizeof A[w].msg); LeaveCriticalSection(&cs); }
static BOOL epic_take_token(J *t) {     /* a launcher token response */
    if (!t || !js(t, "access_token")[0]) return FALSE;
    EnterCriticalSection(&cs);
    cpy(A[0].access, js(t, "access_token"), sizeof A[0].access);
    if (js(t, "refresh_token")[0]) cpy(A[0].refresh, js(t, "refresh_token"), sizeof A[0].refresh);
    if (js(t, "account_id")[0]) cpy(A[0].account, js(t, "account_id"), sizeof A[0].account);
    if (js(t, "displayName")[0]) cpy(A[0].name, js(t, "displayName"), sizeof A[0].name);
    double ex = jn(t, "expires_in"); A[0].accessExp = now_s() + (ex > 120 ? ex - 120 : 600);
    LeaveCriticalSection(&cs);
    return TRUE;
}
static void epic_begin(void) {
    int st; char *r = http("POST", EPIC_ACC "/token", EPIC_SWITCH FORM, "grant_type=client_credentials", &st);
    J *t = j_parse(r); free(r);
    const char *ct = js(t, "access_token");
    if (!ct[0]) { alog("epic: client sign-in failed (%d)", st); j_free(t); fail(0, "Couldn't reach Epic. Check the internet connection."); return; }
    char h[2600]; snprintf(h, sizeof h, "Authorization: bearer %s\r\n" FORM, ct); j_free(t);
    r = http("POST", EPIC_ACC "/deviceAuthorization", h, "prompt=login", &st);
    J *d = j_parse(r); free(r);
    if (!js(d, "device_code")[0]) { alog("epic: device code refused (%d)", st); j_free(d); fail(0, "Epic didn't give a sign-in code. Try again later."); return; }
    EnterCriticalSection(&cs);
    cpy(A[0].device, js(d, "device_code"), sizeof A[0].device);
    cpy(A[0].code, js(d, "user_code"), sizeof A[0].code);
    cpy(A[0].url, "epicgames.com/activate", sizeof A[0].url);
    A[0].interval = (int)jn(d, "interval"); if (A[0].interval < 3) A[0].interval = 5;
    double ex = jn(d, "expires_in"); A[0].codeExp = now_s() + (ex > 0 ? ex : 600); A[0].nextPoll = now_s() + A[0].interval;
    A[0].state = ACCT_CODE;
    LeaveCriticalSection(&cs);
    alog("epic: sign-in code ready");
    j_free(d);
}
static void epic_poll(void) {
    char body[1300]; snprintf(body, sizeof body, "grant_type=device_code&device_code=%s", A[0].device);
    int st; char *r = http("POST", EPIC_ACC "/token", EPIC_SWITCH FORM, body, &st);
    J *t = j_parse(r); free(r);
    if (!js(t, "access_token")[0]) {
        const char *ec = js(t, "errorCode");
        if (strstr(ec, "pending") || strstr(ec, "slow_down") || st == 0) { j_free(t); return; }      /* not yet */
        alog("epic: sign-in stopped: %s (%d)", ec, st); j_free(t);
        fail(0, strstr(ec, "expired") || strstr(ec, "not_found") ? "The code ran out of time. Try again." : "Epic sign-in didn't finish. Try again."); return;
    }
    /* Switch login -> one-time exchange code -> the launcher's own login (with a refresh token) */
    char h[9000]; snprintf(h, sizeof h, "Authorization: bearer %s\r\n", js(t, "access_token")); j_free(t);
    r = http("GET", EPIC_ACC "/exchange", h, NULL, &st);
    J *x = j_parse(r); free(r);
    if (!js(x, "code")[0]) { alog("epic: exchange failed (%d)", st); j_free(x); fail(0, "Epic sign-in didn't finish. Try again."); return; }
    char b2[600]; snprintf(b2, sizeof b2, "grant_type=exchange_code&exchange_code=%s&token_type=eg1", js(x, "code")); j_free(x);
    r = http("POST", EPIC_ACC3 "/token", EPIC_LAUNCHER FORM, b2, &st);
    J *l = j_parse(r); free(r);
    if (!epic_take_token(l)) { alog("epic: launcher login failed (%d)", st); j_free(l); fail(0, "Epic sign-in didn't finish. Try again."); return; }
    j_free(l);
    EnterCriticalSection(&cs); A[0].state = ACCT_IN; A[0].device[0] = 0; A[0].nextSync = 0; LeaveCriticalSection(&cs);
    save_logins();
    alog("epic: signed in as %s", A[0].name);
}
static BOOL epic_fresh(void) {          /* a usable access token (refreshed when needed) */
    if (A[0].state != ACCT_IN) return FALSE;
    if (A[0].access[0] && now_s() < A[0].accessExp) return TRUE;
    char body[4400], enc[4200]; url_enc(A[0].refresh, enc, sizeof enc);
    snprintf(body, sizeof body, "grant_type=refresh_token&refresh_token=%s&token_type=eg1", enc);
    int st; char *r = http("POST", EPIC_ACC3 "/token", EPIC_LAUNCHER FORM, body, &st);
    J *t = j_parse(r); free(r);
    BOOL ok = epic_take_token(t);
    if (!ok && (st == 400 || st == 401)) { alog("epic: login expired (%d): %s", st, js(t, "errorCode")); EnterCriticalSection(&cs); A[0].state = ACCT_OUT; A[0].refresh[0] = 0; LeaveCriticalSection(&cs); save_logins(); }
    else if (ok) save_logins();
    j_free(t); return ok;
}
static char *epic_get(const char *url, int *st) {
    char h[9000]; snprintf(h, sizeof h, "Authorization: bearer %s\r\nUser-Agent: EpicGamesLauncher/16.0.0-0+++Portal+Release-Live Windows/10.0.0.1.256.64bit\r\n", A[0].access);
    return http("GET", url, h, NULL, st);
}

/* --- library: games you own that aren't installed (saved to epic_owned.txt) --- */
static EpicOwned *g_owned; static int g_nOwned;
static struct { char app[96]; int mins; } *g_play; static int g_nPlay;
static void owned_save(void) {
    wchar_t p[MAX_PATH]; swprintf(p, MAX_PATH, L"%ls\\epic_owned.txt", g_dir);
    FILE *f = _wfopen(p, L"wb"); if (!f) return;
    for (int i = 0; i < g_nOwned; i++) fprintf(f, "%s\t%s\t%s\t%s\n", g_owned[i].app, g_owned[i].ns, g_owned[i].cat, g_owned[i].title);
    fprintf(f, "#playtime\n"); for (int i = 0; i < g_nPlay; i++) fprintf(f, "%s\t%d\n", g_play[i].app, g_play[i].mins);
    fclose(f);
}
static void owned_load(void) {
    wchar_t p[MAX_PATH]; swprintf(p, MAX_PATH, L"%ls\\epic_owned.txt", g_dir);
    FILE *f = _wfopen(p, L"rb"); if (!f) return;
    char line[600]; BOOL play = FALSE;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strcmp(line, "#playtime")) { play = TRUE; continue; }
        char *a = line, *b = strchr(a, '\t'); if (!b) continue; *b++ = 0;
        if (play) { void *np = realloc(g_play, sizeof *g_play * (g_nPlay + 1)); if (!np) break; g_play = np; cpy(g_play[g_nPlay].app, a, 96); g_play[g_nPlay].mins = atoi(b); g_nPlay++; continue; }
        char *c = strchr(b, '\t'); if (!c) continue; *c++ = 0; char *d = strchr(c, '\t'); if (!d) continue; *d++ = 0;
        EpicOwned *no = (EpicOwned *)realloc(g_owned, sizeof *g_owned * (g_nOwned + 1)); if (!no) break; g_owned = no;
        EpicOwned *o = &g_owned[g_nOwned++]; cpy(o->app, a, 96); cpy(o->ns, b, 64); cpy(o->cat, c, 64); cpy(o->title, d, 128);
    }
    fclose(f);
}
/* catalog answers are kept (title, and whether it's a game at all) so each item is looked up only once */
static int catalog_lookup(const char *app, char *title, size_t cap) {    /* 1 game, 0 not a game, -1 unknown */
    wchar_t p[MAX_PATH], k[100], v[300]; swprintf(p, MAX_PATH, L"%ls\\epic_catalog.ini", g_dir);
    MultiByteToWideChar(CP_UTF8, 0, app, -1, k, 100);
    GetPrivateProfileStringW(L"Catalog", k, L"", v, 300, p);
    if (!v[0]) return -1;
    WideCharToMultiByte(CP_UTF8, 0, v + 2, -1, title, (int)cap, NULL, NULL);
    return v[0] == L'1';
}
static void catalog_store(const char *app, int game, const char *title) {
    wchar_t p[MAX_PATH], k[100], v[300], t[290]; swprintf(p, MAX_PATH, L"%ls\\epic_catalog.ini", g_dir);
    MultiByteToWideChar(CP_UTF8, 0, app, -1, k, 100); MultiByteToWideChar(CP_UTF8, 0, title, -1, t, 290);
    for (wchar_t *c = t; *c; c++) if (*c == L'\r' || *c == L'\n') *c = L' ';
    swprintf(v, 300, L"%d|%ls", game ? 1 : 0, t);
    WritePrivateProfileStringW(L"Catalog", k, v, p);
}
static BOOL installed_epic(const char *app) {
    char id[128]; snprintf(id, sizeof id, "epic:%s", app);
    library_lock(); BOOL have = FALSE;
    for (int i = 0; i < library_count() && !have; i++) { HostGame *g = library_get(i); if (g && !g->notInstalled && !strcmp(g->g.id, id)) have = TRUE; }
    library_unlock(); return have;
}
static void epic_sync_library(void) {
    if (!epic_fresh()) return;
    EpicOwned *res = NULL; int n = 0, cap = 0, lookups = 0;
    char cursor[512] = "";
    for (int page = 0; page < 40; page++) {
        char url[1024], enc[600]; url_enc(cursor, enc, sizeof enc);
        snprintf(url, sizeof url, "https://library-service.live.use1a.on.epicgames.com/library/api/public/items?includeMetadata=true%s%s", cursor[0] ? "&cursor=" : "", cursor[0] ? enc : "");
        int st; char *r = epic_get(url, &st); J *j = j_parse(r); free(r);
        if (st != 200) { alog("epic: library failed (%d)", st); j_free(j); free(res); return; }
        for (J *rec = jg(j, "records") ? jg(j, "records")->c : NULL; rec; rec = rec->nx) {
            const char *app = js(rec, "appName"), *ns = js(rec, "namespace"), *cat = js(rec, "catalogItemId");
            if (!app[0] || !ns[0] || !cat[0] || !strcmp(ns, "ue") || !strncmp(app, "UE_", 3)) continue;
            char title[256] = ""; int isGame = catalog_lookup(app, title, sizeof title);
            if (isGame < 0 && lookups < 400) {
                lookups++;
                char cu[700]; snprintf(cu, sizeof cu, "https://catalog-public-service-prod06.ol.epicgames.com/catalog/api/shared/namespace/%s/bulk/items?id=%s&includeDLCDetails=true&includeMainGameDetails=true&country=US&locale=en-US", ns, cat);
                int cs2; char *cr = epic_get(cu, &cs2); J *cj = j_parse(cr); free(cr);
                J *it = jg(cj, cat);
                if (it) {
                    BOOL game = FALSE, addon = FALSE;
                    for (J *c = jg(it, "categories") ? jg(it, "categories")->c : NULL; c; c = c->nx) { const char *pth = js(c, "path"); if (!strcmp(pth, "games")) game = TRUE; if (strstr(pth, "addons")) addon = TRUE; }
                    if (jg(it, "mainGameItem") && jg(it, "mainGameItem")->t == 5) addon = TRUE;
                    cpy(title, js(it, "title"), sizeof title);
                    isGame = game && !addon && title[0];
                    catalog_store(app, isGame, title);
                }
                j_free(cj);
                Sleep(60);
            }
            if (isGame != 1 || installed_epic(app)) continue;
            if (n >= cap) { cap = cap ? cap * 2 : 64; EpicOwned *nr = (EpicOwned *)realloc(res, sizeof *res * cap); if (!nr) break; res = nr; }
            EpicOwned *o = &res[n++]; cpy(o->app, app, 96); cpy(o->ns, ns, 64); cpy(o->cat, cat, 64); cpy(o->title, title, 128);
        }
        cpy(cursor, js(jpath(j, "responseMetadata", NULL, NULL), "nextCursor"), sizeof cursor);
        j_free(j);
        if (!cursor[0]) break;
    }
    /* playtime */
    char pu[400]; snprintf(pu, sizeof pu, "https://library-service.live.use1a.on.epicgames.com/library/api/public/playtime/account/%s/all", A[0].account);
    int pst; char *pr = epic_get(pu, &pst); J *pj = j_parse(pr); free(pr);
    void *play = NULL; int np = 0;
    if (pj && pj->t == 4) for (J *e = pj->c; e; e = e->nx) {
        const char *art = js(e, "artifactId"); int mins = (int)(jn(e, "totalTime") / 60); if (!art[0] || mins <= 0) continue;
        void *q = realloc(play, sizeof *g_play * (np + 1)); if (!q) break; play = q;
        cpy(((typeof(g_play))play)[np].app, art, 96); ((typeof(g_play))play)[np].mins = mins; np++;
    }
    j_free(pj);
    EnterCriticalSection(&cs);
    BOOL changed = n != g_nOwned || (n && memcmp(res, g_owned, sizeof *res * n));
    free(g_owned); g_owned = res; g_nOwned = n;
    if (pst == 200) { free(g_play); g_play = play; g_nPlay = np; } else free(play);
    LeaveCriticalSection(&cs);
    owned_save();
    alog("epic: library synced: %d not installed, %d with playtime", n, np);
    if (changed) library_notify_owned_changed();
}

/* ------------------------------------------------------------------ */
/*  Xbox                                                               */
/* ------------------------------------------------------------------ */
#define XBOX_CLIENT "00000000441cc96b"
#define XBOX_SCOPE  "service::user.auth.xboxlive.com::MBI_SSL"
static void xbox_begin(void) {
    char body[300]; snprintf(body, sizeof body, "client_id=%s&scope=%s&response_type=device_code", XBOX_CLIENT, XBOX_SCOPE);
    int st; char *r = http("POST", "https://login.live.com/oauth20_connect.srf", FORM, body, &st);
    J *d = j_parse(r); free(r);
    if (!js(d, "device_code")[0]) { alog("xbox: device code refused (%d)", st); j_free(d); fail(1, "Couldn't reach Microsoft. Check the internet connection."); return; }
    EnterCriticalSection(&cs);
    cpy(A[1].device, js(d, "device_code"), sizeof A[1].device);
    cpy(A[1].code, js(d, "user_code"), sizeof A[1].code);
    const char *vu = js(d, "verification_uri"); if (!strncmp(vu, "https://", 8)) vu += 8; if (!strncmp(vu, "www.", 4)) vu += 4;
    cpy(A[1].url, vu[0] ? vu : "microsoft.com/link", sizeof A[1].url);
    A[1].interval = (int)jn(d, "interval"); if (A[1].interval < 3) A[1].interval = 5;
    double ex = jn(d, "expires_in"); A[1].codeExp = now_s() + (ex > 0 ? ex : 900); A[1].nextPoll = now_s() + A[1].interval;
    A[1].state = ACCT_CODE;
    LeaveCriticalSection(&cs);
    alog("xbox: sign-in code ready");
    j_free(d);
}
static BOOL xbox_xsts(void) {           /* Microsoft token -> Xbox user token -> XSTS (the key for Xbox services) */
    char body[9000];
    snprintf(body, sizeof body, "{\"Properties\":{\"AuthMethod\":\"RPS\",\"SiteName\":\"user.auth.xboxlive.com\",\"RpsTicket\":\"%s\"},\"RelyingParty\":\"http://auth.xboxlive.com\",\"TokenType\":\"JWT\"}", A[1].access);
    int st; char *r = http("POST", "https://user.auth.xboxlive.com/user/authenticate", "Content-Type: application/json\r\nAccept: application/json\r\nx-xbl-contract-version: 1\r\n", body, &st);
    J *u = j_parse(r); free(r);
    if (!js(u, "Token")[0]) { alog("xbox: user token failed (%d)", st); j_free(u); return FALSE; }
    snprintf(body, sizeof body, "{\"Properties\":{\"SandboxId\":\"RETAIL\",\"UserTokens\":[\"%s\"]},\"RelyingParty\":\"http://xboxlive.com\",\"TokenType\":\"JWT\"}", js(u, "Token"));
    j_free(u);
    r = http("POST", "https://xsts.auth.xboxlive.com/xsts/authorize", "Content-Type: application/json\r\nAccept: application/json\r\nx-xbl-contract-version: 1\r\n", body, &st);
    J *x = j_parse(r); free(r);
    J *xui = jpath(x, "DisplayClaims", "xui", NULL); xui = xui ? xui->c : NULL;
    if (!js(x, "Token")[0] || !xui) { alog("xbox: XSTS failed (%d) XErr %.0f", st, jn(x, "XErr")); j_free(x); return FALSE; }
    EnterCriticalSection(&cs);
    cpy(A[1].xsts, js(x, "Token"), sizeof A[1].xsts); cpy(A[1].uhs, js(xui, "uhs"), sizeof A[1].uhs);
    if (js(xui, "xid")[0]) cpy(A[1].account, js(xui, "xid"), sizeof A[1].account);
    if (js(xui, "gtg")[0]) cpy(A[1].name, js(xui, "gtg"), sizeof A[1].name);
    A[1].xstsExp = now_s() + 12 * 3600;
    LeaveCriticalSection(&cs);
    j_free(x); return TRUE;
}
static BOOL xbox_take_ms(J *t) {
    if (!t || !js(t, "access_token")[0]) return FALSE;
    EnterCriticalSection(&cs);
    cpy(A[1].access, js(t, "access_token"), sizeof A[1].access);
    if (js(t, "refresh_token")[0]) cpy(A[1].refresh, js(t, "refresh_token"), sizeof A[1].refresh);
    double ex = jn(t, "expires_in"); A[1].accessExp = now_s() + (ex > 120 ? ex - 120 : 600);
    LeaveCriticalSection(&cs);
    return TRUE;
}
static void xbox_poll(void) {
    char body[1400]; snprintf(body, sizeof body, "client_id=%s&device_code=%s&grant_type=urn:ietf:params:oauth:grant-type:device_code", XBOX_CLIENT, A[1].device);
    int st; char *r = http("POST", "https://login.live.com/oauth20_token.srf?client_id=" XBOX_CLIENT, FORM, body, &st);
    J *t = j_parse(r); free(r);
    if (!xbox_take_ms(t)) {
        const char *e = js(t, "error");
        if (!strcmp(e, "authorization_pending") || !strcmp(e, "slow_down") || st == 0) { j_free(t); return; }
        alog("xbox: sign-in stopped: %s (%d)", e, st); j_free(t);
        fail(1, !strcmp(e, "expired_token") ? "The code ran out of time. Try again." : "Xbox sign-in didn't finish. Try again."); return;
    }
    j_free(t);
    if (!xbox_xsts()) { fail(1, "Signed in to Microsoft, but Xbox didn't accept it. Does this account have an Xbox profile?"); return; }
    EnterCriticalSection(&cs); A[1].state = ACCT_IN; A[1].device[0] = 0; A[1].nextSync = 0; LeaveCriticalSection(&cs);
    save_logins();
    alog("xbox: signed in as %s", A[1].name);
}
static BOOL xbox_fresh(void) {
    if (A[1].state != ACCT_IN) return FALSE;
    if (A[1].xsts[0] && now_s() < A[1].xstsExp && now_s() < A[1].accessExp + 6 * 3600) return TRUE;
    if (!A[1].access[0] || now_s() >= A[1].accessExp) {
        char body[5000], enc[4400]; url_enc(A[1].refresh, enc, sizeof enc);
        snprintf(body, sizeof body, "scope=%s&client_id=%s&grant_type=refresh_token&refresh_token=%s", XBOX_SCOPE, XBOX_CLIENT, enc);
        int st; char *r = http("POST", "https://login.live.com/oauth20_token.srf", FORM, body, &st);
        J *t = j_parse(r); free(r);
        BOOL ok = xbox_take_ms(t);
        if (!ok && st >= 400 && st < 500) { alog("xbox: login expired (%d): %s", st, js(t, "error")); EnterCriticalSection(&cs); A[1].state = ACCT_OUT; A[1].refresh[0] = 0; LeaveCriticalSection(&cs); save_logins(); }
        j_free(t); if (!ok) return FALSE;
        save_logins();
    }
    return xbox_xsts();
}
static char *xbox_get(const char *url, int contract, int *st) {
    char h[9400]; snprintf(h, sizeof h, "Authorization: XBL3.0 x=%s;%s\r\nx-xbl-contract-version: %d\r\nAccept-Language: en-US\r\nAccept: application/json\r\n", A[1].uhs, A[1].xsts, contract);
    return http("GET", url, h, NULL, st);
}
/* your Xbox title history: names, store product ids and achievement totals, in one go */
typedef struct { char titleId[24], name[128], product[32]; int got, total; } XTitle;
static XTitle *g_xt; static int g_nXt;
static void xbox_sync_titles(void) {
    if (!xbox_fresh()) return;
    char url[300]; snprintf(url, sizeof url, "https://titlehub.xboxlive.com/users/xuid(%s)/titles/titlehistory/decoration/Achievement,ProductId?maxItems=1000", A[1].account);
    int st; char *r = xbox_get(url, 2, &st); J *j = j_parse(r); free(r);
    if (st != 200) { alog("xbox: title history failed (%d)", st); j_free(j); return; }
    XTitle *res = NULL; int n = 0;
    for (J *t = jg(j, "titles") ? jg(j, "titles")->c : NULL; t; t = t->nx) {
        J *ach = jg(t, "achievement"); int total = (int)jn(ach, "totalAchievements"); if (total <= 0) continue;
        XTitle *nr = (XTitle *)realloc(res, sizeof *res * (n + 1)); if (!nr) break; res = nr;
        XTitle *x = &res[n++]; memset(x, 0, sizeof *x);
        J *tid = jg(t, "titleId"); if (tid && tid->t == 3) cpy(x->titleId, tid->s, sizeof x->titleId); else if (tid) snprintf(x->titleId, sizeof x->titleId, "%.0f", tid->n);
        cpy(x->name, js(t, "name"), sizeof x->name);
        const char *pid = js(t, "productId"); if (!pid[0]) { J *ps = jg(t, "productIds"); if (ps && ps->c && ps->c->t == 3) pid = ps->c->s; }
        cpy(x->product, pid, sizeof x->product);
        x->got = (int)jn(ach, "currentAchievements"); x->total = total;
    }
    j_free(j);
    EnterCriticalSection(&cs); free(g_xt); g_xt = res; g_nXt = n; LeaveCriticalSection(&cs);
    alog("xbox: %d games with achievements", n);
}

/* ------------------------------------------------------------------ */
/*  achievements (both)                                                */
/* ------------------------------------------------------------------ */
typedef struct { char name[128], desc[256], icon[512]; BOOL unlocked, hidden; long long when; } AItem;
typedef struct { int which; char key[96]; AItem *a; int n, got; double fetched, wanted; BOOL busy, failed; } ASet;
static ASet g_sets[96]; static int g_nSets;
static ASet *set_find(int w, const char *key, BOOL make) {
    for (int i = 0; i < g_nSets; i++) if (g_sets[i].which == w && !strcmp(g_sets[i].key, key)) return &g_sets[i];
    if (!make) return NULL;
    if (g_nSets >= 96) {                       /* forget the oldest one that isn't being fetched right now */
        int v = 0; while (v < 95 && g_sets[v].busy) v++;
        if (g_sets[v].busy) return NULL;
        free(g_sets[v].a); memmove(g_sets + v, g_sets + v + 1, sizeof g_sets[0] * (95 - v)); g_nSets = 95;
    }
    ASet *s = &g_sets[g_nSets++]; memset(s, 0, sizeof *s); s->which = w; cpy(s->key, key, sizeof s->key); s->fetched = -1e9; return s;
}
static void icon_path(const char *url, wchar_t *out) {
    unsigned h = 2166136261u; for (const char *c = url; *c; c++) h = (h ^ (unsigned char)*c) * 16777619u;
    const char *dot = strrchr(url, '.'); const char *ext = dot && strlen(dot) <= 5 && !strchr(dot, '/') ? dot : ".png";
    wchar_t we[8]; MultiByteToWideChar(CP_UTF8, 0, ext, -1, we, 8); for (wchar_t *c = we; *c; c++) if (*c == L'?') *c = 0;
    swprintf(out, MAX_PATH, L"%ls\\art\\ach\\x%08x%ls", g_dir, h, we);
}
static const char *EPIC_ACH_Q = "query Achievement($sandboxId: String!, $locale: String!) { Achievement { productAchievementsRecordBySandbox(sandboxId: $sandboxId, locale: $locale) { totalAchievements achievements { achievement { name hidden unlockedDisplayName lockedDisplayName unlockedDescription lockedDescription unlockedIconLink lockedIconLink } } } } }";
static const char *EPIC_PLAYER_Q = "query PlayerAchievement($epicAccountId: String!, $sandboxId: String!) { PlayerAchievement { playerAchievementGameRecordsBySandbox(epicAccountId: $epicAccountId, sandboxId: $sandboxId) { records { totalUnlocked playerAchievements { playerAchievement { achievementName unlocked unlockDate } } } } } }";
static char *epic_gql(const char *query, const char *vars, int *st) {
    static const char *hosts[] = { "https://launcher.store.epicgames.com/graphql", "https://graphql.epicgames.com/graphql" };
    size_t bl = strlen(query) * 2 + strlen(vars) + 64; char *body = (char *)malloc(bl); if (!body) return NULL;
    /* the query has no quotes or backslashes, so it goes in as is */
    snprintf(body, bl, "{\"query\":\"%s\",\"variables\":%s}", query, vars);
    char h[9200]; snprintf(h, sizeof h, "Authorization: bearer %s\r\nContent-Type: application/json\r\nUser-Agent: EpicGamesLauncher/16.0.0-0+++Portal+Release-Live Windows/10.0.0.1.256.64bit\r\n", A[0].access);
    char *r = NULL;
    for (int i = 0; i < 2; i++) { free(r); r = http("POST", hosts[i], h, body, st); if (*st == 200 && r && strstr(r, "\"data\"")) break; }
    free(body); return r;
}
static void fetch_epic(ASet *s) {
    if (!epic_fresh()) { s->failed = TRUE; return; }
    char vars[400]; snprintf(vars, sizeof vars, "{\"sandboxId\":\"%s\",\"locale\":\"en-US\"}", s->key);
    int st; char *r = epic_gql(EPIC_ACH_Q, vars, &st); J *j = j_parse(r);
    J *rec = jpath(j, "data", "Achievement", "productAchievementsRecordBySandbox");
    if (st != 200 || !rec) { alog("epic: achievements for %s failed (%d): %.160s", s->key, st, r ? r : ""); free(r); j_free(j); s->failed = TRUE; return; }
    free(r);
    int n = 0; AItem *a = NULL;
    for (J *e = jg(rec, "achievements") ? jg(rec, "achievements")->c : NULL; e; e = e->nx) {
        J *x = jg(e, "achievement"); if (!x) continue;
        AItem *na = (AItem *)realloc(a, sizeof *a * (n + 1)); if (!na) break; a = na;
        AItem *o = &a[n++]; memset(o, 0, sizeof *o);
        cpy(o->name, js(x, "unlockedDisplayName"), sizeof o->name); if (!o->name[0]) cpy(o->name, js(x, "lockedDisplayName"), sizeof o->name);
        cpy(o->desc, js(x, "unlockedDescription"), sizeof o->desc); if (!o->desc[0]) cpy(o->desc, js(x, "lockedDescription"), sizeof o->desc);
        cpy(o->icon, js(x, "unlockedIconLink"), sizeof o->icon);
        o->hidden = jb(x, "hidden");
    }
    /* player progress: matched by achievement api name */
    snprintf(vars, sizeof vars, "{\"epicAccountId\":\"%s\",\"sandboxId\":\"%s\"}", A[0].account, s->key);
    int st2; char *r2 = epic_gql(EPIC_PLAYER_Q, vars, &st2); J *pj = j_parse(r2); free(r2);
    J *recs = jpath(pj, "data", "PlayerAchievement", "playerAchievementGameRecordsBySandbox"); recs = jg(recs, "records");
    int i = 0;
    for (J *e = jg(rec, "achievements") ? jg(rec, "achievements")->c : NULL; e && i < n; e = e->nx) {
        J *x = jg(e, "achievement"); if (!x) continue;
        const char *api = js(x, "name");
        for (J *R = recs ? recs->c : NULL; R; R = R->nx)
            for (J *pa = jg(R, "playerAchievements") ? jg(R, "playerAchievements")->c : NULL; pa; pa = pa->nx) {
                J *p = jg(pa, "playerAchievement");
                if (p && !strcmp(js(p, "achievementName"), api) && jb(p, "unlocked")) { a[i].unlocked = TRUE; a[i].when = iso_time(js(p, "unlockDate")); }
            }
        if (!a[i].unlocked) { const char *li = js(x, "lockedIconLink"); if (li[0]) cpy(a[i].icon, li, sizeof a[i].icon); }
        i++;
    }
    if (st2 != 200) alog("epic: progress for %s failed (%d)", s->key, st2);
    j_free(pj); j_free(j);
    int got = 0; for (int k = 0; k < n; k++) got += a[k].unlocked;
    EnterCriticalSection(&cs); free(s->a); s->a = a; s->n = n; s->got = got; s->fetched = now_s(); s->failed = FALSE; LeaveCriticalSection(&cs);
    alog("epic: achievements for %s: %d of %d", s->key, got, n);
}
static void fetch_xbox(ASet *s) {
    if (!xbox_fresh()) { s->failed = TRUE; return; }
    char url[300]; snprintf(url, sizeof url, "https://achievements.xboxlive.com/users/xuid(%s)/achievements?titleId=%s&maxItems=1000", A[1].account, s->key);
    int st; char *r = xbox_get(url, 2, &st); J *j = j_parse(r);
    if (st != 200) { alog("xbox: achievements for %s failed (%d): %.160s", s->key, st, r ? r : ""); free(r); j_free(j); s->failed = TRUE; return; }
    free(r);
    int n = 0; AItem *a = NULL;
    for (J *x = jg(j, "achievements") ? jg(j, "achievements")->c : NULL; x; x = x->nx) {
        AItem *na = (AItem *)realloc(a, sizeof *a * (n + 1)); if (!na) break; a = na;
        AItem *o = &a[n++]; memset(o, 0, sizeof *o);
        cpy(o->name, js(x, "name"), sizeof o->name);
        o->unlocked = !strcmp(js(x, "progressState"), "Achieved");
        cpy(o->desc, o->unlocked || !js(x, "lockedDescription")[0] ? js(x, "description") : js(x, "lockedDescription"), sizeof o->desc);
        o->hidden = jb(x, "isSecret");
        o->when = iso_time(js(jg(x, "progression"), "timeUnlocked"));
        for (J *m = jg(x, "mediaAssets") ? jg(x, "mediaAssets")->c : NULL; m; m = m->nx) if (!_stricmp(js(m, "type"), "Icon")) { cpy(o->icon, js(m, "url"), sizeof o->icon); break; }
    }
    j_free(j);
    int got = 0; for (int k = 0; k < n; k++) got += a[k].unlocked;
    EnterCriticalSection(&cs); free(s->a); s->a = a; s->n = n; s->got = got; s->fetched = now_s(); s->failed = FALSE; LeaveCriticalSection(&cs);
    alog("xbox: achievements for title %s: %d of %d", s->key, got, n);
}
static int ai_cmp(const void *x, const void *y) {
    const AItem *a = (const AItem *)x, *b = (const AItem *)y;
    if (a->unlocked != b->unlocked) return b->unlocked - a->unlocked;
    if (a->unlocked && a->when != b->when) return a->when > b->when ? -1 : 1;
    return 0;
}
static XTitle *xbox_title(const char *product, const char *name) {
    char nk[128], tk[128]; int k = 0;
    for (const char *c = name ? name : ""; *c && k < 127; c++) if (isalnum((unsigned char)*c)) nk[k++] = (char)tolower((unsigned char)*c); nk[k] = 0;
    for (int i = 0; i < g_nXt; i++) {
        if (product && product[0] && !_stricmp(g_xt[i].product, product)) return &g_xt[i];
        k = 0; for (const char *c = g_xt[i].name; *c && k < 127; c++) if (isalnum((unsigned char)*c)) tk[k++] = (char)tolower((unsigned char)*c); tk[k] = 0;
        if (nk[0] && !strcmp(nk, tk)) return &g_xt[i];
    }
    return NULL;
}
int acct_achievements(int which, const char *key, const char *name, LAch *out, int max, int *unlocked) {
    if (unlocked) *unlocked = 0;
    if (!csInit || which < 0 || which >= ACCT_N || A[which].state != ACCT_IN) return 0;
    EnterCriticalSection(&cs);
    char skey[96] = "";
    int sumTotal = 0, sumGot = 0;
    if (which == ACCT_XBOX) { XTitle *t = xbox_title(key, name); if (t) { cpy(skey, t->titleId, sizeof skey); sumTotal = t->total; sumGot = t->got; } }
    else cpy(skey, key ? key : "", sizeof skey);
    if (!skey[0]) { LeaveCriticalSection(&cs); return 0; }
    ASet *s = set_find(which, skey, TRUE);
    if (!s) { LeaveCriticalSection(&cs); return 0; }
    s->wanted = now_s();
    int n = s->n, got = s->got;
    if (!n && sumTotal) { n = sumTotal; got = sumGot; }       /* Xbox: the totals are known before the list */
    if (unlocked) *unlocked = got;
    for (int i = 0; out && i < s->n && i < max; i++) {
        AItem *a = &s->a[i]; LAch *o = &out[i];
        cpy(o->name, a->name, sizeof o->name); cpy(o->desc, a->desc, sizeof o->desc);
        o->unlocked = a->unlocked != 0; o->hidden = a->hidden != 0; o->when = a->when; o->icon[0] = 0;
        if (a->icon[0]) { wchar_t p[MAX_PATH]; icon_path(a->icon, p); if (GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES) WideCharToMultiByte(CP_UTF8, 0, p, -1, o->icon, sizeof o->icon, NULL, NULL); }
    }
    if (out && s->n && n > s->n) n = s->n;
    LeaveCriticalSection(&cs);
    return n;
}

/* ------------------------------------------------------------------ */
/*  the background thread                                              */
/* ------------------------------------------------------------------ */
static volatile LONG g_req[ACCT_N];     /* 1 sign in, 2 cancel, 3 sign out */
static void prefetch_epic_installed(void) {   /* totals for installed Epic games, so "Achievements" shows in their options */
    library_lock();
    char keys[48][64]; int nk = 0;
    for (int i = 0; i < library_count() && nk < 48; i++) {
        HostGame *g = library_get(i); if (!g || strcmp(g->g.source, "Epic")) continue;
        char tmp[1100]; WideCharToMultiByte(CP_UTF8, 0, g->launch, -1, tmp, sizeof tmp, NULL, NULL);
        const char *a = strstr(tmp, "apps/"); if (!a) continue; a += 5;
        const char *e = strstr(a, "%3A"); if (!e || e - a >= 63) continue;
        memcpy(keys[nk], a, (size_t)(e - a)); keys[nk][e - a] = 0; nk++;
    }
    library_unlock();
    for (int i = 0; i < nk; i++) { EnterCriticalSection(&cs); ASet *s = set_find(ACCT_EPIC, keys[i], TRUE); if (s && s->fetched < 0) s->wanted = now_s(); LeaveCriticalSection(&cs); }
}
static DWORD WINAPI acct_thread(LPVOID u) {
    (void)u;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    wchar_t ad[MAX_PATH]; swprintf(ad, MAX_PATH, L"%ls\\art\\ach", g_dir); CreateDirectoryW(ad, NULL);
    for (;;) {
        double t = now_s();
        for (int w = 0; w < ACCT_N; w++) {
            LONG rq = InterlockedExchange(&g_req[w], 0);
            if (rq == 1) { EnterCriticalSection(&cs); A[w].state = ACCT_WORKING; A[w].code[0] = A[w].url[0] = A[w].msg[0] = 0; LeaveCriticalSection(&cs); if (w == 0) epic_begin(); else xbox_begin(); }
            else if (rq == 2) { EnterCriticalSection(&cs); if (A[w].state == ACCT_CODE || A[w].state == ACCT_ERROR || A[w].state == ACCT_WORKING) A[w].state = A[w].refresh[0] ? ACCT_IN : ACCT_OUT; A[w].device[0] = 0; LeaveCriticalSection(&cs); }
            else if (rq == 3) {
                EnterCriticalSection(&cs); A[w].state = ACCT_OUT; A[w].refresh[0] = A[w].access[0] = A[w].account[0] = A[w].name[0] = A[w].xsts[0] = 0;
                for (int i = 0; i < g_nSets; i++) if (g_sets[i].which == w) { g_sets[i].n = 0; g_sets[i].fetched = -1e9; }
                if (w == ACCT_EPIC) { free(g_owned); g_owned = NULL; g_nOwned = 0; free(g_play); g_play = NULL; g_nPlay = 0; }
                if (w == ACCT_XBOX) { free(g_xt); g_xt = NULL; g_nXt = 0; }
                LeaveCriticalSection(&cs);
                save_logins(); if (w == ACCT_EPIC) { owned_save(); library_notify_owned_changed(); }
                alog("%s: signed out", w ? "xbox" : "epic");
            }
            if (A[w].state == ACCT_CODE && t >= A[w].nextPoll) {
                A[w].nextPoll = t + A[w].interval;
                if (t > A[w].codeExp) fail(w, "The code ran out of time. Try again.");
                else if (w == 0) epic_poll(); else xbox_poll();
            }
            if (A[w].state == ACCT_IN && t >= A[w].nextSync) {
                A[w].nextSync = t + 30 * 60;
                if (w == 0) { epic_sync_library(); prefetch_epic_installed(); } else xbox_sync_titles();
            }
        }
        /* achievements someone is looking at (or that were asked for): fetch the ones not fetched lately */
        for (int pass = 0; pass < 2; pass++) {
            ASet *s = NULL; EnterCriticalSection(&cs);
            for (int i = 0; i < g_nSets; i++) { ASet *c = &g_sets[i]; if (c->busy || A[c->which].state != ACCT_IN) continue;
                double age = t - c->fetched; BOOL looking = t - c->wanted < 3;
                if ((c->fetched < 0 && !c->failed) || (looking && age > 120) || (c->failed && looking && age > 60)) { s = c; break; } }
            if (s) { s->busy = TRUE; if (s->failed) s->fetched = t; }
            LeaveCriticalSection(&cs);
            if (!s) break;
            if (s->which == ACCT_EPIC) fetch_epic(s); else fetch_xbox(s);
            EnterCriticalSection(&cs); s->busy = FALSE;
            if (s->n) qsort(s->a, (size_t)s->n, sizeof *s->a, ai_cmp);
            /* icons to download */
            char urls[64][512]; int nu = 0;
            for (int i = 0; i < s->n && nu < 64; i++) if (s->a[i].icon[0]) { wchar_t p[MAX_PATH]; icon_path(s->a[i].icon, p); if (GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES) cpy(urls[nu++], s->a[i].icon, 512); }
            LeaveCriticalSection(&cs);
            for (int i = 0; i < nu; i++) { wchar_t p[MAX_PATH]; icon_path(urls[i], p); http_file(urls[i], p); }
        }
        Sleep(1000);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/*  public                                                             */
/* ------------------------------------------------------------------ */
void acct_init(void) {
    if (csInit) return;
    InitializeCriticalSection(&cs); csInit = TRUE;
    wchar_t la[MAX_PATH]; if (!GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH)) GetTempPathW(MAX_PATH, la);
    swprintf(g_dir, MAX_PATH, L"%ls\\WinPlay", la); CreateDirectoryW(g_dir, NULL);
    wchar_t art[MAX_PATH]; swprintf(art, MAX_PATH, L"%ls\\art", g_dir); CreateDirectoryW(art, NULL);
    GetModuleFileNameW(NULL, g_logPath, MAX_PATH); wchar_t *sl = wcsrchr(g_logPath, L'\\'); if (sl) wcscpy(sl + 1, L"accounts-log.txt"); else g_logPath[0] = 0;
    load_logins(); owned_load();
    CloseHandle(CreateThread(NULL, 0, acct_thread, NULL, 0, NULL));
}
int acct_state(int w, char *name, int ncap, char *url, int ucap, char *code, int ccap) {
    if (!csInit || w < 0 || w >= ACCT_N) return ACCT_OUT;
    EnterCriticalSection(&cs);
    int s = A[w].state;
    if (name) cpy(name, s == ACCT_ERROR ? A[w].msg : A[w].name, (size_t)ncap);
    if (url) cpy(url, A[w].url, (size_t)ucap);
    if (code) cpy(code, A[w].code, (size_t)ccap);
    LeaveCriticalSection(&cs);
    return s;
}
void acct_signin(int w) { if (csInit && w >= 0 && w < ACCT_N) { EnterCriticalSection(&cs); A[w].state = ACCT_WORKING; LeaveCriticalSection(&cs); InterlockedExchange(&g_req[w], 1); } }
void acct_cancel(int w) { if (csInit && w >= 0 && w < ACCT_N) InterlockedExchange(&g_req[w], 2); }
void acct_signout(int w) { if (csInit && w >= 0 && w < ACCT_N) InterlockedExchange(&g_req[w], 3); }
int acct_epic_owned(EpicOwned *out, int max) {
    if (!csInit) return 0;
    EnterCriticalSection(&cs);
    int n = A[0].state == ACCT_IN ? g_nOwned : 0; if (n > max) n = max;
    if (out && n) memcpy(out, g_owned, sizeof *out * n);
    LeaveCriticalSection(&cs); return n;
}
int acct_epic_minutes(const char *app) {
    if (!csInit) return -1;
    EnterCriticalSection(&cs); int m = -1;
    for (int i = 0; i < g_nPlay; i++) if (!strcmp(g_play[i].app, app)) { m = g_play[i].mins; break; }
    LeaveCriticalSection(&cs); return m;
}
