/* PadPilot console launcher - portable SDL3 UI. The host (Windows app or test
 * harness) supplies games, art and actions through the plat_* hooks. */
#pragma once
#include <SDL3/SDL.h>
#include <stdbool.h>

typedef struct {
    char id[96];            /* stable id, e.g. "steam:440" */
    char name[256];         /* UTF-8 */
    char source[24];        /* "Steam", "Epic", "GOG", "Custom" */
    long long lastPlayed;   /* unix seconds, 0 = never */
    int playMinutes;        /* total playtime, 0 = unknown */
    char genre[40];         /* e.g. "Horror", "" = not known yet */
    int  flags;             /* GF_FAVORITE, GF_HIDDEN, GF_MOUSE */
    char style[28];         /* "Online multiplayer", "Co-op", "Local multiplayer", "Solo", "" = not known */
} LGame;
enum { GF_FAVORITE = 1, GF_HIDDEN = 2, GF_MOUSE = 4, GF_NOTINSTALLED = 8 };

typedef struct {            /* held state of the controller in charge */
    bool up, down, left, right, a, b, x, y, lb, rb, start, back, guide;
    float lx, ly;           /* -1..1, y positive = up */
    float rx, ry;           /* right stick: twirl it to spin through games */
} LInput;

enum { BTN_STYLE_XBOX, BTN_STYLE_PLAYSTATION, BTN_STYLE_NINTENDO };

/* ---- hooks the host implements ---- */
int          plat_game_count(void);
const LGame *plat_game(int i);
const char  *plat_art_path(int i, int kind);   /* 0 = cover (2:3), 1 = hero; NULL if not cached yet */
unsigned     plat_art_generation(void);        /* changes whenever new art arrives */
void         plat_launch(int i);
void         plat_install(int i);                /* a game that isn't installed: ask its store to install it */
void         plat_power(int action);           /* 0 sleep, 1 restart, 2 shut down */
const char  *plat_font_path(int which);        /* 0 regular, 1 semibold, 2 bold, 3 symbol fallback */
void         plat_status(int *batteryPct, bool *charging, bool *pluggedIn, bool *hasBattery);
const char  *plat_quick_app_name(void);
const char  *plat_app_name(void);
int          plat_home_layout(void);             /* 0 row, 1 carousel */
bool         launcher_mouse_active(void);        /* last input in the library came from a mouse / touchpad */                /* "WinPlay" / "Consolify" */
/* what's happening while a game starts ("Downloading update", 0..1 progress, or -1 for "busy") */
bool         plat_launch_status(int i, char *text, int cap, float *progress);
typedef struct { int idx; char name[128]; char status[96]; float progress; int active, paused; } LDownload;   /* active: downloading right now */
int          plat_downloads(LDownload *out, int max);
/* start Steam updates: game = a library index, or -1 for every waiting update. 0 = started, 1 = not while a game runs */
int          plat_start_updates(int game);
int          plat_download_action(int game, int act);   /* 0 update now, 1 pause, 2 resume, 3 move up */
const char  *plat_update_status(void);          /* "" or what's happening ("Restarting Steam...") */   /* games updating / needing an update */         /* e.g. "G-Helper", or NULL if none */
int          plat_button_style(void);
int          plat_running_game(void);          /* library index of the game that's running right now, or -1 */
enum { HAP_TICK, HAP_PRESS, HAP_LAUNCH, HAP_SOFT, HAP_DETENT };   /* DETENT: right-stick wheel, a firmer click */
void         plat_haptic(int kind);              /* short controller buzz */

/* settings shown on the library's settings screen; nopts == 0 means "action" (e.g. open advanced settings) */
typedef struct { const char *label; const char *opts[24]; int nopts; int value; } LSetting;
int          plat_settings(LSetting **out);      /* refreshes values and returns the list */
/* per-game options (X on a game). set returns a GOPT_* telling the launcher what to do next */
int          plat_game_settings(int game, LSetting **out);
/* achievements (Steam, read from Steam's own cache on this PC) */
typedef struct { char name[128], desc[256], icon[600]; bool unlocked, hidden; long long when; } LAch;
int          plat_achievements(int game, LAch *out, int max, int *unlocked);   /* total (0 = none); out may be NULL */
/* play sessions, newest first (fps / temp / battery / ach are -1 when not known) */
typedef struct { long long start; int minutes, fps, temp, battery, ach; char device[64]; } LSession;
int          plat_sessions(int game, LSession *out, int max);
bool         plat_update_ready(void);            /* a newer WinPlay is out: the yellow dot */
/* accounts (0 Epic, 1 Xbox): 0 signed out, 1 code ready, 2 signed in, 3 error (name = message), 4 getting a code */
int          plat_account(int which, char *name, int ncap, char *url, int ucap, char *code, int ccap);
void         plat_account_signin(int which);
void         plat_account_cancel(int which);
void         plat_account_signout(int which);
int          plat_game_setting_set(int game, int i, int value);
enum { GOPT_NONE, GOPT_PICK_COVER, GOPT_PICK_HERO, GOPT_REORDER, GOPT_ART_RESET };
/* art picker: start fetching choices, then poll. path is a small preview file ("" while it downloads) */
typedef struct { char path[600]; char label[32]; } LArtOpt;
void         plat_art_options_begin(int game, int kind);
int          plat_art_options(LArtOpt *out, int max, bool *done);
void         plat_art_choose(int option);
int          plat_art_changed(unsigned *seq);    /* game whose art just changed (or -1) */
void         plat_resort(void);
/* "Add a Game": programs on the Desktop not in the library yet (action rows), and adding one */
int          plat_add_game_list(LSetting **out);
bool         plat_add_game(int i, char *idOut, int cap);                  /* favourites / hidden changed: re-order the games */
void         plat_setting_set(int i, int value);

/* controllers: who's which player (1-8). WinPlay is driven by player 1. */
typedef struct { char name[64]; char brand[24]; int player; bool you; int battery; bool wired; bool justSet; } LPad;
int          plat_pads(LPad *out, int max);
void         plat_pads_reorder(int action);     /* 1 start "press L + R", 0 cancel (keep the old order), 2 done */
bool         plat_pads_reordering(void);

/* ---- launcher API ---- */
enum { LACT_NONE, LACT_EXIT_TO_DESKTOP, LACT_LAUNCHED, LACT_CANCEL_LAUNCH, LACT_QUICK_APP, LACT_SHOW_LAUNCHER, LACT_RESUME, LACT_STOP_GAME, LACT_INSTALL };
bool launcher_open(void);
void launcher_focus_next(int game);     /* the next open starts on this game (Home tab, at the left) */
void launcher_open_controllers(bool fromGame);   /* straight to the Controllers screen (fromGame: B resumes the game) */
void launcher_close(void);
bool launcher_is_open(void);
int  launcher_frame(const LInput *in);   /* update + draw one frame */
bool launcher_is_starting(void);
void launcher_frame_times(float *uploadMs, float *presentMs);   /* last frame: image uploads, putting it on screen */
void launcher_event(const SDL_Event *e);   /* keyboard / mouse while open */         /* showing the "Starting..." screen */
SDL_Window *launcher_window(void);
SDL_Renderer *launcher_renderer(void);
