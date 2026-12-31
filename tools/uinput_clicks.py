"""Drives the clicker as on Wayland and checks what comes out of the kernel, and what libinput makes of it."""

import contextlib
import fcntl
import gc
import json
import os
import re
import select
import signal
import struct
import subprocess
import sys
import tempfile
import threading
import time
from dataclasses import dataclass
from pathlib import Path

from clicker_under_test import KEY_A, KEY_F6, LEFT, RATES, Checks, Clicker, Terminal, eventually, print_rate, print_rate_header, report

EVENT = struct.Struct("llHHi")
EV_SYN, EV_KEY, EV_ABS = 0, 1, 3
ABS_X = 0
SYN_DROPPED = 3
MEASURE_ATTEMPTS = 5
HELD_WITHOUT_LEAVING_THE_CONSOLE = (29, 42)
UI_SET_EVBIT, UI_SET_KEYBIT, UI_DEV_SETUP, UI_DEV_CREATE = 0x40045564, 0x40045565, 0x405C5503, 0x5501


@dataclass
class Seen:
    type: int
    code: int
    value: int
    at_ns: int


def clicker_devices(folder: str = "/dev/input") -> list[str]:
    found = []
    for name in sorted(Path("/sys/class/input").glob("event*/device/name")):
        with contextlib.suppress(OSError):
            if name.read_text().strip() == "Bloodclicker":
                found.append(f"{folder}/{name.parts[-3]}")
    return found


class Witness:
    """Reads the clicker's devices the way a desktop does."""

    def __init__(self, folder: str = "/dev/input", goes_first: bool = True):
        self.folder = folder
        self.goes_first = goes_first
        self.seen: list[Seen] = []
        self.times_fallen_behind = 0
        self.opened: dict[str, int] = {}
        self.wanted = threading.Event()
        self.wanted.set()
        self.thread = threading.Thread(target=self.watch)
        self.thread.start()

    def go_first(self):
        """Lets this thread run before others, because the kernel keeps only a few milliseconds of fast clicks."""
        subprocess.run(["sudo", "-n", "chrt", "-R", "-f", "-p", "10", str(threading.get_native_id())], check=True)

    def watch(self):
        if self.goes_first:
            self.go_first()
        while self.wanted.is_set():
            for path in clicker_devices(self.folder) if len(self.opened) < 2 else []:
                if path not in self.opened:
                    with contextlib.suppress(OSError):
                        self.opened[path] = os.open(path, os.O_RDONLY | os.O_NONBLOCK)
            ready = select.select(list(self.opened.values()), [], [], 0.02)[0]
            for fd in ready:
                self.read(fd)

    def read(self, fd: int):
        try:
            data = os.read(fd, EVENT.size * 256)
        except OSError:
            self.opened = {path: kept for path, kept in self.opened.items() if kept != fd}
            os.close(fd)
            return
        for seconds, micros, kind, code, value in EVENT.iter_unpack(data):
            self.times_fallen_behind += kind == EV_SYN and code == SYN_DROPPED
            if kind in (EV_KEY, EV_ABS):
                self.seen.append(Seen(kind, code, value, seconds * 1_000_000_000 + micros * 1000))

    def take(self) -> list[Seen]:
        time.sleep(0.15)
        seen, self.seen = self.seen, []
        return seen

    def close(self):
        self.wanted.clear()
        self.thread.join()


class Keyboard:
    """A keyboard someone plugs in and types on."""

    def __init__(self, name: str = "Test keyboard"):
        self.fd = os.open("/dev/uinput", os.O_WRONLY)
        fcntl.ioctl(self.fd, UI_SET_EVBIT, EV_KEY)
        for code in range(1, 128):
            fcntl.ioctl(self.fd, UI_SET_KEYBIT, code)
        fcntl.ioctl(self.fd, UI_DEV_SETUP, struct.pack("4H80sI", 3, 1, 2, 3, name.encode(), 0))
        fcntl.ioctl(self.fd, UI_DEV_CREATE)

    def key(self, code: int, down: bool):
        os.write(self.fd, EVENT.pack(0, 0, EV_KEY, code, down) + EVENT.pack(0, 0, EV_SYN, 0, 0))

    def close(self):
        os.close(self.fd)


def strokes(seen: list[Seen]) -> list[tuple[int, int]]:
    return [(s.code, s.value) for s in seen if s.type == EV_KEY]


