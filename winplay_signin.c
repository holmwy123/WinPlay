/* WinPlay Controller Sign-in
 *
 * A Windows sign-in option ("credential provider"), loaded by the sign-in / lock screen (LogonUI.exe, SYSTEM).
 *   - With an Xbox-style controller connected (USB or Bluetooth) a "Controller Sign-in" option appears and is
 *     picked by default. Unplug the controller and it disappears: the normal Windows sign-in is always there.
 *   - Press your 4-direction D-pad code: a short buzz per press. Right code -> double buzz and Windows signs you
 *     in directly (the proper way, the same as a fingerprint reader: no faked typing). Wrong -> a long buzz.
 *   - 3 wrong codes in a row -> the code stops working until you've signed in normally once.
 * Your account name and password are stored by WinPlay's setup, encrypted by Windows, readable only by SYSTEM
 * and administrators.
 */
#define COBJMACROS
#define SECURITY_WIN32
#include <windows.h>
#include <unknwn.h>
#include <ntsecapi.h>
#include <credentialprovider.h>
#include <wincrypt.h>

/* {6A8F1C3E-2B7D-4E5A-9C1F-0D3B5E7A9C21} */
static const GUID CLSID_WinPlaySignIn = { 0x6a8f1c3e, 0x2b7d, 0x4e5a, { 0x9c, 0x1f, 0x0d, 0x3b, 0x5e, 0x7a, 0x9c, 0x21 } };
static const GUID IID_ICredentialProvider_ = { 0xd27c3481, 0x5a1c, 0x45b2, { 0x8a, 0xaa, 0xc2, 0x0e, 0xbb, 0xe8, 0x22, 0x9e } };
static const GUID IID_ICPCredential_ = { 0x63913a93, 0x40c1, 0x481a, { 0x81, 0x8d, 0x40, 0x72, 0xff, 0x8c, 0x70, 0xcc } };
static const GUID IID_ICPCredential2_ = { 0xfd672c54, 0x40ea, 0x4d6e, { 0x9b, 0x49, 0xcf, 0xb1, 0xa7, 0x50, 0x7b, 0xd7 } };
static const GUID IID_IClassFactory_ = { 0x00000001, 0x0000, 0x0000, { 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
static const GUID IID_IUnknown_ = { 0x00000000, 0x0000, 0x0000, { 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };

#define KEY_SIGNIN  L"SOFTWARE\\WinPlay\\SignIn"
#define KEY_STATE   L"SOFTWARE\\WinPlay\\SignInState"
#define MAX_FAILS   3

static volatile LONG g_dllRefs;
static HINSTANCE g_hinst;

static wchar_t *co_strdup(const wchar_t *s) {
    size_t n = (wcslen(s) + 1) * sizeof(wchar_t);
    wchar_t *d = (wchar_t *)CoTaskMemAlloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

/* ------------------------------------------------------------------ controller (XInput, loaded at run time) */
typedef struct { WORD wButtons; BYTE lt, rt; SHORT lx, ly, rx, ry; } XGamepad;
typedef struct { DWORD packet; XGamepad pad; } XState;
typedef struct { WORD left, right; } XVibe;
typedef DWORD (WINAPI *PFN_XGet)(DWORD, XState *);
typedef DWORD (WINAPI *PFN_XSet)(DWORD, XVibe *);
static PFN_XGet xget; static PFN_XSet xset;

static DWORD g_buzzUntil[4];
static void buzz(int pad, WORD strength, DWORD ms) {
    if (!xset) return;
    XVibe v = { strength, strength }; xset((DWORD)pad, &v);
    g_buzzUntil[pad] = GetTickCount() + ms;
}
static void buzz_tick(void) {
    DWORD now = GetTickCount();
    for (int i = 0; i < 4; i++) if (g_buzzUntil[i] && (LONG)(now - g_buzzUntil[i]) >= 0) {
        XVibe v = { 0, 0 }; if (xset) xset((DWORD)i, &v); g_buzzUntil[i] = 0;
    }
}

static DWORD state_get_fails(void) {
    DWORD v = 0, sz = sizeof v;
    RegGetValueW(HKEY_LOCAL_MACHINE, KEY_STATE, L"Fails", RRF_RT_REG_DWORD, NULL, &v, &sz);
    return v;
}
static void state_set_fails(DWORD v) {
    HKEY k;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, KEY_STATE, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) == ERROR_SUCCESS) {
        RegSetValueExW(k, L"Fails", 0, REG_DWORD, (const BYTE *)&v, sizeof v); RegCloseKey(k);
    }
}

/* the stored secret: 'W', 2, code[4] (1 up 2 down 3 left 4 right), then domain \0 user \0 password \0 (UTF-16) */
typedef struct { BYTE code[4]; wchar_t domain[256], user[256], pass[256]; } Secret;
static BOOL load_secret(Secret *s) {
    BYTE buf[4096]; DWORD sz = sizeof buf;
    ZeroMemory(s, sizeof *s);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, KEY_SIGNIN, L"Data", RRF_RT_REG_BINARY, NULL, buf, &sz) != ERROR_SUCCESS) return FALSE;
    DATA_BLOB in = { sz, buf }, out = { 0, NULL };
    if (!CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) return FALSE;
    BOOL ok = FALSE;
    if (out.cbData > 6 && out.pbData[0] == 'W' && out.pbData[1] == 2) {
        memcpy(s->code, out.pbData + 2, 4);
        const wchar_t *p = (const wchar_t *)(out.pbData + 6);
        const wchar_t *e = (const wchar_t *)(out.pbData + out.cbData);
        wchar_t *dst[3] = { s->domain, s->user, s->pass };
        int f = 0;
        for (; f < 3 && p < e; f++) {
            int n = 0;
            while (p < e && *p && n < 255) dst[f][n++] = *p++;
            dst[f][n] = 0;
            if (p < e) p++;
        }
        ok = f == 3 && s->user[0] && s->pass[0];
    }
    SecureZeroMemory(out.pbData, out.cbData); LocalFree(out.pbData);
    SecureZeroMemory(buf, sizeof buf);
    return ok;
}
static BOOL load_code(BYTE code[4]) {
    Secret s; BOOL ok = load_secret(&s);
    if (ok) memcpy(code, s.code, 4);
    SecureZeroMemory(&s, sizeof s);
    return ok;
}

