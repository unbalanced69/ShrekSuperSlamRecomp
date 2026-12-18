#!/usr/bin/env bash
# The release zip (the Windows build kit): scripts/package_kit.py, which .github/workflows/release.yml runs when a
# v<VERSION> tag is pushed. Kept for the old command line:
#
#   scripts/package-release.sh v0.1.0      ->  dist/ShrekSuperSlam-Recomp-v0.1.0-Windows-x64.zip
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
# The first Python 3 that runs (on Windows "python3" may be the Microsoft Store's stub, which does not).
python=
for p in ${SHREK_PYTHON:-} python3 python py; do
  if command -v "$p" >/dev/null 2>&1 && "$p" -c 'import sys' >/dev/null 2>&1; then python=$p; break; fi
done
[ -n "$python" ] || { echo "package-release: Python 3 is needed" >&2; exit 1; }
[ $# -le 1 ] || { echo "usage: scripts/package-release.sh [v<VERSION>]" >&2; exit 2; }
exec "$python" -I "$root/scripts/package_kit.py" ${1:+--tag "$1"}
