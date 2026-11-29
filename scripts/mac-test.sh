#!/bin/bash
# Screen+ macOS test suite: what a tester runs, start to end, in ~10 minutes. It ships in the .dmg as
# "Test Screen+.command" beside the app and the test media; run it from Terminal:
#     bash "/Volumes/Screen+/Test Screen+.command"
# It installs the app if needed, then runs automatic checks plus a few yes/no questions about what is on screen,
# and leaves one zip on the Desktop (results, logs, crash reports, memory/CPU samples) to send back.
# The tests use their own data folder and socket: the tester's own library and settings aren't touched.
# Bash 3.2 (macOS's own). Keys: y = yes, n = no, s = skip; after n you can type what you saw.
set -u
KIT="$(cd "$(dirname "$0")" && pwd)"
[ -d "$KIT/Screen+.app" ] || [ ! -d "/Volumes/Screen+/Screen+.app" ] || KIT="/Volumes/Screen+"   # a copy run from elsewhere
MEDIA="$KIT/media"
[ -d "$MEDIA" ] || MEDIA="$KIT/mac-test-media"
STAMP=$(date +%Y%m%d-%H%M)
# A short path: the test's socket lives under it, and sun_path is 104 bytes (macOS's mktemp -d ignores TMPDIR, and
# its default folder is long)
OUT="$(mktemp -d /tmp/sp.XXXX)/screenplus-test-$STAMP"
mkdir -p "$OUT"
RES="$OUT/results.tsv"
LOG="$OUT/run.log"
: > "$RES"

B=$'\033[1m'; G=$'\033[32m'; R=$'\033[31m'; Y=$'\033[33m'; D=$'\033[2m'; N=$'\033[0m'
say()  { echo "$@" | tee -a "$LOG"; }
step() { echo; say "${B}== $*${N}"; }
result() {   # result <id> <PASS|FAIL|SKIP|INFO> <detail>
    printf '%s\t%s\t%s\n' "$1" "$2" "${3:-}" >> "$RES"
    case "$2" in PASS) c=$G;; FAIL) c=$R;; SKIP) c=$Y;; *) c=$D;; esac
    say "   ${c}$2${N} $1 ${D}${3:-}${N}"
}
ask() {      # ask <id> <question>: y/n/s from the tester; after n, what they saw
    local a note=""
    while :; do
        printf '%s' "${B}?${N} $2 ${D}[y/n/s]${N} " > /dev/tty
        read -r a < /dev/tty
        case "$a" in y|Y) result "$1" PASS "tester: yes"; return 0;;
                     s|S) result "$1" SKIP "tester skipped"; return 2;;
                     n|N) printf '  What did you see instead? (Enter to skip) ' > /dev/tty; read -r note < /dev/tty
                          result "$1" FAIL "tester: no${note:+ - $note}"; return 1;; esac
    done
}
pause_for() { printf '%s' "${D}$* - press Enter${N}" > /dev/tty; read -r _ < /dev/tty; }

# ------------------------------------------------------------------ the app
step "Screen+ macOS test ($(date))"
say "This takes about 10 minutes. Your own Screen+ library and settings are not touched."
say "Answer with y (yes), n (no) or s (skip). The report lands on your Desktop at the end."

APP=/Applications/Screen+.app
if [ -d "$KIT/Screen+.app" ] && [ "$KIT" != /Applications ]; then
    NEW=$(defaults read "$KIT/Screen+.app/Contents/Info" CFBundleShortVersionString 2>/dev/null)
    OLD=$(defaults read "$APP/Contents/Info" CFBundleShortVersionString 2>/dev/null)
    say "Installing Screen+ $NEW into /Applications${OLD:+ (replacing $OLD)}"
    pkill -f "/Screen\+.app/Contents/MacOS/screenplus" 2>/dev/null; sleep 1
    rm -rf "$APP" && cp -R "$KIT/Screen+.app" /Applications/ || { say "${R}Could not copy the app into /Applications${N}"; exit 1; }
fi
[ -d "$APP" ] || { say "${R}Screen+.app isn't in /Applications. Open the .dmg and run this from it.${N}"; exit 1; }
xattr -cr "$APP" 2>/dev/null       # unsigned test build: no "damaged app" prompt
BIN="$APP/Contents/MacOS"
SP="$BIN/screenplus"
PBIN="${BIN//+/\\+}"   # pgrep/pkill -f take a regex: the "+" in Screen+.app must be escaped

# A real copy may be running: stop it now, offer to start it again at the end
REAL_RUNNING=0
if pgrep -f "$PBIN/screenplus" >/dev/null 2>&1; then REAL_RUNNING=1; "$SP" stop --quiet >/dev/null 2>&1; sleep 2; fi
pkill -f "$PBIN/screenplus" 2>/dev/null

