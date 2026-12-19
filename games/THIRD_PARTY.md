# Third-party games

Games bundled in this folder, adapted to run offline as full-screen Screen+ wallpapers. Each folder keeps the upstream licence file.

## 2048

- Folder: `2048/`
- Upstream: https://github.com/gabrielecirulli/2048
- Commit: `478b6ec346e3787f589e4af751378d06ded4cbbc`
- Licence: MIT
- Author: Gabriele Cirulli
- Changes: Kept the board and score header, dropped intro/explanation/credit text and links, removed polyfills, mobile meta and the .eot/.svg fonts; board scaled to fit and centred; Space/Enter answer the win/game-over message; mouse drag slides tiles.

## Hextris

- Folder: `hextris/`
- Upstream: https://github.com/Hextris/hextris
- Commit: `3f4847dc8fd7dab3d1c87e6324b9159d92fbd396`
- Licence: GPL-3.0
- Author: Logan Engstrom, Garrett Finucane, Noah Moroze, Michael Yang
- Changes: Removed AdSense, Google Analytics (2x), the score beacon to a remote IP, the remote a.js loader, Google Fonts, Font Awesome, social share/rrssb buttons, app-store badges and links in help/pause text; dropped hammer.js and sweet-alert; no pause on window blur; click anywhere starts; middle click pauses; unload handler switched to pagehide.

## Clumsy Bird

- Folder: `clumsy-bird/`
- Upstream: https://github.com/ellisonleao/clumsy-bird
- Commit: `fae3d487d5102af29fb3f78431cbd45e9b83aed3`
- Licence: GPL-3.0
- Author: Ellison Leão
- Changes: Built from the unminified sources (js/clumsy.js) instead of build/clumsy-min.js; removed share/tweet images, meta/OG tags, .ogg audio and extra font formats; middle click replaces the M mute key; Up arrow also flaps; no pause on blur; letterboxed canvas centred with the scenery continued into the side bars.

## T-Rex Runner

- Folder: `t-rex-runner/`
- Upstream: https://github.com/wayou/t-rex-runner
- Commit: `5455bfa408ec6b707c7300ff194b7390733a766d`
- Licence: BSD-3-Clause
- Author: wayou (from the Chromium offline game by The Chromium Authors)
- Changes: Removed Google Fonts and the README gifs; new minimal CSS; game centred and scaled to fit the screen at all times; night mode inverts the whole page; left/right mouse buttons jump/duck; no pause on window blur/focus; frame delta clamped after stalls.

## Astray

- Folder: `astray/`
- Upstream: https://github.com/wwwtyro/Astray
- Commit: `d3c4f61f2cbbe35752fbfa205f85a41d7f9fe0f0`
- Licence: Unlicense
- Author: Rye Terrell (wwwtyro)
- Changes: Texture paths made relative and brick/concrete textures converted to JPEG; KeyboardJS replaced by held-key tracking (h/j/k/l and the I-key help removed); hold left mouse button to roll towards the cursor; full-window canvas with no scrollbars.

## Tetris

- Folder: `tetris/`
- Upstream: https://github.com/jakesgordon/javascript-tetris
- Commit: `e5c0c42f7dac0f3514a55eff656c6e22e95d68ed`
- Licence: MIT
- Author: Jake Gordon
- Changes: Dark full-screen theme with the court sized in whole-pixel blocks to fit the screen; removed the FPS stats panel and Esc; Space/Enter start, Space hard-drops while playing; mouse click rotates, right click hard-drops, wheel moves left/right.

## Tiny Platformer

- Folder: `tiny-platformer/`
- Upstream: https://github.com/jakesgordon/javascript-tiny-platformer
- Commit: `50cbd06c410efe768b7c76f4458387a194130339`
- Licence: MIT
- Author: Jake Gordon
- Changes: Removed the FPS meter, instructions text and unused tiles.png/level.tmx; map scaled to fit the screen with its aspect ratio kept; Up also jumps; mouse buttons run left/right, middle click (or both buttons) jumps.

## Racer

- Folder: `racer/`
- Upstream: https://github.com/jakesgordon/javascript-racer
- Commit: `3e8a060b5900755db27f899612a74a77427c853e`
- Licence: MIT
- Author: Jake Gordon
- Changes: Uses v4.final as index.html; removed v1-v3, the tweak/settings panel, version links, FPS stats, music (3.5 MB mp3/ogg) and mute button; canvas follows the viewport, with horizontal projection capped to a 4:3 frame so wide screens are not stretched; mouse accelerate/steer/brake.

## Pong

- Folder: `pong/`
- Upstream: https://github.com/jakesgordon/javascript-pong
- Commit: `ca3240536e4f79ab7144388e56ed19de715b6662`
- Licence: MIT
- Author: Jake Gordon
- Changes: Removed the sidebar (tutorial links, settings) and part1-part5; the computer plays itself until someone joins and again after a game ends; Space/Enter/click start a single player game; Up/Down replace Q/A; holding the left mouse button makes the paddle follow the cursor; "press 1/2" images replaced by a drawn prompt; canvas fit with pixelated scaling.

## Pac-Man

- Folder: `pacman/`
- Upstream: https://github.com/daleharvey/pacman
- Commit: `3acc5e2bb10e93c8f08eceb1562e1a16d672a1c6`
- Licence: WTFPL
- Author: Dale Harvey
- Changes: Removed the page header and writeup links, Modernizr and the .ogg audio; audio loading no longer blocks the start; canvas rendered at screen resolution and centred; Space/Enter replace N (start) and P (pause); right click replaces S (sound); left click steers Pac-Man towards the click.

## Asteroids

- Folder: `asteroids/`
- Upstream: https://github.com/dmcinnes/HTML5-Asteroids
- Commit: `930301cbda83ed3b120f64b801d937d077ee2da0`
- Licence: MIT
- Author: Doug McInnes
- Changes: Removed the iPad touch controls; play field takes the screen aspect ratio and is rendered at screen resolution; colours inverted to white-on-black; Enter replaces P (pause), middle click replaces M (sound); mouse fire/thrust/turn; sound playback fixed for current browsers.

## Tower Building

- Folder: `tower/`
- Upstream: https://github.com/iamkun/tower_game
- Commit: `c6fa84afe179b661fa71cf7cc8788d0c47ca2875`
- Licence: MIT
- Author: iamkun (BMQB, Inc.)
- Changes: Removed Google Analytics (gtag), the WeChat invite/share overlay, favicon and unused images, .ogg audio and extra font formats; restart reloads the page without a query string; Space/Enter/Down start, drop and restart; page re-fits on resize; audio play() rejections caught.

## Dusk Runner (with Raptor Run)

- Folder: `duskrunner/`
- Upstream: https://github.com/MARSPILOT/DUSKRUNNER
- Commit: `e413dcc62ac91c8bc1cbc37b6a9146bece155f3f`
- Licence: none stated in the repository (added at the request of the Screen+ maintainer); bundled pixel font under the SIL Open Font License (`fonts/OFL.txt`)
- Author: MARSPILOT
- Changes: Enter or right click pauses and resumes (P/Escape can't reach a wallpaper), middle click mutes (M), hold left click on a side to steer, maps and Raptor Run picked by clicking (number keys, R and B can't reach it); no pause when the window loses focus; records file buttons, web manifest and service worker removed (records stay in the browser).
