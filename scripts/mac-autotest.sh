#!/bin/bash
# Screen+ macOS automatic test: the checks of mac-test.sh with no tester. Instead of asking what is on the desktop it
# captures the engine's window with mac-probe (scripts/mac-probe.swift) and measures it: a video must change between
# two captures, a picture must not, pause must freeze it, Look must brighten it, the sound must reach the speakers.
# Runs on a Mac with a screen (a tester's, or GitHub's macOS runner in macos-test.yml), in ~3 minutes:
#     bash scripts/mac-autotest.sh [--app <Screen+.app>] [--media <dir>] [--out <dir>]
# Defaults: the app and media beside this script (the .dmg's kit), else build-mac/'s. The app is copied to a temp
# folder and run on its own data dir and socket: /Applications and the tester's library and settings aren't touched,
# and a running copy of Screen+ is stopped and started again at the end. Captures and sound need Screen Recording
# for Terminal, the pointer check Accessibility; without them those checks are SKIP, not FAIL.
# Results: results.tsv (id, PASS|FAIL|SKIP|INFO, detail; the ids match mac-test.sh's), summary.txt, frames/ (one
# capture per check), logs, in a zip. Exit status: the number of FAILs (0 = all passed). Bash 3.2.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC=""; MEDIA=""; OUT=""; ZIPTO=""
while [ $# -gt 0 ]; do
    case "$1" in
        --app) SRC=$2; shift 2;;
        --media) MEDIA=$2; shift 2;;
        --out) OUT=$2; ZIPTO=$(dirname "$2"); shift 2;;
        *) echo "usage: $0 [--app <Screen+.app>] [--media <dir>] [--out <dir>]" >&2; exit 64;;
    esac
done
for d in "$HERE" "/Volumes/Screen+" "$HERE/../build-mac"; do
    [ -z "$SRC" ] && [ -d "$d/Screen+.app" ] && SRC="$d/Screen+.app"
    [ -z "$MEDIA" ] && [ -d "$d/media" ] && MEDIA="$d/media"
    [ -z "$MEDIA" ] && [ -d "$d/test-media" ] && MEDIA="$d/test-media"
done
[ -n "$SRC" ] && [ -d "$SRC" ] || { echo "No Screen+.app: pass --app" >&2; exit 64; }
STAMP=$(date +%Y%m%d-%H%M)
# A short path: the test's socket lives under it (sun_path is 104 bytes; macOS's mktemp -d ignores TMPDIR)
WORK=$(mktemp -d /tmp/spa.XXXX)
[ -n "$OUT" ] || OUT="$WORK/screenplus-autotest-$STAMP"
mkdir -p "$OUT/frames"
OUT="$(cd "$OUT" && pwd)"
RES="$OUT/results.tsv"; LOG="$OUT/run.log"; : > "$RES"
FR="$WORK/f"; mkdir -p "$FR"

B=$'\033[1m'; G=$'\033[32m'; R=$'\033[31m'; Y=$'\033[33m'; D=$'\033[2m'; N=$'\033[0m'
[ -t 1 ] || { B=""; G=""; R=""; Y=""; D=""; N=""; }
say()  { echo "$@" | tee -a "$LOG"; }
step() { echo; say "${B}== $*${N}"; }
result() {   # result <id> <PASS|FAIL|SKIP|INFO> <detail>
    printf '%s\t%s\t%s\n' "$1" "$2" "${3:-}" >> "$RES"
    case "$2" in PASS) c=$G;; FAIL) c=$R;; SKIP) c=$Y;; *) c=$D;; esac
    say "   ${c}$2${N} $1 ${D}${3:-}${N}"
}
gt() { awk -v a="$1" -v b="$2" 'BEGIN { exit !(a > b) }'; }    # floats: bash only compares integers
field() { echo "$2" | tr ' ' '\n' | sed -n "s/^$1=//p"; }        # field luma "luma=1 lit=2" -> 1

