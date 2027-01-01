#!/usr/bin/env python3
"""The whole chain on one computer: the real task controller, an adapter and an implement that are imitated, a real virtual terminal.

  chain.py AOG-TaskController.exe terminal.exe implement.py aowlink_check.py

The adapter is a Proemion CANlink, the only one that is reached over the network and so can be played: whatever the task
controller sends to it reaches the implement and back, as over the cable. The terminal is SharpIsoTerm's and connects to the
task controller's port, as a guidance program does. implement.py is AgOpenOS' imitation of an implement (tests/vm/implement.py).
"""
import collections
import functools
import glob
import importlib.util
import json
import operator
import os
import queue
import socket
import struct
import subprocess
import sys
import threading
import time

PORT = 2400
failures = 0


def check(what, ok, more=""):
    global failures
    failures += not ok
    print(f"[{'ok' if ok else 'FAIL'}] {what} {'' if ok else more}", flush=True)
    return ok


class Adapter:
    """The adapter's end of the network, and the bus behind it with the implement on it."""

    def __init__(self, implement):
        self.server = None                      # nobody reaches it before it is switched on
        self.implement, self.card, self.waiting, self.data = implement, None, collections.deque(), b""
        self.heard = collections.Counter()      # frames of each address
        self.queue, self.most, self.waited = collections.deque(), 0, {}         # what the card has yet to put on the bus
        self.free = 0.0                         # when the bus is free again

    def switch_on(self):
        self.server = socket.create_server(("127.0.0.1", PORT))
        self.server.setblocking(False)

    def pdu(self, command, data):
        head = bytes([0x43, 1 + len(data), command]) + data
        self.card.setblocking(True)
        self.card.sendall(head + bytes([functools.reduce(operator.xor, head), 0x0D]))
        self.card.setblocking(False)

    def step(self):
        now = time.monotonic()
        if self.card is None:
            try:
                self.card, _ = self.server.accept()
                self.card.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                self.card.setblocking(False)
                self.data = b""
            except BlockingIOError:
                pass
        else:
            try:
                got = self.card.recv(65536)
                if not got:
                    self.card = None
                self.data += got
            except BlockingIOError:
                pass
            except OSError:
                self.card = None
        while len(self.data) >= 2 and len(self.data) >= self.data[1] + 4:
            n = self.data[1] + 4
            command, body, self.data = self.data[2], self.data[3:n - 2], self.data[n:]
            if command in (0x56, 0x57):
                self.pdu(command, b"\x04\x00\x00\x00\x00")      # 250 kbit/s
            elif command == 0x02:
                can_id = int.from_bytes(body[:4], "big")
                self.heard[can_id & 0xFF] += 1
                self.queue.append((can_id, body[4:], now))
                self.most = max(self.most, len(self.queue))
        self.implement.tick(now)
        # The bus: one frame after the other, the lower number first
        self.free = max(self.free, now - 0.02)
        while self.card and (self.queue or self.waiting) and self.free <= now:
            ours = self.queue and (not self.waiting or self.queue[0][0] <= self.waiting[0][0])
            can_id, data, *since = (self.queue if ours else self.waiting).popleft()
            self.free += (67 + 8 * len(data)) / 250000 * 1.05       # and some stuffed bits
            if ours:
                kind = f"{can_id & 0xFF:02X}:{can_id >> 16 & 0xFF:02X}"         # the address, and what kind of message
                self.waited[kind] = max(self.waited.get(kind, 0.0), now - since[0])
                self.implement.heard(can_id, data, now)
            else:
                self.pdu(0x02, can_id.to_bytes(4, "big") + data)

    def waits(self):
        """How far the card fell behind since the last time: the frames, and the seconds of each kind of message, both at the most."""
        most, waited, self.most, self.waited = self.most, self.waited, 0, {}
        print(f"     behind in the card: {most} frames; waited:", {k: round(v, 3) for k, v in sorted(waited.items())}, flush=True)
        return most, max(waited.values(), default=0.0)


class Terminal:
    """The virtual terminal's program; what it tells comes line by line."""

    def __init__(self, exe):
        self.lines, self.said = queue.Queue(), []
        self.process = subprocess.Popen([exe], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, encoding="utf-8")
        threading.Thread(target=lambda: [self.lines.put(x) for x in self.process.stdout], daemon=True).start()

    def tells(self, what):
        while not self.lines.empty():
            line = self.lines.get().strip()
            print("     the terminal:", line[:200], flush=True)
            self.said.append(line)
        return any(what in x for x in self.said)

    def order(self, text):
        self.process.stdin.write(text + "\n")
        self.process.stdin.flush()


