"""Drives the clicker on X11 and checks what an independent window receives."""

import contextlib
import gc
import json
import os
import signal
import subprocess
import sys
import tempfile
import threading
import time
from dataclasses import dataclass

import xcffib
import xcffib.xinput
import xcffib.xproto as xproto
import xcffib.xtest
from clicker_under_test import (
    KEEPER,
    KEY_A,
    KEY_F6,
    MODIFIERS,
    RATES,
    Checks,
    Clicker,
    Terminal,
    cannot_start,
    check_every_start_key,
    ending,
    eventually,
    every_chord,
    print_rate,
    print_rate_header,
    processes_called,
    report,
    state_of,
)

PRESS, RELEASE, KEY_PRESS, KEY_RELEASE = 4, 5, 2, 3
X_KEY_OFFSET = 8
X_BACK_BUTTON = 8


@dataclass
class Seen:
    kind: int
    detail: int
    at_ns: int
    x: int
    y: int


class Witness:
    """A window of another program. It covers the screen and writes down what it is sent."""

    def __init__(self):
        self.x = xcffib.connect()
        self.root = self.x.get_setup().roots[self.x.pref_screen]
        self.window = self.x.generate_id()
        mask = xproto.EventMask
        self.x.core.CreateWindow(
            self.root.root_depth,
            self.window,
            self.root.root,
            0,
            0,
            self.root.width_in_pixels,
            self.root.height_in_pixels,
            0,
            xproto.WindowClass.InputOutput,
            self.root.root_visual,
            xproto.CW.OverrideRedirect | xproto.CW.EventMask,
            [1, mask.ButtonPress | mask.ButtonRelease | mask.KeyPress | mask.KeyRelease],
        )
        self.x.core.MapWindow(self.window)
        self.x.core.SetInputFocus(xproto.InputFocus.PointerRoot, self.window, xproto.Time.CurrentTime)
        self.x.core.GetInputFocus().reply()
        self.seen: list[Seen] = []
        threading.Thread(target=self.watch, daemon=True).start()

    def watch(self):
        while True:
            event = self.x.wait_for_event()
            at = time.monotonic_ns()
            kind = event.response_type & 0x7F
            if kind in (PRESS, RELEASE, KEY_PRESS, KEY_RELEASE):
                self.seen.append(Seen(kind, event.detail, at, event.root_x, event.root_y))

    def take(self) -> list[Seen]:
        time.sleep(0.15)
        seen, self.seen = self.seen, []
        return seen


class Person:
    """Someone at the real mouse and keyboard, on a connection of their own."""

    def __init__(self, root: int):
        self.x = xcffib.connect()
        self.test = self.x(xcffib.xtest.key)
        self.root = root

    def settle(self):
        self.x.core.GetInputFocus().reply()

    def input(self, kind: int, detail: int):
        self.test.FakeInput(kind, detail, 0, self.root, 0, 0, 0)
        self.settle()

    def holds(self, button: int) -> bool:
        """Whether the desktop thinks that a button is down, whoever holds it."""
        return bool(self.x.core.QueryPointer(self.root).reply().mask & (128 << button))

    def real_mouse(self, down: bool, button: int = 1):
        """A mouse with a cable, which the X server keeps apart from the clicks of programs."""
        xinput = self.x(xcffib.xinput.key)
        first_event = self.x.core.QueryExtension(len("XInputExtension"), "XInputExtension").reply().first_event
        devices = xinput.XIQueryDevice(0).reply().infos
        mouse = next(d.deviceid for d in devices if d.type == 3 and b"XTEST" not in bytes(d.name.raw))
        self.test.FakeInput(first_event + (3 if down else 4), button, 0, self.root, 0, 0, mouse)
        self.settle()

    def move(self, x: int, y: int):
        self.x.core.WarpPointer(0, self.root, 0, 0, 0, 0, x, y)
        self.settle()

    def name_owner(self, window: int, pid: int):
        atom = self.x.core.InternAtom(False, 11, "_NET_WM_PID").reply().atom
        self.x.core.ChangeProperty(xproto.PropMode.Replace, window, atom, xproto.Atom.CARDINAL, 32, 1, [pid])
        self.settle()

    def windows_of(self, pid: int) -> list[int]:
        atom = self.x.core.InternAtom(False, 11, "_NET_WM_PID").reply().atom
        found = []
        for window in self.x.core.QueryTree(self.root).reply().children:
            with contextlib.suppress(xcffib.Error):
                owner = self.x.core.GetProperty(False, window, atom, xproto.Atom.CARDINAL, 0, 1).reply().value.to_atoms()
                if tuple(owner) == (pid,):
                    found.append(window)
        return found

    def set_buttons(self, meanings: list[int]):
        self.x.core.SetPointerMapping(len(meanings), meanings).reply()

    def buttons(self) -> list[int]:
        return list(self.x.core.GetPointerMapping().reply().map)


