#!/usr/bin/env python3
"""build_id.h: one hash over everything the game is made from (its sources, the engine's, the port's lists, the game's
executable), the same on two PCs that built the same files. Online play (src/netplay.cpp) compares it: two games that
differ could not stay in step.

    buildid.py OUT_HEADER GAME_ELF FOLDER..."""
import hashlib
import pathlib
import sys

KINDS = {".cpp", ".h", ".c", ".inc", ".txt", ".py", ".cmake"}


def main():
    out, elf, folders = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]), sys.argv[3:]
    total = hashlib.sha1(elf.read_bytes())
    for folder in folders:
        root = pathlib.Path(folder)
        files = [(p.relative_to(root).as_posix(), p) for p in root.rglob("*") if p.suffix in KINDS and p.is_file()]
        for name, path in sorted(files):
            # Line ends differ between checkouts; nothing else may.
            total.update(name.encode() + b"\0" + path.read_bytes().replace(b"\r\n", b"\n") + b"\0")
    text = f'#pragma once\n#define SHREK_BUILD_ID "{total.hexdigest()}"\n'
    if not out.exists() or out.read_text() != text:  # written only when it changes: nothing is compiled again for it
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(text)


main()
