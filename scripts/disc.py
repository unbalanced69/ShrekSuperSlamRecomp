#!/usr/bin/env python3
"""Shrek SuperSlam disc preparation: resolve the player's disc to a 2048-byte ISO, extract the files the port needs,
verify them.

    python scripts/disc.py [--source <file>] <image> <disc dir>

<image> is a .cue (its first data track), a raw .bin (2352-byte sectors) or a 2048-byte .iso. --source: the player's own
file, when <image> was made from it (scripts/extract.sh unpacks a .chd). Writes into <disc dir>:
    game.iso           the data track as 2048-byte sectors (BozoEngine's CD library reads this at run time), only when
                       the image is not one already: a 2048-byte .iso is read where it is (disc.txt's iso= line)
    SLUS_211.97        the boot executable (SYSTEM.CNF's BOOT2)
    modules/*.IRX ...  the IOP modules and the IOP replacement image the game loads
    disc.txt           the source image's path and the files' SHA-1s

Every extracted file's SHA-1 is checked against the known release (Shrek SuperSlam (USA), SLUS-21197). SHREK_SKIP_VERIFY=1
skips the check (another revision of the game: expect the port's addresses not to match).
Nothing here is written outside <disc dir>; nothing it writes may be committed.
"""
import hashlib
import os
import re
import struct
import sys

# The known release: DreamWorks Shrek SuperSlam (USA), SLUS-21197, VER 1.00.
KNOWN_SHA1 = {
    "SLUS_211.97": "565a94a9ab7d1ad1c51380b9e8da79e85b996d04",
}
# The IOP modules and image the game loads (SYSTEM.CNF and the executable's module list), extracted for the native
# IRX path. Their SHA-1s are recorded in disc.txt; KNOWN_SHA1 lists those checked.
MODULES = ["SHREK/" + n for n in ["IOPRP300.IMG", "LIBSD.IRX", "SDRDRV.IRX", "SIO2MAN.IRX", "PADMAN.IRX", "MTAPMAN.IRX",
                                   "MCMAN.IRX", "MCSERV.IRX"]]


# disc.txt is read by the game and by Setup in the PC's own code page.
RECORD_ENCODING = "mbcs" if os.name == "nt" else "utf-8"


def recordable(path):
    try:
        path.encode(RECORD_ENCODING, "strict")
        return True
    except UnicodeEncodeError:
        return False


def die(msg):
    sys.stdout.flush()  # the reason comes last, in a log of both too
    sys.stderr.write("disc.py: " + msg + "\n")
    sys.exit(1)


def parse_cue(path):
    """The .bin and sector mode of the cue's first data track."""
    folder = os.path.dirname(os.path.abspath(path))
    current_file = None
    with open(path, "r", encoding="latin-1") as f:
        for line in f:
            m = re.match(r'\s*FILE\s+"?(.*?)"?\s+\w+\s*$', line)
            if m:
                current_file = os.path.join(folder, m.group(1))
                continue
            m = re.match(r"\s*TRACK\s+\d+\s+(\S+)", line)
            if m and current_file:
                mode = m.group(1).upper()
                if mode == "AUDIO":
                    continue
                return current_file, mode
    die("no data track in " + path)