def kinds(seen: list[Seen]) -> list[int]:
    return [s.kind for s in seen]


def details(seen: list[Seen], kind: int = PRESS) -> list[int]:
    return [s.detail for s in seen if s.kind == kind]


def check_clicks(checks: Checks, clicker: Clicker, witness: Witness, person: Person):
    person.move(600, 400)
    witness.take()
    said = report(clicker.run("--cps 100 --clicks 137"))
    seen = witness.take()
    checks.that("exactly 137 clicks, each let go before the next", kinds(seen) == [PRESS, RELEASE] * 137, (len(seen), said))
    checks.that("the report counts the same", (said["end"], said["clicks"]) == ("clicks", 137), said)

    for name, button in (("left", 1), ("right", 3), ("middle", 2), ("back", 8), ("forward", 9)):
        report(clicker.run(f"--key {name} --clicks 3"))
        seen = witness.take()
        checks.that(f"the {name} button", [(s.kind, s.detail) for s in seen] == [(PRESS, button), (RELEASE, button)] * 3, seen)

    report(clicker.run("--taps 2 --cps 2 --clicks 4"))
    presses = [s.at_ns for s in witness.take() if s.kind == PRESS]
    within = [(b - a) / 1e6 for a, b in zip(presses[::2], presses[1::2], strict=True)]
    checks.that("double clicks are 8 presses in close pairs", len(presses) == 8 and max(within) < 100, within)

    report(clicker.run("--key a --clicks 5"))
    seen = witness.take()
    a_key = KEY_A + X_KEY_OFFSET
    checks.that("the A key", [(s.kind, s.detail) for s in seen] == [(KEY_PRESS, a_key), (KEY_RELEASE, a_key)] * 5, seen)


def check_places(checks: Checks, clicker: Clicker, witness: Witness, person: Person):
    points = [(100, 120), (700, 300), (1279, 799)]
    report(clicker.run("--cps 25 --clicks 6 " + " ".join(f"--at {x},{y}" for x, y in points)))
    places = [(s.x, s.y) for s in witness.take() if s.kind == PRESS]
    checks.that("clicks land on the points of a route", places == points * 2, places)
    person.move(321, 234)
    said = ending(clicker.drive("where"))
    checks.that("the pointer and the desktop are known", said == "321 234 1280 800", said)
    subprocess.run(["xrandr", "--setmonitor", "left", "800/200x800/200+0+0", "screen"], check=True)
    subprocess.run(["xrandr", "--setmonitor", "right", "480/120x600/150+800+100", "none"], check=True)
    said = ending(clicker.drive("screens"))
    checks.that("each monitor is a screen of its own", said == "0,0,800,800 800,100,1280,700", said)
    for name in ("left", "right"):
        subprocess.run(["xrandr", "--delmonitor", name], check=True)
    said = json.loads(clicker.output("check", "--json"))
    works = ("clicks", "hears_keys", "knows_pointer", "moves_pointer")
    checks.that("X11 needs no permissions", all(said[w] for w in works) and not said["is_wayland"], said)


