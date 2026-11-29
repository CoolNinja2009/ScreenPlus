<div align="center">

<img src="docs/media/logo.png" width="300" alt="Screen+">

Live wallpapers for Windows and Linux.

[![Release](https://img.shields.io/github/v/release/CoolNinja2009/ScreenPlus?style=flat-square&color=FFA500&label=release)](https://github.com/CoolNinja2009/ScreenPlus/releases/latest)
[![Downloads](https://img.shields.io/github/downloads/CoolNinja2009/ScreenPlus/total?style=flat-square&label=downloads)](https://github.com/CoolNinja2009/ScreenPlus/releases)
[![License: MIT](https://img.shields.io/badge/license-MIT-2ea44f?style=flat-square)](LICENSE)

</div>

![Screen+ library](docs/media/library.gif)

Screen+ sets videos, GIFs, pictures and web pages as your desktop wallpaper. It is a native app written in C
and pauses rendering when the wallpaper is hidden. Most Lively Wallpaper wallpapers work without changes.

**[Download](https://github.com/CoolNinja2009/ScreenPlus/releases/latest)** for Windows 10 or 11 (64-bit) and Linux (KDE Plasma 6, Hyprland, or X11 desktops such as XFCE).
Linux support is experimental and may be unstable on some setups.

## Features

- Video, GIF, image and web wallpapers
- Hardware video decoding (H.264, HEVC, VP9, AV1) with a software fallback
- Lively and Wallpaper Engine web and video wallpapers, including audio visualisers
- Wallpapers from YouTube and other video links
- A store that searches seven wallpaper sites at once
- Per-monitor wallpapers, or one wallpaper duplicated or spanned across monitors
- Screensaver mode
- Slideshow (in order or shuffled, from every wallpaper, your favourites or a collection) and day/night wallpapers
- Favourites, collections, sorting and multi-select in the library
- Volume, overall and per wallpaper
- PowerPoint presentations as wallpapers, with their transitions and animations (Windows, needs PowerPoint)
- Make wallpaper cooler: turns a picture or video into a 3D wallpaper that follows the mouse, and makes the sky,
  water and plants in a picture move
- Colour grading and wallpaper properties, and recordings of your changes that play on a loop
- A customisable accent colour across the app
- The window in English, Deutsch, Español, Français, Italiano, Português, Русский, 日本語, 简体中文, हिन्दी, বাংলা, தமிழ் or తెలుగు (Settings › Language; Store listings stay as the sites write them)
- Upscaling for videos and pictures smaller than the display (Smooth or Sharp)
- Layout editor: fit, stretch, original or drag your own size (Shift keeps the shape), with a black, blurred, mirrored, edge or colour border
- Pauses for fullscreen apps, covered desktops, the lock screen and battery power
- App rules: pause while chosen apps are in front, mute while chosen apps use the microphone (calls)
- Starts the moment you sign in, with a still of your wallpaper on screen until it does
- No admin rights needed, portable version available
- Command-line control

## Install

Run `ScreenPlus-Setup-<version>.exe` from the [latest release](https://github.com/CoolNinja2009/ScreenPlus/releases/latest).
**Default** adds the sample wallpapers and your Lively library; **Clean** starts empty. Installing over an existing
copy updates it and keeps your library.

Installed copies update themselves from GitHub (**Settings > Auto update**). The portable zip does not.

The installer is not code-signed yet, so SmartScreen may warn you: click **More info**, then **Run anyway**.
Web wallpapers need the [WebView2 Runtime](https://go.microsoft.com/fwlink/p/?LinkId=2124703), which is included
with Windows 11.

Silent install: `ScreenPlus-Setup-<version>.exe /S [/DEFAULT | /CLEAN] [/NOURL] [/VCRUN] [/D=<folder>]`

The SHARP model is available at [HuggingFace](https://huggingface.co/Cool2009/SHARP-onnx)

## Usage

- **Library**: import files or a folder, or drag them onto the window. For a web wallpaper, import the folder that
  contains `index.html`. The link button adds a video, image or web page from a URL. Videos stream in high quality, straight into RAM; Download saves them instead.
- **Share wallpapers**: right-click a wallpaper and choose **Export (.spf)**. On Windows, select multiple cards and drag
  any selected card to File Explorer to copy all of them as `.spf` files. The drag shows the card and how many files it
  carries. Right-click a collection to export its `.spp` playlist; packaging runs in the background so the app
  remains responsive. An `.spp` is a compressed playlist of `.spf` wallpaper
  files and keeps the slideshow interval. Each `.spf` includes the wallpaper, its Customise settings and recordings,
  and any depth maps already made. Double-click or drop either format to preview it (depth model, settings,
  recordings) before adding it; `screenplus inspect` prints the same. On Linux, dragging
  a card outside the window opens a native save dialog; dragging a selected group opens a folder picker and exports
  the group in the background. URL wallpapers keep their link and customisation settings in the archive; they need
  an internet connection when played.
  The [file format documentation](docs/file-formats.md) describes both archives and their manifests.
- **Store**: search MotionBGS, Lively, MoeWalls, wallsflow, DesktopHut, Wallhaven and 4K Wallpapers. Sites that don't allow
  direct downloads open in your browser.
- **Displays**: choose Independent, Duplicate or Span.
- **Customise**: adjust colours and the wallpaper's own properties. **Make wallpaper cooler** works on pictures and
  videos. Pick a depth model (Depth Anything 2 or 3, Small to Large); each shows how well this PC runs it and how
  long it takes. A model downloads the first time you pick it (100 MB to 1.4 GB). It needs the Visual C++
  Redistributable 14.44 or newer. Motion in pictures uses one more model (238 MB, downloaded once).
  The record button on **Look & colour** or the wallpaper's properties records what you change until you stop it,
  then plays it on a loop; edit it as graphs (speed, smoothing, draw over a line) or delete it.
- **Settings**: startup, screensaver, pausing, app rules, audio, updates and window animation preference (Full, Reduced or Off).

| Type | Formats |
| --- | --- |
| Video | MP4, M4V, MOV, MKV, WebM, AVI, WMV, MPG, TS, M2TS, GIF |
| Image | JPG, PNG, BMP, GIF, TIFF, WebP, HEIC, AVIF, JXR |
| Web | HTML folders, Lively and Wallpaper Engine web wallpapers |
| App | A Windows program (.exe), Lively app wallpapers |
| Link | [Sites supported by yt-dlp](https://github.com/yt-dlp/yt-dlp/blob/master/supportedsites.md), direct video and image links, web pages |

Unity, Godot and Wallpaper Engine scene wallpapers are not supported. App wallpapers are Windows only.

## Wallpaper API

Web wallpapers get the Lively and Wallpaper Engine APIs: `livelyPropertyListener`, `livelyAudioListener`,
`livelyCurrentTrack`, `livelySystemInformation`, `livelyWallpaperPlaybackChanged`, `wallpaperRegisterAudioListener`
and `wallpaperPropertyListener`. Pages run in WebView2 at `https://wallpaper.screenplus.example/` and receive mouse
input but not keyboard input.

App wallpapers start as `program.exe --screenplus-parent <hwnd> --screenplus-size <w>x<h>` (also `SCREENPLUS_PARENT`).
Create your window as a child of that window, or Screen+ takes in your first window. The mouse arrives as normal
window messages. A `LivelyProperties.json` beside the exe fills Customise, and stdin gets one JSON line per change:
`{"type":"property","name":"speed","value":2}`, `{"type":"pause","value":true}` (stop drawing) and
`{"type":"volume","value":0..100}`. An .spf can carry a program; opening one says so before anything is added.

## Command line

```text
screenplus status | list [filter] | displays
screenplus apply <wallpaper> [--display N]
screenplus import <path|link>... | remove <wallpaper>
screenplus export <wallpaper> <file.spf>
screenplus export collection:<name> <file.spp>
screenplus pause | resume | next | restart | audio [on|off] | volume [0-100]
screenplus slideshow [on|off] [every N] [shuffle on|off] [from all|favourites|<collection>]
screenplus schedule [on|off | day|night <wallpaper> | times <day hour> <night hour>]
screenplus favourite <wallpaper> | collection [add|remove|play] ... | slides <wallpaper> <seconds>
screenplus look | props | settings [set <key> <value>]
screenplus rules [pause|mute add|remove <app>]
screenplus screensaver | update | tools | vcredist
screenplus start | show | hide | stop | logs [-f]
screenplus help [command]
```

Add `--json` for machine-readable output.

## Data

Settings, logs and downloads are stored in `%LOCALAPPDATA%\ScreenPlus`. Set `SCREENPLUS_DATA_DIR` to use a
different folder.

## Linux

KDE Plasma 6, Hyprland and X11 desktops such as XFCE (there the wallpaper covers the desktop icons). GNOME isn't supported yet. The window is `screenplus show`; there's no tray or screensaver yet.
Any distribution with glibc 2.39 or newer (Ubuntu 24.04, KDE neon, Debian 13, Fedora, openSUSE, Arch and later). Unpack
`ScreenPlus-<version>-linux-x86_64.tar.gz` and run `./install.sh`: it finds what your system is missing and offers to
install it with your package manager (apt, dnf, zypper or pacman). `./install.sh --check` only reports. There are also
a `.deb` (Ubuntu 24.04+ and KDE neon, or Debian 13+) and an `.rpm` (Fedora). Then:

```bash
screenplus start
screenplus import ~/Videos/rain.mp4 --apply
```

Tar installs update in place. Fedora RPM installs can download a verified update from Settings and install it through
DNF after a Polkit authorization prompt. Debian packages update through the system package manager.

`screenplus help` lists the commands. Video links need yt-dlp.

## macOS (in testing)

Apple silicon, macOS 12 or newer. Not released yet: build it on the Mac with Xcode's command line tools and
[Homebrew](https://brew.sh), then open the app (the first time on another Mac: right-click > Open).

```bash
bash scripts/build-mac.sh          # build-mac/Screen+.app and a .dmg
open build-mac/Screen+.app
bash scripts/mac-report.sh         # a zip on the Desktop to send back
```

## Building

Requirements: Visual Studio 2022 Build Tools (C++ and Windows SDK), [MSYS2](https://www.msys2.org) UCRT64 with
NASM, and [NSIS 3](https://nsis.sourceforge.io) for the installer.

```bash
scripts/build-ffmpeg.sh    # once, from an MSYS2 UCRT64 shell
```

```bat
build.cmd Release
```

The app and installer are written to `build\`. GitLab CI builds Windows and Linux and releases every push to `main`.

## License

MIT, see [LICENSE](LICENSE). Third-party components are listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md):

- [FFmpeg](https://ffmpeg.org) (LGPL-2.1-or-later, dynamically linked)
- [WebView2 SDK](https://developer.microsoft.com/microsoft-edge/webview2/) (BSD-3-Clause)
- [yt-dlp](https://github.com/yt-dlp/yt-dlp) (Unlicense) and [QuickJS-NG](https://github.com/quickjs-ng/quickjs) (MIT), optional
- SHARP is not included or downloaded. Its weights are Apple's and limited by Apple's licence, so you supply your own
  `.onnx` and are responsible for following that licence.
- [ONNX Runtime](https://github.com/microsoft/onnxruntime) (MIT) and the depth models, each downloaded when it is first
  picked: [Depth Anything V2](https://huggingface.co/onnx-community/depth-anything-v2-small) Small (Apache-2.0), Base and
  Large (CC BY-NC 4.0); [Depth Anything 3](https://huggingface.co/onnx-community/depth-anything-v3-small) Small, Base and
  Large (Apache-2.0); [UperNet ConvNeXt-Tiny](https://huggingface.co/openmmlab/upernet-convnext-tiny) for motion
  (MIT)
- [NSIS](https://nsis.sourceforge.io) for the installer

Wallpapers in the screenshots belong to their authors. Screen+ is not affiliated with Lively Wallpaper, Wallpaper
Engine or the Store's sites.

Built with help from [Claude Code](https://claude.com/claude-code).
