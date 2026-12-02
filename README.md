# WinPlay

**[Download the latest release](https://github.com/holmwy123/winplay/releases/latest)**:

- **`WinPlay-Setup.exe`** (recommended): installs for your user (no administrator needed) into `%LOCALAPPDATA%\Programs\WinPlay`, adds a Start menu shortcut and an entry in Settings > Apps, and starts WinPlay. Run a newer Setup over it any time to update; your settings and library are kept.
- **`WinPlay-Portable-x.y.z.zip`**: no install. Unzip it anywhere you like and run `WinPlay.exe` (keep the files together in one folder).

If Windows SmartScreen warns you (WinPlay isn't code-signed), choose More info > Run anyway.

A console-style launcher for Windows PCs, made to be used from the couch with a controller. It puts your Steam, Epic, Xbox and other PC games in one full-screen library with big art, and adds the bits a game console has that Windows doesn't.

- **Library:** Steam, Epic and Xbox games (installed and owned), plus any program you add. Covers and backgrounds from Steam's CDN and SteamGridDB (free API key).
- **Quick menu over games** (Guide button): resume, library, controllers, desktop, quit game, volume, performance overlay, mouse mode.
- **Performance overlay:** FPS, CPU / GPU load and temperatures.
- **Controllers:** battery levels, rumble, a controller-driven mouse and on-screen keyboard for the desktop.
- **Achievements:** Steam (local), and Epic / Xbox after signing in.
- **Sessions:** play time and per-session history (FPS, peak temperature, battery used, achievements).
- **Controller sign-in (optional):** sign in to Windows with a button code on the lock screen.
- **Updates:** WinPlay checks this repository's releases now and then (tray menu > Check for Updates). A newer `WinPlay.exe` is downloaded only if its SHA-256 matches the one GitHub lists, and it switches in by itself when you're not in a game. Turn it off with `CheckForUpdates=0` in `WinPlay.ini`. (A new `SDL3.dll` or sign-in plug-in comes with a new Setup / portable zip.)

Written in C with [SDL3](https://www.libsdl.org/) and [stb](https://github.com/nothings/stb). It's one small `.exe`.

## Build

WinPlay builds on Linux, macOS or Windows with [Zig](https://ziglang.org/)'s C compiler, cross-compiling for 64-bit Windows:

1. `pip install ziglang`
2. Download the SDL3 MinGW development release (`SDL3-devel-3.x.x-mingw.tar.gz` from [SDL's releases](https://github.com/libsdl-org/SDL/releases)) and extract it into `third_party/sdl3w/`, so that `third_party/sdl3w/SDL3-<version>/x86_64-w64-mingw32/` exists. Update the `SDLW=` line in `build.sh` if your version differs.
3. `sh build.sh`, which produces `WinPlay.exe` (and `WinPlaySignIn.dll`, the optional lock-screen sign-in). `sh build-setup.sh` also builds `setup/WinPlay-Setup.exe`, the installer with everything inside it.

Put `SDL3.dll` (from the same SDL download, `x86_64-w64-mingw32/bin/`) next to `WinPlay.exe`.

**Making a release:** bump the number in `version.h`, run `sh build-setup.sh`, make the zip for the portable version (`WinPlay.exe`, `SDL3.dll`, `WinPlaySignIn.dll`, `LICENSE`, `NOTICE`), then create a release tagged `vX.Y.Z` with these files attached: `WinPlay-Setup.exe`, `WinPlay-Portable-X.Y.Z.zip` and the plain `WinPlay.exe` (that last one is what the in-app updater fetches).

`tools/sym.py` turns crash offsets from WinPlay's crash log into function names, using the `.pdb` from the build.

## Privacy

Settings and caches stay in `%LOCALAPPDATA%\WinPlay`. Epic and Xbox sign-ins are stored encrypted by Windows (DPAPI) for your user only. The optional controller sign-in stores your Windows password encrypted by Windows, readable only by the system's sign-in service. WinPlay only contacts Steam, Epic, Microsoft (Xbox) and SteamGridDB for your library, art and achievements, and GitHub (this repository's releases) to look for updates.

The Epic sign-in uses the same public client IDs that Epic's own launcher uses (as do other open-source launchers such as Legendary and Heroic); no personal keys are included.

## Support

If you like WinPlay, you can support its development on [Ko-fi](https://ko-fi.com/holmwy). It is optional; the app never asks, and the link only sits in Settings.

## Not affiliated

WinPlay isn't affiliated with or endorsed by Microsoft, Valve, Epic Games or SteamGridDB.

## License

Copyright (C) 2026 [holmwy123](https://github.com/holmwy123), the original creator of WinPlay.

GPL-3.0: you can use, change and share it; anything you share that is built on it must also be open source under the GPL. See [LICENSE](LICENSE).

**Credit required:** if you share WinPlay or a version built from it (a fork, a repo, a release), you must credit holmwy123 as the original creator, with a link to this repository, in your README or project page (and in the app's about/credits screen if it has one). This is an additional term under GPL-3.0 section 7(b); see [NOTICE](NOTICE).

Third-party code keeps its own license: SDL3 (zlib) and stb (public domain / MIT).
