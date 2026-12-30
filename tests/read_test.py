#!/usr/bin/env python3
"""Checks what potoo-reader says about packages, discs, zips and damaged files. Discs need genisoimage or xorrisofs, and pkgs openssl.

read_test.py READER
"""

import json
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile

ROOT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "ppsspp")
ICON = b"\x89PNG\r\n\x1a\nicon"
PICTURE = b"\x89PNG\r\n\x1a\npicture"


def sfo(values):
    keys, data, entries = b"", b"", b""
    for key, value in sorted(values.items()):
        text = value.encode() + b"\0"
        room = (len(text) + 3) & ~3
        entries += struct.pack("<HHIII", len(keys), 0x0204, len(text), room, len(data))
        keys += key.encode() + b"\0"
        data += text.ljust(room, b"\0")
    keys = keys.ljust((len(keys) + 3) & ~3, b"\0")
    start = 20 + len(entries)
    return b"\0PSF" + struct.pack("<IIII", 0x101, start, start + len(keys), len(values)) + entries + keys + data


def pbp(about, program=b"\x7fELF" + bytes(60)):
    parts = [about, ICON, b"", b"", PICTURE, b"", program, b""]
    offsets, at = [], 40
    for part in parts:
        offsets.append(at)
        at += len(part)
    return b"\0PBP" + struct.pack("<I8I", 0x10000, *offsets) + b"".join(parts)


