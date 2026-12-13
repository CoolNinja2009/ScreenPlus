# Third-party notices

## FFmpeg 8.1.3 — LGPL-2.1-or-later (dynamically linked)

Screen+ uses the FFmpeg libraries `avformat-62.dll`, `avcodec-62.dll`, `avutil-60.dll`,
`swscale-9.dll` and `swresample-6.dll`, built from the unmodified upstream release
<https://ffmpeg.org/releases/ffmpeg-8.1.3.tar.xz>
(SHA-256 `7138D28C96D9D3E3AF4EE3D8CAD72741F8FFB40DA90C1112235DEA3ECD3178A3`).

- Licensed under the GNU Lesser General Public License v2.1 or later; full text in
  `licenses/COPYING.LGPLv2.1`. The build contains no GPL or non-free components
  (`--enable-gpl` / `--enable-nonfree` are not used; `FFMPEG_LICENSE` = "LGPL version 2.1 or later").
- The exact configure line is recorded in `licenses/BUILDINFO.txt`; the reproducible build
  script is `scripts/build-ffmpeg.sh`. Source for the shipped FFmpeg binaries is the
  tarball above.
- The libraries are dynamically linked (delay-loaded) and may be replaced: drop in any
  ABI-compatible FFmpeg 8.x build of the same major versions next to `ScreenPlus.exe`.
- Linux: the Fedora `.rpm` and the Ubuntu `.deb` ship FFmpeg 8.1.4
  (<https://ffmpeg.org/releases/ffmpeg-8.1.4.tar.xz>, SHA-256
  `8155BDAF6640BFCEC206D543A152832D1737A225EB64EDF7D9E4F912F0F04BAC`; the same branch, kept level with
  Fedora's own) as `libavformat.so.62`, `libavcodec.so.62`,
  `libavutil.so.60`, `libswscale.so.9` and `libswresample.so.6` in `/usr/lib/screenplus/ffmpeg/`
  (with `COPYING.LGPLv2.1`), built by `scripts/build-ffmpeg-linux.sh` (also LGPL only), dynamically
  linked and replaceable in the same way. The other Linux packages use the system's FFmpeg.
- Codec patents: some formats (e.g. H.264/HEVC) may be covered by patents in some
  jurisdictions. Distributors are responsible for any required licenses.

## SDL 3.4.18 — zlib; gtk4-layer-shell 1.0.4 — MIT (Ubuntu `.deb` only)

Ubuntu 24.04 has neither, so the Ubuntu `.deb` ships `libSDL3.so.0` and `libgtk4-layer-shell.so.0` in
`/usr/lib/screenplus/`, built unmodified from <https://github.com/libsdl-org/SDL/releases/tag/release-3.4.18> and
<https://github.com/wmww/gtk4-layer-shell/releases/tag/v1.0.4> by `scripts/build-libs-linux.sh`, with their licences
(`LICENSE.SDL3.txt`, `LICENSE.gtk4-layer-shell.txt`) in `/usr/share/doc/screenplus/`. The other packages use the system's.

## Microsoft Edge WebView2 SDK 1.0.4258.31 — BSD-3-Clause

`WebView2LoaderStatic.lib` (statically linked) and `WebView2.h` from the
`Microsoft.Web.WebView2` NuGet package. Copyright (C) Microsoft Corporation.
Redistribution and use in source and binary forms, with or without modification, are
permitted provided that the conditions of the BSD 3-Clause license are met (see the
`LICENSE.txt` in the NuGet package). The WebView2 *Runtime* is not redistributed; it is
part of Windows 11 and installable on Windows 10.

## yt-dlp 2026.10.21 — Unlicense; QuickJS-NG 0.17.0 — MIT (optional, separate programs)

Used only by "Import from a link" (the optional setup component, or the `tools` folder of the
portable zip). The unmodified official release binaries are run as separate processes, never
linked: `yt-dlp.exe` from <https://github.com/yt-dlp/yt-dlp/releases/tag/2026.10.21>
(SHA-256 `33121d192d706e62f684a06f80918e3f3a8ba52ac3a65213b6951c39c7d9f555`; public domain under
the Unlicense, its bundled components carry their own notices) and `qjs.exe`
(`qjs-windows-x86_64.exe`) from <https://github.com/quickjs-ng/quickjs/releases/tag/v0.17.0>
(SHA-256 `2aeabf0092c3262d6b2609824418f7dd7ed1f1df939f73b2b15645230cac0d77`; Copyright (c)
Fabrice Bellard, Charlie Gordon and the QuickJS-NG contributors, MIT License). Screen+ refuses
any file that does not match these checksums.

## rqbit 9.1.0 — Apache-2.0 (optional, separate program, downloaded on request)

Used only for magnet links. The unmodified official release binary is run as a separate process, never linked:
`rqbit.exe` from <https://github.com/ikatson/rqbit/releases/tag/v9.1.0> (SHA-256
`9fb0c0dbe63ea7ca04611039e0244e570d115e79d3a0d4ac2bba22b9d80f3cbc`; Linux `rqbit-linux-amd64`
`921061a82ee6a6b26754c6367886b5b6b4ce5916d3edd5db79c6cd5f2c23499f`; Copyright 2021 Igor Katson, Apache License 2.0).
Screen+ refuses any file that does not match these checksums.

## Store adult filter models (optional, the chosen one downloaded when the Store needs it)

Run with ONNX Runtime below. Screen+ refuses any file that does not match these checksums.

- ScreenPlus Filter (the default): an EfficientNet-B2 distilled from Freepik's model below, from
  <https://huggingface.co/Cool2009/screenplusfilter> (`screenplusfilter.onnx`, SHA-256
  `09c38aecf955d458b622683beab28497e623622ecc4fccde53a1987653d224c8`).
