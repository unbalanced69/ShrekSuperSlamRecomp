#!/usr/bin/env bash
# Starts Shrek SuperSlam (build/shrek-recomp; headless for now) with the disc prepared by
# scripts/setup.sh. Options: README, "Run".
root=$(cd "$(dirname "$0")" && pwd)
exe="$root/build/shrek-recomp"
[ -x "$exe" ] || exe="$root/build/shrek-recomp.exe"
[ -x "$exe" ] || { echo "shrek.sh: not built yet: scripts/setup.sh <your disc image>" >&2; exit 1; }
export SHREK_DISC_DIR=${SHREK_DISC_DIR:-$root/disc}
exec "$exe" "$@"
