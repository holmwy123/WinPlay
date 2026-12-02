/* setup.c - WinPlay-Setup.exe: installs (or updates) WinPlay for the current user. No admin needed.
   Files go in %LOCALAPPDATA%\Programs\WinPlay (the same place earlier installs used), plus a Start menu shortcut and an
   entry in Settings > Apps. Your WinPlay.ini and library are never touched.
     WinPlay-Setup.exe            ask once, then install / update, then start WinPlay
     WinPlay-Setup.exe /S         the same with no questions
     WinPlaySetup.exe /uninstall  (what Settings > Apps runs)                                                     */
#define COBJMACROS
#include <windows.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <wchar.h>
#include "version.h"

#define UNINST_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\WinPlay"
#define RUN_KEY    L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"

enum { R_EXE = 101, R_SDL, R_SIGNIN, R_LICENSE, R_NOTICE, R_ICO };
static const struct { int id; const wchar_t *name; } PAYLOAD[] = {
    { R_SDL, L"SDL3.dll" }, { R_SIGNIN, L"WinPlaySignIn.dll" }, { R_LICENSE, L"LICENSE.txt" }, { R_NOTICE, L"NOTICE.txt" }, { R_ICO, L"WinPlay.ico" },
    { R_EXE, L"WinPlay.exe" },                                   /* last: the program itself */
};

static BOOL g_silent;
static HANDLE g_mtx;
static wchar_t g_dir[MAX_PATH], g_self[MAX_PATH];

static void say(const wchar_t *text, UINT icon) { if (!g_silent) MessageBoxW(NULL, text, L"WinPlay Setup", MB_OK | icon | MB_SETFOREGROUND); }

/* end any running WinPlay that lives in the install folder (so its files can be replaced) */
static void stop_in(const wchar_t *dir) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe = { sizeof pe }; size_t dl = wcslen(dir);
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        if (pe.th32ProcessID == GetCurrentProcessId() || (_wcsnicmp(pe.szExeFile, L"WinPlay", 7) != 0 && _wcsnicmp(pe.szExeFile, L"PadPilot", 8) != 0)) continue;
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID); if (!p) continue;
        wchar_t path[MAX_PATH]; DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(p, 0, path, &n) && _wcsnicmp(path, dir, dl) == 0) { TerminateProcess(p, 0); WaitForSingleObject(p, 3000); }
        CloseHandle(p);
    }
    CloseHandle(snap);
}
static wchar_t g_old[MAX_PATH];          /* the folder from the PadPilot days */
static void stop_winplay(void) { stop_in(g_dir); stop_in(g_old); }

/* does a scheduled task of that name exist (what "Run as Administrator" in WinPlay's settings creates)? */
static BOOL run_hidden(const wchar_t *cmdline, BOOL wait, DWORD *code) {
    wchar_t cl[2048]; wcsncpy(cl, cmdline, 2047); cl[2047] = 0;
    STARTUPINFOW si = { sizeof si }; si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE; PROCESS_INFORMATION pi;
    if (!CreateProcessW(NULL, cl, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return FALSE;
    if (wait) { WaitForSingleObject(pi.hProcess, 20000); if (code) GetExitCodeProcess(pi.hProcess, code); }
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess); return TRUE;
}
static BOOL task_exists(const wchar_t *name) {
    wchar_t c[200]; swprintf(c, 200, L"schtasks.exe /Query /TN %ls", name); DWORD code = 1;
    return run_hidden(c, TRUE, &code) && code == 0;
}
static BOOL is_elevated(void) {
    HANDLE t; TOKEN_ELEVATION e; DWORD n; BOOL r = FALSE;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) { if (GetTokenInformation(t, TokenElevation, &e, sizeof e, &n)) r = e.TokenIsElevated != 0; CloseHandle(t); }
    return r;
}

/* write one embedded file; a file that's in use is renamed out of the way first (Windows allows that) */
static BOOL put(int id, const wchar_t *name) {
    HRSRC r = FindResourceW(NULL, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10)); if (!r) return FALSE;
    HGLOBAL g = LoadResource(NULL, r); DWORD sz = SizeofResource(NULL, r); const void *data = g ? LockResource(g) : NULL;
    if (!data || !sz) return FALSE;
    wchar_t dest[MAX_PATH], tmp[MAX_PATH + 16];
    swprintf(dest, MAX_PATH, L"%ls\\%ls", g_dir, name); swprintf(tmp, MAX_PATH + 16, L"%ls.new", dest);
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    DWORD w = 0; BOOL ok = WriteFile(h, data, sz, &w, NULL) && w == sz; CloseHandle(h);
    if (!ok) { DeleteFileW(tmp); return FALSE; }
    if (!MoveFileExW(tmp, dest, MOVEFILE_REPLACE_EXISTING)) {
        wchar_t old[MAX_PATH + 32]; swprintf(old, MAX_PATH + 32, L"%ls.old-%lu", dest, GetTickCount());
        if (!MoveFileExW(dest, old, 0) || !MoveFileExW(tmp, dest, 0)) { DeleteFileW(tmp); return FALSE; }
    }
    return TRUE;
}

