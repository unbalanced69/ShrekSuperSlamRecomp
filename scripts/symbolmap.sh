#!/usr/bin/env bash
# Remakes port/symbols.txt, the symbol map of the stripped SLUS_211.97 (BozoEngine docs/specs/symbol-map.md), from a
# reference executable that keeps its symbols and the names a person checked (port/symbols_reviewed.txt).
#
#   scripts/symbolmap.sh <reference.elf>...      (e.g. Kung Fu Fighting's SLUS_200.00, from your own disc)
#
# The map holds names and addresses only. The players' builds use the committed map; only maintainers run this.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
[ $# -ge 1 ] || { echo "usage: scripts/symbolmap.sh <reference elf>..." >&2; exit 2; }
engine=${SHREK_ENGINE_DIR:-$root/ps2recomp}
python=${SHREK_PYTHON:-python}
tool="$engine/tools/symbolmap/bozo_symbolmap.py"
mkdir -p "$root/work/symmap"
"$python" -I "$tool" engine-names "$engine" "$root/work/symmap/want.txt"
refs=(); for r in "$@"; do refs+=(--ref "$r"); done
"$python" -I "$tool" match "$root/disc/SLUS_211.97" "${refs[@]}" --out "$root/work/symmap/map.txt" \
  --report "$root/work/symmap/report.txt" --want "$root/work/symmap/want.txt" --reviewed "$root/port/symbols_reviewed.txt"
{
  echo "# Symbol map of SLUS_211.97 (Shrek SuperSlam USA): SDK function names for the stripped executable."
  echo "# Made by scripts/symbolmap.sh (bozo_symbolmap.py match) with port/symbols_reviewed.txt. Names and addresses only."
  grep -v '^#' "$root/work/symmap/map.txt"
} > "$root/port/symbols.txt"
grep -m1 '^identified' "$root/work/symmap/report.txt" || true
