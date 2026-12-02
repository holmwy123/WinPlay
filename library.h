#pragma once
#include <windows.h>
#include <time.h>
#include "launcher.h"

typedef struct {
    LGame   g;
    wchar_t launch[1024];        /* URI (steam://, com.epicgames...) or program path */
    wchar_t workdir[MAX_PATH];
    wchar_t installDir[MAX_PATH];/* lowercase, ends with '\', used to spot the running game */
    int     steamAppId;
    char    storeId[32];         /* Microsoft Store product id (Xbox games) */
    wchar_t manifest[MAX_PATH];  /* Steam appmanifest_<id>.acf (update progress lives here) */
    BOOL    notInstalled;        /* owned on Steam but not installed: shown in the Library tab only, A = Install */
} HostGame;

void      library_init(void);
void      library_lock(void);       /* for other threads reading games while the list may be re-scanned */
void      library_unlock(void);
BOOL      library_owned_changed(void);
void      library_notify_owned_changed(void);   /* the list of owned-but-not-installed Steam games just got (re)read */
void      library_scan(const wchar_t *ini);
int       library_count(void);
void      library_refresh_genres(void);
/* Steam update state for game i: 0 = up to date, 1 = needs update, 2 = downloading, 3 = installing; progress 0..1 */
int       library_update_state(int i, double *done, double *total);
HostGame *library_get(int i);
int       library_steam_prioritize(const int *idx, int n);
void      library_mark_played(int i);
void      library_add_playtime(const char *id, int minutes);
/* play sessions (newest first): when, how long, average FPS, peak temperature, battery used, achievements, which PC */
typedef struct { long long start; int minutes, fps, temp, battery, ach; char device[64]; } LibSession;
void      library_add_session(const char *id, const LibSession *s);
int       library_sessions(int i, LibSession *out, int max);
void      library_tick_playtime(const char *skipId);   /* call once a minute */
DWORD     library_find_running(const wchar_t *dir);
DWORD     library_find_window(const wchar_t *dir);
HWND      library_game_window(const wchar_t *dir);
HWND      library_game_windows(const wchar_t *dir, HWND *lowest);   /* biggest window; lowest = its bottom-most one */

void        art_start(const wchar_t *sgdbKey);
int         library_achievements(int i, LAch *out, int max, int *unlocked);   /* Steam achievements; total (0 = none) */
BOOL        steamcef_enabled(void);              /* Steam's developer connection switched on? */
BOOL        steamcef_enable(void);               /* switch it on (takes effect when Steam restarts) */
BOOL        steamcef_up(void);                   /* is Steam answering on it right now? */
BOOL        steamcef_eval(const char *js, char *result, int cap);
void        library_set_flags(int i, int flags);
void        library_resort(void);
int         library_find_id(const char *id);
void        library_set_genre(int i, const char *genre, const char *style);
void        library_reset_art(int i);
void        art_options_begin(int game, int kind, const wchar_t *sgdbKey);
int         art_options(LArtOpt *out, int max, BOOL *done);
void        art_choose(int i);
int         art_changed(unsigned *seq);
BOOL        art_busy(void);
unsigned    art_generation(void);
const char *art_path(int i, int kind);
