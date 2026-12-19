<div align="center">

<img src="docs/media/logo.png" width="300" alt="Screen+">

Live wallpapers for Windows and Linux.

[![Release](https://img.shields.io/github/v/release/CoolNinja2009/ScreenPlus?style=flat-square&color=FFA500&label=release)](https://github.com/CoolNinja2009/ScreenPlus/releases/latest)
[![Downloads](https://img.shields.io/github/downloads/CoolNinja2009/ScreenPlus/total?style=flat-square&label=downloads)](https://github.com/CoolNinja2009/ScreenPlus/releases)
[![License: MIT](https://img.shields.io/badge/license-MIT-2ea44f?style=flat-square)](LICENSE)

<a href="https://apps.microsoft.com/detail/9mtspm0znf19?mode=direct"><img src="https://get.microsoft.com/images/en-us%20dark.svg" width="200" alt="Get it from Microsoft"></a>

</div>

![Screen+ library](docs/media/library.gif)

Screen+ sets videos, GIFs, pictures, web pages and programs as your desktop wallpaper. It is a native app written in C
and stops drawing when the wallpaper is hidden. Most Lively Wallpaper wallpapers work without changes.

**[Download](https://github.com/CoolNinja2009/ScreenPlus/releases/latest)** for Windows 10 or 11 (64-bit)
or Linux (KDE Plasma 6, Hyprland, or X11 desktops such as XFCE).

## Features

- Video, GIF, image, web, link and app (.exe) wallpapers
- Hardware video decoding (H.264, HEVC, VP9, AV1) with a software fallback
- Lively and Wallpaper Engine web and video wallpapers, including audio visualisers
- YouTube and other video links, streamed in high quality
- A store that searches seven wallpaper sites at once
- Per-monitor, duplicated or spanned wallpapers
- Slideshows, day/night wallpapers, favourites and collections
- Games on the desktop: Library → Games → Download games (mouse, Space, Enter, arrows)
- Make wallpaper cooler: 3D depth that follows the mouse, and moving sky, water and plants in pictures
- Colour grading, wallpaper properties, and recordings of your changes that play on a loop
- Pauses for fullscreen apps, covered desktops, the lock screen, battery power and chosen apps
- Screensaver mode, PowerPoint wallpapers (Windows)
- 13 languages, a custom accent colour and an optional lightweight Bare window (beta)
- `.spf` and `.spp` files to share wallpapers and playlists
- No admin rights, portable version, command-line control

## A quick tour

<table>
<tr>
<td width="50%"><b>Store</b>: seven wallpaper sites in one search<br><img src="docs/media/store.gif" alt="Store"></td>
<td width="50%"><b>Customise</b>: colour, properties and Make wallpaper cooler<br><img src="docs/media/customise.gif" alt="Customise"></td>
</tr>
<tr>
<td width="50%"><b>Displays</b>: independent, duplicated or spanned<br><img src="docs/media/displays.gif" alt="Displays"></td>
<td width="50%"><b>Settings</b>: startup, pausing, app rules, slideshows and more<br><img src="docs/media/settings.gif" alt="Settings"></td>
</tr>
</table>

### Bare window (beta)

An optional window built on [Bare](https://github.com/CoolNinja2009/Bare), a lightweight GPU UI framework written for
Screen+. Turn it on in **Settings > Bare window**.

![Bare window](docs/media/bare-window.png)

## Install

**Windows:** get it from the [Microsoft Store](https://apps.microsoft.com/detail/9mtspm0znf19?mode=direct), or run
`ScreenPlus-Setup-<version>.exe`. **Default** offers the sample wallpapers and your Lively library;
**Clean** starts empty. Installing over a copy updates it and keeps your library. Installed copies update themselves
(**Settings > Auto update**); the portable zip does not.

The installer isn't code-signed yet: on a SmartScreen warning, click **More info**, then **Run anyway**. Web wallpapers
need the [WebView2 Runtime](https://go.microsoft.com/fwlink/p/?LinkId=2124703) (built into Windows 11).

Silent install: `ScreenPlus-Setup-<version>.exe /S [/DEFAULT | /CLEAN] [/NOURL] [/VCRUN] [/D=<folder>]`

**Linux:** any distribution with glibc 2.39 or newer. Unpack `ScreenPlus-<version>-linux-x86_64.tar.gz` and run
`./install.sh`, which offers to install anything missing (apt, dnf, zypper or pacman). A `.deb` and an `.rpm` are also
provided. GNOME, the tray and the screensaver aren't supported yet; video links need yt-dlp. On XFCE the wallpaper covers the
desktop icons.

```bash
screenplus start
screenplus import ~/Videos/rain.mp4 --apply
```

## Usage

- **Library**: import files or folders, drag them onto the window, or add a link. For a web wallpaper, import the
  folder that contains `index.html`.
- **Share**: right-click a wallpaper to export it as `.spf`, or a collection as an `.spp` playlist. Opening either
  shows a preview before anything is added. See the [file formats](docs/file-formats.md).
- **Store**: MotionBGS, Lively, MoeWalls, wallsflow, DesktopHut, Wallhaven and 4K Wallpapers. Adult wallpapers are
  hidden by judging each preview on your PC (Settings, on by default). Pick the model in Settings' model manager:
  ScreenPlus Filter (15 MB, the default, downloads the first time), Freepik EVA-02, AdamCodd ViT or Falconsai ViT.
- **Customise**: colours, properties, recordings and Make wallpaper cooler. Depth models (Depth Anything 2 or 3)
  download the first time you pick one.
- **Settings**: startup, screensaver, pausing, app rules, audio, updates, animations and the Bare window.

| Type | Formats |
| --- | --- |
| Video | MP4, M4V, MOV, MKV, WebM, AVI, WMV, MPG, TS, M2TS, GIF |
| Image | JPG, PNG, BMP, GIF, TIFF, WebP, HEIC, AVIF, JXR |
| Web | HTML folders, Lively and Wallpaper Engine web wallpapers |
| App | Windows programs (.exe), Lively app wallpapers |
| Link | [yt-dlp sites](https://github.com/yt-dlp/yt-dlp/blob/master/supportedsites.md), direct video and image links, web pages, magnet links |

Unity, Godot and Wallpaper Engine scene wallpapers aren't supported. App wallpapers are Windows only.

## For wallpaper makers

Web wallpapers get the Lively and Wallpaper Engine APIs (`livelyPropertyListener`, `livelyAudioListener`,
`wallpaperPropertyListener` and the rest) in WebView2, with mouse input but no keyboard. Games (the Games download) also get Space, Enter and the arrow keys while
the desktop is focused.

App wallpapers start as `program.exe --screenplus-parent <hwnd> --screenplus-size <w>x<h>`. Make your window a child of
that window. A `LivelyProperties.json` beside the exe fills Customise, and stdin gets one JSON line per change, for
example `{"type":"property","name":"speed","value":2}`, `{"type":"pause","value":true}` or `{"type":"volume","value":50}`.
The sample wallpapers are app wallpapers built with [Bare](https://github.com/CoolNinja2009/Bare).

## Command line

```text
screenplus status | list | apply <wallpaper> | import <path|link> | export <wallpaper> <file.spf>
screenplus pause | resume | next | volume [0-100] | slideshow ... | schedule ...
screenplus settings [set <key> <value>] | start | show | stop | logs
screenplus help [command]
```

Add `--json` for machine-readable output. Data lives in `%LOCALAPPDATA%\ScreenPlus` (or `SCREENPLUS_DATA_DIR`).

## Building

Windows: Visual Studio 2022 Build Tools, [MSYS2](https://www.msys2.org) UCRT64 with NASM, and
[NSIS 3](https://nsis.sourceforge.io). Run `scripts/build-ffmpeg.sh` once from an MSYS2 UCRT64 shell, then
`build.cmd Release`. Output goes to `build\`. GitLab CI builds Windows and Linux and releases every push to `main`.

## License

MIT, see [LICENSE](LICENSE). Third-party components are listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md):

- [Bare](https://github.com/CoolNinja2009/Bare) (MIT), the UI framework behind the Bare window and the sample app
  wallpapers, with [SDL 3](https://libsdl.org) (zlib), [Diligent Core](https://github.com/DiligentGraphics/DiligentCore)
  (Apache-2.0), [stb](https://github.com/nothings/stb) (MIT) and the [Inter](https://github.com/rsms/inter) and
  [JetBrains Mono](https://github.com/JetBrains/JetBrainsMono) fonts (SIL OFL 1.1)
- [FFmpeg](https://ffmpeg.org) (LGPL-2.1-or-later, dynamically linked)
- [WebView2 SDK](https://developer.microsoft.com/microsoft-edge/webview2/) (BSD-3-Clause)
- [yt-dlp](https://github.com/yt-dlp/yt-dlp) (Unlicense) and [QuickJS-NG](https://github.com/quickjs-ng/quickjs) (MIT), optional
- [rqbit](https://github.com/ikatson/rqbit) (Apache-2.0), downloaded the first time a magnet link is used
- The Store's adult filter models, downloaded when needed: ScreenPlus Filter (distilled from Freepik's), [Freepik
  nsfw_image_detector](https://huggingface.co/Freepik/nsfw_image_detector) (MIT), [AdamCodd
  vit-base-nsfw-detector](https://huggingface.co/AdamCodd/vit-base-nsfw-detector) and [Falconsai
  nsfw_image_detection](https://huggingface.co/Falconsai/nsfw_image_detection) (Apache-2.0)
- [ONNX Runtime](https://github.com/microsoft/onnxruntime) (MIT) and the depth models, downloaded when first picked:
  Depth Anything V2 Small (Apache-2.0), Base and Large (CC BY-NC 4.0); Depth Anything 3 (Apache-2.0); UperNet
  ConvNeXt-Tiny for motion (MIT)
- [Fluent System Icons](https://github.com/microsoft/fluentui-system-icons) (MIT)
- [NSIS](https://nsis.sourceforge.io) for the installer
- SHARP isn't included. It downloads (1.3 GB) only after you accept Apple's research-only licence, or you supply your own `.onnx`.

Wallpapers in the screenshots belong to their authors. Screen+ is not affiliated with Lively Wallpaper, Wallpaper
Engine or the Store's sites.

Screen+ is about 58,000 lines of code (54,000 of them C), plus about 58,000 more in Bare.

Built with help from [Claude Code](https://claude.com/claude-code).