/* ------------------------------------------------------------------ shared state between LogonUI and our thread */
static CRITICAL_SECTION g_cs;
static ICredentialProviderEvents *g_events; static UINT_PTR g_adviseCtx;
static volatile LONG g_padConnected;     /* an XInput controller is connected */
static volatile LONG g_ready;            /* the right code was entered: sign in now */
static CREDENTIAL_PROVIDER_USAGE_SCENARIO g_cpus;

static void notify_changed(void) {
    ICredentialProviderEvents *ev; UINT_PTR ctx;
    EnterCriticalSection(&g_cs);
    ev = g_events; ctx = g_adviseCtx; if (ev) ICredentialProviderEvents_AddRef(ev);
    LeaveCriticalSection(&g_cs);
    if (ev) { ICredentialProviderEvents_CredentialsChanged(ev, ctx); ICredentialProviderEvents_Release(ev); }
}

/* what the tile shows under the title: 4 slots that fill in as you press */
static wchar_t g_codeText[64] = L"_    _    _    _";
static HWND g_uiWnd;                                  /* lives on LogonUI's thread */
static ICredentialProviderCredentialEvents *g_credEvents; static ICredentialProviderCredential *g_credForEvents;
#define WM_UPDATE_TILE (WM_APP + 7)
static void show_code(const BYTE *dirs, int n) {
    static const wchar_t *arrow[5] = { L"_", L"\u2191", L"\u2193", L"\u2190", L"\u2192" };
    wchar_t t[64] = L"";
    for (int i = 0; i < 4; i++) { wcscat(t, i < n ? arrow[dirs[i]] : L"_"); if (i < 3) wcscat(t, L"    "); }
    EnterCriticalSection(&g_cs); lstrcpynW(g_codeText, t, 64); LeaveCriticalSection(&g_cs);
    if (g_uiWnd) PostMessageW(g_uiWnd, WM_UPDATE_TILE, 0, 0);
}
static void show_text(const wchar_t *t) {
    EnterCriticalSection(&g_cs); lstrcpynW(g_codeText, t, 64); LeaveCriticalSection(&g_cs);
    if (g_uiWnd) PostMessageW(g_uiWnd, WM_UPDATE_TILE, 0, 0);
}

static HANDLE g_thread, g_stop;
static LONG g_threadUsers;

