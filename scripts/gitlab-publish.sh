#!/bin/sh
# Runs inside the GitLab CI release job (see .gitlab-ci.yml) with every build job's release/ folder: adds
# SHA256SUMS.txt, puts the files in the package registry and makes one release that links to them.
# VERSION comes from the version job.
#
# Download links point at the GitHub release of the same version (.github/workflows/release.yml) when it has every
# file, so GitHub's download counter (the README badge) counts GitLab downloads too; GitLab has no counter. It is all
# or nothing, so a release never mixes the two builds and SHA256SUMS.txt always matches the files it sits beside.
# The package registry copy is uploaded either way: the app's updater and `samples` fall back to it.
# GITHUB_WAIT: minutes to wait for the GitHub release (default 30; 0 = don't wait).
set -eu

ver=$VERSION
api="$CI_API_V4_URL/projects/$CI_PROJECT_ID"
gh="https://github.com/CoolNinja2009/ScreenPlus/releases/download/v$ver"
(cd release && sha256sum -- * > SHA256SUMS.txt)
for path in release/*; do
    curl -fsS -H "JOB-TOKEN: $CI_JOB_TOKEN" --upload-file "$path" "$api/packages/generic/screenplus/$ver/${path##*/}" > /dev/null
done

# `gh release create` publishes only after every file is uploaded, so a release the API shows is complete. The API
# (60 requests an hour without a token) is asked, not the download URLs: fetching those would count as downloads.
names=
github_files() {
    names=$(curl -fsS --max-time 30 -H 'Accept: application/vnd.github+json' \
        "https://api.github.com/repos/CoolNinja2009/ScreenPlus/releases/tags/v$ver" | grep -o '"name": *"[^"]*"' |
        sed 's/"name": *"\(.*\)"/\1/') || names=
    [ -n "$names" ]
}
waited=0
until github_files; do
    if [ "$waited" -ge "${GITHUB_WAIT:-30}" ]; then break; fi
    echo "Waiting for the GitHub release v$ver ($waited min)"
    sleep 60
    waited=$((waited + 1))
done
base=$gh
for path in release/*; do
    if ! printf '%s\n' "$names" | grep -qxF "${path##*/}"; then
        echo "GitHub release v$ver lacks ${path##*/}: linking the GitLab packages instead"
        base=
        break
    fi
done

links=
for path in release/*; do
    file=${path##*/}
    if [ -n "$base" ]; then url="$base/$file"; type=other
    else url="$api/packages/generic/screenplus/$ver/$file"; type=package; fi
    links="$links${links:+,}{\"name\":\"$file\",\"url\":\"$url\",\"direct_asset_path\":\"/$file\",\"link_type\":\"$type\"}"
done
curl -fsS -H "JOB-TOKEN: $CI_JOB_TOKEN" -H 'Content-Type: application/json' "$api/releases" --data \
    "{\"name\":\"Screen+ $ver\",\"tag_name\":\"v$ver\",\"ref\":\"$CI_COMMIT_SHA\",\"description\":\"Windows and Linux, built from $CI_COMMIT_SHORT_SHA.\",\"assets\":{\"links\":[$links]}}" > /dev/null
echo "Released v$ver (downloads from ${base:+GitHub}${base:-GitLab})"
