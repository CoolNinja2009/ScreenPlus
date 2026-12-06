#!/bin/sh
# Training pictures for the adult filter's student: the Linux build's --store-crawl (run on the home connection, in the
# Arch VM, so the sites don't block it), the latest listing plus adult-crawl.sh's searches plus broad clean ones, every
# preview's first frame saved as data/img/<key>.jpg (ffmpeg: gif/webp/video too). Resumable: a search whose
# data/crawl/<name>.tsv exists is skipped (delete data/crawl/ to crawl again for new cards), keys already saved are skipped.
#   collect.sh <screenplus> [rounds of the latest listing, default 40]
set -u
app=$1
ROUNDS=${2:-40}
SROUNDS=${SEARCH_ROUNDS:-8}
here=$(cd "$(dirname "$0")" && pwd)
D=$here/data
mkdir -p "$D/img" "$D/crawl" "$D/app"
export SCREENPLUS_DATA_DIR="$D/app"            # the app's preview cache stays between runs
touch "$D/meta.tsv"

ingest() {                                      # <tsv>: new keys -> img/<key>.jpg, meta.tsv
    new=0 bad=0
    while IFS="$(printf '\t')" read -r key site path title; do
        [ -n "$key" ] && [ -f "$path" ] || continue
        [ -f "$D/img/$key.jpg" ] && continue
        if ffmpeg -nostdin -loglevel error -y -i "$path" -frames:v 1 -q:v 2 "$D/img/$key.part.jpg" &&
            mv "$D/img/$key.part.jpg" "$D/img/$key.jpg"; then
            printf '%s\t%s\t%s\n' "$key" "$site" "$title" >> "$D/meta.tsv"
            new=$((new + 1))
        else
            rm -f "$D/img/$key.part.jpg"
            bad=$((bad + 1))
        fi
    done < "$1"
    echo "  $(basename "$1"): $new new, $bad unreadable, $(ls "$D/img" | wc -l) total"
}

crawl() {                                       # <name> <rounds> [search]
    out="$D/crawl/$1.tsv"
    if [ ! -f "$out" ]; then
        echo "crawl: $1"
        if [ $# -ge 3 ]; then "$app" --store-crawl "$out.part" "$2" "$3"; else "$app" --store-crawl "$out.part" "$2"; fi &&
            [ -s "$out.part" ] &&                 # nothing at all: the connection dropped; the next run tries again
            mv "$out.part" "$out" || { echo "  failed, next run tries again"; rm -f "$out.part"; return; }
    fi
    ingest "$out"
}

crawl _latest "$ROUNDS"
while IFS= read -r q; do
    [ -n "$q" ] && crawl "$(printf '%s' "$q" | tr ' /' '__')" "$SROUNDS" "$q"
done << 'EOF'
girl
anime
woman
beach
bikini
sexy
hot
swimsuit
waifu
anime girl
model
lingerie
cosplay
summer
pool
genshin
blue archive
azur lane
nikke
honkai
league of legends
arknights
zenless
game
ecchi
nsfw
thighs
idol
dance
landscape
city
space
nature
abstract
car
minimal
ocean
forest
mountain
rain
night
sunset
neon
cyberpunk
fantasy
dragon
cat
dog
flowers
snow
galaxy
sky
clouds
waterfall
underwater
japan
street
pixel art
retro
synthwave
dark
lofi
room
fire
minecraft
anime boy
boudoir
artistic nude
lingerie model
sheer lingerie
wet t-shirt
see through dress
cleavage
sideboob
underboob
sexy cosplay
yoga pants
tight dress
micro bikini
thong bikini
body paint
nude beach
topless
erotic
softcore
implied nude
naked
nude model
nude art
nude photoshoot
bedroom
oil wrestling
wet
EOF
echo "done: $(ls "$D/img" | wc -l) pictures in $D/img"
