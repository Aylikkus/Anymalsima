#!/usr/bin/env bash
# Run from the repository root. Keep the archived tree independent of HEAD.
set -euo pipefail
base=fb08e705eb77a304bd26b83462f31be3a093427b
exporter=f7debf8d938a07f89bd6f479260dd7ee4c8626be
instrumentation=3f2faa2b86f351ff3ff237cf3d0c94e8db1f00b7
root="${1:-build/gate-a-final}"
if [[ -e "$root/src" || -e "$root/ref" ]]; then
    echo "Choose a fresh build directory to preserve the frozen reference." >&2
    exit 1
fi
git diff --exit-code "$base" "$exporter" -- src assets CMakeLists.txt
mkdir -p "$root/src"
git archive "$exporter" | tar -x -C "$root/src"
# Overlay only the reviewed instrumentation. Never read generator files
# or exporter helpers from the working tree.
git archive "$instrumentation" tests/CMakeLists.txt tests/integration/feature_export.cpp \
    tests/support/{feature_geometry,feature_owner_stream,feature_detail_stream}.hpp \
    src/game/world/generation/{landforms,terrain_sampler}.hpp \
    src/game/world/generation/{feature_trace.hpp,world_generator.cpp,sphere_generation.cpp} \
    | tar -x -C "$root/src"
for dep in "$PWD"/external/*; do
    if [[ ! -e "$root/src/external/${dep##*/}" ]]; then
        ln -s "$dep" "$root/src/external/"
    fi
done
CC=clang CXX=clang++ cmake -G Ninja -S "$root/src" -B "$root/ref" \
    -DBUILD_TESTING=ON -DDEV_BUILD=ON -DCMAKE_BUILD_TYPE=Release
cmake --build "$root/ref" --parallel 6 --target feature_export
binary="$root/ref/tests/feature_export"
"$binary" --fingerprint 20261212 8 7410927430574889543
"$binary" --fingerprint 20261212 64 9893390332647022210
"$binary" --fingerprint 27 64 13288829316814670676
"$binary" --fingerprint 90 64 8367407738387549307