- Freepik nsfw_image_detector — MIT: an ONNX export of <https://huggingface.co/Freepik/nsfw_image_detector> (EVA-02
  Base, Copyright 2025 Freepik Company S.L., MIT License), from <https://huggingface.co/Cool2009/nsfw-image-detector-onnx>
  (`model.onnx`, SHA-256 `8cd4ea30f9b38a89110f855d9adc708b25e039ed19a4445cb734d5335280bed2`).
- AdamCodd vit-base-nsfw-detector — Apache-2.0: <https://huggingface.co/AdamCodd/vit-base-nsfw-detector>
  (`onnx/model_quantized.onnx`, SHA-256 `432763a6899ebc418c55f784b98f90565e5fc694c778d2ffcb0294b12f6a7404`).
- Falconsai nsfw_image_detection — Apache-2.0: onnx-community's export,
  <https://huggingface.co/onnx-community/nsfw_image_detection-ONNX> (`onnx/model_quantized.onnx`, SHA-256
  `d9afb1e057104e6cc8616d174f0f6a8b8b0389c839eea7d5efa4bdf1a77efd27`).

## ONNX Runtime 1.24.4 (DirectML build) — MIT; Depth Anything V2 Small — Apache-2.0 (optional, downloaded on request)

Used only by "Make wallpaper cooler". Nothing is bundled: on the user's request Screen+ downloads, verifies
(SHA-256) and keeps `onnxruntime.dll` from the official `Microsoft.ML.OnnxRuntime.DirectML` 1.24.4 NuGet package
(SHA-256 `57e9f11b73437bef7a309496135d4c1f96b1a8e9ddba60013fa27bfc1d788681`; Copyright (c) Microsoft
Corporation, MIT License) and the unquantized FP32 ONNX export of Depth Anything V2 Small
(<https://huggingface.co/onnx-community/depth-anything-v2-small>, SHA-256
`afb6a5c28f3b6bf1618c6e43f02073ef9dfdc70e937502d51603e57b0a1df10c`; Copyright the Depth Anything V2 authors,
Apache License 2.0). Only the ONNX Runtime C API headers are used at build time. DirectML is the copy that is
part of Windows.

## Microsoft Visual C++ Redistributable (x64) 14.44 (optional, downloaded on request)

ONNX Runtime needs it. When it is missing or older than 14.44, setup (or `screenplus vcredist install`) downloads
Microsoft's own installer from <https://aka.ms/vs/17/release/vc_redist.x64.exe> (the pinned build, SHA-256
`cc0ff0eb1dc3f5188ae6300faef32bf5beeba4bdd6e8e445a9184072096b713b`, signed by Microsoft Corporation) and runs it
after Windows' administrator prompt. It is never bundled; its own license terms apply.

## Sample wallpapers (`samples\`: the portable zip, and setup's optional download)

Aurora and Singularity are Screen+'s own. The others are Lively Wallpaper packages by the authors below; each
folder keeps its own license file and its source link (`LivelyInfo.json`).

| Folder | Wallpaper | Author | License |
| --- | --- | --- | --- |
| `0wj1biqk.f41` | Fluids | Pavel Dobryakov (Lively port: rocksdanister) | MIT |
| `4yvhquwl.pcv` | Simple System | rocksdanister | MIT |
| `abqqpcp4.hv3` | Rain | rocksdanister | CC BY-NC-SA 3.0 |
| `iqdvd4pt.jyo` | Triangles & Light | Maksim Surguy | MIT |
| `lgz4xpht.sjn` | The Hill | Yoichi Kobayashi | MIT |
| `mylulkt4.dn1` | Living Room | rocksdanister | MIT |
| `nps35xrp.5eh` | Medusae | Jay Weeks | Artistic License 2.0 |
| `ptpcxvcd.hlz` | Periodic Table | Mike Golus | MIT |
| `rtnm43pj.wyl` | Parallax.js | Matthew Wagerfield | MIT |
| `spfaevge.qza` | Music Tunnel | rocksdanister | MIT |
| `xn0quq52.bq2` | Matrix Rain Customizable | parambirs, khuong | none stated (see its `README.md`) |
| `zmijuhra.1n3` | Music TV (LQ) | rocksdanister | MIT |
| `NullSaint` | NULL//SAINT | Screen+ | MIT; its photo `media/neon-streets.jpg` ("Neon streets", Unsplash via Wikimedia Commons) is CC0 1.0 |

## Bare — MIT

The Bare window (`screenplus-bare-ui`) and the sample app wallpapers are built on Bare, Copyright (c) 2026 CoolN,
MIT License. https://github.com/CoolNinja2009/Bare

Bare brings in SDL 3 (zlib), Diligent Core (Apache License 2.0, https://github.com/DiligentGraphics/DiligentCore),
stb (MIT / public domain, https://github.com/nothings/stb), and the Inter and JetBrains Mono fonts (SIL Open Font
License 1.1).

## Windows SDK / system components

Direct3D 11, DXGI, Direct2D, DirectWrite, WIC, WASAPI, DWM and the Segoe fonts are part of
Windows and are not redistributed.

## Fluent System Icons

`resources/fonts/FluentSystemIcons-Regular.ttf`, the Linux window's icons. MIT License, Copyright (c) 2020 Microsoft Corporation.
https://github.com/microsoft/fluentui-system-icons

## SHARP — not included

Screen+ contains no part of Apple's SHARP model and does not download it. The SHARP option loads an ONNX file the user
supplies; that file stays under Apple's licence, and following it is up to the user. The preprocessing and file
conversion in `src/app/depth_infer.c` were written for Screen+ from the behaviour of https://github.com/apple/ml-sharp.