def check_start_key(checks: Checks, clicker: Clicker, witness: Witness, person: Person):
    f6 = KEY_F6 + X_KEY_OFFSET
    run = clicker.run("--cps 20")
    checks.that("it clicks until told otherwise", eventually(lambda: len(witness.seen) > 5))
    person.input(KEY_PRESS, f6)
    seen = [s for s in witness.take() if s.kind in (PRESS, RELEASE)]
    time.sleep(0.3)
    late = details(witness.take())
    person.input(KEY_RELEASE, f6)
    said = report(run, 5)
    checks.that("the start key stops it as it goes down", said["end"] == "start_key" and late == [], (said, late))
    checks.that("no button is left down", kinds(seen) == [PRESS, RELEASE] * (len(seen) // 2), kinds(seen))

    person.input(KEY_PRESS, f6)
    run = clicker.drive("run_while_held")
    eventually(lambda: len(details(witness.seen)) > 5)
    person.input(KEY_RELEASE, f6)
    said = ending(run, 5)
    checks.that("letting go of the start key ends a held run", "StartKey" in said, said)
    witness.take()

    run = clicker.run("--cps 20")
    eventually(lambda: len(witness.seen) > 5)
    told = subprocess.run([clicker.program, "toggle"]).returncode
    said = report(run, 5)
    checks.that("bloodclicker toggle stops it", (told, said["end"]) == (0, "start_key"), (told, said))
    told = subprocess.run([clicker.program, "toggle"], capture_output=True, text=True)
    checks.that("toggle fails when nothing runs", told.returncode == 1, told)
    witness.take()

    for detail, name in ((X_BACK_BUTTON, "Back button"), (2, "Middle button")):
        hearing = clicker.drive("hear")
        time.sleep(0.1)
        person.input(PRESS, detail)
        time.sleep(0.1)
        person.input(RELEASE, detail)
        heard = ending(hearing, 10)
        checks.that(f"hears the {name.lower()} as a start key", heard == name, heard)
    witness.take()


def check_start_keys(checks: Checks, clicker: Clicker, witness: Witness, person: Person):
    x_buttons = {272: 1, 274: 2, 273: 3, 275: X_BACK_BUTTON, 276: X_BACK_BUTTON + 1}

    def press(code: int, down: bool):
        if code in x_buttons:
            person.input(PRESS if down else RELEASE, x_buttons[code])
        else:
            person.input(KEY_PRESS if down else KEY_RELEASE, code + X_KEY_OFFSET)

    def tap(code: int, held: tuple[str, ...]):
        keys = [*(MODIFIERS[m] for m in held), code]
        for key in keys:
            press(key, True)
        time.sleep(0.06)
        for key in reversed(keys):
            press(key, False)

    check_every_start_key(checks, clicker, lambda: len(witness.seen) > 5, tap, witness.take, every_chord(), cannot_start)
    for lock in (58, 69):
        tap(lock, ())


def check_changes(checks: Checks, clicker: Clicker, witness: Witness, person: Person):
    f6 = KEY_F6 + X_KEY_OFFSET

    def stops_after(name: str, change: list[str] | None = None, held: int = 0, seconds: float = 0.1):
        run = clicker.run("--cps 20")
        going = eventually(lambda: len(witness.seen) > 5)
        if change:
            subprocess.run(change, check=True)
            time.sleep(0.5)
        if held:
            person.input(KEY_PRESS, held)
        person.input(KEY_PRESS, f6)
        time.sleep(seconds)
        person.input(KEY_RELEASE, f6)
        if held:
            person.input(KEY_RELEASE, held)
        said = report(run, 5)
        checks.that(f"the start key stops a run {name}", going and said["end"] == "start_key", said)
        witness.take()

    for name, code in (("Shift", 42), ("Ctrl", 29), ("Alt", 56), ("Super", 125), ("AltGr", 100), ("Caps Lock", 58), ("Num Lock", 69)):
        stops_after(f"while {name} is held", held=code + X_KEY_OFFSET)
    for code in (58, 69):
        person.input(KEY_PRESS, code + X_KEY_OFFSET)
        person.input(KEY_RELEASE, code + X_KEY_OFFSET)
    for i in range(10):
        stops_after(f"with a tap that is over at once ({i + 1})", seconds=0)
    stops_after("after the keyboard layout changed", ["setxkbmap", "ru"])
    stops_after("after the keyboard layout changed back", ["setxkbmap", "us"])
    stops_after("after a screen was added", ["xrandr", "--setmonitor", "second", "480/120x600/150+800+100", "none"])
    stops_after("after a screen went away", ["xrandr", "--delmonitor", "second"])
    witness.x.core.GrabKeyboard(True, witness.window, xproto.Time.CurrentTime, xproto.GrabMode.Async, xproto.GrabMode.Async).reply()
    stops_after("while a program like a screen lock keeps the keyboard to itself")
    witness.x.core.UngrabKeyboard(xproto.Time.CurrentTime)
    witness.x.flush()


def check_stops(checks: Checks, clicker: Clicker, witness: Witness, person: Person):
    for name, end, place, option in (
        ("the corner", "corner", (2, 797), "--corner-stop 30"),
        ("the edge", "edge", (640, 1), "--edge-stop 10"),
        ("moving the mouse", "moved", (700, 500), "--stop-when-moved"),
    ):
        person.move(600, 400)
        run = clicker.run(f"--cps 20 {option}")
        going = eventually(lambda: len(witness.seen) > 5)
        person.move(*place)
        said = report(run, 5)
        checks.that(f"{name} stops it", going and said["end"] == end, said)
        witness.take()


def check_own_window(checks: Checks, clicker: Clicker, witness: Witness, person: Person):
    person.move(600, 400)
    run = clicker.run("--cps 50 --delay 500ms --clicks 10")
    person.name_owner(witness.window, run.pid)
    time.sleep(1)
    checks.that("it does not click its own window", witness.take() == [] and run.poll() is None)
    person.name_owner(witness.window, 1)
    said = report(run, 5)
    checks.that("it goes on once the window is not its own", len(details(witness.take())) == 10, said)

    run = clicker.run("--key a --cps 50 --delay 500ms --clicks 10")
    person.name_owner(witness.window, run.pid)
    time.sleep(1)
    checks.that("it does not type into its own window", witness.take() == [] and run.poll() is None)
    person.name_owner(witness.window, 1)
    said = report(run, 5)
    checks.that("it types once another window has the keyboard", len(details(witness.take(), KEY_PRESS)) == 10, said)


def check_left_handed(checks: Checks, clicker: Clicker, witness: Witness, person: Person):
    usual = person.buttons()
    person.set_buttons([3, 2, 1, *usual[3:]])
    report(clicker.run("--clicks 2"))
    left = details(witness.take())
    report(clicker.run("--key right --clicks 2"))
    right = details(witness.take())
    person.set_buttons(usual)
    checks.that("swapped mouse buttons still get the click that was asked for", (left, right) == ([1, 1], [3, 3]), (left, right))


def check_leaving(checks: Checks, clicker: Clicker, witness: Witness):
    for stop in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
        run = clicker.run("--every 5s --hold 95")
        held = eventually(lambda: details(witness.seen) == [1])
        run.send_signal(stop)
        said = report(run, 5)
        seen = kinds(witness.take())
        checks.that(
            f"{stop.name} ends a run and lets go of a held button",
            held and seen == [PRESS, RELEASE] and said["end"] == "asked",
            (seen, said),
        )

        run = clicker.drive("hold")
        held = eventually(lambda: details(witness.seen) == [1])
        run.send_signal(stop)
        status = run.wait(5)
        seen = kinds(witness.take())
        checks.that(
            f"{stop.name} lets go even where nothing listens for it", held and seen == [PRESS, RELEASE] and status == -stop, (seen, status)
        )


def tap_f6(person: Person):
    person.input(KEY_PRESS, KEY_F6 + X_KEY_OFFSET)
    time.sleep(0.1)
    person.input(KEY_RELEASE, KEY_F6 + X_KEY_OFFSET)


def check_sudden_ends(checks: Checks, clicker: Clicker, witness: Witness, person: Person):
    person.move(600, 400)
    witness.take()
    for name, end in (("SIGKILL", lambda run: run.kill()), ("SIGKILL to its whole group", lambda run: os.killpg(run.pid, signal.SIGKILL))):
        for key, press, release, detail in (("left", PRESS, RELEASE, 1), ("a", KEY_PRESS, KEY_RELEASE, KEY_A + X_KEY_OFFSET)):
            run = clicker.run(f"--key {key} --every 5s --hold 95", apart=True)
            held = eventually(lambda press=press, detail=detail: detail in details(witness.seen, press))
            end(run)
            run.wait(5)
            let_go = eventually(lambda release=release: witness.seen[-1].kind == release, 3)
            checks.that(f"{name} lets go of {key}", held and let_go, kinds(witness.take())[-4:])
    gone = eventually(lambda: not processes_called(KEEPER), 3)
    checks.that("nothing of it is left running", gone, processes_called(KEEPER))

    stuck = 0
    for i in range(20):
        run = clicker.run("--cps 20")
        time.sleep(0.15 + i * 0.0137)
        run.kill()
        run.wait(5)
        stuck += not eventually(lambda: not person.holds(1), 2)
    checks.that("no button is down after any of 20 kills at 20/s", stuck == 0, stuck)
    witness.take()

    run = clicker.run("--every 5s --hold 95")
    eventually(lambda: details(witness.seen) == [1])
    person.real_mouse(True)
    run.kill()
    run.wait(5)
    eventually(lambda: not processes_called(KEEPER), 5)
    still_held = person.holds(1)
    person.real_mouse(False)
    checks.that("a button that somebody holds on a real mouse stays down", still_held and not person.holds(1), kinds(witness.take()))


def check_frozen(checks: Checks, clicker: Clicker, witness: Witness, person: Person):
    run = clicker.run("--every 3s --hold 95 --clicks 1")
    held = eventually(lambda: details(witness.seen) == [1])
    run.send_signal(signal.SIGSTOP)
    let_go = eventually(lambda: not person.holds(1), 1)
    run.send_signal(signal.SIGCONT)
    said = report(run, 8)
    checks.that("SIGSTOP lets go of a held button, and the run goes on after it", held and let_go and said["end"] == "clicks", said)
    checks.that("the button went down and up once", kinds(witness.take()) == [PRESS, RELEASE])

    terminal = Terminal()
    stuck, states, stops = 0, set(), 0
    for i in range(20):
        before = set(processes_called("bloodclicker"))
        terminal.type(f"{clicker.program} run --cps 20\n")
        eventually(lambda: len(witness.seen) > 3)
        started = set(processes_called("bloodclicker")) - before
        time.sleep(i * 0.0137)
        terminal.type("\x1a")
        eventually(lambda started=started: all(state_of(pid) == "T" for pid in started), 2)
        states |= {state_of(pid) for pid in started}
        stuck += person.holds(1)
        witness.take()
        if i % 5 == 0:
            terminal.type("fg\n")
            going = eventually(lambda: len(witness.seen) > 3)
            tap_f6(person)
            stops += going and eventually(lambda started=started: all(state_of(pid) == "gone" for pid in started), 3)
        terminal.type("kill -9 %+; wait\n")
        eventually(lambda started=started: all(state_of(pid) == "gone" for pid in started), 3)
        witness.take()
    terminal.close()
    checks.that("Ctrl+Z in a terminal stops it with every button up, 20 times", stuck == 0 and states == {"T"}, (stuck, states))
    checks.that("after fg it goes on and the start key stops it", stops == 4, stops)

    terminal = Terminal()
    terminal.type(f"stty tostop; {clicker.program} run --every 5s --hold 95 &\n")
    time.sleep(1.5)
    states = [state_of(pid) for pid in processes_called("bloodclicker")]
    checks.that("a run that the terminal stops in the background holds nothing", states == ["T"] and not person.holds(1), states)
    terminal.type("kill -9 %1\n")
    time.sleep(0.2)
    terminal.close()
    terminal = Terminal()
    terminal.type(f"{clicker.program} run --every 5s --hold 95\n")
    held = eventually(lambda: person.holds(1))
    terminal.close()
    checks.that("closing the terminal lets go", held and eventually(lambda: not person.holds(1), 3))
    eventually(lambda: not processes_called("bloodclicker"), 3)
    witness.take()


def check_window(checks: Checks, clicker: Clicker, person: Person):
    with tempfile.TemporaryDirectory() as home:
        app = subprocess.Popen([clicker.program], env=os.environ | {"HOME": home, "XDG_CONFIG_HOME": home, "XDG_DATA_HOME": home})
        clicker.runs.append(app)
        opened = eventually(lambda: person.windows_of(app.pid), 20)
        checks.that("its window opens and names its owner", opened, app.poll())
        time.sleep(1)
        witness = Witness()
        person.move(600, 400)
        f6 = KEY_F6 + X_KEY_OFFSET
        person.input(KEY_PRESS, f6)
        going = eventually(lambda: len(details(witness.seen)) > 10)
        person.input(KEY_RELEASE, f6)
        time.sleep(0.1)
        person.input(KEY_PRESS, f6)
        time.sleep(0.1)
        person.input(KEY_RELEASE, f6)
        first = [s for s in witness.take() if s.kind in (PRESS, RELEASE)]
        rest = [s for s in witness.take() if s.kind in (PRESS, RELEASE)]
        checks.that("the start key starts and stops the open window", going and len(first) % 2 == 0 and rest == [], (len(first), rest))
        beside = Clicker(clicker.program, clicker.driver, os.environ | {"HOME": home, "XDG_CONFIG_HOME": home, "XDG_DATA_HOME": home})
        run = beside.run("--key a --cps 50 --delay 500ms --clicks 10")
        person.name_owner(witness.window, app.pid)
        time.sleep(1)
        checks.that("a run beside the open window does not type into that window", witness.take() == [] and run.poll() is None)
        person.name_owner(witness.window, 1)
        said = report(run, 5)
        checks.that("and types into others", len(details(witness.take(), KEY_PRESS)) == 10, said)
        for way in ("the start key", "bloodclicker toggle"):
            run = beside.run("--cps 20")
            going = eventually(lambda: len(details(witness.seen)) > 5)
            if way == "the start key":
                person.input(KEY_PRESS, f6)
                time.sleep(0.1)
                person.input(KEY_RELEASE, f6)
            else:
                beside.toggle()
            said = report(run, 5)
            witness.take()
            time.sleep(0.5)
            rest = kinds(witness.take())
            checks.that(
                f"{way} stops a run beside the open window, which stays still",
                going and said["end"] == "start_key" and not rest,
                (said, rest),
            )
        beside.stop_all()
        tap_f6(person)
        going = eventually(lambda: len(details(witness.seen)) > 5)
        app.kill()
        app.wait(5)
        gone = eventually(lambda: not person.windows_of(app.pid) and not processes_called(KEEPER), 5)
        checks.that("SIGKILL takes the open window away with every button up", going and gone and not person.holds(1))
        witness.x.core.DestroyWindow(witness.window)
        witness.x.flush()


def check_lost_server(checks: Checks, clicker: Clicker):
    for name, options, seconds in (("", "--cps 100", 0.3), (" while a button is down", "--every 5s --hold 95", 1)):
        read, write = os.pipe()
        command = ["Xvfb", "-displayfd", str(write), "-noreset", "-screen", "0", "640x480x24"]
        server = subprocess.Popen(command, pass_fds=[write], stderr=subprocess.DEVNULL)
        elsewhere = Clicker(clicker.program, clicker.driver, os.environ | {"DISPLAY": f":{os.read(read, 16).decode().strip()}"})
        run = elsewhere.run(options)
        time.sleep(seconds)
        server.kill()
        said = report(run, 10)
        checks.that(f"it stops when the X server goes away{name}", said["end"] == "refused", said)


def measure(checks: Checks, clicker: Clicker, witness: Witness, person: Person):
    person.move(600, 400)
    witness.take()
    print_rate_header()
    for rate, seconds in RATES:
        report(clicker.run(f"--cps {rate} --clicks {rate * seconds}"))
        seen = witness.take()
        got = print_rate(rate, [s.at_ns for s in seen if s.kind == PRESS])
        whole = kinds(seen) == [PRESS, RELEASE] * (rate * seconds)
        checks.that(f"{rate}/s: every click arrived and the speed is within 1%", whole and abs(got / rate - 1) < 0.01, (len(seen), got))


def main():
    gc.disable()
    checks, clicker, witness = Checks(), Clicker(*sys.argv[1:]), Witness()
    person = Person(witness.root.root)
    try:
        check_clicks(checks, clicker, witness, person)
        check_places(checks, clicker, witness, person)
        check_start_key(checks, clicker, witness, person)
        check_start_keys(checks, clicker, witness, person)
        check_changes(checks, clicker, witness, person)
        check_stops(checks, clicker, witness, person)
        check_own_window(checks, clicker, witness, person)
        check_left_handed(checks, clicker, witness, person)
        check_leaving(checks, clicker, witness)
        check_sudden_ends(checks, clicker, witness, person)
        check_frozen(checks, clicker, witness, person)
        check_lost_server(checks, clicker)
        check_window(checks, clicker, person)
        measure(checks, clicker, witness, person)
    finally:
        clicker.stop_all()
    checks.finish()


if __name__ == "__main__":
    main()
