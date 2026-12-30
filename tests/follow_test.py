#!/usr/bin/env python3
"""Checks that a running game follows its settings and its cheats.

follow_test.py ROUNDS LIBRARY ASSETS
"""

import json
import os
import re
import subprocess
import sys
import tempfile
import time

from ends_test import BASE, call, program
from read_test import pbp, sfo

ID = "TEST00001"
FLAG = 0x1000  # Past the program, which reads it.
CHEAT = f"_S TEST-00001\n_G Kite Lantern\n_C{{}} Way Out\n_L 0x2{BASE + FLAG - 0x08800000:07X} 0x00000001\n"


def waits_for_the_cheat(wait, leave):
    """Quits once the cheat set the flag."""
    return [
        call(wait), 0,
        0x3C080000 | BASE + FLAG >> 16,  # lui t0
        0x8D090000 | BASE + FLAG & 0xFFFF, 0,  # lw t1
        0x1120FFFA, 0,  # beqz t1, the start
        call(leave), 0,
    ]


def main():
    rounds, library, assets = map(os.path.abspath, sys.argv[1:4])

    def play(end="", settings=None, cheat=None, gone=False):
        with tempfile.TemporaryDirectory() as folder:
            game, chosen = os.path.join(folder, "game.pbp"), os.path.join(folder, "settings.json")
            with open(game, "wb") as file:
                file.write(pbp(sfo({"DISC_ID": ID, "TITLE": "Kite Lantern", "CATEGORY": "MG"}), program(waits_for_the_cheat)))
            cheats = os.path.join(folder, "round0/memory/PSP/Cheats")
            os.makedirs(cheats)
            environment = {**os.environ, "ROUND_END": end, "ROUND_MS": "4000", "ROUND_SETTINGS": chosen}
            process = subprocess.Popen([rounds, library, assets, folder, "1", game], env=environment, stdout=subprocess.PIPE, text=True)
            time.sleep(1)
            if settings:
                with open(chosen, "w") as file:
                    json.dump(settings, file)
            if gone:
                time.sleep(0.8)
                os.remove(chosen)
            if cheat:
                with open(os.path.join(cheats, ID + ".ini"), "w") as file:
                    file.write(cheat)
            said = process.communicate()[0]
            print(end or "runs on", settings, said.splitlines()[0], flush=True)
            assert process.returncode == 0, said
            return int(re.search(r"frames +(\d+)", said)[1])

    usual = play()
    assert play(settings={"speed": 300}) > 2 * usual
    assert play(settings={"speed": 50}) < 0.8 * usual
    assert play(settings={"speed": 300}, gone=True) < 1.8 * usual
    play(cheat=CHEAT.format(0))
    play(end="quit", cheat=CHEAT.format(1))


if __name__ == "__main__":
    main()