step "Screen+ macOS automatic test ($(date))"
APP="$WORK/Screen+.app"
cp -R "$SRC" "$APP" && xattr -cr "$APP" 2>/dev/null
BIN="$APP/Contents/MacOS"; SP="$BIN/screenplus"; PBIN="${BIN//+/\\+}"    # pgrep -f takes a regex: escape the "+"
say "App: $SRC ($(defaults read "$SRC/Contents/Info" CFBundleShortVersionString 2>/dev/null)), media: ${MEDIA:-none}"

# The probe: beside this script (the kit), else build-mac/, else built here if Xcode's tools are installed
PROBE=""
for p in "$HERE/mac-probe" "$HERE/../build-mac/mac-probe"; do   # a copy: the .dmg's is quarantined
    [ -x "$p" ] && cp "$p" "$WORK/mac-probe" && xattr -c "$WORK/mac-probe" 2>/dev/null && { PROBE="$WORK/mac-probe"; break; }
done
if [ -z "$PROBE" ] && [ -f "$HERE/mac-probe.swift" ] && command -v swiftc >/dev/null; then
    swiftc -O "$HERE/mac-probe.swift" -o "$WORK/mac-probe" 2>>"$LOG" && PROBE="$WORK/mac-probe"
fi
SEE=0; HEAR=0; TOUCH=0
if [ -n "$PROBE" ]; then
    ACC=$("$PROBE" access)
    [ "$(field screen "$ACC")" = yes ] && { SEE=1; HEAR=1; }
    [ "$(field accessibility "$ACC")" = yes ] && TOUCH=1
    [ $SEE = 1 ] || { "$PROBE" request >/dev/null 2>&1; say "${Y}Terminal can't see the screen: allow it in System Settings > Privacy & Security > Screen Recording, reopen Terminal and run this again.${N}"; }
    sw_vers -productVersion | grep -q '^1[23]\.' && SEE=0     # window capture needs macOS 14
else ACC="no probe"; fi
result access INFO "$ACC"

# A running copy of Screen+ (the tester's own) is stopped now and started again at the end
REAL=$(pgrep -f 'Screen\+\.app/Contents/MacOS/screenplus( |$)' | head -1)
REAL_APP=""
if [ -n "$REAL" ]; then
    REAL_BIN=$(ps -o command= -p "$REAL" | sed 's#/screenplus\( .*\)*$##')
    REAL_APP="${REAL_BIN%/Contents/MacOS}"
    "$REAL_BIN/screenplus" stop --quiet >/dev/null 2>&1; sleep 2
    pkill -f "${REAL_BIN//+/\\+}/screenplus" 2>/dev/null    # started with another TMPDIR: stop can't reach it
fi

ORIG_TMPDIR="${TMPDIR:-}"
export SCREENPLUS_DATA_DIR="$WORK/data" TMPDIR="$WORK/tmp/"
mkdir -p "$SCREENPLUS_DATA_DIR" "$TMPDIR"
spc() { echo "\$ screenplus $*" >> "$OUT/cli.txt"; "$SP" "$@" >> "$OUT/cli.txt" 2>&1; local r=$?; echo "[exit $r]" >> "$OUT/cli.txt"; return $r; }
START_MARK="$WORK/start"; touch "$START_MARK"

{
    echo "== system"; sw_vers; uname -m; sysctl -n machdep.cpu.brand_string; sysctl -n hw.memsize
    echo "== displays"; system_profiler SPDisplaysDataType 2>/dev/null | grep -E "Chipset|Resolution|Display Type|Main Display|Refresh|:$" | head -40
    echo "== app"; ls -la "$BIN"; codesign --verify --deep --strict "$SRC" 2>&1 && echo "signature verifies"
} > "$OUT/system.txt" 2>&1
OS=$(sw_vers -productVersion); CHIP=$(sysctl -n machdep.cpu.brand_string)
NDISP=$(system_profiler SPDisplaysDataType 2>/dev/null | grep -c "Resolution")
result system INFO "macOS $OS, $CHIP, $NDISP display(s)"
if codesign --verify --deep --strict "$SRC" >/dev/null 2>&1; then result signature PASS
else result signature FAIL "codesign --verify --deep --strict fails: macOS calls the app damaged"; fi

