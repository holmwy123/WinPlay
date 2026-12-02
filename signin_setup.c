/* WinPlay: setting up Controller Sign-in (runs as administrator: "WinPlay.exe --signin-setup").
 * Stores your Windows PIN + D-pad code (encrypted, SYSTEM/administrators only), copies the sign-in plug-in
 * (WinPlaySignIn.dll) into Windows and registers it. "Turn off" removes all of it again. */
#include <windows.h>
#include <sddl.h>
#define SECURITY_WIN32
#include <security.h>
#include <wincrypt.h>
#include <stdio.h>
#include <wchar.h>

#define KEY_SIGNIN  L"SOFTWARE\\WinPlay\\SignIn"
#define KEY_STATE   L"SOFTWARE\\WinPlay\\SignInState"
#define CLSID_STR   L"{6A8F1C3E-2B7D-4E5A-9C1F-0D3B5E7A9C21}"
#define KEY_CP      L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Authentication\\Credential Providers\\" CLSID_STR
#define KEY_CLSID   L"SOFTWARE\\Classes\\CLSID\\" CLSID_STR

/* ---- after you're signed in, the 3-strikes lock is lifted (called by WinPlay at start-up) ---- */
void signin_reset_fails(void) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, KEY_STATE, 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) {
        DWORD z = 0; RegSetValueExW(k, L"Fails", 0, REG_DWORD, (const BYTE *)&z, sizeof z); RegCloseKey(k);
    }
}
int signin_is_on(void) {
    DWORD sz = 0;
    return RegGetValueW(HKEY_LOCAL_MACHINE, KEY_SIGNIN, L"Data", RRF_RT_REG_BINARY, NULL, NULL, &sz) == ERROR_SUCCESS && sz > 0;
}

/* ---- controller (XInput) ---- */
typedef struct { WORD wButtons; BYTE lt, rt; SHORT lx, ly, rx, ry; } XGamepad;
typedef struct { DWORD packet; XGamepad pad; } XState;
typedef DWORD (WINAPI *PFN_XGet)(DWORD, XState *);
static PFN_XGet xget;

/* ---- the window ---- */
static HWND hw, hPin, hCode, hStatus, hSave, hOff;
static HFONT fTitle, fText, fCode;
static BYTE code1[4], code2[4]; static int n1, n2, phase;    /* phase 0 first entry, 1 confirm, 2 done */
static WORD prevBtn[4]; static BOOL padSeen[4];

static void set_status(const wchar_t *s) { SetWindowTextW(hStatus, s); }
static void show_code(void) {
    static const wchar_t *arrow[5] = { L"•", L"↑", L"↓", L"←", L"→" };
    wchar_t buf[128] = L"";
    BYTE *c = phase == 1 ? code2 : code1; int n = phase == 1 ? n2 : n1;
    if (phase == 2) { c = code1; n = 4; }
    for (int i = 0; i < 4; i++) { wcscat(buf, i < n ? arrow[c[i]] : L"_"); if (i < 3) wcscat(buf, L"   "); }
    SetWindowTextW(hCode, buf);
    set_status(phase == 0 ? L"Press your 4 D-pad directions on the controller." :
               phase == 1 ? L"Now press the same 4 again to confirm." :
                            L"Code set. Type your Windows password below, then Save.");
}

static BOOL write_secure_key(const wchar_t *path, const wchar_t *sddl, HKEY *out) {
    PSECURITY_DESCRIPTOR sd = NULL; SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, FALSE };
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, NULL)) return FALSE;
    sa.lpSecurityDescriptor = sd;
    LONG r = RegCreateKeyExW(HKEY_LOCAL_MACHINE, path, 0, NULL, 0, KEY_ALL_ACCESS, &sa, out, NULL);
    if (r == ERROR_SUCCESS) RegSetKeySecurity(*out, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, sd);
    LocalFree(sd);
    return r == ERROR_SUCCESS;
}

