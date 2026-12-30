#!/usr/bin/env python3
"""Checks that a game finds the player's saves of other games, and that those stay as they are.

others_test.py ROUNDS LIBRARY ASSETS
"""

import os
import subprocess
import sys
import tempfile

from ends_test import call, program

FILES = "IoFileMgrForUser"
IMPORTS = [(FILES, 0x109F50BC), (FILES, 0x6A638D83), (FILES, 0x42EC03AC), (FILES, 0x810C4BC3), (FILES, 0xB29DDF9C), (FILES, 0xE3EB004C), ("LoadExecForUser", 0x05572A5F)]
SAVES = "ms0:/PSP/SAVEDATA"
TEXT, BUFFER = 0x08900000, 0x08910000
READ, WRITE = 1, 0x602  # write, create, truncate
NAME = 0x58  # in a directory entry
V0, A0, A1, A2, S0, S1, S2 = 2, 4, 5, 6, 16, 17, 18


def load(register, value):
    return [0x3C000000 | register << 16 | value >> 16, 0x34000000 | register << 21 | register << 16 | value & 0xFFFF]


def move(to, source):
    return [source << 21 | to << 11 | 0x25]


def string(address, text):
    """Writes a text to memory, a word at a time."""
    data = text.encode() + b"\0"
    data += b"\0" * (-len(data) % 4)
    code = load(A0, address)
    for i in range(0, len(data), 4):
        code += load(A1, int.from_bytes(data[i : i + 4], "little")) + [0xAC000000 | A0 << 21 | A1 << 16 | i]
    return code


def visits(open_, read, write, close, open_folder, read_folder, leave):
    """Copies the older game's save into its own, changes another, and notes which saves it sees."""

    def opened(path, mode, into):
        return string(TEXT, path) + load(A0, TEXT) + load(A1, mode) + load(A2, 0o777) + [call(open_), 0] + move(into, V0)

    def moved(how, file, size):
        return move(A0, file) + load(A1, BUFFER) + size + [call(how), 0]

    def closed(file):
        return move(A0, file) + [call(close), 0]

    code = opened(f"{SAVES}/OLDER0001/DATA.BIN", READ, S0) + moved(read, S0, load(A2, 64)) + move(S1, V0) + closed(S0)
    code += opened(f"{SAVES}/OWN000001/DATA.BIN", WRITE, S0) + moved(write, S0, move(A2, S1)) + closed(S0)
    code += opened(f"{SAVES}/OLDER0002/DATA.BIN", WRITE, S0) + moved(write, S0, move(A2, S1)) + closed(S0)
    code += opened(f"{SAVES}/OWN000001/SEEN.BIN", WRITE, S0)
    code += string(TEXT, SAVES) + load(A0, TEXT) + [call(open_folder), 0] + move(S2, V0)
    entry = moved(read_folder, S2, []) + move(S1, V0)
    kept = move(A0, S0) + load(A1, BUFFER + NAME) + load(A2, 32) + [call(write), 0]
    code += entry + [0x1A200000 | len(kept) + 3, 0] + kept  # blez s1, out
    code += [0x10000000 | -(len(entry) + len(kept) + 3) & 0xFFFF, 0]  # b entry
    return code + closed(S0) + [call(leave), 0]


def write(folder, save, name, text):
    os.makedirs(os.path.join(folder, "PSP/SAVEDATA", save), exist_ok=True)
    with open(os.path.join(folder, "PSP/SAVEDATA", save, name), "w") as file:
        file.write(text)


def tree(folder):
    found = {}
    for place, _, names in os.walk(os.path.join(folder, "PSP/SAVEDATA")):
        for name in names:
            with open(os.path.join(place, name), "rb") as file:
                found[os.path.basename(place), name] = file.read()
    return found


def main():
    rounds, library, assets = map(os.path.abspath, sys.argv[1:4])
    with tempfile.TemporaryDirectory() as folder:
        game, own, others = (os.path.join(folder, name) for name in ("game.elf", "own", "others"))
        with open(game, "wb") as file:
            file.write(program(visits, IMPORTS))
        write(own, "OWN000001", "PARAM.SFO", "own")
        write(own, "BOTH00001", "DATA.BIN", "own")
        write(others, "BOTH00001", "DATA.BIN", "other")
        write(others, "OLDER0001", "DATA.BIN", "the first part's end")
        write(others, "OLDER0002", "DATA.BIN", "before")
        write(others, "OLDER0002", "PARAM.SFO", "sfo")
        before = tree(others)
        subprocess.run([rounds, library, assets, os.path.join(folder, "work"), "1", game], env={**os.environ, "ROUND_END": "quit", "ROUND_MEMORY": own, "ROUND_OTHERS": others}, check=True)
        assert tree(others) == before, "another game's save changed"
        after = tree(own)
        names = after.pop(("OWN000001", "SEEN.BIN"))
        seen = [names[i : i + 32].split(b"\0")[0].decode() for i in range(0, len(names), 32)]
        assert sorted(name for name in seen if not name.startswith(".")) == ["BOTH00001", "OLDER0001", "OLDER0002", "OWN000001"], seen
        assert after == {
            ("OWN000001", "PARAM.SFO"): b"own",
            ("OWN000001", "DATA.BIN"): b"the first part's end",
            ("BOTH00001", "DATA.BIN"): b"own",
            ("OLDER0002", "DATA.BIN"): b"the first part's end",
            ("OLDER0002", "PARAM.SFO"): b"sfo",
        }, after


if __name__ == "__main__":
    main()
