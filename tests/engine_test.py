#!/usr/bin/env python3
"""Checks what the engine's calls do with bad arguments, a second start and a host that calls right back.

engine_test.py LIBRARY ASSETS
"""

import ctypes
import json
import os
import sys
import tempfile
import threading
import time

ROOT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "ppsspp")
FRAME, FAILED = 2, 4
Told = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_int32, ctypes.c_int64, ctypes.c_char_p)
Datagram = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_uint16, ctypes.c_uint32, ctypes.c_uint16, ctypes.c_void_p, ctypes.c_int32)
Open = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint16, ctypes.c_uint32, ctypes.c_uint16)
Sent = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_int32)
Close = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_uint32)


class Lan(ctypes.Structure):
    _fields_ = [("context", ctypes.c_void_p), ("datagram", Datagram), ("open", Open), ("send", Sent), ("close", Close)]


class Engine:
    def __init__(self, library, assets, folder):
        self.calls, self.assets, self.folder = ctypes.CDLL(library), assets, folder
        for name in ("start", "lan_receive"):
            getattr(self.calls, "potoo_engine_" + name).restype = ctypes.c_bool
        self.calls.potoo_engine_lan_accept.restype = ctypes.c_uint32
        self.told = Told(self.event)

    def event(self, _, event, value, text):
        self.events.append(event)
        self.arrived.set()

    def config(self, game, **more):
        return json.dumps({"game": game, "assets": self.assets, "memory": self.folder + "/memory", "data": self.folder + "/data", **more}).encode()

    def start(self, game, **more):
        self.events, self.arrived = [], threading.Event()
        assert self.calls.potoo_engine_start(self.config(game, **more), self.told, None)

    def until(self, event):
        limit = time.monotonic() + 30
        while event not in self.events:
            assert time.monotonic() < limit, (event, set(self.events))
            self.arrived.wait(0.05)
            self.arrived.clear()

    def end(self):
        ending = threading.Thread(target=self.calls.potoo_engine_end, daemon=True)
        ending.start()
        ending.join(20)
        assert not ending.is_alive(), "the engine doesn't end"


def refuses(engine):
    calls, some = engine.calls, ctypes.create_string_buffer(64)
    assert calls.potoo_engine_read(None, None, some, 64) == 0
    assert calls.potoo_engine_read(b"/missing", None, None, 64) > 0 and calls.potoo_engine_read(b"/missing", None, some, -1) > 0
    assert calls.potoo_engine_unpack(None, None) == 1
    for out, frames, rate in ((None, 4, 48000), (some, -4, 48000), (some, 4, 0)):
        assert calls.potoo_engine_audio(out, frames, rate) == 0
    calls.potoo_engine_lan_datagram(1, 1, 1, None, 4)
    calls.potoo_engine_lan_datagram(1, 1, 1, some, -4)
    assert not calls.potoo_engine_start(None, None, None) and not calls.potoo_engine_start(b"{", None, None)


def starts_again(engine, game):
    """After a game that can't start, and without anything a second start says while one runs."""
    engine.start(engine.folder + "/missing.elf")
    engine.until(FAILED)
    engine.end()
    first, second = engine.folder + "/first.png", engine.folder + "/second.png"
    engine.start(game, picture=first, offscreen=sys.platform != "darwin")
    engine.until(FRAME)
    time.sleep(1)  # Its first picture.
    assert not engine.calls.potoo_engine_start(engine.config(game, picture=second), engine.told, None)
    engine.end()
    assert os.path.exists(first) and not os.path.exists(second)


def calls_back(engine):
    """The game asks for the ad hoc server, and the host answers from inside the call."""
    calls, opened = engine.calls, []

    def answer(_, stream, *__):
        opened.append(stream)
        if len(opened) == 1:
            piece = bytes(64 * 1024)
            assert not calls.potoo_engine_lan_receive(stream, piece, -1) and not calls.potoo_engine_lan_receive(stream, None, 4)
            took = 0
            while calls.potoo_engine_lan_receive(stream, piece, len(piece)):
                took += 1
                assert took < 100, "it keeps whatever comes"
        calls.potoo_engine_lan_closed(stream)
        came.set()

    came = threading.Event()
    lan = Lan(None, Datagram(lambda *_: None), Open(answer), Sent(lambda *_: None), Close(lambda *_: None))
    calls.potoo_engine_lan(ctypes.byref(lan))
    engine.start(os.path.join(ROOT, "pspautotests/tests/net/adhoc/pair/basic_host.prx"), groupServer="10.0.0.1", mac="02:00:00:00:00:01")
    assert came.wait(30), "the game never asked for the server"
    time.sleep(0.5)
    engine.end()
    calls.potoo_engine_lan(None)


def main():
    library, assets = map(os.path.abspath, sys.argv[1:3])
    with tempfile.TemporaryDirectory() as folder:
        for name in ("memory", "data"):
            os.mkdir(os.path.join(folder, name))
        engine = Engine(library, assets, folder)
        refuses(engine)
        starts_again(engine, os.path.join(ROOT, "pspautotests/demos/cube.pbp"))
        calls_back(engine)
    print("engine: good", flush=True)
    os._exit(0)


if __name__ == "__main__":
    main()
