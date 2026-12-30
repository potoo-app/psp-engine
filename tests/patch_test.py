#!/usr/bin/env python3
"""Checks what the engine makes of a disc and a patch for it, with patches from xdelta3 and PPF files.

patch_test.py ROUNDS LIBRARY ASSETS
"""

import os
import random
import struct
import subprocess
import sys
import tempfile
import zlib

SECTOR = 2048


def discs():
    """A disc of a few windows, and the same with changes, a moved part and more at its end."""
    chance = random.Random(1)
    old = bytearray(chance.randbytes(9 << 20) + b"text for the player " * 60000 + chance.randbytes(6 << 20))
    old += b"\0" * (-len(old) % SECTOR)
    new = bytearray(old)
    for _ in range(300):
        at = chance.randrange(len(new) - 5000)
        new[at : at + 40] = b"translated " + chance.randbytes(29)
    for _ in range(40):
        at = chance.randrange(len(new) - 5000)
        new[at : at + 4000] = (b"%d words of another language " % at * 200)[:4000]
    new[1 << 20 : 2 << 20] = old[7 << 20 : 8 << 20]
    new[3 << 20 : (3 << 20) + 70000] = b"\xAA" * 70000
    return bytes(old), bytes(new + b"\x55" * 3 * SECTOR + chance.randbytes(SECTOR))


def cso(disc):
    packed, places, at = [], [], 24 + 4 * (len(disc) // SECTOR + 1)
    for i in range(0, len(disc), SECTOR):
        squeeze = zlib.compressobj(9, zlib.DEFLATED, -15)
        data = squeeze.compress(disc[i : i + SECTOR]) + squeeze.flush()
        plain = len(data) >= SECTOR
        packed.append(disc[i : i + SECTOR] if plain else data)
        places.append(at | plain << 31)
        at += len(packed[-1])
    places.append(at)
    return struct.pack("<4sIQIBBH", b"CISO", 24, len(disc), SECTOR, 1, 0, 0) + struct.pack(f"<{len(places)}I", *places) + b"".join(packed)


def ppf(version, old, new, note=b"", undo=False, check=True):
    head = b"PPF%d0" % version + bytes([version - 1]) + b"a translation".ljust(50)
    if version == 2:
        head += struct.pack("<I", len(old)) + old[0x9320 : 0x9320 + 1024]
    elif version == 3:
        head += bytes([0, check, undo, 0]) + (old[0x9320 : 0x9320 + 1024] if check else b"")
    changes = []
    padded = old.ljust(len(new), b"\0")
    for at in range(0, len(new), 255):
        if padded[at : at + 255] != new[at : at + 255]:
            data = new[at : at + 255]
            changes.append(struct.pack("<Q" if version == 3 else "<I", at) + bytes([len(data)]) + data + (padded[at : at + 255] if undo else b""))
    if note:
        note = b"@BEGIN_FILE_ID.DIZ" + note + b"@END_FILE_ID.DIZ" + struct.pack("<H" if version == 3 else "<I", len(note))
    return head + b"".join(changes) + note


def main():
    rounds, library, assets = map(os.path.abspath, sys.argv[1:4])
    old, new = discs()
    with tempfile.TemporaryDirectory() as folder:

        def path(name):
            return os.path.join(folder, name)

        def write(name, data):
            with open(path(name), "wb") as file:
                file.write(data)

        def play(disc, patch):
            """What the engine wrote, and why it stopped: it always does, as nothing on the disc is a game."""
            environment = {**os.environ, "ROUND_END": "failed", "ROUND_PATCH": path(patch), "ROUND_PATCHED": path("made/patched.iso")}
            said = subprocess.run([rounds, library, assets, path("work"), "1", path(disc)], env=environment, capture_output=True, text=True)
            text = said.stdout + said.stderr
            if not os.path.exists(path("made/patched.iso")):
                return None, text
            with open(path("made/patched.iso"), "rb") as file:
                return file.read(), text

        write("old.iso", old)
        write("old.cso", cso(old))
        write("new.iso", new)
        write("other.iso", bytes(byte ^ 1 for byte in old))
        patches = []
        for name, options in {"lzma": ["-S", "lzma"], "plain": ["-S", "none"], "best": ["-9", "-S", "lzma"], "small": ["-W", "65536", "-S", "lzma"], "bare": ["-A", "-n", "-S", "none"]}.items():
            subprocess.run(["xdelta3", "-e", "-f", *options, "-s", path("old.iso"), path("new.iso"), path(name)], check=True)
            patches.append(name)
        for name, data in {
            "ppf1": ppf(1, old, new),
            "ppf2": ppf(2, old, new, b"about it"),
            "ppf3": ppf(3, old, new, b"about it"),
            "undo": ppf(3, old, new, undo=True, check=False),
        }.items():
            write(name, data)
            patches.append(name)
        for name in patches:
            for disc in ("old.iso", "old.cso"):
                made, text = play(disc, name)
                assert made == new, (name, disc, len(made or b""), text)
                print("ok", name, disc)

        before = os.stat(path("made/patched.iso")).st_mtime_ns
        play("old.cso", patches[-1])
        assert os.stat(path("made/patched.iso")).st_mtime_ns == before, "a patched disc is made once"

        for name in ("lzma", "ppf2", "ppf3"):
            made, text = play("other.iso", name)
            assert made is None and "is for another disc" in text, (name, text)
        with open(path("lzma"), "rb") as file:
            whole = file.read()
        write("cut", whole[: len(whole) * 2 // 3])
        write("text", b"not a patch at all")
        subprocess.run(["xdelta3", "-e", "-f", "-S", "djw", "-s", path("old.iso"), path("new.iso"), path("djw")], check=True)
        for name in ("cut", "text", "djw"):
            made, text = play("old.iso", name)
            assert made is None and "could not be read" in text, (name, text)
        chance = random.Random(2)
        for i in range(40):
            broken = bytearray(whole)
            for _ in range(3):
                broken[chance.randrange(len(broken) if i % 2 else 400)] = chance.randrange(256)
            write("broken", broken)
            made, text = play("old.iso", "broken")
            assert (made == new or made is None) and "failed: " in text, text
    print("patches ok")


if __name__ == "__main__":
    main()
