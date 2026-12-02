/*
 * PadPilot - drive Windows with an Xbox controller.
 *
 *  - Mouse mode: left stick moves the pointer, right stick scrolls.
 *  - Controller-friendly on-screen keyboard and PIN pad.
 *  - Steps aside automatically while a game is in front.
 *
 *  - Console-style game library (launcher.c), opened with the Home button.
 *  - Any controller via SDL3: Xbox, PlayStation (incl. touchpad), Switch, generic.
 *
 * Plain Win32 + SDL3. No runtime, no frameworks.
 */
#define WIN32_LEAN_AND_MEAN
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define COBJMACROS
#include <windows.h>
#include <psapi.h>
#include <sddl.h>
#include <dwmapi.h>
#include <ole2.h>
#include <uiautomationclient.h>
#include <shellapi.h>
#include <shlobj.h>
#include <exdisp.h>
#include <shldisp.h>
#include <shlguid.h>
#include <servprov.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <evntrace.h>
#include <evntcons.h>
#include <xinput.h>
#include <math.h>
#include <stdlib.h>
#include <wchar.h>
#include <wctype.h>
#include <stdio.h>
#include <stdarg.h>
#include <ctype.h>
#include <SDL3/SDL.h>
#include "launcher.h"
#include "library.h"
#include "accounts.h"
#include "update.h"
#include "version.h"

#define APP_NAME      L"WinPlay"    /* start-up entry / task name */
static wchar_t g_appName[32] = L"WinPlay";   /* the name you see: WinPlay or Consolify (Settings > App Name) */
#define APP_VERSION   L"2.0"
#define WM_TRAY       (WM_APP + 1)
#define IDI_APP       1

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

/* ------------------------------------------------------------------ */
/*  Small helpers                                                      */
/* ------------------------------------------------------------------ */
static float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
static float lerpf(float a, float b, float t) { return a + (b - a) * t; }
static double now_s(void) {
    static LARGE_INTEGER f; LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}

/* ------------------------------------------------------------------ */
/*  Settings                                                           */
/* ------------------------------------------------------------------ */
typedef struct {
    float speed, precision, deadzone, curve;
    int   leftStickMouse;
    float scrollSpeed; int scrollInvert;
    int   mouseAtStartup, notifications, launcherAtStartup, runAsAdmin, pauseBehindMenus, checkUpdates;
    float touchSpeed, hideAfter;
    int   autoKeyboard;
    int   homeLayout;
    int   homeInGames;
    int   consoleLoading;
    int   consoleLoadingZoom;
    float haptics;
    wchar_t quickAppPath[MAX_PATH], quickAppName[64];
    wchar_t sgdbKey[128];
    wchar_t gameExes[2048], gameFolders[2048], notGames[2048], controllerApps[1024];
} Config;

static Config  cfg;
static wchar_t g_iniPath[MAX_PATH];

static const char *DEFAULT_INI =
"; WinPlay settings\r\n"
"; Save this file, then right-click the WinPlay tray icon and choose \"Reload settings\".\r\n"
"\r\n"
"[Mouse]\r\n"
"; Pointer speed at full stick tilt (pixels per second at 100% display scaling)\r\n"
"Speed=1500\r\n"
"; How much holding LT slows the pointer for precise aiming (0.1 - 1.0)\r\n"
"PrecisionFactor=0.3\r\n"
"; Stick deadzone (0.05 - 0.4). Raise it if the pointer drifts on its own.\r\n"
"Deadzone=0.15\r\n"
"; Response curve. 1 = linear, higher = finer control near the centre\r\n"
"Curve=2.2\r\n"
"; Hide the pointer after this many seconds without controller input (0 = never hide)\r\n"
"HideAfterSeconds=5\r\n"
"; 1 = left stick moves the mouse, right stick scrolls. 0 = swap them.\r\n"
"LeftStickMouse=1\r\n"
"\r\n"
"[Keyboard]\r\n"
"; 1 = the keyboard pops up when you click a text box with the controller\r\n"
"AutoShow=1\r\n"
"\r\n"
"[InGame]\r\n"
"; 1 = pressing Home during a game opens the quick menu (resume, quit game, mouse mode, library).\r\n"
"; Set to 0 if you'd rather Home only open Steam's overlay or the Xbox Game Bar.\r\n"
"HomeOpensQuickMenu=1\r\n"
"; 1 = a game's small loading window is shown zoomed up on black (no desktop peeking through), like a console\r\n"
"ConsoleLoading=1\r\n"
"; 1 = zoom the loading window up to fill the screen. 0 = keep it sharp at its own size, centred on black\r\n"
"ConsoleLoadingZoom=1\r\n"
"\r\n"
"[Haptics]\r\n"
"; Little controller buzzes when you move around menus. 0 = off, 1 = normal, 2 = strong\r\n"
"Strength=1\r\n"
"\r\n"
"[Shortcuts]\r\n"
"; LB + RB + LT + RT together opens this app (anywhere, even in games). Leave QuickAppPath empty\r\n"
"; to find G-Helper automatically, or point it at any program.\r\n"
"QuickAppName=G-Helper\r\n"
"QuickAppPath=\r\n"
"\r\n"
"[Scroll]\r\n"
"Speed=1.0\r\n"
"Invert=0\r\n"
"\r\n"
"[General]\r\n"
"; The name shown everywhere: WinPlay or Consolify\r\n"
"AppName=WinPlay\r\n"
"MouseModeAtStartup=1\r\n"
"ShowNotifications=1\r\n"
"; 1 = now and then look at WinPlay's GitHub releases and fetch a newer WinPlay.exe (checked against GitHub's SHA-256).\r\n"
"; It switches in when you're not in a game. 0 = never go online for updates.\r\n"
"CheckForUpdates=1\r\n"
"\r\n"
"[Games]\r\n"
"; WinPlay steps aside while any of these are in front, so your games get the controller.\r\n"
"; If a game isn't detected, add its .exe name here, separated with ;  e.g. GameExes=Overwatch.exe;javaw.exe\r\n"
"GameExes=\r\n"
"; Any program inside one of these folders counts as a game\r\n"
"GameFolders=\\steamapps\\common\\;\\epic games\\;\\xboxgames\\;\\gog games\\;\\gog galaxy\\games\\;\\riot games\\;\\ea games\\;\\ubisoft game launcher\\games\\;\\battle.net\\games\\;\\amazon games\\library\\\r\n"
"; Programs that are never treated as games (launchers, browsers, video players)\r\n"
"NotGames=epicgameslauncher.exe;epicwebhelper.exe;riotclientservices.exe;riotclientux.exe;riotclientuxrender.exe;steam.exe;steamwebhelper.exe;eadesktop.exe;upc.exe;galaxyclient.exe;chrome.exe;msedge.exe;firefox.exe;brave.exe;opera.exe;vivaldi.exe;vlc.exe;mpc-hc64.exe;explorer.exe;applicationframehost.exe\r\n"
"; Apps with their own controller menus - WinPlay steps aside for these too\r\n"
"ControllerApps=xboxpcapp.exe;playnite.fullscreenapp.exe\r\n"
"\r\n"
"[Launcher]\r\n"
"; 1 = open the game library as soon as WinPlay starts. 0 = only when you ask for it\r\n"
"; (Home, or tap View + Menu together). Nothing ever pops up without a controller connected.\r\n"
"OpenAtStartup=0\r\n"
"\r\n"
"[Art]\r\n"
"; Free key from steamgriddb.com (sign in, then Profile > Preferences > API). Adds cover art for non-Steam games.\r\n"
"SteamGridDBKey=\r\n"
"\r\n"
"[Touchpad]\r\n"
"; PlayStation touchpad pointer speed (pixels for a full swipe across the pad)\r\n"
"Speed=1400\r\n"
"\r\n"
"[Xbox]\r\n"
"; Xbox app / Game Pass games are found in X:\\XboxGames on every drive. If you picked a different\r\n"
"; install folder in the Xbox app, add it here (separate several with ;)  e.g. ExtraFolders=D:\\Games\r\n"
"ExtraFolders=\r\n"
"; Xbox games you own but haven't installed (separate with ;). They show in the library and\r\n"
"; open in the Xbox app so you can install them.  e.g. OwnedGames=Forza Horizon 5;Microsoft Flight Simulator 2024\r\n"
"OwnedGames=\r\n"
"\r\n"
"[Library]\r\n"
"; Add any game or program that isn't found automatically, one per line:\r\n"
"; Minecraft=C:\\XboxGames\\Minecraft Launcher\\Content\\Minecraft.exe\r\n";

/* Updates never overwrite your settings file. Instead, any option that's new in this version
   (anything in DEFAULT_INI that your file doesn't have yet) is added with its default value.
   Values you've already set are never touched. */
static void add_missing_settings(void) {
    char sec[64] = ""; const char *p = DEFAULT_INI;
    while (*p) {
        const char *e = strstr(p, "\r\n"); size_t n = e ? (size_t)(e - p) : strlen(p);
        char line[2048]; if (n >= sizeof line) n = sizeof line - 1;
        memcpy(line, p, n); line[n] = 0;
        if (line[0] == '[') {
            char *c = strchr(line, ']'); if (c) { *c = 0; strncpy(sec, line + 1, sizeof sec - 1); sec[sizeof sec - 1] = 0; }
        } else if (line[0] && line[0] != ';' && sec[0]) {
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = 0;
                wchar_t ws[64], wk[128], wv[2048], cur[4];
                MultiByteToWideChar(CP_UTF8, 0, sec, -1, ws, 64);
                MultiByteToWideChar(CP_UTF8, 0, line, -1, wk, 128);
                MultiByteToWideChar(CP_UTF8, 0, eq + 1, -1, wv, 2048);
                GetPrivateProfileStringW(ws, wk, L"\x01", cur, 4, g_iniPath);
                if (cur[0] == 1) WritePrivateProfileStringW(ws, wk, wv, g_iniPath);
            }
        }
        p = e ? e + 2 : p + n;
    }
}

static float ini_float(const wchar_t *sec, const wchar_t *key, float def) {
    wchar_t buf[64], d[64];
    swprintf(d, 64, L"%g", def);
    GetPrivateProfileStringW(sec, key, d, buf, 64, g_iniPath);
    float v = (float)_wtof(buf);
    return (buf[0] ? v : def);
}
static void ini_str(const wchar_t *sec, const wchar_t *key, wchar_t *out, int n) {
    GetPrivateProfileStringW(sec, key, L"", out, n, g_iniPath);
    for (wchar_t *p = out; *p; p++) *p = towlower(*p);
}

static void load_config(void) {
    if (GetFileAttributesW(g_iniPath) == INVALID_FILE_ATTRIBUTES) {
        HANDLE h = CreateFileW(g_iniPath, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD w; WriteFile(h, DEFAULT_INI, (DWORD)strlen(DEFAULT_INI), &w, NULL); CloseHandle(h);
        }
    }
    cfg.speed          = clampf(ini_float(L"Mouse", L"Speed", 1500), 100, 10000);
    cfg.precision      = clampf(ini_float(L"Mouse", L"PrecisionFactor", 0.3f), 0.05f, 1.0f);
    cfg.deadzone       = clampf(ini_float(L"Mouse", L"Deadzone", 0.15f), 0.02f, 0.6f);
    cfg.curve          = clampf(ini_float(L"Mouse", L"Curve", 2.2f), 0.5f, 5.0f);
    cfg.leftStickMouse = (int)ini_float(L"Mouse", L"LeftStickMouse", 1) != 0;
    cfg.scrollSpeed    = clampf(ini_float(L"Scroll", L"Speed", 1.0f), 0.1f, 10.0f);
    cfg.scrollInvert   = (int)ini_float(L"Scroll", L"Invert", 0) != 0;
    cfg.mouseAtStartup = (int)ini_float(L"General", L"MouseModeAtStartup", 1) != 0;
    cfg.notifications  = (int)ini_float(L"General", L"ShowNotifications", 1) != 0;
    add_missing_settings();
    cfg.checkUpdates   = (int)ini_float(L"General", L"CheckForUpdates", 1) != 0;
    update_set_enabled(cfg.checkUpdates);
    cfg.launcherAtStartup = (int)ini_float(L"Launcher", L"OpenAtStartup", 0) != 0;
    cfg.runAsAdmin = (int)ini_float(L"General", L"RunAsAdmin", 0) != 0;
    cfg.pauseBehindMenus = (int)ini_float(L"InGame", L"PauseBehindMenus", 1) != 0;
    { wchar_t nm[32]; GetPrivateProfileStringW(L"General", L"AppName", L"WinPlay", nm, 32, g_iniPath);
      wcscpy(g_appName, !_wcsicmp(nm, L"Consolify") ? L"Consolify" : L"WinPlay"); }
    cfg.touchSpeed     = clampf(ini_float(L"Touchpad", L"Speed", 1400), 100, 10000);
    cfg.hideAfter      = clampf(ini_float(L"Mouse", L"HideAfterSeconds", 5), 0, 3600);
    cfg.autoKeyboard   = (int)ini_float(L"Keyboard", L"AutoShow", 1) != 0;
    cfg.homeInGames    = (int)ini_float(L"InGame", L"HomeOpensQuickMenu", 1) != 0;
    cfg.consoleLoading = (int)ini_float(L"InGame", L"ConsoleLoading", 1) != 0;
    cfg.consoleLoadingZoom = (int)ini_float(L"InGame", L"ConsoleLoadingZoom", 1) != 0;
    cfg.homeLayout     = (int)ini_float(L"Library", L"HomeLayout", 0) ? 1 : 0;
    cfg.haptics        = clampf(ini_float(L"Haptics", L"Strength", 1.0f), 0, 2);
    GetPrivateProfileStringW(L"Shortcuts", L"QuickAppPath", L"", cfg.quickAppPath, MAX_PATH, g_iniPath);
    GetPrivateProfileStringW(L"Shortcuts", L"QuickAppName", L"G-Helper", cfg.quickAppName, 64, g_iniPath);
    GetPrivateProfileStringW(L"Art", L"SteamGridDBKey", L"", cfg.sgdbKey, 128, g_iniPath);
    for (wchar_t *p = cfg.sgdbKey; *p; p++) if (*p == L' ' || *p == L'"') { *p = 0; break; }
    ini_str(L"Games", L"GameExes",       cfg.gameExes,       2048);
    ini_str(L"Games", L"GameFolders",    cfg.gameFolders,    2048);
    ini_str(L"Games", L"NotGames",       cfg.notGames,       2048);
    ini_str(L"Games", L"ControllerApps", cfg.controllerApps, 1024);
}

/* does ';'-separated list contain exactly `name`? */
static BOOL list_has(const wchar_t *list, const wchar_t *name) {
    const wchar_t *p = list; size_t n = wcslen(name);
    while (*p) {
        while (*p == L';' || *p == L' ') p++;
        const wchar_t *e = p; while (*e && *e != L';') e++;
        const wchar_t *t = e; while (t > p && t[-1] == L' ') t--;
        if ((size_t)(t - p) == n && n && wcsncmp(p, name, n) == 0) return TRUE;
        p = e;
    }
    return FALSE;
}
/* does `path` contain any ';'-separated token from list? */
static BOOL list_in_path(const wchar_t *list, const wchar_t *path) {
    const wchar_t *p = list; wchar_t tok[260];
    while (*p) {
        while (*p == L';' || *p == L' ') p++;
        const wchar_t *e = p; while (*e && *e != L';') e++;
        size_t n = (size_t)(e - p); while (n && p[n-1] == L' ') n--;
        if (n > 0 && n < 259) { wcsncpy(tok, p, n); tok[n] = 0; if (wcsstr(path, tok)) return TRUE; }
        p = e;
    }
    return FALSE;
}

/* ------------------------------------------------------------------ */
/*  Controllers (SDL3)                                                 */
/* ------------------------------------------------------------------ */
typedef struct { SDL_JoystickID id; SDL_Gamepad *gp; unsigned order; int player, oldPlayer, buzzLeft; BOOL lrDown; double buzzNext, setAt; } Pad;
static Pad    g_pads[16]; static int g_nPads; static unsigned g_padSeq;
static SDL_JoystickID g_pilot;       /* the controller in charge: the first one connected */
static int    g_pad = -1;            /* 0 when a controller is in charge, -1 when none */
static XINPUT_STATE g_xs;            /* pilot state, in XInput layout */
static DWORD  g_btn, g_prevBtn;      /* buttons incl. virtual bits */
#define VB_LT    0x0400
#define VB_RT    0x0800
#define VB_TOUCH 0x10000             /* touchpad click */
static float g_lt, g_rt;
static DWORD g_suppress;             /* buttons ignored until released */
static HWND g_ovWnd;   /* in-game quick menu window */
/* g_homeClicks (declared below): Home presses, counted on press only - never needs holding */
static BOOL  g_tpDown, g_tp2Down; static float g_tpX, g_tpY, g_tp2Y;   /* touchpad fingers */
static void haptic(int kind);
static BOOL open_quick_app(void);

static BOOL down(DWORD b)     { return (g_btn & b) != 0; }
static BOOL pressed(DWORD b)  { return (g_btn & b) && !(g_prevBtn & b); }
static BOOL released(DWORD b) { return !(g_btn & b) && (g_prevBtn & b); }

/* ------------------------------------------------------------------ */
/*  Input injection                                                    */
/* ------------------------------------------------------------------ */
static BOOL is_extended(WORD vk) {
    switch (vk) {
    case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: case VK_LWIN: case VK_RWIN:
    case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT: case VK_INSERT: case VK_DELETE:
    case VK_BROWSER_BACK: case VK_BROWSER_FORWARD: case VK_APPS:
        return TRUE;
    }
    return FALSE;
}
static void send_vk(WORD vk, BOOL up) {
    INPUT in; ZeroMemory(&in, sizeof in);
    in.type = INPUT_KEYBOARD; in.ki.wVk = vk;
    in.ki.wScan = (WORD)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    in.ki.dwFlags = (up ? KEYEVENTF_KEYUP : 0) | (is_extended(vk) ? KEYEVENTF_EXTENDEDKEY : 0);
    SendInput(1, &in, sizeof in);
}
static void tap_vk(WORD vk) { send_vk(vk, FALSE); send_vk(vk, TRUE); }
static void tap_combo(WORD mod, WORD vk) { send_vk(mod, FALSE); tap_vk(vk); send_vk(mod, TRUE); }

static void send_unicode(wchar_t ch) {
    INPUT in[2]; ZeroMemory(in, sizeof in);
    in[0].type = in[1].type = INPUT_KEYBOARD;
    in[0].ki.wScan = in[1].ki.wScan = ch;
    in[0].ki.dwFlags = KEYEVENTF_UNICODE;
    in[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}
/* Type a character. Prefer real key presses so PIN boxes and shortcuts work. */
static void type_char(wchar_t ch) {
    HWND fg = GetForegroundWindow();
    HKL layout = GetKeyboardLayout(fg ? GetWindowThreadProcessId(fg, NULL) : 0);
    SHORT r = VkKeyScanExW(ch, layout);
    if (iswalpha(ch) && (GetKeyState(VK_CAPITAL) & 1)) r = -1;   /* caps lock would flip case */
    if (r != -1 && (HIBYTE(r) & ~1) == 0) {
        BOOL sh = HIBYTE(r) & 1;
        BOOL physShift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
        if (sh && !physShift) send_vk(VK_SHIFT, FALSE);
        if (!sh && physShift) send_vk(VK_SHIFT, TRUE);
        tap_vk(LOBYTE(r));
        if (sh && !physShift) send_vk(VK_SHIFT, TRUE);
    } else {
        send_unicode(ch);
    }
}

static DWORD btn_flag(int right, BOOL up) {
    if (GetSystemMetrics(SM_SWAPBUTTON)) right = !right;
    if (right) return up ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_RIGHTDOWN;
    return up ? MOUSEEVENTF_LEFTUP : MOUSEEVENTF_LEFTDOWN;
}
static void mouse_event_flags(DWORD flags, int data) {
    INPUT in; ZeroMemory(&in, sizeof in);
    in.type = INPUT_MOUSE; in.mi.dwFlags = flags; in.mi.mouseData = (DWORD)data;
    SendInput(1, &in, sizeof in);
}
static int g_leftHeld, g_rightHeld, g_midHeld;
static void mouse_btn(int which, BOOL isDown) {   /* 0 left, 1 right, 2 middle */
    int *held = which == 0 ? &g_leftHeld : which == 1 ? &g_rightHeld : &g_midHeld;
    if (isDown == *held) return;
    *held = isDown;
    if (isDown) haptic(HAP_PRESS);
    DWORD f = which == 2 ? (isDown ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP)
                         : btn_flag(which, !isDown);
    mouse_event_flags(f, 0);
}
static void release_all_mouse(void) { mouse_btn(0, FALSE); mouse_btn(1, FALSE); mouse_btn(2, FALSE); }

/* Absolute pointer movement: avoids Windows pointer acceleration so stick feel is consistent */
static double g_px, g_py; static LONG g_lastSetX = LONG_MIN, g_lastSetY = LONG_MIN;
static void move_pointer(double dx, double dy) {
    POINT cur; GetCursorPos(&cur);
    if (cur.x != g_lastSetX || cur.y != g_lastSetY) { g_px = cur.x; g_py = cur.y; } /* real mouse moved it */
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    double nx = g_px + dx, ny = g_py + dy;
    /* keep on a real monitor (handles odd multi-monitor layouts) */
    POINT np = { (LONG)floor(nx), (LONG)floor(ny) };
    HMONITOR mon = MonitorFromPoint(np, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = { sizeof mi }; GetMonitorInfoW(mon, &mi);
    if (MonitorFromPoint(np, MONITOR_DEFAULTTONULL) == NULL) {
        nx = clampf((float)nx, (float)mi.rcMonitor.left, (float)mi.rcMonitor.right - 1);
        ny = clampf((float)ny, (float)mi.rcMonitor.top, (float)mi.rcMonitor.bottom - 1);
    }
    g_px = nx; g_py = ny;
    LONG ix = (LONG)floor(nx), iy = (LONG)floor(ny);
    if (ix == cur.x && iy == cur.y) { g_lastSetX = ix; g_lastSetY = iy; return; }
    INPUT in; ZeroMemory(&in, sizeof in);
    in.type = INPUT_MOUSE;
    in.mi.dx = (LONG)(((double)(ix - vx) * 65535.0) / (double)(vw > 1 ? vw - 1 : 1) + 0.5);
    in.mi.dy = (LONG)(((double)(iy - vy) * 65535.0) / (double)(vh > 1 ? vh - 1 : 1) + 0.5);
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    SendInput(1, &in, sizeof in);
    GetCursorPos(&cur);   /* read back the actual position (rounding) */
    g_lastSetX = cur.x; g_lastSetY = cur.y;
}

/* ------------------------------------------------------------------ */
/*  Software renderer (anti-aliased, per-pixel alpha)                  */
/* ------------------------------------------------------------------ */
typedef struct { float r, g, b, a; } Col;
static Col rgba(int hex, float a) { Col c = { ((hex >> 16) & 255) / 255.f, ((hex >> 8) & 255) / 255.f, (hex & 255) / 255.f, a }; return c; }
static Col col_lerp(Col x, Col y, float t) { Col c = { lerpf(x.r,y.r,t), lerpf(x.g,y.g,t), lerpf(x.b,y.b,t), lerpf(x.a,y.a,t) }; return c; }

typedef struct {
    int w, h;
    HDC dc; HBITMAP bmp, oldBmp; DWORD *px;         /* premultiplied BGRA canvas */
    HDC mdc; HBITMAP mbmp, oldMbmp; DWORD *mpx;     /* text mask */
} Canvas;

static void canvas_free(Canvas *c) {
    if (c->dc)  { SelectObject(c->dc, c->oldBmp);  DeleteObject(c->bmp);  DeleteDC(c->dc); }
    if (c->mdc) { SelectObject(c->mdc, c->oldMbmp); DeleteObject(c->mbmp); DeleteDC(c->mdc); }
    ZeroMemory(c, sizeof *c);
}
static BOOL canvas_init(Canvas *c, int w, int h) {
    if (c->dc && c->w == w && c->h == h) { ZeroMemory(c->px, (size_t)w * h * 4); return TRUE; }
    canvas_free(c);
    BITMAPINFO bi; ZeroMemory(&bi, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    HDC screen = GetDC(NULL);
    c->dc = CreateCompatibleDC(screen); c->mdc = CreateCompatibleDC(screen);
    c->bmp  = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, (void **)&c->px, NULL, 0);
    c->mbmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, (void **)&c->mpx, NULL, 0);
    ReleaseDC(NULL, screen);
    if (!c->bmp || !c->mbmp) { canvas_free(c); return FALSE; }
    c->oldBmp = SelectObject(c->dc, c->bmp); c->oldMbmp = SelectObject(c->mdc, c->mbmp);
    c->w = w; c->h = h;
    ZeroMemory(c->px, (size_t)w * h * 4);
    return TRUE;
}
static void blend_px(DWORD *p, Col c, float cov) {
    float a = c.a * cov; if (a <= 0.002f) return;
    DWORD d = *p;
    float db = (d & 255) / 255.f, dg = ((d >> 8) & 255) / 255.f, dr = ((d >> 16) & 255) / 255.f, da = ((d >> 24) & 255) / 255.f;
    float ia = 1 - a;
    float r = c.r * a + dr * ia, g = c.g * a + dg * ia, b = c.b * a + db * ia, al = a + da * ia;
    *p = ((DWORD)(al * 255 + .5f) << 24) | ((DWORD)(r * 255 + .5f) << 16) | ((DWORD)(g * 255 + .5f) << 8) | (DWORD)(b * 255 + .5f);
}
static float sd_rrect(float px, float py, float cx, float cy, float hw, float hh, float r) {
    float qx = fabsf(px - cx) - hw + r, qy = fabsf(py - cy) - hh + r;
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    float in = (qx > qy ? qx : qy); if (in > 0) in = 0;
    return sqrtf(ox * ox + oy * oy) + in - r;
}
/* Filled rounded rect with vertical gradient. feather = edge softness in px (1 = crisp AA, big = shadow/glow). */
static void draw_rrect(Canvas *cv, float x, float y, float w, float h, float r, float feather, Col top, Col bot) {
    if (r > w / 2) r = w / 2; if (r > h / 2) r = h / 2;
    float cx = x + w / 2, cy = y + h / 2;
    int x0 = (int)floorf(x - feather), x1 = (int)ceilf(x + w + feather);
    int y0 = (int)floorf(y - feather), y1 = (int)ceilf(y + h + feather);
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > cv->w) x1 = cv->w; if (y1 > cv->h) y1 = cv->h;
    for (int j = y0; j < y1; j++) {
        Col c = col_lerp(top, bot, clampf((j + .5f - y) / (h > 1 ? h : 1), 0, 1));
        DWORD *row = cv->px + (size_t)j * cv->w;
        for (int i = x0; i < x1; i++) {
            float d = sd_rrect(i + .5f, j + .5f, cx, cy, w / 2, h / 2, r);
            float cov = clampf(0.5f - d / feather, 0, 1);
            if (feather > 1.5f) cov = cov * cov * (3 - 2 * cov);   /* smooth falloff for shadows */
            if (cov > 0) blend_px(row + i, c, cov);
        }
    }
}
/* 1px-ish outline of a rounded rect */
static void stroke_rrect(Canvas *cv, float x, float y, float w, float h, float r, float t, Col top, Col bot) {
    if (r > w / 2) r = w / 2; if (r > h / 2) r = h / 2;
    float cx = x + w / 2, cy = y + h / 2;
    int x0 = (int)floorf(x - 1), x1 = (int)ceilf(x + w + 1), y0 = (int)floorf(y - 1), y1 = (int)ceilf(y + h + 1);
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > cv->w) x1 = cv->w; if (y1 > cv->h) y1 = cv->h;
    for (int j = y0; j < y1; j++) {
        Col c = col_lerp(top, bot, clampf((j + .5f - y) / (h > 1 ? h : 1), 0, 1));
        DWORD *row = cv->px + (size_t)j * cv->w;
        for (int i = x0; i < x1; i++) {
            float d = sd_rrect(i + .5f, j + .5f, cx, cy, w / 2, h / 2, r);
            float outer = clampf(0.5f - d, 0, 1), inner = clampf(0.5f - (d + t), 0, 1);
            float cov = outer - inner;
            if (cov > 0) blend_px(row + i, c, cov);
        }
    }
}
/* Anti-aliased text: rendered as a grayscale mask by GDI, then composited in colour */
static void draw_text(Canvas *cv, HFONT font, const wchar_t *s, RECT rc, UINT fmt, Col col) {
    if (rc.left < 0) rc.left = 0; if (rc.top < 0) rc.top = 0;
    if (rc.right > cv->w) rc.right = cv->w; if (rc.bottom > cv->h) rc.bottom = cv->h;
    if (rc.right <= rc.left || rc.bottom <= rc.top) return;
    for (int j = rc.top; j < rc.bottom; j++) ZeroMemory(cv->mpx + (size_t)j * cv->w + rc.left, (size_t)(rc.right - rc.left) * 4);
    HFONT of = SelectObject(cv->mdc, font);
    SetBkMode(cv->mdc, TRANSPARENT); SetTextColor(cv->mdc, RGB(255, 255, 255));
    DrawTextW(cv->mdc, s, -1, &rc, fmt | DT_NOPREFIX);
    SelectObject(cv->mdc, of);
    GdiFlush();
    for (int j = rc.top; j < rc.bottom; j++) {
        DWORD *m = cv->mpx + (size_t)j * cv->w, *p = cv->px + (size_t)j * cv->w;
        for (int i = rc.left; i < rc.right; i++) {
            DWORD v = m[i]; if (!(v & 0xFFFFFF)) continue;
            float cov = (((v >> 16) & 255) + ((v >> 8) & 255) + (v & 255)) / 765.f;
            blend_px(p + i, col, cov);
        }
    }
}
/* Draw text so its visible ink is centred on cx, cy (fonts' line boxes include empty space above
   the letters, which made "A" / "B" look pushed up and to the left inside their circles). */
static void draw_text_ink_center(Canvas *cv, HFONT font, const wchar_t *s, float cx, float cy, Col col) {
    int R = 40;
    RECT rc = { (LONG)cx - R, (LONG)cy - R, (LONG)cx + R, (LONG)cy + R };
    if (rc.left < 0) rc.left = 0; if (rc.top < 0) rc.top = 0;
    if (rc.right > cv->w) rc.right = cv->w; if (rc.bottom > cv->h) rc.bottom = cv->h;
    if (rc.right <= rc.left || rc.bottom <= rc.top) return;
    for (int j = rc.top; j < rc.bottom; j++) ZeroMemory(cv->mpx + (size_t)j * cv->w + rc.left, (size_t)(rc.right - rc.left) * 4);
    HFONT of = SelectObject(cv->mdc, font);
    SetBkMode(cv->mdc, TRANSPARENT); SetTextColor(cv->mdc, RGB(255, 255, 255));
    DrawTextW(cv->mdc, s, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(cv->mdc, of);
    GdiFlush();
    int x0 = rc.right, y0 = rc.bottom, x1 = -1, y1 = -1;
    for (int j = rc.top; j < rc.bottom; j++) for (int i = rc.left; i < rc.right; i++)
        if ((cv->mpx[(size_t)j * cv->w + i] & 0xFF) > 40) { if (i < x0) x0 = i; if (i > x1) x1 = i; if (j < y0) y0 = j; if (j > y1) y1 = j; }
    if (x1 < 0) return;
    int dx = (int)lroundf(cx - (x0 + x1 + 1) * 0.5f), dy = (int)lroundf(cy - (y0 + y1 + 1) * 0.5f);
    for (int j = rc.top; j < rc.bottom; j++) for (int i = rc.left; i < rc.right; i++) {
        DWORD v = cv->mpx[(size_t)j * cv->w + i]; if (!(v & 0xFFFFFF)) continue;
        int X = i + dx, Y = j + dy; if (X < 0 || Y < 0 || X >= cv->w || Y >= cv->h) continue;
        float cov = (((v >> 16) & 255) + ((v >> 8) & 255) + (v & 255)) / 765.f;
        blend_px(cv->px + (size_t)Y * cv->w + X, col, cov);
    }
}
static int text_width(Canvas *cv, HFONT font, const wchar_t *s) {
    HFONT of = SelectObject(cv->mdc, font); SIZE sz = {0};
    GetTextExtentPoint32W(cv->mdc, s, (int)wcslen(s), &sz);
    SelectObject(cv->mdc, of); return sz.cx;
}
static void present(HWND hwnd, Canvas *cv, int x, int y, BYTE alpha) {
    POINT dst = { x, y }, src = { 0, 0 }; SIZE sz = { cv->w, cv->h };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA };
    UpdateLayeredWindow(hwnd, NULL, &dst, &sz, cv->dc, &src, 0, &bf, ULW_ALPHA);
}

/* ------------------------------------------------------------------ */
/*  Fonts / DPI                                                        */
/* ------------------------------------------------------------------ */
static int CALLBACK font_enum_cb(const LOGFONTW *lf, const TEXTMETRICW *tm, DWORD t, LPARAM lp) {
    (void)lf; (void)tm; (void)t; *(int *)lp = 1; return 0;
}
static BOOL font_exists(const wchar_t *face) {
    LOGFONTW lf; ZeroMemory(&lf, sizeof lf); lf.lfCharSet = DEFAULT_CHARSET;
    wcsncpy(lf.lfFaceName, face, LF_FACESIZE - 1);
    int found = 0; HDC dc = GetDC(NULL);
    EnumFontFamiliesExW(dc, &lf, font_enum_cb, (LPARAM)&found, 0);
    ReleaseDC(NULL, dc); return found;
}
static const wchar_t *g_uiFace = L"Segoe UI";
static HFONT g_fHintSym;
static HFONT mk_font(int px, int weight, const wchar_t *face) {
    return CreateFontW(-px, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                       ANTIALIASED_QUALITY, DEFAULT_PITCH, face);
}
static UINT dpi_for_monitor(HMONITOR mon) {
    typedef HRESULT (WINAPI *PFN)(HMONITOR, int, UINT *, UINT *);
    static PFN fn; static BOOL tried;
    if (!tried) { tried = TRUE; HMODULE m = LoadLibraryW(L"shcore.dll"); if (m) fn = (PFN)(void *)GetProcAddress(m, "GetDpiForMonitor"); }
    UINT x = 96, y = 96;
    if (fn && fn(mon, 0, &x, &y) == S_OK) return x;
    HDC dc = GetDC(NULL); x = (UINT)GetDeviceCaps(dc, LOGPIXELSX); ReleaseDC(NULL, dc); return x;
}

/* UI scale for a screen: Windows' scaling, but never smaller than the screen's height says
   (a 4K TV left at 100% scaling would otherwise get a tiny keyboard) */
static float ui_scale(HMONITOR mon) {
    float s = dpi_for_monitor(mon) / 96.f;
    MONITORINFO mi = { sizeof mi };
    if (GetMonitorInfoW(mon, &mi)) { float h = (float)(mi.rcMonitor.bottom - mi.rcMonitor.top) / 1080.f; if (h > s) s = h; }
    return s;
}
/* ------------------------------------------------------------------ */
/*  Theme                                                              */
/* ------------------------------------------------------------------ */
#define C_PANEL_T   0x1d2029
#define C_PANEL_B   0x121419
#define C_KEY_T     0x30343f
#define C_KEY_B     0x272a33
#define C_FN_T      0x24272f
#define C_FN_B      0x1d2027
#define C_TEXT      0xeef0f6
#define C_SUB       0x9aa1b1
#define C_ACC1      0x7c5cff   /* violet */
#define C_ACC2      0x3ab7ff   /* cyan   */
#define C_A         0x3fbf4f
#define C_B         0xe5483d
#define C_X         0x3384e6
#define C_Y         0xf0b323

/* ------------------------------------------------------------------ */
/*  Toast notification                                                 */
/* ------------------------------------------------------------------ */
static HWND   g_toastWnd;
static Canvas g_toastCv;
static double g_toastT0 = -1;
static int    g_toastX, g_toastY;

static int CALLBACK font_found_cb(const LOGFONTW *a, const TEXTMETRICW *b, DWORD c, LPARAM d) { (void)a; (void)b; (void)c; *(BOOL *)d = TRUE; return 0; }
/* Windows' own icon font (Segoe Fluent Icons on 11, Segoe MDL2 Assets on 10) */
static const wchar_t *icon_face(void) {
    static const wchar_t *face; if (face) return face;
    HDC dc = GetDC(NULL); LOGFONTW lf = { 0 }; lf.lfCharSet = DEFAULT_CHARSET; wcscpy(lf.lfFaceName, L"Segoe Fluent Icons");
    BOOL found = FALSE;
    EnumFontFamiliesExW(dc, &lf, font_found_cb, (LPARAM)&found, 0);
    ReleaseDC(NULL, dc);
    face = found ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets";
    return face;
}
static void toast(const wchar_t *title, const wchar_t *sub, int dotColor) {
    if (!cfg.notifications || !g_toastWnd) return;
    HMONITOR mon = MonitorFromWindow(GetForegroundWindow(), MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = { sizeof mi }; GetMonitorInfoW(mon, &mi);
    float s = ui_scale(mon);
    HFONT ft = mk_font((int)(15 * s), FW_SEMIBOLD, g_uiFace), fs = mk_font((int)(12.5f * s), FW_NORMAL, g_uiFace);
    Canvas *cv = &g_toastCv;
    if (!canvas_init(cv, 8, 8)) { DeleteObject(ft); DeleteObject(fs); return; }
    int tw = text_width(cv, ft, title), sw = sub ? text_width(cv, fs, sub) : 0;
    float pad = 22 * s, iconD = 30 * s, gap = 14 * s, sh = 18 * s;
    float h = (sub ? 62 : 50) * s;
    float w = pad + iconD + gap + (float)(tw > sw ? tw : sw) + pad + 6 * s;
    int W = (int)(w + sh * 2), H = (int)(h + sh * 2);
    canvas_init(cv, W, H);
    float x = sh, y = sh * 0.7f;
    draw_rrect(cv, x, y + 4 * s, w, h, h / 2, sh, rgba(0, 0.45f), rgba(0, 0.45f));            /* shadow */
    draw_rrect(cv, x, y, w, h, h / 2, 1, rgba(C_PANEL_T, 0.96f), rgba(C_PANEL_B, 0.97f));       /* body   */
    stroke_rrect(cv, x, y, w, h, h / 2, 1, rgba(0xffffff, 0.14f), rgba(0xffffff, 0.04f));        /* rim    */
    float ix = x + pad, iy = y + (h - iconD) / 2;
    /* a symbol that says what happened: mouse, controller, keyboard, warning... */
    const wchar_t *glyph = L"\uE7FC"; BOOL off = FALSE, warn = FALSE;   /* default: game controller */
    if (wcsstr(title, L"Mouse")) { glyph = L"\uE962"; off = wcsstr(title, L"Off") != NULL; }
    else if (wcsstr(title, L"Couldn't") || wcsstr(title, L"Disconnected")) { glyph = wcsstr(title, L"Disconnected") ? L"\uE7FC" : L"\uE7BA"; warn = TRUE; off = wcsstr(title, L"Disconnected") != NULL; }
    else if (wcsstr(title, L"Keyboard")) glyph = L"\uE765";
    else if (wcsstr(title, L"Settings")) glyph = L"\uE713";
    else if (wcsstr(title, L"Desktop")) glyph = NULL;           /* drawn by hand below: a wide, short monitor */
    else if (wcsstr(title, L"Closing")) glyph = L"\uE711";
    /* hollow ring, like every other highlight: blue-purple, grey when something turned off, red for problems */
    draw_rrect(cv, ix, iy, iconD, iconD, iconD / 2, 1, rgba(0x2A2E39, 1), rgba(0x23262F, 1));
    if (off) stroke_rrect(cv, ix, iy, iconD, iconD, iconD / 2, 2 * s, rgba(0x6b7080, 1), rgba(0x6b7080, 1));
    else if (warn) stroke_rrect(cv, ix, iy, iconD, iconD, iconD / 2, 2 * s, rgba(0xE5483D, 1), rgba(0xC23A31, 1));
    else stroke_rrect(cv, ix, iy, iconD, iconD, iconD / 2, 2 * s, rgba(C_ACC1, 1), rgba(C_ACC2, 1));
    {
        if (glyph) {
            HFONT fi = mk_font((int)(16 * s), FW_NORMAL, icon_face());
            draw_text_ink_center(cv, fi, glyph, ix + iconD / 2, iy + iconD / 2, rgba(off ? 0xB8BDC9 : 0xffffff, 1));
            DeleteObject(fi);
        } else {   /* desktop: wide monitor on a small stand */
            float cx = ix + iconD / 2, cy2 = iy + iconD / 2, mw = 15 * s, mh = 9 * s, my = cy2 - 6 * s;
            Col wc = rgba(0xffffff, 1);
            stroke_rrect(cv, cx - mw / 2, my, mw, mh, 2 * s, 1.6f * s, wc, wc);
            draw_rrect(cv, cx - 1 * s, my + mh, 2 * s, 2.5f * s, 0.5f * s, 1, wc, wc);
            draw_rrect(cv, cx - 3.5f * s, my + mh + 2.3f * s, 7 * s, 1.6f * s, 0.8f * s, 1, wc, wc);
        }
        if (off) {   /* a slash through it */
            float cx = ix + iconD / 2, cy2 = iy + iconD / 2, r = iconD * 0.30f;
            for (int k = 0; k < 24; k++) { float t = k / 23.f; float px = cx - r + 2 * r * t, py = cy2 - r + 2 * r * t;
                draw_rrect(cv, px - 1.1f * s, py - 1.1f * s, 2.2f * s, 2.2f * s, 1.1f * s, 1, rgba(0xB8BDC9, 1), rgba(0xB8BDC9, 1)); }
        }
    }
    (void)dotColor;
    float tx = ix + iconD + gap;
    RECT r1 = { (LONG)tx, (LONG)(y + (sub ? 11 * s : 0)), (LONG)(x + w), (LONG)(sub ? y + 33 * s : y + h) };
    draw_text(cv, ft, title, r1, DT_LEFT | (sub ? DT_TOP : DT_VCENTER) | DT_SINGLELINE, rgba(C_TEXT, 1));
    if (sub) {
        RECT r2 = { (LONG)tx, (LONG)(y + 33 * s), (LONG)(x + w), (LONG)(y + h) };
        draw_text(cv, fs, sub, r2, DT_LEFT | DT_TOP | DT_SINGLELINE, rgba(C_SUB, 1));
    }
    DeleteObject(ft); DeleteObject(fs);
    g_toastX = (mi.rcWork.left + mi.rcWork.right - W) / 2;
    g_toastY = mi.rcWork.top + (int)(24 * s);
    present(g_toastWnd, cv, g_toastX, g_toastY, 0);
    SetWindowPos(g_toastWnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    g_toastT0 = now_s();
}
static void toast_tick(void) {
    if (g_toastT0 < 0) return;
    double t = now_s() - g_toastT0, a;
    const double fin = 0.16, hold = 1.6, fout = 0.35;
    if (t < fin) a = t / fin; else if (t < fin + hold) a = 1; else if (t < fin + hold + fout) a = 1 - (t - fin - hold) / fout;
    else { ShowWindow(g_toastWnd, SW_HIDE); g_toastT0 = -1; canvas_free(&g_toastCv); return; }
    a = a * a * (3 - 2 * a);
    int dy = (int)((1 - a) * -10);
    present(g_toastWnd, &g_toastCv, g_toastX, g_toastY + dy, (BYTE)(a * 255));
}

/* ------------------------------------------------------------------ */
/*  On-screen keyboard                                                 */
/* ------------------------------------------------------------------ */
/* Keys sit on a strict 12-column grid (letters and numbers always line up vertically); special keys
   live in the edge columns and can span several columns, like a real keyboard. */
enum { K_CHAR, K_BKSP, K_ENTER, K_SHIFT, K_SPACE, K_TAB, K_SYM, K_ABC, K_PIN, K_LEFT, K_RIGHT, K_HIDE, K_VK, K_MOD, K_FN };
typedef struct { int type; const wchar_t *lo, *hi; float w; float col; WORD vk; BYTE sym; } KeyDef;
typedef struct { const KeyDef *keys; int n; } RowDef;
#define GRID_COLS 12
#define KD(c,a,b)    { K_CHAR, a, b, 1, c, 0, 0 }
#define KC(c,a)      { K_CHAR, a, a, 1, c, 0, 0 }
#define KV(c,w,l,vk) { K_VK, l, 0, w, c, vk, 0 }
#define KVS(c,w,l,vk){ K_VK, l, 0, w, c, vk, 1 }
#define KM_CTRL 1
#define KM_ALT  2
#define KM_WIN  4
#define BOTTOM_ROW \
    { K_MOD, L"Ctrl", 0, 1, 0, KM_CTRL, 0 }, { K_MOD, L"Win", 0, 1, 1, KM_WIN, 0 }, { K_MOD, L"Alt", 0, 1, 2, KM_ALT, 0 }, { K_FN, L"Fn", 0, 1, 3, 0, 0 }, \
    { K_SPACE, L"space", 0, 4, 4, VK_SPACE, 0 }, { K_LEFT, L"\u2190", 0, 1, 8, VK_LEFT, 1 }, { K_RIGHT, L"\u2192", 0, 1, 9, VK_RIGHT, 1 }, \
    { K_PIN, L"PIN", 0, 2, 10, 0, 0 }

static const KeyDef abc0[] = { KV(0,1,L"Esc",VK_ESCAPE), KD(1,L"1",L"!"),KD(2,L"2",L"@"),KD(3,L"3",L"#"),KD(4,L"4",L"$"),KD(5,L"5",L"%"),KD(6,L"6",L"^"),KD(7,L"7",L"&"),KD(8,L"8",L"*"),KD(9,L"9",L"("),KD(10,L"0",L")"), {K_BKSP,L"⌫",0,1,11,VK_BACK,1} };
static const KeyDef abc1[] = { {K_TAB,L"Tab",0,1,0,VK_TAB,0}, KD(1,L"q",L"Q"),KD(2,L"w",L"W"),KD(3,L"e",L"E"),KD(4,L"r",L"R"),KD(5,L"t",L"T"),KD(6,L"y",L"Y"),KD(7,L"u",L"U"),KD(8,L"i",L"I"),KD(9,L"o",L"O"),KD(10,L"p",L"P"), KD(11,L"'",L"\"") };
static const KeyDef abc2[] = { {K_SYM,L"&123",0,1,0,0,0}, KD(1,L"a",L"A"),KD(2,L"s",L"S"),KD(3,L"d",L"D"),KD(4,L"f",L"F"),KD(5,L"g",L"G"),KD(6,L"h",L"H"),KD(7,L"j",L"J"),KD(8,L"k",L"K"),KD(9,L"l",L"L"),KD(10,L";",L":"), {K_ENTER,L"⏎",0,1,11,VK_RETURN,1} };
static const KeyDef abc3[] = { {K_SHIFT,L"⇧",0,1,0,0,1}, KD(1,L"z",L"Z"),KD(2,L"x",L"X"),KD(3,L"c",L"C"),KD(4,L"v",L"V"),KD(5,L"b",L"B"),KD(6,L"n",L"N"),KD(7,L"m",L"M"),KD(8,L",",L"<"),KD(9,L".",L">"),KD(10,L"/",L"?"), KD(11,L"-",L"_") };
static const KeyDef abc4[] = { BOTTOM_ROW };
static const RowDef ROWS_ABC[] = { {abc0,12},{abc1,12},{abc2,12},{abc3,12},{abc4,8} };

static const KeyDef sym0[] = { KV(0,1,L"Esc",VK_ESCAPE), KC(1,L"1"),KC(2,L"2"),KC(3,L"3"),KC(4,L"4"),KC(5,L"5"),KC(6,L"6"),KC(7,L"7"),KC(8,L"8"),KC(9,L"9"),KC(10,L"0"), {K_BKSP,L"⌫",0,1,11,VK_BACK,1} };
static const KeyDef sym1[] = { {K_TAB,L"Tab",0,1,0,VK_TAB,0}, KC(1,L"!"),KC(2,L"@"),KC(3,L"#"),KC(4,L"$"),KC(5,L"%"),KC(6,L"^"),KC(7,L"&"),KC(8,L"*"),KC(9,L"("),KC(10,L")"),KC(11,L"=") };
static const KeyDef sym2[] = { {K_ABC,L"ABC",0,1,0,0,0}, KC(1,L"-"),KC(2,L"_"),KC(3,L"+"),KC(4,L"["),KC(5,L"]"),KC(6,L"{"),KC(7,L"}"),KC(8,L"\\"),KC(9,L"|"),KC(10,L"~"), {K_ENTER,L"⏎",0,1,11,VK_RETURN,1} };
static const KeyDef sym3[] = { {K_SHIFT,L"⇧",0,1,0,0,1}, KC(1,L"`"),KC(2,L";"),KC(3,L":"),KC(4,L"'"),KC(5,L"\""),KC(6,L"<"),KC(7,L">"),KC(8,L"€"),KC(9,L"£"),KC(10,L"?"),KC(11,L"/") };
static const KeyDef sym4[] = { BOTTOM_ROW };
static const RowDef ROWS_SYM[] = { {sym0,12},{sym1,12},{sym2,12},{sym3,12},{sym4,8} };

/* advanced page: function keys, navigation, media - all combinable with Ctrl / Win / Alt / Shift */
static const KeyDef fn0[] = { KV(0,1,L"F1",VK_F1),KV(1,1,L"F2",VK_F2),KV(2,1,L"F3",VK_F3),KV(3,1,L"F4",VK_F4),KV(4,1,L"F5",VK_F5),KV(5,1,L"F6",VK_F6),
                              KV(6,1,L"F7",VK_F7),KV(7,1,L"F8",VK_F8),KV(8,1,L"F9",VK_F9),KV(9,1,L"F10",VK_F10),KV(10,1,L"F11",VK_F11),KV(11,1,L"F12",VK_F12) };
static const KeyDef fn1[] = { KV(0,1,L"Esc",VK_ESCAPE),KV(1,1,L"Tab",VK_TAB),KV(2,1,L"Ins",VK_INSERT),KV(3,1,L"Del",VK_DELETE),KV(4,1,L"Home",VK_HOME),KV(5,1,L"End",VK_END),
                              KV(6,1,L"PgUp",VK_PRIOR),KV(7,1,L"PgDn",VK_NEXT),KV(8,1,L"PrtSc",VK_SNAPSHOT),KVS(10,1,L"↑",VK_UP), {K_BKSP,L"⌫",0,1,11,VK_BACK,1} };
static const KeyDef fn2[] = { KV(0,1,L"Mute",VK_VOLUME_MUTE),KV(1,1,L"Vol −",VK_VOLUME_DOWN),KV(2,1,L"Vol +",VK_VOLUME_UP),KV(3,1,L"Prev",VK_MEDIA_PREV_TRACK),
                              KV(4,1,L"Play",VK_MEDIA_PLAY_PAUSE),KV(5,1,L"Next",VK_MEDIA_NEXT_TRACK),KV(6,1,L"Menu",VK_APPS),{K_ENTER,L"⏎",0,2,7,VK_RETURN,1},
                              KVS(9,1,L"←",VK_LEFT),KVS(10,1,L"↓",VK_DOWN),KVS(11,1,L"→",VK_RIGHT) };
static const KeyDef fn3[] = { { K_MOD, L"Ctrl", 0, 1, 0, KM_CTRL, 0 }, { K_MOD, L"Win", 0, 1, 1, KM_WIN, 0 }, { K_MOD, L"Alt", 0, 1, 2, KM_ALT, 0 },
                              { K_ABC, L"ABC", 0, 1, 3, 0, 0 }, { K_SPACE, L"space", 0, 4, 4, VK_SPACE, 0 }, { K_SHIFT, L"⇧", 0, 2, 8, 0, 1 }, { K_HIDE, L"Hide", 0, 2, 10, 0, 0 } };
static const RowDef ROWS_FN[] = { {fn0,12},{fn1,11},{fn2,11},{fn3,7} };

static const KeyDef pin0[] = { {K_CHAR,L"1",L"1",1.65f,-1,0,0},{K_CHAR,L"2",L"2",1.65f,-1,0,0},{K_CHAR,L"3",L"3",1.65f,-1,0,0} };
static const KeyDef pin1[] = { {K_CHAR,L"4",L"4",1.65f,-1,0,0},{K_CHAR,L"5",L"5",1.65f,-1,0,0},{K_CHAR,L"6",L"6",1.65f,-1,0,0} };
static const KeyDef pin2[] = { {K_CHAR,L"7",L"7",1.65f,-1,0,0},{K_CHAR,L"8",L"8",1.65f,-1,0,0},{K_CHAR,L"9",L"9",1.65f,-1,0,0} };
static const KeyDef pin3[] = { {K_BKSP,L"⌫",0,1.65f,-1,VK_BACK,1},{K_CHAR,L"0",L"0",1.65f,-1,0,0},{K_ENTER,L"⏎",0,1.65f,-1,VK_RETURN,1} };
static const KeyDef pin4[] = { {K_ABC,L"ABC",0,2.5f,-1,0,0},{K_HIDE,L"Hide",0,2.5f,-1,0,0} };
static const RowDef ROWS_PIN[] = { {pin0,3},{pin1,3},{pin2,3},{pin3,3},{pin4,2} };

enum { L_ABC, L_SYM, L_PIN, L_FN };
typedef struct { float x, y, w, h; } FR;
#define MAXK 64
static struct {
    HWND   wnd;
    Canvas cv;
    BOOL   open;
    int    layer, row, col;
    int    shift;              /* 0 off, 1 once, 2 caps */
    double lastShiftTap;
    float  s;                  /* dpi scale */
    int    W, H, X, Y;
    FR     rects[6][14];
    int    mods;               /* latched Ctrl / Alt / Win (one-shot) */
    const RowDef *rows; int nrows;
    int    flashR, flashC; double flashT;
    HFONT  fKey, fKeySmall, fSym, fHint, fHintB;
    double t0;                 /* fade-in start */
    BOOL   atTop;
} kb = { 0 };

static const RowDef *layer_rows(int l, int *n) {
    *n = l == L_FN ? 4 : 5;
    return l == L_SYM ? ROWS_SYM : l == L_PIN ? ROWS_PIN : l == L_FN ? ROWS_FN : ROWS_ABC;
}
static void kb_fonts(float s) {
    if (kb.fKey) { DeleteObject(kb.fKey); DeleteObject(kb.fKeySmall); DeleteObject(kb.fSym); DeleteObject(kb.fHint); DeleteObject(kb.fHintB); }
    kb.fKey      = mk_font((int)(21 * s), FW_NORMAL, g_uiFace);
    kb.fKeySmall = mk_font((int)(14.5f * s), FW_SEMIBOLD, g_uiFace);
    kb.fSym      = mk_font((int)(21 * s), FW_NORMAL, L"Segoe UI Symbol");
    kb.fHint     = mk_font((int)(12.5f * s), FW_NORMAL, g_uiFace);
    kb.fHintB    = mk_font((int)(11.5f * s), FW_BOLD, g_uiFace);
    if (g_fHintSym) DeleteObject(g_fHintSym);
    g_fHintSym   = mk_font((int)(12.5f * s), FW_BOLD, L"Segoe UI Symbol");
}

/* layout metrics */
static float KU(void) { return (kb.layer == L_PIN ? 58 : 54) * kb.s; }
static float KG(void) { return 7 * kb.s; }
static float KP(void) { return 16 * kb.s; }
static float HINT_H(void) { return 54 * kb.s; }     /* room between the last row of keys and the bottom */
static float SHADOW(void) { return 26 * kb.s; }

static void kb_layout(void) {
    kb.rows = layer_rows(kb.layer, &kb.nrows);
    float u = KU(), g = KG(), p = KP(), sh = SHADOW();
    BOOL grid = kb.layer != L_PIN;
    float maxw = 0;
    if (grid) maxw = GRID_COLS * u + (GRID_COLS - 1) * g;
    else for (int r = 0; r < kb.nrows; r++) {
        float w = 0; for (int c = 0; c < kb.rows[r].n; c++) w += kb.rows[r].keys[c].w * u + (c ? g : 0);
        if (w > maxw) maxw = w;
    }
    float panelW = maxw + p * 2, panelH = p + kb.nrows * u + (kb.nrows - 1) * g + HINT_H();
    kb.W = (int)ceilf(panelW + sh * 2); kb.H = (int)ceilf(panelH + sh * 2);
    for (int r = 0; r < kb.nrows; r++) {
        float y = sh + p + r * (u + g);
        if (grid) {
            /* fixed columns: a key in column c always sits at the same x, row after row */
            for (int c = 0; c < kb.rows[r].n; c++) {
                const KeyDef *k = &kb.rows[r].keys[c];
                float span = k->w;
                kb.rects[r][c].x = sh + p + k->col * (u + g); kb.rects[r][c].y = y;
                kb.rects[r][c].w = span * u + (span - 1) * g;  kb.rects[r][c].h = u;
            }
        } else {
            float w = 0; for (int c = 0; c < kb.rows[r].n; c++) w += kb.rows[r].keys[c].w * u + (c ? g : 0);
            float extra = (maxw - w), totalW = 0;
            for (int c = 0; c < kb.rows[r].n; c++) totalW += kb.rows[r].keys[c].w;
            float x = sh + p;
            for (int c = 0; c < kb.rows[r].n; c++) {
                float kw = kb.rows[r].keys[c].w * u + extra * (kb.rows[r].keys[c].w / totalW);
                kb.rects[r][c].x = x; kb.rects[r][c].y = y; kb.rects[r][c].w = kw; kb.rects[r][c].h = u;
                x += kw + g;
            }
        }
    }
}

static int pad_style(void);
/* translate Xbox names to the connected controller's names */
static void restyle(int *color, BOOL round, const wchar_t **btn, HFONT *font) {
    int st = pad_style();
    if (st == BTN_STYLE_PLAYSTATION) {
        if (round) {
            const wchar_t *b = *btn;
            if (!wcscmp(b, L"A")) { *btn = L"\u2715"; *color = 0x5B8DEF; }
            else if (!wcscmp(b, L"B")) { *btn = L"\u25CB"; *color = 0xE5504A; }
            else if (!wcscmp(b, L"X")) { *btn = L"\u25A1"; *color = 0xD77BBA; }
            else if (!wcscmp(b, L"Y")) { *btn = L"\u25B3"; *color = 0x3FBFA0; }
            if (g_fHintSym) *font = g_fHintSym;
        } else {
            if (!wcscmp(*btn, L"LB RB")) *btn = L"L1 R1"; else if (!wcscmp(*btn, L"LT")) *btn = L"L2";
            else if (!wcscmp(*btn, L"RT")) *btn = L"R2"; else if (!wcscmp(*btn, L"Menu")) *btn = L"Options";
            else if (!wcscmp(*btn, L"View")) *btn = L"Create";
        }
    } else if (st == BTN_STYLE_NINTENDO) {
        if (round) {
            const wchar_t *b = *btn; *color = 0xD8DBE2;
            if (!wcscmp(b, L"A")) *btn = L"B"; else if (!wcscmp(b, L"B")) *btn = L"A";
            else if (!wcscmp(b, L"X")) *btn = L"Y"; else if (!wcscmp(b, L"Y")) *btn = L"X";
        } else {
            if (!wcscmp(*btn, L"LB RB")) *btn = L"L R"; else if (!wcscmp(*btn, L"LT")) *btn = L"ZL";
            else if (!wcscmp(*btn, L"RT")) *btn = L"ZR"; else if (!wcscmp(*btn, L"Menu")) *btn = L"+";
            else if (!wcscmp(*btn, L"View")) *btn = L"\u2212";
        }
    }
}
static int hint_item(Canvas *cv, float x, float cy, int color, BOOL round, const wchar_t *btn, const wchar_t *label, BOOL dry) {
    HFONT bf = kb.fHintB; restyle(&color, round, &btn, &bf);
    float s = kb.s, d = 19 * s;
    float bw = round ? d : (float)text_width(cv, bf, btn) + 12 * s;
    float lw = (float)text_width(cv, kb.fHint, label);
    if (!dry) {
        if (round) {
            stroke_rrect(cv, x, cy - d / 2, d, d, d / 2, 1.2f * s, rgba(C_SUB, 0.9f), rgba(C_SUB, 0.9f));
            draw_text_ink_center(cv, bf, btn, x + d / 2, cy, rgba(C_SUB, 1));
        } else {
            stroke_rrect(cv, x, cy - d / 2, bw, d, 5 * s, 1.2f * s, rgba(C_SUB, 0.9f), rgba(C_SUB, 0.9f));
            draw_text_ink_center(cv, bf, btn, x + bw / 2, cy, rgba(C_SUB, 1));
        }
        RECT r2 = { (LONG)(x + bw + 6 * s), (LONG)(cy - 12 * s), (LONG)(x + bw + 6 * s + lw + 4), (LONG)(cy + 12 * s) };
        draw_text(cv, kb.fHint, label, r2, DT_LEFT | DT_VCENTER | DT_SINGLELINE, rgba(C_SUB, 1));
    }
    return (int)(bw + 6 * s + lw);
}

static void kb_render(void) {
    if (!kb.wnd) return;
    Canvas *cv = &kb.cv;
    if (!canvas_init(cv, kb.W, kb.H)) return;
    float s = kb.s, sh = SHADOW(), u = KU();
    float px = sh, py = sh, pw = kb.W - sh * 2, ph = kb.H - sh * 2, pr = 20 * s;
    /* panel */
    draw_rrect(cv, px, py + 8 * s, pw, ph, pr, sh, rgba(0, 0.55f), rgba(0, 0.55f));
    draw_rrect(cv, px, py, pw, ph, pr, 1, rgba(C_PANEL_T, 0.97f), rgba(C_PANEL_B, 0.98f));
    stroke_rrect(cv, px, py, pw, ph, pr, 1, rgba(0xffffff, 0.13f), rgba(0xffffff, 0.03f));

    BOOL upper = kb.shift != 0;
    double t = now_s();
    for (int r = 0; r < kb.nrows; r++) for (int c = 0; c < kb.rows[r].n; c++) {
        const KeyDef *k = &kb.rows[r].keys[c]; FR f = kb.rects[r][c];
        BOOL sel = (r == kb.row && c == kb.col);
        BOOL fn = k->type != K_CHAR && k->type != K_SPACE;
        BOOL flash = (r == kb.flashR && c == kb.flashC && t - kb.flashT < 0.12);
        BOOL shiftOn = (k->type == K_SHIFT && kb.shift) || (k->type == K_MOD && (kb.mods & k->vk)) || (k->type == K_FN && kb.layer == L_FN);
        float kr = 10 * s;
        if (sel) {
            /* hollow blue-purple outline, like the games in the library */
            draw_rrect(cv, f.x - 2 * s, f.y, f.w + 4 * s, f.h + 4 * s, kr + 4 * s, 14 * s, rgba(C_ACC1, 0.30f), rgba(C_ACC2, 0.30f));
            draw_rrect(cv, f.x, f.y, f.w, f.h, kr, 1, rgba(flash ? 0x5a5f6e : 0x3a3f4b, 1), rgba(flash ? 0x4d5260 : 0x30343e, 1));
            stroke_rrect(cv, f.x, f.y, f.w, f.h, kr, 2.2f * s, rgba(C_ACC1, 1), rgba(C_ACC2, 1));
        } else {
            draw_rrect(cv, f.x, f.y + 1.5f * s, f.w, f.h, kr, 1, rgba(0, 0.35f), rgba(0, 0.35f)); /* key base */
            Col top = rgba(fn ? C_FN_T : C_KEY_T, 1), bot = rgba(fn ? C_FN_B : C_KEY_B, 1);
            if (flash) { top = rgba(0x4a4f5c, 1); bot = rgba(0x3d414c, 1); }
            draw_rrect(cv, f.x, f.y, f.w, f.h, kr, 1, top, bot);
            stroke_rrect(cv, f.x, f.y, f.w, f.h, kr, 1, rgba(0xffffff, 0.09f), rgba(0xffffff, 0.0f));
            if (shiftOn) stroke_rrect(cv, f.x, f.y, f.w, f.h, kr, 1.6f * s, rgba(0xffffff, 0.75f), rgba(0xffffff, 0.75f));   /* held modifier */
        }
        const wchar_t *lab = (k->type == K_CHAR && upper && k->hi) ? k->hi : k->lo;
        BOOL symbolGlyph = k->sym != 0;
        HFONT font = symbolGlyph ? kb.fSym : (k->type == K_CHAR ? kb.fKey : kb.fKeySmall);
        Col tc = sel ? rgba(0xffffff, 1) : (fn ? rgba(C_SUB, 1) : rgba(C_TEXT, 1));
        if (shiftOn && !sel) tc = rgba(0xffffff, 1);
        RECT tr = { (LONG)f.x, (LONG)f.y, (LONG)(f.x + f.w), (LONG)(f.y + f.h - 1 * s) };
        draw_text(cv, font, lab, tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE, tc);
        /* caps-lock indicator dot */
        if (k->type == K_SHIFT && kb.shift == 2)
            draw_rrect(cv, f.x + f.w - 13 * s, f.y + 7 * s, 6 * s, 6 * s, 3 * s, 1, rgba(0x6fe38a, 1), rgba(0x6fe38a, 1));
        /* little hint of the shifted symbol on number keys */
        if (k->type == K_CHAR && !upper && k->hi && wcscmp(k->hi, k->lo) && !iswalpha(k->lo[0])) {
            RECT hr = { (LONG)(f.x + f.w - 18 * s), (LONG)(f.y + 3 * s), (LONG)(f.x + f.w - 4 * s), (LONG)(f.y + 18 * s) };
            draw_text(cv, kb.fHint, k->hi, hr, DT_RIGHT | DT_TOP | DT_SINGLELINE, sel ? rgba(0xffffff, 0.7f) : rgba(C_SUB, 0.75f));
        }
        (void)u;
    }
    /* controller hints */
    float cy = py + ph - HINT_H() / 2 - 3 * s, gapH = 16 * s;
    float pinTotal = 0;
    struct { int c; BOOL round; const wchar_t *b, *l; } H_ABC[] = {
        { C_A, 1, L"A", L"Type" }, { C_B, 1, L"B", L"Delete" }, { C_X, 1, L"X", L"Space" }, { C_Y, 1, L"Y", L"Close" },
        { 0, 0, L"LT", L"Shift" }, { 0, 0, L"RT", L"Next Page" }, { 0, 0, L"Menu", L"Enter" }, { 0, 0, L"LB RB", L"Cursor" }, { 0, 0, L"View", L"Close" } };
    struct { int c; BOOL round; const wchar_t *b, *l; } H_PIN[] = {
        { C_A, 1, L"A", L"Type" }, { C_B, 1, L"B", L"Delete" }, { 0, 0, L"Menu", L"Enter" }, { C_Y, 1, L"Y", L"Close" } };
    int n = kb.layer == L_PIN ? 4 : 9;
    float avail = pw - KP() * 2, total = 0; int fit = 0;
    (void)pinTotal;
    for (int pass = 0; pass < 2; pass++) {
    total = 0; fit = 0;
    for (int i = 0; i < n; i++) {
        int w = kb.layer == L_PIN ? hint_item(cv, 0, 0, H_PIN[i].c, H_PIN[i].round, H_PIN[i].b, H_PIN[i].l, TRUE)
                                  : hint_item(cv, 0, 0, H_ABC[i].c, H_ABC[i].round, H_ABC[i].b, H_ABC[i].l, TRUE);
        if (total + w + (fit ? gapH : 0) > avail) break;
        total += w + (fit ? gapH : 0); fit++;
    }
    if (fit == n) break;
    gapH = 9 * s;                              /* tighten spacing and try again */
    }
    float hx = px + (pw - total) / 2;
    for (int i = 0; i < fit; i++) {
        int w = kb.layer == L_PIN ? hint_item(cv, hx, cy, H_PIN[i].c, H_PIN[i].round, H_PIN[i].b, H_PIN[i].l, FALSE)
                                  : hint_item(cv, hx, cy, H_ABC[i].c, H_ABC[i].round, H_ABC[i].b, H_ABC[i].l, FALSE);
        hx += w + gapH;
    }
    double a = clampf((float)((t - kb.t0) / 0.14), 0, 1); a = a * a * (3 - 2 * a);
    int dy = (int)((1 - a) * 14 * s);
    present(kb.wnd, cv, kb.X, kb.Y + dy, (BYTE)(a * 255));
}

static void kb_place(void) {
    HWND fg = GetForegroundWindow();
    HMONITOR mon = MonitorFromWindow(fg ? fg : GetDesktopWindow(), MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = { sizeof mi }; GetMonitorInfoW(mon, &mi);
    float s = ui_scale(mon);
    if (s != kb.s || !kb.fKey) { kb.s = s; kb_fonts(s); }
    kb_layout();
    kb.X = (mi.rcWork.left + mi.rcWork.right - kb.W) / 2;
    kb.Y = mi.rcWork.bottom - kb.H + (int)(SHADOW() * 0.5f);
    kb.atTop = FALSE;
    /* if the text cursor is near the bottom, put the keyboard at the top instead */
    GUITHREADINFO gi = { sizeof gi };
    if (fg && GetGUIThreadInfo(GetWindowThreadProcessId(fg, NULL), &gi) && gi.hwndCaret) {
        POINT cp = { gi.rcCaret.left, gi.rcCaret.bottom }; ClientToScreen(gi.hwndCaret, &cp);
        if (cp.y > kb.Y + SHADOW() && cp.y < mi.rcWork.bottom) { kb.Y = mi.rcWork.top - (int)(SHADOW() * 0.5f); kb.atTop = TRUE; }
    }
}

static void kb_clamp_sel(void) {
    if (kb.row < 0) kb.row = 0; if (kb.row >= kb.nrows) kb.row = kb.nrows - 1;
    if (kb.col < 0) kb.col = 0; if (kb.col >= kb.rows[kb.row].n) kb.col = kb.rows[kb.row].n - 1;
}
static void kb_set_layer(int l) {
    if (l == kb.layer) return;
    FR old = kb.rects[kb.row][kb.col]; float ocx = old.x + old.w / 2 - SHADOW(); float relx = ocx / (kb.W - 2 * SHADOW());
    int oldRow = kb.row;
    kb.layer = l;
    int oldX = kb.X + kb.W / 2;
    kb_layout();
    kb.X = oldX - kb.W / 2;
    /* keep vertical anchoring (bottom or top) */
    HMONITOR mon = MonitorFromPoint((POINT){ oldX, kb.Y }, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = { sizeof mi }; GetMonitorInfoW(mon, &mi);
    if (!kb.atTop) kb.Y = mi.rcWork.bottom - kb.H + (int)(SHADOW() * 0.5f);
    kb.row = l == L_PIN ? 0 : (oldRow < kb.nrows ? oldRow : 0);
    /* nearest column by relative x */
    float best = 1e9f; int bc = 0;
    for (int c = 0; c < kb.rows[kb.row].n; c++) {
        FR f = kb.rects[kb.row][c]; float cx = (f.x + f.w / 2 - SHADOW()) / (kb.W - 2 * SHADOW());
        if (fabsf(cx - relx) < best) { best = fabsf(cx - relx); bc = c; }
    }
    kb.col = l == L_PIN ? 1 : bc;
    kb_clamp_sel();
}
static void kb_show(int layer) {
    if (!kb.wnd) return;
    kb.layer = layer; kb.shift = 0; kb.mods = 0;
    kb_place();
    kb.row = layer == L_PIN ? 0 : 2; kb.col = layer == L_PIN ? 1 : 4; kb_clamp_sel();
    kb.flashR = -1;
    kb.t0 = now_s();
    kb.open = TRUE;
    haptic(HAP_SOFT);
    kb_render();
    SetWindowPos(kb.wnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}
static void kb_hide(void) {
    if (!kb.open) return;
    kb.open = FALSE;
    g_suppress |= g_btn;
    ShowWindow(kb.wnd, SW_HIDE);
    canvas_free(&kb.cv);
}
static void kb_move(int dr, int dc) {
    haptic(HAP_TICK);
    if (dc) {
        int n = kb.rows[kb.row].n;
        kb.col = (kb.col + dc + n) % n;
    }
    if (dr) {
        FR f = kb.rects[kb.row][kb.col]; float cx = f.x + f.w / 2;
        kb.row = (kb.row + dr + kb.nrows) % kb.nrows;
        float best = 1e9f; int bc = 0;
        for (int c = 0; c < kb.rows[kb.row].n; c++) {
            FR g = kb.rects[kb.row][c]; float d = fabsf(g.x + g.w / 2 - cx);
            if (d < best) { best = d; bc = c; }
        }
        kb.col = bc;
    }
    kb_render();
}
/* press the latched modifiers, tap the key, release them: Ctrl+C, Win+Shift+S, Alt+F4 ... */
static void send_combo(WORD vk, int mods, BOOL shift) {
    if (mods & KM_CTRL) send_vk(VK_CONTROL, FALSE);
    if (mods & KM_ALT)  send_vk(VK_MENU, FALSE);
    if (mods & KM_WIN)  send_vk(VK_LWIN, FALSE);
    if (shift)           send_vk(VK_SHIFT, FALSE);
    tap_vk(vk);
    if (shift)           send_vk(VK_SHIFT, TRUE);
    if (mods & KM_WIN)  send_vk(VK_LWIN, TRUE);
    if (mods & KM_ALT)  send_vk(VK_MENU, TRUE);
    if (mods & KM_CTRL) send_vk(VK_CONTROL, TRUE);
}
static void kb_after_key(void) { kb.mods = 0; if (kb.shift == 1) kb.shift = 0; }
static void kb_activate(int r, int c) {
    haptic(HAP_PRESS);
    const KeyDef *k = &kb.rows[r].keys[c];
    kb.flashR = r; kb.flashC = c; kb.flashT = now_s();
    switch (k->type) {
    case K_CHAR: {
        const wchar_t *s = (kb.shift && k->hi) ? k->hi : k->lo;
        if (kb.mods) {                                   /* shortcut: send the key itself with the modifiers */
            HWND fg = GetForegroundWindow();
            SHORT v = VkKeyScanExW(towlower(k->lo[0]), GetKeyboardLayout(fg ? GetWindowThreadProcessId(fg, NULL) : 0));
            if (v != -1) send_combo(LOBYTE(v), kb.mods, kb.shift != 0 || (HIBYTE(v) & 1));
            kb_after_key(); break;
        }
        for (; *s; s++) type_char(*s);
        if (kb.shift == 1) kb.shift = 0;
        break; }
    case K_SPACE: if (kb.mods) send_combo(VK_SPACE, kb.mods, kb.shift != 0); else type_char(L' '); kb_after_key(); break;
    case K_BKSP: case K_TAB: case K_LEFT: case K_RIGHT: case K_VK:
        send_combo(k->vk, kb.mods, kb.shift != 0 && (kb.mods || k->type == K_VK || k->type == K_LEFT || k->type == K_RIGHT)); kb_after_key(); break;
    case K_ENTER: send_combo(VK_RETURN, kb.mods, kb.shift != 0 && kb.mods); kb_after_key(); if (kb.layer == L_PIN) { kb_hide(); return; } break;
    case K_MOD: kb.mods ^= k->vk; break;
    case K_FN:  kb_set_layer(kb.layer == L_FN ? L_ABC : L_FN); break;
    case K_SHIFT: {
        double t = now_s();
        if (kb.shift == 0) kb.shift = (t - kb.lastShiftTap < 0.4) ? 2 : 1;
        else kb.shift = (kb.shift == 1 && t - kb.lastShiftTap < 0.4) ? 2 : 0;
        kb.lastShiftTap = t; break; }
    case K_SYM: kb_set_layer(L_SYM); break;
    case K_ABC: kb_set_layer(L_ABC); break;
    case K_PIN: kb_set_layer(L_PIN); break;
    case K_HIDE: kb_hide(); return;
    }
    kb_render();
}
static void kb_toggle_shift(void) {
    for (int r = 0; r < kb.nrows; r++) for (int c = 0; c < kb.rows[r].n; c++)
        if (kb.rows[r].keys[c].type == K_SHIFT) { int or_ = kb.row, oc = kb.col; kb_activate(r, c); kb.row = or_; kb.col = oc; kb_render(); return; }
    /* no shift key on this layer: just toggle state */
    kb.shift = kb.shift ? 0 : 1; kb_render();
}

static LRESULT CALLBACK kb_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_LBUTTONDOWN: {
        float x = (float)(short)LOWORD(l), y = (float)(short)HIWORD(l);
        for (int r = 0; r < kb.nrows; r++) for (int c = 0; c < kb.rows[r].n; c++) {
            FR f = kb.rects[r][c];
            if (x >= f.x && x < f.x + f.w && y >= f.y && y < f.y + f.h) { kb.row = r; kb.col = c; kb_activate(r, c); return 0; }
        }
        return 0; }
    case WM_SETCURSOR: SetCursor(LoadCursor(NULL, IDC_ARROW)); return TRUE;
    }
    return DefWindowProcW(h, m, w, l);
}


/* ------------------------------------------------------------------ */
/*  Is the focused box numbers-only? (then show the PIN pad)           */
/* ------------------------------------------------------------------ */
static const GUID PP_CLSID_CUIAutomation = { 0xff48dba4, 0x60ef, 0x4201, { 0xaa, 0x87, 0x54, 0x10, 0x3e, 0xef, 0x59, 0x4e } };
static const GUID PP_IID_IUIAutomation   = { 0x30cbe57d, 0xd9d0, 0x452a, { 0xab, 0x13, 0x7a, 0xc5, 0xac, 0x48, 0x25, 0xee } };
static const GUID PP_IID_IUIAutomation2  = { 0x34723aff, 0x0c9d, 0x49d0, { 0x98, 0x96, 0x7a, 0xb5, 0x2d, 0xf8, 0xcd, 0x8a } };

static BOOL has_word(const wchar_t *text, const wchar_t *w) {
    size_t n = wcslen(w);
    for (const wchar_t *p = wcsstr(text, w); p; p = wcsstr(p + 1, w)) {
        BOOL before = (p == text) || !iswalpha(p[-1]);
        BOOL after  = !iswalpha(p[n]);
        if (before && after) return TRUE;
    }
    return FALSE;
}
static void append_bstr(wchar_t *buf, size_t cap, BSTR b) {
    if (!b) return;
    size_t len = wcslen(buf);
    if (len + 2 < cap) { wcsncat(buf, L" ", cap - len - 1); wcsncat(buf, b, cap - wcslen(buf) - 1); }
    SysFreeString(b);
}
/* What has keyboard focus?  0 = not a text box, 1 = text box, 2 = numbers-only box */
static int focused_text_kind(void) {
    HWND fg = GetForegroundWindow();
    if (!fg || fg == kb.wnd || fg == g_toastWnd) return 0;
    /* classic Windows text boxes */
    GUITHREADINFO gi = { sizeof gi };
    if (GetGUIThreadInfo(GetWindowThreadProcessId(fg, NULL), &gi) && gi.hwndFocus) {
        wchar_t cls[64] = L""; GetClassNameW(gi.hwndFocus, cls, 64);
        for (wchar_t *p = cls; *p; p++) *p = towlower(*p);
        if (wcsstr(cls, L"edit")) {
            LONG st = GetWindowLongW(gi.hwndFocus, GWL_STYLE);
            if (st & ES_READONLY) return 0;
            return (st & ES_NUMBER) ? 2 : 1;
        }
    }
    /* modern apps and browsers, via UI Automation (loaded only when first needed) */
    static IUIAutomation *uia; static BOOL tried;
    if (!uia && !tried) {
        tried = TRUE;
        CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
        if (SUCCEEDED(CoCreateInstance(&PP_CLSID_CUIAutomation, NULL, CLSCTX_INPROC_SERVER, &PP_IID_IUIAutomation, (void **)&uia)) && uia) {
            IUIAutomation2 *u2 = NULL;   /* never hang on a frozen app */
            if (SUCCEEDED(IUIAutomation_QueryInterface(uia, &PP_IID_IUIAutomation2, (void **)&u2)) && u2) {
                IUIAutomation2_put_ConnectionTimeout(u2, 600); IUIAutomation2_put_TransactionTimeout(u2, 600);
                IUIAutomation2_Release(u2);
            }
        } else uia = NULL;
    }
    if (!uia) return 0;
    IUIAutomationElement *el = NULL; int kind = 0;
    if (SUCCEEDED(IUIAutomation_GetFocusedElement(uia, &el)) && el) {
        CONTROLTYPEID ct = 0; IUIAutomationElement_get_CurrentControlType(el, &ct);
        if (ct == UIA_SpinnerControlTypeId) kind = 2;              /* <input type=number>, number pickers */
        else if (ct == UIA_EditControlTypeId) {
            VARIANT v; VariantInit(&v);
            BOOL ro = SUCCEEDED(IUIAutomationElement_GetCurrentPropertyValue(el, UIA_ValueIsReadOnlyPropertyId, &v)) && v.vt == VT_BOOL && v.boolVal;
            VariantClear(&v);
            if (!ro) {
                kind = 1;
                wchar_t txt[1024] = L""; BSTR b;
                b = NULL; if (SUCCEEDED(IUIAutomationElement_get_CurrentName(el, &b))) append_bstr(txt, 1024, b);
                b = NULL; if (SUCCEEDED(IUIAutomationElement_get_CurrentAutomationId(el, &b))) append_bstr(txt, 1024, b);
                b = NULL; if (SUCCEEDED(IUIAutomationElement_get_CurrentHelpText(el, &b))) append_bstr(txt, 1024, b);
                for (wchar_t *p = txt; *p; p++) *p = towlower(*p);
                static const wchar_t *words[] = { L"pin", L"passcode", L"otp", L"zip", L"cvv", L"cvc",
                    L"one-time code", L"verification code", L"security code", L"authentication code", L"6-digit", L"digit code" };
                for (size_t i = 0; i < sizeof words / sizeof *words; i++) if (has_word(txt, words[i])) { kind = 2; break; }
            }
        }
        IUIAutomationElement_Release(el);
    }
    return kind;
}
static BOOL focused_wants_numbers(void) { return focused_text_kind() == 2; }

/* ------------------------------------------------------------------ */
/*  Game detection                                                     */
/* ------------------------------------------------------------------ */
static BOOL g_gameActive, g_override, g_quickOverride;
static HANDLE g_gameProc;            /* the game we launched (defined with the library glue) */
static DWORD g_gamePid;              /* game started from the library */
static double g_gameStartT;
static double g_lastGameCheck;

/* games you added yourself (e.g. a recomp's .exe): anything running from their folder is that game */
static BOOL in_custom_game_folder(const wchar_t *path) {
    wchar_t lp[MAX_PATH]; wcsncpy(lp, path, MAX_PATH - 1); lp[MAX_PATH - 1] = 0; for (wchar_t *c = lp; *c; c++) *c = towlower(*c);
    for (int i = 0; i < library_count(); i++) {
        HostGame *g = library_get(i);
        if (strncmp(g->g.id, "custom:", 7) || !g->installDir[0]) continue;
        int depth = 0; for (const wchar_t *c = g->installDir; *c; c++) if (*c == L'\\') depth++;
        if (depth < 3 || (wcsstr(g->installDir, L"\\desktop\\") && depth < 5)) continue;   /* never a whole drive / the Desktop itself */
        if (!wcsncmp(lp, g->installDir, wcslen(g->installDir))) return TRUE;
    }
    return FALSE;
}
static BOOL foreground_is_game(void) {
    HWND fg = GetForegroundWindow();
    BOOL trackedGameAlive = g_gameProc && WaitForSingleObject(g_gameProc, 0) == WAIT_TIMEOUT;
    if (!fg) return trackedGameAlive;                     /* nothing in front: only a running game we launched counts */
    if (fg == kb.wnd || fg == g_toastWnd || (g_ovWnd && fg == g_ovWnd)) return g_gameActive;
    DWORD pid = 0; GetWindowThreadProcessId(fg, &pid);
    if (pid == GetCurrentProcessId()) return launcher_is_open() ? g_gameActive : FALSE;
    if (g_gamePid && pid == g_gamePid) return TRUE;
    if (g_gamePid && now_s() - g_gameStartT < 30) return TRUE;   /* still loading: don't grab the controller */
    wchar_t path[MAX_PATH] = L""; DWORD n = MAX_PATH;
    HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (ph) { if (!QueryFullProcessImageNameW(ph, 0, path, &n)) path[0] = 0; CloseHandle(ph); }
    for (wchar_t *p = path; *p; p++) *p = towlower(*p);
    const wchar_t *exe = wcsrchr(path, L'\\'); exe = exe ? exe + 1 : path;

    /* controller-native apps (Xbox mode, Steam Big Picture, ...) */
    if (*exe && list_has(cfg.controllerApps, exe)) return TRUE;
    wchar_t title[128] = L""; GetWindowTextW(fg, title, 128);
    if (wcsstr(title, L"Big Picture")) return TRUE;

    if (*exe && list_has(cfg.gameExes, exe)) return TRUE;
    if (*exe && list_has(cfg.notGames, exe)) return FALSE;
    if (*path && list_in_path(cfg.gameFolders, path)) return TRUE;
    if (*path && in_custom_game_folder(path)) return TRUE;

    /* browsers (Chrome, Edge, Brave, Opera, Firefox...), Electron apps and Store apps like Netflix:
       full screen there means a video, not a game */
    { wchar_t cls[64] = L""; GetClassNameW(fg, cls, 64);
      if (!wcsncmp(cls, L"Chrome_WidgetWin_", 17) || !wcscmp(cls, L"MozillaWindowClass") ||
          !wcscmp(cls, L"ApplicationFrameWindow") || !wcscmp(cls, L"Windows.UI.Core.CoreWindow")) return FALSE; }

    QUERY_USER_NOTIFICATION_STATE q;
    if (SHQueryUserNotificationState(&q) == S_OK) {
        if (q == QUNS_RUNNING_D3D_FULL_SCREEN) return TRUE;
        if (q == QUNS_BUSY) {
            /* a full-screen window that isn't a browser/player: very likely a borderless game */
            RECT wr; MONITORINFO mi = { sizeof mi };
            if (GetWindowRect(fg, &wr) && GetMonitorInfoW(MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST), &mi) &&
                wr.left <= mi.rcMonitor.left && wr.top <= mi.rcMonitor.top &&
                wr.right >= mi.rcMonitor.right && wr.bottom >= mi.rcMonitor.bottom) return TRUE;
        }
    }
    return FALSE;
}

/* ------------------------------------------------------------------ */
/*  Tray icon & startup                                                */
/* ------------------------------------------------------------------ */
static HWND g_main;
/* ---- temporary diagnostics: what the loading cover does, in WinPlay\\cover-log.txt ---- */
static wchar_t g_exePath[MAX_PATH];
static void dbg(const char *fmt, ...) {
    static wchar_t path[MAX_PATH];
    if (!path[0]) { wcscpy(path, g_exePath); wchar_t *sl = wcsrchr(path, L'\\'); if (!sl) return; wcscpy(sl + 1, L"cover-log.txt"); }
    char line[700]; va_list ap; va_start(ap, fmt); vsnprintf(line, sizeof line, fmt, ap); va_end(ap);
    SYSTEMTIME st; GetLocalTime(&st);
    char out[760]; int n = snprintf(out, sizeof out, "%02d:%02d:%02d.%03d %s\r\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, line);
    HANDLE f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, 0, NULL);
    if (f != INVALID_HANDLE_VALUE) { DWORD w; WriteFile(f, out, (DWORD)n, &w, NULL); CloseHandle(f); }
}
static void dbg_win(const char *what, HWND h) {
    if (!h) { dbg("%s: (none)", what); return; }
    wchar_t cls[80] = L"", ttl[80] = L""; GetClassNameW(h, cls, 80); GetWindowTextW(h, ttl, 80);
    RECT r = { 0 }; GetWindowRect(h, &r);
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    LONG st = GetWindowLongW(h, GWL_STYLE), ex = GetWindowLongW(h, GWL_EXSTYLE);
    dbg("%s: %p pid %lu class '%ls' title '%ls' rect %ld,%ld %ldx%ld style %08lx ex %08lx vis %d topmost %d", what, (void *)h, pid, cls, ttl,
        r.left, r.top, r.right - r.left, r.bottom - r.top, (unsigned long)st, (unsigned long)ex, IsWindowVisible(h), (ex & WS_EX_TOPMOST) != 0);
}
static BOOL g_gameHide; static void game_pointer_raw(LPARAM l); static void game_pointer_hide(void); static void game_pointer_show(void);
static NOTIFYICONDATAW g_nid;
static UINT g_taskbarCreated;
static BOOL g_mouseOn;

static BOOL perf_on(void);
static void perf_toggle(void);
int signin_setup_run(void); void signin_reset_fails(void); int signin_is_on(void); int signin_refresh_dll(int elevated);
static void signin_open(void) {
    wchar_t exe[MAX_PATH]; GetModuleFileNameW(NULL, exe, MAX_PATH);
    ShellExecuteW(NULL, L"runas", exe, L"--signin-setup", NULL, SW_SHOWNORMAL);
}
enum { ID_MOUSE = 100, ID_PERF = 150, ID_SIGNIN = 151, ID_LIBRARY = 101, ID_KEYBOARD, ID_PINPAD, ID_STARTUP, ID_SETTINGS, ID_RELOAD, ID_UPDATE, ID_HELP, ID_QUIT };
static const wchar_t *RUN_KEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

static void ini_write_num(const wchar_t *sec, const wchar_t *key, float v);
/* ---- Windows' own touch keyboard: kept quiet while WinPlay's keyboard pops up in text boxes ----
   Otherwise both appear. Same as Settings > Time & language > Typing > Touch keyboard > Show: Never.
   Your own settings are remembered and put back if you turn WinPlay's pop-up keyboard off. */
static void windows_touch_kb(BOOL allow) {
    static const wchar_t *KEY = L"Software\\Microsoft\\TabletTip\\1.7";
    static const wchar_t *vals[2] = { L"TouchKeyboardTapInvoke", L"EnableDesktopModeAutoInvoke" };
    HKEY k; if (RegCreateKeyExW(HKEY_CURRENT_USER, KEY, 0, NULL, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, NULL, &k, NULL) != ERROR_SUCCESS) return;
    for (int i = 0; i < 2; i++) {
        wchar_t saved[32]; GetPrivateProfileStringW(L"Keyboard", vals[i], L"", saved, 32, g_iniPath);
        if (!allow) {
            DWORD cur = 0, sz = sizeof cur; BOOL has = RegQueryValueExW(k, vals[i], NULL, NULL, (BYTE *)&cur, &sz) == ERROR_SUCCESS;
            if (!saved[0]) { wchar_t v[16]; swprintf(v, 16, L"%ld", has ? (long)cur : -1L); WritePrivateProfileStringW(L"Keyboard", vals[i], v, g_iniPath); }
            DWORD z = 0; RegSetValueExW(k, vals[i], 0, REG_DWORD, (const BYTE *)&z, sizeof z);
        } else if (saved[0]) {
            long old = wcstol(saved, NULL, 10);
            if (old < 0) RegDeleteValueW(k, vals[i]); else { DWORD o = (DWORD)old; RegSetValueExW(k, vals[i], 0, REG_DWORD, (const BYTE *)&o, sizeof o); }
            WritePrivateProfileStringW(L"Keyboard", vals[i], NULL, g_iniPath);
        }
    }
    RegCloseKey(k);
}
/* ---- Run as administrator ----
   Windows won't let a normal app send mouse / keyboard input to an app running as administrator
   (G-Helper, Task Manager, installers). Running PadPilot elevated fixes that. It's started by a
   scheduled task with highest privileges, so there's one UAC prompt when you turn it on and none after. */
static BOOL self_elevated(void) {
    HANDLE tok; TOKEN_ELEVATION e = { 0 }; DWORD n = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return FALSE;
    GetTokenInformation(tok, TokenElevation, &e, sizeof e, &n); CloseHandle(tok);
    return e.TokenIsElevated != 0;
}
static BOOL run_elevated_ps(const wchar_t *script) {
    wchar_t args[3000]; swprintf(args, 3000, L"-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -Command \"%ls\"", script);
    SHELLEXECUTEINFOW sei = { sizeof sei }; sei.lpVerb = L"runas"; sei.lpFile = L"powershell.exe"; sei.lpParameters = args; sei.nShow = SW_HIDE;
    sei.fMask = SEE_MASK_NOASYNC;
    return ShellExecuteExW(&sei);             /* FALSE if the UAC prompt was declined */
}
static void startup_set(BOOL on);
static void set_run_as_admin(BOOL on) {
    wchar_t sc[2400];
    if (on) {
        /* a sign-in task with highest privileges; allowed on battery, never time-limited; then restart through it */
        swprintf(sc, 2400,
            L"$a=New-ScheduledTaskAction -Execute '%ls';"
            L"$t=New-ScheduledTaskTrigger -AtLogOn -User $env:USERNAME;"
            L"$s=New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit ([TimeSpan]::Zero) -MultipleInstances IgnoreNew;"
            L"$p=New-ScheduledTaskPrincipal -UserId $env:USERNAME -RunLevel Highest -LogonType Interactive;"
            L"Register-ScheduledTask -TaskName WinPlay -Action $a -Trigger $t -Settings $s -Principal $p -Force | Out-Null;"
            L"Stop-Process -Name WinPlay,PadPilot -Force -ErrorAction SilentlyContinue; Start-Sleep -Seconds 1; Start-ScheduledTask -TaskName WinPlay", g_exePath);
        if (!run_elevated_ps(sc)) { toast(L"Run as Administrator Not Turned On", L"Windows asked for permission and it wasn't given", 0x6b7080); return; }
        HKEY k; if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) { RegDeleteValueW(k, APP_NAME); RegCloseKey(k); }
        cfg.runAsAdmin = 1; ini_write_num(L"General", L"RunAsAdmin", 1);
    } else {
        cfg.runAsAdmin = 0; ini_write_num(L"General", L"RunAsAdmin", 0);
        run_elevated_ps(L"Unregister-ScheduledTask -TaskName WinPlay -Confirm:$false -ErrorAction SilentlyContinue; Unregister-ScheduledTask -TaskName PadPilot -Confirm:$false -ErrorAction SilentlyContinue");
        startup_set(TRUE);
        toast(L"Run as Administrator Off", L"Takes effect next time it starts", 0x6b7080);
    }
}
static void migrate_run_key(void) {   /* "PadPilot" start-up entry from before the rename -> "WinPlay" */
    HKEY k; if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &k) != ERROR_SUCCESS) return;
    if (RegQueryValueExW(k, L"PadPilot", NULL, NULL, NULL, NULL) == ERROR_SUCCESS) {
        RegDeleteValueW(k, L"PadPilot");
        if (!cfg.runAsAdmin) { wchar_t v[MAX_PATH + 4]; swprintf(v, MAX_PATH + 4, L"\"%ls\"", g_exePath);
            RegSetValueExW(k, APP_NAME, 0, REG_SZ, (const BYTE *)v, (DWORD)((wcslen(v) + 1) * sizeof(wchar_t))); }
    }
    RegCloseKey(k);
}
static BOOL startup_enabled(void) {
    if (cfg.runAsAdmin) return TRUE;                 /* the scheduled task starts it at sign-in */
    HKEY k; BOOL on = FALSE;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_QUERY_VALUE, &k) == ERROR_SUCCESS) {
        on = RegQueryValueExW(k, APP_NAME, NULL, NULL, NULL, NULL) == ERROR_SUCCESS; RegCloseKey(k);
    }
    return on;
}
static void startup_set(BOOL on) {
    if (cfg.runAsAdmin && !on) { set_run_as_admin(FALSE); on = FALSE; }
    if (cfg.runAsAdmin && on) return;
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) != ERROR_SUCCESS) return;
    if (on) {
        wchar_t v[MAX_PATH + 4]; swprintf(v, MAX_PATH + 4, L"\"%ls\"", g_exePath);
        RegSetValueExW(k, APP_NAME, 0, REG_SZ, (const BYTE *)v, (DWORD)((wcslen(v) + 1) * sizeof(wchar_t)));
    } else RegDeleteValueW(k, APP_NAME);
    RegCloseKey(k);
}
static void tray_update_tip(void) {
    const wchar_t *st = g_gameActive && !g_override ? L"paused for game" : (g_mouseOn ? L"mouse mode on" : L"mouse mode off");
    swprintf(g_nid.szTip, 128, L"%ls - %ls%ls", g_appName, st, g_pad < 0 ? L" (no controller)" : L"");
    g_nid.uFlags = NIF_TIP; Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}
static void tray_add(void) {
    ZeroMemory(&g_nid, sizeof g_nid);
    g_nid.cbSize = sizeof g_nid; g_nid.hWnd = g_main; g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP; g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon = (HICON)LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                    GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    if (!g_nid.hIcon) g_nid.hIcon = LoadIcon(NULL, IDI_APPLICATION);
    wcscpy(g_nid.szTip, g_appName);
    Shell_NotifyIconW(NIM_ADD, &g_nid);
    { static BOOL reg; if (!reg) { HMODULE w = LoadLibraryW(L"wtsapi32.dll"); BOOL (WINAPI *f)(HWND, DWORD) = w ? (BOOL (WINAPI *)(HWND, DWORD))(void *)GetProcAddress(w, "WTSRegisterSessionNotification") : NULL; if (f) reg = f(g_main, 0); } }
    tray_update_tip();
}

static const wchar_t *HELP_TEXT =
L"MOUSE MODE\n"
L"  Left stick\t\tMove pointer\n"
L"  Right stick\t\tScroll (up/down and sideways)\n"
L"  A  or  RT\t\tLeft click (hold to drag)\n"
L"  X\t\t\tRight click\n"
L"  B\t\t\tBack / Escape\n"
L"  Y\t\t\tOpen keyboard (PIN pad for number boxes)\n"
L"  LT (hold)\t\tSlow, precise pointer\n"
L"  LB / RB\t\tBrowser back / forward\n"
L"  LB+RB+LT+RT\t\tOpen / hide G-Helper (works in games too)\n"
L"  D-pad\t\t\tArrow keys\n"
L"  Left stick click\tMiddle click\n"
L"  Right stick click\tOpen PIN pad\n"
L"  Menu\t\t\tStart menu\n"
L"  View\t\t\tSwitch windows (Task View)\n"
L"\n"
L"  Home (click)\t\tGame library\n"
L"  Touchpad\t\tMove pointer, click, 2 fingers scroll\n"
L"  Hold View + Menu\tTurn mouse mode on/off\n"
L"\n"
L"KEYBOARD\n"
L"  D-pad / left stick\tPick a key\n"
L"  A\t\t\tType it\n"
L"  B\t\t\tBackspace\n"
L"  X\t\t\tSpace\n"
L"  Y\t\t\tClose keyboard\n"
L"  LB / RB\t\tMove text cursor\n"
L"  LT\t\t\tShift (tap twice for caps)\n"
L"  RT\t\t\tLetters / symbols / Fn keys\n"
L"  Ctrl Win Alt keys\tTap to hold for a shortcut (e.g. Win, Shift, S)\n"
L"  Menu\t\t\tEnter\n"
L"  View\t\t\tClose keyboard\n"
L"  Right stick\t\tMove pointer\n"
L"\n"
L"GAMES\n"
L"  It steps aside automatically while a game is in front.\n"
L"  Holding View + Menu in a game turns mouse mode on anyway.\n"
L"  Add games that aren't detected under [Games] in Settings.";

static void set_mouse(BOOL on, BOOL announce);
static void tick(void);
static BOOL launcher_show(void);
/* Menus and message boxes run their own message loop; keep the controller working meanwhile */
static void modal_begin(void) { SetTimer(g_main, 1, 10, NULL); }
static void modal_end(void)   { KillTimer(g_main, 1); }

static void tray_menu(void) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | (g_mouseOn ? MF_CHECKED : 0), ID_MOUSE, L"Mouse Mode\tView + Menu");
    AppendMenuW(m, MF_STRING | (perf_on() ? MF_CHECKED : 0), ID_PERF, L"Performance Overlay");
    AppendMenuW(m, MF_STRING, ID_LIBRARY, L"Open Game Library\tHome");
    AppendMenuW(m, MF_STRING, ID_KEYBOARD, L"Show Keyboard\tY");
    AppendMenuW(m, MF_STRING, ID_PINPAD, L"Show PIN Pad");
    AppendMenuW(m, MF_STRING | (signin_is_on() ? MF_CHECKED : 0), ID_SIGNIN, L"Controller Sign-in\u2026");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING | (startup_enabled() ? MF_CHECKED : 0), ID_STARTUP, L"Start with Windows");
    AppendMenuW(m, MF_STRING, ID_SETTINGS, L"Settings...");
    AppendMenuW(m, MF_STRING, ID_RELOAD, L"Reload Settings");
    AppendMenuW(m, MF_STRING, ID_UPDATE, L"Check for Updates");
    AppendMenuW(m, MF_STRING, ID_HELP, L"Controls...");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    { wchar_t q[64]; swprintf(q, 64, L"Quit %ls", g_appName); AppendMenuW(m, MF_STRING, ID_QUIT, q); }
    POINT p; GetCursorPos(&p);
    SetForegroundWindow(g_main);
    modal_begin();
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, p.x, p.y, 0, g_main, NULL);
    PostMessageW(g_main, WM_NULL, 0, 0);
    DestroyMenu(m);
    modal_end();
    switch (cmd) {
    case ID_MOUSE: set_mouse(!g_mouseOn, TRUE); break;
    case ID_PERF: perf_toggle(); break;
    case ID_SIGNIN: signin_open(); break;
    case ID_LIBRARY: launcher_show(); break;
    case ID_KEYBOARD: kb_show(L_ABC); break;
    case ID_PINPAD: kb_show(L_PIN); break;
    case ID_STARTUP: startup_set(!startup_enabled()); break;
    case ID_SETTINGS: ShellExecuteW(NULL, L"open", L"notepad.exe", g_iniPath, NULL, SW_SHOWNORMAL); break;
    case ID_RELOAD: load_config(); toast(L"Settings Reloaded", NULL, C_A); break;
    case ID_UPDATE: update_check_now(); toast(L"Checking for Updates", NULL, C_A); break;
    case ID_HELP: modal_begin(); MessageBoxW(NULL, HELP_TEXT, g_appName, MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND); modal_end(); break;
    case ID_QUIT: DestroyWindow(g_main); break;
    }
}

static LRESULT CALLBACK main_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == g_taskbarCreated && m) { tray_add(); return 0; }
    switch (m) {
    case 0x02B1:   /* WM_WTSSESSION_CHANGE: unlocked (by any method) lifts the 3-wrong-codes lock */
        if (w == 0x8) signin_reset_fails();
        return 0;
    case WM_INPUT:
        if (g_gameHide) game_pointer_raw(l);
        break;
    case WM_TRAY:
        if (LOWORD(l) == WM_RBUTTONUP || LOWORD(l) == WM_LBUTTONUP || LOWORD(l) == WM_CONTEXTMENU) tray_menu();
        return 0;
    case WM_TIMER:
        if (w == 1) tick();
        return 0;
    case WM_DESTROY:
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

/* ------------------------------------------------------------------ */
/*  Controller logic                                                   */
/* ------------------------------------------------------------------ */
static BOOL effective_on(void) { return g_mouseOn && (!g_gameActive || g_override); }

static void set_mouse(BOOL on, BOOL announce) {
    if (announce) haptic(HAP_LAUNCH);
    if (g_gameActive) {
        g_override = on; g_mouseOn = TRUE;
        if (!on) { kb_hide(); release_all_mouse(); }
        if (announce) toast(on ? L"Mouse Mode On" : L"Mouse Mode Off", on ? L"Overriding game detection" : L"Your game has the controller", on ? C_A : 0x6b7080);
    } else {
        g_mouseOn = on;
        if (!on) { kb_hide(); release_all_mouse(); }
        if (announce) toast(on ? L"Mouse Mode On" : L"Mouse Mode Off", on ? L"Left stick moves  \u2022  Right stick scrolls" : L"Hold View + Menu to turn it back on", on ? C_A : 0x6b7080);
    }
    tray_update_tip();
}

/* stick helpers */
static void stick(SHORT sx, SHORT sy, float dz, float *ox, float *oy, float *omag) {
    float x = sx / 32767.f, y = sy / 32767.f;
    x = clampf(x, -1, 1); y = clampf(y, -1, 1);
    float m = sqrtf(x * x + y * y);
    if (m < dz) { *ox = *oy = *omag = 0; return; }
    float nm = clampf((m - dz) / (1 - dz), 0, 1);
    *ox = x / m; *oy = y / m; *omag = nm;
}

/* auto-repeat for held directional inputs */
typedef struct { int dir; double next; } Repeat;
static BOOL repeat_fire(Repeat *r, int dir, double t, double delay, double rate) {
    if (dir == 0) { r->dir = 0; return FALSE; }
    if (dir != r->dir) { r->dir = dir; r->next = t + delay; return TRUE; }
    if (t >= r->next) { r->next = t + rate; return TRUE; }
    return FALSE;
}
static int stick_dir4(float x, float y, float mag) {   /* 1 up 2 down 3 left 4 right */
    if (mag < 0.45f) return 0;
    if (fabsf(x) > fabsf(y)) return x > 0 ? 4 : 3;
    return y > 0 ? 1 : 2;
}

static Repeat rpDpad, rpStick, rpBksp, rpCursor;
static double g_chordT0 = -1; static BOOL g_chordFired, g_viewDirty, g_menuDirty;
static int  g_homeClicks;
/* Home: a click (on release) opens the library; holding it ~0.6 s toggles mouse mode, same as View + Menu.
   Needed for streaming: Moonlight turns View + Menu into Home when it thinks the pad has no Home button. */
static double g_guideT0 = -1, g_guideLastDown = -10; static BOOL g_guideHoldFired;
/* View / Menu taps in mouse mode wait a moment, so a View + Menu chord that Moonlight turned into Home
   doesn't also open Task View / Start */
static double g_viewTapAt = -1, g_menuTapAt = -1;
static double g_scrollAccY, g_scrollAccX;
static double g_lastInput;

static void handle_chord(double t) {
    /* (holding Home no longer does anything: that's how the controller is switched on / off) */
    if (g_guideT0 >= 0 && !g_guideHoldFired && t - g_guideT0 > 0.6) g_guideHoldFired = TRUE;   /* a long hold isn't a click either */
    BOOL both = down(XINPUT_GAMEPAD_BACK) && down(XINPUT_GAMEPAD_START);
    if (both) {
        if (g_chordT0 < 0) { g_chordT0 = t; g_chordFired = FALSE; }
        g_viewDirty = g_menuDirty = TRUE;    /* don't fire single actions on release */
        if (!g_chordFired && t - g_chordT0 > 0.6) {
            g_chordFired = TRUE;
            set_mouse(g_gameActive ? !g_override : !g_mouseOn, TRUE);
        }
    } else {
        /* a quick tap of View + Menu together works like Home (for pads without a Home button) */
        if (g_chordT0 >= 0 && !g_chordFired && !down(XINPUT_GAMEPAD_BACK) && !down(XINPUT_GAMEPAD_START) && t - g_chordT0 < 0.6)
            g_homeClicks++;
        g_chordT0 = -1;
    }
    if (pressed(XINPUT_GAMEPAD_BACK) && !down(XINPUT_GAMEPAD_START)) g_viewDirty = FALSE;
    if (pressed(XINPUT_GAMEPAD_START) && !down(XINPUT_GAMEPAD_BACK)) g_menuDirty = FALSE;
}

static void pointer_from_stick(SHORT sx, SHORT sy, double dt, float slow) {
    float x, y, m; stick(sx, sy, cfg.deadzone, &x, &y, &m);
    if (m <= 0) return;
    float scale = ui_scale(MonitorFromPoint((POINT){ (LONG)g_px, (LONG)g_py }, MONITOR_DEFAULTTONEAREST));
    float speed = cfg.speed * scale * powf(m, cfg.curve) * slow;
    move_pointer(x * speed * dt, -y * speed * dt);
}

/* PlayStation touchpad: one finger moves the pointer, two fingers scroll */
static void touchpad_mouse(void) {
    static BOOL was1, was2; static float lx, ly, l2y;
    float sc = ui_scale(MonitorFromPoint((POINT){ (LONG)g_px, (LONG)g_py }, MONITOR_DEFAULTTONEAREST));
    if (g_tpDown && g_tp2Down) {
        if (was2) {
            float dy = (g_tp2Y + g_tpY) * 0.5f - l2y;
            g_scrollAccY += dy * 2600.0 * cfg.scrollSpeed * (cfg.scrollInvert ? -1 : 1);
        }
        l2y = (g_tp2Y + g_tpY) * 0.5f; was2 = TRUE; was1 = FALSE;
    } else if (g_tpDown) {
        if (was1) move_pointer((g_tpX - lx) * cfg.touchSpeed * sc, (g_tpY - ly) * cfg.touchSpeed * sc * 0.5f);
        lx = g_tpX; ly = g_tpY; was1 = TRUE; was2 = FALSE;
    } else { was1 = was2 = FALSE; }
}

/* ---- pointer auto-hide: swap the system cursors for blank ones, restore on any input ---- */
static BOOL g_cursorHidden;
/* g_gameHide: pointer hidden from the moment a game starts until a real mouse is used */
static void cursor_restore(void) {
    if (!g_cursorHidden || g_gameHide) return;
    SystemParametersInfoW(SPI_SETCURSORS, 0, NULL, 0);     /* reloads the user's normal cursor scheme */
    g_cursorHidden = FALSE;
}
static void cursor_hide(void) {
    if (g_cursorHidden) return;
    static const DWORD ids[] = { 32512, 32513, 32514, 32515, 32516, 32640, 32641, 32642, 32643, 32644, 32645, 32646, 32648, 32649, 32650, 32651 };
    BYTE andMask[128], xorMask[128]; memset(andMask, 0xFF, sizeof andMask); memset(xorMask, 0, sizeof xorMask);
    for (size_t i = 0; i < sizeof ids / sizeof *ids; i++) {
        HCURSOR blank = CreateCursor(GetModuleHandleW(NULL), 0, 0, 32, 32, andMask, xorMask);
        if (blank && !SetSystemCursor(blank, ids[i])) DestroyCursor(blank);
    }
    g_cursorHidden = TRUE;
}
/* Games often start with Windows' pointer sitting in the middle of the screen until they notice the controller.
   Hide it from the moment you press Play; it comes back as soon as a real mouse or touchpad moves or clicks
   (Windows tells us through raw input, which only real devices produce), or when the game is over. */
static void game_pointer_hide(void) {
    if (!g_gameHide) {
        RAWINPUTDEVICE rid = { 0x01, 0x02, RIDEV_INPUTSINK, g_main };
        RegisterRawInputDevices(&rid, 1, sizeof rid);
    }
    g_gameHide = TRUE; cursor_hide();
}
static void game_pointer_show(void) {
    if (!g_gameHide) return;
    g_gameHide = FALSE;
    RAWINPUTDEVICE rid = { 0x01, 0x02, RIDEV_REMOVE, NULL };
    RegisterRawInputDevices(&rid, 1, sizeof rid);
    cursor_restore();
}
static void game_pointer_raw(LPARAM l) {
    RAWINPUT ri; UINT sz = sizeof ri;
    if (GetRawInputData((HRAWINPUT)l, RID_INPUT, &ri, &sz, sizeof(RAWINPUTHEADER)) == (UINT)-1) return;
    if (ri.header.dwType != RIM_TYPEMOUSE || !ri.header.hDevice) return;      /* no device = our own mouse mode */
    static LONG acc;
    acc += labs(ri.data.mouse.lLastX) + labs(ri.data.mouse.lLastY);
    if (acc > 40 || (ri.data.mouse.usButtonFlags & 0x0155)) { acc = 0; game_pointer_show(); }
}
static void cursor_autohide(double t, BOOL controllerActive) {
    POINT cur; GetCursorPos(&cur);
    BOOL physicalMove = (cur.x != g_lastSetX || cur.y != g_lastSetY) && g_lastSetX != LONG_MIN;
    /* a real mouse / touchpad was used: never hide the pointer until the controller moves it again */
    static BOOL physicalMouse;
    if (physicalMove) physicalMouse = TRUE;
    if (controllerActive && !physicalMove) physicalMouse = FALSE;
    if (controllerActive || physicalMove) { cursor_restore(); if (physicalMove) { g_lastSetX = cur.x; g_lastSetY = cur.y; } return; }
    if (physicalMouse) return;
    if (cfg.hideAfter > 0 && t - g_lastInput > cfg.hideAfter && g_lastSetX != LONG_MIN) cursor_hide();
}

static double g_autoKbAt; static int g_autoKbTries;
/* Windows' Start menu and search read the controller themselves; while they're in front PadPilot
   pauses its pointer and clicks so only one thing responds. */
static BOOL g_nativeNav; static double g_nativeCheck;
static void update_native_nav(double t) {
    if (t - g_nativeCheck < 0.25) return;
    g_nativeCheck = t; g_nativeNav = FALSE;
    HWND fg = GetForegroundWindow(); if (!fg) return;
    DWORD pid = 0; GetWindowThreadProcessId(fg, &pid);
    {   /* an app running as administrator ignores our input: say why, once per app */
        static DWORD warnedPid; static int amAdmin = -1;
        if (amAdmin < 0) amAdmin = self_elevated();
        if (!amAdmin && pid != warnedPid && pid != GetCurrentProcessId()) {
            HANDLE ph2 = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid); BOOL elevated = FALSE;
            if (ph2) { HANDLE tok; if (OpenProcessToken(ph2, TOKEN_QUERY, &tok)) { TOKEN_ELEVATION e = { 0 }; DWORD n; if (GetTokenInformation(tok, TokenElevation, &e, sizeof e, &n)) elevated = e.TokenIsElevated != 0; CloseHandle(tok); }
                       else elevated = GetLastError() == ERROR_ACCESS_DENIED; CloseHandle(ph2); }
            if (elevated) { warnedPid = pid; toast(L"Couldn't Control This App", L"It runs as administrator. Turn on Settings > Run as Administrator", 0xE5483D); }
        }
    }
    HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid); if (!ph) return;
    wchar_t path[MAX_PATH]; DWORD n = MAX_PATH;
    if (QueryFullProcessImageNameW(ph, 0, path, &n)) {
        const wchar_t *exe = wcsrchr(path, L'\\'); exe = exe ? exe + 1 : path;
        static const wchar_t *shell[] = { L"StartMenuExperienceHost.exe", L"SearchHost.exe", L"SearchApp.exe", L"ShellExperienceHost.exe" };
        for (size_t i = 0; i < sizeof shell / sizeof *shell; i++) if (!_wcsicmp(exe, shell[i])) g_nativeNav = TRUE;
    }
    CloseHandle(ph);
}
static void tick_mouse_mode(double t, double dt) {
    update_native_nav(t);
    if (g_nativeNav) {                                   /* only the "get me out of here" buttons stay ours */
        release_all_mouse();
        if (released(XINPUT_GAMEPAD_START) && !g_menuDirty) tap_vk(VK_LWIN);
        return;
    }
    touchpad_mouse();
    if (cfg.autoKeyboard && (released(XINPUT_GAMEPAD_A) || released(VB_RT) || released(VB_TOUCH))) { g_autoKbAt = t + 0.2; g_autoKbTries = 3; }
    if (g_autoKbAt > 0 && t >= g_autoKbAt) {
        int kind = focused_text_kind();
        if (kind) { g_autoKbAt = 0; release_all_mouse(); kb_show(kind == 2 ? L_PIN : L_ABC); return; }
        g_autoKbAt = --g_autoKbTries > 0 ? t + 0.3 : 0;   /* page may still be moving focus: look again */
    }
    SHORT mx = cfg.leftStickMouse ? g_xs.Gamepad.sThumbLX : g_xs.Gamepad.sThumbRX;
    SHORT my = cfg.leftStickMouse ? g_xs.Gamepad.sThumbLY : g_xs.Gamepad.sThumbRY;
    SHORT sx = cfg.leftStickMouse ? g_xs.Gamepad.sThumbRX : g_xs.Gamepad.sThumbLX;
    SHORT sy = cfg.leftStickMouse ? g_xs.Gamepad.sThumbRY : g_xs.Gamepad.sThumbLY;

    float slow = lerpf(1.0f, cfg.precision, clampf((g_lt - 0.15f) / 0.6f, 0, 1));
    pointer_from_stick(mx, my, dt, slow);

    /* scrolling: smooth, proportional */
    float x, y, m; stick(sx, sy, 0.22f, &x, &y, &m);
    if (m > 0) {
        double rate = 1500.0 * cfg.scrollSpeed * m * m * (0.25 + 0.75 * slow);   /* wheel units / sec */
        double vy = y * rate * (cfg.scrollInvert ? -1 : 1), vx = x * rate;
        if (fabsf(y) > 0.35f) g_scrollAccY += vy * dt;
        if (fabsf(x) > 0.55f) g_scrollAccX += vx * dt;
    } else { g_scrollAccX = g_scrollAccY = 0; }
    const int STEP = 40;
    while (g_scrollAccY >= STEP)  { mouse_event_flags(MOUSEEVENTF_WHEEL, STEP);   g_scrollAccY -= STEP; }
    while (g_scrollAccY <= -STEP) { mouse_event_flags(MOUSEEVENTF_WHEEL, -STEP);  g_scrollAccY += STEP; }
    while (g_scrollAccX >= STEP)  { mouse_event_flags(MOUSEEVENTF_HWHEEL, STEP);  g_scrollAccX -= STEP; }
    while (g_scrollAccX <= -STEP) { mouse_event_flags(MOUSEEVENTF_HWHEEL, -STEP); g_scrollAccX += STEP; }

    /* clicks */
    mouse_btn(0, down(XINPUT_GAMEPAD_A) || down(VB_RT) || down(VB_TOUCH));
    mouse_btn(1, down(XINPUT_GAMEPAD_X));
    mouse_btn(2, down(XINPUT_GAMEPAD_LEFT_THUMB));

    if (pressed(XINPUT_GAMEPAD_B)) tap_vk(VK_ESCAPE);
    if (pressed(XINPUT_GAMEPAD_Y)) { release_all_mouse(); kb_show(focused_wants_numbers() ? L_PIN : L_ABC); return; }
    if (pressed(XINPUT_GAMEPAD_RIGHT_THUMB)) { release_all_mouse(); kb_show(L_PIN); return; }
    {   /* LB / RB = browser back / forward when released (not when pressed together) */
        static BOOL chord;
        if (down(XINPUT_GAMEPAD_LEFT_SHOULDER) && down(XINPUT_GAMEPAD_RIGHT_SHOULDER)) chord = TRUE;   /* likely the G-Helper combo */
        if (released(XINPUT_GAMEPAD_LEFT_SHOULDER) && !chord) tap_vk(VK_BROWSER_BACK);
        if (released(XINPUT_GAMEPAD_RIGHT_SHOULDER) && !chord) tap_vk(VK_BROWSER_FORWARD);
        if (!down(XINPUT_GAMEPAD_LEFT_SHOULDER) && !down(XINPUT_GAMEPAD_RIGHT_SHOULDER)) chord = FALSE;
    }

    int d = down(XINPUT_GAMEPAD_DPAD_UP) ? 1 : down(XINPUT_GAMEPAD_DPAD_DOWN) ? 2 : down(XINPUT_GAMEPAD_DPAD_LEFT) ? 3 : down(XINPUT_GAMEPAD_DPAD_RIGHT) ? 4 : 0;
    if (repeat_fire(&rpDpad, d, t, 0.40, 0.06)) {
        static const WORD vks[] = { 0, VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT }; tap_vk(vks[d]);
    }
    if (released(XINPUT_GAMEPAD_START) && !g_menuDirty) g_menuTapAt = t;
    if (released(XINPUT_GAMEPAD_BACK) && !g_viewDirty) g_viewTapAt = t;
    /* fire them a moment later, unless Home came along (a streamed View + Menu chord) */
    if (g_menuTapAt >= 0 && t - g_menuTapAt > 0.15) { if (g_guideLastDown < g_menuTapAt - 0.1 && g_guideT0 < 0) tap_vk(VK_LWIN); g_menuTapAt = -1; }
    if (g_viewTapAt >= 0 && t - g_viewTapAt > 0.15) { if (g_guideLastDown < g_viewTapAt - 0.1 && g_guideT0 < 0) tap_combo(VK_LWIN, VK_TAB); g_viewTapAt = -1; }
}

static void tick_keyboard_mode(double t, double dt) {
    /* navigation: D-pad or left stick */
    float x, y, m; stick(g_xs.Gamepad.sThumbLX, g_xs.Gamepad.sThumbLY, 0.25f, &x, &y, &m);
    int sd = stick_dir4(x, y, m);
    int d = down(XINPUT_GAMEPAD_DPAD_UP) ? 1 : down(XINPUT_GAMEPAD_DPAD_DOWN) ? 2 : down(XINPUT_GAMEPAD_DPAD_LEFT) ? 3 : down(XINPUT_GAMEPAD_DPAD_RIGHT) ? 4 : 0;
    BOOL moved = FALSE;
    if (repeat_fire(&rpDpad, d, t, 0.32, 0.075)) { moved = TRUE; }
    else if (repeat_fire(&rpStick, d ? 0 : sd, t, 0.34, 0.10)) { d = sd; moved = TRUE; }
    if (moved) {
        if (d == 1) kb_move(-1, 0); else if (d == 2) kb_move(1, 0);
        else if (d == 3) kb_move(0, -1); else if (d == 4) kb_move(0, 1);
    }
    /* right stick still moves the pointer */
    pointer_from_stick(g_xs.Gamepad.sThumbRX, g_xs.Gamepad.sThumbRY, dt, 0.7f);
    mouse_btn(0, down(XINPUT_GAMEPAD_RIGHT_THUMB));

    if (pressed(XINPUT_GAMEPAD_A)) kb_activate(kb.row, kb.col);
    if (!kb.open) return;
    if (repeat_fire(&rpBksp, down(XINPUT_GAMEPAD_B) ? 1 : 0, t, 0.45, 0.05)) {
        tap_vk(VK_BACK); haptic(HAP_PRESS); kb.flashR = -1; kb_render();
    }
    if (pressed(XINPUT_GAMEPAD_X)) { type_char(L' '); haptic(HAP_PRESS); }
    if (pressed(XINPUT_GAMEPAD_Y)) { kb_hide(); return; }            /* Y opens it, Y closes it */
    int cd = down(XINPUT_GAMEPAD_LEFT_SHOULDER) ? 3 : down(XINPUT_GAMEPAD_RIGHT_SHOULDER) ? 4 : 0;
    if (repeat_fire(&rpCursor, cd, t, 0.4, 0.06)) { tap_vk(cd == 3 ? VK_LEFT : VK_RIGHT); haptic(HAP_TICK); }
    if (pressed(VB_LT)) kb_toggle_shift();                                /* shift (tap twice = caps) */
    if (pressed(VB_RT)) { kb_set_layer(kb.layer == L_ABC ? L_SYM : kb.layer == L_SYM ? L_FN : L_ABC); kb_render(); }   /* letters -> symbols -> Fn */
    if (released(XINPUT_GAMEPAD_START) && !g_menuDirty) {
        tap_vk(VK_RETURN);
        if (kb.layer == L_PIN) { kb_hide(); return; }
    }
    if (released(XINPUT_GAMEPAD_BACK) && !g_viewDirty) { kb_hide(); return; }
}

static HANDLE g_timer; static int g_periodMs;
static BOOL g_perfGraph;      /* the overlay's FPS graph is showing: keep ticking often enough for it to glide */
static void set_period(int ms) {
    if (g_perfGraph && ms > 33) ms = 33;
    if (ms == g_periodMs) return;
    g_periodMs = ms;
    LARGE_INTEGER due; due.QuadPart = -(LONGLONG)ms * 10000;
    SetWaitableTimer(g_timer, &due, ms, NULL, NULL, FALSE);
}

static Pad *pad_find(SDL_JoystickID id) { for (int i = 0; i < g_nPads; i++) if (g_pads[i].id == id) return &g_pads[i]; return NULL; }
static BOOL g_ovOpen;
static BOOL g_lptr;
static void haptic(int kind) {
    if (cfg.haptics <= 0) return;
    if (g_gameActive && !g_override && !g_ovOpen) return;   /* in a game, the motors belong to the game / Steam */
    if (launcher_is_open() && launcher_mouse_active() && !g_lptr) return;   /* touchpad / real mouse: no rumble (controller-as-mouse still rumbles) */
    Pad *p = pad_find(g_pilot); if (!p) return;
    if (kind < 0 || kind > 4) return;
    /* Each controller gets its own recipe, aiming for a crisp phone-like "tick":
       - Xbox One / Series: ticks on the small (high-frequency) motor plus the trigger motors, which tap
         crisply; the big motor (the muddy one) only for bigger moments.
       - PlayStation 5: the DualSense turns rumble into very soft vibration, so it gets much stronger values.
       - anything else: in between.
       lo = big motor, hi = small motor, tr = trigger motors (0 = none), ms = how long. */
    typedef struct { float lo, hi, tr; Uint32 ms, trMs; } Fx;
    static const Fx xbox[5] = {
        { 0.22f, 0.80f, 0.55f, 28, 16 },   /* tick   */
        { 0.30f, 0.90f, 0.70f, 32, 20 },   /* press  */
        { 0.55f, 0.65f, 0.00f, 90,  0 },   /* launch */
        { 0.12f, 0.50f, 0.35f, 36, 18 },   /* soft   */
        { 0.35f, 1.00f, 0.90f, 30, 18 } }; /* detent */
    /* DualSense: both motors at full power (as strong as its Bluetooth rumble goes), slightly longer pulses */
    static const Fx ps5[5] = {
        { 1.00f, 1.00f, 0, 60, 0 },    /* tick   */
        { 1.00f, 1.00f, 0, 70, 0 },    /* press  */
        { 1.00f, 1.00f, 0, 140, 0 },   /* launch */
        { 0.80f, 0.80f, 0, 60, 0 },    /* soft   */
        { 1.00f, 1.00f, 0, 65, 0 } };  /* detent */
    static const Fx other[5] = {
        { 0.05f, 0.45f, 0, 26, 0 },
        { 0.14f, 0.55f, 0, 32, 0 },
        { 0.50f, 0.60f, 0, 90, 0 },
        { 0.08f, 0.30f, 0, 40, 0 },
        { 0.20f, 0.80f, 0, 30, 0 } };
    SDL_GamepadType ty = SDL_GetGamepadType(p->gp);
    BOOL sony = SDL_GetGamepadVendor(p->gp) == 0x054C || ty == SDL_GAMEPAD_TYPE_PS5 || ty == SDL_GAMEPAD_TYPE_PS4;
    const Fx *f = sony ? &ps5[kind] :
                  (ty == SDL_GAMEPAD_TYPE_XBOXONE || ty == SDL_GAMEPAD_TYPE_XBOX360) ? &xbox[kind] : &other[kind];
    /* motors need a moment to spin up, and a new rumble replaces the last: ticks closer than ~45 ms blur into
       a buzz, so very fast scrolling keeps every other click instead */
    static double lastTick; double tn = now_s();
    if ((kind == 0 || kind == 4) && tn - lastTick < 0.045) return;
    if (kind == 0 || kind == 4) lastTick = tn;
    float k = cfg.haptics;
    Uint16 lo = (Uint16)clampf(f->lo * k * 65535.f, 0, 65535), hi = (Uint16)clampf(f->hi * k * 65535.f, 0, 65535);
    bool ok = SDL_RumbleGamepad(p->gp, lo, hi, f->ms);
    {   /* temporary: what WinPlay thinks this controller is, once per controller */
        static SDL_JoystickID logged[8]; static int nl; BOOL seen = FALSE;
        for (int i = 0; i < nl; i++) if (logged[i] == p->id) seen = TRUE;
        if (!seen && nl < 8) {
            logged[nl++] = p->id;
            dbg("rumble: controller '%s' type %d vendor %04x product %04x, recipe %s, rumble ok %d (%s), trigger rumble %d",
                SDL_GetGamepadName(p->gp) ? SDL_GetGamepadName(p->gp) : "?", (int)ty, SDL_GetGamepadVendor(p->gp), SDL_GetGamepadProduct(p->gp),
                sony ? "PlayStation" : f == &xbox[kind] ? "Xbox" : "other", ok, ok ? "" : SDL_GetError(),
                SDL_GetBooleanProperty(SDL_GetGamepadProperties(p->gp), SDL_PROP_GAMEPAD_CAP_TRIGGER_RUMBLE_BOOLEAN, false));
        }
    }
    if (f->tr > 0 && SDL_GetBooleanProperty(SDL_GetGamepadProperties(p->gp), SDL_PROP_GAMEPAD_CAP_TRIGGER_RUMBLE_BOOLEAN, false)) {
        Uint16 tr = (Uint16)clampf(f->tr * k * 65535.f, 0, 65535);
        SDL_RumbleGamepadTriggers(p->gp, tr, tr, f->trMs);
    }
}
void plat_haptic(int kind) { haptic(kind); }
static int pad_style(void) {
    Pad *p = pad_find(g_pilot); if (!p) return BTN_STYLE_XBOX;
    switch (SDL_GetGamepadType(p->gp)) {
    case SDL_GAMEPAD_TYPE_PS3: case SDL_GAMEPAD_TYPE_PS4: case SDL_GAMEPAD_TYPE_PS5: return BTN_STYLE_PLAYSTATION;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return BTN_STYLE_NINTENDO;
    default: return BTN_STYLE_XBOX;
    }
}
/* ---- Sound output: pick which speakers / headphones / TV the whole PC plays through ----
   Same as the sound picker in Windows' quick settings; Windows sometimes switches on its own. Uses Windows'
   own (unofficial but long-standing) "policy config" interface, the one the Sound control panel uses. */
typedef struct IPolicyConfigVtbl_ {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(void *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(void *);
    ULONG (STDMETHODCALLTYPE *Release)(void *);
    void *GetMixFormat, *GetDeviceFormat, *ResetDeviceFormat, *SetDeviceFormat, *GetProcessingPeriod, *SetProcessingPeriod,
         *GetShareMode, *SetShareMode, *GetPropertyValue, *SetPropertyValue;
    HRESULT (STDMETHODCALLTYPE *SetDefaultEndpoint)(void *, LPCWSTR, ERole);
    void *SetEndpointVisibility;
} IPolicyConfigVtbl_;
typedef struct { IPolicyConfigVtbl_ *lpVtbl; } IPolicyConfig_;
static const GUID CLSID_PolicyConfigClient_ = { 0x870af99c, 0x171d, 0x4f9e, { 0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9 } };
static const GUID IID_IPolicyConfig_ = { 0xf8679f50, 0x850a, 0x41cf, { 0x9c, 0x72, 0x43, 0x0f, 0x29, 0x02, 0x90, 0xc8 } };
static const PROPERTYKEY PKEY_FriendlyName_ = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14 };
static const GUID SO_CLSID_MMDevEnum = { 0xBCDE0395, 0xE52F, 0x467C, { 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E } };
static const GUID SO_IID_IMMDevEnum  = { 0xA95664D2, 0x9614, 0x4F35, { 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6 } };
#define MAX_OUTS 12
static wchar_t g_outId[MAX_OUTS][256]; static char g_outName[MAX_OUTS][96]; static int g_nOuts, g_outCur;
static void sound_outputs_refresh(void) {
    g_nOuts = 0; g_outCur = 0;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IMMDeviceEnumerator *en = NULL;
    if (FAILED(CoCreateInstance(&SO_CLSID_MMDevEnum, NULL, CLSCTX_ALL, &SO_IID_IMMDevEnum, (void **)&en)) || !en) return;
    wchar_t defId[256] = L""; IMMDevice *def = NULL;
    if (SUCCEEDED(en->lpVtbl->GetDefaultAudioEndpoint(en, eRender, eConsole, &def)) && def) {
        LPWSTR id = NULL; if (SUCCEEDED(def->lpVtbl->GetId(def, &id)) && id) { wcsncpy(defId, id, 255); CoTaskMemFree(id); }
        def->lpVtbl->Release(def);
    }
    IMMDeviceCollection *col = NULL;
    if (SUCCEEDED(en->lpVtbl->EnumAudioEndpoints(en, eRender, DEVICE_STATE_ACTIVE, &col)) && col) {
        UINT n = 0; col->lpVtbl->GetCount(col, &n);
        for (UINT i = 0; i < n && g_nOuts < MAX_OUTS; i++) {
            IMMDevice *d = NULL; if (FAILED(col->lpVtbl->Item(col, i, &d)) || !d) continue;
            LPWSTR id = NULL; IPropertyStore *ps = NULL;
            if (SUCCEEDED(d->lpVtbl->GetId(d, &id)) && id && SUCCEEDED(d->lpVtbl->OpenPropertyStore(d, STGM_READ, &ps)) && ps) {
                PROPVARIANT v; PropVariantInit(&v);
                if (SUCCEEDED(ps->lpVtbl->GetValue(ps, &PKEY_FriendlyName_, &v)) && v.vt == VT_LPWSTR) {
                    wcsncpy(g_outId[g_nOuts], id, 255);
                    WideCharToMultiByte(CP_UTF8, 0, v.pwszVal, -1, g_outName[g_nOuts], 96, NULL, NULL);
                    { char *o = g_outName[g_nOuts]; size_t L = strlen(o);            /* keep it short enough for the settings row */
                      if (L > 40) { size_t c = 37; while (c > 0 && (o[c] & 0xC0) == 0x80) c--; strcpy(o + c, "..."); } }
                    if (!wcscmp(id, defId)) g_outCur = g_nOuts;
                    g_nOuts++;
                }
                PropVariantClear(&v); ps->lpVtbl->Release(ps);
            }
            if (id) CoTaskMemFree(id);
            d->lpVtbl->Release(d);
        }
        col->lpVtbl->Release(col);
    }
    en->lpVtbl->Release(en);
}
static BOOL sound_output_set(int i) {
    if (i < 0 || i >= g_nOuts) return FALSE;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IPolicyConfig_ *pc = NULL; BOOL ok = FALSE;
    if (SUCCEEDED(CoCreateInstance(&CLSID_PolicyConfigClient_, NULL, CLSCTX_ALL, &IID_IPolicyConfig_, (void **)&pc)) && pc) {
        ok = SUCCEEDED(pc->lpVtbl->SetDefaultEndpoint(pc, g_outId[i], eConsole));
        pc->lpVtbl->SetDefaultEndpoint(pc, g_outId[i], eMultimedia);
        pc->lpVtbl->SetDefaultEndpoint(pc, g_outId[i], eCommunications);
        pc->lpVtbl->Release(pc);
    }
    if (ok) g_outCur = i;
    return ok;
}

/* ---- players: which controller is player 1, 2, ... (up to 8), remembered per controller ----
   Player 1 drives WinPlay. Set on the Controllers screen: everyone presses L + R in turn, Nintendo style. */
static BOOL g_reorder; static int g_reorderNext; static double g_reorderAllAt = -1;
static void pad_key(SDL_Gamepad *gp, char *out, int cap) {
    const char *ser = SDL_GetGamepadSerial(gp);
    if (ser && ser[0]) { snprintf(out, cap, "S%s", ser); return; }
    SDL_GUID g = SDL_GetJoystickGUID(SDL_GetGamepadJoystick(gp)); char gs[64]; SDL_GUIDToString(g, gs, sizeof gs);
    snprintf(out, cap, "G%s", gs);
}
static void players_save(Pad *p) {
    char k[96]; pad_key(p->gp, k, sizeof k); wchar_t wk[96], v[8]; MultiByteToWideChar(CP_UTF8, 0, k, -1, wk, 96);
    swprintf(v, 8, L"%d", p->player);
    WritePrivateProfileStringW(L"Players", wk, p->player ? v : NULL, g_iniPath);
}
static BOOL player_taken(int n, Pad *except) { for (int i = 0; i < g_nPads; i++) if (&g_pads[i] != except && g_pads[i].player == n) return TRUE; return FALSE; }
static void players_on_connect(Pad *p) {
    char k[96]; pad_key(p->gp, k, sizeof k); wchar_t wk[96]; MultiByteToWideChar(CP_UTF8, 0, k, -1, wk, 96);
    int saved = GetPrivateProfileIntW(L"Players", wk, 0, g_iniPath);
    if (saved >= 1 && saved <= 8 && !player_taken(saved, p)) p->player = saved;
    else for (int n = 1; n <= 8; n++) if (!player_taken(n, p)) { p->player = n; break; }
    SDL_SetGamepadPlayerIndex(p->gp, p->player - 1);
}
static SDL_JoystickID players_pilot(void) {       /* the lowest-numbered player leads */
    int best = 99; SDL_JoystickID id = 0;
    for (int i = 0; i < g_nPads; i++) { int n = g_pads[i].player ? g_pads[i].player : 50 + (int)g_pads[i].order; if (n < best) { best = n; id = g_pads[i].id; } }
    return id;
}
static void steam_order_sync(void);
static void players_tick(double t) {
    for (int i = 0; i < g_nPads; i++) {           /* "you're player N": N short buzzes on that controller */
        Pad *p = &g_pads[i];
        if (p->buzzLeft > 0 && t >= p->buzzNext) {
            SDL_RumbleGamepad(p->gp, 0x9000, 0xFFFF, 90); p->buzzLeft--; p->buzzNext = t + 0.20;
        }
    }
    if (!g_reorder) return;
    BOOL all = g_nPads > 0;
    for (int i = 0; i < g_nPads; i++) {
        Pad *p = &g_pads[i];
        BOOL lr = SDL_GetGamepadButton(p->gp, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) && SDL_GetGamepadButton(p->gp, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
        if (lr && !p->lrDown && !p->player && g_reorderNext <= 8) {
            p->player = g_reorderNext++; p->setAt = t; p->buzzLeft = p->player; p->buzzNext = t;
            SDL_SetGamepadPlayerIndex(p->gp, p->player - 1);
        }
        p->lrDown = lr;
        if (!p->player) all = FALSE;
    }
    if (all) { if (g_reorderAllAt < 0) g_reorderAllAt = t; else if (t - g_reorderAllAt > 1.2) plat_pads_reorder(2); }   /* everyone's in */
}
void plat_pads_reorder(int action) {
    if (action == 1) {
        g_reorder = TRUE; g_reorderNext = 1; g_reorderAllAt = -1;
        for (int i = 0; i < g_nPads; i++) { g_pads[i].oldPlayer = g_pads[i].player; g_pads[i].player = 0; g_pads[i].lrDown = TRUE; }
        return;
    }
    if (!g_reorder) return;
    g_reorder = FALSE;
    if (action == 0) { for (int i = 0; i < g_nPads; i++) g_pads[i].player = g_pads[i].oldPlayer; return; }
    /* done: anyone who didn't press goes after the others, in their old order */
    for (int pass = 1; pass <= 8; pass++) for (int i = 0; i < g_nPads; i++) if (!g_pads[i].player && g_pads[i].oldPlayer == pass && g_reorderNext <= 8) g_pads[i].player = g_reorderNext++;
    for (int i = 0; i < g_nPads; i++) { if (!g_pads[i].player && g_reorderNext <= 8) g_pads[i].player = g_reorderNext++; SDL_SetGamepadPlayerIndex(g_pads[i].gp, g_pads[i].player - 1); players_save(&g_pads[i]); }
    SDL_JoystickID np = players_pilot();
    if (np && np != g_pilot) { g_pilot = np; g_pad = 0; g_btn = g_prevBtn = 0; g_suppress = 0xFFFF; }   /* player 1 takes over WinPlay */
    steam_order_sync();
}
bool plat_pads_reordering(void) { return g_reorder != 0; }
static void pad_brand(SDL_Gamepad *gp, char *out, int cap) {
    SDL_GamepadType ty = SDL_GetGamepadType(gp); Uint16 v = SDL_GetGamepadVendor(gp);
    const char *b = "Controller";
    if (ty == SDL_GAMEPAD_TYPE_XBOX360 || ty == SDL_GAMEPAD_TYPE_XBOXONE) b = "Xbox";
    else if (ty == SDL_GAMEPAD_TYPE_PS3 || ty == SDL_GAMEPAD_TYPE_PS4 || ty == SDL_GAMEPAD_TYPE_PS5 || v == 0x054C) b = "PlayStation";
    else if (ty == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO || ty == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT || ty == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT ||
             ty == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR || v == 0x057E) b = "Nintendo";
    if (v == 0x2DC8) b = "8BitDo"; else if (v == 0x046D) b = "Logitech"; else if (v == 0x20D6) b = "PowerA"; else if (v == 0x0F0D) b = "Hori";
    else if (v == 0x0E6F) b = "PDP"; else if (v == 0x1532) b = "Razer"; else if (v == 0x28DE) b = "Steam";
    else if (v == 0x045E && !strcmp(b, "Controller")) b = "Xbox";
    snprintf(out, cap, "%s", b);
}
/* ---- controller battery from Windows.Gaming.Input ----
   Xbox controllers only report four rough levels the old (XInput) way, and over Bluetooth often "empty", which
   came through as exactly 10%. Windows' gaming API has the real charge (the same as Settings > Bluetooth).
   Read on its own thread every 10 s; matched to controllers by vendor / product id. */
typedef struct { void *v; } WObj;
#define WCALL(o, idx, T, ...) ((T)(((void ***)(o))[0][idx]))((o), ##__VA_ARGS__)
typedef HRESULT (WINAPI *PFN_RoGetAF)(void *, const GUID *, void **);
typedef HRESULT (WINAPI *PFN_WCSR)(const wchar_t *, UINT32, void *, void **);
typedef HRESULT (WINAPI *PFN_RoInit)(int);
static const GUID IID_RGCStatics = { 0xeb8d0792, 0xe95a, 0x4b19, { 0xaf, 0xc7, 0x0a, 0x59, 0xf8, 0xbf, 0x75, 0x9e } };
static const GUID IID_RGCBattery = { 0xdcecc681, 0x3963, 0x4da6, { 0x95, 0x5d, 0x55, 0x3f, 0x3b, 0x6f, 0x61, 0x61 } };
typedef struct { USHORT vid, pid; int pct; BOOL charging; } WgiBat;
static WgiBat g_wgiBat[8]; static volatile LONG g_wgiN; static CRITICAL_SECTION g_wgiCs;
static DWORD WINAPI wgi_battery_thread(LPVOID u) {
    (void)u;
    HMODULE cb = LoadLibraryW(L"combase.dll"); if (!cb) return 0;
    PFN_RoInit roInit = (PFN_RoInit)(void *)GetProcAddress(cb, "RoInitialize");
    PFN_RoGetAF roGet = (PFN_RoGetAF)(void *)GetProcAddress(cb, "RoGetActivationFactory");
    PFN_WCSR mkStr = (PFN_WCSR)(void *)GetProcAddress(cb, "WindowsCreateStringReference");
    if (!roInit || !roGet || !mkStr) return 0;
    roInit(1 /* RO_INIT_MULTITHREADED */);
    static const wchar_t cls[] = L"Windows.Gaming.Input.RawGameController";
    BYTE hdr[24]; void *hs = NULL; void *statics = NULL;
    if (FAILED(mkStr(cls, (UINT32)wcslen(cls), hdr, &hs)) || FAILED(roGet(hs, &IID_RGCStatics, &statics)) || !statics) { dbg("battery: Windows gaming API unavailable"); return 0; }
    for (;;) {
        WgiBat got[8]; int n = 0;
        void *list = NULL;
        if (SUCCEEDED(WCALL(statics, 10, HRESULT (WINAPI *)(void *, void **), &list)) && list) {   /* get_RawGameControllers */
            UINT32 cnt = 0; WCALL(list, 7, HRESULT (WINAPI *)(void *, UINT32 *), &cnt);              /* IVectorView::get_Size */
            for (UINT32 i = 0; i < cnt && n < 8; i++) {
                void *rc = NULL; if (FAILED(WCALL(list, 6, HRESULT (WINAPI *)(void *, UINT32, void **), i, &rc)) || !rc) continue;   /* GetAt */
                UINT16 pid = 0, vid = 0;
                WCALL(rc, 9, HRESULT (WINAPI *)(void *, UINT16 *), &pid);                               /* HardwareProductId */
                WCALL(rc, 10, HRESULT (WINAPI *)(void *, UINT16 *), &vid);                              /* HardwareVendorId */
                void *bi = NULL;
                if (SUCCEEDED(WCALL(rc, 0, HRESULT (WINAPI *)(void *, const GUID *, void **), &IID_RGCBattery, &bi)) && bi) {
                    void *rep = NULL;
                    if (SUCCEEDED(WCALL(bi, 6, HRESULT (WINAPI *)(void *, void **), &rep)) && rep) {   /* TryGetBatteryReport */
                        void *fullR = NULL, *remR = NULL; int full = 0, rem = 0, st = 0;
                        if (SUCCEEDED(WCALL(rep, 8, HRESULT (WINAPI *)(void *, void **), &fullR)) && fullR) { WCALL(fullR, 6, HRESULT (WINAPI *)(void *, int *), &full); WCALL(fullR, 2, ULONG (WINAPI *)(void *)); }
                        if (SUCCEEDED(WCALL(rep, 9, HRESULT (WINAPI *)(void *, void **), &remR)) && remR) { WCALL(remR, 6, HRESULT (WINAPI *)(void *, int *), &rem); WCALL(remR, 2, ULONG (WINAPI *)(void *)); }
                        WCALL(rep, 10, HRESULT (WINAPI *)(void *, int *), &st);                            /* Status: 2 discharging, 3 idle, 1 charging */
                        if (full > 0) { got[n].vid = vid; got[n].pid = pid; got[n].pct = (int)(100.0 * rem / full + 0.5); if (got[n].pct > 100) got[n].pct = 100; got[n].charging = st == 1; n++; }
                        WCALL(rep, 2, ULONG (WINAPI *)(void *));
                    }
                    WCALL(bi, 2, ULONG (WINAPI *)(void *));
                }
                WCALL(rc, 2, ULONG (WINAPI *)(void *));
            }
            WCALL(list, 2, ULONG (WINAPI *)(void *));
        }
        EnterCriticalSection(&g_wgiCs); memcpy(g_wgiBat, got, sizeof got); g_wgiN = n; LeaveCriticalSection(&g_wgiCs);
        { static int lastN = -1, lastP = -1; if (n != lastN || (n && got[0].pct != lastP)) { lastN = n; lastP = n ? got[0].pct : -1;
            dbg("battery: %d controller(s) report a charge%s", n, n ? "" : " (none)"); for (int k = 0; k < n; k++) dbg("  %04x:%04x %d%%%s", got[k].vid, got[k].pid, got[k].pct, got[k].charging ? " charging" : ""); } }
        Sleep(10000);
    }
    return 0;
}
/* the precise charge for this controller, or -1. Several of the same model: taken in order (k-th of that model). */
static int wgi_battery(USHORT vid, USHORT pid, int k, BOOL *charging) {
    static BOOL started; if (!started) { started = TRUE; InitializeCriticalSection(&g_wgiCs); CreateThread(NULL, 0, wgi_battery_thread, NULL, 0, NULL); return -1; }
    int r = -1; EnterCriticalSection(&g_wgiCs);
    for (int i = 0; i < g_wgiN; i++) if (g_wgiBat[i].vid == vid && g_wgiBat[i].pid == pid && k-- == 0) { r = g_wgiBat[i].pct; if (charging) *charging = g_wgiBat[i].charging; break; }
    LeaveCriticalSection(&g_wgiCs); return r;
}
int plat_pads(LPad *out, int max) {
    int n = 0;
    for (int pl = 1; pl <= 9 && n < max; pl++)                       /* by player number, then anyone not placed yet */
        for (int i = 0; i < g_nPads && n < max; i++) {
            Pad *p = &g_pads[i];
            if ((pl <= 8 && p->player != pl) || (pl == 9 && p->player)) continue;
            LPad *o = &out[n++]; memset(o, 0, sizeof *o);
            const char *nm = SDL_GetGamepadName(p->gp);
            snprintf(o->name, sizeof o->name, "%s", nm && nm[0] && _stricmp(nm, "XInput Controller") ? nm : "Controller");
            pad_brand(p->gp, o->brand, sizeof o->brand);
            o->player = p->player; o->you = p->id == g_pilot;
            int pct = -1; SDL_PowerState ps = SDL_GetGamepadPowerInfo(p->gp, &pct); o->battery = pct;
            {   /* the precise reading, when Windows has one for this controller */
                USHORT vid = SDL_GetGamepadVendor(p->gp), pid = SDL_GetGamepadProduct(p->gp); int k = 0;
                for (int j = 0; j < i; j++) if (SDL_GetGamepadVendor(g_pads[j].gp) == vid && SDL_GetGamepadProduct(g_pads[j].gp) == pid) k++;
                BOOL chg = FALSE; int w = wgi_battery(vid, pid, k, &chg); if (w >= 0) o->battery = w;
            }
            o->wired = SDL_GetGamepadConnectionState(p->gp) == SDL_JOYSTICK_CONNECTION_WIRED || ps == SDL_POWERSTATE_NO_BATTERY;
            o->justSet = g_reorder && p->player && now_s() - p->setAt < 0.6;
        }
    return n;
}
/* Steam: put Steam's own controller order in the same order (needs Steam's developer connection) */
static DWORD WINAPI steam_order_job(LPVOID u) {
    (void)u;
    if (!steamcef_up()) { dbg("controllers: Steam's developer connection isn't on, can't sync the order to Steam"); return 0; }
    /* first pass: find out what Steam offers for controller order (logged, to wire it up) */
    static char r[8192];
    if (steamcef_eval("(()=>{try{const o=SteamClient.Input;const k=[];for(const n in o)k.push(n);"
                      "return 'INPUT('+k.length+'): '+k.join(',')}catch(e){return 'err '+e}})()", r, sizeof r)) {
        size_t L = strlen(r);
        for (size_t off = 0; off < L; off += 600) { char c[601]; snprintf(c, sizeof c, "%.600s", r + off); dbg("steam %s", c); }
    } else dbg("controllers: Steam didn't answer");
    return 0;
}
static void steam_order_sync(void) { HANDLE th = CreateThread(NULL, 0, steam_order_job, NULL, 0, NULL); if (th) CloseHandle(th); }

static void pad_name(SDL_Gamepad *gp, wchar_t *out, int cap) {
    const char *n = SDL_GetGamepadName(gp);
    if (!n || !MultiByteToWideChar(CP_UTF8, 0, n, -1, out, cap)) wcsncpy(out, L"Controller", cap);
}
static BOOL g_launcherCloseReq;
static void pads_event(const SDL_Event *e, double t) {
    switch (e->type) {
    case SDL_EVENT_GAMEPAD_ADDED: {
        SDL_JoystickID id = e->gdevice.which;
        if (pad_find(id) || g_nPads >= 16) break;
        SDL_Gamepad *gp = SDL_OpenGamepad(id); if (!gp) break;
        ZeroMemory(&g_pads[g_nPads], sizeof g_pads[g_nPads]);
        g_pads[g_nPads].id = id; g_pads[g_nPads].gp = gp; g_pads[g_nPads].order = ++g_padSeq; g_nPads++;
        players_on_connect(&g_pads[g_nPads - 1]);
        wchar_t nm[96]; pad_name(gp, nm, 96);
        if (g_pilot && players_pilot() != g_pilot) {    /* the controller that's player 1 just came back: it leads */
            g_pilot = players_pilot(); g_pad = 0; g_btn = g_prevBtn = 0; g_lastInput = t;
            toast(nm, L"Connected as player 1", C_A);
        } else if (!g_pilot) {
            g_pilot = id; g_pad = 0; g_lastInput = t;
            toast(nm, effective_on() ? L"Connected  \u2022  Home opens your games" : L"Connected", C_A);
        } else {
            toast(nm, L"Connected as an extra player (desktop stays with controller 1)", C_ACC2);
        }
        tray_update_tip(); break; }
    case SDL_EVENT_GAMEPAD_REMOVED: {
        SDL_JoystickID id = e->gdevice.which;
        for (int i = 0; i < g_nPads; i++) if (g_pads[i].id == id) {
            SDL_CloseGamepad(g_pads[i].gp);
            g_pads[i] = g_pads[--g_nPads];
            break;
        }
        if (id == g_pilot) {
            release_all_mouse(); kb_hide(); g_btn = g_prevBtn = 0; g_tpDown = g_tp2Down = FALSE;
            g_pilot = players_pilot(); g_pad = g_pilot ? 0 : -1;
            if (g_pilot) { wchar_t nm[96]; pad_name(pad_find(g_pilot)->gp, nm, 96); toast(L"Controller Disconnected", nm[0] ? nm : NULL, C_B); }
            else toast(L"Controller Disconnected", NULL, C_B);
            tray_update_tip();
        }
        break; }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        if (e->gbutton.which == g_pilot && e->gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE) { g_guideT0 = g_guideLastDown = now_s(); g_guideHoldFired = FALSE; }
        /* View + Y (or Home + Y): performance overlay on / off. View's / Home's own action is skipped. */
        else if (e->gbutton.which == g_pilot && e->gbutton.button == SDL_GAMEPAD_BUTTON_NORTH &&
                 (g_guideT0 >= 0 || (pad_find(g_pilot) && SDL_GetGamepadButton(pad_find(g_pilot)->gp, SDL_GAMEPAD_BUTTON_BACK)))) {
            if (g_guideT0 >= 0) g_guideHoldFired = TRUE;
            g_suppress |= XINPUT_GAMEPAD_Y | XINPUT_GAMEPAD_BACK; g_btn &= ~(XINPUT_GAMEPAD_Y | XINPUT_GAMEPAD_BACK);
            g_viewTapAt = -1; g_viewDirty = TRUE;
            perf_toggle(); haptic(HAP_PRESS);
        }
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        if (e->gbutton.which == g_pilot && e->gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE) {
            if (g_guideT0 >= 0 && !g_guideHoldFired) g_homeClicks++;
            g_guideT0 = -1;
        }
        break;
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED: case SDL_EVENT_QUIT:
        if (launcher_is_open()) g_launcherCloseReq = TRUE;
        break;
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
    case SDL_EVENT_DISPLAY_ADDED: case SDL_EVENT_DISPLAY_REMOVED: case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
    case SDL_EVENT_DISPLAY_CONTENT_SCALE_CHANGED:
    case SDL_EVENT_KEY_DOWN: case SDL_EVENT_MOUSE_MOTION: case SDL_EVENT_MOUSE_WHEEL: case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (launcher_is_open()) launcher_event(e);      /* the library works with keyboard & mouse too */
        break;
    }
}
static void poll_controller(double t) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) pads_event(&e, t);
    Pad *p = pad_find(g_pilot);
    if (!p) { g_pad = -1; return; }
    SDL_Gamepad *gp = p->gp;
    static const struct { SDL_GamepadButton b; WORD x; } map[] = {
        { SDL_GAMEPAD_BUTTON_SOUTH, XINPUT_GAMEPAD_A }, { SDL_GAMEPAD_BUTTON_EAST, XINPUT_GAMEPAD_B },
        { SDL_GAMEPAD_BUTTON_WEST, XINPUT_GAMEPAD_X }, { SDL_GAMEPAD_BUTTON_NORTH, XINPUT_GAMEPAD_Y },
        { SDL_GAMEPAD_BUTTON_BACK, XINPUT_GAMEPAD_BACK }, { SDL_GAMEPAD_BUTTON_START, XINPUT_GAMEPAD_START },
        { SDL_GAMEPAD_BUTTON_LEFT_STICK, XINPUT_GAMEPAD_LEFT_THUMB }, { SDL_GAMEPAD_BUTTON_RIGHT_STICK, XINPUT_GAMEPAD_RIGHT_THUMB },
        { SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, XINPUT_GAMEPAD_LEFT_SHOULDER }, { SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER },
        { SDL_GAMEPAD_BUTTON_DPAD_UP, XINPUT_GAMEPAD_DPAD_UP }, { SDL_GAMEPAD_BUTTON_DPAD_DOWN, XINPUT_GAMEPAD_DPAD_DOWN },
        { SDL_GAMEPAD_BUTTON_DPAD_LEFT, XINPUT_GAMEPAD_DPAD_LEFT }, { SDL_GAMEPAD_BUTTON_DPAD_RIGHT, XINPUT_GAMEPAD_DPAD_RIGHT } };
    WORD w = 0;
    for (size_t i = 0; i < sizeof map / sizeof *map; i++) if (SDL_GetGamepadButton(gp, map[i].b)) w |= map[i].x;
    g_xs.Gamepad.wButtons = w;
    int lx = SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTX), ly = -(int)SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTY);
    int rx = SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHTX), ry = -(int)SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHTY);
    #define CL(v) (SHORT)((v) > 32767 ? 32767 : (v) < -32767 ? -32767 : (v))
    g_xs.Gamepad.sThumbLX = CL(lx); g_xs.Gamepad.sThumbLY = CL(ly); g_xs.Gamepad.sThumbRX = CL(rx); g_xs.Gamepad.sThumbRY = CL(ry);
    int lt = SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFT_TRIGGER), rt = SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
    g_xs.Gamepad.bLeftTrigger = (BYTE)(lt < 0 ? 0 : lt / 129); g_xs.Gamepad.bRightTrigger = (BYTE)(rt < 0 ? 0 : rt / 129);
    g_tpDown = g_tp2Down = FALSE;
    if (SDL_GetNumGamepadTouchpads(gp) > 0) {
        bool d0 = false, d1 = false; float x0, y0, x1, y1, pr;
        if (SDL_GetGamepadTouchpadFinger(gp, 0, 0, &d0, &x0, &y0, &pr) && d0) { g_tpDown = TRUE; g_tpX = x0; g_tpY = y0; }
        if (SDL_GetGamepadTouchpadFinger(gp, 0, 1, &d1, &x1, &y1, &pr) && d1) {
            if (!g_tpDown) { g_tpDown = TRUE; g_tpX = x1; g_tpY = y1; } else { g_tp2Down = TRUE; g_tp2Y = y1; }
        }
    }
}

/* ------------------------------------------------------------------ */
/*  Game library glue                                                  */
/* ------------------------------------------------------------------ */
static int    g_launchIdx = -1; static double g_launchT0, g_lastLaunchScan;
static double g_gameGoneT = -1;
static BOOL   g_resumeLauncher;

static DWORD find_process(const wchar_t *exeName, wchar_t *pathOut);
static void fmt_gb(double b, char *out, size_t cap) {
    if (b >= 1e9) snprintf(out, cap, "%.1f GB", b / 1e9); else snprintf(out, cap, "%.0f MB", b / 1e6);
}
static bool plat_launch_status_now(int i, char *text, int cap, float *progress);
/* Steam writes what a launch is doing to logs\console_log.txt:
   GameAction [AppID 730, ActionID 3] : LaunchApp changed task to ProcessingShaderCache with "" */
static LONGLONG g_steamLogStart = -1;
static void steam_log_path(wchar_t *out) {
    wchar_t steam[MAX_PATH] = L""; DWORD sz = sizeof steam; out[0] = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, NULL, steam, &sz) != ERROR_SUCCESS) return;
    swprintf(out, MAX_PATH, L"%ls\\logs\\console_log.txt", steam);
}
static LONGLONG file_size_shared(const wchar_t *p) {
    WIN32_FILE_ATTRIBUTE_DATA fa; if (!GetFileAttributesExW(p, GetFileExInfoStandard, &fa)) return -1;
    return ((LONGLONG)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
}
static BOOL steam_launch_task(int appid, char *out, int cap) {
    if (g_steamLogStart < 0) return FALSE;
    wchar_t p[MAX_PATH]; steam_log_path(p); if (!p[0]) return FALSE;
    HANDLE h = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    LARGE_INTEGER size; GetFileSizeEx(h, &size);
    LONGLONG from = g_steamLogStart; if (size.QuadPart < from) from = 0;              /* log rotated */
    if (size.QuadPart - from > 65536) from = size.QuadPart - 65536;
    DWORD want = (DWORD)(size.QuadPart - from), got = 0;
    char *buf = (char *)malloc(want + 1); BOOL found = FALSE;
    if (buf) {
        LARGE_INTEGER off; off.QuadPart = from; SetFilePointerEx(h, off, NULL, FILE_BEGIN);
        if (ReadFile(h, buf, want, &got, NULL)) {
            buf[got] = 0;
            char pat[64]; snprintf(pat, sizeof pat, "GameAction [AppID %d,", appid);
            char task[64] = "";
            for (char *q = strstr(buf, pat); q; q = strstr(q + 1, pat)) {
                char *t = strstr(q, "changed task to "); char *nl = strchr(q, '\n');
                if (t && (!nl || t < nl)) { t += 16; int k = 0; while (t[k] && t[k] != ' ' && t[k] != '\r' && t[k] != '\n' && k < 63) { task[k] = t[k]; k++; } task[k] = 0; }
            }
            static const struct { const char *task, *text; } MAP[] = {
                { "SynchronizingCloud", "Syncing your Steam Cloud saves" }, { "ProcessingInstallScript", "Running first-time setup" },
                { "RunningInstallScript", "Running first-time setup" }, { "ProcessingShaderCache", "Processing shaders" },
                { "SiteLicenseSeatCheckout", "Checking your license" }, { "CheckingLicense", "Checking your license" },
                { "WaitingPrevProcessExit", "Waiting for the last session to close" }, { "CreatingProcess", "Launching" },
                { "WaitingGameWindow", "Waiting for the game window" }, { "ShowEula", "Steam needs you to accept an agreement" },
                { "ShowLaunchOption", "Steam is asking how to launch it" }, { "ShowVR", "Steam is asking about VR" },
                { "UpdatingDRM", "Updating DRM" }, { "VerifyingFiles", "Verifying game files" }, { "ProcessingUpdate", "Preparing the update" },
                { "Completed", "Launching" } };
            if (task[0]) {
                for (size_t k = 0; k < sizeof MAP / sizeof *MAP; k++) if (!strcmp(task, MAP[k].task)) { snprintf(out, cap, "%s", MAP[k].text); found = TRUE; break; }
                if (!found) {   /* unknown step: show Steam's name with spaces, "SomeNewStep" -> "Some new step" */
                    int n = 0; for (int k = 0; task[k] && n < cap - 2; k++) { if (k && isupper((unsigned char)task[k])) { out[n++] = ' '; out[n++] = (char)tolower((unsigned char)task[k]); } else out[n++] = task[k]; }
                    out[n] = 0; found = n > 0;
                }
            }
        }
        free(buf);
    }
    CloseHandle(h);
    return found;
}
/* ---- the library's slow questions (Steam's files, the process list) run on their own thread ----
   While a game loads the disk is flat out, and a single file read could stall for a good part of a second;
   doing that on the thread that draws the loading screen made its animation stutter. */
static CRITICAL_SECTION g_bgCs; static volatile LONG g_bgIdx = -1, g_bgDlWanted;
static volatile double g_bgAskT; static char g_bgText[160] = "Starting"; static float g_bgProg = -1; static bool g_bgRes = true; static int g_bgFor = -1;
static LDownload g_bgDl[64]; static int g_bgNDl;
static int plat_downloads_compute(LDownload *out, int max);
static DWORD WINAPI bg_status_thread(LPVOID u) {
    (void)u;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    double lastDl = -10;
    for (;;) {
        LONG i = g_bgIdx;
        if (i >= 0 && now_s() - g_bgAskT > 1.5) i = -1;           /* the loading screen is gone: stop asking */
        if (i >= 0) {
            char t[160]; float pr = -1; bool r = plat_launch_status_now((int)i, t, sizeof t, &pr);
            EnterCriticalSection(&g_bgCs); memcpy(g_bgText, t, sizeof t); g_bgProg = pr; g_bgRes = r; g_bgFor = (int)i; LeaveCriticalSection(&g_bgCs);
        }
        if (g_bgDlWanted && now_s() - lastDl > 2.0) {
            lastDl = now_s(); g_bgDlWanted = 0;
            LDownload tmp[64]; int n = plat_downloads_compute(tmp, 64);
            EnterCriticalSection(&g_bgCs); memcpy(g_bgDl, tmp, sizeof(LDownload) * (size_t)n); g_bgNDl = n; LeaveCriticalSection(&g_bgCs);
        }
        Sleep(i >= 0 ? 400 : 250);
    }
    return 0;
}
static void bg_start(void) {
    static BOOL started; if (started) return; started = TRUE;
    InitializeCriticalSection(&g_bgCs);
    CloseHandle(CreateThread(NULL, 0, bg_status_thread, NULL, 0, NULL));
}
bool plat_launch_status(int i, char *text, int cap, float *progress) {
    bg_start();
    g_bgIdx = i; g_bgAskT = now_s();
    EnterCriticalSection(&g_bgCs);
    bool r;
    if (g_bgFor == i) { snprintf(text, cap, "%s", g_bgText); *progress = g_bgProg; r = g_bgRes; }
    else { snprintf(text, cap, "Starting"); *progress = -1; r = true; }
    LeaveCriticalSection(&g_bgCs);
    return r;
}
static bool plat_launch_status_now(int i, char *text, int cap, float *progress) {
    HostGame *g = library_get(i); *progress = -1;
    if (!g) return false;
    double done, total; int st = library_update_state(i, &done, &total);
    char a[32], b[32];
    if (st == 2) { fmt_gb(done, a, 32); fmt_gb(total, b, 32); *progress = (float)(done / total);
                   snprintf(text, cap, "Downloading update  \xE2\x80\xA2  %d%%  (%s of %s)", (int)(*progress * 100), a, b); return true; }
    if (st == 3) { *progress = (float)(done / total); snprintf(text, cap, "Installing update  \xE2\x80\xA2  %d%%", (int)(*progress * 100)); return true; }
    if (st == 1) { snprintf(text, cap, "Waiting for the update to start"); return true; }
    if (g->steamAppId && !find_process(L"steam.exe", NULL)) { snprintf(text, cap, "Starting Steam"); return true; }
    if (!strcmp(g->g.source, "Epic") && !find_process(L"EpicGamesLauncher.exe", NULL)) { snprintf(text, cap, "Starting the Epic Games launcher"); return true; }
    if (!strcmp(g->g.source, "Ubisoft") && !find_process(L"UbisoftConnect.exe", NULL) && !find_process(L"upc.exe", NULL)) { snprintf(text, cap, "Starting Ubisoft Connect"); return true; }
    if (g->steamAppId && steam_launch_task(g->steamAppId, text, cap)) return true;
    snprintf(text, cap, "Starting");
    return true;
}
int plat_downloads(LDownload *out, int max) {
    bg_start();
    g_bgDlWanted = 1;
    EnterCriticalSection(&g_bgCs);
    int k = g_bgNDl < max ? g_bgNDl : max;
    memcpy(out, g_bgDl, sizeof(LDownload) * (size_t)k);
    LeaveCriticalSection(&g_bgCs);
    return k;
}
static int plat_downloads_compute(LDownload *out, int max) {
    static LDownload cache[64]; static int n; static double at = -10;
    static double lastBytes[4096]; static double movedAt[4096];       /* per game: is the byte count moving? */
    double t = now_s();
    if (t - at > 2.0) {                                          /* re-read Steam's files every couple of seconds */
        at = t; n = 0;
        LDownload act[64], wait[64]; int na = 0, nw = 0;
        for (int i = 0; i < library_count(); i++) {
            double done, total; int st = library_update_state(i, &done, &total);
            if (!st) continue;
            if (i < 4096 && done > 0 && done != lastBytes[i]) { if (lastBytes[i] > 0) movedAt[i] = t; lastBytes[i] = done; }
            BOOL moving = i < 4096 && movedAt[i] > 0 && t - movedAt[i] < 15;
            BOOL active = st == 2 || st == 3 || ((st == 4) && moving);
            LDownload d; memset(&d, 0, sizeof d); d.idx = i; d.active = active; d.paused = st == 5;
            snprintf(d.name, sizeof d.name, "%s", library_get(i)->g.name);
            char a[32], b[32], left[32];
            if (total > 0) { fmt_gb(done, a, 32); fmt_gb(total, b, 32); fmt_gb(total - done, left, 32); d.progress = (float)(done / total); }
            else d.progress = -1;
            if (active && st == 3) snprintf(d.status, sizeof d.status, "Installing");
            else if (active) snprintf(d.status, sizeof d.status, "Downloading  \xE2\x80\xA2  %s of %s", a, b);
            else if (st == 5) snprintf(d.status, sizeof d.status, "Paused  \xE2\x80\xA2  %s left", left);
            else if (st == 4) snprintf(d.status, sizeof d.status, "Waiting in Steam's queue  \xE2\x80\xA2  %s left", left);
            else snprintf(d.status, sizeof d.status, "Update available");
            if (active) { if (na < 64) act[na++] = d; } else if (nw < 64) wait[nw++] = d;
        }
        for (int k = 0; k < na && n < 64; k++) cache[n++] = act[k];       /* what's downloading now comes first */
        for (int k = 0; k < nw && n < 64; k++) cache[n++] = wait[k];
    }
    int k = n < max ? n : max;
    memcpy(out, cache, sizeof(LDownload) * (size_t)k);
    return k;
}
/* ---- control Steam downloads from PadPilot ----
   Through Steam's developer connection (the same one Decky Loader uses on the Steam Deck): PadPilot calls
   Steam's own SteamClient.Downloads commands, instantly, with no windows. Switching it on is a one-time
   step that needs one quiet Steam restart. */
static volatile LONG g_updBusy; static char g_updStatus[128]; static double g_updClearAt = -1;
static int g_updIdx[256]; static int g_updN, g_updAct;
static void upd_status(const char *msg, double clearAfter) { snprintf(g_updStatus, sizeof g_updStatus, "%s", msg); g_updClearAt = clearAfter > 0 ? now_s() + clearAfter : -1; }
static BOOL steam_restart_quiet(void) {
    wchar_t exe[MAX_PATH] = L""; DWORD sz = sizeof exe;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamExe", RRF_RT_REG_SZ, NULL, exe, &sz) != ERROR_SUCCESS || !exe[0]) return FALSE;
    for (wchar_t *c = exe; *c; c++) if (*c == L'/') *c = L'\\';
    if (find_process(L"steam.exe", NULL)) {
        ShellExecuteW(NULL, L"open", exe, L"-shutdown", NULL, SW_HIDE);
        for (int i = 0; i < 120 && find_process(L"steam.exe", NULL); i++) Sleep(250);
        Sleep(1500);
        if (find_process(L"steam.exe", NULL)) return FALSE;
    }
    ShellExecuteW(NULL, L"open", exe, L"-silent", NULL, SW_HIDE);       /* straight to the tray, no window */
    return TRUE;
}
static DWORD WINAPI update_thread(LPVOID u) {
    (void)u;
    if (!steamcef_up()) {
        BOOL first = !steamcef_enabled();
        if (first && !steamcef_enable()) { upd_status("Couldn't find Steam", 5); InterlockedExchange(&g_updBusy, 0); return 0; }
        BOOL gameOn = g_gameActive;
        if (find_process(L"steam.exe", NULL) && gameOn) { upd_status("Close your game first: Steam needs one restart to connect", 6); InterlockedExchange(&g_updBusy, 0); return 0; }
        upd_status(first ? "Connecting to Steam (one time only)\xE2\x80\xA6" : "Starting Steam\xE2\x80\xA6", 0);
        if (!steam_restart_quiet()) { upd_status("Steam didn't close, so it couldn't connect", 6); InterlockedExchange(&g_updBusy, 0); return 0; }
        for (int i = 0; i < 120 && !steamcef_up(); i++) Sleep(500);                 /* up to a minute */
        if (!steamcef_up()) { upd_status("Steam didn't answer. Try again in a moment", 6); InterlockedExchange(&g_updBusy, 0); return 0; }
    }
    /* Steam's UI scripts load a little after the port opens */
    char r[64] = "";
    for (int i = 0; i < 40; i++) { if (steamcef_eval("typeof SteamClient !== 'undefined' && !!SteamClient.Downloads ? 'yes' : 'no'", r, sizeof r) && !strcmp(r, "yes")) break; Sleep(500); }
    if (strcmp(r, "yes")) { upd_status("Steam isn't ready yet. Try again in a moment", 6); InterlockedExchange(&g_updBusy, 0); return 0; }
    int okN = 0;
    for (int k = 0; k < g_updN; k++) {
        HostGame *g = library_get(g_updIdx[k]); if (!g || !g->steamAppId) continue;
        int id = g->steamAppId; char js[900];
        switch (g_updAct) {
        case 0: snprintf(js, sizeof js, "(async()=>{const D=SteamClient.Downloads;"
                         "try{await D.QueueAppUpdate(%d)}catch(e){}try{await D.SetQueueIndex(%d,0)}catch(e){}"
                         "try{await D.ResumeAppUpdate(%d)}catch(e){}try{D.EnableAllDownloads&&await D.EnableAllDownloads(true)}catch(e){}return 'ok'})()", id, id, id); break;
        case 1: snprintf(js, sizeof js, "(async()=>{try{await SteamClient.Downloads.PauseAppUpdate(%d)}catch(e){return 'err'}return 'ok'})()", id); break;
        case 2: snprintf(js, sizeof js, "(async()=>{try{await SteamClient.Downloads.ResumeAppUpdate(%d)}catch(e){return 'err'}return 'ok'})()", id); break;
        case 3: snprintf(js, sizeof js, "(async()=>{try{await SteamClient.Downloads.MoveAppUpdateUp(%d)}catch(e){return 'err'}return 'ok'})()", id); break;
        }
        if (steamcef_eval(js, r, sizeof r) && !strcmp(r, "ok")) okN++;
    }
    static const char *done[] = { "Update started", "Paused", "Resumed", "Moved up" };
    if (okN) { char m[96]; if (g_updAct == 0 && okN > 1) snprintf(m, sizeof m, "%d updates started", okN); else snprintf(m, sizeof m, "%s", done[g_updAct]); upd_status(m, 4); }
    else upd_status("Steam didn't accept that. Try again in a moment", 5);
    InterlockedExchange(&g_updBusy, 0);
    return 0;
}
/* act: 0 update now, 1 pause, 2 resume, 3 move up. game = library index, or -1 for every waiting update */
int plat_download_action(int game, int act) {
    if (g_updBusy) return 0;
    g_updN = 0; g_updAct = act;
    if (game >= 0) g_updIdx[g_updN++] = game;
    else for (int i = 0; i < library_count() && g_updN < 256; i++) { double d, t; int st = library_update_state(i, &d, &t); if (st == 1 || st == 4 || st == 5) g_updIdx[g_updN++] = i; }
    if (!g_updN) return 0;
    InterlockedExchange(&g_updBusy, 1);
    HANDLE t = CreateThread(NULL, 0, update_thread, NULL, 0, NULL);
    if (t) CloseHandle(t); else InterlockedExchange(&g_updBusy, 0);
    return 0;
}
int plat_start_updates(int game) { return plat_download_action(game, 0); }
const char *plat_update_status(void) { if (g_updClearAt > 0 && now_s() > g_updClearAt) { g_updStatus[0] = 0; g_updClearAt = -1; } return g_updStatus; }
int plat_game_count(void) { return library_count(); }
const LGame *plat_game(int i) { HostGame *g = library_get(i); return g ? &g->g : NULL; }
const char *plat_art_path(int i, int kind) { return art_path(i, kind); }
unsigned plat_art_generation(void) { return art_generation(); }
int plat_button_style(void) { return pad_style(); }
static BOOL g_installPending;
/* Open a game link / program as YOU (not as administrator), the way double-clicking a shortcut does: ask the
   desktop (Explorer) to open it. WinPlay itself may run as administrator, and whatever it starts directly would
   be too, which launchers and anti-cheat (Epic, Fortnite) don't like. */
static BOOL shell_open_as_user(const wchar_t *file, const wchar_t *dir) {
    BOOL ok = FALSE;
    IShellWindows *sw = NULL;
    if (FAILED(CoCreateInstance(&CLSID_ShellWindows, NULL, CLSCTX_LOCAL_SERVER, &IID_IShellWindows, (void **)&sw)) || !sw) return FALSE;
    VARIANT loc; VariantInit(&loc); loc.vt = VT_I4; loc.lVal = CSIDL_DESKTOP;     /* the desktop "window" */
    VARIANT empty; VariantInit(&empty);
    long hwnd = 0; IDispatch *disp = NULL;
    if (SUCCEEDED(sw->lpVtbl->FindWindowSW(sw, &loc, &empty, SWC_DESKTOP, &hwnd, SWFO_NEEDDISPATCH, &disp)) && disp) {
        IServiceProvider *sp = NULL;
        if (SUCCEEDED(disp->lpVtbl->QueryInterface(disp, &IID_IServiceProvider, (void **)&sp)) && sp) {
            IShellBrowser *sb = NULL;
            if (SUCCEEDED(sp->lpVtbl->QueryService(sp, &SID_STopLevelBrowser, &IID_IShellBrowser, (void **)&sb)) && sb) {
                IShellView *sv = NULL;
                if (SUCCEEDED(sb->lpVtbl->QueryActiveShellView(sb, &sv)) && sv) {
                    IDispatch *bg = NULL;
                    if (SUCCEEDED(sv->lpVtbl->GetItemObject(sv, SVGIO_BACKGROUND, &IID_IDispatch, (void **)&bg)) && bg) {
                        IShellFolderViewDual *fv = NULL;
                        if (SUCCEEDED(bg->lpVtbl->QueryInterface(bg, &IID_IShellFolderViewDual, (void **)&fv)) && fv) {
                            IDispatch *app = NULL;
                            if (SUCCEEDED(fv->lpVtbl->get_Application(fv, &app)) && app) {
                                IShellDispatch2 *sd = NULL;
                                if (SUCCEEDED(app->lpVtbl->QueryInterface(app, &IID_IShellDispatch2, (void **)&sd)) && sd) {
                                    BSTR f = SysAllocString(file);
                                    VARIANT args, vdir, verb, show; VariantInit(&args); VariantInit(&vdir); VariantInit(&verb); VariantInit(&show);
                                    if (dir && dir[0]) { vdir.vt = VT_BSTR; vdir.bstrVal = SysAllocString(dir); }
                                    verb.vt = VT_BSTR; verb.bstrVal = SysAllocString(L"open");
                                    show.vt = VT_I4; show.lVal = SW_SHOWNORMAL;
                                    ok = SUCCEEDED(sd->lpVtbl->ShellExecute(sd, f, args, vdir, verb, show));
                                    SysFreeString(f); VariantClear(&vdir); VariantClear(&verb);
                                    sd->lpVtbl->Release(sd);
                                }
                                app->lpVtbl->Release(app);
                            }
                            fv->lpVtbl->Release(fv);
                        }
                        bg->lpVtbl->Release(bg);
                    }
                    sv->lpVtbl->Release(sv);
                }
                sb->lpVtbl->Release(sb);
            }
            sp->lpVtbl->Release(sp);
        }
        disp->lpVtbl->Release(disp);
    }
    sw->lpVtbl->Release(sw);
    return ok;
}
static DWORD WINAPI launch_job(LPVOID p) {
    struct { wchar_t launch[1024], dir[MAX_PATH]; } *j = p;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);    /* ShellExecute wants COM on its thread */
    BOOL ok = FALSE;
    if (self_elevated()) ok = shell_open_as_user(j->launch, j->dir);
    if (!ok) {
        /* NOASYNC: don't return (and end this thread) until Windows has fully handed the link over */
        SHELLEXECUTEINFOW se = { sizeof se };
        se.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
        se.lpVerb = L"open"; se.lpFile = j->launch; se.lpDirectory = j->dir[0] ? j->dir : NULL; se.nShow = SW_SHOWNORMAL;
        ok = ShellExecuteExW(&se);
    }
    dbg("launch: '%ls' handed to Windows %s", j->launch, ok ? "ok" : "FAILED");
    CoUninitialize(); free(j);
    return 0;
}
/* a Steam game you own but haven't installed: Steam's own install window (pick the drive, confirm) */
static BOOL g_installEpic;
void plat_install(int i) {
    HostGame *g = library_get(i); if (!g) return;
    BOOL epic = !g->steamAppId && !strcmp(g->g.source, "Epic") && wcsstr(g->launch, L"action=install");
    if (!g->steamAppId && !epic) return;
    typedef struct { wchar_t launch[1024], dir[MAX_PATH]; } LaunchJob;
    LaunchJob *j = (LaunchJob *)calloc(1, sizeof *j); if (!j) return;
    if (epic) wcsncpy(j->launch, g->launch, 1023); else swprintf(j->launch, 1024, L"steam://install/%d", g->steamAppId);
    g_installEpic = epic;
    HANDLE th = CreateThread(NULL, 0, launch_job, j, 0, NULL); if (th) CloseHandle(th); else free(j);
    g_installPending = TRUE;
}
void plat_launch(int i) {
    HostGame *g = library_get(i); if (!g) return;
    double lt0 = now_s();
    library_mark_played(i);
    dbg("  (marking played took %.0f ms)", (now_s() - lt0) * 1000);
    dbg("---- launch '%s' (console loading %d, zoom %d, elevated %d)", g->g.name, cfg.consoleLoading, cfg.consoleLoadingZoom, self_elevated());
    { double c0 = now_s(); game_pointer_hide(); dbg("  (hiding the pointer took %.0f ms)", (now_s() - c0) * 1000); }
    g_launchIdx = i; g_launchT0 = now_s(); g_lastLaunchScan = 0;
    if (g->steamAppId) { wchar_t lp[MAX_PATH]; steam_log_path(lp); g_steamLogStart = lp[0] ? file_size_shared(lp) : -1; if (g_steamLogStart < 0 && lp[0]) g_steamLogStart = 0; }
    typedef struct { wchar_t launch[1024], dir[MAX_PATH]; } LaunchJob;
    LaunchJob *j = (LaunchJob *)calloc(1, sizeof *j);
    if (!j) { ShellExecuteW(NULL, L"open", g->launch, NULL, g->workdir[0] ? g->workdir : NULL, SW_SHOWNORMAL); return; }
    wcsncpy(j->launch, g->launch, 1023); wcsncpy(j->dir, g->workdir, MAX_PATH - 1);
    HANDLE th = CreateThread(NULL, 0, launch_job, j, 0, NULL);
    if (th) CloseHandle(th); else { ShellExecuteW(NULL, L"open", j->launch, NULL, j->dir[0] ? j->dir : NULL, SW_SHOWNORMAL); free(j); }
}
static void run_hidden(const wchar_t *cmdline) {
    wchar_t buf[256]; wcsncpy(buf, cmdline, 255); buf[255] = 0;
    STARTUPINFOW si = { sizeof si }; PROCESS_INFORMATION pi;
    si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    if (CreateProcessW(NULL, buf, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
}
void plat_power(int action) {
    if (action == 0) {
        typedef BOOLEAN (WINAPI *PFN)(BOOLEAN, BOOLEAN, BOOLEAN);
        HMODULE m = LoadLibraryW(L"powrprof.dll");
        PFN f = m ? (PFN)(void *)GetProcAddress(m, "SetSuspendState") : NULL;
        if (f) f(FALSE, FALSE, FALSE);
    } else if (action == 1) run_hidden(L"shutdown.exe /r /t 0");
    else if (action == 2) run_hidden(L"shutdown.exe /s /t 0");
}
const char *plat_font_path(int which) {
    static char out[4][MAX_PATH * 3];
    static const wchar_t *names[] = { L"segoeui.ttf", L"seguisb.ttf", L"segoeuib.ttf", L"seguisym.ttf" };
    if (which < 0 || which > 3) return NULL;
    wchar_t win[MAX_PATH], p[MAX_PATH]; GetWindowsDirectoryW(win, MAX_PATH);
    swprintf(p, MAX_PATH, L"%ls\\Fonts\\%ls", win, names[which]);
    if (GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES) return NULL;
    WideCharToMultiByte(CP_UTF8, 0, p, -1, out[which], sizeof out[which], NULL, NULL);
    return out[which];
}
void plat_status(int *pct, bool *charging, bool *plugged, bool *hasBattery) {
    SYSTEM_POWER_STATUS ps; *pct = -1; *charging = false; *plugged = false; *hasBattery = false;
    if (GetSystemPowerStatus(&ps)) {
        *hasBattery = !(ps.BatteryFlag & 128) && ps.BatteryFlag != 255;
        *pct = ps.BatteryLifePercent == 255 ? -1 : ps.BatteryLifePercent;
        *charging = (ps.BatteryFlag & 8) != 0;                    /* actually charging right now */
        *plugged  = ps.ACLineStatus == 1 && !*charging;          /* on the charger but holding (full / charge limit) */
    }
}

/* ---- quick app (G-Helper by default): LB + RB, or the library's power menu ---- */
static DWORD find_process(const wchar_t *exeName, wchar_t *pathOut) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); DWORD found = 0;
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe = { sizeof pe };
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !found; ok = Process32NextW(snap, &pe))
        if (!_wcsicmp(pe.szExeFile, exeName)) {
            found = pe.th32ProcessID;
            if (pathOut) {
                pathOut[0] = 0;
                HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, found);
                if (ph) { DWORD n = MAX_PATH; if (!QueryFullProcessImageNameW(ph, 0, pathOut, &n)) pathOut[0] = 0; CloseHandle(ph); }
            }
        }
    CloseHandle(snap);
    return found;
}
typedef struct { DWORD pid; HWND best, any; } QFind;
static BOOL CALLBACK quick_win_cb(HWND h, LPARAM lp) {
    QFind *q = (QFind *)lp; DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    if (pid != q->pid || GetWindow(h, GW_OWNER)) return TRUE;
    wchar_t title[128] = L""; GetWindowTextW(h, title, 128);
    if (!title[0]) return TRUE;
    if (wcsstr(title, L"G-Helper") || wcsstr(title, L"GHelper")) { q->best = h; return FALSE; }
    wchar_t cls[96] = L""; GetClassNameW(h, cls, 96);
    if (!q->any && wcsstr(cls, L"WindowsForms")) q->any = h;
    return TRUE;
}
static void bring_to_front(HWND h); static void quit_game(DWORD pid); static double now_s(void); static BOOL game_pause(DWORD pid); static void game_unpause(void);
static void focus_next_window(void);
static BOOL g_quickHidden;
/* G-Helper (and other tray apps) toggle their window when their tray icon is clicked. We send that same
   click to the app's tray-icon window, so the app's own show/hide logic runs and never gets out of sync. */
typedef struct { DWORD pid; HWND list[16]; int n; } TrayFind;
static BOOL CALLBACK tray_win_cb(HWND h, LPARAM lp) {
    TrayFind *f = (TrayFind *)lp; DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    if (pid != f->pid || f->n >= 16) return TRUE;
    wchar_t cls[128] = L"", title[8] = L""; GetClassNameW(h, cls, 128); GetWindowTextW(h, title, 8);
    if (!title[0] && wcsstr(cls, L"WindowsForms") && !IsWindowVisible(h)) f->list[f->n++] = h;
    return TRUE;
}
static BOOL quick_app_window_visible(DWORD pid) {
    QFind q = { pid, NULL, NULL }; EnumWindows(quick_win_cb, (LPARAM)&q);
    HWND h = q.best ? q.best : q.any;
    return h && IsWindowVisible(h) && !IsIconic(h);
}
static DWORD g_quickPid; static double g_quickCheckAt = -1, g_quickOpenedAt = -10;
static HWND launcher_hwnd(void);
static BOOL open_quick_app(void) {
    { HWND lh = launcher_hwnd(); if (lh) SetWindowPos(lh, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); }
    g_quickHidden = FALSE; g_quickOpenedAt = now_s();
    wchar_t path[MAX_PATH] = L"";
    const wchar_t *exe = L"GHelper.exe";
    if (cfg.quickAppPath[0]) { const wchar_t *b = wcsrchr(cfg.quickAppPath, L'\\'); exe = b ? b + 1 : cfg.quickAppPath; }
    DWORD pid = find_process(exe, path);
    if (pid) {
        if (path[0] && !cfg.quickAppPath[0]) {           /* remember where it lives for when it isn't running */
            WritePrivateProfileStringW(L"Shortcuts", L"QuickAppPath", path, g_iniPath); wcsncpy(cfg.quickAppPath, path, MAX_PATH - 1);
        }
        AllowSetForegroundWindow(pid);                   /* let it come to the front when it opens */
        TrayFind f; ZeroMemory(&f, sizeof f); f.pid = pid;
        EnumWindows(tray_win_cb, (LPARAM)&f);
        if (f.n) {
            const UINT WM_TRAYMOUSE = WM_USER + 1024;    /* WinForms NotifyIcon callback message */
            for (int i = 0; i < f.n; i++) {
                PostMessageW(f.list[i], WM_TRAYMOUSE, 0, WM_LBUTTONDOWN);
                PostMessageW(f.list[i], WM_TRAYMOUSE, 0, WM_LBUTTONUP);
            }
            g_quickPid = pid; g_quickCheckAt = now_s() + 0.45;   /* see whether it opened or closed */
            haptic(HAP_PRESS);
            return TRUE;
        }
        /* no tray window found: fall back to showing / hiding its window directly */
        QFind q = { pid, NULL, NULL }; EnumWindows(quick_win_cb, (LPARAM)&q);
        HWND h = q.best ? q.best : q.any;
        if (h && IsWindowVisible(h)) { ShowWindow(h, SW_HIDE); focus_next_window(); g_quickHidden = TRUE; haptic(HAP_SOFT); return FALSE; }
        if (h) { ShowWindow(h, SW_SHOW); if (IsIconic(h)) ShowWindow(h, SW_RESTORE); bring_to_front(h); haptic(HAP_PRESS); return TRUE; }
    }
    const wchar_t *target = cfg.quickAppPath[0] ? cfg.quickAppPath : path;
    if (target[0] && (INT_PTR)ShellExecuteW(NULL, L"open", target, NULL, NULL, SW_SHOWNORMAL) > 32) { haptic(HAP_PRESS); return TRUE; }
    toast(L"Couldn't Find G-Helper", L"Set its location in Settings > Advanced ([Shortcuts] QuickAppPath)", C_B);
    return FALSE;
}
int plat_home_layout(void) { return cfg.homeLayout; }
const char *plat_app_name(void) { static char n[32]; WideCharToMultiByte(CP_UTF8, 0, g_appName, -1, n, sizeof n, NULL, NULL); return n; }
const char *plat_quick_app_name(void) {
    static char name[64];
    WideCharToMultiByte(CP_UTF8, 0, cfg.quickAppName, -1, name, sizeof name, NULL, NULL);
    if (cfg.quickAppPath[0]) return name;
    const wchar_t *exe = L"GHelper.exe";
    return find_process(exe, NULL) ? name : NULL;
}

/* ---- settings screen inside the game library ---- */
static LSetting g_sets[24]; static int g_nSets; static BOOL g_openAdvanced, g_openSignin, g_openSupport;
static int nearest(const float *v, int n, float x) { int b = 0; for (int i = 1; i < n; i++) if (fabsf(v[i] - x) < fabsf(v[b] - x)) b = i; return b; }
static const float SPEEDS[] = { 1000, 1500, 2100, 2800 }, SCROLLS[] = { 0.6f, 1.0f, 1.6f }, HIDES[] = { 0, 3, 5, 10 }, HAPS[] = { 0, 0.6f, 1.0f, 1.6f };
static BOOL startup_enabled(void);
static void startup_set(BOOL on);
static void ini_write_num(const wchar_t *sec, const wchar_t *key, float v) { wchar_t b[32]; swprintf(b, 32, L"%g", v); WritePrivateProfileStringW(sec, key, b, g_iniPath); }
static LSetting g_gsets[10];
static const char *GENRE_OPTS[] = { "Automatic", "Action", "Adventure", "Card & Board", "Casual", "Family", "Fighting", "Horror", "Music", "Party",
    "Platformer", "Puzzle", "Racing", "RPG", "Roguelike", "Shooter", "Simulation", "Sports", "Strategy", "Survival & Crafting", "Tools" };
static const char *STYLE_OPTS[] = { "Automatic", "Online Multiplayer", "Co-Op", "Local Multiplayer", "Solo" };
static int opt_index(const char **list, int n, const char *v) { for (int i = 1; i < n; i++) if (!_stricmp(list[i], v)) return i; return 0; }
/* ---- "Add a Game": shortcuts and programs on the Desktop that aren't in the library yet ---- */
static LSetting g_addRows[48]; static char g_addNames[48][128]; static wchar_t g_addTargets[48][MAX_PATH]; static int g_nAdd;
static BOOL resolve_lnk(const wchar_t *lnk, wchar_t *target) {
    IShellLinkW *sl = NULL; IPersistFile *pf = NULL; BOOL ok = FALSE;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (SUCCEEDED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&sl)) && sl) {
        if (SUCCEEDED(sl->lpVtbl->QueryInterface(sl, &IID_IPersistFile, (void **)&pf)) && pf) {
            if (SUCCEEDED(pf->lpVtbl->Load(pf, lnk, STGM_READ)) && SUCCEEDED(sl->lpVtbl->GetPath(sl, target, MAX_PATH, NULL, 0)) && target[0]) ok = TRUE;
            pf->lpVtbl->Release(pf);
        }
        sl->lpVtbl->Release(sl);
    }
    return ok;
}
static BOOL already_in_library(const wchar_t *target) {
    wchar_t lt[MAX_PATH]; wcsncpy(lt, target, MAX_PATH - 1); lt[MAX_PATH - 1] = 0; for (wchar_t *c = lt; *c; c++) *c = towlower(*c);
    for (int i = 0; i < library_count(); i++) {
        HostGame *g = library_get(i);
        if (!_wcsicmp(g->launch, target)) return TRUE;
        if (g->installDir[0] && wcslen(g->installDir) > 8 && strncmp(g->g.id, "custom:", 7) && !wcsncmp(lt, g->installDir, wcslen(g->installDir))) return TRUE;
    }
    return FALSE;
}
static void add_candidates_in(int csidl) {
    wchar_t dir[MAX_PATH], pat[MAX_PATH]; if (FAILED(SHGetFolderPathW(NULL, csidl, NULL, 0, dir))) return;
    swprintf(pat, MAX_PATH, L"%ls\\*", dir);
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(pat, &fd); if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (g_nAdd >= 47 || (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        const wchar_t *ext = wcsrchr(fd.cFileName, L'.'); if (!ext) continue;
        wchar_t full[MAX_PATH], target[MAX_PATH] = L""; swprintf(full, MAX_PATH, L"%ls\\%ls", dir, fd.cFileName);
        if (!_wcsicmp(ext, L".lnk")) { if (!resolve_lnk(full, target)) continue; }
        else if (!_wcsicmp(ext, L".exe")) wcscpy(target, full);
        else continue;
        const wchar_t *te = wcsrchr(target, L'.'); if (!te || _wcsicmp(te, L".exe")) continue;   /* programs only */
        const wchar_t *tn = wcsrchr(target, L'\\'); tn = tn ? tn + 1 : target;
        if (list_has(cfg.notGames, tn) || wcsstr(target, L"PadPilot") || wcsstr(target, L"WinPlay") || already_in_library(target)) continue;
        BOOL dup = FALSE; for (int k = 0; k < g_nAdd; k++) if (!_wcsicmp(g_addTargets[k], target)) dup = TRUE;
        if (dup) continue;
        wchar_t nm[128]; wcsncpy(nm, fd.cFileName, 127); nm[127] = 0; wchar_t *dot = wcsrchr(nm, L'.'); if (dot) *dot = 0;
        WideCharToMultiByte(CP_UTF8, 0, nm, -1, g_addNames[g_nAdd], 128, NULL, NULL);
        wcscpy(g_addTargets[g_nAdd], target);
        g_addRows[g_nAdd].label = g_addNames[g_nAdd]; g_addRows[g_nAdd].nopts = 0; g_addRows[g_nAdd].value = 0;
        g_nAdd++;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}
int plat_add_game_list(LSetting **out) {
    g_nAdd = 0;
    add_candidates_in(CSIDL_DESKTOPDIRECTORY); add_candidates_in(CSIDL_COMMON_DESKTOPDIRECTORY);
    static char none[] = "Nothing new on your Desktop. Add one in Advanced Settings ([Library])";
    if (!g_nAdd) { g_addRows[0].label = none; g_addRows[0].nopts = 0; g_nAdd = 0; *out = g_addRows; return 1; }
    *out = g_addRows; return g_nAdd;
}
/* adds it to [Library] in settings.ini, rescans; returns the new game's id */
bool plat_add_game(int i, char *idOut, int cap) {
    if (i < 0 || i >= g_nAdd) { g_openAdvanced = TRUE; return false; }
    wchar_t nm[128]; MultiByteToWideChar(CP_UTF8, 0, g_addNames[i], -1, nm, 128);
    for (wchar_t *c = nm; *c; c++) if (*c == L'=' || *c == L'[' || *c == L']') *c = L' ';
    wchar_t v[MAX_PATH + 4]; swprintf(v, MAX_PATH + 4, L"\"%ls\"", g_addTargets[i]);
    WritePrivateProfileStringW(L"Library", nm, v, g_iniPath);
    library_scan(g_iniPath); art_start(cfg.sgdbKey);
    unsigned hsh = 2166136261u; for (const char *c = g_addNames[i]; *c; c++) hsh = (hsh ^ (unsigned char)*c) * 16777619u;
    snprintf(idOut, cap, "custom:%08x", hsh);
    toast(L"Game Added", nm, C_A);
    return true;
}
int plat_achievements(int game, LAch *out, int max, int *unlocked) { return library_achievements(game, out, max, unlocked); }
int plat_sessions(int game, LSession *out, int max) {
    LibSession tmp[40]; if (max > 40) max = 40;
    int n = library_sessions(game, tmp, max);
    for (int i = 0; i < n; i++) { out[i].start = tmp[i].start; out[i].minutes = tmp[i].minutes; out[i].fps = tmp[i].fps; out[i].temp = tmp[i].temp;
        out[i].battery = tmp[i].battery; out[i].ach = tmp[i].ach; memcpy(out[i].device, tmp[i].device, sizeof out[i].device); }
    return n;
}
int plat_account(int which, char *name, int ncap, char *url, int ucap, char *code, int ccap) { return acct_state(which, name, ncap, url, ucap, code, ccap); }
void plat_account_signin(int which) { acct_signin(which); }
void plat_account_cancel(int which) { acct_cancel(which); }
void plat_account_signout(int which) { acct_signout(which); }
static char g_achLabel[64];
int plat_game_settings(int game, LSetting **out) {
    HostGame *g = library_get(game); if (!g) return 0;
    int got = 0, total = library_achievements(game, NULL, 0, &got);
    dbg("achievements: '%s' (Steam app %d): %d of %d", g->g.name, g->steamAppId, got, total);
    LSetting proto[] = {
        { "Cover Art", { 0 }, 0, 0 },
        { "Background Art", { 0 }, 0, 0 },
        { "Favorite", { "Off", "On" }, 2, 0 },
        { "Hide from Home", { "Off", "On" }, 2, 0 },
        { "Mouse Mode in This Game", { "Off", "On" }, 2, 0 },
        { "Genre", { 0 }, 21, 0 },
        { "Play Style", { 0 }, 5, 0 },
        { "Reset Art to Default", { 0 }, 0, 0 } };
    for (int i = 0; i < 21; i++) proto[5].opts[i] = GENRE_OPTS[i];
    for (int i = 0; i < 5; i++) proto[6].opts[i] = STYLE_OPTS[i];
    proto[2].value = (g->g.flags & GF_FAVORITE) ? 1 : 0;
    proto[3].value = (g->g.flags & GF_HIDDEN) ? 1 : 0;
    proto[4].value = (g->g.flags & GF_MOUSE) ? 1 : 0;
    proto[5].value = opt_index(GENRE_OPTS, 21, g->g.genre);
    proto[6].value = opt_index(STYLE_OPTS, 5, g->g.style);
    int off = 0;
    if (total > 0) {   /* achievements first */
        snprintf(g_achLabel, sizeof g_achLabel, "Achievements  (%d of %d)", got, total);
        memset(&g_gsets[0], 0, sizeof g_gsets[0]); g_gsets[0].label = g_achLabel; off = 1;
    }
    {   /* then your recent sessions, when there are any */
        static char sessLabel[64]; LibSession tmp[40]; int ns = library_sessions(game, tmp, 40);
        if (ns > 0) {
            snprintf(sessLabel, sizeof sessLabel, "Recent Sessions  (%d)", ns);
            memset(&g_gsets[off], 0, sizeof g_gsets[off]); g_gsets[off].label = sessLabel; off++;
        }
    }
    memcpy(g_gsets + off, proto, sizeof proto);
    *out = g_gsets; return (int)(sizeof proto / sizeof *proto) + off;
}
int plat_game_setting_set(int game, int i, int v) {
    HostGame *g = library_get(game); if (!g) return GOPT_NONE;
    { int got = 0; if (library_achievements(game, NULL, 0, &got) > 0) { if (i == 0) return GOPT_NONE; i--; } }   /* (Achievements opens in the library) */
    { LibSession tmp[1]; if (library_sessions(game, tmp, 1) > 0) { if (i == 0) return GOPT_NONE; i--; } }         /* (so does Recent Sessions) */
    int f = g->g.flags;
    switch (i) {
    case 0: return GOPT_PICK_COVER;
    case 1: return GOPT_PICK_HERO;
    case 2: library_set_flags(game, v ? f | GF_FAVORITE : f & ~GF_FAVORITE); return GOPT_REORDER;
    case 3: library_set_flags(game, v ? f | GF_HIDDEN : f & ~GF_HIDDEN); return GOPT_REORDER;
    case 4: library_set_flags(game, v ? f | GF_MOUSE : f & ~GF_MOUSE); return GOPT_NONE;
    case 5: { BOOL was = !strcmp(g->g.genre, "Tools");
        library_set_genre(game, v ? GENRE_OPTS[v] : "", NULL); if (!v) art_start(cfg.sgdbKey);
        return was != !strcmp(g->g.genre, "Tools") ? GOPT_REORDER : GOPT_NONE; }   /* became / stopped being a tool */
    case 6: library_set_genre(game, NULL, v ? STYLE_OPTS[v] : ""); if (!v) art_start(cfg.sgdbKey); return GOPT_NONE;
    case 7: library_reset_art(game); art_start(cfg.sgdbKey); return GOPT_ART_RESET;
    }
    return GOPT_NONE;
}
void plat_art_options_begin(int game, int kind) { art_options_begin(game, kind, cfg.sgdbKey); }
int plat_art_options(LArtOpt *out, int max, bool *done) { BOOL d = FALSE; int n = art_options(out, max, &d); *done = d != 0; return n; }
void plat_art_choose(int i) { art_choose(i); }
void plat_resort(void) { library_resort(); }
int plat_art_changed(unsigned *seq) { return art_changed(seq); }
bool plat_update_ready(void) { return update_pending(NULL, 0) != FALSE; }
int plat_settings(LSetting **out) {
    static const LSetting proto[] = {
        { "Mouse Mode on the Desktop",        { "Off", "On" }, 2, 0 },
        { "Open Library at Start-Up",         { "Off", "On" }, 2, 0 },
        { "Start with Windows",               { "Off", "On" }, 2, 0 },
        { "Controller Vibration",             { "Off", "Light", "Normal", "Strong" }, 4, 0 },
        { "Pointer Speed",                    { "Slow", "Normal", "Fast", "Very Fast" }, 4, 0 },
        { "Scroll Speed",                     { "Slow", "Normal", "Fast" }, 3, 0 },
        { "Hide Pointer When Idle",           { "Never", "After 3 s", "After 5 s", "After 10 s" }, 4, 0 },
        { "Keyboard Pops Up in Text Boxes",   { "Off", "On" }, 2, 0 },
        { "Notifications",                    { "Off", "On" }, 2, 0 },
        { "Run as Administrator",             { "Off", "On" }, 2, 0 },
        { "Add a Game",                       { 0 }, 0, 0 },
        { "App Name",                         { "WinPlay", "Consolify" }, 2, 0 },
        { "Home Layout",                      { "Row", "Carousel" }, 2, 0 },
        { "Advanced Settings (Opens Notepad)", { 0 }, 0, 0 },
        { "Controller Sign-in (Opens Setup)", { 0 }, 0, 0 },
        { "Pause Game While Menus Are Open",  { "Off", "On" }, 2, 0 },
        { "Controllers", { 0 }, 0, 0 },
        { "Sound Output", { 0 }, 0, 0 },
        { "Epic Games Account", { 0 }, 0, 0 },
        { "Xbox Account", { 0 }, 0, 0 },
        { "Check for Updates", { 0 }, 0, 0 },
        { "Support WinPlay on Ko-fi", { 0 }, 0, 0 } };
    g_nSets = (int)(sizeof proto / sizeof *proto);
    memcpy(g_sets, proto, sizeof proto);
    g_sets[0].value = g_mouseOn ? 1 : 0;
    g_sets[1].value = cfg.launcherAtStartup ? 1 : 0;
    g_sets[2].value = startup_enabled() ? 1 : 0;
    g_sets[9].value = cfg.runAsAdmin ? 1 : 0;
    g_sets[11].value = wcscmp(g_appName, L"Consolify") == 0;
    g_sets[12].value = cfg.homeLayout;
    g_sets[15].value = cfg.pauseBehindMenus ? 1 : 0;
    /* sound outputs: whatever's connected right now */
    sound_outputs_refresh();
    { static char updLabel[64]; wchar_t uv[32];
      if (update_pending(uv, 32)) { char u8[32]; WideCharToMultiByte(CP_UTF8, 0, uv, -1, u8, 32, NULL, NULL); snprintf(updLabel, sizeof updLabel, "Update Ready: %s", u8); g_sets[20].label = updLabel; } }
    g_sets[17].nopts = g_nOuts;
    for (int i = 0; i < g_nOuts && i < 24; i++) g_sets[17].opts[i] = g_outName[i];
    g_sets[17].value = g_outCur;
    g_sets[3].value = nearest(HAPS, 4, cfg.haptics);
    g_sets[4].value = nearest(SPEEDS, 4, cfg.speed);
    g_sets[5].value = nearest(SCROLLS, 3, cfg.scrollSpeed);
    g_sets[6].value = nearest(HIDES, 4, cfg.hideAfter);
    g_sets[7].value = cfg.autoKeyboard ? 1 : 0;
    g_sets[8].value = cfg.notifications ? 1 : 0;
    *out = g_sets;
    return g_nSets;
}
void plat_setting_set(int i, int v) {
    switch (i) {
    case 0: g_mouseOn = v; ini_write_num(L"General", L"MouseModeAtStartup", (float)v); break;
    case 1: cfg.launcherAtStartup = v; ini_write_num(L"Launcher", L"OpenAtStartup", (float)v); break;
    case 2: startup_set(v != 0); break;
    case 3: cfg.haptics = HAPS[v]; ini_write_num(L"Haptics", L"Strength", HAPS[v]); haptic(HAP_PRESS); break;
    case 4: cfg.speed = SPEEDS[v]; ini_write_num(L"Mouse", L"Speed", SPEEDS[v]); break;
    case 5: cfg.scrollSpeed = SCROLLS[v]; ini_write_num(L"Scroll", L"Speed", SCROLLS[v]); break;
    case 6: cfg.hideAfter = HIDES[v]; ini_write_num(L"Mouse", L"HideAfterSeconds", HIDES[v]); break;
    case 7: cfg.autoKeyboard = v; ini_write_num(L"Keyboard", L"AutoShow", (float)v); windows_touch_kb(!v); break;
    case 8: cfg.notifications = v; ini_write_num(L"General", L"ShowNotifications", (float)v); break;
    case 9: set_run_as_admin(v != 0); break;
    case 10: break;                                  /* Add a Game: the launcher opens the list */
    case 11: wcscpy(g_appName, v ? L"Consolify" : L"WinPlay"); WritePrivateProfileStringW(L"General", L"AppName", g_appName, g_iniPath); tray_update_tip(); break;
    case 12: cfg.homeLayout = v; ini_write_num(L"Library", L"HomeLayout", (float)v); break;
    case 13: g_openAdvanced = TRUE; break;
    case 14: g_openSignin = TRUE; break;
    case 21: g_openSupport = TRUE; break;                /* a row in Settings, nothing more: it never pops up by itself */
    case 20: update_check_now(); toast(L"Checking for Updates", NULL, C_A); break;
    case 16: case 18: case 19: break;                /* Controllers / accounts: the library opens their screens */
    case 17: if (sound_output_set(v)) { wchar_t w[96]; MultiByteToWideChar(CP_UTF8, 0, g_outName[v], -1, w, 96); toast(L"Sound Output", w, C_ACC2); } break;
    case 15: cfg.pauseBehindMenus = v; ini_write_num(L"InGame", L"PauseBehindMenus", (float)v); break;
    }
}

/* signalled when you close the library yourself (not when a game takes over): a "--stream" start waits for it,
   so Apollo / Sunshine end the Moonlight session when you're done */
static HANDLE g_closedEvt;
static void library_closed_by_user(void) { if (g_closedEvt) SetEvent(g_closedEvt); }

static void bring_to_front(HWND h) {
    HWND fg = GetForegroundWindow();
    DWORD me = GetCurrentThreadId(), other = fg ? GetWindowThreadProcessId(fg, NULL) : 0;
    if (other && other != me) AttachThreadInput(me, other, TRUE);
    SetForegroundWindow(h); BringWindowToTop(h); SetFocus(h);
    if (other && other != me) AttachThreadInput(me, other, FALSE);
}
static char g_gameId[96];   /* (the running game: defined with the game tracking below) */
static BOOL launcher_show(void) {
    if (launcher_is_open()) return TRUE;
    kb_hide(); release_all_mouse();
    /* coming back from a game: show the library straight away; only re-scan your games now and then */
    static double lastScan = -1e9;
    if (!art_busy() && (now_s() - lastScan > 300 || library_owned_changed())) { library_scan(g_iniPath); art_start(cfg.sgdbKey); lastScan = now_s(); }
    else library_refresh_genres();                 /* genres still arriving in the background: pick up what's there */
    if (g_gameId[0] && g_launchIdx < 0) {          /* a game is running: it's first on Home, and the one you land on */
        library_resort();
        for (int k = 0; k < library_count(); k++) { HostGame *hg = library_get(k); if (hg && !strcmp(hg->g.id, g_gameId)) { launcher_focus_next(k); break; } }
    }
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) return FALSE;
    if (!launcher_open()) { SDL_QuitSubSystem(SDL_INIT_VIDEO); toast(L"Couldn't Open the Game Library", NULL, C_B); return FALSE; }
    HWND h = (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(launcher_window()), SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
    /* over a running game: stay on top of it (many games keep themselves "always on top"), and pause it */
    if (h && (g_gamePid || g_gameActive)) SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    if (g_gamePid && g_gameProc) game_pause(g_gamePid);
    if (h) bring_to_front(h);
    SDL_RaiseWindow(launcher_window());
    g_suppress |= g_btn;
    tray_update_tip();
    return TRUE;
}
/* after our full-screen window goes away, make sure *something* is in front (otherwise Windows can
   leave nothing focused, which used to leave mouse mode stuck off) */
static void focus_next_window(void) {
    for (HWND h = GetTopWindow(NULL); h; h = GetWindow(h, GW_HWNDNEXT)) {
        if (!IsWindowVisible(h) || IsIconic(h) || GetWindow(h, GW_OWNER)) continue;
        LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
        if (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) continue;
        DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
        if (pid == GetCurrentProcessId()) continue;
        wchar_t cls[64] = L""; GetClassNameW(h, cls, 64);
        if (!wcscmp(cls, L"Shell_TrayWnd") || !wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW")) continue;
        RECT r; if (!GetWindowRect(h, &r) || r.right - r.left < 120 || r.bottom - r.top < 80) continue;
        bring_to_front(h); return;
    }
    HWND desk = GetShellWindow(); if (desk) bring_to_front(desk);   /* nothing open: the desktop */
}
/* g_lptr: mouse mode inside the game library (View + Menu held), declared above */
static BOOL g_quickFromLib;   /* G-Helper opened on top of the library: go back to it when G-Helper closes */
static HWND launcher_hwnd(void) {
    if (!launcher_is_open()) return NULL;
    return (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(launcher_window()), SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
}
static void launcher_hide(void) {
    game_unpause();
    if (!launcher_is_open()) return;
    dbg("library: hide");
    g_lptr = FALSE;
    launcher_close();
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    focus_next_window();
    /* re-check right now instead of waiting for the once-a-second check */
    g_gameActive = foreground_is_game();
    if (!g_gameActive) g_override = FALSE;
    g_lastGameCheck = 0;
    g_suppress |= g_btn;
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);   /* give the memory back */
    tray_update_tip();
}

static DWORD g_pausedPid;                /* (game pause, below) */
/* follow the game we launched so the library can come back when it closes */
static wchar_t g_gameDir[MAX_PATH]; static double g_procSeenT;
static char   g_gameId[96]; static double g_sessionStart = -1;
/* ---- this session's numbers, saved with it when it ends (the game's options show them) ---- */
static struct { int idx; int bat0; BOOL charged; volatile int ach0; double fpsSum; int fpsN; int peakT; long long start; } g_sess = { -1 };
static int sess_battery(BOOL *charging) {
    SYSTEM_POWER_STATUS ps;
    if (!GetSystemPowerStatus(&ps) || ps.BatteryFlag == 128 || ps.BatteryLifePercent == 255) { if (charging) *charging = FALSE; return -1; }
    if (charging) *charging = ps.ACLineStatus == 1;
    return ps.BatteryLifePercent;
}
static DWORD WINAPI sess_ach0_thread(LPVOID p) {   /* achievements before you play (Epic / Xbox may ask online) */
    int idx = (int)(INT_PTR)p, got = 0;
    if (library_achievements(idx, NULL, 0, &got) > 0 && g_sess.idx == idx) g_sess.ach0 = got;
    return 0;
}
static void sess_begin(int idx) {
    g_sess.idx = idx; g_sess.ach0 = -1; g_sess.fpsSum = 0; g_sess.fpsN = 0; g_sess.peakT = -1; g_sess.start = (long long)time(NULL);
    g_sess.bat0 = sess_battery(&g_sess.charged);
    HANDLE th = CreateThread(NULL, 0, sess_ach0_thread, (LPVOID)(INT_PTR)idx, 0, NULL); if (th) CloseHandle(th);
}
typedef struct { char id[96]; int idx, ach0; LibSession s; } SessEnd;
static DWORD WINAPI sess_end_thread(LPVOID p) {
    SessEnd *e = (SessEnd *)p; int got = 0;
    if (e->ach0 >= 0 && library_achievements(e->idx, NULL, 0, &got) > 0) e->s.ach = got > e->ach0 ? got - e->ach0 : 0;
    library_add_session(e->id, &e->s);
    free(e); return 0;
}
static void sess_end(const char *id, int mins) {
    if (g_sess.idx < 0 || !id || !id[0] || mins < 1) { g_sess.idx = -1; return; }
    SessEnd *e = (SessEnd *)calloc(1, sizeof *e); if (!e) return;
    snprintf(e->id, sizeof e->id, "%s", id); e->idx = g_sess.idx; e->ach0 = g_sess.ach0;
    e->s.start = g_sess.start; e->s.minutes = mins;
    e->s.fps = g_sess.fpsN ? (int)(g_sess.fpsSum / g_sess.fpsN + 0.5) : -1;
    e->s.temp = g_sess.peakT;
    BOOL chg = FALSE; int b = sess_battery(&chg);
    e->s.battery = (g_sess.bat0 >= 0 && b >= 0 && !g_sess.charged && !chg) ? (g_sess.bat0 > b ? g_sess.bat0 - b : 0) : -1;
    e->s.ach = -1;
    wchar_t pc[64]; DWORD n = 64; if (!GetComputerNameW(pc, &n)) wcscpy(pc, L"This PC");
    WideCharToMultiByte(CP_UTF8, 0, pc, -1, e->s.device, sizeof e->s.device, NULL, NULL);
    g_sess.idx = -1;
    HANDLE th = CreateThread(NULL, 0, sess_end_thread, e, 0, NULL); if (th) CloseHandle(th); else free(e);
}
static void sess_sample(void);       /* (with the performance overlay code, which it reads) */
static double g_splashT0;              /* (defined with the loading-window code below) */
static int g_splashPhase;               /* 0 fading to black, 1 zoomed under the black, 2 loading window shown */
static BOOL g_hideAfterSplash;          /* keep WinPlay's launch screen up until the zoomed loading window is ready */
/* Follow pid. Refused (FALSE) when that process has already ended: the game list's answers are up to a moment
   old, and following a program that's gone (a game's launcher that just closed) left WinPlay unable to ever see
   the game end: "Playing" stayed on, Quit Game did nothing and the black cover never came. */
static BOOL start_tracking(DWORD pid, const wchar_t *dir, double t) {
    HANDLE ph = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, FALSE, pid);
    if (!ph) ph = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!ph || WaitForSingleObject(ph, 0) == WAIT_OBJECT_0) { if (ph) CloseHandle(ph); dbg("not tracking pid %lu: already gone", pid); return FALSE; }
    dbg("tracking pid %lu in '%ls'", pid, dir);
    if (g_gameProc) CloseHandle(g_gameProc);
    g_gameProc = ph;
    if (g_launchIdx >= 0) { HostGame *hg = library_get(g_launchIdx); if (hg) { strncpy(g_gameId, hg->g.id, 95); g_gameId[95] = 0; } g_sessionStart = t; sess_begin(g_launchIdx); }
    g_gamePid = pid; g_gameStartT = t; g_gameGoneT = -1; g_launchIdx = -1;
    if (dir != g_gameDir) wcsncpy(g_gameDir, dir, MAX_PATH - 1);
    if (launcher_is_open()) {
        if (g_splashT0 >= 0 && g_splashPhase < 2) g_hideAfterSplash = TRUE;      /* a loading window is being prepared */
        else launcher_hide();
        g_resumeLauncher = TRUE;
    }
    g_gameActive = TRUE; kb_hide(); release_all_mouse(); tray_update_tip();
    return TRUE;
}
/* the game's full-screen window belongs to another program than the one followed (a launcher that started the
   real game): follow the game itself, quietly (same session, same folder) */
static void retarget_tracking(DWORD pid) {
    if (!pid || pid == g_gamePid || pid == GetCurrentProcessId()) return;
    HANDLE ph = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, FALSE, pid);
    if (!ph) ph = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!ph) return;
    if (WaitForSingleObject(ph, 0) == WAIT_OBJECT_0) { CloseHandle(ph); return; }
    dbg("following the game window's program instead: pid %lu (was %lu)", pid, g_gamePid);
    if (g_pausedPid == g_gamePid && g_pausedPid) { /* never while paused */ CloseHandle(ph); return; }
    if (g_gameProc) CloseHandle(g_gameProc);
    g_gameProc = ph; g_gamePid = pid;
}
/* the library's "Now Playing": the game WinPlay started that's still running */
int plat_running_game(void) {
    if ((!g_gameProc && !g_gamePid) || g_gameGoneT >= 0 || !g_gameDir[0]) return -1;
    static char lastId[96]; static wchar_t lastDir[MAX_PATH]; static int lastIdx = -1, lastCount = -1;
    int n = library_count();
    if (n == lastCount && !strcmp(lastId, g_gameId) && !wcscmp(lastDir, g_gameDir)) {
        HostGame *hg = lastIdx >= 0 ? library_get(lastIdx) : NULL;
        if (!hg || (g_gameId[0] ? !strcmp(hg->g.id, g_gameId) : !wcscmp(hg->installDir, g_gameDir))) return lastIdx;
    }
    int found = -1;
    for (int i = 0; i < n && found < 0; i++) {
        HostGame *hg = library_get(i); if (!hg) continue;
        if (g_gameId[0] ? !strcmp(hg->g.id, g_gameId) : (hg->installDir[0] && !wcscmp(hg->installDir, g_gameDir))) found = i;
    }
    strcpy(lastId, g_gameId); wcscpy(lastDir, g_gameDir); lastCount = n; lastIdx = found;
    return found;
}

/* ---- background game watcher ----
   Looking for a game's windows and processes means walking every window and process on the PC, which can take
   tens of milliseconds while a game is loading and the disk is busy. Doing that on the UI thread made the library's
   launch animation hitch, so it runs on its own thread and the UI only reads the latest answers. */
static CRITICAL_SECTION g_scanCs; static wchar_t g_scanDir[MAX_PATH];
static volatile HWND g_scanBigWin, g_scanLowWin; static volatile DWORD g_scanWinPid, g_scanRunPid; static volatile LONG g_scanGen;
static DWORD WINAPI scan_thread(LPVOID unused) {
    (void)unused;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    ULONGLONG lastSlow = 0;
    for (;;) {
        wchar_t dir[MAX_PATH];
        EnterCriticalSection(&g_scanCs); wcscpy(dir, g_scanDir); LeaveCriticalSection(&g_scanCs);
        if (dir[0]) {
            { HWND low = NULL; HWND big = library_game_windows(dir, &low); g_scanBigWin = big; g_scanLowWin = low; }
            ULONGLONG now = GetTickCount64();
            if (now - lastSlow >= 200) { lastSlow = now; g_scanWinPid = library_find_window(dir); g_scanRunPid = library_find_running(dir); }
            InterlockedIncrement(&g_scanGen);
            Sleep(25);
        } else { g_scanBigWin = g_scanLowWin = NULL; g_scanWinPid = g_scanRunPid = 0; Sleep(100); }
    }
    return 0;
}
/* which game folder to watch; answers for a different folder aren't trusted until the thread has caught up */
static BOOL scan_ready(const wchar_t *dir) {
    static BOOL started; static LONG genAtSet; static wchar_t cur[MAX_PATH];
    if (!started) { InitializeCriticalSection(&g_scanCs); CreateThread(NULL, 0, scan_thread, NULL, 0, NULL); started = TRUE; }
    if (!dir) dir = L"";
    if (wcscmp(cur, dir) != 0) {
        wcsncpy(cur, dir, MAX_PATH - 1); cur[MAX_PATH - 1] = 0;
        EnterCriticalSection(&g_scanCs); wcscpy(g_scanDir, cur); LeaveCriticalSection(&g_scanCs);
        genAtSet = g_scanGen; return FALSE;
    }
    return g_scanGen - genAtSet >= 2;          /* at least one full pass with this folder */
}
static HWND scan_game_window(const wchar_t *dir) { return scan_ready(dir) ? g_scanBigWin : NULL; }
static HWND scan_game_low_window(const wchar_t *dir) { return scan_ready(dir) ? g_scanLowWin : NULL; }
static DWORD scan_find_window(const wchar_t *dir) { return scan_ready(dir) ? g_scanWinPid : 0; }
static DWORD scan_find_running(const wchar_t *dir) { return scan_ready(dir) ? g_scanRunPid : 0; }

/* ---- console-style loading: a game's small splash window is zoomed to fill the screen, on black ----
   Uses Windows' own full-screen magnifier (nothing is injected into the game). The zoom and the black cover
   go away as soon as the real game window shows up, the splash closes, or after 90 seconds. */
typedef BOOL (WINAPI *PFN_MagInit)(void);
typedef BOOL (WINAPI *PFN_MagSetFS)(float, int, int);
static PFN_MagInit pMagInit, pMagUninit; static PFN_MagSetFS pMagSetFS;
static BOOL g_magOn; static HWND g_cover, g_splash; static double g_splashT0 = -1, g_splashLast, g_splashSeen;
static wchar_t g_splashDir[MAX_PATH];
static double g_splashShowAt = -1, g_fadeT0 = -1;   /* a new loading window stays hidden until it's zoomed */
static LRESULT CALLBACK cover_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_DISPLAYCHANGE && IsWindowVisible(h)) {
        /* a full-screen game just changed the screen's resolution (e.g. back to the desktop's as it quits):
           stretch the black over the whole screen again right away, so none of the desktop peeks out */
        MONITORINFO mi = { sizeof mi }; GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTOPRIMARY), &mi);
        SetWindowPos(h, NULL, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    }
    return DefWindowProcW(h, m, w, l);
}
static BOOL g_splashKeepCover;      /* ending the loading zoom, but the black stays up (the library is about to come back) */
static void splash_end(void) {
    if (g_splashT0 >= 0) dbg("splash: end%s", g_splashKeepCover ? " (black kept until the library is up)" : "");
    if (g_magOn && pMagSetFS) pMagSetFS(1.0f, 0, 0);
    g_magOn = FALSE;
    if (g_splash && IsWindow(g_splash)) SetWindowPos(g_splash, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    if (g_cover && !g_splashKeepCover) ShowWindow(g_cover, SW_HIDE);
    g_splash = NULL; g_splashT0 = -1; g_splashShowAt = -1; g_splashPhase = 0;
    if (g_cover) SetLayeredWindowAttributes(g_cover, 0, 255, LWA_ALPHA);
    if (g_hideAfterSplash) { g_hideAfterSplash = FALSE; if (launcher_is_open()) launcher_hide(); }
}
static BOOL splash_init(void) {
    static int state;                      /* 0 untried, 1 ok, 2 unavailable */
    if (state) return state == 1;
    state = 2;
    HMODULE m = LoadLibraryW(L"Magnification.dll"); if (!m) return FALSE;
    pMagInit = (PFN_MagInit)(void *)GetProcAddress(m, "MagInitialize");
    pMagUninit = (PFN_MagInit)(void *)GetProcAddress(m, "MagUninitialize");
    pMagSetFS = (PFN_MagSetFS)(void *)GetProcAddress(m, "MagSetFullscreenTransform");
    if (!pMagInit || !pMagSetFS || !pMagInit()) return FALSE;
    pMagSetFS(1.0f, 0, 0);                 /* in case an earlier run was cut off while zoomed */
    WNDCLASSW wc = { 0 }; wc.lpfnWndProc = cover_proc; wc.hInstance = GetModuleHandleW(NULL);
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH); wc.lpszClassName = L"WinPlayCover";
    wc.hCursor = NULL; RegisterClassW(&wc);
    g_cover = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_LAYERED, L"WinPlayCover", L"", WS_POPUP,
                              0, 0, 1, 1, NULL, NULL, wc.hInstance, NULL);
    SetLayeredWindowAttributes(g_cover, 0, 255, LWA_ALPHA);
    state = 1; return TRUE;
}
/* Put the black cover right under window w. Windows refuses that when w belongs to a program running as
   administrator and WinPlay isn't: then black goes on top of everything normal and the game is brought back
   above it (if even that fails, no black: the desktop is better than black over the game). */
static BOOL above_cover(HWND w) {
    int k = 0;
    for (HWND h = GetWindow(g_cover, GW_HWNDPREV); h && k < 400; h = GetWindow(h, GW_HWNDPREV), k++) if (h == w) return TRUE;
    return FALSE;
}
static void cover_under(HWND w, const MONITORINFO *mi) {
    if (g_pausedPid) return;
    int x = mi->rcMonitor.left, y = mi->rcMonitor.top, cw = mi->rcMonitor.right - x, ch = mi->rcMonitor.bottom - y;
    if (SetWindowPos(g_cover, w, x, y, cw, ch, SWP_NOACTIVATE | SWP_SHOWWINDOW)) return;
    DWORD err = GetLastError();
    if (err != ERROR_ACCESS_DENIED || !IsWindow(w) || !IsWindowVisible(w)) {
        /* the window is closing / gone (e.g. you quit from the game's launcher): just keep the black up */
        SetWindowPos(g_cover, HWND_TOPMOST, x, y, cw, ch, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        return;
    }
    if (IsWindowVisible(g_cover) && above_cover(w)) return;            /* already right */
    static double lastTry; double t = now_s();
    if (t - lastTry < 1.0) return;
    lastTry = t;
    SetWindowPos(g_cover, HWND_NOTOPMOST, x, y, cw, ch, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    SetWindowPos(g_cover, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    bring_to_front(w);
    BOOL ok = above_cover(w);
    dbg("cover: admin game, black on top then game raised: %s", ok ? "ok" : "failed, black removed");
    if (!ok) ShowWindow(g_cover, SW_HIDE);
}
static void splash_tick(double t) {
    if (g_pausedPid || g_ovOpen) return;   /* a menu is over the game: no zooming, and never touch a frozen game's windows */              /* the game is frozen behind a menu: touching its windows would wait forever */
    const wchar_t *dir = NULL;
    if (g_launchIdx >= 0) { HostGame *hg = library_get(g_launchIdx); if (hg) dir = hg->installDir; }
    else if (g_gamePid && g_gameStartT > 0 && t - g_gameStartT < 90) dir = g_gameDir;
    /* the splash's own process may already be gone (it starts the real game, then quits): keep going with its folder */
    if ((!dir || !dir[0]) && g_splashT0 >= 0) dir = g_splashDir;
    if (!cfg.consoleLoading || !dir || !dir[0]) { if (g_splashT0 >= 0) splash_end(); return; }
    /* quick checks while a game is starting or a loading window is up; relaxed once the game is running */
    if (t - g_splashLast < ((g_launchIdx >= 0 || g_splashT0 >= 0) ? 0.03 : 0.25)) return;
    g_splashLast = t;
    HWND w = scan_game_window(dir);
    { static HWND lastW = (HWND)1; if (w != lastW) { lastW = w; if (g_splashT0 >= 0 || g_launchIdx >= 0) dbg_win("splash: game's biggest window", w); } }
    if (!w) {
        /* between the loading window closing and the game's window opening: stay black (no desktop flash) */
        if (g_splashT0 >= 0) {
            if (g_magOn && pMagSetFS) { pMagSetFS(1.0f, 0, 0); g_magOn = FALSE; }
            if (t - g_splashSeen > 20) splash_end();           /* (no overall cut-off: you can sit on a launcher menu) */
        }
        return;
    }
    RECT r; GetWindowRect(w, &r);
    HMONITOR mon = MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = { sizeof mi }; GetMonitorInfoW(mon, &mi);
    int mw = mi.rcMonitor.right - mi.rcMonitor.left, mh = mi.rcMonitor.bottom - mi.rcMonitor.top;
    int ww = r.right - r.left, wh = r.bottom - r.top;
    /* a loading splash is a small borderless window; a game running in a normal window (title bar) is left alone */
    BOOL small = ww < mw * 0.9 && wh < mh * 0.9 && (GetWindowLongW(w, GWL_STYLE) & WS_CAPTION) != WS_CAPTION;

    if (!small) {
        /* the real game is up. After a loading window, keep black right behind it for a few seconds while it settles
           (going full screen can otherwise flash the desktop), then step away completely. */
        if (g_splashT0 < 0) return;
        static double handoffT = -1; static HWND handoffW;
        if (handoffW != w) { handoffW = w; handoffT = t; }
        if (g_magOn && pMagSetFS) { pMagSetFS(1.0f, 0, 0); g_magOn = FALSE; }
        if (g_hideAfterSplash) { g_hideAfterSplash = FALSE; if (launcher_is_open()) launcher_hide(); }
        if (t - handoffT < 4.0) {
            g_splash = w; g_splashSeen = t;
            SetWindowPos(w, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
            SetLayeredWindowAttributes(g_cover, 0, 255, LWA_ALPHA);
            cover_under(w, &mi);
        } else { handoffW = NULL; splash_end(); }
        return;
    }
    if (!splash_init()) return;
    if (g_splashT0 < 0) { g_splashT0 = t; wcsncpy(g_splashDir, dir, MAX_PATH - 1); g_splashDir[MAX_PATH - 1] = 0; }
    g_splashSeen = t;
    /* A new loading window first goes UNDER the black while the zoom is set, then comes up already big,
       so you never see it small. */
    /* WinPlay's launch screen stays up and fades to black, the loading window is zoomed while it's black,
       then shown already big. (The zoom enlarges whatever is on screen, so it can only happen under black.) */
    if (w != g_splash) { g_splash = w; g_splashPhase = 0; g_fadeT0 = t; g_splashShowAt = -1; dbg_win("splash: new loading window", w); }
    BOOL reveal = FALSE;
    if (g_splashPhase == 0) { g_splashPhase = 1; reveal = TRUE; }     /* straight cut: zoom + show in the same instant */
    if (g_splashPhase == 2) {
        SetWindowPos(w, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        cover_under(w, &mi);
    }
    /* zoom so the splash fills the screen (Windows' magnifier works on the main screen) */
    if (cfg.consoleLoadingZoom && (mi.dwFlags & MONITORINFOF_PRIMARY) && g_splashPhase >= 1) {
        float sc = fminf((float)mw / ww, (float)mh / wh); if (sc > 4.0f) sc = 4.0f;
        if (sc > 1.05f) {
            float vw = mw / sc, vh = mh / sc;
            int ox = (int)(r.left - mi.rcMonitor.left - (vw - ww) / 2), oy = (int)(r.top - mi.rcMonitor.top - (vh - wh) / 2);
            if (ox < 0) ox = 0; if (oy < 0) oy = 0;
            if (ox > mw - (int)vw) ox = mw - (int)vw; if (oy > mh - (int)vh) oy = mh - (int)vh;
            g_magOn = pMagSetFS(sc, ox, oy);
        }
    }
    if (reveal) {
        g_splashPhase = 2;
        dbg("splash: reveal, zoom %d, cover %p", g_magOn, (void *)g_cover);
        if (g_hideAfterSplash) { g_hideAfterSplash = FALSE; if (launcher_is_open()) launcher_hide(); }
        BOOL a = SetWindowPos(w, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS); DWORD ea = GetLastError();
        cover_under(w, &mi);
        dbg("splash: game window topmost ok=%d err=%lu, cover visible %d, game above it %d", a, ea, IsWindowVisible(g_cover), above_cover(w));
        dbg_win("splash: cover now", g_cover);
        { HWND above = GetWindow(g_cover, GW_HWNDPREV); int k = 0; while (above && k < 6) { dbg_win("  above cover", above); above = GetWindow(above, GW_HWNDPREV); k++; } }
    }
}

/* plain black over the main screen while a game closes, so Steam or the desktop never flash before the library is back */
static double g_backCoverT = -1;
static BOOL g_windowGone;               /* the game's window closed while its process was still shutting down */
static BOOL g_underlay;                 /* the black cover is sitting right under the running game */
static void back_cover_show(void);
static HWND g_lastGameWin;              /* the running game's main window (watched for closing) */
static double g_quitCoverT = -1, g_coverLiftAt;        /* black went up because the game's window closed / minimised */
/* Windows tells us the very moment the game's window closes, hides or minimises (no polling delay):
   black goes up right then, before the desktop or Steam can be drawn. */
static void CALLBACK game_win_event(HWINEVENTHOOK hk, DWORD ev, HWND h, LONG obj, LONG child, DWORD thr, DWORD ms) {
    (void)hk; (void)thr; (void)ms;
    if (ev == EVENT_OBJECT_SHOW) return;
    if (ev == EVENT_SYSTEM_MINIMIZESTART && (g_ovOpen || launcher_is_open())) return;   /* we opened a menu over it */
    if (obj != OBJID_WINDOW || child != CHILDID_SELF || !h || h != g_lastGameWin || !g_resumeLauncher) return;
    back_cover_show();
    g_quitCoverT = now_s();
    (void)ev;
}
static BOOL CALLBACK min_win_cb(HWND h, LPARAM lp) {
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    if (pid == ((DWORD *)lp)[0] && IsWindowVisible(h) && IsIconic(h) && !GetWindow(h, GW_OWNER)) { ((DWORD *)lp)[1] = 1; return FALSE; }
    return TRUE;
}
/* older games (e.g. LEGO) minimize themselves whenever something else takes the screen: that's not quitting */
static BOOL game_minimized(void) {
    if (!g_gamePid) return FALSE;
    DWORD a[2] = { g_gamePid, 0 }; EnumWindows(min_win_cb, (LPARAM)a);
    return a[1] != 0;
}
static void watch_game_window(HWND w) {
    static HWINEVENTHOOK hk1; static HWINEVENTHOOK hk2;
    g_lastGameWin = w;
    if (!hk1) {
        hk1 = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE, NULL, game_win_event, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        hk2 = hk2 ? hk2 : SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZESTART, NULL, game_win_event, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    }
}
static void back_cover_show(void) {
    dbg("back cover: show (library open %d)", launcher_is_open());
    if (!cfg.consoleLoading || launcher_is_open() || !splash_init()) return;
    SetLayeredWindowAttributes(g_cover, 0, 255, LWA_ALPHA);
    MONITORINFO mi = { sizeof mi }; GetMonitorInfoW(MonitorFromPoint((POINT){ 0, 0 }, MONITOR_DEFAULTTOPRIMARY), &mi);
    SetWindowPos(g_cover, HWND_TOPMOST, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                 mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    g_backCoverT = now_s();
}
static void back_cover_hide(void) { if (g_backCoverT >= 0) dbg("back cover: hide (splash %d)", g_splashT0 >= 0); if (g_backCoverT >= 0 && g_splashT0 < 0 && g_cover) ShowWindow(g_cover, SW_HIDE); g_backCoverT = -1; g_underlay = FALSE; }

/* a game WinPlay couldn't follow (no window it could see): watch the screen instead, and come back when it's gone */
static double g_watchT0 = -1, g_watchGoneT = -1; static BOOL g_watchSeen;

static void track_game(double t) {
    if (g_launchIdx >= 0 && t - g_lastLaunchScan > 0.5) {
        g_lastLaunchScan = t;
        HostGame *g = library_get(g_launchIdx);
        if (g && g->installDir[0]) {
            /* keep the library up until the game's window is actually on screen */
            DWORD wpid = scan_find_window(g->installDir);
            DWORD ppid = wpid ? wpid : scan_find_running(g->installDir);
            if (!ppid) g_procSeenT = 0; else if (!g_procSeenT) g_procSeenT = t;
            if (wpid || (ppid && t - g_procSeenT > 40)) { if (start_tracking(wpid ? wpid : ppid, g->installDir, t)) g_procSeenT = 0; }
            else if (t - g_launchT0 > 20) {
                /* still no game window we can see (Xbox / Game Pass games run hidden inside Windows' app system):
                   step aside anyway so the game gets focus, and the controller, instead of sitting behind the library */
                g_launchIdx = -1; g_procSeenT = 0;
                if (launcher_is_open()) {
                    HWND h = (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(launcher_window()), SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
                    if (h) SetWindowPos(h, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
                    launcher_hide(); g_resumeLauncher = TRUE;
                    g_watchT0 = t; g_watchSeen = FALSE; g_watchGoneT = -1;
                }
            }
        } else if (t - g_launchT0 > 6) {
            /* can't watch this one (e.g. a web link): just get out of the way */
            g_launchIdx = -1;
            if (launcher_is_open()) launcher_hide();
        }
    }
    /* many games close their window first and take 5-15 s more to actually quit: once the game has been on screen
       and its window has been gone for a moment, treat that as "game closed" and bring the library back now */
    {
        static double lastWinCheck, noWinSince = -1; static BOOL hadWin;
        if (g_gameProc && g_resumeLauncher && g_gameDir[0] && t - lastWinCheck > 0.05) {
            lastWinCheck = t;
            HWND gw = scan_game_window(g_gameDir);
            RECT r; BOOL big = FALSE;
            if (gw && GetWindowRect(gw, &r)) { MONITORINFO mi = { sizeof mi }; GetMonitorInfoW(MonitorFromWindow(gw, MONITOR_DEFAULTTONEAREST), &mi);
                big = (r.right - r.left) >= (mi.rcMonitor.right - mi.rcMonitor.left) * 0.6; }
            if (big && !IsIconic(gw)) { watch_game_window(gw); DWORD wp = 0; GetWindowThreadProcessId(gw, &wp); retarget_tracking(wp); }
            /* black went up from a minimise and the game is still around a moment later: you meant to leave it */
            if (g_quitCoverT >= 0 && gw && t - g_quitCoverT > 1.5 && noWinSince < 0) {
                /* only if the game is really back in front of you (a game shutting down can leave a window behind) */
                DWORD fp = 0, gp = 0; HWND fgw = GetForegroundWindow(); if (fgw) GetWindowThreadProcessId(fgw, &fp); GetWindowThreadProcessId(gw, &gp);
                if (big && IsWindowVisible(gw) && !IsIconic(gw) && fp == gp) { dbg("back cover: game is back in front"); g_quitCoverT = -1; back_cover_hide(); }
            }
            if (big) {
                if (noWinSince >= 0) back_cover_hide();      /* it came back */
                hadWin = TRUE; noWinSince = -1;
                /* while you play, keep black right UNDER the game window: if the game closes, black is what's left
                   behind it (never the desktop or Steam). Taken away if you switch to something else or minimise. */
                if (g_splashT0 < 0 && cfg.consoleLoading && splash_init()) {
                    DWORD fpid = 0; HWND fg = GetForegroundWindow(); if (fg) GetWindowThreadProcessId(fg, &fpid);
                    DWORD gpid = 0; GetWindowThreadProcessId(gw, &gpid);
                    /* WinPlay's own menu over the game counts as "still playing": the black stays under the game */
                    BOOL front = (fpid == gpid || (fpid == GetCurrentProcessId() && (g_ovOpen || launcher_is_open()))) && !IsIconic(gw);
                    MONITORINFO mi = { sizeof mi }; GetMonitorInfoW(MonitorFromWindow(gw, MONITOR_DEFAULTTONEAREST), &mi);
                    if (front) {
                        if (!g_underlay) { SetLayeredWindowAttributes(g_cover, 0, 255, LWA_ALPHA); SetWindowPos(g_cover, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); }
                        HWND low = scan_game_low_window(g_gameDir); if (!low || !IsWindow(low)) low = gw;
                        cover_under(low, &mi);
                        g_underlay = TRUE;
                    } else if (g_underlay) { ShowWindow(g_cover, SW_HIDE); g_underlay = FALSE; }
                }
            }
            else if (hadWin && !gw && game_minimized()) {   /* minimized, still running: not closed */
                if (noWinSince >= 0) back_cover_hide();
                noWinSince = -1; g_quitCoverT = -1;
            }
            else if (hadWin && !gw) {
                if (noWinSince < 0) { noWinSince = t; if (g_splashT0 < 0) back_cover_show(); }   /* black at once: no desktop */
                else if (t - noWinSince > 1.2 && g_splashT0 < 0) {
                    hadWin = FALSE; noWinSince = -1;
                    back_cover_show();
                    CloseHandle(g_gameProc); g_gameProc = NULL; g_gamePid = 0;
                    g_gameGoneT = t - 2.6;        /* the usual "really gone?" check below finishes in a moment */
                    g_windowGone = TRUE;
                }
            } else { if (noWinSince >= 0) back_cover_hide(); noWinSince = -1; }
        }
        if (!g_gameProc) { hadWin = FALSE; noWinSince = -1; }
    }
    if (g_coverLiftAt > 0 && t >= g_coverLiftAt) { g_coverLiftAt = 0; back_cover_hide(); }
    if (g_backCoverT >= 0 && !g_underlay && g_splashT0 < 0 && t - g_backCoverT > 8 && g_cover) {
        ShowWindow(g_cover, SW_HIDE); g_backCoverT = -1; g_quitCoverT = -1;
    }
    if (g_gameProc && WaitForSingleObject(g_gameProc, 0) == WAIT_OBJECT_0) {
        CloseHandle(g_gameProc); g_gameProc = NULL; g_gameGoneT = t; g_gamePid = 0;
        if (g_resumeLauncher) back_cover_show();          /* hide whatever's behind while we check it really ended */
    }
    if (g_gameGoneT >= 0 && t - g_lastLaunchScan > 0.5) {
        g_lastLaunchScan = t;
        /* some games hand off to a second process; but if we're here because the window closed, only a new WINDOW counts
           (the old process is probably still saving / shutting down) */
        DWORD pid = g_windowGone ? scan_find_window(g_gameDir) : scan_find_running(g_gameDir);
        BOOL resume = g_resumeLauncher; double goneT = g_gameGoneT;
        if (pid && start_tracking(pid, g_gameDir, t)) { g_gameStartT = 0; g_resumeLauncher = resume; back_cover_hide(); g_windowGone = FALSE; }
        else if (pid) { g_gameGoneT = goneT; pid = 0; }          /* it had already ended too: carry on checking */
        if (!pid && t - g_gameGoneT > 3.0) {
            char playedId[96]; strcpy(playedId, g_gameId);      /* (cleared just below) */
            if (g_sessionStart >= 0) { { double secs = g_gameGoneT - g_sessionStart; int mins = (int)(secs / 60.0 + 0.5); if (mins < 1 && secs >= 10) mins = 1; library_add_playtime(g_gameId, mins); sess_end(g_gameId, mins); } g_sessionStart = -1; g_gameId[0] = 0; }
            g_gameGoneT = -1; g_gameDir[0] = 0; g_windowGone = FALSE;
            g_gameActive = foreground_is_game();
            dbg("game over: library back %d (loading cover up %d)", g_resumeLauncher, g_splashT0 >= 0);
            if (g_splashT0 >= 0) {                              /* quit from the game's own launcher: no leftover black... */
                g_splashKeepCover = g_resumeLauncher; splash_end(); g_splashKeepCover = FALSE;
                if (g_resumeLauncher) g_backCoverT = t;          /* ...but it only lifts once the library is on screen */
            }
            if (g_resumeLauncher) {
                /* come back on the game you just played, at the far left */
                if (playedId[0]) { library_resort(); for (int k = 0; k < library_count(); k++) { HostGame *hg = library_get(k); if (hg && !strcmp(hg->g.id, playedId)) { hg->g.lastPlayed = (long long)time(NULL); break; } } library_resort(); for (int k = 0; k < library_count(); k++) { HostGame *hg = library_get(k); if (hg && !strcmp(hg->g.id, playedId)) { launcher_focus_next(k); break; } } }
                g_resumeLauncher = FALSE; launcher_show(); g_coverLiftAt = t + 0.35;
            }   /* lift the black once the library has drawn */
            else back_cover_hide();
            g_lastGameWin = NULL; g_quitCoverT = -1;
            tray_update_tip();
        }
    }
    /* watching a game we couldn't track: once it's been in front and then gone for 2 s, the library comes back */
    if (g_watchT0 >= 0) {
        BOOL fg = foreground_is_game();
        if (fg) { g_watchSeen = TRUE; g_watchGoneT = -1; }
        else if (g_watchSeen) { if (g_watchGoneT < 0) g_watchGoneT = t; else if (t - g_watchGoneT > 2) {
            g_watchT0 = -1;
            if (g_resumeLauncher && !launcher_is_open()) { g_resumeLauncher = FALSE; launcher_show(); }
        } }
        if (g_watchT0 >= 0 && !g_watchSeen && t - g_watchT0 > 180) g_watchT0 = -1;     /* never saw it: give up */
        if (launcher_is_open()) g_watchT0 = -1;
    }
}

static BOOL launcher_in_front(void) {
    if (!launcher_is_open()) return FALSE;
    HWND h = (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(launcher_window()), SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
    return h && GetForegroundWindow() == h;
}
static void launcher_handle_act(int act);
static void launcher_tick(double t);
static void launcher_tick_pointer(double t) {   /* keep drawing the library while the controller drives the mouse */
    (void)t;
    if (g_launcherCloseReq) { g_launcherCloseReq = FALSE; launcher_hide(); g_resumeLauncher = FALSE; library_closed_by_user(); return; }
    LInput in; ZeroMemory(&in, sizeof in);
    in.guide = g_homeClicks > 0; g_homeClicks = 0;
    int act = launcher_frame(&in);
    if (act == LACT_EXIT_TO_DESKTOP) { launcher_hide(); g_resumeLauncher = FALSE; library_closed_by_user(); }
    else if (act != LACT_NONE) launcher_handle_act(act);
}
static void launcher_handle_act(int act) {
    switch (act) {
    case LACT_LAUNCHED: {
        HWND h = (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(launcher_window()), SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
        if (h) SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);   /* Steam & co. open behind us */
        break; }
    case LACT_SHOW_LAUNCHER: {
        /* step aside so the launcher (e.g. Steam) can be clicked; keep watching for the game */
        launcher_hide(); g_resumeLauncher = TRUE;
        toast(L"Launcher Is in Front", L"Mouse mode is on  \u2022  your game will open when it's ready", C_ACC2);
        break; }
    case LACT_QUICK_APP:   /* from the power menu: G-Helper on top of the library, controller as mouse */
        if (open_quick_app()) { g_quickFromLib = TRUE; g_lptr = TRUE; POINT p; GetCursorPos(&p); g_px = p.x; g_py = p.y; }
        break;
    case LACT_EXIT_TO_DESKTOP:
        launcher_hide(); g_resumeLauncher = FALSE; library_closed_by_user();
        toast(L"Desktop", g_mouseOn ? L"Mouse mode is on  \u2022  press Home for your games" : L"Press Home for your games", C_ACC2);
        break;
    case LACT_INSTALL:      /* Steam's install window opens: step aside, pointer on, Home brings the library back */
        launcher_hide(); g_resumeLauncher = FALSE;
        g_mouseOn = TRUE; tray_update_tip();
        toast(g_installEpic ? L"Installing with Epic" : L"Installing with Steam", g_installEpic ? L"Confirm in the Epic Games Launcher  \u2022  Home for your games" : L"Confirm in Steam's window  \u2022  Home for your games", C_ACC2);
        break;
    case LACT_RESUME: {     /* back into the running game */
        HWND gw = library_game_window(g_gameDir);
        launcher_hide();
        if (gw) { if (IsIconic(gw)) ShowWindow(gw, SW_RESTORE); bring_to_front(gw); }
        g_resumeLauncher = TRUE; g_gameActive = TRUE; g_lastGameCheck = 0;
        game_pointer_hide();
        tray_update_tip();
        break; }
    case LACT_STOP_GAME:    /* close it (nicely first, for real after 6 s); the library stays open */
        g_resumeLauncher = FALSE;
        if (g_gamePid) quit_game(g_gamePid);
        break;
    case LACT_CANCEL_LAUNCH: {
        g_launchIdx = -1; g_procSeenT = 0;
        HWND h = (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(launcher_window()), SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
        if (h) SetWindowPos(h, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        break; }
    default: break;
    }
}
static void launcher_tick(double t) {
    static double lastGenre; static unsigned lastGen;
    if (t - lastGenre > 3 && art_generation() != lastGen) { lastGenre = t; lastGen = art_generation(); library_refresh_genres(); }
    if (g_launcherCloseReq) { g_launcherCloseReq = FALSE; launcher_hide(); g_resumeLauncher = FALSE; library_closed_by_user(); return; }
    LInput in; ZeroMemory(&in, sizeof in);
    in.up = down(XINPUT_GAMEPAD_DPAD_UP); in.down = down(XINPUT_GAMEPAD_DPAD_DOWN);
    in.left = down(XINPUT_GAMEPAD_DPAD_LEFT); in.right = down(XINPUT_GAMEPAD_DPAD_RIGHT);
    in.a = down(XINPUT_GAMEPAD_A); in.b = down(XINPUT_GAMEPAD_B); in.x = down(XINPUT_GAMEPAD_X); in.y = down(XINPUT_GAMEPAD_Y);
    in.lb = down(XINPUT_GAMEPAD_LEFT_SHOULDER); in.rb = down(XINPUT_GAMEPAD_RIGHT_SHOULDER);
    {   /* View / Menu: a tap fires on release; pressing both together is the mouse-mode switch instead */
        static BOOL vDown, mDown, chord;
        BOOL v = down(XINPUT_GAMEPAD_BACK), m = down(XINPUT_GAMEPAD_START);
        if (v && m) chord = TRUE;
        if (g_suppress & XINPUT_GAMEPAD_BACK) chord = TRUE;        /* View was part of View + Y: not a tap */
        in.back = vDown && !v && !chord; in.start = mDown && !m && !chord;
        if (g_guideT0 >= 0 || now_s() - g_guideLastDown < 0.15) in.back = in.start = FALSE;
        if (!v && !m) chord = FALSE;
        vDown = v; mDown = m;
    }
    in.guide = g_homeClicks > 0; g_homeClicks = 0;      /* one-frame pulse per click */
    in.lx = g_xs.Gamepad.sThumbLX / 32767.f; in.ly = g_xs.Gamepad.sThumbLY / 32767.f;
    in.rx = g_xs.Gamepad.sThumbRX / 32767.f; in.ry = g_xs.Gamepad.sThumbRY / 32767.f;
    int act = launcher_frame(&in);
    if (g_openSupport) {
        g_openSupport = FALSE; launcher_hide(); g_resumeLauncher = FALSE;
        ShellExecuteW(NULL, L"open", L"https://ko-fi.com/holmwy", NULL, NULL, SW_SHOWNORMAL);
        toast(L"Thank You!", L"Opening ko-fi.com/holmwy in your browser", C_ACC2);
        return;
    }
    if (g_openAdvanced) {
        g_openAdvanced = FALSE; launcher_hide(); g_resumeLauncher = FALSE;
        ShellExecuteW(NULL, L"open", L"notepad.exe", g_iniPath, NULL, SW_SHOWNORMAL);
        toast(L"Advanced Settings", L"Save, then tray icon > Reload settings", C_ACC2);
        return;
    }
    if (g_openSignin) {
        g_openSignin = FALSE; launcher_hide(); g_resumeLauncher = FALSE;
        signin_open();
        return;
    }
    launcher_handle_act(act);
}


/* ------------------------------------------------------------------ */
/*  In-game quick menu: Home while a game is in front                  */
/* ------------------------------------------------------------------ */
enum { OV_RESUME, OV_VOLUME, OV_QUIT, OV_MOUSE, OV_PERF, OV_CONTROLLERS, OV_DESKTOP, OV_START, OV_LIBRARY, OV_QUICK, OV_N };
static struct {
    HWND wnd; Canvas cv; BOOL open; int sel, confirm, nItems, items[OV_N];
    DWORD pid; HWND gameWnd; wchar_t name[128]; double t0, sessionStart;
    float s; int W, H, X, Y; BOOL pausePending, pauseFailed; int nTiles, tileCol;
    DWORD *thumb; int thumbW, thumbH;            /* the game's cover, small (BGRA, straight alpha) */
    HFONT fTitle, fSub, fItem, fItemB, fHint, fTile, fBat;
} ov;
static double g_quitAt = -1; static DWORD g_quitPid, g_quitPid2;
/* ---- system volume (Core Audio: default speakers) ---- */
static const GUID PP_CLSID_MMDevEnum = { 0xBCDE0395, 0xE52F, 0x467C, { 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E } };
static const GUID PP_IID_IMMDevEnum  = { 0xA95664D2, 0x9614, 0x4F35, { 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6 } };
static const GUID PP_IID_IAudioEndpointVolume = { 0x5CDF2C82, 0x841E, 0x4546, { 0x97, 0x22, 0x0C, 0xF7, 0x40, 0x78, 0x22, 0x9A } };
static IAudioEndpointVolume *audio_vol(void) {
    static IAudioEndpointVolume *v; static double at = -10;
    if (v && now_s() - at < 5) return v;                  /* re-fetch now and then: the default device can change (TV / headphones) */
    if (v) { v->lpVtbl->Release(v); v = NULL; }
    at = now_s();
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IMMDeviceEnumerator *en = NULL; IMMDevice *dev = NULL;
    if (SUCCEEDED(CoCreateInstance(&PP_CLSID_MMDevEnum, NULL, CLSCTX_ALL, &PP_IID_IMMDevEnum, (void **)&en)) && en) {
        if (SUCCEEDED(en->lpVtbl->GetDefaultAudioEndpoint(en, eRender, eMultimedia, &dev)) && dev) {
            dev->lpVtbl->Activate(dev, &PP_IID_IAudioEndpointVolume, CLSCTX_ALL, NULL, (void **)&v);
            dev->lpVtbl->Release(dev);
        }
        en->lpVtbl->Release(en);
    }
    return v;
}
static int volume_get(BOOL *muted) {
    IAudioEndpointVolume *v = audio_vol(); float f = 0; BOOL m = FALSE;
    if (!v) { if (muted) *muted = FALSE; return -1; }
    v->lpVtbl->GetMasterVolumeLevelScalar(v, &f); v->lpVtbl->GetMute(v, &m);
    if (muted) *muted = m;
    return (int)(f * 100 + 0.5f);
}
static void volume_step(int delta) {
    IAudioEndpointVolume *v = audio_vol(); if (!v) return;
    float f = 0; v->lpVtbl->GetMasterVolumeLevelScalar(v, &f);
    int p = (int)(f * 100 + 0.5f) + delta; p = (p / 5) * 5; if (delta > 0 && p < 5) p = 5; if (p < 0) p = 0; if (p > 100) p = 100;
    v->lpVtbl->SetMute(v, FALSE, NULL);
    v->lpVtbl->SetMasterVolumeLevelScalar(v, p / 100.f, NULL);
}
static void volume_toggle_mute(void) { IAudioEndpointVolume *v = audio_vol(); if (!v) return; BOOL m = FALSE; v->lpVtbl->GetMute(v, &m); v->lpVtbl->SetMute(v, !m, NULL); }
static BOOL launcher_show(void);

static void ov_fonts(float s) {
    if (ov.fTitle) { DeleteObject(ov.fTitle); DeleteObject(ov.fSub); DeleteObject(ov.fItem); DeleteObject(ov.fItemB); DeleteObject(ov.fHint); DeleteObject(ov.fTile); DeleteObject(ov.fBat); }
    ov.fTile = mk_font((int)(15 * s), FW_SEMIBOLD, g_uiFace); ov.fBat = mk_font((int)(12 * s), FW_BOLD, g_uiFace);
    ov.fTitle = mk_font((int)(24 * s), FW_BOLD, g_uiFace); ov.fSub = mk_font((int)(15 * s), FW_NORMAL, g_uiFace);
    ov.fItem = mk_font((int)(19 * s), FW_NORMAL, g_uiFace); ov.fItemB = mk_font((int)(19 * s), FW_SEMIBOLD, g_uiFace);
    ov.fHint = mk_font((int)(13 * s), FW_NORMAL, g_uiFace);
}
static const wchar_t *ov_label(int it) {
    static wchar_t buf[96];
    switch (it) {
    case OV_RESUME: return L"Resume";
    case OV_VOLUME: return L"Volume";
    case OV_DESKTOP: return L"Desktop";
    case OV_START: return L"Start Menu";
    case OV_QUIT: return L"Quit Game";
    case OV_MOUSE: return L"Mouse Mode in This Game";
    case OV_PERF: return L"Performance Overlay";
    case OV_LIBRARY: return L"Library";
    case OV_CONTROLLERS: return L"Controllers";
    case OV_QUICK: swprintf(buf, 96, L"%ls", cfg.quickAppName); return buf;
    }
    return L"";
}
static int hint_item_ov(Canvas *cv, float x, float cy, int color, BOOL round, const wchar_t *btn, const wchar_t *label) {
    float olds = kb.s; HFONT oh = kb.fHint, ohb = kb.fHintB;
    kb.s = ov.s; kb.fHint = ov.fHint; kb.fHintB = ov.fHint;
    int w = hint_item(cv, x, cy, color, round, btn, label, FALSE);
    kb.s = olds; kb.fHint = oh; kb.fHintB = ohb;
    return w;
}
/* ---- quick menu drawing ----
   Header: the game's cover, name and how long you've played; time and battery on the right.
   Then big tiles (Resume, Library, Controllers / Desktop, Start Menu, Quit) and a few quick settings. */
unsigned char *stbi_load_from_memory(const unsigned char *buffer, int len, int *x, int *y, int *comp, int req_comp);
void stbi_image_free(void *retval_from_stbi_load);
static BOOL qm_in_poly(const float *pt, int n, float x, float y) {
    BOOL in = FALSE;
    for (int i = 0, j = n - 1; i < n; j = i++) {
        float xi = pt[i * 2], yi = pt[i * 2 + 1], xj = pt[j * 2], yj = pt[j * 2 + 1];
        if (((yi > y) != (yj > y)) && (x < (xj - xi) * (y - yi) / (yj - yi) + xi)) in = !in;
    }
    return in;
}
enum { QI_PLAY, QI_GRID, QI_PAD, QI_POWER, QI_DESKTOP, QI_WINDOWS, QI_SPEAKER, QI_CHART, QI_MOUSE, QI_BOLT };
/* gamepad: a plain rounded rectangle with a D-pad and two buttons cut out */
static int padi_hit(float u, float v) {
    const float x0 = 0.08f, x1 = 0.92f, y0 = 0.24f, y1 = 0.76f, r = 0.20f;
    if (u <= x0 || u >= x1 || v <= y0 || v >= y1) return 0;
    float qx = fmaxf(fmaxf(x0 + r - u, u - (x1 - r)), 0), qy = fmaxf(fmaxf(y0 + r - v, v - (y1 - r)), 0);
    if (qx * qx + qy * qy > r * r) return 0;
    float cx = 0.29f, cy = 0.50f, dx, dy;                                                   /* D-pad */
    if ((fabsf(u - cx) < 0.035f && fabsf(v - cy) < 0.12f) || (fabsf(v - cy) < 0.035f && fabsf(u - cx) < 0.12f)) return 0;
    dx = u - 0.65f; dy = v - 0.56f; if (dx * dx + dy * dy < 0.05f * 0.05f) return 0;       /* buttons */
    dx = u - 0.76f; dy = v - 0.44f; if (dx * dx + dy * dy < 0.05f * 0.05f) return 0;
    return 1;
}
static BOOL qm_icon_hit(int w, float u, float v) {
    float dx, dy, r;
    switch (w) {
    case QI_PLAY: { static const float t[] = { 0.28f,0.16f, 0.28f,0.84f, 0.84f,0.50f }; return qm_in_poly(t, 3, u, v); }
    case QI_GRID: {   /* three game covers side by side */
        if (v < 0.16f || v > 0.84f) return FALSE;
        for (int k = 0; k < 3; k++) { float x0 = 0.08f + k * 0.30f, x1 = x0 + 0.24f;
            if (u > x0 && u < x1) { float qx = fminf(u - x0, x1 - u), qy = fminf(v - 0.16f, 0.84f - v); return qx > 0.04f || qy > 0.04f || (0.04f - qx) * (0.04f - qx) + (0.04f - qy) * (0.04f - qy) < 0.0016f; } }
        return FALSE; }
    case QI_PAD: return padi_hit(u, v);
    case QI_POWER:
        if (fabsf(u - 0.5f) < 0.055f && v > 0.08f && v < 0.50f) return TRUE;
        dx = u - 0.5f; dy = v - 0.55f; r = sqrtf(dx * dx + dy * dy);
        if (r < 0.30f || r > 0.39f) return FALSE;
        return !(dy < 0 && fabsf(dx) < 0.20f);
    case QI_DESKTOP:
        if (u > 0.08f && u < 0.92f && v > 0.14f && v < 0.68f && !(u > 0.16f && u < 0.84f && v > 0.22f && v < 0.60f)) return TRUE;
        if (u > 0.44f && u < 0.56f && v >= 0.68f && v < 0.80f) return TRUE;
        return u > 0.28f && u < 0.72f && v >= 0.80f && v < 0.87f;
    case QI_WINDOWS: { BOOL a1 = (u > 0.14f && u < 0.47f) || (u > 0.53f && u < 0.86f), a2 = (v > 0.14f && v < 0.47f) || (v > 0.53f && v < 0.86f); return a1 && a2; }
    case QI_SPEAKER: {
        static const float t[] = { 0.12f,0.38f, 0.30f,0.38f, 0.52f,0.18f, 0.52f,0.82f, 0.30f,0.62f, 0.12f,0.62f };
        if (qm_in_poly(t, 6, u, v)) return TRUE;
        dx = u - 0.52f; dy = v - 0.5f; r = sqrtf(dx * dx + dy * dy);
        if (dx < 0.07f || fabsf(dy) > dx * 1.15f) return FALSE;
        return (r > 0.15f && r < 0.22f) || (r > 0.29f && r < 0.36f); }
    case QI_CHART: return v < 0.86f && ((u > 0.12f && u < 0.30f && v > 0.55f) || (u > 0.41f && u < 0.59f && v > 0.32f) || (u > 0.70f && u < 0.88f && v > 0.12f));
    case QI_MOUSE: { static const float t[] = { 0.28f,0.10f, 0.28f,0.80f, 0.45f,0.64f, 0.58f,0.90f, 0.69f,0.85f, 0.56f,0.59f, 0.78f,0.57f }; return qm_in_poly(t, 7, u, v); }
    case QI_BOLT: { static const float t[] = { 0.60f,0.06f, 0.20f,0.56f, 0.46f,0.56f, 0.38f,0.94f, 0.80f,0.42f, 0.54f,0.42f }; return qm_in_poly(t, 6, u, v); }
    }
    return FALSE;
}
static void qm_icon(Canvas *cv, int which, float x, float y, float sz, Col c) {
    int X0 = (int)floorf(x), Y0 = (int)floorf(y), N = (int)ceilf(sz) + 1;
    for (int j = Y0; j < Y0 + N; j++) for (int i = X0; i < X0 + N; i++) {
        if (i < 0 || j < 0 || i >= cv->w || j >= cv->h) continue;
        int hits = 0;
        for (int sy = 0; sy < 4; sy++) for (int sx = 0; sx < 4; sx++)
            hits += qm_icon_hit(which, (i + (sx + .5f) / 4 - x) / sz, (j + (sy + .5f) / 4 - y) / sz);
        if (hits) blend_px(cv->px + (size_t)j * cv->w + i, c, hits / 16.f);
    }
}
static int qm_icon_of(int it) {
    switch (it) {
    case OV_RESUME: return QI_PLAY; case OV_LIBRARY: return QI_GRID; case OV_CONTROLLERS: return QI_PAD; case OV_QUIT: return QI_POWER;
    case OV_DESKTOP: return QI_DESKTOP; case OV_START: return QI_WINDOWS; case OV_VOLUME: return QI_SPEAKER; case OV_PERF: return QI_CHART;
    case OV_MOUSE: return QI_MOUSE; case OV_QUICK: return QI_BOLT;
    }
    return QI_PLAY;
}
/* text in two colours: left of splitX in one, right of it in the other (the battery's percentage over its fill) */
static void draw_text_split(Canvas *cv, HFONT font, const wchar_t *s, RECT rc, UINT fmt, float splitX, Col left, Col right) {
    if (rc.left < 0) rc.left = 0; if (rc.top < 0) rc.top = 0;
    if (rc.right > cv->w) rc.right = cv->w; if (rc.bottom > cv->h) rc.bottom = cv->h;
    if (rc.right <= rc.left || rc.bottom <= rc.top) return;
    for (int j = rc.top; j < rc.bottom; j++) ZeroMemory(cv->mpx + (size_t)j * cv->w + rc.left, (size_t)(rc.right - rc.left) * 4);
    HFONT of = SelectObject(cv->mdc, font);
    SetBkMode(cv->mdc, TRANSPARENT); SetTextColor(cv->mdc, RGB(255, 255, 255));
    DrawTextW(cv->mdc, s, -1, &rc, fmt | DT_NOPREFIX);
    SelectObject(cv->mdc, of); GdiFlush();
    for (int j = rc.top; j < rc.bottom; j++) {
        DWORD *m = cv->mpx + (size_t)j * cv->w, *p = cv->px + (size_t)j * cv->w;
        for (int i = rc.left; i < rc.right; i++) {
            DWORD v = m[i]; if (!(v & 0xFFFFFF)) continue;
            blend_px(p + i, i + .5f < splitX ? left : right, (((v >> 16) & 255) + ((v >> 8) & 255) + (v & 255)) / 765.f);
        }
    }
}
/* the library's battery: white outline, the charge filled in (green charging, white plugged in, faint on battery,
   red when low), the percentage inside */
static void qm_battery(Canvas *cv, float x, float cy, float s, int pct, BOOL chg, BOOL plugged) {
    float bw = 44 * s, bh = 20 * s, by = cy - bh / 2, r = 5 * s, st = 1.6f * s, in = st + 1.6f * s;
    Col w = rgba(0xffffff, 1);
    stroke_rrect(cv, x, by, bw, bh, r, st, w, w);
    draw_rrect(cv, x + bw + 1 * s, by + bh * 0.32f, 3 * s, bh * 0.36f, 1 * s, 1, w, w);
    BOOL low = pct <= 15 && !chg && !plugged;
    Col fc = chg ? rgba(0x4FD46A, 1) : plugged ? w : low ? rgba(0xE5483D, 0.85f) : rgba(0xffffff, 0.30f);
    float fw = (bw - 2 * in) * pct / 100.f; if (fw < 3 * s) fw = 3 * s;
    float ir = r - in; if (ir < 1 * s) ir = 1 * s; if (ir > fw / 2) ir = fw / 2;
    draw_rrect(cv, x + in, by + in, fw, bh - 2 * in, ir, 1, fc, fc);
    wchar_t t[8]; swprintf(t, 8, L"%d%%", pct);
    RECT rc = { (LONG)x, (LONG)by, (LONG)(x + bw), (LONG)(by + bh) };
    draw_text_split(cv, ov.fBat, t, rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE, (chg || plugged) ? x + in + fw : -1, rgba(0x0B0C10, 1), w);
}
/* the game's cover, made small once per open */
static void qm_load_thumb(void) {
    free(ov.thumb); ov.thumb = NULL;
    int gi = -1; if (g_gameId[0]) for (int i = 0; i < library_count(); i++) if (!strcmp(library_get(i)->g.id, g_gameId)) { gi = i; break; }
    const char *pth = gi >= 0 ? art_path(gi, 0) : NULL; if (!pth) return;
    wchar_t wp[MAX_PATH]; MultiByteToWideChar(CP_UTF8, 0, pth, -1, wp, MAX_PATH);
    HANDLE f = CreateFileW(wp, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL); if (f == INVALID_HANDLE_VALUE) return;
    DWORD sz = GetFileSize(f, NULL), rd = 0; unsigned char *buf = sz && sz < 32 * 1024 * 1024 ? (unsigned char *)malloc(sz) : NULL;
    if (buf) ReadFile(f, buf, sz, &rd, NULL); CloseHandle(f);
    if (!buf || rd != sz) { free(buf); return; }
    int w, h, n; unsigned char *px = stbi_load_from_memory(buf, (int)sz, &w, &h, &n, 4); free(buf);
    if (!px) return;
    int tw = (int)(64 * ov.s), th = (int)(96 * ov.s);
    DWORD *out = (DWORD *)malloc((size_t)tw * th * 4);
    if (out) {
        float sc = fmaxf((float)tw / w, (float)th / h), ox = (w * sc - tw) / 2, oy = (h * sc - th) / 2;
        for (int j = 0; j < th; j++) for (int i = 0; i < tw; i++) {   /* box-sampled (sharp enough at this size) */
            float sx0 = (i + ox) / sc, sy0 = (j + oy) / sc, sx1 = (i + 1 + ox) / sc, sy1 = (j + 1 + oy) / sc;
            int x0 = (int)sx0, y0 = (int)sy0, x1 = (int)ceilf(sx1), y1 = (int)ceilf(sy1);
            if (x1 <= x0) x1 = x0 + 1; if (y1 <= y0) y1 = y0 + 1;
            unsigned r = 0, g2 = 0, b2 = 0, c = 0;
            for (int yy = y0; yy < y1 && yy < h; yy++) for (int xx = x0; xx < x1 && xx < w; xx++) { const unsigned char *q = px + ((size_t)yy * w + xx) * 4; r += q[0]; g2 += q[1]; b2 += q[2]; c++; }
            if (!c) c = 1;
            out[(size_t)j * tw + i] = 0xFF000000 | ((r / c) << 16) | ((g2 / c) << 8) | (b2 / c);
        }
        ov.thumb = out; ov.thumbW = tw; ov.thumbH = th;
    }
    stbi_image_free(px);
}
static void qm_draw_thumb(Canvas *cv, float x, float y) {
    float w = (float)ov.thumbW, h = (float)ov.thumbH, r = 8 * ov.s;
    for (int j = 0; j < ov.thumbH; j++) for (int i = 0; i < ov.thumbW; i++) {
        int X = (int)x + i, Y = (int)y + j; if (X < 0 || Y < 0 || X >= cv->w || Y >= cv->h) continue;
        float cov = clampf(0.5f - sd_rrect(i + .5f, j + .5f, w / 2, h / 2, w / 2, h / 2, r), 0, 1); if (cov <= 0) continue;
        DWORD c = ov.thumb[(size_t)j * ov.thumbW + i];
        blend_px(cv->px + (size_t)Y * cv->w + X, rgba((int)(c & 0xFFFFFF), 1), cov);
    }
}
static DWORD *ovBase; static int ovBaseW, ovBaseH; static float ovTilesY, ovRowsY;
static float qm_rowH(void) { return 52 * ov.s; }
static void ov_build_base(void) {   /* shadow, panel, header, section label, hints: drawn once per open (and once a minute for the clock) */
    Canvas *cv = &ov.cv; float s = ov.s;
    if (!canvas_init(cv, ov.W, ov.H)) return;
    float sh = 24 * s, px = sh, py = sh, pw = ov.W - 2 * sh, ph = ov.H - 2 * sh, pr = 24 * s;
    draw_rrect(cv, px, py + 8 * s, pw, ph, pr, sh, rgba(0, 0.6f), rgba(0, 0.6f));
    draw_rrect(cv, px, py, pw, ph, pr, 1, rgba(0x1B1E26, 0.98f), rgba(0x111318, 0.98f));
    stroke_rrect(cv, px, py, pw, ph, pr, 1, rgba(0xffffff, 0.14f), rgba(0xffffff, 0.03f));
    float P = 24 * s, x = px + P, y = py + P, w = pw - 2 * P;
    /* right: time + battery */
    {
        SYSTEMTIME st; GetLocalTime(&st); wchar_t clk[24]; int h12 = st.wHour % 12; if (!h12) h12 = 12;
        swprintf(clk, 24, L"%d:%02d %ls", h12, st.wMinute, st.wHour < 12 ? L"AM" : L"PM");
        float right = x + w, cy = y + 12 * s;
        SYSTEM_POWER_STATUS ps;
        if (GetSystemPowerStatus(&ps) && ps.BatteryFlag != 128 && ps.BatteryLifePercent != 255) {
            BOOL chg = (ps.BatteryFlag & 8) != 0, plugged = ps.ACLineStatus == 1 && !chg;
            right -= 48 * s; qm_battery(cv, right, cy, s, ps.BatteryLifePercent, chg, plugged); right -= 12 * s;
        }
        RECT rc = { (LONG)(right - 160 * s), (LONG)(cy - 12 * s), (LONG)right, (LONG)(cy + 12 * s) };
        draw_text(cv, ov.fItemB, clk, rc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE, rgba(C_TEXT, 1));
    }
    /* left: cover, name, time played */
    float tx = x;
    if (ov.thumb) { qm_draw_thumb(cv, x, y); stroke_rrect(cv, x, y, (float)ov.thumbW, (float)ov.thumbH, 8 * s, 1, rgba(0xffffff, 0.18f), rgba(0xffffff, 0.06f)); tx = x + ov.thumbW + 16 * s; }
    float nameTop = y + 30 * s;
    RECT r2 = { (LONG)tx, (LONG)nameTop, (LONG)(x + w), (LONG)(nameTop + 34 * s) };
    draw_text(cv, ov.fTitle, ov.name, r2, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS, rgba(0xffffff, 1));
    int mins = (int)((now_s() - ov.sessionStart) / 60);
    wchar_t sub[64]; if (mins >= 60) swprintf(sub, 64, L"Playing for %dh %dm", mins / 60, mins % 60); else swprintf(sub, 64, L"Playing for %d min", mins);
    RECT r3 = { (LONG)tx, (LONG)(nameTop + 36 * s), (LONG)(x + w), (LONG)(nameTop + 58 * s) };
    draw_text(cv, ov.fSub, sub, r3, DT_LEFT | DT_TOP | DT_SINGLELINE, rgba(C_SUB, 1));
    y += 96 * s + 18 * s;
    if (ov.pauseFailed) {   /* say so: the game still sees the controller (anti-cheat won't let it be paused) */
        RECT rn = { (LONG)x, (LONG)y, (LONG)(x + w), (LONG)(y + 20 * s) };
        draw_text(cv, ov.fHint, L"This game can't be paused (anti-cheat), so it still sees your controller", rn, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS, rgba(0xF2B84B, 1));
        y += 26 * s;
    }
    ovTilesY = y;
    float tileH = 92 * s, gap = 12 * s;
    y += 2 * tileH + gap + 22 * s;
    RECT rs = { (LONG)x, (LONG)y, (LONG)(x + w), (LONG)(y + 18 * s) };
    draw_text(cv, ov.fHint, L"QUICK SETTINGS", rs, DT_LEFT | DT_TOP | DT_SINGLELINE, rgba(C_SUB, 0.8f));
    ovRowsY = y + 24 * s;
    float hy = py + ph - 32 * s, hx = x;
    hx += hint_item_ov(cv, hx, hy, C_A, TRUE, L"A", L"Select") + 18 * s;
    hint_item_ov(cv, hx, hy, C_B, TRUE, L"B", L"Back to Game");
    size_t bytes = (size_t)ov.W * ov.H * 4;
    if (ovBaseW != ov.W || ovBaseH != ov.H) { free(ovBase); ovBase = (DWORD *)malloc(bytes); ovBaseW = ov.W; ovBaseH = ov.H; }
    if (ovBase) memcpy(ovBase, cv->px, bytes);
}
static void ov_present(void) {
    double a = clampf((float)((now_s() - ov.t0) / 0.18), 0, 1); a = 1 - (1 - a) * (1 - a) * (1 - a);   /* ease out */
    present(ov.wnd, &ov.cv, ov.X + (int)((1 - a) * 40 * ov.s), ov.Y, (BYTE)(a * 255));
}
static void qm_switch(Canvas *cv, float x, float cy, float s, BOOL on) {
    float w = 44 * s, h = 24 * s, y = cy - h / 2;
    if (on) draw_rrect(cv, x, y, w, h, h / 2, 1, rgba(C_ACC1, 1), rgba(C_ACC2, 1));
    else draw_rrect(cv, x, y, w, h, h / 2, 1, rgba(0x3A3F4C, 1), rgba(0x3A3F4C, 1));
    float k = h - 6 * s, kx = on ? x + w - 3 * s - k : x + 3 * s;
    draw_rrect(cv, kx, y + 3 * s, k, k, k / 2, 1, rgba(0xffffff, 1), rgba(0xffffff, 1));
}
static void ov_render(void) {   /* tiles and rows, on top of the cached base */
    Canvas *cv = &ov.cv; float s = ov.s;
    if (!ovBase || !cv->dc || cv->w != ov.W || cv->h != ov.H) { ov_build_base(); if (!ovBase) return; }
    memcpy(cv->px, ovBase, (size_t)ov.W * ov.H * 4);
    float sh = 24 * s, px = sh, pw = ov.W - 2 * sh, P = 24 * s;
    float x = px + P, w = pw - 2 * P;
    if (ov.confirm) {   /* quit: a confirmation over the tiles */
        float y = ovTilesY;
        wchar_t q[180]; swprintf(q, 180, L"Quit %ls?", ov.name);
        RECT rq = { (LONG)x, (LONG)y, (LONG)(x + w), (LONG)(y + 30 * s) };
        draw_text(cv, ov.fTitle, q, rq, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS, rgba(C_TEXT, 1));
        y += 36 * s;
        RECT rn = { (LONG)x, (LONG)y, (LONG)(x + w), (LONG)(y + 22 * s) };
        draw_text(cv, ov.fSub, L"Anything you haven't saved will be lost.", rn, DT_LEFT | DT_TOP | DT_SINGLELINE, rgba(C_SUB, 1));
        y += 40 * s;
        const wchar_t *opts[2] = { L"Quit Game", L"Cancel" };
        float bw = (w - 12 * s) / 2, bh = 56 * s;
        for (int i = 0; i < 2; i++) {
            float bx = x + i * (bw + 12 * s); BOOL on = ov.sel == i;
            draw_rrect(cv, bx, y, bw, bh, 14 * s, 1, rgba(i == 0 ? 0x5A2226 : 0x2A2E39, 1), rgba(i == 0 ? 0x4A1C20 : 0x23262F, 1));
            if (on) stroke_rrect(cv, bx, y, bw, bh, 14 * s, 2.4f * s, rgba(i == 0 ? 0xE5483D : C_ACC1, 1), rgba(i == 0 ? 0xC23A31 : C_ACC2, 1));
            RECT rb = { (LONG)bx, (LONG)y, (LONG)(bx + bw), (LONG)(y + bh) };
            draw_text(cv, ov.fItemB, opts[i], rb, DT_CENTER | DT_VCENTER | DT_SINGLELINE, rgba(0xffffff, on ? 1 : 0.8f));
        }
        ov_present(); return;
    }
    /* tiles: 3 across, 2 rows */
    float gap = 12 * s, tileW = (w - 2 * gap) / 3, tileH = 92 * s;
    for (int i = 0; i < ov.nTiles; i++) {
        int it = ov.items[i]; BOOL on = ov.sel == i, quit = it == OV_QUIT;
        float tx = x + (i % 3) * (tileW + gap), ty = ovTilesY + (i / 3) * (tileH + gap);
        Col t0 = on ? rgba(0x31354A, 1) : rgba(0x23262F, 1), t1 = on ? rgba(0x262A38, 1) : rgba(0x1C1F26, 1);
        draw_rrect(cv, tx, ty, tileW, tileH, 16 * s, 1, t0, t1);
        if (on) stroke_rrect(cv, tx, ty, tileW, tileH, 16 * s, 2.4f * s, rgba(quit ? 0xE5483D : C_ACC1, 1), rgba(quit ? 0xC23A31 : C_ACC2, 1));
        float isz = 30 * s;
        Col ic = quit ? rgba(0xF06A60, 1) : rgba(0xffffff, on ? 1 : 0.88f);
        qm_icon(cv, qm_icon_of(it), tx + tileW / 2 - isz / 2, ty + 16 * s, isz, ic);
        RECT rl = { (LONG)tx, (LONG)(ty + 56 * s), (LONG)(tx + tileW), (LONG)(ty + tileH - 8 * s) };
        draw_text(cv, ov.fTile, ov_label(it), rl, DT_CENTER | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS, rgba(0xffffff, on ? 1 : 0.85f));
    }
    /* quick settings rows */
    float y = ovRowsY, rowH = qm_rowH();
    for (int i = ov.nTiles; i < ov.nItems; i++) {
        int it = ov.items[i]; BOOL on = ov.sel == i;
        if (on) {
            draw_rrect(cv, x - 8 * s, y, w + 16 * s, rowH - 6 * s, 14 * s, 1, rgba(0x2A2E39, 1), rgba(0x23262F, 1));
            stroke_rrect(cv, x - 8 * s, y, w + 16 * s, rowH - 6 * s, 14 * s, 2.2f * s, rgba(C_ACC1, 1), rgba(C_ACC2, 1));
        }
        float cy = y + (rowH - 6 * s) / 2, isz = 22 * s;
        qm_icon(cv, qm_icon_of(it), x + 4 * s, cy - isz / 2, isz, rgba(0xffffff, on ? 1 : 0.8f));
        RECT ri = { (LONG)(x + 40 * s), (LONG)(cy - 14 * s), (LONG)(x + w - 12 * s), (LONG)(cy + 14 * s) };
        draw_text(cv, ov.fItem, ov_label(it), ri, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, on ? rgba(0xffffff, 1) : rgba(C_TEXT, 1));
        float right = x + w - 4 * s;
        if (it == OV_VOLUME) {   /* a slider: left / right change it, A mutes */
            BOOL muted; int v = volume_get(&muted); wchar_t vb[24];
            if (v < 0) swprintf(vb, 24, L"—"); else if (muted) swprintf(vb, 24, L"Muted"); else swprintf(vb, 24, L"%d%%", v);
            RECT rv = { (LONG)(right - 70 * s), (LONG)(cy - 14 * s), (LONG)right, (LONG)(cy + 14 * s) };
            draw_text(cv, ov.fItemB, vb, rv, DT_RIGHT | DT_VCENTER | DT_SINGLELINE, rgba(0xffffff, on ? 1 : 0.75f));
            float bw2 = 150 * s, bx = right - 78 * s - bw2, bh = 6 * s;
            draw_rrect(cv, bx, cy - bh / 2, bw2, bh, bh / 2, 1, rgba(0xffffff, 0.14f), rgba(0xffffff, 0.14f));
            if (v > 0 && !muted) {
                draw_rrect(cv, bx, cy - bh / 2, bw2 * v / 100.f, bh, bh / 2, 1, rgba(C_ACC1, 1), rgba(C_ACC2, 1));
                if (on) draw_rrect(cv, bx + bw2 * v / 100.f - 7 * s, cy - 7 * s, 14 * s, 14 * s, 7 * s, 1, rgba(0xffffff, 1), rgba(0xffffff, 1));
            }
        } else if (it == OV_PERF) qm_switch(cv, right - 44 * s, cy, s, perf_on());
        else if (it == OV_MOUSE) qm_switch(cv, right - 44 * s, cy, s, g_override);
        else {   /* opens something: a chevron */
            RECT rc = { (LONG)(right - 30 * s), (LONG)(cy - 14 * s), (LONG)right, (LONG)(cy + 14 * s) };
            draw_text(cv, ov.fItemB, L"›", rc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE, rgba(0xffffff, 0.7f));
        }
        y += rowH;
    }
    ov_present();
}
/* An old-style "exclusive" full-screen game is in front (Windows can't draw anything over it). Some of these
   (older LEGO games, for one) crash the moment anything else takes the screen, so WinPlay leaves them alone. */
static BOOL exclusive_fullscreen_in_front(void) {
    QUERY_USER_NOTIFICATION_STATE q;
    return SHQueryUserNotificationState(&q) == S_OK && q == QUNS_RUNNING_D3D_FULL_SCREEN;
}
static void ov_show(void) {
    if (exclusive_fullscreen_in_front()) {
        /* no menu (taking the screen would close the game): a double buzz says "heard you, not here" */
        dbg("home: exclusive full-screen game in front, quick menu skipped");
        haptic(HAP_PRESS); Sleep(90); haptic(HAP_PRESS);
        return;
    }
    HWND fg = GetForegroundWindow();
    if (!fg || fg == ov.wnd) return;
    /* the loading screen is zoomed (Windows' magnifier enlarges everything, the menu too): back to normal first */
    if (g_magOn && pMagSetFS) { pMagSetFS(1.0f, 0, 0); g_magOn = FALSE; dbg("quick menu over the loading screen: zoom off"); }
    ov.gameWnd = fg; GetWindowThreadProcessId(fg, &ov.pid);
    if (g_gamePid && ov.pid != g_gamePid) { /* the game we launched is still the one we care about */ }
    GetWindowTextW(fg, ov.name, 128);
    if (g_gameId[0]) { for (int i = 0; i < library_count(); i++) if (!strcmp(library_get(i)->g.id, g_gameId)) { MultiByteToWideChar(CP_UTF8, 0, library_get(i)->g.name, -1, ov.name, 128); break; } }
    if (!ov.name[0]) wcscpy(ov.name, L"Your Game");
    ov.sessionStart = g_sessionStart >= 0 ? g_sessionStart : (g_gameStartT > 0 ? g_gameStartT : now_s());
    ov.nItems = 0;   /* tiles first (3 across), then the quick-settings rows */
    ov.items[ov.nItems++] = OV_RESUME; ov.items[ov.nItems++] = OV_LIBRARY; ov.items[ov.nItems++] = OV_CONTROLLERS;
    ov.items[ov.nItems++] = OV_DESKTOP; ov.items[ov.nItems++] = OV_START; ov.items[ov.nItems++] = OV_QUIT;
    ov.nTiles = ov.nItems;
    ov.items[ov.nItems++] = OV_VOLUME; ov.items[ov.nItems++] = OV_PERF; ov.items[ov.nItems++] = OV_MOUSE;
    if (plat_quick_app_name()) ov.items[ov.nItems++] = OV_QUICK;
    ov.sel = 0; ov.confirm = 0; ov.tileCol = 0; ov.pauseFailed = FALSE;
    HMONITOR mon = MonitorFromWindow(fg, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = { sizeof mi }; GetMonitorInfoW(mon, &mi);
    float s = ui_scale(mon);
    if (s != ov.s || !ov.fTitle) { ov.s = s; ov_fonts(s); }
    qm_load_thumb();
    ov.W = (int)(540 * s);
    /* shadow + padding, header, tiles, label, rows, hints (+ room for the "can't be paused" line) */
    ov.H = (int)((24 + 24 + 96 + 18 + 26 + 2 * 92 + 12 + 22 + 24 + (ov.nItems - ov.nTiles) * 52 + 6 + 44 + 24) * s);
    if (ov.H > (mi.rcMonitor.bottom - mi.rcMonitor.top) - (int)(40 * s)) ov.H = (mi.rcMonitor.bottom - mi.rcMonitor.top) - (int)(40 * s);
    ov.X = mi.rcMonitor.right - ov.W - (int)(8 * s); ov.Y = mi.rcMonitor.top + ((mi.rcMonitor.bottom - mi.rcMonitor.top) - ov.H) / 2;
    ov.t0 = now_s() + 1; ov.open = TRUE; g_ovOpen = TRUE; g_homeClicks = 0;
    release_all_mouse(); cursor_restore();
    /* Draw the menu first, fully see-through, THEN show the window. A hidden layered window keeps its last
       picture, so showing it first flashed the previous menu for a frame before the slide-in started. */
    ov_build_base(); ov_render();                     /* t0 in the future = alpha 0 */
    SetWindowPos(ov.wnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_SHOWWINDOW | SWP_NOACTIVATE);
    ov.t0 = now_s(); ov_present();
    bring_to_front(ov.wnd);                           /* most games pause / ignore the controller while they're not in front */
    ov.pausePending = TRUE;                           /* ...and the ones that don't are frozen once the menu is in */
    haptic(HAP_SOFT);
}
/* ---- the game is paused (its process frozen) while WinPlay's menus are over it ----
   Games keep reading the controller even when they're not in front, so moving through the quick menu also moved
   you in the game. Freezing the game while a menu is up is what consoles do; it picks up exactly where it was. */
static DWORD g_pausedPid;
typedef LONG (NTAPI *PFN_NtProc)(HANDLE);
/* the safety net: if WinPlay ever stops answering while it has a game frozen, the game is unfrozen after 2 s
   (whatever WinPlay was stuck on is then free to finish), so you're never left with a frozen game and menu */
static volatile LONG64 g_heartbeat;
static DWORD WINAPI pause_watchdog(LPVOID u) {
    (void)u;
    for (;;) {
        Sleep(500);
        LONG64 hb = InterlockedCompareExchange64(&g_heartbeat, 0, 0);
        if (!hb || (LONG64)GetTickCount64() - hb < 2000) continue;
        DWORD pid = g_pausedPid;
        if (pid) {
            HANDLE ph = OpenProcess(PROCESS_SUSPEND_RESUME, FALSE, pid);
            PFN_NtProc resume = (PFN_NtProc)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtResumeProcess");
            if (ph) { if (resume) resume(ph); CloseHandle(ph); }
            if (g_pausedPid == pid) g_pausedPid = 0;
            dbg("watchdog: WinPlay was stuck for 2 s with the game frozen: game unfrozen");
        }
        if (g_magOn && pMagSetFS) {        /* never leave the screen zoomed in */
            pMagSetFS(1.0f, 0, 0); g_magOn = FALSE;
            dbg("watchdog: WinPlay was stuck for 2 s with the screen zoomed: zoom off");
        }
    }
    return 0;
}
static BOOL game_pause(DWORD pid) {   /* FALSE: the game couldn't be paused (anti-cheat protects it) */

    if (!cfg.pauseBehindMenus || g_pausedPid || !pid || pid == GetCurrentProcessId()) return TRUE;
    wchar_t exe[MAX_PATH] = L""; HANDLE ph = OpenProcess(PROCESS_SUSPEND_RESUME | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!ph) { dbg("pause: can't open pid %lu (error %lu)", pid, GetLastError()); return FALSE; }
    DWORD n = MAX_PATH; QueryFullProcessImageNameW(ph, 0, exe, &n);
    const wchar_t *b = wcsrchr(exe, L'\\'); b = b ? b + 1 : exe;
    if (!_wcsicmp(b, L"explorer.exe") || !_wcsicmp(b, L"steam.exe") || !_wcsicmp(b, L"steamwebhelper.exe")) { CloseHandle(ph); return TRUE; }
    static PFN_NtProc suspend; if (!suspend) suspend = (PFN_NtProc)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtSuspendProcess");
    LONG st = suspend ? suspend(ph) : -1;
    if (st == 0) g_pausedPid = pid; else dbg("pause: %ls refused (status %lx)", b, (unsigned long)st);
    CloseHandle(ph);
    return st == 0;
}
static void game_unpause(void) {
    if (!g_pausedPid) return;
    HANDLE ph = OpenProcess(PROCESS_SUSPEND_RESUME, FALSE, g_pausedPid);
    static PFN_NtProc resume; if (!resume) resume = (PFN_NtProc)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtResumeProcess");
    if (ph) { if (resume) resume(ph); CloseHandle(ph); }
    g_pausedPid = 0;
}
static DWORD g_mainThread;
/* WinPlay itself crashed: put the game back the way it was, and write down where it happened (module + offset,
   the thread, and the return addresses found on the stack) so it can be traced to the exact function */
static void crash_where(DWORD_PTR a, char *out, size_t cap) {
    HMODULE m = NULL; wchar_t mn[MAX_PATH] = L"?";
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)a, &m) && m) {
        GetModuleFileNameW(m, mn, MAX_PATH);
        const wchar_t *b = wcsrchr(mn, L'\\'); snprintf(out, cap, "%ls+0x%llx", b ? b + 1 : mn, (unsigned long long)(a - (DWORD_PTR)m));
    } else snprintf(out, cap, "0x%llx", (unsigned long long)a);
}
static LONG WINAPI crash_unpause(EXCEPTION_POINTERS *e) {
    game_unpause(); g_gameHide = FALSE; cursor_restore();
    static volatile LONG once; if (InterlockedExchange(&once, 1)) return EXCEPTION_CONTINUE_SEARCH;
    if (e && e->ExceptionRecord) {
        char at[200]; crash_where((DWORD_PTR)e->ExceptionRecord->ExceptionAddress, at, sizeof at);
        dbg("CRASH: code %08lx at %s (thread %lu%ls)", (unsigned long)e->ExceptionRecord->ExceptionCode, at, GetCurrentThreadId(),
            GetCurrentThreadId() == g_mainThread ? L", main" : L"");
        if (e->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && e->ExceptionRecord->NumberParameters >= 2)
            dbg("CRASH: %s address 0x%llx", e->ExceptionRecord->ExceptionInformation[0] ? "writing" : "reading", (unsigned long long)e->ExceptionRecord->ExceptionInformation[1]);
        if (e->ContextRecord) {
            HMODULE me = GetModuleHandleW(NULL), sdl = GetModuleHandleW(L"SDL3.dll");
            MODULEINFO mi1 = { 0 }, mi2 = { 0 };
            GetModuleInformation(GetCurrentProcess(), me, &mi1, sizeof mi1);
            if (sdl) GetModuleInformation(GetCurrentProcess(), sdl, &mi2, sizeof mi2);
            DWORD_PTR *sp = (DWORD_PTR *)e->ContextRecord->Rsp; char line[600]; int n = 0, found = 0;
            for (int i = 0; i < 2048 && found < 14; i++) {
                DWORD_PTR v; if (IsBadReadPtr(sp + i, sizeof v)) break; v = sp[i];
                BOOL inMe = v >= (DWORD_PTR)mi1.lpBaseOfDll && v < (DWORD_PTR)mi1.lpBaseOfDll + mi1.SizeOfImage;
                BOOL inSdl = mi2.lpBaseOfDll && v >= (DWORD_PTR)mi2.lpBaseOfDll && v < (DWORD_PTR)mi2.lpBaseOfDll + mi2.SizeOfImage;
                if (!inMe && !inSdl) continue;
                n += snprintf(line + n, sizeof line - n, " %s+%llx", inMe ? "W" : "S", (unsigned long long)(v - (DWORD_PTR)(inMe ? mi1.lpBaseOfDll : mi2.lpBaseOfDll)));
                found++; if (n > (int)sizeof line - 40) break;
            }
            dbg("CRASH: stack:%s", line);
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
static void ov_hide(BOOL backToGame) {
    if (!ov.open) return;
    ov.open = FALSE; g_ovOpen = FALSE; ov.pausePending = FALSE;
    if (ov.cv.dc) present(ov.wnd, &ov.cv, ov.X, ov.Y, 0);   /* leave nothing visible behind for next time */
    ShowWindow(ov.wnd, SW_HIDE); canvas_free(&ov.cv);
    game_unpause();
    g_suppress |= g_btn;
    if (backToGame && ov.gameWnd && IsWindow(ov.gameWnd)) { if (IsIconic(ov.gameWnd)) ShowWindow(ov.gameWnd, SW_RESTORE); bring_to_front(ov.gameWnd); }
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}
static BOOL CALLBACK close_wnd_cb(HWND h, LPARAM lp) {
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    if (pid == (DWORD)lp && IsWindowVisible(h) && !GetWindow(h, GW_OWNER)) PostMessageW(h, WM_CLOSE, 0, 0);
    return TRUE;
}
static void quit_game(DWORD pid) {
    game_unpause();
    EnumWindows(close_wnd_cb, (LPARAM)pid);           /* ask nicely first, like clicking the X */
    g_quitPid = pid; g_quitPid2 = 0; g_quitAt = now_s() + 6;   /* if it's still running in 6 s, close it for real */
    toast(L"Closing Your Game", NULL, C_ACC2);
}
static BOOL pid_is_windows_part(DWORD pid) {
    if (!pid || pid == GetCurrentProcessId()) return TRUE;
    wchar_t exe[MAX_PATH] = L""; HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!ph) return FALSE;
    DWORD n = MAX_PATH; QueryFullProcessImageNameW(ph, 0, exe, &n); CloseHandle(ph);
    const wchar_t *b = wcsrchr(exe, L'\\'); b = b ? b + 1 : exe;
    static const wchar_t *keep[] = { L"explorer.exe", L"dwm.exe", L"csrss.exe", L"winlogon.exe", L"LogonUI.exe", L"svchost.exe", L"steam.exe",
        L"steamwebhelper.exe", L"ShellExperienceHost.exe", L"StartMenuExperienceHost.exe", L"SearchHost.exe", L"TextInputHost.exe", L"ApplicationFrameHost.exe" };
    for (size_t i = 0; i < sizeof keep / sizeof *keep; i++) if (!_wcsicmp(b, keep[i])) return TRUE;
    return FALSE;
}
/* Quit Game from the quick menu: the program whose full-screen window you were playing in (it may not be the
   one WinPlay started: a game's launcher often starts the real game), and the one WinPlay started too */
static void quit_front_game(void) {
    DWORD front = pid_is_windows_part(ov.pid) ? 0 : ov.pid, started = g_gamePid;
    if (!front) front = started;
    if (!front) return;
    quit_game(front);
    if (started && started != front) { EnumWindows(close_wnd_cb, (LPARAM)started); g_quitPid2 = started; }
    dbg("quit game: front pid %lu, started pid %lu", front, started);
}
/* the frozen-game escape hatch: end the game (or whatever's in front) right away, no questions */
static void force_close(void) {
    DWORD pid = 0;
    if (ov.open) pid = !pid_is_windows_part(ov.pid) ? ov.pid : g_gamePid;
    else { HWND fg = GetForegroundWindow(); if (fg) GetWindowThreadProcessId(fg, &pid); }
    if ((!pid || pid == GetCurrentProcessId()) && g_gamePid) pid = g_gamePid;     /* library / menu in front: the game */
    if (ov.open) ov_hide(FALSE);
    if (!pid || pid == GetCurrentProcessId()) { toast(L"Nothing to Close", NULL, 0x6b7080); return; }
    wchar_t exe[MAX_PATH] = L"", *base = exe;
    HANDLE ph = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (ph) { DWORD n = MAX_PATH; QueryFullProcessImageNameW(ph, 0, exe, &n); wchar_t *b = wcsrchr(exe, L'\\'); if (b) base = b + 1; }
    static const wchar_t *keep[] = { L"explorer.exe", L"dwm.exe", L"csrss.exe", L"winlogon.exe", L"LogonUI.exe", L"svchost.exe",
                                     L"ShellExperienceHost.exe", L"StartMenuExperienceHost.exe", L"SearchHost.exe", L"TextInputHost.exe" };
    for (size_t i = 0; i < sizeof keep / sizeof *keep; i++) if (!_wcsicmp(base, keep[i])) { if (ph) CloseHandle(ph); toast(L"Can't Force Close That", L"It's part of Windows", 0x6b7080); return; }
    if (g_pausedPid == pid) g_pausedPid = 0;
    BOOL ok = ph && TerminateProcess(ph, 1);
    if (ph) CloseHandle(ph);
    /* a game WinPlay started: its other programs (launcher, helper) from the same folder go too */
    if (ok && g_gamePid && pid == g_gamePid && g_gameDir[0]) {
        for (int k = 0; k < 8; k++) { DWORD o = library_find_running(g_gameDir); if (!o) break;
            HANDLE oh = OpenProcess(PROCESS_TERMINATE, FALSE, o); if (!oh) break; TerminateProcess(oh, 1); CloseHandle(oh); }
    }
    haptic(HAP_LAUNCH);
    wchar_t msg[96]; swprintf(msg, 96, L"%ls", base[0] ? base : L"the app");
    toast(ok ? L"Force Closed" : L"Couldn't Force Close", msg, ok ? 0xE5483D : 0x6b7080);
}
static void quit_check(double t) {
    if (g_quitAt < 0 || t < g_quitAt) return;
    g_quitAt = -1;
    DWORD q[2] = { g_quitPid, g_quitPid2 }; g_quitPid2 = 0;
    for (int i = 0; i < 2; i++) { if (!q[i]) continue;
        HANDLE ph = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, q[i]);
        if (ph) { if (WaitForSingleObject(ph, 0) == WAIT_TIMEOUT) TerminateProcess(ph, 0); CloseHandle(ph); } }
}
static void ov_tick(double t) {
    static int lastSel = -1, lastConfirm = -1, lastMin = -1; static BOOL lastOv;
    float x, y, m; stick(g_xs.Gamepad.sThumbLX, g_xs.Gamepad.sThumbLY, 0.25f, &x, &y, &m);
    int sd = stick_dir4(x, y, m);
    int d = down(XINPUT_GAMEPAD_DPAD_UP) ? 1 : down(XINPUT_GAMEPAD_DPAD_DOWN) ? 2 : down(XINPUT_GAMEPAD_DPAD_LEFT) ? 3 : down(XINPUT_GAMEPAD_DPAD_RIGHT) ? 4 : 0;
    if (!d) d = sd;
    BOOL onVol = !ov.confirm && ov.items[ov.sel] == OV_VOLUME;
    if (onVol && (d == 3 || d == 4)) d = 0;                     /* left / right on Volume change it (below) */
    if (repeat_fire(&rpDpad, d, t, 0.32, 0.11)) {
        int before = ov.sel;
        if (ov.confirm) { if (d == 3 || d == 1) ov.sel = 0; else ov.sel = 1; }
        else if (ov.sel < ov.nTiles) {                          /* the tiles: 3 across */
            int col = ov.sel % 3, row = ov.sel / 3;
            if (d == 1 && row > 0) ov.sel -= 3;
            else if (d == 2) { if (ov.sel + 3 < ov.nTiles) ov.sel += 3; else if (ov.nItems > ov.nTiles) { ov.tileCol = col; ov.sel = ov.nTiles; } }
            else if (d == 3 && col > 0) ov.sel--;
            else if (d == 4 && col < 2 && ov.sel + 1 < ov.nTiles) ov.sel++;
        } else {                                                /* the quick settings rows */
            if (d == 1) ov.sel = ov.sel == ov.nTiles ? (ov.nTiles > 3 ? 3 : 0) + ov.tileCol : ov.sel - 1;
            else if (d == 2 && ov.sel + 1 < ov.nItems) ov.sel++;
        }
        if (ov.sel != before) haptic(HAP_TICK);
    }
    static BOOL volDirty;
    if (onVol) {
        int h = down(XINPUT_GAMEPAD_DPAD_LEFT) ? -1 : down(XINPUT_GAMEPAD_DPAD_RIGHT) ? 1 : (sd == 3 ? -1 : sd == 4 ? 1 : 0);
        static Repeat rpVol;
        if (repeat_fire(&rpVol, h ? (h < 0 ? 3 : 4) : 0, t, 0.30, 0.07)) { volume_step(h * 5); haptic(HAP_TICK); volDirty = TRUE; }
    }
    if (g_homeClicks || pressed(XINPUT_GAMEPAD_B)) {
        g_homeClicks = 0;
        if (ov.confirm) { ov.confirm = 0; ov.sel = 1; } else { ov_hide(TRUE); return; }
    }
    if (pressed(XINPUT_GAMEPAD_A)) {
        haptic(HAP_PRESS);
        if (ov.confirm) {
            if (ov.sel == 0) { ov_hide(FALSE); quit_front_game(); return; }
            ov.confirm = 0; ov.sel = 1;
        } else switch (ov.items[ov.sel]) {
        case OV_RESUME: ov_hide(TRUE); return;
        case OV_VOLUME: volume_toggle_mute(); volDirty = TRUE; break;
        case OV_DESKTOP: {   /* minimise the game (it keeps running) and hand you the mouse */
            HWND gw = ov.gameWnd; ov_hide(FALSE);
            if (gw && IsWindow(gw)) ShowWindowAsync(gw, SW_MINIMIZE);
            g_mouseOn = TRUE; g_gameActive = FALSE; g_override = FALSE; g_lastGameCheck = 0; tray_update_tip();
            toast(L"Desktop", L"Your game is still running  \u2022  click it in the taskbar to go back", C_ACC2);
            return; }
        case OV_START:       /* the Start menu answers the controller itself */
            ov_hide(FALSE); g_suppress |= g_btn; tap_vk(VK_LWIN); return;
        case OV_QUIT: ov.confirm = 1; ov.sel = 1; break;               /* default to Cancel, so a double-tap can't quit */
        case OV_MOUSE: g_override = !g_override; g_mouseOn = TRUE; tray_update_tip(); break;
        case OV_PERF: perf_toggle(); break;
        case OV_LIBRARY: ov_hide(FALSE); launcher_show(); return;
        case OV_CONTROLLERS: ov_hide(FALSE); if (launcher_show()) launcher_open_controllers(TRUE); return;
        case OV_QUICK: ov_hide(FALSE); g_suppress |= g_btn; open_quick_app(); return;
        }
    }
    SYSTEMTIME st; GetLocalTime(&st);
    if (!ov.open) return;
    if (st.wMinute != lastMin) { lastMin = st.wMinute; ov_build_base(); volDirty = TRUE; }
    if (ov.sel != lastSel || ov.confirm != lastConfirm || g_override != lastOv || volDirty) {
        lastSel = ov.sel; lastConfirm = ov.confirm; lastOv = g_override; volDirty = FALSE;
        ov_render();
    } else if (t - ov.t0 < 0.22) ov_present();            /* slide / fade in: just move the finished picture */
    if (ov.pausePending && t - ov.t0 >= 0.2) {            /* freezing mid-slide caught some games mid-redraw */
        ov.pausePending = FALSE;
        if (!game_pause(!pid_is_windows_part(ov.pid) ? ov.pid : g_gamePid)) {   /* tell you, and make room for the note */
            ov.pauseFailed = TRUE; ov.H += (int)(26 * ov.s);
            ov.Y = ov.Y - (int)(13 * ov.s); ov_build_base(); ov_render();
        }
    }
}

/* is the game in front one the player set "Mouse mode in this game" for? */
static BOOL game_wants_mouse(void) {
    HWND fg = GetForegroundWindow(); DWORD pid = 0; if (!fg) return FALSE;
    GetWindowThreadProcessId(fg, &pid);
    HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid); if (!ph) return FALSE;
    wchar_t path[MAX_PATH]; DWORD n = MAX_PATH; BOOL ok = QueryFullProcessImageNameW(ph, 0, path, &n); CloseHandle(ph);
    if (!ok) return FALSE;
    for (wchar_t *c = path; *c; c++) *c = towlower(*c);
    for (int i = 0; i < library_count(); i++) {
        HostGame *g = library_get(i);
        if ((g->g.flags & GF_MOUSE) && g->installDir[0] && !wcsncmp(path, g->installDir, wcslen(g->installDir))) return TRUE;
    }
    return FALSE;
}


/* ------------------------------------------------------------------ */
/*  Performance overlay (top-left): FPS, CPU / GPU use and temperature, */
/*  VRAM, RAM, battery. Off = nothing loaded, no thread, no window.    */
/* ------------------------------------------------------------------ */
/* FPS: Windows' own DirectX event stream (the same source PresentMon / Xbox Game Bar use) counts each frame a game
   shows. That needs WinPlay to run as administrator; without it FPS shows "--". */
static const GUID DXGI_PROVIDER = { 0xCA11C036, 0x0102, 0x4A2D, { 0xA6, 0xAD, 0xF0, 0x3C, 0xFE, 0xD5, 0xD3, 0xC9 } };
static const GUID D3D9_PROVIDER = { 0x783ACA0A, 0x790E, 0x4D7F, { 0x84, 0x51, 0xAA, 0x85, 0x05, 0x11, 0xC6, 0xB9 } };
/* the graphics driver's own events: also see Vulkan and OpenGL games, which never go through DirectX's */
static const GUID DXGKRNL_PROVIDER = { 0x802EC45A, 0x1E99, 0x4B83, { 0x99, 0x20, 0x87, 0xC9, 0x82, 0x77, 0xBA, 0x9D } };
#define PERF_SESSION L"WinPlay FPS"
typedef struct { volatile LONG pid, count, idle, kcount[3]; } PresentSlot;   /* count: DirectX; kcount: driver (3 kinds) */
static PresentSlot g_presents[32];
/* frame times (ms) of the game being measured, newest at g_ftHead-1 */
#define FT_N 256
static float g_ft[FT_N]; static volatile LONG g_ftHead, g_ftPid;
#define FH_N 120     /* FPS history for the line graph: one point every 0.25 s = the last 30 s */
static float g_fh[FH_N]; static int g_fhHead; static double g_fhT; static LONGLONG g_ftLast; static double g_qpcMs;
static TRACEHANDLE g_etwSession, g_etwTrace = (TRACEHANDLE)INVALID_HANDLE_VALUE;
static HANDLE g_etwThread; static BOOL g_fpsOk;
static void WINAPI etw_event(PEVENT_RECORD ev) {
    USHORT id = ev->EventHeader.EventDescriptor.Id;
    if (IsEqualGUID(&ev->EventHeader.ProviderId, &DXGKRNL_PROVIDER)) {
        /* Present_Info 184, PresentHistory_Start 171, PresentHistoryDetailed_Start 215: one of them fires per
           frame depending on how the game presents; counted apart and the busiest one used (never added up) */
        int k = id == 184 ? 0 : id == 171 ? 1 : id == 215 ? 2 : -1; if (k < 0) return;
        LONG pid = (LONG)ev->EventHeader.ProcessId; if (pid <= 4) return;
        for (int i = 0; i < 32; i++) {
            if (g_presents[i].pid == pid) { InterlockedIncrement(&g_presents[i].kcount[k]); return; }
            if (g_presents[i].pid == 0) { g_presents[i].pid = pid; InterlockedIncrement(&g_presents[i].kcount[k]); return; }
        }
        return;
    }
    BOOL present = (IsEqualGUID(&ev->EventHeader.ProviderId, &DXGI_PROVIDER) && id == 42) ||
                   (IsEqualGUID(&ev->EventHeader.ProviderId, &D3D9_PROVIDER) && id == 1);
    if (!present) return;
    LONG pid = (LONG)ev->EventHeader.ProcessId;
    if (pid == g_ftPid) {          /* timestamps are QPC ticks (ClientContext = 1) */
        LONGLONG ts = ev->EventHeader.TimeStamp.QuadPart;
        if (g_ftLast && ts > g_ftLast) { float ms = (float)((ts - g_ftLast) * g_qpcMs); if (ms < 1000) { g_ft[g_ftHead % FT_N] = ms; InterlockedIncrement(&g_ftHead); } }
        g_ftLast = ts;
    }
    for (int i = 0; i < 32; i++) {
        if (g_presents[i].pid == pid) { InterlockedIncrement(&g_presents[i].count); return; }
        if (g_presents[i].pid == 0) { g_presents[i].pid = pid; InterlockedIncrement(&g_presents[i].count); return; }
    }
}
static DWORD WINAPI etw_thread(LPVOID u) { (void)u; ProcessTrace(&g_etwTrace, 1, NULL, NULL); return 0; }
static void etw_stop(void) {
    size_t sz = sizeof(EVENT_TRACE_PROPERTIES) + 512;
    EVENT_TRACE_PROPERTIES *p = (EVENT_TRACE_PROPERTIES *)calloc(1, sz);
    if (p) { p->Wnode.BufferSize = (ULONG)sz; p->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
             ControlTraceW(0, PERF_SESSION, p, EVENT_TRACE_CONTROL_STOP); free(p); }
    g_etwSession = 0;
    if (g_etwTrace != (TRACEHANDLE)INVALID_HANDLE_VALUE) { CloseTrace(g_etwTrace); g_etwTrace = (TRACEHANDLE)INVALID_HANDLE_VALUE; }
    if (g_etwThread) { WaitForSingleObject(g_etwThread, 1500); CloseHandle(g_etwThread); g_etwThread = NULL; }
    ZeroMemory(g_presents, sizeof g_presents); g_fpsOk = FALSE;
    g_ftPid = 0; g_ftLast = 0; g_ftHead = 0;
}
static void etw_start(void) {
    etw_stop();
    { LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_qpcMs = 1000.0 / (double)f.QuadPart; }                                    /* a leftover session from an earlier run */
    size_t sz = sizeof(EVENT_TRACE_PROPERTIES) + 512;
    EVENT_TRACE_PROPERTIES *p = (EVENT_TRACE_PROPERTIES *)calloc(1, sz); if (!p) return;
    p->Wnode.BufferSize = (ULONG)sz; p->Wnode.Flags = WNODE_FLAG_TRACED_GUID; p->Wnode.ClientContext = 1;
    /* hand frames over every 0.1 s (FlushTimer in ms), not in one-second bursts */
    p->LogFileMode = EVENT_TRACE_REAL_TIME_MODE | 0x00000010 /* EVENT_TRACE_USE_MS_FLUSH_TIMER */; p->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
    p->BufferSize = 4; p->MinimumBuffers = 4; p->MaximumBuffers = 32; p->FlushTimer = 100;
    ULONG r = StartTraceW(&g_etwSession, PERF_SESSION, p);
    free(p);
    if (r != ERROR_SUCCESS) { g_etwSession = 0; dbg("fps: couldn't start Windows' frame events (error %lu%ls)", r, r == 5 ? L", not running as administrator" : L""); return; }
    EnableTraceEx2(g_etwSession, &DXGI_PROVIDER, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_VERBOSE, ~0ULL, 0, 0, NULL);
    EnableTraceEx2(g_etwSession, &D3D9_PROVIDER, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_VERBOSE, ~0ULL, 0, 0, NULL);
    { ULONG kr = EnableTraceEx2(g_etwSession, &DXGKRNL_PROVIDER, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_INFORMATION, 0x8000001ULL /* Base | Present */, 0, 0, NULL);
      dbg("fps: frame events on (driver events %ls)", kr == ERROR_SUCCESS ? L"on" : L"off"); }
    EVENT_TRACE_LOGFILEW lf; ZeroMemory(&lf, sizeof lf);
    lf.LoggerName = (LPWSTR)PERF_SESSION;
    lf.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
    lf.EventRecordCallback = etw_event;
    g_etwTrace = OpenTraceW(&lf);
    if (g_etwTrace == (TRACEHANDLE)INVALID_HANDLE_VALUE) { etw_stop(); return; }
    g_etwThread = CreateThread(NULL, 64 * 1024, etw_thread, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    g_fpsOk = g_etwThread != NULL;
}

/* NVIDIA: temperature, use and VRAM straight from the driver (nvml.dll ships with it) */
typedef int (*PFN_nvInit)(void); typedef int (*PFN_nvHandle)(unsigned, void **);
typedef int (*PFN_nvTemp)(void *, int, unsigned *); typedef struct { unsigned gpu, mem; } NvUtil;
typedef int (*PFN_nvUtil)(void *, NvUtil *); typedef struct { unsigned long long total, freeb, used; } NvMem;
typedef int (*PFN_nvMem)(void *, NvMem *);
static HMODULE g_nvml; static void *g_nvDev; static PFN_nvTemp nvTemp; static PFN_nvUtil nvUtil; static PFN_nvMem nvMem; static PFN_nvInit nvShutdown;
static void nvml_open(void) {
    wchar_t path[MAX_PATH]; GetSystemDirectoryW(path, MAX_PATH); wcscat(path, L"\\nvml.dll");
    g_nvml = LoadLibraryW(path);
    if (!g_nvml) g_nvml = LoadLibraryW(L"C:\\Program Files\\NVIDIA Corporation\\NVSMI\\nvml.dll");
    if (!g_nvml) return;
    PFN_nvInit init = (PFN_nvInit)(void *)GetProcAddress(g_nvml, "nvmlInit_v2");
    PFN_nvHandle get = (PFN_nvHandle)(void *)GetProcAddress(g_nvml, "nvmlDeviceGetHandleByIndex_v2");
    nvTemp = (PFN_nvTemp)(void *)GetProcAddress(g_nvml, "nvmlDeviceGetTemperature");
    nvUtil = (PFN_nvUtil)(void *)GetProcAddress(g_nvml, "nvmlDeviceGetUtilizationRates");
    nvMem = (PFN_nvMem)(void *)GetProcAddress(g_nvml, "nvmlDeviceGetMemoryInfo");
    nvShutdown = (PFN_nvInit)(void *)GetProcAddress(g_nvml, "nvmlShutdown");
    if (!init || !get || init() != 0 || get(0, &g_nvDev) != 0) { g_nvDev = NULL; }
}
static void nvml_close(void) { if (g_nvDev && nvShutdown) nvShutdown(); g_nvDev = NULL; if (g_nvml) FreeLibrary(g_nvml); g_nvml = NULL; }

/* Other GPUs (AMD / Intel): use from Windows' own GPU counters */
typedef LONG (WINAPI *PFN_PdhOpen)(LPCWSTR, DWORD_PTR, HANDLE *); typedef LONG (WINAPI *PFN_PdhAdd)(HANDLE, LPCWSTR, DWORD_PTR, HANDLE *);
typedef LONG (WINAPI *PFN_PdhCollect)(HANDLE); typedef LONG (WINAPI *PFN_PdhClose)(HANDLE);
typedef struct { LPWSTR name; DWORD status; double val; DWORD pad[2]; } PdhItem;   /* PDH_FMT_COUNTERVALUE_ITEM_W (double) */
typedef LONG (WINAPI *PFN_PdhArray)(HANDLE, DWORD, DWORD *, DWORD *, PdhItem *);
static HMODULE g_pdh; static HANDLE g_pdhQ, g_pdhGpu; static PFN_PdhCollect pdhCollect; static PFN_PdhArray pdhArray; static PFN_PdhClose pdhClose;
static void pdh_open(void) {
    g_pdh = LoadLibraryW(L"pdh.dll"); if (!g_pdh) return;
    PFN_PdhOpen op = (PFN_PdhOpen)(void *)GetProcAddress(g_pdh, "PdhOpenQueryW");
    PFN_PdhAdd add = (PFN_PdhAdd)(void *)GetProcAddress(g_pdh, "PdhAddEnglishCounterW");
    pdhCollect = (PFN_PdhCollect)(void *)GetProcAddress(g_pdh, "PdhCollectQueryData");
    pdhArray = (PFN_PdhArray)(void *)GetProcAddress(g_pdh, "PdhGetFormattedCounterArrayW");
    pdhClose = (PFN_PdhClose)(void *)GetProcAddress(g_pdh, "PdhCloseQuery");
    if (!op || !add || !pdhCollect || !pdhArray || op(NULL, 0, &g_pdhQ) != 0) { g_pdhQ = NULL; return; }
    if (add(g_pdhQ, L"\\GPU Engine(*engtype_3D)\\Utilization Percentage", 0, &g_pdhGpu) != 0) g_pdhGpu = NULL;
    pdhCollect(g_pdhQ);
}
static int pdh_gpu(void) {
    if (!g_pdhQ || !g_pdhGpu || pdhCollect(g_pdhQ) != 0) return -1;
    DWORD bytes = 0, n = 0;
    if (pdhArray(g_pdhGpu, 0x00000200 /* PDH_FMT_DOUBLE */, &bytes, &n, NULL) != (LONG)0x800007D2 /* PDH_MORE_DATA */ || !bytes) return -1;
    PdhItem *it = (PdhItem *)malloc(bytes); if (!it) return -1;
    double sum = 0;
    if (pdhArray(g_pdhGpu, 0x00000200, &bytes, &n, it) == 0) for (DWORD i = 0; i < n; i++) sum += it[i].val;
    free(it);
    return sum > 100 ? 100 : (int)(sum + 0.5);
}
static void pdh_close(void) { if (g_pdhQ && pdhClose) pdhClose(g_pdhQ); g_pdhQ = g_pdhGpu = NULL; if (g_pdh) FreeLibrary(g_pdh); g_pdh = NULL; }

/* ASUS laptops: CPU / GPU temperature from ASUS's own system driver (the same way G-Helper and Armoury Crate read it) */
static HANDLE g_atk = INVALID_HANDLE_VALUE;
static int atk_get(DWORD dev) {
    if (g_atk == INVALID_HANDLE_VALUE) return -1;
    BYTE in[16]; DWORD out[4] = { 0 }, got = 0;
    *(DWORD *)(in + 0) = 0x53545344;   /* "DSTS" */
    *(DWORD *)(in + 4) = 8; *(DWORD *)(in + 8) = dev; *(DWORD *)(in + 12) = 0;
    if (!DeviceIoControl(g_atk, 0x0022240C, in, sizeof in, out, sizeof out, &got, NULL)) return -1;
    int v = (int)out[0] - 65536;
    return (v > 5 && v < 120) ? v : -1;
}

static struct {
    BOOL on; HWND wnd; Canvas cv; HFONT fBig, fLab, fVal; float s;
    double lastStat, lastFps, lastTop, lastDraw;
    ULONGLONG idle0, krn0, usr0;
    int fps, cpu, cpuT, gpu, gpuT, vramU, vramT, ramU, ramT, bat, charging, plugged;
    float fpsAvg;
} pf = { 0 };
static LRESULT CALLBACK perf_proc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h, m, w, l); }

static void draw_line_aa(Canvas *cv, float ax, float ay, float bx, float by, float wdt, Col c) {
    float hw = wdt / 2;
    int x0 = (int)floorf(fminf(ax, bx) - hw - 1), x1 = (int)ceilf(fmaxf(ax, bx) + hw + 1);
    int y0 = (int)floorf(fminf(ay, by) - hw - 1), y1 = (int)ceilf(fmaxf(ay, by) + hw + 1);
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > cv->w) x1 = cv->w; if (y1 > cv->h) y1 = cv->h;
    float vx = bx - ax, vy = by - ay, l2 = vx * vx + vy * vy;
    for (int j = y0; j < y1; j++) for (int i = x0; i < x1; i++) {
        float px = i + .5f - ax, py = j + .5f - ay;
        float t = l2 > 0 ? clampf((px * vx + py * vy) / l2, 0, 1) : 0;
        float dx = px - vx * t, dy = py - vy * t, d = sqrtf(dx * dx + dy * dy);
        float cov = clampf(hw + 0.5f - d, 0, 1);
        if (cov > 0) {
            /* segments share end points: keep the strongest coverage instead of adding up */
            DWORD *o = cv->px + (size_t)j * cv->w + i; float have = (*o >> 24) / 255.f;
            if (cov * c.a > have) blend_px(o, c, cov);
        }
    }
}
static BOOL in_poly2(const float *p, int n, float u, float v) {
    BOOL in = FALSE;
    for (int i = 0, j = n - 1; i < n; j = i++) {
        float xi = p[i * 2], yi = p[i * 2 + 1], xj = p[j * 2], yj = p[j * 2 + 1];
        if (((yi > v) != (yj > v)) && (u < (xj - xi) * (v - yi) / (yj - yi) + xi)) in = !in;
    }
    return in;
}
static BOOL ov_icon_hit(int which, float u, float v) {      /* same shapes as the library's top bar */
    if (which == 0) { static const float bolt[] = { 0.62f,0.02f, 0.16f,0.58f, 0.46f,0.58f, 0.36f,0.98f, 0.86f,0.40f, 0.55f,0.40f }; return in_poly2(bolt, 6, u, v); }
    if ((u > 0.30f && u < 0.40f && v > 0.04f && v < 0.36f) || (u > 0.60f && u < 0.70f && v > 0.04f && v < 0.36f)) return TRUE;
    if (v >= 0.34f && v <= 0.62f && u > 0.20f && u < 0.80f) return TRUE;
    if (v > 0.62f && v < 0.76f) { float half = 0.30f - (v - 0.62f) * 1.2f; if (fabsf(u - 0.5f) < half) return TRUE; }
    return u > 0.44f && u < 0.56f && v >= 0.74f && v < 0.98f;
}
static void draw_ov_icon(Canvas *cv, int which, float x, float y, float sz, Col c) {
    int X0 = (int)floorf(x), Y0 = (int)floorf(y), N = (int)ceilf(sz) + 1;
    for (int j = Y0; j < Y0 + N; j++) for (int i = X0; i < X0 + N; i++) {
        if (i < 0 || j < 0 || i >= cv->w || j >= cv->h) continue;
        int hits = 0;
        for (int sy = 0; sy < 4; sy++) for (int sx = 0; sx < 4; sx++)
            hits += ov_icon_hit(which, (i + (sx + .5f) / 4 - x) / sz, (j + (sy + .5f) / 4 - y) / sz);
        if (hits) blend_px(cv->px + (size_t)j * cv->w + i, c, hits / 16.f);
    }
}
static float ov_tw(HFONT f, const wchar_t *t) {      /* text width in pixels */
    static HDC dc; if (!dc) dc = CreateCompatibleDC(NULL);
    HGDIOBJ o = SelectObject(dc, f); SIZE z = { 0 }; GetTextExtentPoint32W(dc, t, (int)wcslen(t), &z); SelectObject(dc, o);
    return (float)z.cx;
}
/* draws the overlay's content with its top-left at (dx, dy); returns nothing, the ink is measured afterwards */
static void perf_content(Canvas *cv, float s, float dx, float dy, const wchar_t **vals, int rows, const wchar_t *l1, const wchar_t *ftTxt) {
    Col lab = rgba(0xc9beff, 1), val = rgba(0xffffff, 1);
    float xv = dx + 46 * s, y = dy;
    draw_text(cv, pf.fLab, L"FPS", (RECT){ (LONG)dx, (LONG)(y + 8 * s), (LONG)xv, (LONG)(y + 28 * s) }, DT_LEFT | DT_SINGLELINE, lab);
    float fpsR = xv + ov_tw(pf.fBig, L"0000");          /* room for 4 digits (1000+ FPS) */
    draw_text(cv, pf.fBig, l1, (RECT){ (LONG)xv, (LONG)y, (LONG)ceilf(fpsR) + 4, (LONG)(y + 30 * s) }, DT_LEFT | DT_SINGLELINE, val);
    if (ftTxt[0]) {   /* "16.7 ms": number right-aligned too */
        float msR = fpsR + 10 * s + ov_tw(pf.fLab, L"00.0");
        wchar_t num[16]; swprintf(num, 16, L"%.1f", 1000.0 / (pf.fps > 0 ? pf.fps : 1));
        draw_text(cv, pf.fLab, num, (RECT){ (LONG)(fpsR + 4 * s), (LONG)(y + 8 * s), (LONG)ceilf(msR), (LONG)(y + 28 * s) }, DT_RIGHT | DT_SINGLELINE, rgba(0xa9b0bf, 1));
        draw_text(cv, pf.fLab, L"ms", (RECT){ (LONG)(msR + 3 * s), (LONG)(y + 8 * s), (LONG)(msR + 30 * s), (LONG)(y + 28 * s) }, DT_LEFT | DT_SINGLELINE, rgba(0xa9b0bf, 1));
    }
    y += 32 * s;
    /* FPS over the last 30 s as a line (like Xbox Game Bar): dips show as drops */
    {
        float gw = 182 * s, gh = 30 * s, gx = dx, gy = y;
        draw_rrect(cv, gx, gy, gw, gh, 4 * s, 1, rgba(0xffffff, 0.06f), rgba(0xffffff, 0.06f));
        int n = g_fhHead < FH_N ? g_fhHead : FH_N;
        if (n > 1) {
            float mx = 30;
            for (int i = 0; i < n; i++) { float v = g_fh[(g_fhHead - n + i) % FH_N]; if (v > mx) mx = v; }
            mx *= 1.15f;
            float step = gw / (FH_N - 2), pad = 2 * s;
            float slide = clampf((float)((now_s() - g_fhT) / 0.25), 0, 1) * step;   /* glide left between samples */
            float cx[FH_N], cy[FH_N];
            for (int i = 0; i < n; i++) {
                float v = g_fh[(g_fhHead - n + i) % FH_N];
                cx[i] = gx + gw + step - (n - 1 - i) * step - slide;           /* newest just past the right edge */
                cy[i] = gy + gh - pad - (gh - 2 * pad) * clampf(v / mx, 0, 1);
            }
            /* smooth curve through the points (Catmull-Rom), clipped to the graph */
            static float px[FH_N * 6], py[FH_N * 6]; int m = 0;
            for (int i = 0; i + 1 < n; i++) {
                int i0 = i > 0 ? i - 1 : i, i3 = i + 2 < n ? i + 2 : i + 1;
                for (int k = 0; k < 6; k++) {
                    float t = k / 6.f, t2 = t * t, t3 = t2 * t;
                    float xx = 0.5f * (2 * cx[i] + (-cx[i0] + cx[i + 1]) * t + (2 * cx[i0] - 5 * cx[i] + 4 * cx[i + 1] - cx[i3]) * t2 + (-cx[i0] + 3 * cx[i] - 3 * cx[i + 1] + cx[i3]) * t3);
                    float yy = 0.5f * (2 * cy[i] + (-cy[i0] + cy[i + 1]) * t + (2 * cy[i0] - 5 * cy[i] + 4 * cy[i + 1] - cy[i3]) * t2 + (-cy[i0] + 3 * cy[i] - 3 * cy[i + 1] + cy[i3]) * t3);
                    if (xx < gx || xx > gx + gw) continue;
                    px[m] = xx; py[m] = clampf(yy, gy + pad, gy + gh - 1); m++;
                }
            }
            if (cx[n - 1] >= gx && cx[n - 1] <= gx + gw) { px[m] = cx[n - 1]; py[m] = cy[n - 1]; m++; }
            n = m;
            {
                int GX = (int)floorf(gx) - 2, GY = (int)floorf(gy) - 2, GW = (int)ceilf(gw) + 5, GH = (int)ceilf(gh) + 5;
                static float *covb; static int covN;
                if (covN < GW * GH) { free(covb); covb = (float *)malloc(sizeof(float) * (size_t)GW * GH); covN = covb ? GW * GH : 0; }
                if (covb) {
                    memset(covb, 0, sizeof(float) * (size_t)GW * GH);
                    float hw = 1.8f * s / 2;
                    for (int i = 0; i + 1 < n; i++) {
                        float ax = px[i], ay = py[i], bx = px[i + 1], by = py[i + 1], vx = bx - ax, vy = by - ay, l2 = vx * vx + vy * vy;
                        int x0 = (int)floorf(fminf(ax, bx) - hw - 1), x1 = (int)ceilf(fmaxf(ax, bx) + hw + 1);
                        int y0 = (int)floorf(fminf(ay, by) - hw - 1), y1 = (int)ceilf(fmaxf(ay, by) + hw + 1);
                        for (int j = y0; j < y1; j++) for (int k = x0; k < x1; k++) {
                            int lx = k - GX, ly = j - GY; if (lx < 0 || ly < 0 || lx >= GW || ly >= GH) continue;
                            float qx = k + .5f - ax, qy = j + .5f - ay, t = l2 > 0 ? clampf((qx * vx + qy * vy) / l2, 0, 1) : 0;
                            float ddx = qx - vx * t, ddy = qy - vy * t, c = clampf(hw + 0.5f - sqrtf(ddx * ddx + ddy * ddy), 0, 1);
                            if (c > covb[ly * GW + lx]) covb[ly * GW + lx] = c;
                        }
                    }
                    for (int ly = 0; ly < GH; ly++) for (int lx = 0; lx < GW; lx++) {
                        float c = covb[ly * GW + lx]; int X2 = GX + lx, Y2 = GY + ly;
                        if (c > 0 && X2 >= 0 && Y2 >= 0 && X2 < cv->w && Y2 < cv->h) blend_px(cv->px + (size_t)Y2 * cv->w + X2, rgba(0xffffff, 1), c);
                    }
                }
            }
        }
        y += gh + 10 * s;
    }
    const wchar_t *labs[4] = { L"CPU", L"GPU", L"RAM", L"BAT" };
    /* every number sits in its own fixed column, right-aligned, so a changing value never nudges the rest */
    float gap = 9 * s;
    /* left edges of the columns: values start at the same place; later columns don't move when a number changes */
    float cA = xv, cB = cA + ov_tw(pf.fVal, L"100%") + gap, cC = cB + ov_tw(pf.fVal, L"100\u00B0C") + gap;
    #define LCELL(txt, left) draw_text(cv, pf.fVal, txt, (RECT){ (LONG)(left), (LONG)y, (LONG)((left) + 140 * s), (LONG)(y + 19 * s) }, DT_LEFT | DT_SINGLELINE, val)
    for (int i = 0; i < rows - 1; i++, y += 20 * s) {
        draw_text(cv, pf.fLab, labs[i], (RECT){ (LONG)dx, (LONG)(y + 1 * s), (LONG)xv, (LONG)(y + 19 * s) }, DT_LEFT | DT_SINGLELINE, lab);
        float vx = xv;
        wchar_t a[24], b[24], c[32];
        if (i == 0 || i == 1) {
            int use = i == 0 ? pf.cpu : pf.gpu, tmp = i == 0 ? pf.cpuT : pf.gpuT;
            if (use >= 0) swprintf(a, 24, L"%d%%", use); else wcscpy(a, L"--");
            LCELL(a, cA);
            if (tmp > 0) { swprintf(b, 24, L"%d\u00B0C", tmp); LCELL(b, cB); }
            if (i == 1 && pf.vramT > 0) { swprintf(c, 32, L"%.1f/%.0f GB", pf.vramU / 1024.0, pf.vramT / 1024.0); LCELL(c, cC); }
            continue;
        }
        if (i == 2) {
            swprintf(a, 24, L"%.1f", pf.ramU / 1024.0); float r = xv + ov_tw(pf.fVal, L"00.0");
            LCELL(a, xv);
            swprintf(c, 32, L"/ %.0f GB", pf.ramT / 1024.0);
            draw_text(cv, pf.fVal, c, (RECT){ (LONG)(r + 5 * s), (LONG)y, (LONG)(dx + 220 * s), (LONG)(y + 19 * s) }, DT_LEFT | DT_SINGLELINE, val);
            continue;
        }
        if (i == 3) {
            float bh = 10 * s, bw = 20 * s, by = y + 5 * s;
            stroke_rrect(cv, vx, by, bw, bh, 2.6f * s, 1.5f * s, val, val);
            draw_rrect(cv, vx + bw + 1 * s, by + bh * 0.3f, 2 * s, bh * 0.4f, 0.8f * s, 1, val, val);
            Col fc = pf.charging ? rgba(0x4FD46A, 1) : (pf.bat <= 15 && !pf.plugged ? rgba(0xE5483D, 1) : val);
            float in = 3 * s, fw = (bw - 2 * in) * pf.bat / 100.f; if (fw < 1.5f * s) fw = 1.5f * s;
            draw_rrect(cv, vx + in, by + in, fw, bh - 2 * in, 1 * s, 1, fc, fc);
            vx += bw + 6 * s;
            float pr = vx + ov_tw(pf.fVal, L"100%");                   /* symbol in a fixed spot after the percentage */
            LCELL(vals[i], vx);
            if (pf.charging || pf.plugged) {
                float isz = 13 * s;
                draw_ov_icon(cv, pf.charging ? 0 : 1, pr + 5 * s, by + bh / 2 - isz / 2, isz, pf.charging ? rgba(0x4FD46A, 1) : val);
            }
            continue;
        }
        draw_text(cv, pf.fVal, vals[i], (RECT){ (LONG)vx, (LONG)y, (LONG)(dx + 200 * s), (LONG)(y + 19 * s) }, DT_LEFT | DT_SINGLELINE, val);
    }
}
/* ---- frosted backdrop, done by WinPlay itself (Windows' own blur replaced the overlay's shape and see-through
   look). The overlay is left out of screen captures, so a capture of its spot shows what's behind it; that's
   shrunk, blurred and stretched back, then painted inside the overlay's rounded shape. */
static DWORD *g_blurPx; static int g_blurW, g_blurH; static double g_blurAt; static BOOL g_blurOk;
static BOOL streaming_now(void) {          /* Apollo / Sunshine virtual screen present: keep the overlay in the stream */
    DISPLAY_DEVICEW dd = { sizeof dd };
    for (DWORD i = 0; EnumDisplayDevicesW(NULL, i, &dd, 0); i++, dd.cb = sizeof dd) {
        if (!(dd.StateFlags & DISPLAY_DEVICE_ACTIVE)) continue;
        wchar_t n[128]; wcsncpy(n, dd.DeviceString, 127); n[127] = 0; for (wchar_t *c = n; *c; c++) *c = towlower(*c);
        if (wcsstr(n, L"sudomaker") || wcsstr(n, L"sudovda") || wcsstr(n, L"virtual display")) return TRUE;
    }
    return FALSE;
}
static void blur_capture(int X, int Y, int W, int H) {
    const int D = 4;                                   /* work at 1/4 size: cheap, and blurrier for free */
    int w = (W + D - 1) / D, h = (H + D - 1) / D;
    HDC sdc = GetDC(NULL), mdc = CreateCompatibleDC(sdc);
    BITMAPINFO bi; ZeroMemory(&bi, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    DWORD *small = NULL; HBITMAP bm = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, (void **)&small, NULL, 0);
    BOOL ok = FALSE;
    if (bm) {
        HGDIOBJ o = SelectObject(mdc, bm);
        SetStretchBltMode(mdc, HALFTONE); SetBrushOrgEx(mdc, 0, 0, NULL);
        ok = StretchBlt(mdc, 0, 0, w, h, sdc, X, Y, W, H, SRCCOPY);
        SelectObject(mdc, o);
    }
    DeleteDC(mdc); ReleaseDC(NULL, sdc);
    if (ok) {   /* a capture that came back all black (the game mid-present) is skipped: it flashed the panel dark */
        BOOL any = FALSE; for (int i = 0; i < w * h && !any; i++) if (small[i] & 0xF0F0F0) any = TRUE;
        if (!any && g_blurOk) { if (bm) DeleteObject(bm); return; }
    }
    if (ok) {
        /* box blur, 3 passes each way (close to a Gaussian) */
        DWORD *tmp = (DWORD *)malloc((size_t)w * h * 4);
        if (tmp) {
            const int R = 3;
            for (int pass = 0; pass < 3; pass++) for (int dir = 0; dir < 2; dir++) {
                int len = dir ? h : w, lines = dir ? w : h;
                for (int L = 0; L < lines; L++) {
                    for (int k = 0; k < len; k++) {
                        int sr = 0, sg = 0, sb = 0, n = 0;
                        for (int q = k - R; q <= k + R; q++) { int qq = q < 0 ? 0 : q >= len ? len - 1 : q;
                            DWORD c = dir ? small[(size_t)qq * w + L] : small[(size_t)L * w + qq];
                            sr += (c >> 16) & 255; sg += (c >> 8) & 255; sb += c & 255; n++; }
                        DWORD v = 0xFF000000 | ((DWORD)(sr / n) << 16) | ((DWORD)(sg / n) << 8) | (DWORD)(sb / n);
                        if (dir) tmp[(size_t)k * w + L] = v; else tmp[(size_t)L * w + k] = v;
                    }
                }
                memcpy(small, tmp, (size_t)w * h * 4);
            }
            free(tmp);
        }
        /* ease toward the new picture instead of jumping to it: no flicker when the game behind changes fast */
        static DWORD *prev; static int pw, ph;
        if (prev && pw == w && ph == h && g_blurOk) {
            for (int i = 0; i < w * h; i++) {
                DWORD a = prev[i], b = small[i], o = 0xFF000000;
                for (int sh = 0; sh < 24; sh += 8) o |= (DWORD)((((a >> sh) & 255) * 5 + ((b >> sh) & 255) * 3) / 8) << sh;
                small[i] = o;
            }
        }
        if (!prev || pw != w || ph != h) { free(prev); prev = (DWORD *)malloc((size_t)w * h * 4); pw = w; ph = h; }
        if (prev) memcpy(prev, small, (size_t)w * h * 4);
        /* stretch back to full size (smoothly) */
        DWORD *big = (DWORD *)realloc(g_blurPx, (size_t)W * H * 4);
        if (big) {
            g_blurPx = big; g_blurW = W; g_blurH = H;
            for (int j = 0; j < H; j++) for (int i = 0; i < W; i++) {
                float fx = (i + .5f) / D - .5f, fy = (j + .5f) / D - .5f;
                int x0 = (int)floorf(fx), y0 = (int)floorf(fy); float tx = fx - x0, ty = fy - y0;
                int xa = x0 < 0 ? 0 : x0 >= w ? w - 1 : x0, xb = x0 + 1 >= w ? w - 1 : x0 + 1 < 0 ? 0 : x0 + 1;
                int ya = y0 < 0 ? 0 : y0 >= h ? h - 1 : y0, yb = y0 + 1 >= h ? h - 1 : y0 + 1 < 0 ? 0 : y0 + 1;
                DWORD c00 = small[(size_t)ya * w + xa], c10 = small[(size_t)ya * w + xb], c01 = small[(size_t)yb * w + xa], c11 = small[(size_t)yb * w + xb];
                DWORD out = 0xFF000000;
                for (int sh = 0; sh < 24; sh += 8) {
                    float a = ((c00 >> sh) & 255) * (1 - tx) + ((c10 >> sh) & 255) * tx, b = ((c01 >> sh) & 255) * (1 - tx) + ((c11 >> sh) & 255) * tx;
                    out |= (DWORD)(a * (1 - ty) + b * ty + .5f) << sh;
                }
                g_blurPx[(size_t)j * W + i] = out;
            }
        }
    }
    if (bm) DeleteObject(bm);
    g_blurOk = ok && g_blurPx;
}
static void perf_render(void) {
    HMONITOR mon = MonitorFromWindow(GetForegroundWindow(), MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = { sizeof mi }; GetMonitorInfoW(mon, &mi);
    float s = ui_scale(mon);
    if (s != pf.s || !pf.fBig) {
        if (pf.fBig) { DeleteObject(pf.fBig); DeleteObject(pf.fLab); DeleteObject(pf.fVal); }
        pf.s = s; pf.fBig = mk_font((int)(22 * s), FW_BOLD, g_uiFace); pf.fLab = mk_font((int)(12 * s), FW_SEMIBOLD, g_uiFace);
        pf.fVal = mk_font((int)(13.5f * s), FW_SEMIBOLD, g_uiFace);
    }
    wchar_t l1[64], l2[64], l3[80], l4[64], l5[48], ft[32] = L"";
    wchar_t t1[16] = L"", t2[16] = L"";
    if (pf.cpuT > 0) swprintf(t1, 16, L"  %d\u00B0C", pf.cpuT);
    if (pf.gpuT > 0) swprintf(t2, 16, L"  %d\u00B0C", pf.gpuT);
    if (g_fpsOk && pf.fps > 0) { swprintf(l1, 64, L"%d", pf.fps); swprintf(ft, 32, L"%.1f ms", 1000.0 / pf.fps); } else wcscpy(l1, L"--");
    swprintf(l2, 64, L"%d%%%ls", pf.cpu, t1);
    if (pf.gpu >= 0) swprintf(l3, 80, L"%d%%%ls", pf.gpu, t2); else swprintf(l3, 80, L"--%ls", t2);
    if (pf.vramT > 0) { wchar_t v[32]; swprintf(v, 32, L"  %.1f/%.0f GB", pf.vramU / 1024.0, pf.vramT / 1024.0); wcscat(l3, v); }
    swprintf(l4, 64, L"%.1f / %.0f GB", pf.ramU / 1024.0, pf.ramT / 1024.0);
    if (pf.bat >= 0 && pf.bat <= 100) swprintf(l5, 48, L"%d%%", pf.bat); else l5[0] = 0;
    int rows = l5[0] ? 5 : 4;
    const wchar_t *vals[4] = { l2, l3, l4, l5 };
    /* pass 1: draw on a scratch canvas and find where the ink actually is */
    /* pass 1: where the ink sits, measured on a fixed worst-case sample (never the live numbers), so the
       panel's size and the content's position stay put no matter what the numbers do */
    static Canvas meas; static wchar_t lastKey[64]; static int x0, y0, x1 = -1, y1; static float lastS;
    int MW = (int)(280 * s), MH = (int)(240 * s), M = (int)(20 * s);
    wchar_t key[64]; swprintf(key, 64, L"%d|%d|%d|%d|%d|%d", rows, pf.cpuT > 0, pf.gpuT > 0, pf.vramT > 0, pf.charging || pf.plugged, g_fpsOk);
    if (wcscmp(key, lastKey) || s != lastS || x1 < 0) {
        if (!canvas_init(&meas, MW, MH)) return;
        int sv[8] = { pf.fps, pf.cpu, pf.gpu, pf.cpuT, pf.gpuT, pf.vramU, pf.ramU, pf.bat };
        int svT[2] = { pf.vramT, pf.ramT };
        pf.fps = 8888; pf.cpu = 100; pf.gpu = 100; if (pf.cpuT > 0) pf.cpuT = 100; if (pf.gpuT > 0) pf.gpuT = 100;
        if (pf.vramT > 0) { pf.vramU = 88 * 1024; pf.vramT = 88 * 1024; } pf.ramU = 88 * 1024; pf.ramT = 88 * 1024; pf.bat = 100;
        const wchar_t *mv[4] = { L"100%", L"100%", L"88.8 / 88 GB", L"100%" };
        perf_content(&meas, s, (float)M, (float)M, mv, rows, L"8888", L"88.8 ms");
        pf.fps = sv[0]; pf.cpu = sv[1]; pf.gpu = sv[2]; pf.cpuT = sv[3]; pf.gpuT = sv[4]; pf.vramU = sv[5]; pf.ramU = sv[6]; pf.bat = sv[7];
        pf.vramT = svT[0]; pf.ramT = svT[1];
        x0 = MW; y0 = MH; x1 = -1; y1 = -1;
        for (int j = 0; j < MH; j++) for (int i = 0; i < MW; i++) if (meas.px[(size_t)j * MW + i] >> 24) {
            if (i < x0) x0 = i; if (i > x1) x1 = i; if (j < y0) y0 = j; if (j > y1) y1 = j; }
        if (x1 < 0) return;
        wcscpy(lastKey, key); lastS = s;
    }
    /* pass 2: the panel, with the same padding on all four sides */
    int P = (int)(13 * s);
    int W = (x1 - x0 + 1) + 2 * P, H = (y1 - y0 + 1) + 2 * P;
    if (!canvas_init(&pf.cv, W, H)) return;
    int X = mi.rcMonitor.left + (int)(16 * s), Y = mi.rcMonitor.top + (int)(16 * s);
    {
        static int excluded = -1;                               /* left out of captures, except while streaming */
        double tn = now_s(); static double lastStreamCheck; static BOOL streamingCached;
        if (tn - lastStreamCheck > 5) { lastStreamCheck = tn; streamingCached = streaming_now(); }
        int want = !streamingCached;
        if (pf.wnd && want != excluded) { excluded = want; SetWindowDisplayAffinity(pf.wnd, want ? 0x11 /* WDA_EXCLUDEFROMCAPTURE */ : 0); g_blurOk = FALSE; }
        if (excluded == 1 && (tn - g_blurAt > 0.03 || g_blurW != W || g_blurH != H)) { g_blurAt = tn; blur_capture(X, Y, W, H); }
        if (excluded != 1) g_blurOk = FALSE;
    }
    if (g_blurOk && g_blurW == W && g_blurH == H) {
        float r = 12 * s, cx = W / 2.f, cy = H / 2.f;
        const float tint = 0.70f; const float tr = 0x0b / 255.f, tg = 0x0d / 255.f, tb = 0x12 / 255.f;
        for (int j = 0; j < H; j++) for (int i = 0; i < W; i++) {
            float cov = clampf(0.5f - sd_rrect(i + .5f, j + .5f, cx, cy, W / 2.f, H / 2.f, r), 0, 1);
            if (cov <= 0) continue;
            DWORD b = g_blurPx[(size_t)j * W + i];
            float br = ((b >> 16) & 255) / 255.f, bg = ((b >> 8) & 255) / 255.f, bb = (b & 255) / 255.f;
            float rr = (br * (1 - tint) + tr * tint) * cov, gg = (bg * (1 - tint) + tg * tint) * cov, bl = (bb * (1 - tint) + tb * tint) * cov;
            pf.cv.px[(size_t)j * W + i] = ((DWORD)(cov * 255 + .5f) << 24) | ((DWORD)(rr * 255 + .5f) << 16) | ((DWORD)(gg * 255 + .5f) << 8) | (DWORD)(bl * 255 + .5f);
        }
    } else
        draw_rrect(&pf.cv, 0, 0, (float)W, (float)H, 12 * s, 1, rgba(0x0b0d12, 0.82f), rgba(0x0b0d12, 0.82f));
    perf_content(&pf.cv, s, (float)(M - x0 + P), (float)(M - y0 + P), vals, rows, l1, ft);
    present(pf.wnd, &pf.cv, X, Y, 255);
}

static void perf_stats(void) {
    FILETIME fi, fk, fu;
    if (GetSystemTimes(&fi, &fk, &fu)) {
        ULONGLONG i = ((ULONGLONG)fi.dwHighDateTime << 32) | fi.dwLowDateTime, k = ((ULONGLONG)fk.dwHighDateTime << 32) | fk.dwLowDateTime,
                  u = ((ULONGLONG)fu.dwHighDateTime << 32) | fu.dwLowDateTime;
        ULONGLONG di = i - pf.idle0, dt = (k - pf.krn0) + (u - pf.usr0);
        if (pf.krn0 && dt) pf.cpu = (int)(100.0 * (dt - di) / dt + 0.5);
        pf.idle0 = i; pf.krn0 = k; pf.usr0 = u;
    }
    MEMORYSTATUSEX ms = { sizeof ms };
    if (GlobalMemoryStatusEx(&ms)) {
        pf.ramU = (int)((ms.ullTotalPhys - ms.ullAvailPhys) >> 20);
        /* total: what's installed (16 GB), not what's left after the hardware reserves its share (15.4) */
        ULONGLONG kb = 0;
        pf.ramT = GetPhysicallyInstalledSystemMemory(&kb) && kb ? (int)(kb >> 10) : (int)(ms.ullTotalPhys >> 20);
    }
    pf.cpuT = atk_get(0x00120094);
    pf.gpuT = -1; pf.gpu = -1; pf.vramT = 0;
    if (g_nvDev) {
        unsigned tt = 0; NvUtil ut = { 0 }; NvMem mm = { 0 };
        if (nvTemp && nvTemp(g_nvDev, 0, &tt) == 0) pf.gpuT = (int)tt;
        if (nvUtil && nvUtil(g_nvDev, &ut) == 0) pf.gpu = (int)ut.gpu;
        if (nvMem && nvMem(g_nvDev, &mm) == 0) { pf.vramT = (int)(mm.total >> 20); pf.vramU = (int)(mm.used >> 20); }
    }
    if (pf.gpu < 0) pf.gpu = pdh_gpu();
    if (pf.gpuT < 0) pf.gpuT = atk_get(0x00120097);
    SYSTEM_POWER_STATUS ps;
    if (GetSystemPowerStatus(&ps) && ps.BatteryFlag != 128 && ps.BatteryLifePercent != 255) {
        pf.bat = ps.BatteryLifePercent;
        pf.charging = (ps.BatteryFlag & 8) != 0;                     /* really charging */
        pf.plugged = ps.ACLineStatus == 1 && !pf.charging;           /* on the charger, holding (full / charge limit) */
    }
    else pf.bat = -1;
}

/* every few seconds of a session: FPS (while the performance overlay measures the game) and the hottest temperature */
static HANDLE g_sessAtk = INVALID_HANDLE_VALUE;
static void sess_sample(void) {
    if (g_sess.idx < 0) return;
    if (pf.on) {
        if (g_fpsOk && pf.fps > 0 && g_gamePid && (DWORD)g_ftPid == g_gamePid) { g_sess.fpsSum += pf.fps; g_sess.fpsN++; }
        int hot = pf.cpuT > pf.gpuT ? pf.cpuT : pf.gpuT;
        if (hot > g_sess.peakT) g_sess.peakT = hot;
        return;
    }
    /* overlay off: the CPU temperature straight from the laptop's firmware (ASUS), when it offers one */
    static int tries;
    if (g_sessAtk == INVALID_HANDLE_VALUE && tries < 3) { tries++;
        g_sessAtk = CreateFileW(L"\\\\.\\ATKACPI", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL); }
    if (g_sessAtk != INVALID_HANDLE_VALUE) {
        HANDLE keep = g_atk; g_atk = g_sessAtk; int c = atk_get(0x00120094); g_atk = keep;
        if (c > g_sess.peakT) g_sess.peakT = c;
    }
}

static void perf_fps(double dt) {
    /* Which program to measure: the one in front if it's drawing, else the game WinPlay started, else whatever
       draws the most. Once picked it's kept while it keeps drawing, so the number doesn't jump between programs. */
    DWORD fgPid = 0; HWND fg = GetForegroundWindow(); if (fg) GetWindowThreadProcessId(fg, &fgPid);
    LONG counts[32], best = 0; int bestI = -1, fgI = -1, gameI = -1, curI = -1;
    for (int i = 0; i < 32; i++) {
        counts[i] = 0;
        if (!g_presents[i].pid) continue;
        LONG c = InterlockedExchange(&g_presents[i].count, 0);
        LONG kc = 0; for (int k = 0; k < 3; k++) { LONG v = InterlockedExchange(&g_presents[i].kcount[k], 0); if (v > kc) kc = v; }
        if (c == 0) c = kc;                    /* Vulkan / OpenGL: only the driver saw its frames */
        counts[i] = c;
        if (c == 0) { if (++g_presents[i].idle > 20) { g_presents[i].pid = 0; g_presents[i].idle = 0; continue; } }   /* free slots of programs gone quiet */
        else g_presents[i].idle = 0;
        DWORD pid = (DWORD)g_presents[i].pid;
        if (pid == GetCurrentProcessId() && !(launcher_in_front() && !g_ovOpen)) continue;   /* ourselves only for the library itself */
        if (pid == fgPid && c > 0) fgI = i;
        if (g_gamePid && pid == g_gamePid && c > 0) gameI = i;
        if (pid == (DWORD)g_ftPid) curI = i;
        if (c > best) { best = c; bestI = i; }
    }
    int pick = fgI >= 0 ? fgI : (curI >= 0 && counts[curI] > 0) ? curI : gameI >= 0 ? gameI : bestI;
    if (pick >= 0 && g_presents[pick].pid != g_ftPid) {
        g_ftLast = 0; InterlockedExchange(&g_ftPid, g_presents[pick].pid); pf.fpsAvg = 0;
        wchar_t exe[MAX_PATH] = L"?"; HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)g_presents[pick].pid);
        if (ph) { DWORD n = MAX_PATH; QueryFullProcessImageNameW(ph, 0, exe, &n); CloseHandle(ph); }
        const wchar_t *b = wcsrchr(exe, L'\\');
        dbg("fps: measuring %ls (pid %ld, %ls)", b ? b + 1 : exe, g_presents[pick].pid, pick == fgI ? L"in front" : pick == gameI ? L"the game" : L"busiest");
    }
    LONG c = pick >= 0 ? counts[pick] : 0;
    static double quietFor;
    if (c > 0 && dt > 0) {
        float now = (float)(c / dt);
        pf.fpsAvg = pf.fpsAvg > 0 ? pf.fpsAvg * 0.35f + now * 0.65f : now;   /* light smoothing: steady but quick */
        pf.fps = (int)(pf.fpsAvg + 0.5f); quietFor = 0;
    } else if ((quietFor += dt) > 2.0) { pf.fps = 0; pf.fpsAvg = 0; }    /* keep the last number through short gaps */
    /* graph point: this moment's real rate (not smoothed), so dips show */
    {
        float raw = (c > 0 && dt > 0) ? (float)(c / dt) : (pf.fps > 0 ? (float)pf.fps : 0);
        float prev = g_fhHead > 0 ? g_fh[(g_fhHead - 1) % FH_N] : raw;
        g_fh[g_fhHead % FH_N] = prev * 0.55f + raw * 0.45f;        /* a little easing, dips still clearly show */
        g_fhHead++; g_fhT = now_s();
    }
}

static HANDLE g_perfThread, g_perfStop;
static DWORD WINAPI perf_thread(LPVOID unused) {
    (void)unused;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    while (WaitForSingleObject(g_perfStop, 500) == WAIT_TIMEOUT) perf_stats();
    return 0;
}
static void perf_set(BOOL on) {
    if (on == pf.on) return;
    if (on) {
        WNDCLASSW wc = { 0 }; wc.lpfnWndProc = perf_proc; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"WinPlayPerf";
        RegisterClassW(&wc);
        pf.wnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
                                 L"WinPlayPerf", L"", WS_POPUP, 0, 0, 1, 1, NULL, NULL, wc.hInstance, NULL);
        if (!pf.wnd) return;
        g_atk = CreateFileW(L"\\\\.\\ATKACPI", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        nvml_open();
        if (!g_nvDev) pdh_open();
        etw_start();
        pf.on = TRUE; pf.lastStat = pf.lastFps = 0; pf.bat = -1;
        perf_stats(); perf_render();
        ShowWindow(pf.wnd, SW_SHOWNOACTIVATE);
        g_perfStop = CreateEventW(NULL, TRUE, FALSE, NULL);
        g_perfThread = CreateThread(NULL, 0, perf_thread, NULL, 0, NULL);
    } else {
        pf.on = FALSE; g_perfGraph = FALSE;
        if (g_perfStop) SetEvent(g_perfStop);
        if (g_perfThread) { WaitForSingleObject(g_perfThread, 3000); CloseHandle(g_perfThread); g_perfThread = NULL; }
        if (g_perfStop) { CloseHandle(g_perfStop); g_perfStop = NULL; }
        etw_stop(); nvml_close(); pdh_close();
        if (g_atk != INVALID_HANDLE_VALUE) { CloseHandle(g_atk); g_atk = INVALID_HANDLE_VALUE; }
        if (pf.wnd) DestroyWindow(pf.wnd); pf.wnd = NULL;
        canvas_free(&pf.cv);
        if (pf.fBig) { DeleteObject(pf.fBig); DeleteObject(pf.fLab); DeleteObject(pf.fVal); pf.fBig = pf.fLab = pf.fVal = NULL; }
        pf.s = 0; pf.krn0 = 0;
        SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);   /* hand the memory back */
    }
    ini_write_num(L"InGame", L"PerfOverlay", on ? 1.f : 0.f);
}

static void perf_tick(double t) {
    if (!pf.on) return;
    {   /* can't be seen over an exclusive full-screen game anyway, and it shouldn't disturb one: step out of the way */
        static double lastChk; static BOOL hidden;
        if (t - lastChk > 1.0) {
            lastChk = t;
            BOOL excl = exclusive_fullscreen_in_front();
            if (excl != hidden) { hidden = excl; if (pf.wnd) ShowWindow(pf.wnd, excl ? SW_HIDE : SW_SHOWNOACTIVATE); }
        }
        if (hidden) return;
    }
    BOOL dirty = FALSE;
    if (t - pf.lastFps >= 0.25) { perf_fps(pf.lastFps > 0 ? t - pf.lastFps : 0.25); pf.lastFps = t; dirty = TRUE; }
    if (t - pf.lastStat >= 0.5) { pf.lastStat = t; dirty = TRUE; }      /* numbers come from perf_thread */
    if (t - pf.lastTop >= 2.0) { pf.lastTop = t; SetWindowPos(pf.wnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); }
    g_perfGraph = TRUE;                      /* overlay on: keep WinPlay ticking briskly so it updates promptly */
    if (!dirty && g_perfGraph && t - pf.lastDraw >= 1.0 / 30) dirty = TRUE;   /* let the graph glide */
    if (dirty) { pf.lastDraw = t; perf_render(); }
}

/* ---- updates dropped into the WinPlay folder ----
   A new "WinPlay.update.exe" next to WinPlay.exe: when nothing is going on (no game, library closed),
   WinPlay swaps it in and restarts itself. Windows lets a running .exe be renamed, so nothing is locked. */
static HANDLE g_instanceMtx;
static double g_lastBusyT;
static void self_update_check(double t) {
    static double next;
    if (t < next) return;
    next = t + 2.0;
    { wchar_t ut[96], us[160]; if (update_take_message(ut, 96, us, 160)) toast(ut, us[0] ? us : NULL, C_ACC2); }
    {   /* a new sign-in plug-in next to WinPlay: put it into Windows (if WinPlay runs as admin, else ask once) */
        static double startAt; static FILETIME seen; static BOOL asked;
        if (!startAt) startAt = t;
        if (t - startAt > 8.0) {
            wchar_t dll[MAX_PATH]; wcscpy(dll, g_exePath);
            wchar_t *sl = wcsrchr(dll, L'\\');
            WIN32_FILE_ATTRIBUTE_DATA da;
            if (sl) { wcscpy(sl + 1, L"WinPlaySignIn.dll");
                if (GetFileAttributesExW(dll, GetFileExInfoStandard, &da) && CompareFileTime(&da.ftLastWriteTime, &seen) != 0) {
                    seen = da.ftLastWriteTime;
                    if (!signin_refresh_dll(self_elevated()) && !asked) {
                        asked = TRUE;
                        toast(L"Controller Sign-in Update Ready", L"Tray icon > Controller Sign-in, then Close", C_ACC2);
                    } } } }
    }
    wchar_t upd[MAX_PATH], old[MAX_PATH]; wcscpy(upd, g_exePath); wcscpy(old, g_exePath);
    wchar_t *d = wcsrchr(upd, L'.'); if (!d) return; wcscpy(d, L".update.exe");
    d = wcsrchr(old, L'.'); swprintf(d, 40, L".old-%llu.exe", (unsigned long long)GetTickCount64());
    {   /* clean up copies from before earlier updates (one still in use just stays until next time) */
        static double lastClean;
        if (t - lastClean > 30) {
            lastClean = t;
            wchar_t pat[MAX_PATH]; wcscpy(pat, g_exePath); wchar_t *dd = wcsrchr(pat, L'.'); if (dd) wcscpy(dd, L".old*.exe");
            wchar_t dir[MAX_PATH]; wcscpy(dir, g_exePath); wchar_t *sl = wcsrchr(dir, L'\\'); if (sl) sl[1] = 0;
            WIN32_FIND_DATAW fd; HANDLE fh = FindFirstFileW(pat, &fd);
            if (fh != INVALID_HANDLE_VALUE) { do { wchar_t f[MAX_PATH]; swprintf(f, MAX_PATH, L"%ls%ls", dir, fd.cFileName); DeleteFileW(f); } while (FindNextFileW(fh, &fd)); FindClose(fh); }
        }
    }
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(upd, GetFileExInfoStandard, &fa) || (!fa.nFileSizeLow && !fa.nFileSizeHigh)) return;
    FILETIME nowFt; GetSystemTimeAsFileTime(&nowFt);
    ULONGLONG age = (((ULONGLONG)nowFt.dwHighDateTime << 32) | nowFt.dwLowDateTime) - (((ULONGLONG)fa.ftLastWriteTime.dwHighDateTime << 32) | fa.ftLastWriteTime.dwLowDateTime);
    if (age < 30000000ULL) return;                                   /* still being written (3 s) */
    /* never in the middle of something: a game running, starting or just closing, the library or a menu open,
       the loading / closing black up, or a game WinPlay is still waiting to come back from */
    if (g_gamePid || g_gameProc || g_gameActive || launcher_is_open() || g_launchIdx >= 0 || g_gameGoneT >= 0 ||
        g_resumeLauncher || g_splashT0 >= 0 || g_backCoverT >= 0 || g_watchT0 >= 0 || ov.open || kb.open) { g_lastBusyT = t; return; }
    if (t - g_lastBusyT < 10) return;                              /* and calm for 10 s */
    if (!MoveFileExW(g_exePath, old, 0)) return;
    if (!MoveFileExW(upd, g_exePath, 0)) { MoveFileExW(old, g_exePath, 0); return; }
    if (g_instanceMtx) { CloseHandle(g_instanceMtx); g_instanceMtx = NULL; }
    STARTUPINFOW si = { sizeof si }; PROCESS_INFORMATION pi;
    wchar_t cl[MAX_PATH + 32]; swprintf(cl, MAX_PATH + 32, L"\"%ls\" --updated", g_exePath);
    if (CreateProcessW(g_exePath, cl, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        /* leave right now, for certain: tidy what Windows would otherwise keep (tray icon, hidden pointer, zoom) */
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        game_unpause(); game_pointer_show(); cursor_restore();
        if (g_magOn && pMagSetFS) pMagSetFS(1.0f, 0, 0);
        TerminateProcess(GetCurrentProcess(), 0);
    } else {   /* couldn't start the new one: put the old one back */
        MoveFileExW(g_exePath, upd, MOVEFILE_REPLACE_EXISTING); MoveFileExW(old, g_exePath, 0);
        g_instanceMtx = CreateMutexW(NULL, TRUE, L"Local\\WinPlaySingleInstance");
    }
}

/* temporary: where the time goes while a game is starting (slow frames go to cover-log.txt) */
static double g_tA, g_tB, g_tC, g_tD, g_tickEndPrev;
static void tick_body(void);
static volatile LONG64 g_heartbeat;     /* when WinPlay last got through a tick (watched while a game is frozen) */
static void tick(void) {
    InterlockedExchange64(&g_heartbeat, (LONG64)GetTickCount64());
    double t0 = now_s(), gap = g_tickEndPrev > 0 ? t0 - g_tickEndPrev : 0;
    g_tA = g_tB = g_tC = g_tD = t0;
    tick_body();
    double t1 = now_s();
    BOOL starting = g_launchIdx >= 0 || (launcher_is_open() && launcher_is_starting());
    if (starting && (t1 - t0 > 0.025 || gap > 0.045))
    {
        float up = 0, pr = 0; if (launcher_is_open()) launcher_frame_times(&up, &pr);
        dbg("slow frame: %.0f ms (before it, %.0f ms idle) - toast/overlay/update %.0f, controller %.0f, loading window %.0f, game watch %.0f, library drawing %.0f (of which image uploads %.0f, putting on screen %.0f)",
            (t1 - t0) * 1000, gap * 1000, (g_tA - t0) * 1000, (g_tB - g_tA) * 1000, (g_tC - g_tB) * 1000, (g_tD - g_tC) * 1000, (t1 - g_tD) * 1000, up, pr);
    }
    g_tickEndPrev = now_s();
}
static void tick_body(void) {
    static double last; double t = now_s();
    double dt = last ? t - last : 0.008; last = t; if (dt > 0.05) dt = 0.05;

    toast_tick();
    perf_tick(t);
    if (g_gameHide && !g_gameProc && !g_gamePid && g_launchIdx < 0 && g_gameGoneT < 0 && g_watchT0 < 0) game_pointer_show();
    /* while a game starts (and its first minute), keep the hidden pointer off the screen's edges: resting on the
       bottom edge pops an auto-hiding taskbar up over the loading screen / game */
    {
        static double lastPark;
        BOOL booting = g_launchIdx >= 0 || g_splashT0 >= 0 || (g_gameProc && g_gameStartT > 0 && t - g_gameStartT < 60);
        if (g_gameHide && booting && t - lastPark > 0.2) {
            lastPark = t; POINT c; GetCursorPos(&c);
            MONITORINFO mi = { sizeof mi }; GetMonitorInfoW(MonitorFromPoint(c, MONITOR_DEFAULTTONEAREST), &mi);
            RECT m = mi.rcMonitor; int e = 6;
            if (c.y >= m.bottom - e || c.y <= m.top + e - 1 || c.x <= m.left + e - 1 || c.x >= m.right - e) {
                int nx = c.x < m.left + 100 ? m.left + (m.right - m.left) / 2 : c.x >= m.right - 100 ? m.left + (m.right - m.left) / 2 : c.x;
                int ny = m.top + (m.bottom - m.top) / 2;
                SetCursorPos(nx, ny); g_lastSetX = nx; g_lastSetY = ny; g_px = nx; g_py = ny;   /* (not "the mouse was used") */
            }
        }
    }
    self_update_check(t);
    if (kb.open) {
        if (kb.flashR >= 0 && t - kb.flashT > 0.12) { kb.flashR = -1; kb_render(); }
        else if (t - kb.t0 < 0.2) kb_render();
    }
    BOOL animating = g_toastT0 >= 0 || (kb.open && t - kb.t0 < 0.2) || (kb.open && kb.flashR >= 0);

    g_tA = now_s();
    poll_controller(t);
    players_tick(t);
    { static double st0; static BOOL probed; if (!st0) st0 = t; if (!probed && t - st0 > 30) { probed = TRUE; steam_order_sync(); } }   /* temporary: what Steam offers */
    g_tB = now_s();
    {   /* while a game is starting, WinPlay runs a notch above normal so its animation stays smooth */
        static BOOL boosted;
        BOOL want = g_launchIdx >= 0 || g_splashT0 >= 0;
        if (want != boosted) { boosted = want; SetPriorityClass(GetCurrentProcess(), want ? ABOVE_NORMAL_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS); }
    }
    splash_tick(t);          /* before track_game: the black cover goes up before the library steps aside */
    g_tC = now_s();
    track_game(t);
    g_tD = now_s();
    { static double lastPT; if (t - lastPT >= 60) { lastPT = t; library_tick_playtime(g_sessionStart >= 0 ? g_gameId : NULL); } }
    { static double lastSS; if (g_sessionStart >= 0 && t - lastSS >= 5) { lastSS = t; sess_sample(); } }
    if (g_quickFromLib) {
        static double qc;
        if (!launcher_is_open()) g_quickFromLib = FALSE;
        else if (t - qc > 0.5) {
            qc = t;
            const wchar_t *qexe = L"GHelper.exe";
            if (cfg.quickAppPath[0]) { const wchar_t *b = wcsrchr(cfg.quickAppPath, L'\\'); qexe = b ? b + 1 : cfg.quickAppPath; }
            DWORD qp = find_process(qexe, NULL);
            if (t - g_quickOpenedAt > (qp ? 1.0 : 8.0) && (!qp || !quick_app_window_visible(qp))) {
                g_quickFromLib = FALSE; g_lptr = FALSE; release_all_mouse();
                HWND lh = launcher_hwnd(); if (lh) bring_to_front(lh);
            }
        }
        if (g_quickFromLib) g_quickCheckAt = -1;           /* the library handles it, no toasts */
    }
    if (g_quickCheckAt >= 0 && t >= g_quickCheckAt) {        /* did the quick app open or close? */
        g_quickCheckAt = -1;
        if (quick_app_window_visible(g_quickPid)) {
            if (g_gameActive && !g_override) { g_override = TRUE; g_quickOverride = TRUE; }   /* mouse for its window */
            if (!g_mouseOn) g_mouseOn = TRUE;
            toast(cfg.quickAppName, g_gameActive || g_quickOverride ? L"Mouse mode on until you're back in your game" : L"Mouse mode is on", C_ACC2);
        } else {
            if (g_quickOverride) { g_quickOverride = FALSE; g_override = FALSE; release_all_mouse(); }
            focus_next_window();
            g_lastGameCheck = 0;
        }
        tray_update_tip();
    }

    /* game detection, once a second (skipped entirely while no controller is connected) */
    if (g_pad >= 0 && t - g_lastGameCheck > 1.0) {
        g_lastGameCheck = t;
        BOOL game = foreground_is_game();
        if (g_quickOverride && game && g_gameActive) {
            HWND fg = GetForegroundWindow(); wchar_t qn[MAX_PATH] = L""; DWORD pid = 0;
            GetWindowThreadProcessId(fg, &pid);
            DWORD qpid = find_process(cfg.quickAppPath[0] && wcsrchr(cfg.quickAppPath, L'\\') ? wcsrchr(cfg.quickAppPath, L'\\') + 1 : L"GHelper.exe", qn);
            if (pid != qpid && pid != GetCurrentProcessId()) {      /* back in the game: give it the controller again */
                g_quickOverride = FALSE; g_override = FALSE; release_all_mouse(); cursor_restore();
                toast(L"Back to Your Game", NULL, C_ACC2); tray_update_tip();
            }
        }
        if (game != g_gameActive) {
            BOOL wasOn = effective_on();
            g_gameActive = game;
            if (!game) g_override = FALSE;
            if (game && game_wants_mouse()) {
                g_override = TRUE; if (!g_mouseOn) g_mouseOn = TRUE;
                toast(L"Mouse Mode On", L"You turned it on for this game", C_A);
            } else if (game && wasOn) {
                kb_hide(); release_all_mouse();
                { wchar_t m2[64]; swprintf(m2, 64, L"%ls is stepping aside", g_appName); toast(L"Game Detected", m2, C_ACC2); }
                SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
            } else if (!game && g_mouseOn && g_pad >= 0 && !launcher_is_open() && !g_resumeLauncher && !g_quickOverride) {
                toast(L"Back to the Desktop", L"Mouse mode is on", C_A);
            }
            tray_update_tip();
        }
    }

    if (g_pad < 0) {
        cursor_restore();
        if (launcher_is_open()) { g_btn = g_prevBtn = 0; launcher_tick(t); set_period(launcher_in_front() ? 4 : 33); return; }
        set_period(animating ? 16 : 1000); return;   /* no controller: nap, check once a second */
    }

    g_prevBtn = g_btn;
    g_lt = g_xs.Gamepad.bLeftTrigger / 255.f; g_rt = g_xs.Gamepad.bRightTrigger / 255.f;
    DWORD b = g_xs.Gamepad.wButtons & 0xF3FF;
    { Pad *pp = pad_find(g_pilot); if (pp && SDL_GetGamepadButton(pp->gp, SDL_GAMEPAD_BUTTON_TOUCHPAD)) b |= VB_TOUCH; }
    if (g_lt > 0.5f || ((g_prevBtn & VB_LT) && g_lt > 0.3f)) b |= VB_LT;
    if (g_rt > 0.5f || ((g_prevBtn & VB_RT) && g_rt > 0.3f)) b |= VB_RT;
    g_suppress &= b;
    g_btn = b & ~g_suppress;

    /* L3 + R3 + View held for 3 s = force close the frozen game / app in front (a buzz each second; let go to cancel) */
    {
        static double fc0 = -1; static int stage; static BOOL done;
        DWORD fcMask = XINPUT_GAMEPAD_LEFT_THUMB | XINPUT_GAMEPAD_RIGHT_THUMB | XINPUT_GAMEPAD_BACK;
        if ((b & fcMask) == fcMask) {
            if (fc0 < 0 && !done) { fc0 = t; stage = 0; toast(L"Keep Holding to Force Close", L"Let go to cancel", 0xE5483D); }
            if (fc0 >= 0) {
                int st = (int)(t - fc0);
                if (st > stage && st < 3) { stage = st; haptic(HAP_PRESS); }
                if (t - fc0 >= 3.0) { fc0 = -1; done = TRUE; g_suppress |= b; g_btn = 0; force_close(); return; }
            }
            g_suppress |= fcMask; g_btn &= ~fcMask;                 /* while held, these buttons do nothing else */
        } else {
            if (fc0 >= 0) toast(L"Force Close Cancelled", NULL, 0x6b7080);
            fc0 = -1;
            if (!(b & fcMask)) done = FALSE;                          /* fully let go: ready for next time */
        }
    }

    /* View + D-pad: system volume (Up / Down, held = repeat; Left = mute). View's own tap action is skipped. */
    {
        static double next; static DWORD heldDir;
        DWORD dirs = XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_LEFT;
        DWORD d = (b & XINPUT_GAMEPAD_BACK) ? (b & dirs) : 0;
        if (d & XINPUT_GAMEPAD_DPAD_UP) d = XINPUT_GAMEPAD_DPAD_UP; else if (d & XINPUT_GAMEPAD_DPAD_DOWN) d = XINPUT_GAMEPAD_DPAD_DOWN;
        if (d) {
            g_suppress |= XINPUT_GAMEPAD_BACK | dirs; g_btn &= ~(XINPUT_GAMEPAD_BACK | dirs);
            g_viewTapAt = -1; g_viewDirty = TRUE;
            if (d != heldDir) {                                  /* fresh press */
                heldDir = d; next = t + 0.40;
                tap_vk(d == XINPUT_GAMEPAD_DPAD_UP ? VK_VOLUME_UP : d == XINPUT_GAMEPAD_DPAD_DOWN ? VK_VOLUME_DOWN : VK_VOLUME_MUTE);
                haptic(HAP_TICK);
            } else if (d != XINPUT_GAMEPAD_DPAD_LEFT && t >= next) {   /* held: keep going */
                next = t + 0.08;
                tap_vk(d == XINPUT_GAMEPAD_DPAD_UP ? VK_VOLUME_UP : VK_VOLUME_DOWN);
            }
        } else heldDir = 0;
    }

    /* LB + RB + LT + RT together = G-Helper, anywhere (even in a game: it's almost impossible to press by accident) */
    {
        static BOOL latched;
        DWORD all4 = XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_RIGHT_SHOULDER | VB_LT | VB_RT;
        if ((b & all4) == all4) {
            if (!latched) {
                latched = TRUE;
                g_suppress |= b; g_btn = 0;                     /* none of these presses do anything else */
                kb_hide(); release_all_mouse();
                if (launcher_is_open()) {                       /* keep the library open underneath */
                    BOOL opened2 = open_quick_app();
                    if (opened2) { g_quickFromLib = TRUE; g_lptr = TRUE; POINT p; GetCursorPos(&p); g_px = p.x; g_py = p.y; }
                    else if (g_quickFromLib) { g_quickFromLib = FALSE; g_lptr = FALSE; HWND lh = launcher_hwnd(); if (lh) bring_to_front(lh); }
                    tray_update_tip();
                    return;
                }
                BOOL opened = open_quick_app();
                if (!opened && g_quickHidden) {
                    if (g_quickOverride) { g_quickOverride = FALSE; g_override = FALSE; }
                    g_lastGameCheck = 0; tray_update_tip();
                    return;
                }
                /* the result (opened or closed) is checked a moment later in quick_app_check() */
                tray_update_tip();
                return;
            }
        } else if (!(b & all4)) latched = FALSE;
    }

    BOOL active = g_btn || abs(g_xs.Gamepad.sThumbLX) > 6000 || abs(g_xs.Gamepad.sThumbLY) > 6000 ||
                  abs(g_xs.Gamepad.sThumbRX) > 6000 || abs(g_xs.Gamepad.sThumbRY) > 6000 || g_lt > 0.1f || g_tpDown;
    if (active) g_lastInput = t;

    quit_check(t);
    if (ov.open) { ov_tick(t); set_period(t - ov.t0 < 0.25 ? 8 : 16); return; }
    /* the game library takes over the controller while it's open */
    if (launcher_is_open()) {
        /* hold View + Menu: switch between controller navigation and a mouse pointer, right in the library */
        static double c0 = -1; static BOOL fired;
        if (down(XINPUT_GAMEPAD_BACK) && down(XINPUT_GAMEPAD_START)) {
            if (c0 < 0) { c0 = t; fired = FALSE; }
            g_viewDirty = g_menuDirty = TRUE;
            if (!fired && t - c0 > 0.5) {
                fired = TRUE; g_lptr = !g_lptr; haptic(HAP_PRESS);
                if (g_lptr) game_pointer_show();
                if (g_lptr) { POINT p; GetCursorPos(&p); g_px = (float)p.x; g_py = (float)p.y; }
                else { release_all_mouse(); }
                toast(g_lptr ? L"Mouse Mode On" : L"Mouse Mode Off", g_lptr ? L"In the library  \u2022  hold View + Menu to go back" : L"Back to controller navigation", g_lptr ? C_A : 0x6b7080);
            }
        } else c0 = -1;
        if (g_lptr) {
            launcher_tick_pointer(t);                       /* draws the library, no controller navigation */
            cursor_restore();
            if (launcher_is_open()) tick_mouse_mode(t, dt);
            set_period(4); return;
        }
        cursor_restore(); launcher_tick(t); set_period(launcher_in_front() ? 4 : 33); return;
    }

    handle_chord(t);

    /* Home (a single click, never a hold): keyboard -> close it, desktop -> game library */
    if (g_homeClicks) {
        g_homeClicks = 0;
        if (kb.open) kb_hide();
        else if (!g_gameActive) { launcher_show(); return; }
        else if (cfg.homeInGames) { ov_show(); return; }
    }

    if (!effective_on()) {
        cursor_restore();
        set_period(animating ? 16 : 100);    /* barely awake: just listening for the toggle */
        return;
    }
    if (g_gameHide) game_pointer_show();        /* mouse mode on: the pointer is wanted */
    if (kb.open) { cursor_restore(); tick_keyboard_mode(t, dt); }
    else { tick_mouse_mode(t, dt); cursor_autohide(t, active); }

    /* fast polling while in use, relaxed when the controller sits idle */
    int want = (t - g_lastInput < 5.0 || kb.open || animating) ? 8 : 33;
    set_period(want);
}



/* ------------------------------------------------------------------ */
/*  Entry point                                                        */
/* ------------------------------------------------------------------ */
int WINAPI WinMain(HINSTANCE hi, HINSTANCE hp, LPSTR cmd, int show) {
    (void)hp; (void)cmd; (void)show;
    if (cmd && strstr(cmd, "--signin-setup")) return signin_setup_run();
    g_mainThread = GetCurrentThreadId();
    CloseHandle(CreateThread(NULL, 0, pause_watchdog, NULL, 0, NULL));   /* see pause_watchdog */
    SetUnhandledExceptionFilter(crash_unpause);
    if (cmd && strstr(cmd, "--perf-preview")) {   /* developer check: draw the overlay with sample numbers into perf-preview.bmp */
        g_uiFace = L"Segoe UI";
        pf.wnd = NULL; g_fpsOk = TRUE; pf.fps = 87; pf.cpu = 34; pf.cpuT = 71; pf.gpu = 92; pf.gpuT = 66; pf.vramU = 5200; pf.vramT = 8192;
        pf.ramU = 14100; pf.ramT = 32768; pf.bat = 80; pf.plugged = 1;
        for (int i = 0; i < 120; i++) g_fh[i] = 86 + (float)((i * 7) % 5) - (i >= 60 && i < 64 ? 35.f : 0) - (i == 95 ? 20.f : 0);
        g_fhHead = 120;
        perf_render();
        FILE *f = _wfopen(L"perf-preview.bmp", L"wb");
        if (f && pf.cv.px) {
            int w = pf.cv.w, h = pf.cv.h; BITMAPFILEHEADER fh = { 0x4D42, 0, 0, 0, sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) };
            BITMAPINFOHEADER bh = { sizeof bh, w, -h, 1, 32, BI_RGB };
            fh.bfSize = fh.bfOffBits + w * h * 4;
            /* flatten onto a mid-grey "game" so the see-through panel is visible */
            DWORD *o = (DWORD *)malloc((size_t)w * h * 4);
            for (int i = 0; i < w * h; i++) { DWORD c = pf.cv.px[i]; int a = c >> 24; int bg = 0x50;
                int r = ((c >> 16) & 255) + bg * (255 - a) / 255, g = ((c >> 8) & 255) + bg * (255 - a) / 255, b = (c & 255) + bg * (255 - a) / 255;
                o[i] = 0xFF000000 | (r << 16) | (g << 8) | b; }
            fwrite(&fh, sizeof fh, 1, f); fwrite(&bh, sizeof bh, 1, f); fwrite(o, 4, (size_t)w * h, f); fclose(f); free(o);
        }
        return 0;
    }
    if (cmd && strstr(cmd, "--qm-preview")) {   /* developer check: draw the quick menu into qm-preview.bmp */
        g_uiFace = L"Segoe UI"; ov.s = 1.0f; ov_fonts(1.0f);
        wcscpy(ov.name, L"Fortnite"); ov.sessionStart = now_s() - 42 * 60;
        ov.nItems = 0;
        ov.items[ov.nItems++] = OV_RESUME; ov.items[ov.nItems++] = OV_LIBRARY; ov.items[ov.nItems++] = OV_CONTROLLERS;
        ov.items[ov.nItems++] = OV_DESKTOP; ov.items[ov.nItems++] = OV_START; ov.items[ov.nItems++] = OV_QUIT;
        ov.nTiles = ov.nItems; ov.items[ov.nItems++] = OV_VOLUME; ov.items[ov.nItems++] = OV_PERF; ov.items[ov.nItems++] = OV_MOUSE; ov.items[ov.nItems++] = OV_QUICK;
        wcscpy(cfg.quickAppName, L"G-Helper");
        ov.sel = strstr(cmd, "--row") ? 7 : 1; ov.pauseFailed = strstr(cmd, "--nopause") != NULL;
        ov.W = 540; ov.H = (int)(24 + 24 + 96 + 18 + 26 + 2 * 92 + 12 + 22 + 24 + 4 * 52 + 6 + 44 + 24) + (ov.pauseFailed ? 26 : 0);
        ov.t0 = now_s() - 10;
        ov_build_base(); ov_render();
        FILE *f = _wfopen(L"qm-preview.bmp", L"wb");
        if (f && ov.cv.px) {
            int w = ov.cv.w, h = ov.cv.h; BITMAPFILEHEADER fh = { 0x4D42, 0, 0, 0, sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) };
            BITMAPINFOHEADER bh = { sizeof bh, w, -h, 1, 32, BI_RGB };
            fh.bfSize = fh.bfOffBits + w * h * 4;
            DWORD *o = (DWORD *)malloc((size_t)w * h * 4);
            for (int i = 0; i < w * h; i++) { DWORD c = ov.cv.px[i]; int a = c >> 24; int bg = 0x40;
                int r = ((c >> 16) & 255) + bg * (255 - a) / 255, g = ((c >> 8) & 255) + bg * (255 - a) / 255, b = (c & 255) + bg * (255 - a) / 255;
                o[i] = 0xFF000000 | (r << 16) | (g << 8) | b; }
            fwrite(&fh, sizeof fh, 1, f); fwrite(&bh, sizeof bh, 1, f); fwrite(o, 4, (size_t)w * h, f); fclose(f); free(o);
        }
        return 0;
    }
    signin_reset_fails();      /* you're signed in: lift the 3-wrong-codes lock */
    BOOL wantLibrary = cmd && strstr(cmd, "--library") != NULL;      /* e.g. started by Sunshine for Moonlight */
    if (cmd && strstr(cmd, "--stream")) {
        /* Apollo / Sunshine app command: show the library, then stay running until you close it (or WinPlay quits),
           so the streaming session ends when you're done. WinPlay itself keeps running as usual. */
        HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"Local\\WinPlayShowLibrary");
        if (!ev) {   /* not running yet: start it normally and wait for it to be ready */
            wchar_t exe[MAX_PATH]; GetModuleFileNameW(NULL, exe, MAX_PATH);
            STARTUPINFOW si = { sizeof si }; PROCESS_INFORMATION pi;
            if (CreateProcessW(exe, NULL, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
            for (int i = 0; i < 150 && !ev; i++) { Sleep(100); ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"Local\\WinPlayShowLibrary"); }
            if (!ev) return 1;
        }
        HANDLE closed = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, L"Local\\WinPlayLibraryClosed");
        if (closed) ResetEvent(closed);
        SetEvent(ev); CloseHandle(ev);
        HANDLE running = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\WinPlaySingleInstance");
        HANDLE w[2]; int n = 0;
        if (closed) w[n++] = closed;
        if (running) w[n++] = running;          /* WinPlay quit entirely: done too */
        if (n) WaitForMultipleObjects(n, w, FALSE, INFINITE);
        return 0;
    }
    BOOL updated = cmd && strstr(cmd, "--updated") != NULL;
    if (updated) {   /* an older copy that never finished closing would block the next update: end it */
        wchar_t me[MAX_PATH], dir[MAX_PATH]; GetModuleFileNameW(NULL, me, MAX_PATH); wcscpy(dir, me);
        wchar_t *sl = wcsrchr(dir, L'\\'); if (sl) sl[1] = 0; size_t dl = wcslen(dir);
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W pe = { sizeof pe };
            for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
                if (pe.th32ProcessID == GetCurrentProcessId() || _wcsnicmp(pe.szExeFile, L"WinPlay", 7) != 0) continue;
                HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                if (!ph) continue;
                wchar_t path[MAX_PATH]; DWORD n = MAX_PATH;
                if (QueryFullProcessImageNameW(ph, 0, path, &n) && !_wcsnicmp(path, dir, dl)) TerminateProcess(ph, 0);
                CloseHandle(ph);
            }
            CloseHandle(snap);
        }
    }
    HANDLE mtx = NULL;
    for (int tries = 0; ; tries++) {      /* after an update the old copy may still be closing */
        mtx = CreateMutexW(NULL, TRUE, L"Local\\WinPlaySingleInstance");
        if (GetLastError() != ERROR_ALREADY_EXISTS || !updated || tries >= 50) break;
        CloseHandle(mtx); mtx = NULL; Sleep(100);
    }
    g_instanceMtx = mtx;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        /* already running: ask it to show the game library (works across admin / non-admin), then leave quietly */
        HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"Local\\WinPlayShowLibrary");
        if (ev) { SetEvent(ev); CloseHandle(ev); return 0; }
        if (!wantLibrary) MessageBoxW(NULL, L"It's already running.\nLook for its icon in the system tray.", g_appName, MB_OK | MB_ICONINFORMATION);
        return 0;
    }
    /* anyone in this session may poke this (a second start, Sunshine, a shortcut): shows the library */
    HANDLE g_showEvt = NULL;
    {
        PSECURITY_DESCRIPTOR sd = NULL; SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, FALSE };
        if (ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;GA;;;WD)S:(ML;;NW;;;LW)", SDDL_REVISION_1, &sd, NULL)) sa.lpSecurityDescriptor = sd;
        g_showEvt = CreateEventW(sd ? &sa : NULL, FALSE, FALSE, L"Local\\WinPlayShowLibrary");
        g_closedEvt = CreateEventW(sd ? &sa : NULL, TRUE, FALSE, L"Local\\WinPlayLibraryClosed");
        if (sd) LocalFree(sd);
    }
    { typedef BOOL (WINAPI *PFN)(HANDLE); HMODULE u = GetModuleHandleW(L"user32.dll");
      PFN f = u ? (PFN)(void *)GetProcAddress(u, "SetProcessDpiAwarenessContext") : NULL;
      if (f) f((HANDLE)(LONG_PTR)-4); else SetProcessDPIAware(); }

    GetModuleFileNameW(NULL, g_exePath, MAX_PATH);
    wcscpy(g_iniPath, g_exePath);
    wchar_t *dot = wcsrchr(g_iniPath, L'.'); if (dot) wcscpy(dot, L".ini"); else wcscat(g_iniPath, L".ini");
    if (GetFileAttributesW(g_iniPath) == INVALID_FILE_ATTRIBUTES) {   /* settings from before the rename */
        wchar_t old[MAX_PATH]; wcscpy(old, g_iniPath); wchar_t *b = wcsrchr(old, L'\\');
        if (b) { wcscpy(b + 1, L"PadPilot.ini"); if (GetFileAttributesW(old) != INVALID_FILE_ATTRIBUTES) MoveFileW(old, g_iniPath); }
    }
    BOOL firstRun = GetFileAttributesW(g_iniPath) == INVALID_FILE_ATTRIBUTES;
    load_config();
    update_init(g_exePath, cfg.checkUpdates);
    if (cfg.autoKeyboard) windows_touch_kb(FALSE);
    if (cfg.runAsAdmin && !self_elevated() && !(cmd && strstr(cmd, "--stay"))) {
        /* Run as Administrator is on, but this copy was started without it: start the admin copy instead */
        wchar_t sc[MAX_PATH]; GetSystemDirectoryW(sc, MAX_PATH); wcscat(sc, L"\\schtasks.exe");
        wchar_t cl[160] = L"schtasks.exe /Run /TN WinPlay";
        STARTUPINFOW si = { sizeof si }; si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE; PROCESS_INFORMATION pi;
        if (g_instanceMtx) { ReleaseMutex(g_instanceMtx); CloseHandle(g_instanceMtx); g_instanceMtx = NULL; }
        if (CreateProcessW(sc, cl, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
            DWORD code = 1; WaitForSingleObject(pi.hProcess, 8000); GetExitCodeProcess(pi.hProcess, &code);
            CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
            if (code == 0) return 0;
        }
        g_instanceMtx = CreateMutexW(NULL, TRUE, L"Local\\WinPlaySingleInstance");   /* no task: carry on without admin */
    }
    migrate_run_key();
    if (firstRun || startup_enabled()) startup_set(TRUE);   /* also refreshes the path after an update/move */
    g_mouseOn = cfg.mouseAtStartup;

    g_uiFace = font_exists(L"Segoe UI Variable Text") ? L"Segoe UI Variable Text" : L"Segoe UI";
    SystemParametersInfoW(SPI_SETCURSORS, 0, NULL, 0);   /* undo a hidden pointer left by a forced close */
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5_PLAYER_LED, "0");     /* don't change PlayStation player lights */
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");   /* we never have focus: read controllers anyway */
    SDL_SetHint(SDL_HINT_APP_NAME, "WinPlay");
    if (!SDL_Init(SDL_INIT_GAMEPAD))
        MessageBoxW(NULL, L"Couldn't start controller support (SDL3.dll missing?).", g_appName, MB_OK | MB_ICONWARNING);
    library_init();
    library_scan(g_iniPath);
    art_start(cfg.sgdbKey);

    WNDCLASSEXW wc = { sizeof wc };
    wc.hInstance = hi; wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hIcon = LoadIconW(hi, MAKEINTRESOURCEW(IDI_APP));
    wc.lpfnWndProc = main_proc; wc.lpszClassName = L"PadPilotMain"; RegisterClassExW(&wc);
    wc.lpfnWndProc = kb_proc;   wc.lpszClassName = L"PadPilotKeyboard"; RegisterClassExW(&wc);
    wc.lpfnWndProc = DefWindowProcW; wc.lpszClassName = L"PadPilotToast"; RegisterClassExW(&wc);

    g_main = CreateWindowExW(0, L"PadPilotMain", APP_NAME, 0, 0, 0, 0, 0, NULL, NULL, hi, NULL);
    kb.wnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                             L"PadPilotKeyboard", L"PadPilot Keyboard", WS_POPUP, 0, 0, 10, 10, NULL, NULL, hi, NULL);
    g_ovWnd = ov.wnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"PadPilotToast", L"PadPilot Quick Menu", WS_POPUP, 0, 0, 10, 10, NULL, NULL, hi, NULL);
    g_toastWnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
                                 L"PadPilotToast", L"PadPilot", WS_POPUP, 0, 0, 10, 10, NULL, NULL, hi, NULL);
    SetWindowDisplayAffinity(g_toastWnd, 0x11 /* WDA_EXCLUDEFROMCAPTURE: notifications stay out of screenshots and clips (Windows 10 2004+) */);
    kb.flashR = -1;

    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    tray_add();


    g_timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!g_timer) g_timer = CreateWaitableTimerW(NULL, FALSE, NULL);
    set_period(8);

    /* stay invisible at startup; controllers already plugged in announce themselves */
    { SDL_Event e; while (SDL_PollEvent(&e)) pads_event(&e, now_s()); }
    if (cfg.consoleLoading) splash_init();
    if ((int)ini_float(L"InGame", L"PerfOverlay", 0)) perf_set(TRUE);          /* load Windows' magnifier now, so the first zoom isn't late */
    if ((cfg.launcherAtStartup && g_pilot) || wantLibrary) launcher_show();

    MSG msg;
    for (;;) {
        HANDLE waits[2] = { g_timer, g_showEvt };
        DWORD r = MsgWaitForMultipleObjects(g_showEvt ? 2 : 1, waits, FALSE, INFINITE, QS_ALLINPUT);
        if (r == WAIT_OBJECT_0) tick();
        else if (g_showEvt && r == WAIT_OBJECT_0 + 1) launcher_show();
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) goto done;
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
    }
done:
    game_unpause();
    game_pointer_show();
    cursor_restore();
    release_all_mouse();
    launcher_hide();
    SDL_Quit();
    splash_end();
    if (pf.on) { etw_stop(); }
    if (g_instanceMtx) { ReleaseMutex(g_instanceMtx); CloseHandle(g_instanceMtx); g_instanceMtx = NULL; }
    return 0;
}

static BOOL perf_on(void) { return pf.on; }
static void perf_toggle(void) { perf_set(!pf.on); }
