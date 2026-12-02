# WinPlay

**[Download the latest release](https://github.com/holmwy123/winplay/releases/latest)** (unzip and run `WinPlay.exe`).

A console-style launcher for Windows PCs, made to be used from the couch with a controller. It puts your Steam, Epic, Xbox and other PC games in one full-screen library with big art, and adds the bits a game console has that Windows doesn't.

- **Library:** Steam, Epic and Xbox games (installed and owned), plus any program you add. Covers and backgrounds from Steam's CDN and SteamGridDB (free API key).
- **Quick menu over games** (Guide button): resume, library, controllers, desktop, quit game, volume, performance overlay, mouse mode.
- **Performance overlay:** FPS, CPU / GPU load and temperatures.
- **Controllers:** battery levels, rumble, a controller-driven mouse and on-screen keyboard for the desktop.
- **Achievements:** Steam (local), and Epic / Xbox after signing in.
- **Sessions:** play time and per-session history (FPS, peak temperature, battery used, achievements).
- **Controller sign-in (optional):** sign in to Windows with a button code on the lock screen.
- Easy updates: drop a new version next to it as `WinPlay.update.exe` and it switches over by itself when you're not playing.

Written in C with [SDL3](https://www.libsdl.org/) and [stb](https://github.com/nothings/stb). It's one small `.exe` with no installer.

## Build

WinPlay builds on Linux, macOS or Windows with [Zig](https://ziglang.org/)'s C compiler, cross-compiling for 64-bit Windows:

1. `pip install ziglang`
2. Download the SDL3 MinGW development release (`SDL3-devel-3.x.x-mingw.tar.gz` from [SDL's releases](https://github.com/libsdl-org/SDL/releases)) and extract it into `third_party/sdl3w/`, so that `third_party/sdl3w/SDL3-<version>/x86_64-w64-mingw32/` exists. Update the `SDLW=` line in `build.sh` if your version differs.
3. `sh build.sh`, which produces `WinPlay.exe` (and `WinPlaySignIn.dll`, the optional lock-screen sign-in).

Put `SDL3.dll` (from the same SDL download, `x86_64-w64-mingw32/bin/`) next to `WinPlay.exe`.

`tools/sym.py` turns crash offsets from WinPlay's crash log into function names, using the `.pdb` from the build.

## Privacy

Settings and caches stay in `%LOCALAPPDATA%\WinPlay`. Epic and Xbox sign-ins are stored encrypted by Windows (DPAPI) for your user only. The optional controller sign-in stores your Windows password encrypted by Windows, readable only by the system's sign-in service. WinPlay only contacts Steam, Epic, Microsoft (Xbox) and SteamGridDB for your library, art and achievements.

The Epic sign-in uses the same public client IDs that Epic's own launcher uses (as do other open-source launchers such as Legendary and Heroic); no personal keys are included.

## Not affiliated

WinPlay isn't affiliated with or endorsed by Microsoft, Valve, Epic Games or SteamGridDB.

## License

Copyright (C) 2026 [holmwy123](https://github.com/holmwy123), the original creator of WinPlay.

GPL-3.0: you can use, change and share it; anything you share that is built on it must also be open source under the GPL. See [LICENSE](LICENSE).

**Credit required:** if you share WinPlay or a version built from it (a fork, a repo, a release), you must credit holmwy123 as the original creator, with a link to this repository, in your README or project page (and in the app's about/credits screen if it has one). This is an additional term under GPL-3.0 section 7(b); see [NOTICE](NOTICE).

Third-party code keeps its own license: SDL3 (zlib) and stb (public domain / MIT).