def check_clicks(checks: Checks, clicker: Clicker, witness: Witness):
    said = report(clicker.run("--cps 100 --clicks 137 --delay 300ms"))
    seen = strokes(witness.take())
    checks.that("exactly 137 clicks, each let go before the next", seen == [(LEFT, 1), (LEFT, 0)] * 137, (len(seen), said))
    for name, code in (("left", 272), ("right", 273), ("middle", 274), ("back", 275), ("forward", 276), ("a", KEY_A), ("f24", 194)):
        report(clicker.run(f"--key {name} --clicks 3 --delay 300ms"))
        seen = strokes(witness.take())
        checks.that(f"the {name} key or button", seen == [(code, 1), (code, 0)] * 3, seen)


def check_places(checks: Checks, clicker: Clicker, witness: Witness):
    points = [(100, 120), (700, 300), (1279, 799)]
    report(clicker.run("--cps 25 --clicks 6 --delay 300ms " + " ".join(f"--at {x},{y}" for x, y in points)))
    at, places = [0, 0], []
    for s in witness.take():
        if s.type == EV_ABS:
            at[s.code] = s.value
        elif s.value == 1:
            places.append(tuple(at))
    checks.that("clicks land on the points of a route", places == points * 2, places)
    report(clicker.run("--cps 25 --clicks 3 --delay 300ms --at 100,120"))
    moves = [s.value for s in witness.take() if s.type == EV_ABS and s.code == ABS_X]
    checks.that("the same point is pointed at again before every click", moves == [100, 99, 100, 99, 100], moves)


def check_start_key(checks: Checks, clicker: Clicker, witness: Witness, keyboard: Keyboard):
    said = json.loads(clicker.output("check", "--json"))
    works = ("clicks", "hears_keys", "moves_pointer", "is_wayland")
    checks.that(
        "it may click, move and hear keys, but not see the pointer", all(said[w] for w in works) and not said["knows_pointer"], said
    )

    run = clicker.run("--cps 20 --delay 300ms")
    going = eventually(lambda: len(strokes(witness.seen)) > 5)
    keyboard.key(KEY_F6, True)
    witness.take()
    time.sleep(0.3)
    late = strokes(witness.take())
    keyboard.key(KEY_F6, False)
    said = report(run, 5)
    checks.that("the start key of a keyboard stops it as it goes down", going and said["end"] == "start_key" and late == [], (said, late))

    run = clicker.run("--cps 20 --delay 300ms")
    eventually(lambda: len(strokes(witness.seen)) > 5)
    late = Keyboard()
    time.sleep(2.5)
    late.key(KEY_F6, True)
    time.sleep(0.1)
    late.key(KEY_F6, False)
    said = report(run, 5)
    late.close()
    checks.that("a keyboard plugged in during a run is heard", said["end"] == "start_key", said)
    witness.take()

    run = clicker.run("--cps 20 --delay 300ms")
    eventually(lambda: len(strokes(witness.seen)) > 5)
    subprocess.run([clicker.program, "toggle"], check=True)
    said = report(run, 5)
    checks.that("bloodclicker toggle stops it", said["end"] == "start_key", said)
    witness.take()


def check_hidden_keyboard(checks: Checks, clicker: Clicker):
    """Somebody types on a keyboard that this user may not read, although another one can be read."""

    def hears() -> bool:
        return json.loads(clicker.output("check", "--json"))["hears_keys"]

    hidden = Keyboard("Hidden keyboard")
    time.sleep(1.5)
    node = next(
        name.parts[-3] for name in Path("/sys/class/input").glob("event*/device/name") if name.read_text().strip() == "Hidden keyboard"
    )
    subprocess.run(["sudo", "-n", "setfacl", "-b", f"/dev/input/{node}"], check=True)
    subprocess.run(["sudo", "-n", "chmod", "600", f"/dev/input/{node}"], check=True)
    promised = hears()
    hidden.close()
    time.sleep(0.5)
    checks.that("a start key on a keyboard that cannot be read is not promised", not promised and hears(), promised)


def check_taps(checks: Checks, clicker: Clicker, witness: Witness, keyboard: Keyboard):
    ends = []
    for held in (None, None, None, None, None, *HELD_WITHOUT_LEAVING_THE_CONSOLE):
        run = clicker.run("--cps 20 --delay 300ms")
        eventually(lambda: len(strokes(witness.seen)) > 5)
        if held:
            keyboard.key(held, True)
        keyboard.key(KEY_F6, True)
        keyboard.key(KEY_F6, False)
        if held:
            keyboard.key(held, False)
        ends.append(report(run, 5)["end"])
        witness.take()
    checks.that("taps that are over at once stop it, alone and with other keys held", ends == ["start_key"] * len(ends), ends)