static DWORD WINAPI worker(LPVOID unused) {
    (void)unused;
    HMODULE xi = LoadLibraryW(L"xinput1_4.dll");
    if (!xi) xi = LoadLibraryW(L"xinput9_1_0.dll");
    if (!xi) return 0;
    xget = (PFN_XGet)(void *)GetProcAddress(xi, "XInputGetState");
    xset = (PFN_XSet)(void *)GetProcAddress(xi, "XInputSetState");
    if (!xget) { FreeLibrary(xi); return 0; }

    WORD prev[4] = { 0 }; BOOL conn[4] = { 0 }; DWORD nextProbe[4] = { 0 };
    BYTE entered[4]; int n = 0; DWORD lastPress = 0, clearAt = 0;
    show_code(entered, 0);
    while (WaitForSingleObject(g_stop, 16) == WAIT_TIMEOUT) {
        buzz_tick();
        DWORD now = GetTickCount();
        if (n > 0 && now - lastPress > 4000) { n = 0; show_code(entered, 0); }      /* paused too long: start over */
        if (clearAt && (LONG)(now - clearAt) >= 0) { clearAt = 0; show_code(entered, 0); }
        BOOL any = FALSE;
        for (int i = 0; i < 4; i++) {
            if (!conn[i] && (LONG)(now - nextProbe[i]) < 0) continue;   /* empty slots: check twice a second */
            XState st;
            if (xget((DWORD)i, &st) != ERROR_SUCCESS) { conn[i] = FALSE; prev[i] = 0; nextProbe[i] = now + 500; continue; }
            WORD b = st.pad.wButtons;
            if (!conn[i]) { conn[i] = TRUE; prev[i] = b; any = TRUE; continue; }   /* just connected: ignore what's held */
            any = TRUE;
            WORD pressed = (WORD)(b & ~prev[i]); prev[i] = b;
            int dir = (pressed & 1) ? 1 : (pressed & 2) ? 2 : (pressed & 4) ? 3 : (pressed & 8) ? 4 : 0;
            if (!dir || g_ready) continue;
            lastPress = now;
            if (state_get_fails() >= MAX_FAILS) { buzz(i, 30000, 500); n = 0; show_text(L"Locked after 3 wrong codes"); continue; }
            clearAt = 0;
            entered[n++] = (BYTE)dir;
            buzz(i, 22000, 35);
            show_code(entered, n);
            if (n < 4) continue;
            n = 0;
            BYTE code[4];
            if (!load_code(code)) { buzz(i, 30000, 500); continue; }
            if (memcmp(code, entered, 4) == 0) {
                state_set_fails(0);
                buzz(i, 40000, 60); Sleep(110); buzz(i, 40000, 60);
                show_text(L"\u2713");
                InterlockedExchange(&g_ready, 1);
                notify_changed();                                /* LogonUI asks again -> we sign in */
            } else {
                DWORD f = state_get_fails() + 1; state_set_fails(f);
                buzz(i, 50000, f >= MAX_FAILS ? 900 : 450);
                if (f >= MAX_FAILS) show_text(L"Locked after 3 wrong codes");
                else { show_text(f == MAX_FAILS - 1 ? L"Wrong code (1 try left)" : L"Wrong code"); clearAt = now + 1500; }
            }
            SecureZeroMemory(code, sizeof code); SecureZeroMemory(entered, sizeof entered);
        }
        if ((LONG)any != g_padConnected) { InterlockedExchange(&g_padConnected, any); notify_changed(); }
    }
    for (int i = 0; i < 4; i++) { XVibe v = { 0, 0 }; if (xset) xset((DWORD)i, &v); }
    xget = NULL; xset = NULL;
    FreeLibrary(xi);
    return 0;
}
static void worker_start(void) {
    EnterCriticalSection(&g_cs);
    if (g_threadUsers++ == 0) {
        g_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
        g_thread = CreateThread(NULL, 0, worker, NULL, 0, NULL);
        InterlockedIncrement(&g_dllRefs);
    }
    LeaveCriticalSection(&g_cs);
}
static void worker_stop(void) {
    HANDLE t = NULL, s = NULL;
    EnterCriticalSection(&g_cs);
    if (g_threadUsers > 0 && --g_threadUsers == 0) { t = g_thread; s = g_stop; g_thread = g_stop = NULL; }
    LeaveCriticalSection(&g_cs);
    if (s) SetEvent(s);
    if (t) { WaitForSingleObject(t, 3000); CloseHandle(t); }
    if (s) { CloseHandle(s); InterlockedDecrement(&g_dllRefs); InterlockedExchange(&g_padConnected, 0); }
}