class Image:
    """2048-byte user data of each sector of a raw (2352) or cooked (2048) image."""

    def __init__(self, path, mode=None):
        self.f = open(path, "rb")
        size = os.path.getsize(path)
        if mode is None:
            mode = "MODE2/2352" if size % 2352 == 0 and size % 2048 != 0 else ("MODE1/2048" if size % 2048 == 0 else "MODE2/2352")
            # A raw image whose size happens to be a multiple of 2048 too: look for the sync pattern.
            self.f.seek(0)
            if self.f.read(12) == b"\x00" + b"\xff" * 10 + b"\x00":
                mode = "MODE2/2352" if self._mode_byte() == 2 else "MODE1/2352"
        self.mode = mode
        if mode.endswith("/2352"):
            self.stride = 2352
            self.offset = 24 if mode.startswith("MODE2") else 16
        elif mode.endswith("/2048"):
            self.stride, self.offset = 2048, 0
        else:
            die("unsupported track mode " + mode)
        self.sectors = size // self.stride
        self.form2 = 0

    def _mode_byte(self):
        self.f.seek(15)
        return self.f.read(1)[0]

    def sector(self, n):
        self.f.seek(n * self.stride)
        raw = self.f.read(self.stride)
        if self.stride == 2352 and self.offset == 24 and raw[18] & 0x20:
            self.form2 += 1  # Mode 2 Form 2 (XA): not file data a PS2 game reads as 2048-byte sectors
        return raw[self.offset:self.offset + 2048]

    def read(self, lba, size):
        out = bytearray()
        for i in range((size + 2047) // 2048):
            out += self.sector(lba + i)
        return bytes(out[:size])


def iso_files(img):
    pvd = img.sector(16)
    if pvd[1:6] != b"CD001":
        die("no ISO 9660 volume in the image")
    files = {}

    def walk(lba, size, prefix):
        data = img.read(lba, size)
        o = 0
        while o < len(data):
            n = data[o]
            if n == 0:
                o = (o // 2048 + 1) * 2048
                continue
            rec = data[o:o + n]
            o += n
            elba, esz = struct.unpack("<I", rec[2:6])[0], struct.unpack("<I", rec[10:14])[0]
            name = rec[33:33 + rec[32]]
            if name in (b"\0", b"\1"):
                continue
            name = name.decode("latin-1").split(";")[0]
            if rec[25] & 2:
                walk(elba, esz, prefix + name + "/")
            else:
                files[prefix + name] = (elba, esz)

    root = pvd[156:190]
    walk(struct.unpack("<I", root[2:6])[0], struct.unpack("<I", root[10:14])[0], "")
    return files


def main():
    sys.stdout.reconfigure(errors="backslashreplace")  # a path may hold letters the console's code page lacks
    args, source = sys.argv[1:], None
    if len(args) == 4 and args[0] == "--source":
        source, args = args[1], args[2:]
    if len(args) != 2:
        die("usage: disc.py [--source <file>] <image .cue|.bin|.iso> <disc dir>")
    src, out = args
    if src.lower().endswith(".chd"):
        die("a .chd is unpacked first: use scripts/setup.sh, or scripts/extract.sh")
    if not os.path.isfile(src):
        die("no such file: " + src)
    for path in (os.path.abspath(src), os.path.abspath(out)):
        if not recordable(path):
            die("the game can't open a path with letters outside this PC's own language: move it to a plain folder such as "
                "C:\\Games: " + ascii(path))
    os.makedirs(os.path.join(out, "modules"), exist_ok=True)
    if src.lower().endswith(".cue"):
        binpath, mode = parse_cue(src)
        img = Image(binpath, mode)
    else:
        img = Image(src)
    print(f"disc: {src} ({img.mode}, {img.sectors} sectors)")

    files = iso_files(img)
    cnf = img.read(*files.get("SYSTEM.CNF", (0, 0))) if "SYSTEM.CNF" in files else b""
    m = re.search(rb"BOOT2\s*=\s*cdrom0:\\?([^;\r\n]+)", cnf)
    if not m:
        die("SYSTEM.CNF has no BOOT2 line: not a PS2 disc?")
    boot = m.group(1).decode().lstrip("\\")
    print("disc: BOOT2 =", boot)

    if img.stride == 2048 and img.offset == 0:
        iso_path = src
        print("disc: already a 2048-byte image: read where it is")
    else:
        iso_path = os.path.join(out, "game.iso")
        tmp = iso_path + ".part"
        with open(tmp, "wb") as w:
            for n in range(img.sectors):
                w.write(img.sector(n))
        os.replace(tmp, iso_path)
        if img.form2:
            print(f"disc: warning: {img.form2} Mode 2 Form 2 sectors (XA); their 2048-byte view is not file data")
        print("disc: wrote", iso_path)

    source = os.path.abspath(source or src)
    record = ([f"source={source}"] if recordable(source) else []) + [f"iso={os.path.abspath(iso_path)}", f"boot={boot}"]
    mismatches = []
    wanted = [(boot, os.path.join(out, boot))] + [(n, os.path.join(out, "modules", n.split("/")[-1])) for n in MODULES]
    for name, dest in wanted:
        if name not in files:
            die(f"{name} is not on the disc")
        data = img.read(*files[name])
        with open(dest, "wb") as w:
            w.write(data)
        sha = hashlib.sha1(data).hexdigest()
        record.append(f"sha1 {name} {sha}")
        known = KNOWN_SHA1.get(name)
        state = "unchecked" if not known else ("ok" if known == sha else "MISMATCH")
        if state == "MISMATCH":
            mismatches.append(name)
        print(f"disc: {name:14s} {len(data):9d} bytes sha1 {sha} {state}")
    if mismatches:
        msg = "SHA-1 mismatch for " + ", ".join(mismatches) + ": not the known release (Shrek SuperSlam USA, SLUS-21197)."
        if os.environ.get("SHREK_SKIP_VERIFY") == "1":
            print("disc: warning: " + msg + " Continuing (SHREK_SKIP_VERIFY=1).")
        else:
            # Nor may an earlier record vouch for the files just extracted.
            if os.path.exists(os.path.join(out, "disc.txt")):
                os.remove(os.path.join(out, "disc.txt"))
            die(msg + " Set SHREK_SKIP_VERIFY=1 to continue with another revision.")
    # Only an accepted disc is recorded: the launcher takes another revision's executable on this record.
    with open(os.path.join(out, "disc.txt"), "w", encoding=RECORD_ENCODING) as w:
        w.write("\n".join(record) + "\n")


if __name__ == "__main__":
    main()