/* copy the plug-in into Windows under a fresh name each time, so an update never fights the copy the
   sign-in screen still has open; the old one is cleaned up at the next restart */
static BOOL install_dll(wchar_t *dst, int cap) {
    wchar_t src[MAX_PATH], sys[MAX_PATH];
    GetModuleFileNameW(NULL, src, MAX_PATH);
    wchar_t *sl = wcsrchr(src, L'\\'); if (!sl) return FALSE;
    wcscpy(sl + 1, L"WinPlaySignIn.dll");
    if (GetFileAttributesW(src) == INVALID_FILE_ATTRIBUTES) return FALSE;
    GetSystemDirectoryW(sys, MAX_PATH);
    swprintf(dst, cap, L"%ls\\WinPlaySignIn-%llu.dll", sys, (unsigned long long)GetTickCount64());
    return CopyFileW(src, dst, FALSE);
}
static void remove_old_dll(const wchar_t *keep) {
    wchar_t old[MAX_PATH]; DWORD sz = sizeof old;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, KEY_CLSID L"\\InprocServer32", NULL, RRF_RT_REG_SZ, NULL, old, &sz) == ERROR_SUCCESS &&
        (!keep || _wcsicmp(old, keep) != 0)) {
        if (!DeleteFileW(old)) MoveFileExW(old, NULL, MOVEFILE_DELAY_UNTIL_REBOOT);
    }
}

/* WinPlay was updated: if the sign-in plug-in next to it changed, put the new one into Windows (needs admin).
   Returns 1 done / nothing to do, 0 needs admin. */
static BOOL same_file(const wchar_t *a, const wchar_t *b) {
    HANDLE fa = CreateFileW(a, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    HANDLE fb = CreateFileW(b, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    BOOL same = FALSE;
    if (fa != INVALID_HANDLE_VALUE && fb != INVALID_HANDLE_VALUE) {
        static BYTE ba[65536], bb[65536]; DWORD na, nb;
        same = TRUE;
        for (;;) {
            if (!ReadFile(fa, ba, sizeof ba, &na, NULL) || !ReadFile(fb, bb, sizeof bb, &nb, NULL) || na != nb || memcmp(ba, bb, na)) { same = FALSE; break; }
            if (!na) break;
        }
    }
    if (fa != INVALID_HANDLE_VALUE) CloseHandle(fa);
    if (fb != INVALID_HANDLE_VALUE) CloseHandle(fb);
    return same;
}
int signin_refresh_dll(int elevated) {
    if (!signin_is_on()) return 1;
    wchar_t cur[MAX_PATH], src[MAX_PATH]; DWORD sz = sizeof cur;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, KEY_CLSID L"\\InprocServer32", NULL, RRF_RT_REG_SZ, NULL, cur, &sz) != ERROR_SUCCESS) return 1;
    GetModuleFileNameW(NULL, src, MAX_PATH);
    wchar_t *sl = wcsrchr(src, L'\\'); if (!sl) return 1;
    wcscpy(sl + 1, L"WinPlaySignIn.dll");
    if (GetFileAttributesW(src) == INVALID_FILE_ATTRIBUTES || same_file(src, cur)) return 1;
    if (!elevated) return 0;
    wchar_t dll[MAX_PATH]; HKEY k;
    if (!install_dll(dll, MAX_PATH)) return 1;
    remove_old_dll(dll);
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, KEY_CLSID L"\\InprocServer32", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &k, NULL) == ERROR_SUCCESS) {
        RegSetValueExW(k, NULL, 0, REG_SZ, (const BYTE *)dll, (DWORD)((wcslen(dll) + 1) * 2)); RegCloseKey(k);
    }
    return 1;
}

