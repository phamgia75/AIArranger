#!/usr/bin/env bash
# Phase 1 L1 harness. Needs the repo built first (cmake -G Ninja -B <build> && ninja -C <build>); pass that dir.
# Research-only: compiles against the built static libraries, changes nothing in src/.
set -euo pipefail
BUILD=${1:?usage: run.sh <cmake build dir> [asan]}
HERE=$(cd "$(dirname "$0")" && pwd); REPO=$(cd "$HERE/../../.." && pwd)
mkdir -p "$HERE/out"
python3 "$HERE/make_fixtures.py" >&2
FLAGS="-O2"; [ "${2:-}" = asan ] && FLAGS="-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined"
g++ -std=c++20 $FLAGS -I "$REPO/src" -I "$HERE" "$HERE/harness.cpp" "$HERE/stg_decode.cpp" "$HERE/track_params.cpp" "$HERE/strict_preflight.cpp" \
  -Wl,--start-group $(find "$BUILD" -name '*.a' | tr '\n' ' ') -Wl,--end-group -o "$HERE/out/harness"
g++ -std=c++20 $FLAGS -I "$REPO/src" -I "$HERE" "$HERE/stg_roundtrip.cpp" "$HERE/stg_decode.cpp" "$HERE/track_params.cpp" "$HERE/strict_preflight.cpp" \
  -Wl,--start-group $(find "$BUILD" -name '*.a' | tr '\n' ' ') -Wl,--end-group -o "$HERE/out/stg_roundtrip"
g++ -std=c++20 $FLAGS -I "$REPO/src" -I "$HERE" "$HERE/track_params_test.cpp" "$HERE/stg_decode.cpp" "$HERE/track_params.cpp" \
  -Wl,--start-group $(find "$BUILD" -name '*.a' | tr '\n' ' ') -Wl,--end-group -o "$HERE/out/track_params_test"
cd "$HERE" && ./out/harness fixtures
python3 "$HERE/p3_to_stg.py" "$HERE/out/stg_roundtrip" "$HERE/out/p3" > /dev/null && echo "p3 mapping: all pass" >&2
