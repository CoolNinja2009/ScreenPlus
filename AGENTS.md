# Screen+ — working notes

Native Windows live-wallpaper app (C17, Win32, MSVC) that plays video, GIF, image, web and link wallpapers
behind the desktop icons, aiming at Lively Wallpaper compatibility. Use this map instead of exploring the
repository; open only the files a change touches. README.md is the user-facing documentation.

**CLI parity (always):** every change to the app — a new feature, setting, action or behaviour change — must also
reach the CLI where it applies, in the same change: a command in `src/app/cli_server.c` (or `src/cli/cli_main.c`
for local ones), a settings key in `k_settings`, and the CLI help text. If it doesn't apply to the CLI, say so in
the report.

**Windows/Linux parity (always):** Windows and Linux ship together in one release, so every change to the Windows
app must also reach the Linux app in the same change (shared code, or its `src/linux/` counterpart: engine_gtk.c for
Hyprland, the Plasma plugin's QML for KDE, `linux/cli.c` help). If it can't apply on Linux, say so in the report.

## Linux (`src/linux/`; merged into main for 2.0, both platforms release together)
KDE Plasma 6, Hyprland and X11 desktops (XFCE, MATE...): no tray, GNOME or screensaver. `compat.h`/`compat.c` stand in for the Win32 the
shared code uses, so `config.c`, `json.c`, `log.c`, `util.c`, `paths.c`, `library.c`, `cli_server.c` and `wallpaper_api.c` build
unchanged (guards are `#ifdef _WIN32`; `SP_SEP_W` is the path separator; every compat file call turns `\` into `/`).
Wide format strings use `%ls`; `%s` is a narrow string on Linux, a wide one on Windows.
- `screenplus` = `cli.c` (client, entry point) + `service.c` (`--daemon`: owns config.ini, Unix socket
  `$XDG_RUNTIME_DIR/screenplus.sock`, the `app_*` API, stubs for what isn't ported). Plain libc.
- KDE: `desktop_kde.c` copies `kde/org.screenplus.wallpaper` into Plasma and writes its config through `evaluateScript`
  (dbus-send). Playback is QML inside plasmashell (Qt Multimedia, Qt WebEngine); no engine process.
  Plasma's icon layer sits over the wallpaper and takes the pointer, so `PointerWatch.qml` watches it from above without claiming it and `pointer.js` raises
  the matching events in the page (`html_mouse`). Each switch makes a new view (`main.qml`). plasmashell keeps a plugin's QML from the first time it
  showed it (switching the plugin away and back doesn't reload it), so `kde_install_plugin` restarts `plasma-plasmashell.service` when an update replaced
  the plugin a desktop shows. Customise on Plasma is `picture.frag` (video.hlsl's `shade()`: layout with every border, Smooth/Sharp, the whole look),
  one pass over a `ShaderEffectSource` of the view at the picture's own size, used only when plain drawing can't do it. After changing it:
  `qsb --glsl "100 es,120,150" --hlsl 50 --msl 12 -o picture.frag.qsb picture.frag`. Test the plugin off the desktop by rendering `main.qml`
  through `QQuickRenderControl` on an offscreen GL context with a stub `WallpaperItem` (the offscreen platform is software-only: no shaders).
- Hyprland: `screenplus-engine` = `engine_gtk.c`, a layer-shell window per display, libmpv (video, images) or WebKitGTK (pages).
  Reads config.ini itself; SIGUSR1 reloads. `desktop_hypr.c` reads Hyprland's socket. Load files only after mpv's render context exists.
- X11 (`DESK_X11`: an X11 session that is not KDE or GNOME): the same engine, a `_NET_WM_WINDOW_TYPE_DESKTOP` window per display
  instead of layer-shell (above xfdesktop, so icons are covered); `desktop_x11.c` reads displays from `xrandr`; fullscreen and
  app rules from `_NET_ACTIVE_WINDOW`. JSC suspends threads with SIGUSR1 by default: the engine sets `JSC_SIGNAL_FOR_GC=30`,
  and the service starts it with SIGUSR1 ignored (a reload before `on_activate` killed it).
- Window: `screenplus-ui.so` (`screenplus show`), dlopened by the service so the service stays plain libc, running on its thread (`ui_pump`).
  `ui_core.c`, `ui_pages.c`, `textedit.c` are shared with Windows: `d2d_cairo.c` is the Direct2D/DirectWrite subset they use on Cairo and Pango,
  `win_ui.h` the window messages and USER32 calls, `ui_sdl.c` feeds SDL3 events to `ui_proc`, draws menus and dialogs. Thumbnails: `ui_thumbs.c`, system ffmpeg (stills first, then animations, as `src/ui/thumbs.c`; pages with no preview of their own are recorded, see `preview.c`).
  Icons: `resources/fonts` (Fluent System Icons, MIT); a new `GL_*` needs a line in `ui_icons.h`. `ui_stubs.c`: the screensaver stubs and small dialogs.
- Build: `cmake -S . -B build-linux -G Ninja`. CI: `.github/workflows/linux.yml` (pushes to cross-platform; `release.yml` calls it). GitLab: `.gitlab-ci.yml` builds Linux on its own machines (`scripts/gitlab-linux.sh`) beside the Windows build, and one release carries both: a .deb built on Debian 13; a .deb built on Ubuntu 24.04 (KDE neon's base) for 24.04 and newer, and the tarball packed from the same tree; an .rpm built on Fedora 44 for every Fedora (bump the image when 44 is end of life). The Ubuntu .deb, the tarball and the .rpm carry `scripts/build-ffmpeg-linux.sh`'s small shared FFmpeg in `ffmpeg/` (screenplus-depth.so's RUNPATH), so no system FFmpeg, whose sonames change per release; the Ubuntu .deb and the tarball also carry SDL3 and gtk4-layer-shell (`scripts/build-libs-linux.sh`; 24.04 has neither) beside the program (RUNPATH `$ORIGIN`). So the tarball runs on any glibc 2.39+ distro. `install.sh` checks what the system still lacks (ldd, Plasma's QtMultimedia/QtWebEngine qmldir, ffmpeg, curl, a Vulkan loader and driver for the Bare window: the GPU's Mesa driver, else software Vulkan), names it in apt (neon: Qt is `qt6-*`), dnf, zypper or pacman packages and installs them with sudo after asking (`--yes`, `--check`, `--no-deps`; `SCREENPLUS_DESKTOP`). `install-test` runs it on bare Arch, Fedora, openSUSE, Debian, Ubuntu 26.04 and neon images (`scripts/gitlab-install-test.sh`); `ubuntu-newest` installs the Ubuntu .deb on 26.04.
- KWin has layer-shell, so the engine can be tried on KDE with plasmashell stopped. In a VM, idle dimming and screen-off make screenshots dark or black, and with 3D on `VBoxManage screenshotpng` is stale: look at the VM window. Web wallpapers need 3D on; without a GPU Chromium stalls. A service started over SSH gets no keyboard in the window.
- Shared Windows code runs on Linux through small stand-ins, not rewrites. `winobj.c`: threads, events, processes, SRW locks, condition variables. `service.c`: `PostMessageW`/`SetTimer` (a queue and timer table its loop drains; `g_app.shellWnd` is the write end of a pipe, so a child's `PostMessageW` reaches the same queue). `http_linux.c`: `webfetch.h` over a `curl` child per request, plus SHA-256. `wic_linux.[ch]`: the WIC calls depth_infer.c uses, on libav.
- Store, updates, samples, depth.c: in the service, unchanged apart from `#ifdef`s. Tar installs update through `update.sh` (written by install.sh); Fedora RPM installs download the matching verified RPM and run packaged `update-rpm.sh`, which uses Polkit and DNF. The script beside the executable marks a supported install. Debian packages remain package-manager updated.
- Depth child: `screenplus --depth` loads `screenplus-depth.so` (libav; ONNX Runtime 1.24.4 CPU is downloaded and pinned in depth.c, dlopened). Always `--cpu`: no GPU path yet. Templates `depth.html`, `splat.html` ship beside the program. SHARP: nothing ships, as on Windows.
- `preview.c`: page recordings through `plasmawindowed` + `kde/org.screenplus.capture` on the offscreen platform (KDE only); the recorder doesn't quit, so `done.png` ends it.
- `webhost.c`: local web wallpapers load from `http://<token>-<id>.localhost:<port>/`, the Linux counterpart of WebView2's virtual host: `/x.js`, ES modules and fetch need it, and file names match whatever their case. `cache/webhost.txt` hands port and token to the engine.
- `feed.c`: audio (pw-record, parec), system data and MPRIS track for pages, over a token-guarded WebSocket on 127.0.0.1; `cache/feed.js` goes into the shim on both desktops. Sampled only for what a connected page wants, never while paused.
- Streams: `import` in automatic mode saves up to 10 minutes / 300 MB, else adds a `WPFLAG_YTDLP` entry; `stream_address` in desktop_kde.c resolves it (2 h cache). Sites with no combined stream play picture only.
- `screenplus store` lists, searches and downloads (added so the Store could be driven from the CLI).
- Pausing a page: Qt only freezes an invisible page, so `WebView.qml` grabs the last frame, shows it as a picture, hides the page and freezes it. Measure pause by frames the page draws, not CPU.
- Sign-in: `startup on` writes an XDG autostart entry and, on Plasma, `screenplus.service` under `plasma-core.target.wants`, both running `--daemon --startup` (a second copy exits at once). Web host and feed come up before anything else, on the port and token kept in `cache/webhost.txt` and `feed.txt`; `WebView.qml` retries a failed load every 250 ms, so a page Plasma started first needs no reload. Monitors are polled every 200 ms until Plasma answers. `kde_install_plugin` copies only when `diff` finds a change.
- Settings on Linux: `start_with_linux` is `startWithWindows`, read back from the entry at start; `launch_to_tray` means the window stays closed at sign-in; `web_fps` is a requestAnimationFrame limit in the shim (`sp_fps_js`, file `wallpaper-api-<fps>.js` so a change reloads the page); `pause_when_covered`: any maximised window on that screen (`FullscreenWatch.qml`); span: `SpanX/Y/W/H` per display in `main.qml`. Hidden (`setting_listed`, Settings page): still_wallpaper, lively_auto_import, screensaver_*. `SCREENPLUS_POWER_DIR` stands in for /sys/class/power_supply in tests.
- Lock: `session_locked` polls org.freedesktop.ScreenSaver every 5 s (KDE). Identify: notifications. Colour dialog: kdialog or zenity.
- Not ported: screensaver, tray, GNOME, GPU depth. Doesn't apply: Lively discovery (Lively is Windows-only); stills (Plasma's plugin stays set across sign-in, so the wallpaper starts by itself).

## macOS (`src/mac/`; in testing, not released)
Apple silicon, macOS 12+. Built from `src/linux/CMakeLists.txt` (`if(APPLE)`): the Linux service and CLI unchanged
apart from `#ifdef __APPLE__`, so Linux changes reach the Mac too. No Mac on the dev PC: a tester runs
`bash scripts/build-mac.sh [--run]` (brew deps, `Screen+.app`, dylibbundler, ad-hoc codesign, `.dmg`) and sends back
`scripts/mac-report.sh`'s zip. A tester with only the .dmg runs its `Test Screen+.command` (`scripts/mac-test.sh`: isolated data dir and
socket, test media made by build-mac.sh, yes/no questions, a memory watchdog; zip and summary on the Desktop).
`scripts/mac-autotest.sh` (the kit's `Test Screen+ automatically.command`, and the last step of `macos-test.yml`) runs the
same checks with no tester: `scripts/mac-probe.swift` (built by build-mac.sh) captures the engine's desktop window with
ScreenCaptureKit (look the window up again after every change: a new wallpaper is a new window) and measures it (moving =
two captures 1.5 s apart differ), meters the engine's sound and moves the pointer; without Screen Recording/Accessibility
those checks SKIP. Its exit status is the number of FAILs. `import --apply` of a file already in the library doesn't
apply it: the tests use `apply <name>`. The
window's see-through glass (`mac_glass.m`) is off unless `SP_MAC_GLASS=glass|blur`: Liquid Glass crashed on 2026-11-27. No CI builds macOS for now (the user's choice); a tester gets a source zip with
`Bare/` beside `ScreenPlus/` (build-mac.sh uses it). Syntax-check C here with zig:
`python -m pip install ziglang`, `zig cc -target aarch64-macos -fsyntax-only -include src/mac/posix_mac.h ...`
(no framework headers, so not desktop_mac.c or the .m).
- `posix_mac.h` (force-included): `SOCK_CLOEXEC`, `accept4`, `pipe2` (renamed: newer SDKs declare it). Other spots
  are `#ifdef __APPLE__`: `/proc/self/exe` (`_NSGetExecutablePath`), `getrandom`, `sendfile`, `prctl`, `/proc/<pid>/statm`.
