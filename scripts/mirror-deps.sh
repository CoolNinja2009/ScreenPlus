#!/bin/sh
# Keeps our copy of every pinned third-party download in the GitLab package registry (generic package "deps",
# version 1, file "<first 16 of SHA-256>-<name>"): the app's last fallback when the official host and its mirror
# fail (pinned_url in src/common/webfetch.h). Runs in the release job; files already there are skipped. Each file is
# checked against its SHA-256 before upload. Add a line here whenever a pin changes. The biggest depth models
# (Base/Large) are left out to save registry space: hf-mirror.com covers them.
set -eu

api="$CI_API_V4_URL/projects/$CI_PROJECT_ID/packages/generic/deps/1"
hf=https://huggingface.co/onnx-community
ng=https://api.nuget.org/v3-flatcontainer
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

while read -r sha url; do
    [ -n "$sha" ] || continue
    name="$(printf %.16s "$sha")-${url##*/}"
    if curl -fsI "$api/$name" > /dev/null 2>&1; then continue; fi
    got=
    for u in "$url" "$(printf %s "$url" | sed 's#^https://huggingface.co/#https://hf-mirror.com/#; s#^https://api.nuget.org/v3-flatcontainer/.*/#https://globalcdn.nuget.org/packages/#')"; do
        if curl -fsSL --retry 3 -o "$tmp/f" "$u" && [ "$(sha256sum "$tmp/f" | cut -d' ' -f1)" = "$sha" ]; then got=1; break; fi
    done
    if [ -z "$got" ]; then echo "mirror-deps: could not fetch $url (skipped)"; continue; fi
    curl -fsS -H "JOB-TOKEN: $CI_JOB_TOKEN" --upload-file "$tmp/f" "$api/$name" > /dev/null
    echo "mirror-deps: uploaded $name"
    rm -f "$tmp/f"
done <<EOF
57e9f11b73437bef7a309496135d4c1f96b1a8e9ddba60013fa27bfc1d788681 $ng/microsoft.ml.onnxruntime.directml/1.24.4/microsoft.ml.onnxruntime.directml.1.24.4.nupkg
4b978d5065b85e7004b6c6f60ca494bd978fbe6836cbf0a0b52d82b61ab99638 $ng/microsoft.ml.onnxruntime/1.24.4/microsoft.ml.onnxruntime.1.24.4.nupkg
afb6a5c28f3b6bf1618c6e43f02073ef9dfdc70e937502d51603e57b0a1df10c $hf/depth-anything-v2-small/resolve/main/onnx/model.onnx
396008798244a074297fd88e450433b1357fc687f534939375c804ded86e7b2a $hf/depth-anything-v3-small/resolve/main/onnx/model.onnx
802bb24741e67f5bb2b369fc64d40afe11439cc895d676d658d65cfb75c9860f $hf/depth-anything-v3-small/resolve/main/onnx/model.onnx_data
fea729ab6c5d338bc79ad3d986b073e6faa12c97255eafd78a1f7145326e534e https://huggingface.co/JElvis/upernet-convnext-tiny-ade-onnx/resolve/main/model.onnx
09b757accd747d7e423c1d352b3e8f23e77cc5742d04bae958d4eb8082b76fa4 https://huggingface.co/Heliosoph/realesrgan-onnx/resolve/main/realesr-general-x4v3.onnx
33121d192d706e62f684a06f80918e3f3a8ba52ac3a65213b6951c39c7d9f555 https://github.com/yt-dlp/yt-dlp/releases/download/2026.10.21/yt-dlp.exe
2aeabf0092c3262d6b2609824418f7dd7ed1f1df939f73b2b15645230cac0d77 https://github.com/quickjs-ng/quickjs/releases/download/v0.17.0/qjs-windows-x86_64.exe
cc0ff0eb1dc3f5188ae6300faef32bf5beeba4bdd6e8e445a9184072096b713b https://download.visualstudio.microsoft.com/download/pr/990c720a-46ce-4dc7-87b9-c2eb615d34b9/CC0FF0EB1DC3F5188AE6300FAEF32BF5BEEBA4BDD6E8E445A9184072096B713B/VC_redist.x64.exe
EOF
