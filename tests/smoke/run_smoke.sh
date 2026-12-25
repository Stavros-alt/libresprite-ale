#!/usr/bin/env bash
# smoke suite for the ALE scripting surface (extensions in ~/.config).
# usage: tests/smoke/run_smoke.sh [path-to-libresprite] [repo-root]
set -u

BIN="${1:-build/bin/libresprite}"
BIN="$(cd "$(dirname "$BIN")" && pwd)/$(basename "$BIN")"
ROOT="${2:-$(pwd)}"
HERE="$(cd "$(dirname "$0")" && pwd)"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

python3 - "$TMP" <<'EOF'
import sys
from PIL import Image
d = sys.argv[1]
Image.new("RGBA", (32, 32), (40, 40, 60, 255)).save(d + "/test1.png")
Image.new("RGBA", (32, 32), (0, 0, 0, 0)).save(d + "/blank32.png")
EOF

export SMOKE_PNG="$TMP/test1.png"
export SMOKE_BLANK_PNG="$TMP/blank32.png"
export SMOKE_TMP="$TMP"
export PE_EXT="${PE_EXT:-$HOME/.config/libresprite/extensions/particle-effect-generator}"
export MP_DIR="${MP_DIR:-$HOME/.config/libresprite/extensions/magic-pencil}"

fail=0
run() {
  local name="$1" script="$2" dir="$3"
  local out
  out="$(cd "$dir" && timeout 60 "$BIN" -b "$SMOKE_PNG" --script "$HERE/$script" 2>&1)"
  echo "$out" | grep -E 'SMOKE (PASS|FAIL)' | sed "s/^/[$name] /"
  if ! echo "$out" | grep -q "SMOKE PASS $name\$"; then
    echo "[$name] SMOKE FAIL $name (overall)"
    fail=1
  fi
}

run pe_generation pe_generation.lua "$ROOT"
run pe_all_presets pe_all_presets.lua "$ROOT"
run pe_user_store pe_user_store.lua "$ROOT"
run mp_graffiti mp_graffiti.lua "$MP_DIR/modes"
run mp_modes mp_modes.lua "$MP_DIR/modes"
run dialog_matrix dialog_matrix.lua "$ROOT"

if [ "$fail" -eq 0 ]; then
  echo "ALL SMOKE PASS"
else
  echo "SMOKE FAILURES PRESENT"
  exit 1
fi
