#!/usr/bin/env bash
# The player's disc image to <out>/disc, for scripts/setup.sh and scripts/recomplauncher-prepare.sh:
#
#   scripts/extract.sh <python> <image: .iso, .cue, .bin or .chd> <out>
#
# A .chd is first unpacked to <out>/disc/game.iso (its full size) with scripts/chd2iso, built into <out>/build-chd; then,
# as for any other image, scripts/disc.py takes the files the port needs and checks them.
# Exit 1: the image is not one the port can use (the last line says why); 3: the .chd reader could not be built.
set -uo pipefail
cd "$(dirname "$0")/.." || exit 3
python=$1 image=$2 out=$3

case "$image" in
  *.[cC][hH][dD]) ;;
  *) "$python" -I scripts/disc.py "$image" "$out/disc"; exit $? ;;
esac

[ -f "$image" ] || { echo "disc.py: no such file: $image" >&2; exit 1; }
# shellcheck source=toolchain.sh
. scripts/toolchain.sh || exit 3
case "$SHREK_CXX" in # the C compiler beside the C++ one (as in setup.sh)
  *clang++*) cc=${SHREK_CXX%clang++*}clang${SHREK_CXX##*clang++} ;;
  *g++*) cc=${SHREK_CXX%g++*}gcc${SHREK_CXX##*g++} ;;
  *) cc= ;;
esac
echo "extract: building the .chd reader"
cmake -S scripts/chd2iso -B "$out/build-chd" -G Ninja -DCMAKE_BUILD_TYPE=Release ${cc:+-DCMAKE_C_COMPILER="$cc"} &&
  cmake --build "$out/build-chd" --target chd2iso -j 2 || { echo "extract: the .chd reader could not be built" >&2; exit 3; }
tool="$out/build-chd/chd2iso"
[ -f "$tool.exe" ] && tool="$tool.exe"

mkdir -p "$out/disc"
iso="$out/disc/game.iso"
echo "extract: unpacking the .chd to $iso"
"$tool" "$image" "$iso.part" || { rm -f "$iso.part"; exit 1; }
# The record of the disc before this one says nothing about the image now taking its place.
rm -f "$out/disc/disc.txt"
mv -f "$iso.part" "$iso" || exit 1
"$python" -I scripts/disc.py --source "$image" "$iso" "$out/disc" || { rm -f "$iso"; exit 1; } # not this game's disc
