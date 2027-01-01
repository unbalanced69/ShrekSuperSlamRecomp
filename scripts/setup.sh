#!/usr/bin/env bash
# One command from your own disc image to a built launcher:
#
#   scripts/setup.sh "/path/to/DreamWorks Shrek - SuperSlam (USA).iso"
#
# 1. fetches BozoEngine (the ps2recomp submodule) if the clone skipped it; SHREK_ENGINE_DIR=<tree> uses another one;
# 2. resolves the image (.cue/.bin/.iso/.chd) to its data track as disc/ (a 2048-byte .iso is read in place; a .chd is
#    unpacked, scripts/extract.sh) and extracts SLUS_211.97 and the IOP
#    modules into disc/, checking their SHA-1s against the known release (SHREK_SKIP_VERIFY=1: another revision);
# 3. builds the recompiler, recompiles SLUS_211.97 into build/generated and builds the launcher build/shrek-recomp,
#    with JOBS parallel jobs (default: one per 4 GB of RAM; the generated C++ is large);
# 4. records the image's path (disc/disc.txt); the launcher reads that image at run time.
# Nothing it writes is tracked by git: disc/ and build/ are ignored, and scripts/hooks refuses game data.
# SHREK_OUT_DIR=<folder>: disc/ and build/ go there instead of beside this script (RecompLauncher's setup step).
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
# Git Bash on Windows: C:/... paths, not /c/...: Git Bash leaves a path alone when it passes it to Python or CMake if a
# folder in it starts with "~" (C:\Games\~Shrek), and they then find nothing.
if command -v cygpath >/dev/null 2>&1; then root=$(cygpath -m "$root"); fi
cd "$root"
[ $# -eq 1 ] || { echo "usage: scripts/setup.sh <your disc image: .iso, .cue, .bin or .chd>" >&2; exit 2; }
image=$1
case "$image" in /*) command -v cygpath >/dev/null 2>&1 && image=$(cygpath -m "$image") ;; esac
out=${SHREK_OUT_DIR:-$root}
case "$out" in /*) command -v cygpath >/dev/null 2>&1 && out=$(cygpath -m "$out") ;; esac

git config core.hooksPath scripts/hooks 2>/dev/null || true

engine=${SHREK_ENGINE_DIR:-$root/ps2recomp}
if [ ! -f "$engine/CMakeLists.txt" ]; then
  [ -z "${SHREK_ENGINE_DIR:-}" ] || { echo "setup: no BozoEngine at SHREK_ENGINE_DIR=$engine" >&2; exit 1; }
  echo "setup: fetching BozoEngine (git submodule update --init)"
  git submodule update --init --recursive
fi

# The first Python 3 that runs (on Windows "python3" may be the Microsoft Store's stub, which does not).
python=
for p in ${SHREK_PYTHON:-} python3 python py; do
  if command -v "$p" >/dev/null 2>&1 && "$p" -c 'import sys; sys.exit(sys.version_info < (3, 8))' >/dev/null 2>&1; then
    python=$p; break
  fi
done
[ -n "$python" ] || { echo "setup: Python 3.8+ is needed (or set SHREK_PYTHON)" >&2; exit 1; }
[ "${SHREK_DISC_READY:-}" = 1 ] || bash scripts/extract.sh "$python" "$image" "$out" # 1: already extracted there

# shellcheck source=toolchain.sh
. scripts/toolchain.sh

if [ -z "${JOBS:-}" ]; then
  if [ -r /proc/meminfo ]; then
    kb=$(awk '/MemTotal/ {print $2}' /proc/meminfo)
  else
    kb=$(( $(powershell.exe -NoProfile -Command "(Get-CimInstance Win32_ComputerSystem).TotalPhysicalMemory" | tr -d '\r') / 1024 ))
  fi
  JOBS=$(( kb / 1024 / 1024 / 4 ))
  [ "$JOBS" -ge 1 ] || JOBS=1
fi
echo "setup: building with $SHREK_CXX, $JOBS jobs"

# The window (SHREK_APP=0: headless only). Its SDL3 is C: the C compiler beside the C++ one (clang++ -> clang, g++ -> gcc).
app=${SHREK_APP:-1}
case "$SHREK_CXX" in
  *clang++*) cc=${SHREK_CXX%clang++*}clang${SHREK_CXX##*clang++} ;;
  *g++*) cc=${SHREK_CXX%g++*}gcc${SHREK_CXX##*g++} ;;
  *) cc= ;;
esac
cmake -S . -B "$out/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER="$SHREK_CXX" ${cc:+-DCMAKE_C_COMPILER="$cc"} \
  -DSHREK_FFMPEG_ROOT="${SHREK_FFMPEG_ROOT:-$root/../../tools/ffmpeg}" -DSHREK_APP="$([ "$app" = 0 ] && echo OFF || echo ON)" -DSHREK_ENGINE_DIR="$engine" ${SHREK_OUT_DIR:+-DSHREK_DISC_DIR="$out/disc"}
cmake --build "$out/build" --target shrek-recomp -j "$JOBS"
echo "setup: done. Run: ./shrek.sh   (no window: ./shrek.sh --headless --frames 600)"