/* ------------------------------------------------------------------ sign-in packet for Windows (Negotiate) */
static void put_ustr(UNICODE_STRING *u, const wchar_t *s, BYTE *base, BYTE **cur) {
    USHORT len = (USHORT)(wcslen(s) * sizeof(wchar_t));
    memcpy(*cur, s, len);
    u->Length = len; u->MaximumLength = len;
    u->Buffer = (PWSTR)(UINT_PTR)(*cur - base);          /* stored as an offset from the start */
    *cur += len;
}
static HRESULT pack_logon(const Secret *s, CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus, BYTE **out, DWORD *outLen) {
    size_t cb = sizeof(KERB_INTERACTIVE_UNLOCK_LOGON) +
                (wcslen(s->domain) + wcslen(s->user) + wcslen(s->pass)) * sizeof(wchar_t);
    BYTE *p = (BYTE *)CoTaskMemAlloc(cb);
    if (!p) return E_OUTOFMEMORY;
    ZeroMemory(p, cb);
    KERB_INTERACTIVE_UNLOCK_LOGON *k = (KERB_INTERACTIVE_UNLOCK_LOGON *)p;
    k->Logon.MessageType = cpus == CPUS_UNLOCK_WORKSTATION ? KerbWorkstationUnlockLogon : KerbInteractiveLogon;
    BYTE *cur = p + sizeof *k;
    put_ustr(&k->Logon.LogonDomainName, s->domain, p, &cur);
    put_ustr(&k->Logon.UserName, s->user, p, &cur);
    put_ustr(&k->Logon.Password, s->pass, p, &cur);
    *out = p; *outLen = (DWORD)cb;
    return S_OK;
}
static HRESULT negotiate_package(ULONG *pkg) {
    HANDLE lsa; LSA_STRING name;
    if (LsaConnectUntrusted(&lsa) != 0) return E_FAIL;
    name.Buffer = (PCHAR)"Negotiate"; name.Length = 9; name.MaximumLength = 10;
    NTSTATUS st = LsaLookupAuthenticationPackage(lsa, &name, pkg);
    LsaDeregisterLogonProcess(lsa);
    return st == 0 ? S_OK : E_FAIL;
}

/* ------------------------------------------------------------------ the tile ("Controller Sign-in") */
enum { F_TITLE, F_HINT, F_CODE, F_IMAGE, F_LABEL, F_COUNT };
/* Windows' own markers: this image is the sign-in option's icon, this text its hover label */
static const GUID CPFG_LOGO_  = { 0x2d837775, 0xf6cd, 0x464e, { 0xa7, 0x45, 0x48, 0x2f, 0xd0, 0xb4, 0x74, 0x93 } };
static const GUID CPFG_LABEL_ = { 0x286bbff3, 0xbad4, 0x438f, { 0xb0, 0x07, 0x79, 0xb7, 0x26, 0x7c, 0x3d, 0x48 } };
typedef struct { ICredentialProviderCredential2 iface; volatile LONG ref; } Cred;
static wchar_t g_status[160];

static HRESULT STDMETHODCALLTYPE C_QueryInterface(ICredentialProviderCredential2 *This, REFIID riid, void **ppv) {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown_) || IsEqualIID(riid, &IID_ICPCredential_) || IsEqualIID(riid, &IID_ICPCredential2_)) {
        *ppv = This; InterlockedIncrement(&((Cred *)This)->ref); return S_OK;
    }
    *ppv = NULL; return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE C_AddRef(ICredentialProviderCredential2 *This) { return (ULONG)InterlockedIncrement(&((Cred *)This)->ref); }