- `desktop_mac.c` (plain C: CoreGraphics, IOKit, CoreAudio), shared by service and engine: displays (`mac_monitors`; ids
  `EDID:<mfg><product>:<serial>` from CoreGraphics' vendor/model/serial, else `MAC:`), battery, lock, the frontmost
  app and full-screen/zoomed windows (CGWindowList: pids and bounds need no Screen Recording permission), system data for
  `feed.c`, and the app rules in place of apprules.c (Core Audio process objects, 14.2+, listeners write to a pipe).
- `DESK_MAC` (desktop.h): the service runs `screenplus-engine` like on Hyprland (SIGUSR1 reloads).
  `engine_mac.m` (ARC): a borderless window per display at `kCGDesktopWindowLevel` on every Space; AVPlayer for video
  (one item looped by seeking, Core Image `AVVideoComposition` only while the look isn't neutral), NSImageView for
  pictures/GIFs, WKWebView for pages (and for videos AVFoundation refuses: WebM/MKV), app wallpapers started with
  `--screenplus-desktop x,y,w,h` (Bare's `.parent` has no macOS side yet). The shared headers' `BOOL` is `SP_BOOL` there.
  `html_mouse`: a global mouse monitor + `pointer.js` while the pointer is over the bare desktop.
- Socket `$TMPDIR/screenplus.sock` (`/tmp/screenplus.sock-<uid>` when that is over sun_path's 104 bytes); shipped files (samples, fonts, depth/splat.html) in `Contents/Resources` (`paths_resource_dir`), and `build-mac.sh` signs the whole bundle; data `~/Library/Application Support/ScreenPlus`; start at login is
  `~/Library/LaunchAgents/org.screenplus.agent.plist`; opening the app from Finder runs `screenplus show`.
  ONNX Runtime: NuGet's CPU package (osx-arm64 dylib, pinned in depth.c), unpacked with `unzip`.
- Window: the Bare one only (SDL3 GPU on Metal). The classic window (screenplus-ui.so) isn't built (`SCREENPLUS_UI`
  defaults OFF on Apple); `show` and `ui classic` open Bare.
- Not on macOS yet (by choice: the classic window): system audio for pages, now playing, page previews (KDE's recorder), tray/menu bar, screensaver,
  updates (DMG), app wallpapers until Bare places its window on the desktop.

## Build
- `cmd.exe /c "<repo>\build.cmd" Release <x.y.z>`. Call it by full path; PowerShell can't resolve it relatively.
  It needs VS 2022 Build Tools + the Windows SDK. FFmpeg is prebuilt in `third_party/ffmpeg`; only
  `scripts/build-ffmpeg.sh` (MSYS2 UCRT64) rebuilds it. NSIS produces `build\ScreenPlus-Setup-<ver>.exe`.
- `build\` gets `ScreenPlus.exe` (GUI), `ScreenPlus.com` (terminal CLI), FFmpeg DLLs, `samples\` and `licenses\`.
  Keep the build at 0 warnings (/W4).
- GitLab: `.gitlab-ci.yml` picks one VERSION (`scripts/gitlab-version.sh`: tag, else next patch after the newest vX.Y.Z tag, or
  CMakeLists.txt's when higher; SKIP for a tag already released), builds Windows with `scripts/gitlab-release.ps1` (runner on
  the user's PC, `C:\GitLab-Runner`, unsigned, FFmpeg kept in the package registry) and Linux on GitLab's machines, and
  `scripts/gitlab-publish.sh` makes one release with every file and SHA256SUMS.txt; its download links point at the same version's GitHub release when that has every file (GitHub counts downloads, GitLab can't), else at the package registry. The app and updater still point at GitHub.
- There is no unit-test suite. `tests/desktop_probe.c` and `tests/sysinfo_test.c` are validation helpers.
- CI (`.github/workflows/release.yml`) releases every push to main as the next patch version, or as
  `SCREENPLUS_VERSION` in CMakeLists.txt when that is higher; a `vX.Y.Z` tag releases that exact version.
  The portable zip carries every `samples\` wallpaper and the URL tools. The installer ships only Singularity, Koi Pond and Aurora
  (Screen+'s own) and downloads the tools. Every sample (those three too) is `ScreenPlus.com samples install`; `samples\samples.id` holds their
  content hash (`SAMPLES_ID`, CMakeLists.txt), and an interactive update offers "Update the sample wallpapers" (ticked)
  when it differs; auto update's silent `/UPDATE` never touches samples. In the app, Settings' "Sample wallpaper
  updates" (`samples_update.c`, `auto_update_samples`, off by default; Check now → Update) compares the downloaded
  samples' files with the latest release's `ScreenPlus-<ver>-samples.json` (every file's SHA-256, a CI release asset),
  names the changed ones and unpacks only those files from the samples zip. Files the user added and Customise
  settings (`props\`) stay.
- Windows samples are the Bare programs, not the pages (Linux keeps the pages: no app host). `src/common/sample_apps.h`
  lists each program with the page folder it replaces. After every build `cmake/sample_apps.cmake` (target
  `sample-apps`) swaps `build\samples\<page>` for the unpacked `<Name>.spf` plus a LivelyInfo.json (Type 0), remakes
  the samples zip, samples.json, sizes.nsh and `samples_pin.h` (ScreenPlus.com's pin) from them, so setup, the portable
  zip, the download and the Store package always carry the programs just built. Setup's sample update, `samples
  install` and the in-app update delete the pages; `library_migrate_samples` (each start, and after an update) points
  library entries at the programs, keeping the id, so `props\<id>.json` settings carry over. A running sample's exe is
  moved to `<exe>.old` before it is replaced.
- Sample app wallpapers (from now on every new sample): C programs on Bare in Bare's `examples/<dir>/` (`.parent` window
  option, `examples/screenplus/screenplus_wallpaper.h` for the stdin protocol), built with `-DSCREENPLUS_BARE_UI=ON` by
  `screenplus_sample_app` in `src/ui_bare/CMakeLists.txt` and packed by `cmake/pack_spf.cmake` into `build\<Name>.spf`, all zipped into
  `ScreenPlus-<ver>-sample-apps.zip`, a release asset on GitHub and GitLab (Windows only). Needs `BARE_COMMIT` to include the sample. All 16 samples are ported. Settings live in Customise, never drawn on the wallpaper: each program has its LivelyProperties.json built in (Bare's `examples/screenplus/embed_properties.cmake`) and prints it for `--screenplus-properties`; `library.c` (`app_ask_properties`) runs a lone .exe that holds that flag's name (hidden, at most 5 s) when no LivelyProperties.json sits beside it and writes what it prints there.
- CI signs releases through SignPath Foundation once `SIGNPATH_ORGANIZATION_ID` (variable) and `SIGNPATH_API_TOKEN`
  (secret) exist: exes first, setup rebuilt with makensis around them, then setup. Setup is in `.signpath/`.
- Microsoft Store: `scripts/make-msix.ps1` packs `build\` with `installer/msix/AppxManifest.xml` into `store\` (unsigned,
  the Store signs; the windows job runs it) and the GitLab `store` job submits it with the msstore CLI once the
  `MSSTORE_*` variables exist; the Store then updates installed copies. A packaged copy (`paths_packaged`) keeps data in
  the package's `LocalCache\Local\ScreenPlus`, starts at sign-in through the `ScreenPlus.exe` alias, skips the Run-key
  fallback, has no screensaver, sample downloads or self-update (their settings are hidden: `setting_listed` in
  cli_server.c, which the Bare window follows, and `paths_packaged()` checks in ui_pages.c), and treats the VC++
  runtime as present (VCLibs dependency).
- The local makensis is a trimmed copy (CMakeCache `MAKENSIS`). MUI_PAGE_COMPONENTS fails with it, so use
  nsDialogs custom pages.

## Processes and IPC
- **Shell**: `ScreenPlus.exe`, `src/app`. Runs the tray and UI window, owns `config.ini` and supervises the
  engine (`supervisor.c`: job object, backoff, safe mode). It is single-instance (mutex
  `Local\ScreenPlus.Instance.v1`); a second launch forwards its switch and exits. The logon task passes
  `--startup` (window unless `launch_to_tray`); `--tray` (CLI `start`, setup's `/UPDATE` relaunch) never opens
  the window; a plain launch always does.
- **Engine**: `ScreenPlus.exe --engine`, `src/engine/engine.c`. Owns the desktop-hosted windows, renderers,
  the per-monitor pause state machine (fullscreen, occlusion, battery, lock) and recovery. While an app is fullscreen,
  `watch_fullscreen` hooks EVENT_OBJECT_LOCATIONCHANGE for its thread only: leaving fullscreen in place fires no
  global hook, and with every display paused the 2 s safety re-check is off. `check_shell` (T_SAFETY, then T_SHELL every 1 s) pauses
  every wallpaper while Explorer is hung (`IsHungAppWindow` on Progman/taskbar) and resumes 3 s after it answers. App rules (`pause_apps`/`mute_apps`,
  `config_rule_*`, CLI `rules`): the foreground process is matched in `update_occlusion` (`foreground_matches`);
  mute reads `HKCU\...\CapabilityAccessManager\ConsentStore\microphone` (LastUsedTimeStop 0 = recording) on a
  registry change notification (`mic_watch`, `WM_SP_MIC`), only while `mute_apps` is set. It reads
  `config.ini` itself and reloads on command.
- **Adult filter**: `ScreenPlus.exe --adult-filter <px> <clip> <classes> --model <onnx>` (Linux: `screenplus`, same arguments, in screenplus-depth.so), started by adult_filter.c.
- **Preview helper**: `ScreenPlus.exe --capture-preview <id>` (`src/app/preview_capture.c`) records HTML
  previews into `cache\previews`.
- **Depth helper**: `ScreenPlus.exe --depth <image|video> <dir> [--model <key>] [--video] [--notify <hwnd>] [--cpu | --bench | --crashed] [--png]`
  (`src/app/depth_infer.c`) runs a depth model on one picture or every frame of a video and exits (0 ok, 2 unreadable,
  3 ONNX Runtime missing, 4 inference failed, 5 video codec WebView2 can't play).
- **Screensaver**: `ScreenPlus.scr` (a copy of the exe; `main.c` dispatches on the `.scr` name) or
  `ScreenPlus.exe --screensaver /s` (Preview). `src/screensaver/screensaver.c` runs the renderers itself (no shell,
  engine or desktop host): `/s` topmost windows per display (or one spanned), `/p <hwnd>` a child in Screen Saver
  Settings, `/c` opens the app (`--screensaver-settings`). It posts `SP_MSG_SCREENSAVER` to the engine, which
  suspends and watches the process. `src/common/scrnsave.c` (app + CLI, no logging) registers it through
  `HKCU\Control Panel\Desktop\SCRNSAVE.EXE` (8.3 path) and `SystemParametersInfo`; the build and setup ship the `.scr`.
- **Child processes**: WebView2 browser processes, yt-dlp (+ qjs) for link wallpapers, `tar.exe` once to unpack ONNX Runtime.
- **IPC** (`src/common/ipc.h`) is WM_COPYDATA:
  - `IPC_ENGINE_HELLO` / `IPC_ENGINE_STATUS`: engine → shell. The engine retries the hello every second until the shell answers and sends status only after that; commands that had no engine window are resent as a config reload on connect.
  - `IPC_ENGINE_CMD`: shell → engine, `CMD_*`, sent with `supervisor_send`.
  - `IPC_SHELL_CMD`: second instance → shell.
  - `IPC_CLI_REQUEST` / `IPC_CLI_REPLY`: JSON between `ScreenPlus.com` and the shell.
  - `SP_MSG_SCREENSAVER` (PostMessage, wParam 1/0, lParam pid): screensaver → engine.

## Source map
| Path | Contents |
| --- | --- |
| `src/main.c` | Mode dispatch: shell, `--engine`, `--capture-preview` |
| `src/app/app.c` | Shell window proc (`shell_proc`), `app_notice`, apply/pause/audio, setup handoff (`apply_setup_choice`) |
| `src/app/library.c` | Imports (files, folders, Lively/WE packages, Lively auto-discovery), remove, missing check |
| `src/app/url_import.c` | Link button job on a worker thread: direct downloads, yt-dlp streams/downloads, live pages |
| `src/app/depth.c`, `depth_infer.c` | "Make wallpaper cooler": the job (downloads, entry conversion, `WM_SP_DEPTH`) and the `--depth` child (ONNX Runtime + DirectML/CPU); `resources/depth.html` and `splat.html` (SHARP) are the page templates (RCDATA, WebGL2) |
| `src/app/cli_server.c` | Every CLI command that needs the app; `k_settings` table of settings keys |
| `src/app/rotate.c` | Shared (both platforms): Next (`rotate_next_id`: the slideshow's source `slideshow_from` "", "*" favourites or a collection; order or shuffle), slideshow timer and day/night schedule (`T_SHELL_ROTATE`, at most 20 s, only while either is on; the schedule applies on a period change and rests the slideshow), `rotate_play` (Library Play / `collection play`) |
| `src/app/pptx.c` | PowerPoint files: a hidden PowerShell child drives PowerPoint's `CreateVideo` (every transition incl. Morph), result `WM_SP_PPTX`; `<data>\slides\<folder>\slides-<sec>.mp4` + `source.txt`; entry = WP_VIDEO + `WPFLAG_PPTX`, `slideSec`; Customise's seconds render again. Linux: a notice only |
| `src/app/store.c` | Store page's feed: every site's page n read in parallel on worker threads over one keep-alive session (`http_open_shared`) and merged in turn, copies folded by preview hash, filters, previews cached in `cache\store`, Download queued into `url_import_start_titled` (`WM_SP_STORE`) |
| `src/app/adult_filter.c` | Store adult filter (`adult_filter`, on by default), judged on the PC by the model the user picks (setting `adult_model`, Settings' model manager rows after the depth ones (`model_mgr_adult`, Use / Download picks it), CLI `store adult [model use <key> \| download \| delete]`): depth.c `k_adultModels`, each pinned with its input size, normalisation, class count and threshold, score 1 - P(class 0): `screenplusfilter` (default, 15 MB EfficientNet-B2 distilled from EVA-02 with `scripts/distil` (README there), HF `Cool2009/screenplusfilter`, 0.02), `eva02` (Freepik, 358 MB, 0.12), `adamcodd-vit` (88 MB int8, 0.35), `falconsai-vit` (onnx-community int8, 224 px, 0.5); files in `depth\models\<dir>\model.onnx`. The chosen model downloads by itself the first time the Store needs it; cards wait meanwhile and stay hidden (`ADULT_UNLISTED`) when it can't be had (fails closed). The `--adult-filter <px> <clip> <classes> --model <onnx>` child (`depth_infer.c` `adult_infer_main`) exits 60 s after the last picture; a model change bumps `A.gen` (new child) and the Store judges every card again (WM_SP_STORE 4). Verdicts per model in `cache\storedult-<key>.txt`. Titles that say it hide a card too (`adult_title`). The central list (`adult-crawl.yml`, `adult.bin`) was dropped; `scripts/adult-crawl.sh`/`adult-judge.py` remain for `scripts/distil`'s data. `adult_cleanup` deletes earlier models from `modelsdult` and old verdicts/list at start |
| `src/common/torrent.c` | Magnet links: pinned rqbit (`k_rqbit`, `tools\rqbit.exe`, fetched on first use) as `server start` on a loopback port in a job object; the largest video is added alone and read in byte ranges from `/torrents/<hash>/stream/<file>`. Engine: `video_stream.c` (rqbit 416s a range past the end: ranges are clamped). Shell: url_import.c `run_torrent` (inspect for the name; Download saves the file). Linux: service (`magnet_address` in desktop_kde.c) and engine_gtk. Pieces in `cache\torrents\<role>`, deleted on close/exit/next start |
| `src/app/store_sources.c`, `store_src.h` | One table entry per site (MotionBGS, Lively, MoeWalls, wallsflow, DesktopHut, Wallhaven, 4K Wallpapers): listing/search addresses per filter, card and page parsers, preview and file addresses (`file_url` NULL: Download opens its page) |
| `src/app/startup.c`, `supervisor.c` | Start with Windows (`startup_sync` 3 s after start moves a Run entry to the logon task); engine process lifecycle |
| `src/app/games.c` | Games playlist: Library's Games chip (always shown; filter 6 with collection `GAMES_COLLECTION`) shows Download games while empty; downloads the latest release's `ScreenPlus-<ver>-games.zip` (`games/` in the repo, packed by CMakeLists.txt; `THIRD_PARTY.md` credits) into `<data>\games`, imports each folder into collection Games with `WPFLAG_GAME` (`WM_SP_GAMES`; CLI `games download [zip] \| status`). Engine: a showing game registers the keyboard for raw input (`keys_sync`); Space/Enter/arrows go to it only while the desktop (Progman/WorkerW) is foreground (`handle_raw_key`, `Input.dispatchKeyEvent` in html_renderer.c); games get the mouse even with `html_mouse` off. Linux: download and chip, no keys yet |
| `src/app/samples_update.c` | Sample wallpaper updates (see Build): latest release's samples list vs the downloaded samples, changed files unpacked from its zip (`WM_SP_SAMPLES`, `T_SHELL_SAMPLES`); uses update.c's `release_latest`/`release_asset` |
| `src/app/update.c` | Auto update (`auto_update`, Settings Check now, `screenplus update`): GitHub's latest release vs `SP_VERSION_W`, the setup asset downloaded into `<data>\updates` and checked against the size + SHA-256 GitHub lists, run as `/S /UPDATE` (setup closes the app and relaunches it `--tray`). Installed copies only (`uninstall.exe` beside the exe); waits while the window is open |
| `src/cli/cli_main.c` | `ScreenPlus.com`: local commands (help, version, start, logs, paths, path, tools, samples, vcredist, startup, screensaver), IPC for the rest |
| `src/screensaver/screensaver.c` | Screensaver process (see above) |
| `src/common/scrnsave.c` | Windows screensaver registration, timeout, lock-on-resume, `.scr` sync, Preview launch |
| `src/common/sample_apps.h` | The Windows sample programs and the page folders they replace (CLI `samples`, `samples_update.c`, `library_migrate_samples`, `cmake/sample_apps.cmake` all read it) |
| `src/ui/identify.c` | Displays page **Identify**: each display's number in its corner |
| `src/engine/` | `engine.c` (slots, state machine; span = one slot `SP_SPAN_ID` over the bounding box of `E.mons`), `occlusion.c`, `audio_visualizer.c` (system-audio spectrum), `now_playing.c` (media session), `sysinfo.c`, `stills.c` (`still_wallpaper`: a still per display, made once per wallpaper/look/size, becomes the Windows wallpaper via `IDesktopWallpaper`; pages via `html_grab`, the rest from the file graded like `video.hlsl`; the user's own wallpaper kept in `original.txt` and restored when the setting goes off; Alt+Tab and taskbar peeks draw the Windows wallpaper, so `stills_check` sets the still again when another program replaced it) |
| `src/desktop/desktop_host.c` | Hosting behind the icons: Progman (24H2+), WorkerW, or fallback. A wallpaper set in Windows Settings replaces the system WorkerW above ours, seconds later and unannounced: `desktop_host_restack` (T_RESTACK for 8 s after SPI_SETDESKWALLPAPER, then T_SAFETY) |
| `src/renderer/renderer.h` | Renderer vtable (set_state, resize, set_audio, paint, describe, destroy, wants, input, feed, on_timer, apply); all calls on the engine window thread |
| `src/renderer/video/` | `video_renderer.c`, `video_audio.c`, `video_stream.c`, `ffmpeg_thumb.c` (UI thumbnails), `video.hlsl` (NV12/I420/RGB + grading); details below |
| `src/renderer/html/` | `html_renderer.c` (WebView2), `wallpaper_api.c` (Lively/WE JS APIs, author properties); details below |
| `src/renderer/image/image_renderer.c` | WIC decode; presents on paint only |
| `src/renderer/app/app_renderer.c` | App wallpapers (`WP_APP`, .exe, Windows only): the program in a job object, its window a child of the host (`--screenplus-parent`, else its first top-level window is taken in), mouse posted as window messages, properties/pause/volume as JSON lines on stdin (`wpapi_properties_lines`, a writer thread). Customise: properties only (no look/layout/upscale); .spf carries them (its folder when `LivelyProperties.json` is beside the exe; the preview warns it is a program; not on Linux); downloads never make one |
| `src/ui/ui_core.c` | Window, Direct2D/DirectWrite primitives, input, focus, caret, tooltip |
| `src/ui/ui_pages.c` | Library, Displays, Customise and Settings pages; `pages_activate`, `pages_context`, `pages_tooltip` |
| `src/ui/thumbs.c`, `d2d_c.h`, `dwrite_c.h` | Thumbnail worker thread; hand-written C COM declarations |
| `src/settings/config.c` | `config.ini` (UTF-8 INI, atomic write + `.bak`), `WallpaperEntry`, `Settings` |
| `src/common/` | `util` (bounded `str_*`, paths, UTF-8, StrBuf), `log`, `paths` (data dirs), `json` (small DOM), `ipc.h`, `webfetch` (WinHTTP + pinned tool install + the Visual C++ runtime check/installer; the CLI uses it too), `ytdlp` (run/resolve yt-dlp, stream address cache), `autostart` (Start with Windows: a per-user Task Scheduler logon task `ScreenPlus-<SID>` at normal priority, the HKCU Run key as fallback; app + CLI `startup`, which setup and the uninstaller call) |
| `installer/screenplus.nsi` | Per-user NSIS installer: install type page and an optional-features page (link tools) |
| `resources/` | Icon, `.rc`, manifest (comctl32 v6, PerMonitorV2) |
| `docs/store/` | Store sources (branch `store`): `sources.md` maps every site, `motionbgs.md` in detail, `sites-without-one-click-download.md` why some open their page |

Renderer details:
- **Video**: one D3D11 swapchain per display and one `VideoSource` per path, shared across displays. Decode
  and present run on their own threads; decoding uses D3D11VA with a software fallback (`SCREENPLUS_HWDEC`).
  `video_stream.c` handles stream wallpapers.
- **Layout** (Customise card above Upscaling, CLI `layout`; `wpapi_load/save_layout` in `_screenplus_layout`
  {mode, fill, color, rect}, kept by Reset look). Presets Fill (cover, the default) / Fit / Fit width / Fit height /
  Stretch / Original, or Custom: drag the picture or its handles in the editor (Shift keeps the shape, else snaps to
  edges and centre). `layout_rect` turns it into a rect in output UV; the border is Black / Blur / Mirror / Edges /
  Colour. Video and images: one draw in `video.hlsl` (`lay`, `fill`); Blur renders the covering picture into a 1/8
  then 1/32 target (`ps_down`) and tents it, only while a border shows. Images decode at their rect size; stills use
  `layout_compose` (CPU). A depth page is its picture (`wallpaper_source_size/pixels` read its `thumb`): every
  preset and border; other pages: Custom rect + Black/Colour. The WebView gets the rect's bounds and the border is
  `present_border`: the picture (or 1x1 black) through `gfx_present` on the host window's swap chain, cropped like
  the page crops (GDI on a desktop-hosted window never shows). The editor zooms out to show the whole picture
  (overflow faint, handles on its edges, the view held still while dragging); Undo/Redo (and Ctrl+Z / Ctrl+Y)
  step through settled changes per wallpaper (`g_hist`). Linux: Hyprland (mpv) does the rect
  with a black or colour border (blur/mirror would need a CPU filter per frame); Plasma does every border (`picture.frag`);
  span always covers on Hyprland.
- **Upscaling** (Customise card, CLI `upscale`; `wpapi_load/save_upscale`, not part of the look, so recordings and
  Reset look leave it). Smooth = Catmull-Rom bicubic, only while the picture is smaller than the display; Sharp =
  that plus a deblur at any size (two-radius unsharp mask on luma, clamped to the 3x3 range: no halos), the same maths
  in every copy. Video: `video.hlsl`'s `up` constants (taps a source texel apart when enlarged, else an output pixel).
  Images are already WIC-cubic at display size, so only Off/Sharp: `gfx_present(..., sharpen)` 1:1. Depth pages
  (not SHARP splats): `wpapi_properties_js` adds property `upscale` for `WPFLAG_DEPTH`, `depth.html`'s `pic()` does
  both. Hyprland: mpv `scale=ewa_lanczos`/`ewa_lanczossharp` + `cache/sharpen.glsl` (written by engine_gtk.c; a
  `//!WHEN` needs `NATIVE_CROPPED`, `MAIN` silently disables the hook). The Hyprland look is `cache/look-<hash>.glsl` (apply_grade,
  values baked in as `#define`s: libmpv's render API runs mpv's old `gpu` renderer, which rejects a file with `//!PARAM`;
  mpv reads a path once, hence one file per look), not mpv's equalizer. mpv's `video-scale-*`/`video-pan-*` do nothing
  with `keepaspect=no`. Test Hyprland/X11 nested inside KDE: `Hyprland -c x.lua` (0.57+ takes Lua) with a short
  `XDG_RUNTIME_DIR` (the IPC socket path has a length limit), the service with `HYPRLAND_INSTANCE_SIGNATURE`, and
  `grim` for shots; for X11 use its Xwayland `DISPLAY` and unset `KDE_FULL_SESSION`, or the service pushes to the
  real Plasma. Plasma: `picture.frag` does Smooth and
  Sharp as video.hlsl does. Real-ESRGAN (`UPSCALE_REALESRGAN`, `upscale_choose` for the window and CLI): videos are made ahead
  into `depth\upscale-cache\<id>-<hash>.mkv` (`--upscale-video`, MPEG-4, so the Linux FFmpeg build has its encoder and the
  Matroska muxer); on Linux pictures too (`--upscale-image <pic> <out.png> <w> <h>`, a quarter of the size covering the
  display, x4), where Windows' image renderer runs the model itself. Plasma's Source is the copy once it exists; the engine
  finds it through `upscale-cache\<id>.txt`.
- **HTML**: one WebView2 environment is shared. Folders are mapped to the virtual host
  `https://wallpaper.screenplus.example/`, and URL pages load directly. Hidden pages are suspended with a
  low memory target.
- **Pause fade**: an audible page fades its sound out over 600 ms before it is hidden or suspended and back in over
  400 ms (`k_fadeJs`, injected into every page: AudioContext output through a Screen+ gain, media elements by volume;
  `apply_state` + `TIMER_FADE`). Video: `source_update_flags` sets `fadeOut` instead of pausing, and `audio_main` ramps
  the samples (`copy_gain`) and then clears `playing`; every start fades in.
- **Customise recordings** (`wprec_*` in wallpaper_api.c): each section's record button notes every change
  (`rec_note_look`/`rec_note_prop`, before the live throttle; colours as `RT_COLOR`, per-channel), stop resamples to
  30 Hz and eases the last half second into the start; saved as `props\<id>.json` `_screenplus_rec` {look, props}.
  Playback position is wall clock (`epoch`), so engine, graphs and Plasma agree. The engine plays from memory: `T_REC`
  (33 ms, only while a slot with one is ACTIVE) sets `wpapi_live_set`, which `wpapi_load_adjust` and
  `wpapi_properties_js` prefer, then calls `vt->apply`; properties every third tick. Hyprland: `rec_tick` in
  engine_gtk.c. Plasma: the service saves the smoothed recording to `cache/rec/<id>.json` and writes its web-host address (`webhost_recording`, `http://127.0.0.1:<port>/<token>-rec/...`; never inline: kde_apply's script is one dbus-send argument, capped at 128 KB) as `Recording`, `Recording.qml` fetches and plays it (the
  plugin grades brightness/contrast/saturation only). Graph view: speed (epoch kept so the playhead stays), smooth
  (circular box filter), draw over a track (not colours); right-click a graph for presets (LFO/easing shapes filling the loop, `preset_eval`),
  right-click a preset for its repeat count, kept in `graph-presets.txt`.

## UI model (immediate mode)
- `animations.md` is the motion specification. `TM_ANIM` remains demand driven in `ui_core.c`; `ui_motion`
  resolves the user preference and Windows animation settings for the existing page, scroll and toggle effects.
- `ui_invalidate` redraws on demand; there are no retained widgets. Drawing registers hit rects with
  `ui_hit(HIT_ID(kind, data), rect, focusable, cursor)`; `ui_button`, `ui_chip` and similar do this for you.
- To add a control: add an `HK_*` kind in `ui_internal.h`, draw it in `ui_pages.c` and handle it in
  `pages_activate`.
- Text fields use `u->textFocus` with `cus.edit` (`edit_begin`, `pages_text_char/key/end`, `edit_commit`). The
  search box has its own buffer, `u->search` (`HK_SEARCH` 0); the Settings page's is `u->setSearch` (`HK_SEARCH` 1,
  clear = `HK_SEARCH_CLEAR` 2). Settings rows show through `sf_want(label, keywords)` + `sf_place` (draws the section title
  before its first shown row); `toggle_group` filters itself. A new Settings row needs both.
- Glyphs are Segoe Fluent/MDL2 codepoints (`GL_*`), colours come from `u->t`, and units are DIPs.
- Closing the window to the tray destroys it and its GPU resources. State that must survive lives in
  statics or `g_app`.

## Data and settings
- Data lives in `%LOCALAPPDATA%\ScreenPlus\`, or in `SCREENPLUS_DATA_DIR` when that is set:

  | Path | Contents |
  | --- | --- |
  | `config.ini` | Settings and library |
  | `props\<id>.json` | Customise: author property overrides, plus grading under `_screenplus_adjust` and Upscaling under `_screenplus_upscale`, Layout under `_screenplus_layout` |
  | `logs\` | `screenplus.log`, `engine.log`, `capture.log`, `crash\` minidumps |
  | `cache\` | `previews\`, `yt-dlp\`, `streams\` (stream addresses and thumbnails), `store\` (Store previews, kept a week), `stills\` (Windows wallpaper stills, `original.txt`) |
  | `WebView2\` | WebView2 user data |
  | `WebView2-Screensaver\` | The screensaver process's WebView2 profile |
  | `downloads\` | Link and Store downloads; deleted with their entry (`library_discard`, never while another entry uses one, e.g. as a depth wallpaper's `thumb`) |
  | `pending-delete.txt` | A removed entry's download or depth folder that was open then; `library_purge` retries it at the next start |
  | `graph-presets.txt` | Customise graph presets' repeat counts, one per preset |
  | `store-blocked.txt` | Store cards blocked from their right-click menu (`store_block`: key + preview hash, near hashes hide copies on other sites); deleted by Settings' Reset settings (`store_unblock_all`) |
  | `updates\` | Auto update's verified installer; cleared at the next check |
  | `tools\` | `yt-dlp.exe`, `qjs.exe` |
  | `depth\` | `ort\onnxruntime.dll`, `model.onnx` + `backend.json` (the default model), `models\<key>\` (the others: `model.onnx`, DA3's `model.onnx_data`, `backend.json`), all downloaded on request and pinned in `depth.c`; `<id>\` = a depth wallpaper's page `index[-<key>].html`, picture or video, `depth[-<key>].png`/`.bin` |
- `WallpaperEntry` fields:
  - `type`: image, video, html or app (an .exe; a folder with one .exe + `LivelyProperties.json`; Lively type 0).
  - `path`: a file, the HTML entry document, or an http(s) URL.
  - `format`: plain, lively or we.
  - `flags`: `WPFLAG_URL` (http(s) path), `WPFLAG_YTDLP` (a stream that yt-dlp resolves), `WPFLAG_AUDIO`,
    `WPFLAG_SYSINFO`, `WPFLAG_DEPTH` (an image converted by depth.c: `type` html, `path` its page, `thumb` the
    original picture or video), `WPFLAG_DEPTHVIDEO` (with DEPTH: `thumb` is a video), `WPFLAG_NOCOOL` (the user took it
    back to plain; the "interactive images" setting skips it), `WPFLAG_FAV` (star), `WPFLAG_PPTX` (pptx.c).
  - `thumb`.
  - `tags` (collections, ';'-separated: `config_tag_*`, `config_collections`), `volCut` (100 - its volume; `entry_volume`),
    `slideSec`, `uiMark` (runtime only: Library selection / waiting for a new collection's name).
- Volume: `volume` setting × the entry's own. Windows renderers take it as `set_audio`'s value (0 silent, 1..100):
  video scales samples in `copy_gain`, pages through `k_fadeJs`'s `__spVol`. Plasma: config `Volume` (VideoView
  AudioOutput; WebView scales media elements). Hyprland: mpv `volume`, pages' media elements.
- `display_mode` (independent/duplicate/span) is applied inside `config_assignment`/`config_has_override`:
  overrides only count in independent mode and are kept otherwise. Applying to one display switches to independent.
  `config_adopt_monitors` (shell, on monitor refresh) re-keys an override to a display of the same model on a new port.
  `[assignments] screensaver=<id>` is the screensaver wallpaper (`config_screensaver`: else the default).
- To add a setting:
  1. Add the field to `Settings` in `config.h`.
  2. Add its default, parse and save in `config.c`.
  3. Add a `k_settings` row in `cli_server.c`.
  4. Add a `TOG_*` in `ui_internal.h`, its row on the Settings page, and a case in `toggle_setting`.
- Customise changes never restart a renderer: `app_apply_customise()` sends `CMD_APPLY_CUSTOMISE`, and the
  engine calls `vt->apply` so each renderer re-reads its props and grading.
- Setup hands choices to the app through `HKCU\Software\ScreenPlus`: `SetupMode` (default/clean) and
  `UrlImport` (0/1). Both are applied once, at the next start.

## Link wallpapers
- The pinned tools (URL, size, SHA-256) are `k_urlTools` in `webfetch.c`. To update, change all three (yt-dlp
  publishes SHA2-256SUMS; GitHub lists asset digests). They are re-verified before use and re-downloaded on
  a mismatch.
- FFmpeg is built without network code. Streams therefore read through `video_stream.c`'s AVIOContext:
  4 MB HTTP ranges, 8 slots (32 MB), the first chunk pinned, 4 chunks prefetched, idle while paused.
- Stream addresses are cached as `cache\streams\<fnv32(link)>.url` and re-resolved for the same format id
  shortly before `expire=`, or on a 403.
- Automatic mode downloads videos of up to 10 minutes and 300 MB once and streams longer ones. A page with no
  video becomes a live HTML wallpaper.
- yt-dlp.exe is a PyInstaller one-file build. It ignores `PYTHON*` variables, so pass `--encoding utf-8`.
  Killing its launcher leaks `%TEMP%\_MEI*`, so stop its children first (`stop_tree` in `ytdlp.c`).

## Depth wallpapers (v1.6, models and videos 1.9)
- Pinned in `depth.c`: the DirectML ONNX Runtime NuGet package (URL, size, SHA-256 of the package and of
  `onnxruntime.dll`) and `k_models`, the onnx-community FP32 exports of Depth Anything 2 and 3 Small/Base/Large (HF
  API `api/models/<repo>/tree/main/onnx` lists size and LFS SHA-256). CMake downloads the same ORT package
  for its C API headers only (`ORT_VERSION`/`ORT_SHA256`): keep both in step. DirectML is the system's copy.
- The chosen model is the `depth_model` setting (a key; not in the CLI table). Customise's list rates each model with
  `depth_estimate`: the child's per-model `backend.json` (`gpu_run_ms`/`cpu_run_ms` per frame), else DA2 Small's
  measurement times the model's `cost`, else a guess from GPU memory and CPU threads; `gb` decides "can't run".
  Picking a model starts the job for that wallpaper. Each model has its own page and depth file, so a switch changes
  the entry's path (the engine reloads) and going back to an earlier model is instant.
- DA3 input is `[1,N,3,H,W]` (N = 1, short side 504), output metric depth: inverted to DA2's inverse depth and
  normalised between percentiles. Videos (H.264/HEVC/VP8/VP9/AV1, local files only): FFmpeg software decode, up to
  15 depth frames a second and 3600 a video, GPU unless measured slower, range smoothed over frames, 288 px grey JPEGs
  in `depth*.bin` ("SPDV", JPEGs, index, trailer; `write_video`). The page plays the video with its sound (the renderer mutes it unless Sound is on) and blends the two
  depth frames around each frame's time. The "interactive images" setting stays pictures only.
- Nothing downloads unless the user pressed Make wallpaper cooler or switched on `interactive_images`.
- Motion (still pictures, not SHARP): `ensure_motion` also fetches UperNet + ConvNeXt-Tiny for ADE20K (MIT; `SEG_*` in
  depth.c, `depth\models\upernet-convnext-tiny\`; never SegFormer, NVIDIA's weights are non-commercial). The child's
  `segment_picture` (CPU, ~1 s) writes `motion.png`: 128 px grey, three maps stacked (sky, water, plants), softmax
  summed per class group; nothing found writes `motion.none`. A missing model is not an error (depth only). depth.html
  sways/ripples by sines and drifts with two half-cycle-apart samples cross-faded; with Motion on it draws every frame.
  Props `motion`, `motionSpeed`, `wind`.
- GPU or CPU: DirectML recompiles the model at every process start (~0.9-2.5 s), a fast CPU needs ~1 s, so the first
  run times both on the real picture and `depth\backend.json` keeps the quicker (re-tested when the ONNX Runtime
  version or the adapters change: fingerprint; delete the file or pass `--bench` to test again). A recorded GPU that
  fails falls back to the CPU and is re-recorded. If the child dies, the parent runs it again with `--crashed`: CPU,
  and the CPU is recorded. `--cpu` records nothing.
  Model: input `pixel_values` [1,3,H,W] (H, W multiples of 14, short side 518, long side at most 1036), output
  `predicted_depth`; shapes are fixed with free-dimension overrides. Depth map = min-max normalised (DA2 pictures),
  dilated, blurred.
- ONNX Runtime is built with the MSVC 14.44 toolset, so it needs the Visual C++ runtime at 14.44 or newer
  (`dumpbin /headers onnxruntime.dll`, linker version). `vcruntime_ok/fetch/run` in `webfetch.c` (pinned Microsoft
  installer, run elevated) back `screenplus vcredist`; `installer/screenplus.nsi` checks the registry
  (`NeedVcRuntime`), offers it on the Optional Features page and runs `ScreenPlus.com vcredist install`. When ONNX
  Runtime is bumped, keep `VCRUN_MIN_MINOR`, `NeedVcRuntime` and the pinned redistributable in step.
- The page is the existing HTML renderer's: Lively properties (`LivelyProperties.json`) give Customise its depth
  strength / auto move controls and the engine forwards the mouse. It draws only while something moves.
  Pause survival: the plain picture/video stays under the canvas (shown on `webglcontextlost`; reload on restore or
  3 s later), a picture redraws on `visibilitychange`/`resume`, a video re-plays and restarts its frame chain on them
  (generation number) and a 1 s watchdog falls back to rAF when `requestVideoFrameCallback` stops firing.
- Customise's folderDropdown has "Choose a file…" (`prop_choose_file` → `wpapi_add_folder_file`: copied into the
  package's folder, converted to PNG when the filter refuses its type). A package with a `depth\` folder (the bundled
  Rainy Window, `samples\abqqpcp4.hv3`) then gets `depth\<picture>.png` from `depth_make_file` (DA3 Small if
  downloaded, else the smallest downloaded model, else the smallest model); the page retries that file for 10 min.
  Only pictures get one (`is_picture_ext`): Rainy Window's Sound dropdown (`sounds\`, `rain.ogg` = the rain track cut
  before its 5 s fade-out, 3 s crossfaded into its start, Opus) loops a Web Audio buffer; Volume 0 stops it, and like
  any page it is muted unless Sound is on.
- SHARP (`k_models` key `sharp`, `user` + `splat`): one picture to ~1.2M 3D Gaussians. Its licence is non-commercial, so
  nothing of it ships. Its fp16 export downloads from `SHARP_HF` (app.h, the user's own Hugging Face conversion, pinned in k_models)
  only after the user accepts the licence (2026-11-29, the user's choice): picking SHARP with no file and no acceptance opens a panel in the Customise card
  (`g_sharpHelp`, `HK_SHARP_HELP`: `SHARP_TERMS`; Accept and download, Read licence (`SHARP_LICENCE_URL`), Use my own .onnx…, Cancel;
  drawn in Screen+'s style, not a system dialog the user disliked). Acceptance is `depth\models\sharp\licence.txt`
  (`depth_model_accept`; CLI `screenplus sharp agree`, JSON `accepted`). Weights download before the graph, since a user model counts as there once its .onnx is. Or the user picks their own ONNX
  export (Customise's model list or `screenplus sharp <file.onnx>`); the path waits in `depth\models\sharp\path.txt`, or
  any `.onnx` is put in that folder. `keep_user_model` (next job, or link-only at start) then hard-links or copies it
  and the weights its graph names (`weight_files` reads them from the .onnx) into that folder and drops `path.txt`, so it stays if the original goes. Over 2 GB an
  export is `x.onnx` + `x.onnx.data`: never rename them (the graph names its weights file). Pictures only. `depth_infer.c`'s "SHARP" section finds tensors by rank and name,
  follows ml-sharp's preprocessing and writes `depth-sharp.bin` ("SPGS": pruned, covariances built, sRGB, sorted far to
  near, texture-shaped). `resources/splat.html` (`IDR_SPLAT_HTML`) never sorts, draws only while moving, drops resolution
  while moving when slow (and recovers), and has a transparent canvas over the blurred picture so gaps aren't black.
  SHARP's 1536 limit softens big pictures (edge energy 0.38 of a 3738 px original), so fragments add the picture's own
  high frequencies at the Gaussian's rest position; `autoDetail` from picture size was fitted on real outputs (none up to
  1920 px). Only by `sharp_weights` (the record's last word): without it the sky beside a leaf carries the leaf's outline when it moves.
  Full-res colour (prop `fullRes`, on by default) goes further: the fragment takes the picture's whole colour by a second
  weight (byte 2 of that word, "SPG2" files; only "not behind a nearer surface" within 1 cell, since the visibility the
  detail weight uses leaves out ~90% of Gaussians). 5760 px at 2560x1440: still-frame error 16 → 5. "SPGS" files fall back
  to the detail weight and `splat_old` makes them again on the next job.
  GPU: a frame is ~4 ms on an RTX 5070 at 2560x1440, two thirds of it pixels, so Frame rate (default 60) sets the cost;
  none at rest. Don't prune "hidden" Gaussians: neighbours on a surface overlap, so it punches holes, and doing it safely
  saved 0-2%.
  A shader local named like a varying breaks it quietly: check the program links. Settings follow ml-sharp: almost no 2D
  low-pass (0.3 cost more sharpness than anything else), EXIF lens, focus at the 10% depth, motion from the 0.1% depth. Colours
  blend in sRGB, not ml-sharp's linear: opacity is ~1 almost everywhere, so a float target isn't worth its cost.
- Test the child with `SCREENPLUS_DATA_DIR=<scratch>` holding `depth\model.onnx` + `depth\ort\onnxruntime.dll`:
  `ScreenPlus.exe --depth <image> <outdir>`; read `logs\depth.log`.

## Conventions
- UI languages (`src/common/i18n.c`): the English text is the key. `ui_text`/`ui_text_width`/`ui_text_height`, tooltips,
  `app_notice`, and in `ui_pages.c`/`tray.c` `str_printf` formats, `AppendMenuW` and `MessageBoxW` translate through `tr()`.
  A new or changed UI string: add it to `resources/lang/keys.en` and every `resources/lang/<code>.txt` (`English<TAB>text`,
  same % placeholders in the same order; `%.0ls` swallows an English plural "s"). `cmake/lang.cmake` packs the files.
  The CLI, logs and the Store's listings stay English. Setting `language` ("" = system).
- C17 with MSVC `/W4 /utf-8` and zero warnings. Use `wchar_t` throughout, and UTF-8 only at file, JSON and
  IPC boundaries.
- Use the bounded helpers (`str_copy`, `str_printf`, `str_cat`, `path_join`, `SP_COUNTOF`); never unbounded
  copies.
- Log with `LOGI/LOGW/LOGE/LOGD`. The CLI target doesn't link `log.c`, so shared code (`webfetch.c`) must
  not log.
- Each file opens with a design comment; other comments are short and say why. Match the surrounding
  density.
- No new third-party dependencies, no polling or busy loops, and no work while paused: RAM and power matter.
- `small` is a Windows macro, so don't use it as a name. The working tree uses LF line endings.

## Testing a change
- Check the logs (`ScreenPlus.com logs -f`) and state (`ScreenPlus.com status --json`, `settings`, `look`,
  `props`). This avoids screenshots.
- The user's installed copy (`%LOCALAPPDATA%\Programs\ScreenPlus`) is usually running, and only one
  instance can run at a time. To try a build:
  1. Compare `ScreenPlus.com version` first and never downgrade.
  2. Run `ScreenPlus.com stop`.
  3. Run the build on a scratch `SCREENPLUS_DATA_DIR`, never on the real data folder.
  4. Ask the user to start the installed copy again (Start menu). Never start it from the agent: see below.
  A dev build re-registers the logon task for its own exe when Start with Windows is on; restore it with the
  installed `ScreenPlus.com startup on` (1.8.4 and older used the Run key `HKCU\...\Run\ScreenPlus`).
- **The Claude desktop app is MSIX-packaged** (`Claude_pzs8sxrjxfjjc`), so every process the agent starts sees a
  copy-on-write view of `%LOCALAPPDATA%`: new files land in `%LOCALAPPDATA%\Packages\Claude_pzs8sxrjxfjjc\LocalCache\Local\`
  and shadow the real ones there, while existing real files are still changed and deleted for real. On 2026-10-29
  a Screen+ restarted from the agent loaded a stale private `config.ini` (from 2026-10-25), and its startup sweeps
  (`url_import_sweep`, `depth_sweep`) deleted real downloads and depth pages that only the real library used (since
  1.8.5 nothing is deleted for missing from the loaded library: only removed entries' files, via `pending-delete.txt`). The
  stale copy was renamed to `ScreenPlus.stale-copy-2026-10-25`. A process outside the package (WMI, Task
  Scheduler) is blocked by the auto-mode classifier. HKCU is virtualized the same way (private hive under
  `Packages\Claude_pzs8sxrjxfjjc\SystemAppData\Helium`): agent processes may read a stale `Run\ScreenPlus`, and
  their HKCU writes may never reach the real one. Task Scheduler calls do reach the real service: test
  `autostart.c` with a scratch build that defines `AUTOSTART_TASK_PREFIX`/`AUTOSTART_RUN_VALUE` as test names,
  never with `build\ScreenPlus.com startup on|off`.
- To test logic without stopping the user's app, compile a scratch harness with `cl`. Link the real `.c`
  files, stub the `app_*`/`ui_*` hooks, and point `SCREENPLUS_DATA_DIR` at a scratch folder.
- `ScreenPlus.exe --capture-preview <id>` renders an HTML wallpaper offscreen.
- Driving a dev build's window: posted/sent mouse clicks don't land (TrackMouseEvent's leave fires because the real
  cursor is elsewhere); send WM_KEYDOWN Tab/Enter instead (focus ring shows where you are) and capture with
  PrintWindow. The window may open minimized: ShowWindow(SW_SHOWNOACTIVATE) first.
- A scratch engine runs beside the user's app: `SCREENPLUS_DATA_DIR=<scratch> ScreenPlus.exe --engine` (no shell,
  no mutex; it attaches to the desktop too, so keep runs short; `taskkill /PID` without /F stops it cleanly). Set
  `pause_on_fullscreen=0`/`pause_when_covered=0` in its config to measure rendering while the user runs a game.
- The screensaver's `/p` mode can be driven with a hidden WinForms window as parent (pump `DoEvents`); never run
  `/s` or `screensaver on` on the user's machine without asking: it covers their screens / changes their settings.
- `docs/media/library.gif` (880×572, 40 frames, 100 ms) is made by running the dev build on demo data,
  capturing with `PrintWindow`, and assembling with Pillow.
- Shell gotcha: the Bash tool collapses `\\` to `\`. Write scripts that contain backslashes with the Write
  tool.

## Known gaps (vs Lively)
- There are no Unity or Godot wallpapers; they are reported as unsupported. Lively app packages' `Arguments` are ignored.
- Missing features: in-app update notices. Web screensavers get no audio, system or
  track data.
- Customise skips author property types `button` and `label`. Web grading has no gamma, because CSS has no
  equivalent.
- Streams need a connection. HLS-only sites can't stream, and content that needs a sign-in is never
  imported.
