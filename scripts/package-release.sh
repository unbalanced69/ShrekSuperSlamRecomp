#!/usr/bin/env bash
# The release zip: the port's and BozoEngine's committed sources (no game data: the player's own disc builds the game,
# RecompLauncher through recomplauncher.json's setup step, or scripts/setup.sh by hand), with recomplauncher.json and
# ShrekSuperSlam.cmd at its top.
#
#   scripts/package-release.sh v0.1.0      ->  build-dist/ShrekSuperSlam-Recomp-v0.1.0-Windows-x64.zip
#
# Packs HEAD and the submodule commit it pins: commit first. Only tracked files go in, so the pre-commit hook's check
# against game data covers the zip too.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"
[ $# -eq 1 ] || { echo "usage: scripts/package-release.sh <version, e.g. v0.1.0>" >&2; exit 2; }
version=$1
[ -f recomplauncher.json ] && git ls-files --error-unmatch recomplauncher.json ShrekSuperSlam.cmd >/dev/null 2>&1 ||
  { echo "package-release: commit recomplauncher.json and ShrekSuperSlam.cmd first" >&2; exit 1; }
[ -z "$(git status --porcelain --untracked-files=no)" ] || echo "package-release: note: uncommitted changes are left out" >&2

out=build-dist
mkdir -p "$out"
zip="$out/ShrekSuperSlam-Recomp-$version-Windows-x64.zip"
git archive --format=tar -o "$out/game.tar" HEAD
git -C ps2recomp archive --format=tar --prefix=ps2recomp/ -o "$root/$out/engine.tar" "$(git rev-parse HEAD:ps2recomp)"

python=$(command -v python3 || command -v python)
"$python" -I - "$zip" "$out/game.tar" "$out/engine.tar" <<'EOF'
import sys, tarfile, zipfile
zip_path, tars = sys.argv[1], sys.argv[2:]
with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED) as z:
    for t in tars:
        with tarfile.open(t) as tar:
            for m in tar.getmembers():
                if m.isfile():
                    info = zipfile.ZipInfo(m.name, date_time=(1980, 1, 1, 0, 0, 0))
                    info.external_attr = (m.mode & 0o777) << 16
                    info.compress_type = zipfile.ZIP_DEFLATED
                    z.writestr(info, tar.extractfile(m).read())
EOF
rm -f "$out/game.tar" "$out/engine.tar"
echo "package-release: $zip"
