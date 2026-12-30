#!/usr/bin/env python3
"""Starts the Mac app with each game as Potoo does, asks it to quit, and checks that it drew and ended well.

app_test.py PPSSPP.app ASSETS GAME...
"""

import json
import os
import signal
import subprocess
import sys
import tempfile
import threading
import time


def play(app, assets, game, folder):
    config = os.path.join(folder, "game.json")
    picture = os.path.join(folder, "picture.png")
    with open(config, "w") as file:
        json.dump({
            "game": os.path.abspath(game), "assets": os.path.abspath(assets), "picture": picture,
            "memory": os.path.join(folder, "memory"), "data": os.path.join(folder, "data"),
            "layer": True, "jit": True, "language": "ja", "sound": False,
        }, file)
    process = subprocess.Popen([os.path.join(app, "Contents/MacOS/PPSSPP"), config], stdout=subprocess.PIPE, text=True)
    guard = threading.Timer(60, process.kill)
    guard.start()
    said = []
    for line in process.stdout:
        said.append(line.strip())
        if said[-1] == "first frame":
            time.sleep(3)
            process.send_signal(signal.SIGTERM)
    status = process.wait()
    guard.cancel()
    size = os.path.getsize(picture) if os.path.exists(picture) else 0
    print(os.path.basename(game), status, said, size, flush=True)
    return status == 0 and said == ["first frame", "ended"] and size > 0


def main():
    app, assets, games = sys.argv[1], sys.argv[2], sys.argv[3:]
    good = True
    for game in games:
        with tempfile.TemporaryDirectory() as folder:
            os.makedirs(os.path.join(folder, "memory"))
            os.makedirs(os.path.join(folder, "data"))
            good = play(app, assets, game, folder) and good
    return 0 if good else 1


sys.exit(main())
