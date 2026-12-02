#pragma once
/* Epic Games and Xbox accounts: sign-in with a code (on your phone), Epic library and playtime, and
   achievements for Epic and Xbox games. Everything network-side runs on one background thread. */
#include <windows.h>
#include "launcher.h"

enum { ACCT_EPIC, ACCT_XBOX, ACCT_N };
enum { ACCT_OUT, ACCT_CODE, ACCT_IN, ACCT_ERROR, ACCT_WORKING };

void acct_init(void);
/* state: ACCT_OUT signed out, ACCT_WORKING getting a code, ACCT_CODE code ready (url / code filled in),
   ACCT_IN signed in (name filled in), ACCT_ERROR (msg filled in) */
int  acct_state(int which, char *name, int ncap, char *url, int ucap, char *code, int ccap);
void acct_signin(int which);         /* start (or restart) signing in */
void acct_cancel(int which);         /* stop waiting for the code */
void acct_signout(int which);

/* Epic games you own that aren't installed (kept on disk, so they show straight away at start-up) */
typedef struct { char app[96], ns[64], cat[64], title[128]; } EpicOwned;
int  acct_epic_owned(EpicOwned *out, int max);
int  acct_epic_minutes(const char *appName);     /* Epic's own playtime, minutes (-1 = unknown) */

/* achievements for an Epic (namespace) or Xbox (store product id / name) game; total, 0 = none / not yet */
int  acct_achievements(int which, const char *key, const char *name, LAch *out, int max, int *unlocked);