ORIG_TMPDIR="${TMPDIR:-}"
export SCREENPLUS_DATA_DIR="$OUT/data" TMPDIR="$OUT/tmp/"
mkdir -p "$SCREENPLUS_DATA_DIR" "$TMPDIR"
spc() { echo "\$ screenplus $*" >> "$OUT/cli.txt"; "$SP" "$@" >> "$OUT/cli.txt" 2>&1; local r=$?; echo "[exit $r]" >> "$OUT/cli.txt"; return $r; }

{
    echo "== system"; sw_vers; uname -m; sysctl -n machdep.cpu.brand_string; sysctl -n hw.memsize
    echo "== displays"; system_profiler SPDisplaysDataType 2>/dev/null | grep -E "Chipset|Resolution|Display Type|Main Display|Refresh|:$" | head -40
    echo "== app"; defaults read "$APP/Contents/Info" CFBundleShortVersionString; ls -la "$BIN"
    echo "== libraries"; otool -L "$BIN"/screenplus* 2>&1 | grep -v "/System/\|/usr/lib/"
    echo "== signature"; codesign -dv "$BIN/screenplus" 2>&1 | head -5
} > "$OUT/system.txt" 2>&1
OS=$(sw_vers -productVersion); CHIP=$(sysctl -n machdep.cpu.brand_string)
NDISP=$(system_profiler SPDisplaysDataType 2>/dev/null | grep -c "Resolution")
result system INFO "macOS $OS, $CHIP, $NDISP display(s)"

