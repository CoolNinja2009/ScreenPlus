#!/bin/bash
# Screen+ for macOS (Apple silicon, macOS 12+): builds it and packs build-mac/Screen+.app and
# build-mac/ScreenPlus-<version>-macos.dmg. Needs Xcode's command line tools (xcode-select --install) and Homebrew.
#
#   scripts/build-mac.sh [version]          build, pack, and say how to try it
#   scripts/build-mac.sh --run [version]    the same, then start it from the build and collect a report
#
# The window is the Bare one (SDL3 GPU on Metal); the classic window isn't built on macOS.
# Homebrew's libraries (SDL3, FFmpeg) are copied into the app (dylibbundler), so the .dmg runs on a Mac
# without Homebrew. The app is signed ad hoc only: on another Mac, right-click > Open the first time.
set -euo pipefail
cd "$(dirname "$0")/.."

RUN=0
if [ "${1:-}" = "--run" ]; then RUN=1; shift; fi
VERSION=${1:-$(sed -n 's/^set(SCREENPLUS_VERSION "\([^"]*\)".*/\1/p' CMakeLists.txt)}
BUILD=build-mac
APP="$BUILD/Screen+.app"

if [ "$(uname)" != Darwin ]; then echo "This builds the macOS app; run it on a Mac." >&2; exit 1; fi
xcode-select -p >/dev/null 2>&1 || { echo "Install Xcode's command line tools first: xcode-select --install" >&2; exit 1; }
if ! command -v brew >/dev/null; then
    echo "Install Homebrew first: https://brew.sh" >&2
    exit 1
fi
if [ "${SKIP_BREW:-0}" != 1 ]; then
    brew install --quiet cmake ninja pkg-config sdl3 ffmpeg dylibbundler
fi

# Bare: a Bare folder beside this one (the zip a tester gets), else the checkout beside Wallpaper+, else the pinned commit
BARE=()     # used as ${BARE[@]+...}: bash 3.2 calls an empty array unbound
if [ -f ../Bare/CMakeLists.txt ]; then BARE=(-DBARE_SOURCE_DIR="$(cd ../Bare && pwd)"); fi
cmake -S . -B "$BUILD" -G Ninja ${BARE[@]+"${BARE[@]}"} -DCMAKE_BUILD_TYPE=Release -DSCREENPLUS_VERSION="$VERSION" \
      -DCMAKE_OSX_DEPLOYMENT_TARGET=12.0 -DCMAKE_OSX_ARCHITECTURES=arm64 -DSCREENPLUS_BARE_UI=ON -DSCREENPLUS_UI=OFF
cmake --build "$BUILD"

OUT="$BUILD/src/linux"
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources" "$APP/Contents/Frameworks"
# The programs and Homebrew's libraries are bundled and signed outside the app (dylibbundler rewrites them), then
# copied in, and the bundle is signed last
PRE="$BUILD/pre"
rm -rf "$PRE"
mkdir -p "$PRE/MacOS" "$PRE/Frameworks"
for f in screenplus screenplus-engine screenplus-bare-ui screenplus-depth.so; do
    if [ -f "$OUT/$f" ]; then cp "$OUT/$f" "$PRE/MacOS/"; else echo "note: $f was not built"; fi
done
[ -f "$PRE/MacOS/screenplus-bare-ui" ] || { echo "The Bare window didn't build (it needs SDL3 3.4+)" >&2; exit 1; }
# Data goes in Contents/Resources (paths_resource_dir): codesign can't seal a bundle with data in Contents/MacOS,
# and macOS then calls the app "damaged"
cp resources/depth.html resources/splat.html "$APP/Contents/Resources/"
cp -R resources/fonts samples "$APP/Contents/Resources/"
cp src/linux/kde/org.screenplus.wallpaper/contents/ui/pointer.js "$APP/Contents/Resources/"
sed "s/@VERSION@/$VERSION/g" src/mac/Info.plist > "$APP/Contents/Info.plist"

# Icon: Quick Look renders the SVG, sips and iconutil make the .icns
ICON=$(mktemp -d)
if qlmanage -t -s 1024 -o "$ICON" branding/icon.svg >/dev/null 2>&1 && [ -f "$ICON/icon.svg.png" ]; then
    mkdir "$ICON/ScreenPlus.iconset"
    for s in 16 32 128 256 512; do
        sips -z $s $s "$ICON/icon.svg.png" --out "$ICON/ScreenPlus.iconset/icon_${s}x${s}.png" >/dev/null
        sips -z $((s * 2)) $((s * 2)) "$ICON/icon.svg.png" --out "$ICON/ScreenPlus.iconset/icon_${s}x${s}@2x.png" >/dev/null
    done
    iconutil -c icns "$ICON/ScreenPlus.iconset" -o "$APP/Contents/Resources/ScreenPlus.icns" || echo "note: no icon"
fi
rm -rf "$ICON"

