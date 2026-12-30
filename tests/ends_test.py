#!/usr/bin/env python3
"""Checks how the engine tells of a game that ends by itself and of one that crashes.

ends_test.py ROUNDS LIBRARY ASSETS
"""

import os
import struct
import subprocess
import sys
import tempfile

BASE = 0x08804000
HEADER = 0x54
IMPORTS = [("sceDisplay", 0x984C27E7), ("LoadExecForUser", 0x05572A5F)]  # sceDisplayWaitVblankStart, sceKernelExitGame


def call(address):
    return 0x0C000000 | address >> 2 & 0x03FFFFFF


def waits(crashes):
    """Waits for a few frames, then jumps to address 0 or quits."""
    return lambda wait, leave: [
        0x24100005,  # li s0, 5
        call(wait), 0,
        0x2610FFFF,  # addiu s0, s0, -1
        0x1600FFFC, 0,  # bnez s0, the first call
        *([0x00000008, 0] if crashes else [call(leave), 0]),  # jr zero
    ]


def program(does, imports=IMPORTS):
    """A PSP program of what `does` gives for the addresses of its calls."""
    code = 4 * (len(does(*[0] * len(imports))) + 2)
    stubs = BASE + code
    text = [*does(*(stubs + 8 * i for i in range(len(imports)))), 0x1000FFFF, 0]  # loops there
    image = b"".join(struct.pack("<I", word) for word in text)
    image += struct.pack("<II", 0x03E00008, 0) * len(imports)  # the stubs, which the loader fills
    nids = BASE + len(image)
    image += b"".join(struct.pack("<I", nid) for _, nid in imports)
    names = []
    for name, _ in imports:
        names.append(BASE + len(image))
        image += name.encode().ljust((len(name) + 4) & ~3, b"\0")
    imports = BASE + len(image)
    for i, name in enumerate(names):
        image += struct.pack("<IHHBBHII", name, 0x11, 0x4001, 5, 0, 1, nids + 4 * i, stubs + 8 * i)
    after = BASE + len(image)
    about = len(image)
    image += struct.pack("<HH28sIIIII", 0, 0x101, b"ends", BASE, 0, 0, imports, after)
    head = b"\x7fELF\x01\x01\x01".ljust(16, b"\0") + struct.pack("<HHIIIIIHHHHHH", 2, 8, 1, BASE, 52, 0, 0x10A23001, 52, 32, 1, 40, 0, 0)
    head += struct.pack("<IIIIIIII", 1, HEADER, BASE, HEADER + about, len(image), len(image), 7, 16)
    return (head.ljust(HEADER, b"\0") + image).ljust(0x200, b"\0")  # PPSSPP refuses files smaller than a PSP header


def main():
    rounds, library, assets = map(os.path.abspath, sys.argv[1:4])
    for ending in ("quit", "failed"):
        with tempfile.TemporaryDirectory() as folder:
            game = os.path.join(folder, "game.elf")
            with open(game, "wb") as file:
                file.write(program(waits(crashes=ending == "failed")))
            subprocess.run([rounds, library, assets, folder, "2", game], env={**os.environ, "ROUND_END": ending}, check=True)


if __name__ == "__main__":
    main()
