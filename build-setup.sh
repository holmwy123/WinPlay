#!/bin/sh
# Builds WinPlay.exe, then WinPlay-Setup.exe (the installer, with WinPlay inside it) and WinPlay-Portable.zip
set -e
SDLW=third_party/sdl3w/SDL3-3.4.8/x86_64-w64-mingw32
sh build.sh
mkdir -p setup
cp WinPlay.exe WinPlaySignIn.dll setup/
cp $SDLW/bin/SDL3.dll setup/
cp LICENSE setup/LICENSE.txt; cp NOTICE setup/NOTICE.txt; cp padpilot.ico setup/WinPlay.ico
(cd setup && python3 -m ziglang cc -target x86_64-windows-gnu -O2 -s -Wall -municode -I.. ../setup.c setup.rc -o WinPlay-Setup.exe \
   -luser32 -lshell32 -ladvapi32 -lole32 -luuid -Wl,--subsystem,windows)
echo "built setup/WinPlay-Setup.exe and WinPlay.exe"
