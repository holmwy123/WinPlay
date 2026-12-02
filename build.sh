#!/bin/sh
set -e
SDLW=third_party/sdl3w/SDL3-3.4.8/x86_64-w64-mingw32
python3 -m ziglang cc -target x86_64-windows-gnu -O2 -g -Wall -Wno-misleading-indentation -Wno-unused-function \
  -I $SDLW/include -I . \
  padpilot.c launcher.c library.c accounts.c signin_setup.c update.c padpilot.rc -o WinPlay.exe \
  $SDLW/lib/libSDL3.dll.a \
  -luser32 -lgdi32 -lshell32 -ladvapi32 -lole32 -loleaut32 -lwinhttp -ldwmapi -lcrypt32 -lsecur32 -lpsapi -Wl,--subsystem,windows
python3 -m ziglang cc -target x86_64-windows-gnu -O2 -s -Wall -shared winplay_signin.c winplay_signin.def -o WinPlaySignIn.dll \
  -ladvapi32 -lcrypt32 -luser32 -lgdi32 -lole32 -lsecur32