static void do_save(void) {
    wchar_t pin[256]; GetWindowTextW(hPin, pin, 256);
    if (phase != 2) { set_status(L"Set your D-pad code first (press 4 directions, twice)."); return; }
    if (!pin[0]) { set_status(L"Type your Windows password first."); SetFocus(hPin); return; }
    /* who you are: DOMAIN\user (for a Microsoft account this is the PC name and your local account name) */
    wchar_t sam[512]; ULONG samLen = 512;
    if (!GetUserNameExW(NameSamCompatible, sam, &samLen)) { set_status(L"Couldn't read your account name."); return; }
    wchar_t *bs = wcschr(sam, L'\\'); if (!bs) { set_status(L"Couldn't read your account name."); return; }
    *bs = 0; const wchar_t *dom = sam, *usr = bs + 1;
    /* check the password with Windows now, so a typo can't break the sign-in screen */
    HANDLE tok = NULL;
    if (!LogonUserW(usr, dom, pin, LOGON32_LOGON_INTERACTIVE, LOGON32_PROVIDER_DEFAULT, &tok)) {
        SecureZeroMemory(pin, sizeof pin);
        set_status(L"Windows says that password isn't right. Use your account password (for a Microsoft account, its password), not the PIN.");
        SetFocus(hPin); return;
    }
    wchar_t *sidStr = NULL;
    { BYTE tu[256]; DWORD n = 0;
      if (GetTokenInformation(tok, TokenUser, tu, sizeof tu, &n)) ConvertSidToStringSidW(((TOKEN_USER *)tu)->User.Sid, &sidStr); }
    CloseHandle(tok);
    /* the secret: 'W', 2, code, domain\0 user\0 password\0, encrypted by Windows for this PC */
    BYTE plain[6 + 800 * sizeof(wchar_t)]; size_t pl = 6;
    plain[0] = 'W'; plain[1] = 2; memcpy(plain + 2, code1, 4);
    const wchar_t *parts[3] = { dom, usr, pin };
    for (int i = 0; i < 3; i++) { size_t b = (wcslen(parts[i]) + 1) * sizeof(wchar_t); memcpy(plain + pl, parts[i], b); pl += b; }
    DATA_BLOB in = { (DWORD)pl, plain }, out = { 0, NULL };
    BOOL ok = CryptProtectData(&in, L"WinPlay Controller Sign-in", NULL, NULL, NULL,
                               CRYPTPROTECT_LOCAL_MACHINE | CRYPTPROTECT_UI_FORBIDDEN, &out);
    SecureZeroMemory(plain, sizeof plain); SecureZeroMemory(pin, sizeof pin);
    if (!ok) { set_status(L"Couldn't protect the PIN. Nothing was saved."); return; }
    HKEY k;
    /* SYSTEM and administrators only */
    if (!write_secure_key(KEY_SIGNIN, L"D:P(A;OICI;GA;;;SY)(A;OICI;GA;;;BA)", &k)) {
        LocalFree(out.pbData); set_status(L"Couldn't save (WinPlay needs administrator rights for this)."); return;
    }
    RegSetValueExW(k, L"Data", 0, REG_BINARY, out.pbData, out.cbData);
    if (sidStr) { RegSetValueExW(k, L"Sid", 0, REG_SZ, (const BYTE *)sidStr, (DWORD)((wcslen(sidStr) + 1) * 2)); LocalFree(sidStr); }
    RegCloseKey(k);
    SecureZeroMemory(out.pbData, out.cbData); LocalFree(out.pbData);
    /* the wrong-tries counter: the sign-in screen (SYSTEM) counts, you (signed in) reset it */
    if (write_secure_key(KEY_STATE, L"D:P(A;OICI;GA;;;SY)(A;OICI;GA;;;BA)(A;OICI;KRKW;;;AU)", &k)) {
        DWORD z = 0; RegSetValueExW(k, L"Fails", 0, REG_DWORD, (const BYTE *)&z, sizeof z); RegCloseKey(k);
    }
    /* the plug-in itself */
    wchar_t dll[MAX_PATH];
    if (!install_dll(dll, MAX_PATH)) { set_status(L"Saved, but WinPlaySignIn.dll is missing next to WinPlay.exe. Reinstall WinPlay."); return; }
    remove_old_dll(dll);
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, KEY_CLSID, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &k, NULL) == ERROR_SUCCESS) {
        const wchar_t *nm = L"WinPlay Controller Sign-in";
        RegSetValueExW(k, NULL, 0, REG_SZ, (const BYTE *)nm, (DWORD)((wcslen(nm) + 1) * 2)); RegCloseKey(k);
    }
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, KEY_CLSID L"\\InprocServer32", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &k, NULL) == ERROR_SUCCESS) {
        RegSetValueExW(k, NULL, 0, REG_SZ, (const BYTE *)dll, (DWORD)((wcslen(dll) + 1) * 2));
        const wchar_t *tm = L"Apartment"; RegSetValueExW(k, L"ThreadingModel", 0, REG_SZ, (const BYTE *)tm, (DWORD)((wcslen(tm) + 1) * 2));
        RegCloseKey(k);
    }
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, KEY_CP, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &k, NULL) == ERROR_SUCCESS) {
        const wchar_t *nm = L"WinPlay Controller Sign-in";
        RegSetValueExW(k, NULL, 0, REG_SZ, (const BYTE *)nm, (DWORD)((wcslen(nm) + 1) * 2)); RegCloseKey(k);
    }
    SetWindowTextW(hPin, L"");
    set_status(L"On. Lock the PC (Win+L): with a controller connected, Controller Sign-in shows up. Press your code.");
}

