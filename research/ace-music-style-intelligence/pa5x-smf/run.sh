#!/usr/bin/env bash
# D-1: build the three Pa5X test Styles and run checks K-1..K-5. Needs python3 with mido.
# Compiles the product's unchanged src/exporters/korg/korg_style_smf.cpp; changes nothing in src/.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); REPO=$(cd "$HERE/../../.." && pwd); OUT=${1:-$HERE/out}
PY=${PYTHON:-python3}
mkdir -p "$OUT"
g++ -std=c++20 -O2 -Wall -I "$REPO/src" "$HERE/pa5x_smf_tool.cpp" "$REPO/src/exporters/korg/korg_style_smf.cpp" -o "$OUT/pa5x_smf_tool"
"$PY" -I "$HERE/make_pa5x_smf.py" "$OUT" 4
"$PY" -I "$HERE/check.py" "$OUT/pa5x_smf_tool" "$OUT"
