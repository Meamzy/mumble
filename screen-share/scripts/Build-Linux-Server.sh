#!/usr/bin/env bash
# Build the screen-share relay with native Linux dependencies.
set -euo pipefail

if [[ $(uname -s) != Linux || $# -lt 1 || $# -gt 2 ]]; then
    echo 'Usage on Linux: bash screen-share/scripts/Build-Linux-Server.sh LIBDATACHANNEL_SOURCE [BUILD_DIR]' >&2
    exit 2
fi

source_root=$(cd -- "$(dirname -- "$0")/../.." && pwd)
media_source=$(cd -- "$1" && pwd)
build_root="${2:-$source_root/out/server-linux}"
metadata="$source_root/screen-share/preview/version.json"
expected_media=$(python3 -c 'import json, sys; print(json.load(open(sys.argv[1]))["mediaLibraryCommit"])' "$metadata")
build_number=$(python3 -c 'import json, sys; print(json.load(open(sys.argv[1]))["upstreamVersion"].split(".")[-1])' "$metadata")

if [[ $(git -C "$media_source" rev-parse HEAD) != "$expected_media" ]] ||
   ! git -C "$media_source" diff --quiet --ignore-submodules=none HEAD --; then
    echo "Expected clean libdatachannel source at $expected_media" >&2
    exit 1
fi

for tree in "$source_root" "$media_source"; do
    submodules=$(git -C "$tree" submodule status --recursive)
    if grep -q '^[-+U]' <<< "$submodules"; then
        echo "Initialize the pinned submodules in $tree" >&2
        exit 1
    fi
done

cmake -S "$source_root" -B "$build_root" \
    -DCMAKE_BUILD_TYPE=Release "-DBUILD_NUMBER=$build_number" \
    -Dclient=OFF -Dserver=ON -Dstatic=OFF -Dplugins=OFF -Dtests=OFF \
    -Dpackaging=OFF -Dice=OFF -Dzeroconf=OFF -Doverlay=OFF \
    -Dwarnings-as-errors=OFF -DENABLE_WARNINGS_AS_ERRORS=OFF -Dlto=OFF "-DSCREEN_SHARE_MEDIA_SOURCE=$media_source"
cmake --build "$build_root" --target mumble-server --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-2}"
printf 'Built %s/mumble-server\n' "$build_root"
