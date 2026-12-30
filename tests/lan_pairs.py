#!/usr/bin/env python3
"""Runs the ad hoc pair tests on lan.cpp, two or more consoles joined by a hub that delays what they send.

lan_pairs.py HEADLESS [--delay MS] [--loss PERCENT] [--no-sync] TEST...

Without names it runs the pair tests test.py expects to pass; the others measure what a PSP's radio does.
"""

import argparse
import ast
import asyncio
import os
import random
import struct
import tempfile

ROOT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "ppsspp")
TESTS = os.path.join(ROOT, "pspautotests", "tests", "net", "adhoc", "pair")
HEADER = struct.Struct("<6I")
DATAGRAM, OPEN, DATA, CLOSE, ANSWER = 1, 2, 3, 4, 5
LOOPBACK = 0x7F000000
SERVER_PORT = 27312


class Hub:
    def __init__(self, delay, loss, server_port):
        self.delay, self.loss, self.server_port = delay, loss, server_port
        self.seats, self.ends, self.early, self.servers = {}, {}, {}, {}
        self.random = random.Random(1)
        self.tasks = set()
        self.count = {DATAGRAM: 0, OPEN: 0, DATA: 0, CLOSE: 0, ANSWER: 0}

    def later(self, call, *args):
        asyncio.get_running_loop().call_later(self.delay / 1000, call, *args)

    def write(self, seat, kind, stream, address=0, source=0, target=0, data=b""):
        if seat in self.seats:
            self.seats[seat].write(HEADER.pack(len(data), kind, stream, address, source, target) + data)

    async def seat(self, reader, writer):
        seat, = struct.unpack("<I", await reader.readexactly(4))
        self.seats[seat] = writer
        try:
            while True:
                length, *rest = HEADER.unpack(await reader.readexactly(HEADER.size))
                data = await reader.readexactly(length)
                self.count[rest[0]] += 1
                self.handle(seat, *rest, data)
        except (asyncio.IncompleteReadError, ConnectionError):
            pass
        del self.seats[seat]
        for end in [end for end in self.ends if end[0] == seat]:
            self.close(end)

    def handle(self, seat, kind, stream, address, source, target, data):
        end = (seat, stream)
        if kind == DATAGRAM:
            if self.random.random() * 100 >= self.loss:
                self.later(self.write, address - LOOPBACK, DATAGRAM, 0, LOOPBACK + seat, source, target, data)
        elif kind == OPEN and target == SERVER_PORT:
            self.early[end] = []
            task = asyncio.create_task(self.serve(end))
            self.tasks.add(task)
            task.add_done_callback(self.tasks.discard)
        elif kind == OPEN:
            self.early[end] = []
            other = address - LOOPBACK
            if other in self.seats:
                self.later(self.write, other, OPEN, self.token(end), LOOPBACK + seat, source, target)
            else:
                self.later(self.write, seat, CLOSE, stream)
        elif kind == ANSWER:
            opener = self.tokens.pop(address)
            if stream:
                self.ends[opener], self.ends[end] = end, opener
                for early in self.early.pop(opener, []):
                    self.handle(opener[0], early[0], opener[1], *early[1:])
            else:
                self.later(self.write, opener[0], CLOSE, opener[1])
        elif end in self.servers:
            if kind == DATA:
                self.later(self.servers[end].write, data)
            else:
                self.later(self.servers.pop(end).close)
        elif end in self.early:
            self.early[end].append((kind, 0, 0, 0, data))
        elif end in self.ends:
            if kind == DATA:
                other = self.ends[end]
                self.later(self.write, other[0], DATA, other[1], 0, 0, 0, data)
            else:
                self.close(end)

    tokens = {}
    next_token = 1

    def token(self, end):
        Hub.next_token += 1
        self.tokens[Hub.next_token] = end
        return Hub.next_token

    def close(self, end):
        other = self.ends.pop(end, None)
        if other:
            self.ends.pop(other, None)
            self.later(self.write, other[0], CLOSE, other[1])

    async def serve(self, end):
        try:
            reader, writer = await asyncio.open_connection("127.0.0.1", self.server_port, local_addr=("127.0.0.%d" % end[0], 0))
        except OSError:
            self.later(self.write, end[0], CLOSE, end[1])
            return
        self.servers[end] = writer
        for kind, *rest in self.early.pop(end, []):
            self.handle(end[0], kind, end[1], *rest)
        try:
            while data := await reader.read(65536):
                self.later(self.write, end[0], DATA, end[1], 0, 0, 0, data)
        except ConnectionResetError:
            pass
        self.later(self.write, end[0], CLOSE, end[1])