static void do_remove(void) {
    remove_old_dll(NULL);
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, KEY_CP);
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, KEY_CLSID);
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, KEY_SIGNIN);
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, KEY_STATE);
    set_status(L"Turned off. The normal Windows sign-in is all that's left.");
}

static void poll_pad(void) {
    if (!xget || GetForegroundWindow() != hw) return;
    for (int i = 0; i < 4; i++) {
        XState st;
        if (xget((DWORD)i, &st) != ERROR_SUCCESS) { padSeen[i] = FALSE; continue; }
        WORD b = st.pad.wButtons;
        if (!padSeen[i]) { padSeen[i] = TRUE; prevBtn[i] = b; continue; }
        WORD p = (WORD)(b & ~prevBtn[i]); prevBtn[i] = b;
        int d = (p & 1) ? 1 : (p & 2) ? 2 : (p & 4) ? 3 : (p & 8) ? 4 : 0;
        if (!d) continue;
        if (phase == 0) { code1[n1++] = (BYTE)d; if (n1 == 4) { phase = 1; n2 = 0; } }
        else if (phase == 1) {
            code2[n2++] = (BYTE)d;
            if (n2 == 4) {
                if (memcmp(code1, code2, 4) == 0) phase = 2;
                else { phase = 0; n1 = 0; show_code(); set_status(L"Those didn't match. Start again: press your 4 directions."); return; }
            }
        } else { phase = 0; n1 = 0; code1[n1++] = (BYTE)d; }     /* pressing again after it's set: re-record */
        show_code();
    }
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_COMMAND:
        if (LOWORD(w) == 1) do_save();
        else if (LOWORD(w) == 2) { if (MessageBoxW(h, L"Turn off Controller Sign-in and remove it from Windows?", L"WinPlay", MB_YESNO | MB_ICONQUESTION) == IDYES) do_remove(); }
        else if (LOWORD(w) == 3) DestroyWindow(h);
        else if (LOWORD(w) == 4) { phase = 0; n1 = n2 = 0; show_code(); }
        return 0;
    case WM_TIMER: poll_pad(); return 0;
    case WM_CTLCOLORSTATIC: { HDC dc = (HDC)w; SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(230, 232, 240)); return (LRESULT)GetStockObject(BLACK_BRUSH); }
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int signin_setup_run(void) {
    signin_refresh_dll(1);     /* opening setup (as admin) also puts an updated plug-in into Windows */
    HMODULE xi = LoadLibraryW(L"xinput1_4.dll");
    if (xi) xget = (PFN_XGet)(void *)GetProcAddress(xi, "XInputGetState");
    HDC sdc = GetDC(NULL); float s = GetDeviceCaps(sdc, LOGPIXELSX) / 96.f; ReleaseDC(NULL, sdc);
    #define S(v) ((int)((v) * s))
    fTitle = CreateFontW(-S(26), 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    fText = CreateFontW(-S(15), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    fCode = CreateFontW(-S(40), 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    WNDCLASSW wc = { 0 }; wc.lpfnWndProc = wndproc; wc.hInstance = GetModuleHandleW(NULL);
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH); wc.lpszClassName = L"WinPlaySignInSetup";
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW); wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
    RegisterClassW(&wc);
    int W = S(560), H = S(470);
    RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    hw = CreateWindowExW(0, wc.lpszClassName, L"WinPlay Controller Sign-in", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                         (wa.left + wa.right - W) / 2, (wa.top + wa.bottom - H) / 2, W, H, NULL, NULL, wc.hInstance, NULL);
    HWND c;
    #define LABEL(txt, x, y, w, h, f) (c = CreateWindowW(L"STATIC", txt, WS_CHILD | WS_VISIBLE, S(x), S(y), S(w), S(h), hw, NULL, NULL, NULL), SendMessageW(c, WM_SETFONT, (WPARAM)(f), 0), c)
    LABEL(L"Controller Sign-in", 24, 16, 500, 36, fTitle);
    LABEL(L"Unlock the sign-in screen with a D-pad code. The normal Windows sign-in always stays too. "
          L"3 wrong codes in a row turn the code off until you've signed in normally.", 24, 56, 510, 60, fText);
    LABEL(L"1.  Your D-pad code (press it on the controller, then again to confirm):", 24, 124, 510, 22, fText);
    hCode = LABEL(L"", 24, 150, 380, 56, fCode);
    c = CreateWindowW(L"BUTTON", L"Start over", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, S(410), S(162), S(120), S(34), hw, (HMENU)4, NULL, NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)fText, 0);
    LABEL(L"2.  Your Windows account password (not the PIN; for a Microsoft account, its password):", 24, 222, 510, 22, fText);
    hPin = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_PASSWORD | ES_AUTOHSCROLL,
                           S(24), S(248), S(320), S(32), hw, NULL, NULL, NULL);
    SendMessageW(hPin, WM_SETFONT, (WPARAM)fText, 0);
    hStatus = LABEL(L"", 24, 290, 510, 64, fText);
    hSave = CreateWindowW(L"BUTTON", signin_is_on() ? L"Save (replace code)" : L"Save and turn on", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                          S(24), S(360), S(190), S(40), hw, (HMENU)1, NULL, NULL);
    hOff = CreateWindowW(L"BUTTON", L"Turn off", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, S(226), S(360), S(130), S(40), hw, (HMENU)2, NULL, NULL);
    c = CreateWindowW(L"BUTTON", L"Close", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, S(400), S(360), S(130), S(40), hw, (HMENU)3, NULL, NULL);
    SendMessageW(hSave, WM_SETFONT, (WPARAM)fText, 0); SendMessageW(hOff, WM_SETFONT, (WPARAM)fText, 0); SendMessageW(c, WM_SETFONT, (WPARAM)fText, 0);
    EnableWindow(hOff, signin_is_on());
    show_code();
    if (!xget) set_status(L"No controller support found on this PC.");
    ShowWindow(hw, SW_SHOW); SetForegroundWindow(hw);
    SetTimer(hw, 1, 16, NULL);
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (!IsDialogMessageW(hw, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    SecureZeroMemory(code1, 4); SecureZeroMemory(code2, 4);
    return 0;
}