static void tidy_old(void) {      /* leftovers from files that were in use during an earlier update */
    wchar_t pat[MAX_PATH]; swprintf(pat, MAX_PATH, L"%ls\\*.old*", g_dir);
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do { wchar_t f[MAX_PATH]; swprintf(f, MAX_PATH, L"%ls\\%ls", g_dir, fd.cFileName); DeleteFileW(f); } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static BOOL start_menu_link(const wchar_t *target, BOOL create) {
    wchar_t path[MAX_PATH];
    if (FAILED(SHGetFolderPathW(NULL, CSIDL_PROGRAMS, NULL, 0, path))) return FALSE;
    wcscat(path, L"\\WinPlay.lnk");
    if (!create) return DeleteFileW(path);
    BOOL ok = FALSE; IShellLinkW *sl = NULL;
    if (SUCCEEDED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&sl))) {
        IPersistFile *pf = NULL;
        IShellLinkW_SetPath(sl, target); IShellLinkW_SetWorkingDirectory(sl, g_dir);
        IShellLinkW_SetDescription(sl, L"WinPlay - your PC from a controller");
        if (SUCCEEDED(IShellLinkW_QueryInterface(sl, &IID_IPersistFile, (void **)&pf))) {
            ok = SUCCEEDED(IPersistFile_Save(pf, path, TRUE)); IPersistFile_Release(pf);
        }
        IShellLinkW_Release(sl);
    }
    return ok;
}

static void reg_str(HKEY k, const wchar_t *n, const wchar_t *v) { RegSetValueExW(k, n, 0, REG_SZ, (const BYTE *)v, (DWORD)((wcslen(v) + 1) * sizeof(wchar_t))); }
static void reg_dw(HKEY k, const wchar_t *n, DWORD v) { RegSetValueExW(k, n, 0, REG_DWORD, (const BYTE *)&v, sizeof v); }

