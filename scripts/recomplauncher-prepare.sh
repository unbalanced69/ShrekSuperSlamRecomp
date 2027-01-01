#!/usr/bin/env bash
# RecompLauncher's setup step (recomplauncher.json "prepare", run by ShrekSuperSlam.cmd --prepare): builds the game from
# the player's disc into RECOMPLAUNCHER_DATA with scripts/setup.sh, with no window and no questions.
#
#   scripts/recomplauncher-prepare.sh --game=<disc image> --ffmpeg=<FFmpeg dev folder>
#
# Prints "progress <0..1> <text>" lines for the launcher, "wrong-input <id> <reason>" when a file the player picked is not
# the right one, and the reason last when it fails. When the build in RECOMPLAUNCHER_DATA was made from these sources and
# this copy, it prints "progress 1 Already built" and exits at once (the launcher runs this step after every update).
# Writes only into RECOMPLAUNCHER_DATA: disc/ (the files taken from the disc), build/ (the game), build.stamp.
set -uo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
# Git Bash on Windows: C:/... paths, not /c/...: Git Bash leaves a path alone when it passes it to Python or CMake if a
# folder in it starts with "~" (C:\Games\~Shrek), and they then find nothing.
if command -v cygpath >/dev/null 2>&1; then root=$(cygpath -m "$root"); fi
cd "$root"

game= ffmpeg=${SHREK_FFMPEG_ROOT:-}
for a in "$@"; do
  case "$a" in
    --game=*) game=${a#--game=} ;;
    --ffmpeg=*) ffmpeg=${a#--ffmpeg=} ;;
    --prepare) ;; # ShrekSuperSlam.cmd passes its own switch on
    *) echo "recomplauncher-prepare: unknown argument $a" >&2; exit 2 ;;
  esac
done
data=${RECOMPLAUNCHER_DATA:-}
[ -n "$data" ] || { echo "RECOMPLAUNCHER_DATA is not set: this step is run by RecompLauncher. To build by hand: scripts/setup.sh <disc image>"; exit 2; }
case "$data" in [A-Za-z]:\\*|[A-Za-z]:/*) data=$(cygpath -m "$data") ;; esac
[ -n "$game" ] || { echo "wrong-input game No disc image was given. Choose your Shrek SuperSlam disc image."; exit 1; }
[ -f "$game" ] || { echo "wrong-input game That file can't be read: $game"; exit 1; }
mkdir -p "$data"
stamp="$data/build.stamp"

python=
for p in ${SHREK_PYTHON:-} python3 python py; do
  if command -v "$p" >/dev/null 2>&1 && "$p" -c 'import sys; sys.exit(sys.version_info < (3, 8))' >/dev/null 2>&1; then
    python=$p; break
  fi
done
[ -n "$python" ] || { echo "Missing: Python 3.8 or newer (python.org). Install it, then press Set Up again."; exit 1; }

# What this build is made from: the port's and the engine's sources, and the copy (its path, size and time).
want=$("$python" -I - "$root" "$game" <<'EOF'
import hashlib, os, pathlib, sys
root, game = pathlib.Path(sys.argv[1]), sys.argv[2]
h = hashlib.sha1()
kinds = {".cpp", ".h", ".c", ".inc", ".txt", ".py", ".cmake", ".sh", ".hpp"}
for top in ("CMakeLists.txt", "src", "port", "scripts", "ps2recomp/CMakeLists.txt", "ps2recomp/runtime", "ps2recomp/include",
            "ps2recomp/recompiler", "ps2recomp/tools", "ps2recomp/cmake"):
    p = root / top
    files = [p] if p.is_file() else sorted(q for q in p.rglob("*") if q.is_file() and q.suffix in kinds) if p.is_dir() else []
    for f in files:
        h.update(f.relative_to(root).as_posix().encode() + b"\0" + f.read_bytes())
st = os.stat(game)
h.update(("%s\0%d\0%d" % (os.path.abspath(game), st.st_size, int(st.st_mtime))).encode())
print(h.hexdigest())
EOF
)
[ -n "$want" ] || { echo "Couldn't read the game's sources in $root."; exit 1; }
if [ -f "$stamp" ] && [ "$(cat "$stamp")" = "$want" ] && [ -f "$data/build/shrek-recomp.exe" ]; then
  echo "progress 1 Already built"
  exit 0
fi
rm -f "$stamp" # written again only once this build has finished

# FFmpeg's development files (the movies): the folder with include/ lib/ bin/, or the folder its zip unpacked into.
if [ -n "$ffmpeg" ] && [ ! -f "$ffmpeg/include/libavcodec/avcodec.h" ]; then
  for d in "$ffmpeg"/*/; do [ -f "$d/include/libavcodec/avcodec.h" ] && { ffmpeg=${d%/}; break; }; done