def expected_to_pass():
    with open(os.path.join(ROOT, "test.py")) as file:
        tree = ast.parse(file.read())
    good = next(n.value for n in tree.body if isinstance(n, ast.Assign) and n.targets[0].id == "tests_good")
    return [os.path.basename(t) for t in ast.literal_eval(good) if t.startswith("net/adhoc/pair/")]


async def run(args, test):
    roles = sorted((f[len(test) + 1:-4] for f in os.listdir(TESTS) if f.startswith(test + "_") and f.endswith(".prx")), key=lambda r: (r != "host", r))
    if len(roles) < 2:
        raise SystemExit("no pair test is called " + test)
    hub = Hub(args.delay, args.loss, SERVER_PORT)
    server = await asyncio.start_server(hub.seat, "127.0.0.1", 0)
    port = server.sockets[0].getsockname()[1]
    offset = random.randrange(1, 1700)
    with tempfile.TemporaryDirectory() as folder:
        ini = os.path.join(folder, "network.ini")
        with open(ini, "w") as file:
            file.write("[Network]\nproAdhocServer = 127.0.0.1\nAdhocServerRelayMode = 1\n")
        sync = os.path.join(folder, "sync")
        with open(sync, "wb") as file:
            file.write(bytes(4096))
        running = []
        for seat, role in enumerate(roles, 1):
            command = [args.headless, "--root", os.path.join(ROOT, "pspautotests") + "/", "--timeout-wall=150", "--graphics=software",
                       "--memstick=" + os.path.join(folder, "stick%d" % seat), "--realtime", "--lag-sync", "--instance=%d" % seat, "--compare",
                       "--appendconfig=" + ini, "--port-offset=%d" % offset]
            if not args.no_sync:
                command += ["--sync-file=" + sync, "--sync-count=%d" % len(roles)]
            if seat == 1:
                command.append("--adhoc-server")
            if args.log:
                command += ["--log", "--loglevel=4"]
            command.append(os.path.join(TESTS, "%s_%s.prx" % (test, role)))
            environment = dict(os.environ, POTOO_HUB=str(port), POTOO_SEAT=str(seat))
            running.append((role, await asyncio.create_subprocess_exec(*command, env=environment, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.STDOUT)))
            if seat == 1:
                await asyncio.sleep(1)
        outputs = await asyncio.gather(*(process.communicate() for _, process in running))
    server.close()
    passed = all(process.returncode == 0 for _, process in running)
    print("%s %s  datagrams %d streams %d sends %d" % ("PASS" if passed else "FAIL", test, hub.count[DATAGRAM], hub.count[OPEN], hub.count[DATA]), flush=True)
    if not passed and args.verbose:
        for (role, process), (output, _) in zip(running, outputs):
            print("-- %s: exit %s" % (role, process.returncode))
            print(output.decode("utf-8", "replace")[-args.verbose:])
    return passed


async def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("headless")
    parser.add_argument("tests", nargs="*")
    parser.add_argument("--delay", type=float, default=0, help="one way, in milliseconds")
    parser.add_argument("--loss", type=float, default=0, help="datagrams lost, in percent")
    parser.add_argument("--no-sync", action="store_true")
    parser.add_argument("--log", action="store_true")
    parser.add_argument("--tries", type=int, default=1, help="the tests measure time, so a busy machine fails some now and then")
    parser.add_argument("--verbose", type=int, default=0)
    args = parser.parse_args()
    args.headless = os.path.abspath(args.headless)
    tests = args.tests or expected_to_pass()
    results = []
    for test in tests:
        for _ in range(args.tries):
            passed = await run(args, test)
            if passed:
                break
        results.append(passed)
    print("%d of %d passed" % (sum(results), len(results)))
    return 0 if all(results) else 1


if __name__ == "__main__":
    raise SystemExit(asyncio.run(main()))