static void launch(const wchar_t *exe) {
    STARTUPINFOW si = { sizeof si }; PROCESS_INFORMATION pi; wchar_t cl[MAX_PATH + 4];
    swprintf(cl, MAX_PATH + 4, L"\"%ls\"", exe);
    if (CreateProcessW(exe, cl, NULL, NULL, FALSE, 0, NULL, g_dir, &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
}

/* WinPlay set to run as administrator can only be replaced / restarted by an administrator: ask once, run again elevated */
static BOOL need_admin_and_relaunch(const wchar_t *cmd) {
    if (is_elevated() || !(task_exists(L"WinPlay") || task_exists(L"PadPilot"))) return FALSE;
    if (g_mtx) { CloseHandle(g_mtx); g_mtx = NULL; }       /* let the elevated copy start */
    SHELLEXECUTEINFOW sx = { sizeof sx }; sx.lpVerb = L"runas"; sx.lpFile = g_self; sx.lpParameters = cmd; sx.nShow = SW_SHOWNORMAL;
    if (ShellExecuteExW(&sx)) return TRUE;
    return FALSE;                                          /* said no: carry on without (it still works, just restarts it the normal way) */
}

static int do_install(const wchar_t *cmd) {
    wchar_t exe[MAX_PATH], me[MAX_PATH]; swprintf(exe, MAX_PATH, L"%ls\\WinPlay.exe", g_dir);
    if (need_admin_and_relaunch(cmd)) return 0;
    BOOL had = GetFileAttributesW(exe) != INVALID_FILE_ATTRIBUTES;
    if (!g_silent) {
        wchar_t q[600];
        swprintf(q, 600, had ? L"Update WinPlay to %ls?\n\nYour settings and library stay as they are." : L"Install WinPlay %ls?\n\nIt goes in:\n%ls\n\nNo administrator permission needed.",
                 WINPLAY_VERSION_W, g_dir);
        if (MessageBoxW(NULL, q, L"WinPlay Setup", MB_OKCANCEL | MB_ICONQUESTION | MB_SETFOREGROUND) != IDOK) return 0;
    }
    stop_winplay();
    SHCreateDirectoryExW(NULL, g_dir, NULL);
    for (size_t i = 0; i < sizeof PAYLOAD / sizeof PAYLOAD[0]; i++)
        if (!put(PAYLOAD[i].id, PAYLOAD[i].name)) {
            if (i == 0 || PAYLOAD[i].id == R_EXE) { wchar_t m[300]; swprintf(m, 300, L"Couldn't write %ls in\n%ls\n\nIs WinPlay running as administrator? Close it and try again.", PAYLOAD[i].name, g_dir); say(m, MB_ICONERROR); return 1; }
        }
    /* keep a copy of this installer: it's what "Uninstall" in Settings > Apps runs */
    wchar_t keep[MAX_PATH]; swprintf(keep, MAX_PATH, L"%ls\\WinPlaySetup.exe", g_dir);
    GetModuleFileNameW(NULL, me, MAX_PATH);
    if (_wcsicmp(me, keep) != 0) { wchar_t old[MAX_PATH + 32]; swprintf(old, MAX_PATH + 32, L"%ls.old-%lu", keep, GetTickCount());
        if (!CopyFileW(me, keep, FALSE)) { if (MoveFileExW(keep, old, 0)) CopyFileW(me, keep, FALSE); } }
    tidy_old();

    /* the folder wears the WinPlay logo */
    { wchar_t di[MAX_PATH], ic[MAX_PATH]; swprintf(di, MAX_PATH, L"%ls\\desktop.ini", g_dir); swprintf(ic, MAX_PATH, L"%ls\\WinPlay.ico", g_dir);
      SetFileAttributesW(di, FILE_ATTRIBUTE_NORMAL);
      HANDLE h = CreateFileW(di, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
      if (h != INVALID_HANDLE_VALUE) { static const char t[] = "[.ShellClassInfo]\r\nIconResource=WinPlay.ico,0\r\nInfoTip=WinPlay - your PC, run from a controller\r\n"; DWORD w; WriteFile(h, t, sizeof t - 1, &w, NULL); CloseHandle(h);
          SetFileAttributesW(di, FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM); SetFileAttributesW(ic, FILE_ATTRIBUTE_HIDDEN); SetFileAttributesW(g_dir, FILE_ATTRIBUTE_READONLY); } }

    /* from the PadPilot days: settings, start-up entry, start menu link, old folder, old task */
    { wchar_t oi[MAX_PATH], ni[MAX_PATH]; swprintf(oi, MAX_PATH, L"%ls\\PadPilot.ini", g_old); swprintf(ni, MAX_PATH, L"%ls\\WinPlay.ini", g_dir);
      if (GetFileAttributesW(oi) != INVALID_FILE_ATTRIBUTES && GetFileAttributesW(ni) == INVALID_FILE_ATTRIBUTES) CopyFileW(oi, ni, TRUE);
      if (GetFileAttributesW(g_old) != INVALID_FILE_ATTRIBUTES) {
          wchar_t from[MAX_PATH + 2]; ZeroMemory(from, sizeof from); wcsncpy(from, g_old, MAX_PATH - 1);
          SHFILEOPSTRUCTW fo = { 0 }; fo.wFunc = FO_DELETE; fo.pFrom = from; fo.fFlags = FOF_NO_UI | FOF_NOCONFIRMATION | FOF_SILENT; SHFileOperationW(&fo); }
      wchar_t lnk[MAX_PATH]; if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_PROGRAMS, NULL, 0, lnk))) { wcscat(lnk, L"\\PadPilot.lnk"); DeleteFileW(lnk); }
      HKEY rk; if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &rk) == ERROR_SUCCESS) {
          if (RegQueryValueExW(rk, L"PadPilot", NULL, NULL, NULL, NULL) == ERROR_SUCCESS) { RegDeleteValueW(rk, L"PadPilot"); wchar_t v[MAX_PATH + 4]; swprintf(v, MAX_PATH + 4, L"\"%ls\"", exe); reg_str(rk, L"WinPlay", v); }
          RegCloseKey(rk); }
      if (task_exists(L"PadPilot") && is_elevated()) {
          wchar_t ps[1800]; swprintf(ps, 1800, L"powershell.exe -NoProfile -ExecutionPolicy Bypass -Command \"Unregister-ScheduledTask -TaskName PadPilot -Confirm:$false -ErrorAction SilentlyContinue; "
              L"$a=New-ScheduledTaskAction -Execute '%ls'; $t=New-ScheduledTaskTrigger -AtLogOn -User $env:USERNAME; "
              L"$s=New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit ([TimeSpan]::Zero) -MultipleInstances IgnoreNew; "
              L"$p=New-ScheduledTaskPrincipal -UserId $env:USERNAME -RunLevel Highest -LogonType Interactive; Register-ScheduledTask -TaskName WinPlay -Action $a -Trigger $t -Settings $s -Principal $p -Force | Out-Null\"", exe);
          run_hidden(ps, TRUE, NULL); } }

    CoInitialize(NULL); start_menu_link(exe, TRUE); CoUninitialize();
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, UNINST_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) == ERROR_SUCCESS) {
        wchar_t un[MAX_PATH + 16]; swprintf(un, MAX_PATH + 16, L"\"%ls\" /uninstall", keep);
        reg_str(k, L"DisplayName", L"WinPlay"); reg_str(k, L"DisplayVersion", WINPLAY_VERSION_W); reg_str(k, L"Publisher", L"holmwy123");
        reg_str(k, L"InstallLocation", g_dir); reg_str(k, L"DisplayIcon", exe); reg_str(k, L"UninstallString", un);
        reg_str(k, L"URLInfoAbout", L"https://github.com/holmwy123/winplay");
        reg_dw(k, L"NoModify", 1); reg_dw(k, L"NoRepair", 1); reg_dw(k, L"EstimatedSize", 7000);
        RegCloseKey(k);
    }
    /* if "Start with Windows" already points at an older WinPlay.exe somewhere else, point it here */
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &k) == ERROR_SUCCESS) {
        wchar_t cur[MAX_PATH + 4]; DWORD n = sizeof cur, t = 0;
        if (RegQueryValueExW(k, L"WinPlay", NULL, &t, (BYTE *)cur, &n) == ERROR_SUCCESS && t == REG_SZ) { wchar_t v[MAX_PATH + 4]; swprintf(v, MAX_PATH + 4, L"\"%ls\"", exe); reg_str(k, L"WinPlay", v); }
        RegCloseKey(k);
    }
    if (task_exists(L"WinPlay") && is_elevated()) run_hidden(L"schtasks.exe /Run /TN WinPlay", TRUE, NULL); else launch(exe);
    return 0;
}