engine_pid() { pgrep -f "$PBIN/screenplus-engine" | head -1; }
shown() { grep -h "engine: '" "$SCREENPLUS_DATA_DIR"/logs/*.log 2>/dev/null | tail -1 | sed 's/.*engine: //'; }
# grab <name>: capture the engine's desktop window (looked up again: a new wallpaper is a new window) into $FR/<name>.png
grab() {
    local pid w; pid=$(engine_pid); [ -n "$pid" ] || return 1
    w=$("$PROBE" windows "$pid" | awk '$2 < 0 { print $1; exit }'); [ -n "$w" ] || return 1
    "$PROBE" grab "$w" "$FR/$1.png" 2>>"$LOG"
}
keep() { sips -Z 960 "$FR/$1.png" --out "$OUT/frames/$2.png" >/dev/null 2>&1; }   # a small copy for the report
# look <id> <moving|still>: two captures 1.5 s apart; a blank, frozen or (for a picture) moving wallpaper fails
look_at() {
    local id=$1 want=$2 s lit ch
    [ $SEE = 1 ] || { result "$id" SKIP "can't capture the screen"; return; }
    grab "$id-a" && sleep 1.5 && grab "$id-b" || { result "$id" FAIL "no wallpaper window to capture"; return; }
    keep "$id-a" "$id"
    s=$("$PROBE" stats "$FR/$id-a.png" "$FR/$id-b.png"); lit=$(field lit "$s"); ch=$(field changed "$s")
    if ! gt "$lit" 0.05; then result "$id" FAIL "blank: $s"
    elif [ "$want" = moving ] && ! gt "$ch" 0.002; then result "$id" FAIL "not moving: $s"
    elif [ "$want" = still ] && gt "$ch" 0.002; then result "$id" FAIL "moving, expected still: $s"
    else result "$id" PASS "$want: $s"; fi
}
# The engine's memory (MB) and CPU, sampled for <seconds>
perf() {
    local pid i=0 max=0 cpu=0 rss c; pid=$(engine_pid)
    while [ $i -lt "$1" ] && [ -n "$pid" ]; do
        read -r rss c <<< "$(ps -o rss=,%cpu= -p "$pid")"; [ -n "${rss:-}" ] || break
        rss=$((rss / 1024)); [ "$rss" -gt "$max" ] && max=$rss
        cpu=$(awk -v a="$cpu" -v b="$c" 'BEGIN { print a + b }'); i=$((i + 1)); sleep 1
    done
    [ $i -gt 0 ] && echo "max ${max} MB, avg cpu $(awk -v a="$cpu" -v n="$i" 'BEGIN { printf "%.1f", a / n }')%"
}
# sound <seconds>: the engine's own sound level ("peak=.. rms=.."), or nothing
sound() { local pid; pid=$(engine_pid); [ -n "$pid" ] && "$PROBE" audio "$pid" "$1" 2>>"$LOG"; }

# ------------------------------------------------------------------ CLI and service
step "Command line and service"
spc version && result cli.version PASS "$("$SP" version 2>&1 | head -1)" || result cli.version FAIL
spc help >/dev/null && result cli.help PASS || result cli.help FAIL
spc paths && result cli.paths PASS || result cli.paths FAIL
if spc start; then sleep 3; fi
if "$SP" status >/dev/null 2>&1; then result service.start PASS; else result service.start FAIL "status doesn't answer (see logs)"; fi
# A laptop on battery would freeze every video, and windows over the desktop would pause it
spc settings set pause_on_battery off; spc settings set pause_when_covered off
spc status --json; spc displays; spc settings
result displays INFO "$("$SP" displays 2>&1 | tr '\n' ' ' | tr -s ' ' | cut -c1-160)"

# ------------------------------------------------------------------ wallpapers
wallpaper() {   # wallpaper <id> <file> <moving|still>
    local id=$1 f=$2
    [ -e "$f" ] || { result "$id" SKIP "no test file $(basename "$f")"; return; }
    if ! spc import "$f" --apply; then result "$id" FAIL "import failed (see cli.txt)"; return; fi
    sleep 4
    if [ -n "$(engine_pid)" ]; then result "$id.engine" PASS "$(shown)"; else result "$id.engine" FAIL "screenplus-engine not running"; return; fi
    look_at "$id" "$3"
    result "$id.perf" INFO "$(perf 5)"
}
step "Wallpapers"
wallpaper video.h264 "$MEDIA/video-h264.mp4" moving
wallpaper video.hevc "$MEDIA/video-hevc.mov" moving
wallpaper video.webm "$MEDIA/video-vp9.webm" moving
wallpaper picture.png "$MEDIA/picture.png" still
wallpaper picture.gif "$MEDIA/anim.gif" moving

PAGE="$WORK/page"; mkdir -p "$PAGE" "$WORK/pointer"
cat > "$PAGE/index.html" <<'HTML'
<!doctype html><meta charset="utf-8"><title>Screen+ test page</title>
<style>html,body{margin:0;height:100%;overflow:hidden;background:#123;color:#fff;font:600 12vh -apple-system,sans-serif}
#t{position:absolute;top:35%;width:100%;text-align:center}</style><div id="t"><span id="c">0</span></div>
<script>let n=0;setInterval(()=>{c.textContent=++n},250);</script>
HTML
# Still apart from a dot under the pointer: any change between two captures is the pointer
cat > "$WORK/pointer/index.html" <<'HTML'
<!doctype html><meta charset="utf-8"><title>Screen+ pointer test</title>
<style>html,body{margin:0;height:100%;overflow:hidden;background:#000}#d{position:absolute;width:160px;height:160px;margin:-80px;border-radius:50%;background:#0f0;display:none}</style>
<div id="d"></div><script>addEventListener('mousemove',e=>{d.style.display='block';d.style.left=e.clientX+'px';d.style.top=e.clientY+'px'});</script>
HTML
wallpaper page "$PAGE/index.html" moving

step "Interactive page (pointer)"
if [ $SEE = 0 ] || [ $TOUCH = 0 ]; then result page.pointer SKIP "needs Screen Recording and Accessibility for Terminal"
elif ! XY=$("$PROBE" free 2>/dev/null); then result page.pointer SKIP "no bare desktop to point at (windows cover it)"
elif ! spc settings set html_mouse on || ! spc import "$WORK/pointer/index.html" --apply; then result page.pointer FAIL "html_mouse or import failed"
else
    sleep 4; grab ptr-a
    set -- $XY; "$PROBE" move "$1" "$2" $(($1 + 120)) "$2"; sleep 1; grab ptr-b; keep ptr-b page.pointer
    s=$("$PROBE" stats "$FR/ptr-a.png" "$FR/ptr-b.png")
    if gt "$(field changed "$s")" 0.002; then result page.pointer PASS "a dot followed the pointer: $s"
    else result page.pointer FAIL "the page didn't see the pointer at $XY: $s"; fi
fi

# ------------------------------------------------------------------ playback controls
step "Playback controls"
# apply, not import --apply: importing a file that is already in the library doesn't apply it
spc import "$MEDIA/video-h264.mp4"
if [ -e "$MEDIA/video-h264.mp4" ] && spc apply video-h264 && sleep 4 && [ $SEE = 1 ]; then
    grab base && keep base playing
    spc pause; sleep 2
    if "$SP" status 2>&1 | head -1 | grep -qi paused; then look_at pause still; else result pause FAIL "status doesn't say Paused"; fi
    spc resume; sleep 2; look_at resume moving
    l0=$(field luma "$("$PROBE" stats "$FR/base.png")")
    spc look set brightness 60 contrast 30; sleep 2
    if grab look; then keep look look; l1=$(field luma "$("$PROBE" stats "$FR/look.png")")
        if gt "$l1" "$(awk -v a="$l0" 'BEGIN { print a + 8 }')"; then result look PASS "luma $l0 -> $l1"
        else result look FAIL "not brighter: luma $l0 -> $l1"; fi
    else result look FAIL "no capture"; fi
    spc look reset
    # Fit leaves a border on a display that isn't 16:9 (the test video is); on a 16:9 display it changes nothing
    WH=$("$PROBE" windows "$(engine_pid)" | awk '$2 < 0 { print $5, $6; exit }')
    if awk -v w="${WH% *}" -v h="${WH#* }" 'BEGIN { r = w / h; exit !(r > 1.74 && r < 1.82) }'; then result layout SKIP "16:9 display"
    else
        spc layout fit border blur; sleep 2
        if grab layout; then keep layout layout; s=$("$PROBE" stats "$FR/base.png" "$FR/layout.png")
            if gt "$(field changed "$s")" 0.1; then result layout PASS "fit + blur border: $s"; else result layout FAIL "looks the same: $s"; fi
        else result layout FAIL "no capture"; fi
        spc layout reset
    fi
else result playback SKIP "no h264 test video or no screen capture"; fi

step "Sound"
if [ $HEAR = 0 ] || [ ! -e "$MEDIA/video-h264.mp4" ]; then result sound SKIP "needs Screen Recording for Terminal and the h264 test video"
else
    spc audio on; spc volume 60; sleep 2; s=$(sound 3)
    if [ -z "$s" ]; then result sound SKIP "sound capture failed (see run.log)"
    elif gt "$(field rms "$s" | sed 's/-inf/-999/')" -50; then result sound PASS "$s"
    else result sound FAIL "silent: $s"; fi
    spc audio off; sleep 2; s=$(sound 3)
    if [ -z "$s" ]; then result mute SKIP "sound capture failed"
    elif gt "$(field rms "$s" | sed 's/-inf/-999/')" -70; then result mute FAIL "still playing: $s"
    else result mute PASS "$s"; fi
fi
spc next; sleep 3; result next INFO "$(shown)"
result fullscreen SKIP "needs a person: mac-test.sh"

if [ "$NDISP" -gt 1 ]; then
    step "Several displays"
    spc mode span; sleep 4; result span INFO "windows: $("$PROBE" windows "$(engine_pid)" | awk '$2 < 0' | tr '\n' ';')"
    spc mode duplicate; sleep 4; result duplicate INFO "windows: $("$PROBE" windows "$(engine_pid)" | awk '$2 < 0' | tr '\n' ';')"
    spc mode independent
else result displays.multi SKIP "one display"; fi

# ------------------------------------------------------------------ the window
step "The Screen+ window"
bare_check() {   # bare_check <id>: the Bare window is up after 5 s, and draws something
    local pid w s
    pid=$(pgrep -f "$PBIN/screenplus-bare-ui" | head -1)
    [ -n "$pid" ] || { result "$1" FAIL "screenplus-bare-ui didn't start or quit"; return; }
    if [ $SEE = 0 ]; then result "$1" PASS "running (not captured)"; return; fi
    w=$("$PROBE" windows "$pid" | awk '$2 >= 0 && $5 > 200 { print $1; exit }')
    if [ -n "$w" ] && "$PROBE" grab "$w" "$FR/$1.png" 2>>"$LOG"; then
        keep "$1" "$1"; s=$("$PROBE" stats "$FR/$1.png")
        if gt "$(field lit "$s")" 0.02; then result "$1" PASS "$s"; else result "$1" FAIL "blank window: $s"; fi
    else result "$1" FAIL "no window on screen"; fi
    ps -o rss=,%cpu= -p "$pid" | awk -v id="$1" '{ printf "%s\t%s\tmemory %d MB, cpu %s%%\n", id ".perf", "INFO", $1 / 1024, $2 }' >> "$RES"
}
pkill -f "$PBIN/screenplus-bare-ui" 2>/dev/null
spc show; sleep 5; bare_check window
pkill -f "$PBIN/screenplus-bare-ui" 2>/dev/null; sleep 1
for g in blur glass; do        # the see-through window (off by default)
    SP_MAC_GLASS=$g "$BIN/screenplus-bare-ui" > "$OUT/window-$g.txt" 2>&1 &
    sleep 5; bare_check "window.$g"
    pkill -f "$PBIN/screenplus-bare-ui" 2>/dev/null; sleep 1
done

# ------------------------------------------------------------------ Store, start at login, stop
step "Store, start at login, stop"
if spc store; then result store PASS "$("$SP" store 2>&1 | head -2 | tr '\n' ' ' | cut -c1-100)"; else result store FAIL "see cli.txt"; fi
AGENT="$HOME/Library/LaunchAgents/org.screenplus.agent.plist"
HAD_AGENT=0; [ -f "$AGENT" ] && { HAD_AGENT=1; cp "$AGENT" "$WORK/agent.plist"; }
if spc startup on && [ -f "$AGENT" ]; then result startup.on PASS; cp "$AGENT" "$OUT/"; else result startup.on FAIL "no LaunchAgent plist"; fi
# Give start at login back as it was: the tester's own copy, or none
if [ $HAD_AGENT = 1 ]; then cp "$WORK/agent.plist" "$AGENT"; else spc startup off; rm -f "$AGENT"; fi
EP=$(engine_pid)
spc stop; sleep 3
if pgrep -f "$PBIN/screenplus" >/dev/null; then result stop FAIL "processes still running"; pkill -f "$PBIN/screenplus"
else result stop PASS; fi
if [ -n "$EP" ] && [ -n "$PROBE" ] && [ -n "$("$PROBE" windows "$EP" 2>/dev/null)" ]; then result stop.desktop FAIL "the engine's windows are still on screen"
else result stop.desktop PASS "no Screen+ window left on the desktop"; fi

# ------------------------------------------------------------------ the report
CRASH=$(find "$HOME/Library/Logs/DiagnosticReports" -newer "$START_MARK" -iname "*screenplus*" 2>/dev/null)
if [ -n "$CRASH" ]; then result crashes FAIL "$(echo "$CRASH" | xargs -n1 basename | tr '\n' ' ')"; echo "$CRASH" | while read -r c; do cp "$c" "$OUT/"; done
else result crashes PASS "no crash reports"; fi
cp -R "$SCREENPLUS_DATA_DIR/logs" "$OUT/logs" 2>/dev/null
cp "$SCREENPLUS_DATA_DIR/config.ini" "$OUT/" 2>/dev/null
P=$(grep -c $'\tPASS\t' "$RES"); F=$(grep -c $'\tFAIL\t' "$RES"); S=$(grep -c $'\tSKIP\t' "$RES")
{
    echo "Screen+ macOS automatic test $STAMP: $P passed, $F failed, $S skipped"
    echo "macOS $OS, $CHIP, $NDISP display(s), Screen+ $("$SP" version 2>&1 | head -1)"
    grep -v $'\tPASS\t' "$RES" | awk -F'\t' '{printf "- %s %s: %s\n", $2, $1, $3}'
} > "$OUT/summary.txt"
ZIP=""
for d in ${ZIPTO:+"$ZIPTO"} "$HOME/Desktop" "$HOME" /tmp; do    # beside --out, else the Desktop
    z="$d/$(basename "$OUT").zip"
    (cd "$(dirname "$OUT")" && zip -qr "$z" "$(basename "$OUT")") 2>>"$LOG" && [ -s "$z" ] && { ZIP=$z; break; }
done
unset SCREENPLUS_DATA_DIR; export TMPDIR="$ORIG_TMPDIR"
if [ -n "$REAL_APP" ]; then "$REAL_APP/Contents/MacOS/screenplus" start >/dev/null 2>&1; fi
rm -rf "$APP" "$WORK/data" "$WORK/tmp" "$FR"

step "Done"
cat "$OUT/summary.txt"
say "Results: $OUT${ZIP:+ (zip: $ZIP)}"
exit "$F"
