#!/usr/bin/env bash
# Phase 1 L1 harness. Needs the repo built first (cmake -G Ninja -B <build> && ninja -C <build>); pass that dir.
# Research-only: compiles against the built static libraries, changes nothing in src/.
set -euo pipefail
BUILD=${1:?usage: run.sh <cmake build dir> [asan]}
HERE=$(cd "$(dirname "$0")" && pwd); REPO=$(cd "$HERE/../../.." && pwd)
mkdir -p "$HERE/out"
python3 "$HERE/make_fixtures.py" >&2
FLAGS="-O2"; [ "${2:-}" = asan ] && FLAGS="-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined"
g++ -std=c++20 $FLAGS -I "$REPO/src" -I "$HERE" "$HERE/harness.cpp" "$HERE/stg_decode.cpp" "$HERE/strict_preflight.cpp" \
  -Wl,--start-group $(find "$BUILD" -name '*.a' | tr '\n' ' ') -Wl,--end-group -o "$HERE/out/harness"
cd "$HERE" && ./out/harness fixtures
