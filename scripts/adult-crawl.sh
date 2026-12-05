#!/bin/sh
# The Store adult filter's verdict list, rebuilt every few hours by .github/workflows/adult-crawl.yml (GitHub's machines,
# never a user's): the newest release's Linux build walks the Store (`screenplus --store-crawl`: the latest cards and
# common searches, through the app's own site table), adult-judge.py scores the previews the current list lacks with
# the pinned FP32 model, and writes the merged adult.bin, which the workflow uploads to the adult-list pre-release
# (adult_filter.c LIST_URL). Ubuntu 24.04 (the tarball needs glibc 2.39), with curl and ffmpeg.
#   adult-crawl.sh <screenplus> <old adult.bin or -> <new adult.bin>
set -eu
app=$1 old=$2 dest=$3
MODEL_URL=https://huggingface.co/Cool2009/nsfw-image-detector-onnx/resolve/d15f76a91137a619c6d8578097a748a0759a02bd/model.onnx
MODEL_SHA=8cd4ea30f9b38a89110f855d9adc708b25e039ed19a4445cb734d5335280bed2
ROUNDS=${ADULT_ROUNDS:-8}            # rounds of the latest listing; searches get 3

# the model (kept in the workflow cache between runs)
mkdir -p cache
if ! echo "$MODEL_SHA  cache/model.onnx" | sha256sum -c - > /dev/null 2>&1; then
    curl -fsSL -o cache/model.onnx "$MODEL_URL"
    echo "$MODEL_SHA  cache/model.onnx" | sha256sum -c -
fi
python3 -m venv venv
venv/bin/pip install -q onnxruntime numpy pillow

export SCREENPLUS_DATA_DIR="$PWD/data"
"$app" --store-crawl crawl.tsv "$ROUNDS"
"$app" --store-crawl part.tsv 3 girl anime woman beach bikini sexy hot swimsuit waifu "anime girl" model lingerie \
    cosplay summer pool genshin "blue archive" "azur lane" nikke honkai "league of legends" arknights zenless game &&
    cat part.tsv >> crawl.tsv
venv/bin/python scripts/adult-judge.py crawl.tsv cache/model.onnx "$old" scripts/adult-overrides.txt "$dest"