static int do_uninstall(void) {
    BOOL wipe = FALSE;
    if (!g_silent) {
        if (MessageBoxW(NULL, L"Remove WinPlay from this PC?", L"WinPlay Setup", MB_OKCANCEL | MB_ICONQUESTION | MB_SETFOREGROUND) != IDOK) return 0;
        wipe = MessageBoxW(NULL, L"Also delete your WinPlay settings and library data?\n\nChoose No to keep them in case you install WinPlay again.",
                           L"WinPlay Setup", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2 | MB_SETFOREGROUND) == IDYES;
    }
    stop_winplay();
    static const wchar_t *files[] = { L"WinPlay.exe", L"WinPlay.update.exe", L"SDL3.dll", L"WinPlaySignIn.dll", L"LICENSE.txt", L"NOTICE.txt", L"WinPlay.ico", L"desktop.ini" };
    SetFileAttributesW(g_dir, FILE_ATTRIBUTE_NORMAL);
    for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) { wchar_t f[MAX_PATH]; swprintf(f, MAX_PATH, L"%ls\\%ls", g_dir, files[i]); DeleteFileW(f); }
    tidy_old();
    CoInitialize(NULL); start_menu_link(NULL, FALSE); CoUninitialize();
    RegDeleteKeyW(HKEY_CURRENT_USER, UNINST_KEY);
    if (is_elevated()) run_hidden(L"schtasks.exe /Delete /TN WinPlay /F", TRUE, NULL);
    HKEY k; if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) { RegDeleteValueW(k, L"WinPlay"); RegCloseKey(k); }
    /* this program can't delete itself while it runs: hand that to a hidden command that waits a moment */
    wchar_t keep[MAX_PATH]; swprintf(keep, MAX_PATH, L"%ls\\WinPlaySetup.exe", g_dir);
    wchar_t cl[2 * MAX_PATH + 160];
    if (wipe) swprintf(cl, 2 * MAX_PATH + 160, L"cmd.exe /c ping 127.0.0.1 -n 3 >nul & rmdir /s /q \"%ls\"", g_dir);
    else swprintf(cl, 2 * MAX_PATH + 160, L"cmd.exe /c ping 127.0.0.1 -n 3 >nul & del /f /q \"%ls\" & rmdir \"%ls\"", keep, g_dir);
    STARTUPINFOW si = { sizeof si }; si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE; PROCESS_INFORMATION pi;
    if (CreateProcessW(NULL, cl, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, L"C:\\", &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    say(L"WinPlay was removed.", MB_ICONINFORMATION);
    return 0;
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE hp, LPWSTR cmd, int show) {
    (void)hi; (void)hp; (void)show;
    wchar_t la[MAX_PATH];
    if (FAILED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, la))) return 1;
    swprintf(g_dir, MAX_PATH, L"%ls\\Programs\\WinPlay", la); swprintf(g_old, MAX_PATH, L"%ls\\Programs\\PadPilot", la);
    GetModuleFileNameW(NULL, g_self, MAX_PATH);
    g_silent = cmd && (wcsstr(cmd, L"/S") || wcsstr(cmd, L"/s") || wcsstr(cmd, L"/silent"));
    g_mtx = CreateMutexW(NULL, TRUE, L"Local\\WinPlaySetupRunning");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    if (cmd && wcsstr(cmd, L"/uninstall")) { if (need_admin_and_relaunch(cmd)) return 0; return do_uninstall(); }
    return do_install(cmd ? cmd : L"");
}