def main():
    controller, terminal_exe, implement_py, checker = sys.argv[1:5]
    spec = importlib.util.spec_from_file_location("implement", implement_py)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    notes = []

    def note(what, **more):
        notes.append(what)
        if what != "speed":
            print("     the implement:", json.dumps({"what": what, **more})[:200], flush=True)

    def last(*what):
        return next((x for x in reversed(notes) if x in what), None)
    implement = module.Implement(lambda can_id, data: adapter.waiting.append((can_id, data)), note,
                                 lambda version: module.sprayer(8, 1.5, version), screen="own")
    adapter = Adapter(implement)

    def until(seconds, done):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            adapter.step()
            if done():
                return True
            time.sleep(0.0003)
        return False

    print("--- the task controller and the implement, no terminal yet", flush=True)
    task_controller = subprocess.Popen([controller, "--can_adapter=proemion", f"--can_channel=127.0.0.1:{PORT}", "--log2file"])
    time.sleep(6)       # a CANlink can still be starting when the task controller does
    if not check("the task controller waits for an adapter that is not there yet", task_controller.poll() is None, task_controller.poll()):
        sys.exit(failures)
    adapter.switch_on()
    implement.claim(time.monotonic())
    check("the task controller opens the adapter", until(20, lambda: adapter.heard[0xF7]))
    check("the task controller takes the implement", until(40, lambda: last("joined", "lost") == "joined"))

    print("--- the link by the rules of its makers", flush=True)
    checking = subprocess.Popen([sys.executable, checker, "127.0.0.1", "2323"])
    until(60, lambda: checking.poll() is not None)
    check("the link keeps to its protocol", checking.poll() == 0, checking.poll())

    adapter.waits()
    print("--- a terminal", flush=True)
    terminal = Terminal(terminal_exe)
    check("the terminal gets the link", until(20, lambda: terminal.tells("linked AOG-TaskController")))
    check("the implement finds the terminal and hands over its pages", until(30, lambda: last("on the screen", "screen lost") == "on the screen"))
    check("the terminal has them", until(10, lambda: terminal.tells("pages of 86")))
    check("the task controller's own pages are there too", until(60, lambda: terminal.tells("pages of F7")))
    most, longest = adapter.waits()
    # Those that one clear-to-send may ask for, 255, and a few more. A command for the sections would wait as long.
    check("nothing waits long behind the pages", most <= 300 and longest < 0.3, (most, longest))
    print("     shown by itself:", implement.screen.shown or "the task controller's pages", flush=True)
    terminal.order("show 86")
    check("the terminal shows the implement", until(10, lambda: last("shows") and implement.screen.shown == 1000))
    before = implement.automatic_now
    terminal.order("key 5001")
    check("a key reaches the implement", until(10, lambda: last("key")))
    check("and it does what the key says", until(5, lambda: implement.automatic_now != before))
    until(12, lambda: False)        # both ends would have given up by now
    check("the implement keeps both", last("joined", "lost") == "joined" and last("on the screen", "screen lost") == "on the screen")

    print("--- the terminal is killed and comes again", flush=True)
    terminal.process.kill()
    check("the implement notices", until(10, lambda: last("on the screen", "screen lost") == "screen lost"))
    until(8, lambda: False)
    check("the task controller does not", last("joined", "lost") == "joined" and task_controller.poll() is None)
    terminal = Terminal(terminal_exe)
    check("the next one gets the link", until(20, lambda: terminal.tells("linked AOG-TaskController")))
    check("and the implement's pages", until(40, lambda: last("on the screen", "screen lost") == "on the screen"))

    print("--- the task controller is told to end", flush=True)
    subprocess.run(["taskkill", "/IM", os.path.basename(controller)], check=False)      # WM_CLOSE, as from AgIO
    check("it ends", until(15, lambda: task_controller.poll() is not None))
    check("the terminal is told", until(5, lambda: terminal.tells("ShuttingDown")))
    terminal.process.kill()
    if task_controller.poll() is None:
        task_controller.kill()
    print("frames of each address:", {hex(k): v for k, v in adapter.heard.items()})
    for name in glob.glob(os.path.expandvars("%APPDATA%/**/AOG-TaskController_*.log"), recursive=True):
        with open(name, encoding="utf-8", errors="replace") as f:
            lines = [x for x in f if "Shared bus" in x or "rror" in x or "Warn" in x]
        print(f"--- {name}\n" + "".join(lines[-60:]))
    sys.exit(failures)


if __name__ == "__main__":
    main()