fi
if [ -z "$ffmpeg" ] || [ ! -f "$ffmpeg/include/libavcodec/avcodec.h" ] || [ ! -d "$ffmpeg/bin" ]; then
  echo "wrong-input ffmpeg That isn't an FFmpeg shared build: it needs include, lib and bin folders (an ffmpeg-...-win64-lgpl-shared download)."
  exit 1
fi

echo "progress 0.02 Reading your disc"
discdir="$data/disc"
case "$game" in *.[cC][hH][dD]) echo "progress 0.03 Unpacking your .chd (this takes a minute)" ;; esac
bash scripts/extract.sh "$python" "$game" "$data" > "$data/disc.log" 2>&1
status=$?
if [ "$status" -ne 0 ]; then
  cat "$data/disc.log"
  if [ "$status" -eq 3 ]; then # the .chd reader: the PC's tools or its connection, not the disc
    echo "The .chd reader couldn't be built. It needs Visual Studio's \"C++ Clang tools for Windows\" and, the first time, an"
    echo "internet connection. Check those, then press Set Up again (or choose the disc as an .iso)."
    exit 1
  fi
  why=$(tail -n 1 "$data/disc.log")
  case "$why" in "disc.py: "* | "chd2iso: "*) why="${why#*: }." ;; *) why="That file isn't a disc image this port can read." ;; esac
  echo "wrong-input game $why This port needs Shrek SuperSlam (USA, SLUS-21197)."
  exit 1
fi
cat "$data/disc.log"

echo "progress 0.05 Finding the C++ compiler"
# setup.sh builds (the disc is extracted already); its compile lines become progress lines.
SHREK_DISC_READY=1 SHREK_OUT_DIR="$data" SHREK_FFMPEG_ROOT="$ffmpeg" bash scripts/setup.sh "$game" 2>&1 | while IFS= read -r line; do
  printf '%s\n' "$line"
  case "$line" in
    \[*/*\]*)
      n=${line#[}; n=${n%%/*}; m=${line#*/}; m=${m%%]*}
      # Only the game's own build (hundreds of steps), not the small ones while configuring.
      case "$n$m" in *[!0-9]*|'') ;; *) [ "$m" -ge 50 ] && awk -v n="$n" -v m="$m" 'BEGIN { printf "progress %.3f Building the game (%d of %d)\n", 0.1 + 0.89 * n / m, n, m }' ;; esac ;;
    "-- Configuring done"*) echo "progress 0.1 Building the game" ;;
  esac
done
status=${PIPESTATUS[0]}
if [ "$status" -ne 0 ] || [ ! -f "$data/build/shrek-recomp.exe" ]; then
  echo "The build stopped (code $status). It needs Visual Studio 2022 or its Build Tools, with the \"C++ Clang tools for"
  echo "Windows\" component, Git for Windows and Python 3.8+. Install what the lines above say is missing, then press Set Up again."
  exit 1
fi
printf '%s\n' "$want" > "$stamp"
echo "progress 1 Built"