static ULONG STDMETHODCALLTYPE C_Release(ICredentialProviderCredential2 *This) {
    LONG r = InterlockedDecrement(&((Cred *)This)->ref);
    if (!r) { HeapFree(GetProcessHeap(), 0, This); InterlockedDecrement(&g_dllRefs); }
    return (ULONG)r;
}
static LRESULT CALLBACK ui_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_UPDATE_TILE) {
        wchar_t t[64];
        EnterCriticalSection(&g_cs); lstrcpynW(t, g_codeText, 64); LeaveCriticalSection(&g_cs);
        if (g_credEvents && g_credForEvents) ICredentialProviderCredentialEvents_SetFieldString(g_credEvents, g_credForEvents, F_CODE, t);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
static HRESULT STDMETHODCALLTYPE C_Advise(ICredentialProviderCredential2 *This, ICredentialProviderCredentialEvents *e) {
    if (g_credEvents) ICredentialProviderCredentialEvents_Release(g_credEvents);
    g_credEvents = e; if (e) ICredentialProviderCredentialEvents_AddRef(e);
    g_credForEvents = (ICredentialProviderCredential *)This;
    if (!g_uiWnd) {
        WNDCLASSW wc = { 0 }; wc.lpfnWndProc = ui_proc; wc.hInstance = g_hinst; wc.lpszClassName = L"WinPlaySignInUi";
        RegisterClassW(&wc);
        g_uiWnd = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, g_hinst, NULL);
    }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE C_UnAdvise(ICredentialProviderCredential2 *This) {
    (void)This;
    if (g_uiWnd) { DestroyWindow(g_uiWnd); g_uiWnd = NULL; }
    if (g_credEvents) { ICredentialProviderCredentialEvents_Release(g_credEvents); g_credEvents = NULL; }
    g_credForEvents = NULL;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE C_SetSelected(ICredentialProviderCredential2 *This, BOOL *autoLogon) {
    (void)This; if (autoLogon) *autoLogon = g_ready ? TRUE : FALSE; return S_OK;
}
static HRESULT STDMETHODCALLTYPE C_SetDeselected(ICredentialProviderCredential2 *This) { (void)This; return S_OK; }
static HRESULT STDMETHODCALLTYPE C_GetFieldState(ICredentialProviderCredential2 *This, DWORD id, CREDENTIAL_PROVIDER_FIELD_STATE *st, CREDENTIAL_PROVIDER_FIELD_INTERACTIVE_STATE *ist) {
    (void)This;
    if (id >= F_COUNT || !st || !ist) return E_INVALIDARG;
    *st = id == F_LABEL ? CPFS_HIDDEN : (id == F_HINT || id == F_CODE) ? CPFS_DISPLAY_IN_SELECTED_TILE : CPFS_DISPLAY_IN_BOTH;
    *ist = CPFIS_NONE;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE C_GetStringValue(ICredentialProviderCredential2 *This, DWORD id, LPWSTR *s) {
    (void)This;
    if (!s) return E_POINTER;
    if (id == F_TITLE || id == F_LABEL) *s = co_strdup(L"Controller Sign-in");
    else if (id == F_HINT) *s = co_strdup(state_get_fails() >= MAX_FAILS ? L"Locked after 3 wrong codes. Sign in another way once to turn it back on."
                                         : g_status[0] ? g_status : L"Press your D-pad code on the controller");
    else if (id == F_CODE) { EnterCriticalSection(&g_cs); *s = co_strdup(g_codeText); LeaveCriticalSection(&g_cs); }
    else return E_INVALIDARG;
    return *s ? S_OK : E_OUTOFMEMORY;
}
static int CALLBACK font_found(const LOGFONTW *lf, const TEXTMETRICW *tm, DWORD type, LPARAM p) { (void)lf; (void)tm; (void)type; *(BOOL *)p = TRUE; return 0; }
static BOOL have_font(const wchar_t *face) {
    HDC dc = GetDC(NULL); LOGFONTW lf = { 0 }; lstrcpynW(lf.lfFaceName, face, LF_FACESIZE); lf.lfCharSet = DEFAULT_CHARSET;
    BOOL found = FALSE;
    EnumFontFamiliesExW(dc, &lf, font_found, (LPARAM)&found, 0);
    ReleaseDC(NULL, dc);
    return found;
}
static HBITMAP make_image(void) {
    const int S = 144;             /* 2x Windows' recommended 72 px, so it stays sharp on high-DPI screens */
    BITMAPINFO bi; ZeroMemory(&bi, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = S; bi.bmiHeader.biHeight = -S;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bm) { DeleteDC(dc); return NULL; }
    HGDIOBJ old = SelectObject(dc, bm);
    RECT r = { 0, 0, S, S };
    FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
    const wchar_t *face = have_font(L"Segoe Fluent Icons") ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets";
    HFONT f = CreateFontW(-(S * 70 / 100), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, face);
    HGDIOBJ of = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(255, 255, 255));
    DrawTextW(dc, L"\xE7FC", 1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);       /* game controller */
    SelectObject(dc, of); DeleteObject(f);
    GdiFlush();
    /* thicken the lines to match the face / PIN icons: each pixel takes the brightest value within a small circle */
    DWORD *px = (DWORD *)bits;
    BYTE *src = (BYTE *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)S * S);
    if (src) {
        for (int i = 0; i < S * S; i++) src[i] = (BYTE)(px[i] & 0xFF);
        const int R = 2;
        for (int y = 0; y < S; y++) for (int x = 0; x < S; x++) {
            int m = 0;
            for (int dy = -R; dy <= R && m < 255; dy++) for (int dx = -R; dx <= R; dx++) {
                if (dx * dx + dy * dy > R * R) continue;
                int xx = x + dx, yy = y + dy;
                if (xx < 0 || yy < 0 || xx >= S || yy >= S) continue;
                if (src[yy * S + xx] > m) m = src[yy * S + xx];
            }
            px[y * S + x] = ((DWORD)m << 24) | ((DWORD)m << 16) | ((DWORD)m << 8) | (DWORD)m;   /* white, see-through by alpha (premultiplied) */
        }
        HeapFree(GetProcessHeap(), 0, src);
    }
    SelectObject(dc, old); DeleteDC(dc);
    return bm;
}
static HRESULT STDMETHODCALLTYPE C_GetBitmapValue(ICredentialProviderCredential2 *This, DWORD id, HBITMAP *bmp) {
    (void)This;
    if (id != F_IMAGE || !bmp) return E_INVALIDARG;
    *bmp = make_image();
    return *bmp ? S_OK : E_FAIL;
}
static HRESULT STDMETHODCALLTYPE C_GetCheckboxValue(ICredentialProviderCredential2 *This, DWORD id, BOOL *c, LPWSTR *l) { (void)This; (void)id; (void)c; (void)l; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE C_GetSubmitButtonValue(ICredentialProviderCredential2 *This, DWORD id, DWORD *adj) { (void)This; (void)id; (void)adj; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE C_GetComboBoxValueCount(ICredentialProviderCredential2 *This, DWORD id, DWORD *n, DWORD *sel) { (void)This; (void)id; (void)n; (void)sel; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE C_GetComboBoxValueAt(ICredentialProviderCredential2 *This, DWORD id, DWORD i, LPWSTR *s) { (void)This; (void)id; (void)i; (void)s; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE C_SetStringValue(ICredentialProviderCredential2 *This, DWORD id, LPCWSTR s) { (void)This; (void)id; (void)s; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE C_SetCheckboxValue(ICredentialProviderCredential2 *This, DWORD id, BOOL c) { (void)This; (void)id; (void)c; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE C_SetComboBoxSelectedValue(ICredentialProviderCredential2 *This, DWORD id, DWORD i) { (void)This; (void)id; (void)i; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE C_CommandLinkClicked(ICredentialProviderCredential2 *This, DWORD id) { (void)This; (void)id; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE C_GetSerialization(ICredentialProviderCredential2 *This, CREDENTIAL_PROVIDER_GET_SERIALIZATION_RESPONSE *resp,
                                                    CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION *cs, LPWSTR *status, CREDENTIAL_PROVIDER_STATUS_ICON *icon) {
    (void)This;
    if (!resp || !cs) return E_POINTER;
    if (status) *status = NULL;
    if (icon) *icon = CPSI_NONE;
    ZeroMemory(cs, sizeof *cs);
    if (!InterlockedExchange(&g_ready, 0)) {                  /* nothing entered yet */
        *resp = CPGSR_NO_CREDENTIAL_NOT_FINISHED;
        if (status) *status = co_strdup(L"Press your D-pad code on the controller");
        return S_OK;
    }
    Secret s;
    if (!load_secret(&s)) {
        *resp = CPGSR_NO_CREDENTIAL_FINISHED;
        if (status) *status = co_strdup(L"Controller Sign-in needs setting up again in WinPlay.");
        if (icon) *icon = CPSI_ERROR;
        return S_OK;
    }
    ULONG pkg = 0; BYTE *buf = NULL; DWORD len = 0;
    HRESULT hr = pack_logon(&s, g_cpus, &buf, &len);
    SecureZeroMemory(&s, sizeof s);
    if (SUCCEEDED(hr)) hr = negotiate_package(&pkg);
    if (FAILED(hr)) {
        if (buf) { SecureZeroMemory(buf, len); CoTaskMemFree(buf); }
        *resp = CPGSR_NO_CREDENTIAL_FINISHED;
        return hr;
    }
    cs->ulAuthenticationPackage = pkg;
    cs->clsidCredentialProvider = CLSID_WinPlaySignIn;
    cs->rgbSerialization = buf; cs->cbSerialization = len;
    *resp = CPGSR_RETURN_CREDENTIAL_FINISHED;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE C_ReportResult(ICredentialProviderCredential2 *This, NTSTATUS st, NTSTATUS sub, LPWSTR *status, CREDENTIAL_PROVIDER_STATUS_ICON *icon) {
    (void)This; (void)sub;
    if (status) *status = NULL;
    if (icon) *icon = CPSI_NONE;
    if (st != 0) {   /* most likely your Windows password changed since setup */
        lstrcpynW(g_status, L"Windows didn't accept the saved password. Did it change? Run Controller Sign-in setup again.", 160);
        if (status) *status = co_strdup(g_status);
        if (icon) *icon = CPSI_ERROR;
    } else g_status[0] = 0;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE C_GetUserSid(ICredentialProviderCredential2 *This, LPWSTR *sid) {
    (void)This;
    if (!sid) return E_POINTER;
    wchar_t buf[200]; DWORD sz = sizeof buf;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, KEY_SIGNIN, L"Sid", RRF_RT_REG_SZ, NULL, buf, &sz) != ERROR_SUCCESS) { *sid = NULL; return S_FALSE; }
    *sid = co_strdup(buf);
    return *sid ? S_OK : E_OUTOFMEMORY;
}
static ICredentialProviderCredential2Vtbl g_credVtbl = {
    C_QueryInterface, C_AddRef, C_Release, C_Advise, C_UnAdvise, C_SetSelected, C_SetDeselected, C_GetFieldState,
    C_GetStringValue, C_GetBitmapValue, C_GetCheckboxValue, C_GetSubmitButtonValue, C_GetComboBoxValueCount,
    C_GetComboBoxValueAt, C_SetStringValue, C_SetCheckboxValue, C_SetComboBoxSelectedValue, C_CommandLinkClicked,
    C_GetSerialization, C_ReportResult, C_GetUserSid
};

/* ------------------------------------------------------------------ the provider */
typedef struct { ICredentialProvider iface; volatile LONG ref; BOOL running; Cred *cred; } Provider;

static HRESULT STDMETHODCALLTYPE P_QueryInterface(ICredentialProvider *This, REFIID riid, void **ppv) {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown_) || IsEqualIID(riid, &IID_ICredentialProvider_)) {
        *ppv = This; ICredentialProvider_AddRef(This); return S_OK;
    }
    *ppv = NULL; return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE P_AddRef(ICredentialProvider *This) { return (ULONG)InterlockedIncrement(&((Provider *)This)->ref); }
static ULONG STDMETHODCALLTYPE P_Release(ICredentialProvider *This) {
    Provider *p = (Provider *)This;
    LONG r = InterlockedDecrement(&p->ref);
    if (r == 0) {
        if (p->running) worker_stop();
        if (p->cred) C_Release(&p->cred->iface);
        HeapFree(GetProcessHeap(), 0, p);
        InterlockedDecrement(&g_dllRefs);
    }
    return (ULONG)r;
}
static HRESULT STDMETHODCALLTYPE P_SetUsageScenario(ICredentialProvider *This, CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus, DWORD flags) {
    (void)flags;
    Provider *p = (Provider *)This;
    if (cpus != CPUS_LOGON && cpus != CPUS_UNLOCK_WORKSTATION) return E_NOTIMPL;
    DWORD sz = 0;   /* only once WinPlay's setup has stored a code */
    if (RegGetValueW(HKEY_LOCAL_MACHINE, KEY_SIGNIN, L"Data", RRF_RT_REG_BINARY, NULL, NULL, &sz) != ERROR_SUCCESS || !sz) return E_NOTIMPL;
    g_cpus = cpus;
    if (!p->cred) {
        Cred *c = (Cred *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *c);
        if (!c) return E_OUTOFMEMORY;
        c->iface.lpVtbl = &g_credVtbl; c->ref = 1; InterlockedIncrement(&g_dllRefs);
        p->cred = c;
    }
    InterlockedExchange(&g_ready, 0);
    if (!p->running) { p->running = TRUE; worker_start(); }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE P_SetSerialization(ICredentialProvider *This, const CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION *s) { (void)This; (void)s; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE P_Advise(ICredentialProvider *This, ICredentialProviderEvents *e, UINT_PTR ctx) {
    (void)This;
    EnterCriticalSection(&g_cs);
    if (g_events) ICredentialProviderEvents_Release(g_events);
    g_events = e; g_adviseCtx = ctx; if (e) ICredentialProviderEvents_AddRef(e);
    LeaveCriticalSection(&g_cs);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE P_UnAdvise(ICredentialProvider *This) {
    (void)This;
    EnterCriticalSection(&g_cs);
    if (g_events) ICredentialProviderEvents_Release(g_events);
    g_events = NULL; g_adviseCtx = 0;
    LeaveCriticalSection(&g_cs);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE P_GetFieldDescriptorCount(ICredentialProvider *This, DWORD *n) { (void)This; if (!n) return E_POINTER; *n = F_COUNT; return S_OK; }
static HRESULT STDMETHODCALLTYPE P_GetFieldDescriptorAt(ICredentialProvider *This, DWORD i, CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR **d) {
    (void)This;
    if (!d) return E_POINTER;
    *d = NULL;
    if (i >= F_COUNT) return E_INVALIDARG;
    CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR *fd = (CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR *)CoTaskMemAlloc(sizeof *fd);
    if (!fd) return E_OUTOFMEMORY;
    ZeroMemory(fd, sizeof *fd);
    fd->dwFieldID = i;
    fd->cpft = i == F_TITLE ? CPFT_LARGE_TEXT : (i == F_HINT || i == F_CODE || i == F_LABEL) ? CPFT_SMALL_TEXT : CPFT_TILE_IMAGE;
    if (i == F_IMAGE) fd->guidFieldType = CPFG_LOGO_;
    if (i == F_LABEL) fd->guidFieldType = CPFG_LABEL_;
    fd->pszLabel = co_strdup(i == F_IMAGE ? L"Controller Sign-in" : L"");
    *d = fd;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE P_GetCredentialCount(ICredentialProvider *This, DWORD *count, DWORD *def, BOOL *autoLogon) {
    Provider *p = (Provider *)This;
    if (!count || !def || !autoLogon) return E_POINTER;
    BOOL show = p->cred && (g_padConnected || g_ready);       /* only while a controller is connected */
    *count = show ? 1 : 0;
    *def = show ? 0 : CREDENTIAL_PROVIDER_NO_DEFAULT;
    *autoLogon = show && g_ready;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE P_GetCredentialAt(ICredentialProvider *This, DWORD i, ICredentialProviderCredential **c) {
    Provider *p = (Provider *)This;
    if (!c) return E_POINTER;
    *c = NULL;
    if (i != 0 || !p->cred) return E_INVALIDARG;
    C_AddRef(&p->cred->iface);
    *c = (ICredentialProviderCredential *)&p->cred->iface;
    return S_OK;
}
static ICredentialProviderVtbl g_providerVtbl = {
    P_QueryInterface, P_AddRef, P_Release, P_SetUsageScenario, P_SetSerialization, P_Advise, P_UnAdvise,
    P_GetFieldDescriptorCount, P_GetFieldDescriptorAt, P_GetCredentialCount, P_GetCredentialAt
};

/* ------------------------------------------------------------------ class factory + DLL exports */
typedef struct { IClassFactory iface; } Factory;
static HRESULT STDMETHODCALLTYPE F_QueryInterface(IClassFactory *This, REFIID riid, void **ppv) {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown_) || IsEqualIID(riid, &IID_IClassFactory_)) { *ppv = This; return S_OK; }
    *ppv = NULL; return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE F_AddRef(IClassFactory *This) { (void)This; InterlockedIncrement(&g_dllRefs); return 2; }
static ULONG STDMETHODCALLTYPE F_Release(IClassFactory *This) { (void)This; InterlockedDecrement(&g_dllRefs); return 1; }
static HRESULT STDMETHODCALLTYPE F_CreateInstance(IClassFactory *This, IUnknown *outer, REFIID riid, void **ppv) {
    (void)This;
    if (!ppv) return E_POINTER;
    *ppv = NULL;
    if (outer) return CLASS_E_NOAGGREGATION;
    Provider *p = (Provider *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *p);
    if (!p) return E_OUTOFMEMORY;
    p->iface.lpVtbl = &g_providerVtbl; p->ref = 1;
    InterlockedIncrement(&g_dllRefs);
    HRESULT hr = P_QueryInterface(&p->iface, riid, ppv);
    P_Release(&p->iface);
    return hr;
}
static HRESULT STDMETHODCALLTYPE F_LockServer(IClassFactory *This, BOOL lock) {
    (void)This; if (lock) InterlockedIncrement(&g_dllRefs); else InterlockedDecrement(&g_dllRefs); return S_OK;
}
static IClassFactoryVtbl g_factoryVtbl = { F_QueryInterface, F_AddRef, F_Release, F_CreateInstance, F_LockServer };
static Factory g_factory = { { &g_factoryVtbl } };

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void **ppv) {
    if (!ppv) return E_POINTER;
    *ppv = NULL;
    if (!IsEqualCLSID(clsid, &CLSID_WinPlaySignIn)) return CLASS_E_CLASSNOTAVAILABLE;
    return F_QueryInterface(&g_factory.iface, riid, ppv);
}
HRESULT WINAPI DllCanUnloadNow(void) { return g_dllRefs > 0 ? S_FALSE : S_OK; }

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r) {
    (void)r;
    if (reason == DLL_PROCESS_ATTACH) { g_hinst = h; InitializeCriticalSection(&g_cs); DisableThreadLibraryCalls(h); }
    return TRUE;
}