def pkg(title_id, files):
    """files: name -> (whether it is under the PSP key, data)."""
    keys = {True: "07f2c68290b50d2c33818d709b60e62b", False: "2e7b71d7c9c9a14ea3221f188828b8f8"}
    first = bytes(range(16))

    def sealed(psp, at, data):
        counter = (int.from_bytes(first, "big") + at // 16).to_bytes(16, "big").hex()
        return subprocess.run(["openssl", "enc", "-aes-128-ctr", "-K", keys[psp], "-iv", counter], input=data.ljust((len(data) + 15) & ~15, b"\0"),
                              capture_output=True, check=True).stdout

    table, body, at = b"", b"", 32 * len(files)
    for name, (psp, data) in files.items():
        name = name.encode()
        start = at + ((len(name) + 15) & ~15)
        table += struct.pack(">IIQQBBBBI", at, len(name), start, len(data), 0x90 if psp else 0, 0, 0, 3, 0)
        body += sealed(psp, at, name) + sealed(psp, start, data)
        at = start + ((len(data) + 15) & ~15)
    body = sealed(True, 0, table) + body
    about = struct.pack(">III", 2, 4, 7) + struct.pack(">II", 6, len(title_id)) + title_id.encode()
    start = 0x100 + ((len(about) + 15) & ~15)
    header = b"\x7fPKG" + struct.pack(">HHIIIIQQQ", 0x8000, 2, 0x100, 2, 0, len(files), start + len(body), start, len(body))
    header = (header.ljust(0x70, b"\0") + first).ljust(0xe7, b"\0") + b"\x01"
    return header.ljust(0x100, b"\0") + about.ljust(start - 0x100, b"\0") + body


def main():
    reader = os.path.abspath(sys.argv[1])
    maker = shutil.which("genisoimage") or shutil.which("xorrisofs")
    about = sfo({"DISC_ID": "TEST00001", "TITLE": "Kite Lantern", "TITLE_0": "\u51e7", "CATEGORY": "UG", "DISC_VERSION": "1.02"})
    with tempfile.TemporaryDirectory() as folder:
        art = os.path.join(folder, "art")
        os.mkdir(art)

        def write(name, data):
            path = os.path.join(folder, name)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "wb") as file:
                file.write(data)
            return path

        def read(path):
            for name in os.listdir(art):
                os.remove(os.path.join(art, name))
            said = subprocess.run([reader, path, art], capture_output=True, timeout=30)
            assert said.returncode == 0, (path, said)
            return json.loads(said.stdout)

        def is_whole(said, kind):
            assert said == {"kind": kind, "DISC_ID": "TEST00001", "TITLE": "Kite Lantern", "CATEGORY": "UG", "DISC_VERSION": "1.02",
                            "titles": {"0": "\u51e7"}, "icon": True, "picture": True}, said
            assert open(os.path.join(art, "icon.png"), "rb").read() == ICON
            assert open(os.path.join(art, "picture.png"), "rb").read() == PICTURE

        whole = pbp(about)
        is_whole(read(write("EBOOT.PBP", whole)), "package")

        is_whole(read(write("PSP/GAME/TEST00001/EBOOT.PBP", whole)), "package")
        said = subprocess.run([reader, os.path.join(folder, "EBOOT.PBP"), os.path.join(folder, "nowhere")], capture_output=True, timeout=30)
        assert not json.loads(said.stdout)["icon"] and not json.loads(said.stdout)["picture"], said

        images = [whole]
        for name, data in {"SYSDIR/EBOOT.BIN": b"\x7fELF" + bytes(2048), "PARAM.SFO": about, "ICON0.PNG": ICON, "PIC1.PNG": PICTURE}.items():
            write("disc/PSP_GAME/" + name, data)
        write("disc/UMD_DATA.BIN", b"TEST-00001|0123456789ABCDEF|0001|G")
        disc = os.path.join(folder, "game.iso")
        if maker:
            subprocess.run([maker, "-quiet", "-sysid", "PSP GAME", "-iso-level", "4", "-o", disc, os.path.join(folder, "disc")], check=True)
            is_whole(read(disc), "disc")
            images.append(open(disc, "rb").read())

        patch = pbp(sfo({"DISC_ID": "TEST00001", "TITLE": "Kite Lantern", "CATEGORY": "PG", "DISC_VERSION": "1.02", "APP_VER": "01.03"}))
        store = (False, sfo({"TITLE": "Paper Kites", "CATEGORY": "PP", "TITLE_ID": "TEST00001"}))
        update = pkg("TEST00001", {"PARAM.SFO": store, "USRDIR/CONTENT/PBOOT.PBP": (True, patch), "USRDIR/CONTENT/data/new.bin": (True, bytes(range(200)))})
        said = read(write("update.pkg", update))
        assert said["kind"] == "update" and said["DISC_ID"] == "TEST00001" and said["APP_VER"] == "01.03" and said["DISC_VERSION"] == "1.02", said
        out = os.path.join(folder, "out")
        assert subprocess.run([reader, "--unpack", os.path.join(folder, "update.pkg"), out], timeout=30).returncode == 0
        assert open(os.path.join(out, "PBOOT.PBP"), "rb").read() == patch
        assert open(os.path.join(out, "data/new.bin"), "rb").read() == bytes(range(200))
        assert sorted(os.listdir(out)) == ["PBOOT.PBP", "data"]

        addon = pkg("TEST00001", {"PARAM.SFO": store, "USRDIR/CONTENT/kites.edat": (True, b"kites"), "USRDIR/CONTENT/../../out.bin": (True, b"x")})
        said = read(write("addon.pkg", addon))
        assert said["kind"] == "addon" and said["DISC_ID"] == "TEST00001" and said["TITLE"] == "Paper Kites", said
        assert subprocess.run([reader, "--unpack", os.path.join(folder, "addon.pkg"), os.path.join(folder, "more")], timeout=30).returncode == 0
        assert os.listdir(os.path.join(folder, "more")) == ["kites.edat"] and not os.path.exists(os.path.join(folder, "out.bin"))
        for name, bad in {
            "empty.pkg": pkg("TEST00001", {"PARAM.SFO": store}),
            "elsewhere.pkg": pkg("../../../x", {"PARAM.SFO": store, "USRDIR/CONTENT/kites.edat": (True, b"kites")}),
        }.items():
            said, nothing = read(write(name, bad)), os.path.join(folder, "nothing")
            assert said["kind"] == "unknown" and "DISC_ID" not in said, (name, said)
            assert subprocess.run([reader, "--unpack", os.path.join(folder, name), nothing], timeout=30).returncode == 1 and not os.path.exists(nothing), name
        assert subprocess.run([reader, "--unpack", os.path.join(folder, "EBOOT.PBP"), out], timeout=30).returncode == 1
        images += [update, addon]

        packed = pkg("TEST00001", {"PARAM.SFO": store, "USRDIR/CONTENT/EBOOT.PBP": (True, whole), "USRDIR/CONTENT/more.bin": (True, b"more")})
        said = read(write("game.pkg", packed))
        assert said.pop("packed") is True, said
        is_whole(said, "package")
        assert subprocess.run([reader, "--unpack", os.path.join(folder, "game.pkg"), os.path.join(folder, "game")], timeout=30).returncode == 0
        assert open(os.path.join(folder, "game", "EBOOT.PBP"), "rb").read() == whole and sorted(os.listdir(os.path.join(folder, "game"))) == ["EBOOT.PBP", "more.bin"]
        images.append(packed)

        def stick(name, files):
            with zipfile.ZipFile(os.path.join(folder, name), "w", zipfile.ZIP_DEFLATED) as made:
                for path, data in files.items():
                    made.writestr(path, data)
            return os.path.join(folder, name)

        kites = pbp(sfo({"TITLE": "Paper Kites", "CATEGORY": "PP"}))
        added = {"TEST00001/KITES/PARAM.PBP": kites, "TEST00001/KITES/kites.edat": b"kites", "TEST00001/EBOOT.PBP": whole,
                 "TEST00001/../../out.bin": b"x", "TEST00001/.DS_Store": b"x", "__MACOSX/TEST00001/._KITES": b"x", "notes.txt": b"x"}
        said = read(stick("addon.zip", added))
        assert said["kind"] == "addon" and said["DISC_ID"] == "TEST00001" and said["TITLE"] == "Paper Kites", said
        assert subprocess.run([reader, "--unpack", os.path.join(folder, "addon.zip"), os.path.join(folder, "added")], timeout=30).returncode == 0
        assert os.listdir(os.path.join(folder, "added")) == ["KITES"] and open(os.path.join(folder, "added/KITES/kites.edat"), "rb").read() == b"kites"
        assert not os.path.exists(os.path.join(folder, "out.bin"))
        said = read(stick("update.zip", {"PSP/GAME/" + name: data for name, data in added.items()} | {"PSP/GAME/TEST00001/PBOOT.PBP": patch}))
        assert said["kind"] == "update" and said["APP_VER"] == "01.03" and said["TITLE"] == "Kite Lantern", said
        images += [open(os.path.join(folder, name), "rb").read() for name in ("addon.zip", "update.zip")]
        for name, files in {"game.zip": {"TEST00001/EBOOT.PBP": whole}, "two.zip": {"TEST00001/a": b"a", "TEST00002/a": b"a"}, "other.zip": {"a/b": b"b"}}.items():
            said = read(stick(name, files))
            assert said["kind"] == "unknown" and "DISC_ID" not in said, (name, said)
            assert subprocess.run([reader, "--unpack", os.path.join(folder, name), os.path.join(folder, "nothing")], timeout=30).returncode == 1, name

        pairs = json.loads(subprocess.run([reader, "--pairs"], capture_output=True, check=True, timeout=30).stdout)
        assert pairs["ULES01408"] == pairs["NPJH50263"] == "ULUS10511" and len(pairs) > 100, len(pairs)

        for name in ("cube", "blit"):
            said = read(os.path.join(ROOT, "pspautotests", "demos", name + ".pbp"))
            assert said["kind"] == "package" and said["TITLE"], said

        assert read(write("empty.iso", b""))["kind"] == "unknown"
        assert read(write("notes.txt", b"nothing to play"))["kind"] == "unknown"
        assert read(os.path.join(folder, "missing.iso"))["kind"] == "unknown"

        chance = random.Random(1)
        for number in range(1000):
            data = bytearray(chance.choice(images))
            for _ in range(chance.randrange(1, 40)):
                data[chance.randrange(len(data))] = chance.randrange(256)
            read(write("damaged%d" % (number % 2) + chance.choice((".iso", ".pbp", ".cso", ".pkg", ".zip")), bytes(data[:chance.randrange(1, len(data))])))
    print("reader: good" if maker else "reader: good, discs not checked")


if __name__ == "__main__":
    main()