# rss/cpu of the processes matching <pattern> for <seconds>; kills them over <MB> (a runaway, like the glass one)
watch_proc() {
    local pat=$1 secs=$2 limit=$3 name=$4 i=0 max=0 cpu=0 n=0 rss c pid
    while [ $i -lt "$secs" ]; do
        pid=$(pgrep -f "$pat" | head -1)
        [ -z "$pid" ] && { echo "$name: gone after ${i}s" >> "$OUT/memory.txt"; WATCH="gone after ${i}s (crash?)"; return 1; }
        read -r rss c <<< "$(ps -o rss=,%cpu= -p "$pid")"
        rss=$((rss / 1024)); [ "$rss" -gt "$max" ] && max=$rss
        cpu=$(echo "$cpu + $c" | bc); n=$((n + 1))
        echo "$name t=${i}s rss=${rss}MB cpu=${c}%" >> "$OUT/memory.txt"
        if [ "$rss" -gt "$limit" ]; then
            pkill -9 -f "$pat"; WATCH="killed: ${rss} MB after ${i}s (limit $limit)"; return 1
        fi
        sleep 1; i=$((i + 1))
    done
    WATCH="max ${max} MB, avg cpu $(echo "scale=1; $cpu / $n" | bc)%"
    return 0
}
engine_up() { pgrep -f "$PBIN/screenplus-engine" >/dev/null; }
shown() { grep -h "engine: '" "$SCREENPLUS_DATA_DIR"/logs/*.log 2>/dev/null | tail -1; }

# ------------------------------------------------------------------ CLI and service
step "Command line and service"
spc version && result cli.version PASS "$("$SP" version 2>&1 | head -1)" || result cli.version FAIL
spc help >/dev/null && result cli.help PASS || result cli.help FAIL
spc paths && result cli.paths PASS || result cli.paths FAIL
spc tools; result cli.tools INFO "$("$SP" tools 2>&1 | tr '\n' ' ' | cut -c1-120)"
if spc start; then sleep 3; fi
if "$SP" status >/dev/null 2>&1; then result service.start PASS; else result service.start FAIL "status doesn't answer"; fi
# The test's own settings: a laptop on battery would freeze every video, and Terminal covering the desktop while the
# tester answers would pause it (and its sound)
spc settings set pause_on_battery off; spc settings set pause_when_covered off
spc status --json; spc displays; spc settings
result displays INFO "$("$SP" displays 2>&1 | tr '\n' ' ' | cut -c1-160)"

# ------------------------------------------------------------------ wallpapers
wallpaper() {   # wallpaper <id> <file> <question>
    local id=$1 f=$2
    [ -e "$f" ] || { result "$id" SKIP "no test file $(basename "$f")"; return; }
    if ! spc import "$f" --apply; then result "$id.import" FAIL "import failed (see cli.txt)"; return; fi
    sleep 4
    if engine_up; then result "$id.engine" PASS "$(shown)"; else result "$id.engine" FAIL "screenplus-engine not running"; fi
    watch_proc "$PBIN/screenplus-engine" 8 3000 "$id"; result "$id.perf" INFO "$WATCH"
    ask "$id" "$3"
}
step "Wallpapers (look at your desktop; move windows aside if needed)"
wallpaper video.h264 "$MEDIA/video-h264.mp4" "Is a moving test pattern (colour bars with a running counter) on your desktop, behind the icons, on every display?"
wallpaper video.hevc "$MEDIA/video-hevc.mov" "Is a different moving pattern (a moving colour gradient) on the desktop now?"
wallpaper video.webm "$MEDIA/video-vp9.webm" "WebM video: are SMPTE colour bars (vertical stripes) with a white square moving across them on the desktop?"
wallpaper picture.png "$MEDIA/picture.png" "Is a still colour gradient picture on the desktop?"
wallpaper picture.gif "$MEDIA/anim.gif" "Is a small animated (moving) test pattern on the desktop?"

PAGE="$OUT/page"; mkdir -p "$PAGE"
cat > "$PAGE/index.html" <<'HTML'
<!doctype html><meta charset="utf-8"><title>Screen+ test page</title>
<style>html,body{margin:0;height:100%;overflow:hidden;background:#123;color:#fff;font:600 5vh -apple-system,sans-serif}
#t{position:absolute;top:40%;width:100%;text-align:center}#d{position:absolute;width:80px;height:80px;margin:-40px;border-radius:50%;background:#0d5;display:none}</style>
<div id="t">Screen+ test page<br><span id="c">0</span></div><div id="d"></div>
<script>let n=0;setInterval(()=>{c.textContent=++n},1000);
let h=0;(function f(){h=(h+0.3)%360;document.body.style.background='hsl('+h+',50%,25%)';requestAnimationFrame(f)})();
addEventListener('mousemove',e=>{d.style.display='block';d.style.left=e.clientX+'px';d.style.top=e.clientY+'px'});
addEventListener('mousedown',()=>{d.style.background='#f50'});addEventListener('mouseup',()=>{d.style.background='#0d5'});</script>
HTML
wallpaper page "$PAGE/index.html" "Is a page saying 'Screen+ test page' with a counter going up, and a slowly changing background colour?"

step "Interactive page (pointer)"
if spc settings set html_mouse on; then
    sleep 2
    ask page.pointer "Move the pointer over an empty part of the desktop. Does a green dot follow it (and turn orange while you click)?"
else result page.pointer FAIL "settings set html_mouse on failed"; fi

# ------------------------------------------------------------------ playback controls
step "Playback controls"
spc apply video-h264; sleep 3      # not import --apply: a file already in the library isn't applied again
spc pause; sleep 2; ask pause "Pause: did the moving pattern freeze?"
spc resume; sleep 2; ask resume "Resume: is it moving again?"
spc look set brightness 60 contrast 30; sleep 2; ask look "Look: did it get clearly brighter / more contrasty?"
spc look reset
spc layout fit border blur; sleep 2; ask layout "Layout: is the picture now smaller (fit) with a blurred border around it? (on a 16:9 display it may look the same - then s)"
spc layout reset
spc audio on; spc volume 60; sleep 2; ask sound "Sound: do you hear a steady beep tone from the video?"
spc audio off; sleep 1; ask mute "Sound off: did the tone stop?"
spc next; sleep 3; result next INFO "$(shown)"

step "Pausing for full-screen apps"
spc settings set pause_on_fullscreen on
pause_for "Open any app (e.g. Safari) and make it full screen (green button), wait 3 s, come back here"
sleep 1
if grep -qi "pausing" "$SCREENPLUS_DATA_DIR"/logs/*.log 2>/dev/null; then result fullscreen.log INFO "a pause is in the log"
else result fullscreen.log INFO "no pause line in the log"; fi
ask fullscreen "Leave full screen. Is the wallpaper moving again?"

if [ "$NDISP" -gt 1 ]; then
    step "Several displays"
    spc mode span; sleep 4; ask span "Span: does ONE video stretch across all displays (instead of a copy on each)?"
    spc mode duplicate; sleep 4; ask duplicate "Duplicate: is the same video on every display?"
    spc mode independent
else result displays.multi SKIP "one display"; fi

# ------------------------------------------------------------------ the window
step "The Screen+ window"
pkill -f "$PBIN/screenplus-bare-ui" 2>/dev/null
spc show; sleep 5
if pgrep -f "$PBIN/screenplus-bare-ui" >/dev/null; then
    watch_proc "$PBIN/screenplus-bare-ui" 15 2500 window; result window.perf INFO "$WATCH"
    ask window "Did the Screen+ window open, showing the test library (a few wallpapers), and does it look right?"
    ask window.use "Click through Library, Customise, Store and Settings. Does everything respond without freezing?"
    ask window.drag "Can you move the window by dragging its top area, and resize it from a corner?"
else result window FAIL "screenplus-bare-ui didn't start"; fi
pkill -f "$PBIN/screenplus-bare-ui" 2>/dev/null; sleep 1

for g in blur glass; do        # the see-through window (off by default: glass crashed on 2026-11-27)
    step "Window with SP_MAC_GLASS=$g (experimental; it is stopped if memory runs away)"
    SP_MAC_GLASS=$g "$BIN/screenplus-bare-ui" > "$OUT/window-$g.txt" 2>&1 &
    sleep 3
    if watch_proc "$PBIN/screenplus-bare-ui" 20 2500 "glass-$g"; then
        result "window.$g.perf" PASS "$WATCH"
        ask "window.$g" "Does the window show a frosted / glass background with your desktop blurred behind it (no black box)?"
    else result "window.$g.perf" FAIL "$WATCH"; fi
    pkill -f "$PBIN/screenplus-bare-ui" 2>/dev/null; sleep 1
done

# ------------------------------------------------------------------ Store, start at login, stop
step "Store and start at login"
if spc store; then result store PASS "$("$SP" store 2>&1 | head -2 | tr '\n' ' ' | cut -c1-100)"; else result store FAIL "see cli.txt"; fi
WAS=$("$SP" startup 2>&1)
if spc startup on && [ -f "$HOME/Library/LaunchAgents/org.screenplus.agent.plist" ]; then result startup.on PASS
else result startup.on FAIL "no LaunchAgent plist"; fi
case "$WAS" in *on*|*On*|*enabled*) ;; *) spc startup off ;; esac
cp "$HOME/Library/LaunchAgents/org.screenplus.agent.plist" "$OUT/" 2>/dev/null

step "Stopping"
spc stop; sleep 3
if pgrep -f "$PBIN/screenplus" >/dev/null; then result stop FAIL "processes still running"; pkill -f "$PBIN/screenplus"
else result stop PASS; fi
ask stop.desktop "Is your normal macOS wallpaper back?"

pause_for "Last one: anything else odd you noticed? Type it after pressing Enter"
printf 'Notes: ' > /dev/tty; read -r NOTES < /dev/tty
[ -n "$NOTES" ] && result notes INFO "$NOTES"

# ------------------------------------------------------------------ the report
cp -R "$SCREENPLUS_DATA_DIR/logs" "$OUT/logs" 2>/dev/null
cp "$SCREENPLUS_DATA_DIR/config.ini" "$OUT/" 2>/dev/null
find "$HOME/Library/Logs/DiagnosticReports" -iname "*screenplus*" -mtime -1 -exec cp {} "$OUT/" \; 2>/dev/null
rm -rf "$OUT/data" "$OUT/tmp"
P=$(grep -c $'\tPASS\t' "$RES"); F=$(grep -c $'\tFAIL\t' "$RES"); S=$(grep -c $'\tSKIP\t' "$RES")
{
    echo "Screen+ macOS test $STAMP: $P passed, $F failed, $S skipped"
    echo "macOS $OS, $CHIP, $NDISP display(s), Screen+ $("$SP" version 2>&1 | head -1)"
    grep -v $'\tPASS\t' "$RES" | awk -F'\t' '{printf "- %s %s: %s\n", $2, $1, $3}'
} > "$OUT/summary.txt"
# The Desktop first; Terminal may not be allowed to write there (Privacy & Security), so then home, then /tmp
ZIP=""
for d in "$HOME/Desktop" "$HOME" /tmp; do
    z="$d/screenplus-test-$STAMP.zip"
    (cd "$(dirname "$OUT")" && zip -qr "$z" "$(basename "$OUT")") 2>>"$LOG" && [ -s "$z" ] && { ZIP=$z; break; }
done
pbcopy < "$OUT/summary.txt" 2>/dev/null

step "Done"
cat "$OUT/summary.txt"
echo
if [ -n "$ZIP" ]; then
    say "${B}Please send this file back:${N} $ZIP"
    open -R "$ZIP" 2>/dev/null
else
    say "${R}Couldn't make the zip.${N} Please send this folder instead: $OUT"
    open "$OUT" 2>/dev/null
fi
say "(The summary above is also on your clipboard, ready to paste into a message.)"
unset SCREENPLUS_DATA_DIR; export TMPDIR="$ORIG_TMPDIR"
if [ $REAL_RUNNING = 1 ]; then
    printf 'Start your own Screen+ again? [y/n] ' > /dev/tty; read -r a < /dev/tty
    case "$a" in y|Y) open "$APP" ;; esac
fi
