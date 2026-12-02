#pragma once
#include <windows.h>

/* Looks at WinPlay's GitHub releases now and then. A newer WinPlay.exe is downloaded next to the running one as
   WinPlay.update.exe (only if its SHA-256 matches what GitHub lists), and the existing swap-when-idle code in
   padpilot.c puts it in when nothing is going on. */
void update_init(const wchar_t *exePath, BOOL enabled);
void update_set_enabled(BOOL enabled);
BOOL update_pending(wchar_t *ver, int cap);                          /* a newer WinPlay is known (and the number); drives the yellow dot */
void update_check_now(void);                                         /* tray menu: check right now and say how it went */
BOOL update_take_message(wchar_t *title, int tn, wchar_t *sub, int sn);   /* main thread: a pending message for a toast */
