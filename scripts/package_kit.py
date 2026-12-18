#!/usr/bin/env python3
"""Package the Windows build kit: dist/ShrekSuperSlam-Recomp-v<VERSION>-Windows-x64.zip.

The kit is this repository and BozoEngine (the ps2recomp submodule), tracked files only
(git ls-files --recurse-submodules), plus the player-facing files from packaging/kit/. It holds NO game
code or data: the player's own disc is recompiled and built on their PC, by Setup.cmd or by
RecompLauncher's setup step (recomplauncher.json, at the top of the zip as RecompLauncher wants).

    python scripts/package_kit.py [--out dist] [--tag v0.1.0]

--tag (or GITHUB_REF_NAME on a tag build) must equal v<VERSION>. Fails if the submodule is not checked
out, or if any file looks like game data. Run by .github/workflows/release.yml; works locally too.
"""
import argparse
import os
import re
import subprocess
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# Paths of THIS repository that must never ship (all ignored by git; a second line of defence after the
# pre-commit hook, against a forced add).
BANNED_ROOT_DIRS = ("disc/", "build", "generated/", "gen/", "work/", "dist/", "ffmpeg/", "recompdata/",
                    ".recomplauncher-tmp/")
# Disc images, PS2 executables and modules, saves, captures and Shrek SuperSlam's own files, anywhere.
BANNED_EXT = re.compile(r"\.(iso|bin|cue|img|mdf|mds|nrg|chd|cso|zso|elf|irx|rom|mcd|mc2|ps2|ppm|wav|raw|clg|ref|"
                        r"sav|state|m2v|dat|dir|hdr|pss)$", re.I)
BANNED_NAMES = re.compile(r"(^|/)((slus|scus|sles|sces|slps|slpm|scps)_[^/]*|[^/]*bios[^/]*|STRIDENT\.BIN|SKU\.INI|"
                          r"SYSTEM\.CNF)$", re.I)
# Engine folders players never need, left out: BozoEngine's test records of other games (hashes, no game data).
SKIP_PREFIX = ("ps2recomp/reference/",)
MAX_FILE = 4 * 1024 * 1024
# Zip entries carry a time with no time zone and unzip treats it as local time: stamped in UTC on the CI
# runner, files land hours in the FUTURE west of UTC and CMake/Ninja re-run configure for ever. A fixed date
# in the past avoids that and makes the zip reproducible. (From the PS1 ports' kits.)
ENTRY_TIME = (2000, 1, 1, 0, 0, 0)

KIT_FILES = {  # source in packaging/kit/ -> path in the zip
    "START_HERE.txt": "START_HERE.txt",
}


def git(*args):
    return subprocess.run(["git", "-C", ROOT, *args], check=True, capture_output=True, text=True).stdout


def add(z, arcname, data, mode=0o644):
    info = zipfile.ZipInfo(arcname, date_time=ENTRY_TIME)
    info.compress_type = zipfile.ZIP_DEFLATED
    info.external_attr = (mode & 0xFFFF) << 16
    z.writestr(info, data, compresslevel=9)


def crlf(data):
    return data.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(ROOT, "dist"))
    ap.add_argument("--tag", default=None)
    a = ap.parse_args()

    version = open(os.path.join(ROOT, "VERSION"), encoding="utf-8").read().strip()
    tag = a.tag
    if tag is None and os.environ.get("GITHUB_REF_TYPE") == "tag":
        tag = os.environ.get("GITHUB_REF_NAME")
    if tag is not None and tag != "v" + version:
        sys.exit(f"package_kit: tag {tag} does not match VERSION {version} (expected v{version})")

    status = git("submodule", "status", "--recursive").splitlines()
    missing = [l for l in status if l.startswith("-")]
    if missing:
        sys.exit("package_kit: submodules not checked out (git submodule update --init):\n  " + "\n  ".join(missing))
    if git("status", "--porcelain", "--untracked-files=no").strip():
        print("package_kit: note: uncommitted changes go in as they are on disk; commit before a release", file=sys.stderr)

    files = [f for f in git("ls-files", "--recurse-submodules", "-z").split("\0") if f and not f.startswith(SKIP_PREFIX)]
    bad = []
    for f in files:
        engine = f.startswith("ps2recomp/")
        if (not engine and f.startswith(BANNED_ROOT_DIRS)) or BANNED_EXT.search(f) or BANNED_NAMES.search(f):
            bad.append(f)
            continue
        p = os.path.join(ROOT, f)
        if os.path.isfile(p):
            size = os.path.getsize(p)
            if size > MAX_FILE:
                bad.append(f"{f} ({size} bytes, over {MAX_FILE})")
            elif open(p, "rb").read(4) == b"\x7fELF":
                bad.append(f"{f} (an ELF executable)")
    if bad:
        sys.exit("package_kit: refusing to ship:\n  " + "\n  ".join(bad))

    rev = {"ShrekSuperSlamRecomp": git("rev-parse", "HEAD").strip()}
    for l in status:
        sha, path = l[1:].split()[:2]
        rev[path] = sha

    name = f"ShrekSuperSlam-Recomp-v{version}-Windows-x64"
    os.makedirs(a.out, exist_ok=True)
    out = os.path.join(a.out, name + ".zip")
    tmp = out + ".part"
    n = 0
    with zipfile.ZipFile(tmp, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for f in files:
            p = os.path.join(ROOT, f)
            if os.path.islink(p) or not os.path.isfile(p):
                continue  # the submodule's gitlink, deleted-but-tracked paths
            data = open(p, "rb").read()
            if f.endswith((".cmd", ".bat")):  # cmd.exe wants CRLF; a CI checkout has LF
                data = crlf(data)
            add(z, f"{name}/{f}", data, os.stat(p).st_mode)
            n += 1
        for src, dst in KIT_FILES.items():
            data = open(os.path.join(ROOT, "packaging", "kit", src), "rb").read().replace(b"@VERSION@", version.encode())
            add(z, f"{name}/{dst}", crlf(data))
        add(z, f"{name}/kit-version.txt",
            crlf((f"Shrek SuperSlam Recomp {version}\n" + "".join(f"{k} {v}\n" for k, v in rev.items())).encode()))
    os.replace(tmp, out)
    print(f"{out}  ({n} files, {os.path.getsize(out) / 1048576:.1f} MB)")


if __name__ == "__main__":
    main()