def check_leaving(checks: Checks, clicker: Clicker, witness: Witness):
    for stop in (signal.SIGINT, signal.SIGTERM, signal.SIGKILL):
        run = clicker.run("--every 5s --hold 95 --delay 300ms")
        held = eventually(lambda: strokes(witness.seen) == [(LEFT, 1)])
        run.send_signal(stop)
        run.wait(5)
        seen = strokes(witness.take())
        checks.that(f"{stop.name} lets go of a held button", held and seen == [(LEFT, 1), (LEFT, 0)], seen)


def check_paused(checks: Checks, clicker: Clicker, witness: Witness):
    terminal = Terminal()
    terminal.type(f"{clicker.program} run --every 5s --hold 95 --delay 300ms\n")
    held = eventually(lambda: strokes(witness.seen) == [(LEFT, 1)])
    terminal.type("\x1a")
    let_go = eventually(lambda: strokes(witness.seen) == [(LEFT, 1), (LEFT, 0)], 2)
    checks.that("Ctrl+Z in a terminal stops it with the button up", held and let_go, strokes(witness.seen))
    terminal.type("kill -9 %+\n")
    time.sleep(0.3)
    terminal.close()
    witness.take()


def measure(checks: Checks, clicker: Clicker, witness: Witness):
    print_rate_header()
    for rate, seconds in RATES:
        for _ in range(MEASURE_ATTEMPTS):
            witness.times_fallen_behind = 0
            said = report(clicker.run(f"--cps {rate} --clicks {rate * seconds} --delay 300ms"))
            seen = [s for s in witness.take() if s.type == EV_KEY]
            if not witness.times_fallen_behind:
                break
            print(f"note  {rate}/s: this test read too slowly and the kernel threw events away. Measuring again")
        else:
            print(f"note  {rate}/s is not proven here: the kernel said in every try that it threw events away before this test read them")
            checks.that(f"{rate}/s: the program itself counted every click", said["clicks"] == rate * seconds, said)
            continue
        got = print_rate(rate, [s.at_ns for s in seen if s.value == 1])
        whole = strokes(seen) == [(LEFT, 1), (LEFT, 0)] * (rate * seconds)
        checks.that(
            f"{rate}/s: every click arrived and the speed is within 1%", whole and abs(got / rate - 1) < 0.01, (len(seen), got, said)
        )


def presses_after_libinput(clicker: Clicker, rate: int, clicks: int) -> int:
    run = clicker.run(f"--cps {rate} --clicks {clicks} --delay 2s")
    eventually(lambda: len(clicker_devices()) == 2)
    time.sleep(0.5)
    with tempfile.TemporaryFile("w+") as heard:
        listener = subprocess.Popen(["libinput", "debug-events", "--device", *clicker_devices()], stdout=heard, stderr=heard)
        report(run)
        time.sleep(0.3)
        listener.send_signal(signal.SIGINT)
        listener.wait(5)
        heard.seek(0)
        return len(re.findall(r"POINTER_BUTTON.*pressed", heard.read()))


def check_libinput(checks: Checks, clicker: Clicker):
    for rate in (20, 100, 500):
        clicks = rate * 2
        arrived = presses_after_libinput(clicker, rate, clicks)
        checks.that(f"libinput passes on all {clicks} clicks at {rate}/s", arrived == clicks, arrived)


def main():
    gc.disable()
    checks, clicker, witness, keyboard = Checks(), Clicker(*sys.argv[1:]), Witness(), Keyboard()
    try:
        time.sleep(1)
        check_start_key(checks, clicker, witness, keyboard)
        check_taps(checks, clicker, witness, keyboard)
        check_hidden_keyboard(checks, clicker)
        check_clicks(checks, clicker, witness)
        check_places(checks, clicker, witness)
        check_leaving(checks, clicker, witness)
        check_paused(checks, clicker, witness)
        measure(checks, clicker, witness)
        check_libinput(checks, clicker)
    finally:
        clicker.stop_all()
        keyboard.close()
        witness.close()
    checks.finish()


if __name__ == "__main__":
    main()