# Homebrew's libraries into Contents/Frameworks; dylibbundler signs each program and library (ad hoc)
BINS=()
for f in "$PRE"/MacOS/screenplus*; do BINS+=(-x "$f"); done
dylibbundler -of -cd -b "${BINS[@]}" -d "$PRE/Frameworks" -p @executable_path/../Frameworks/ >/dev/null
for f in "$PRE"/MacOS/* "$PRE"/Frameworks/*; do codesign --force --sign - "$f"; done
cp "$PRE"/MacOS/* "$APP/Contents/MacOS/"
cp "$PRE"/Frameworks/* "$APP/Contents/Frameworks/"
# Then the bundle itself (ad hoc), which seals Contents/Resources; without it Gatekeeper says "damaged" instead of
# offering Open Anyway
codesign --force --sign - "$APP"
codesign --verify --deep --strict "$APP" || { echo "The app's signature doesn't verify" >&2; exit 1; }
DMG="$BUILD/ScreenPlus-$VERSION-macos.dmg"
rm -f "$DMG"
STAGE=$(mktemp -d)
cp -R "$APP" "$STAGE/"
ln -s /Applications "$STAGE/Applications"
# The tester's kit beside the app: the test suites (mac-test.sh asks the tester, mac-autotest.sh measures the screen
# with mac-probe) and their media, made here with Homebrew's ffmpeg in build-mac/test-media (CI's autotest uses it too)
cp scripts/mac-test.sh "$STAGE/Test Screen+.command"
cp scripts/mac-autotest.sh "$STAGE/Test Screen+ automatically.command"
chmod +x "$STAGE/Test Screen+.command" "$STAGE/Test Screen+ automatically.command"
swiftc -O -target arm64-apple-macos12.0 scripts/mac-probe.swift -o "$BUILD/mac-probe" && codesign --force --sign - "$BUILD/mac-probe" \
    && cp "$BUILD/mac-probe" "$STAGE/" || echo "note: no mac-probe (the automatic test can't see the screen)"
M="$BUILD/test-media"
rm -rf "$M"; mkdir -p "$M"
FF="ffmpeg -hide_banner -loglevel error -y"
$FF -f lavfi -i testsrc=s=1920x1080:r=30:d=12 -f lavfi -i sine=f=440:d=12 -c:v libx264 -pix_fmt yuv420p -crf 26 \
    -c:a aac -b:a 96k -shortest "$M/video-h264.mp4" || echo "note: no h264 test video"
$FF -f lavfi -i testsrc2=s=1920x1080:r=30:d=10 -c:v libx265 -tag:v hvc1 -pix_fmt yuv420p -crf 30 "$M/video-hevc.mov" \
    || echo "note: no hevc test video"
# Bars with a square moving across: a still clip can't show whether it plays
$FF -f lavfi -i "smptebars=s=1280x720:r=30:d=8[a];color=white:s=120x120:r=30:d=8[b];[a][b]overlay=x='mod(t*300\,1160)':y=300" \
    -c:v libvpx-vp9 -b:v 1M "$M/video-vp9.webm" || echo "note: no vp9 test video"
$FF -f lavfi -i gradients=s=2560x1440:d=1 -frames:v 1 "$M/picture.png" || echo "note: no test picture"
$FF -f lavfi -i testsrc=s=480x270:r=10:d=3 "$M/anim.gif" || echo "note: no test gif"
cp -R "$M" "$STAGE/media"
cat > "$STAGE/How to test.txt" <<'TXT'
Thanks for testing Screen+ on macOS!

1. Open Terminal (Cmd+Space, type Terminal).
2. Paste this line and press Return:

   bash "/Volumes/Screen+/Test Screen+.command"

It installs Screen+ into Applications, then walks you through ~10 minutes of checks:
it changes your desktop wallpaper a few times and asks yes/no questions about what you see.
Your own Screen+ library and settings are not touched.

At the end a zip appears on your Desktop (screenplus-test-....zip). Please send that file back.
A short summary is also copied to your clipboard so you can paste it in a message.

No time for questions? "Test Screen+ automatically.command" runs the checks on its own (~3 minutes):

   bash "/Volumes/Screen+/Test Screen+ automatically.command"

It captures the wallpaper to see what is showing, so macOS asks to let Terminal record the screen (allow it, reopen
Terminal and run it again). Keep your hands off the mouse while it runs. Send back the screenplus-autotest-....zip.
TXT
hdiutil create -quiet -volname "Screen+" -srcfolder "$STAGE" -ov -format UDZO "$DMG"
rm -rf "$STAGE"
echo
echo "Built $APP and $DMG"

if [ $RUN = 0 ]; then
    echo "Try it:  open \"$APP\"        (or: \"$APP/Contents/MacOS/screenplus\" help)"
    echo "Then send back the report: scripts/mac-report.sh"
    exit 0
fi
"$APP/Contents/MacOS/screenplus" stop >/dev/null 2>&1 || true
open "$APP"
sleep 8
exec scripts/mac-report.sh
