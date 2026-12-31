"""Clicks on a Wayland desktop started for this test alone, and checks what a window there receives."""

import gc
import json
import os
import signal
import subprocess
import sys
import tempfile
import time
from functools import partial
from pathlib import Path

from clicker_under_test import (
    BACK,
    FORWARD,
    KEEPER,
    KEY_A,
    KEY_F6,
    LEFT,
    MIDDLE,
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
from wayland_desktops import Desktop
from wayland_wire import Connection, Person, Seen, Window

KEY_LEFTCTRL, KEY_LEFTSHIFT, CTRL, SHIFT = 29, 42, 4, 1
OTHERS_HELD = {
    "Shift": 1,
    "Caps Lock": 2,
    "Ctrl": 4,
    "Alt": 8,
    "Num Lock": 16,
    "Super": 64,
    "AltGr": 128,
    "Caps Lock, Num Lock and Super": 82,
}
UNHEARD_BY_SWAY = (42, 54, 29, 97, 56, 100, 125, 126)
SHORTCUTS_OF_SWAY = ("bindsym F6", "bindsym --locked F6", "bindsym --to-code F6", "bindcode 72", "bindsym --release F6")
MODES = ("resize", "odd; (l)ock, it's $HOME", """it's "quoted""")


def refuse_where_somebody_works(desktop: Desktop, may_reach_kernel: bool = False):
    """Goes on only when every click must end up in the desktop of this test, or when the whole machine is there for the test."""
    if "DISPLAY" in desktop.inside:
        sys.exit("X11 is reachable, so nothing was clicked.")
    if not may_reach_kernel and any(
        os.access(path, os.R_OK | os.W_OK) for path in ("/dev/uinput", *map(str, Path("/dev/input").glob("event*")))
    ):
        sys.exit("This user can reach the real mouse and keyboard, so nothing was clicked.")
    if Connection(desktop.path).server != desktop.server.pid:
        sys.exit("The display belongs to another desktop, so nothing was clicked.")


def strokes(seen: list[Seen]) -> list[tuple[int, bool]]:
    return [(s.code, s.down) for s in seen]


def pairs(code: int, count: int) -> list[tuple[int, bool]]:
    return [(code, True), (code, False)] * count


class Test:
    hears_keys = True

    def __init__(self, desktop: Desktop, program: str, driver: str):
        self.desktop = desktop
        self.checks = Checks()
        self.clicker = Clicker(program, driver, desktop.inside)
        self.window = Window(desktop.path)
        self.person = Person(desktop.path, self.window.size)
        self.sees_pointer = desktop.kind == "hyprland"
        self.person.move(600, 400)
        self.wait_for_a_first_click()

    def come_to_the_front(self):
        self.person.move(600, 400)

    def wait_for_a_first_click(self):
        """The desktop hands clicks to a new window only once it has drawn it."""

        def arrives() -> bool:
            self.come_to_the_front()
            self.person.button(MIDDLE, True)
            self.person.button(MIDDLE, False)
            return eventually(lambda: strokes(self.window.seen)[-2:] == pairs(MIDDLE, 1), 0.3)

        if not eventually(arrives, 30):
            state = (self.window.is_focused, self.window.is_entered, strokes(self.window.seen)[:4])
            sys.exit(f"The window of this test never received a click. It has the keyboard, the pointer, and saw: {state}")
        time.sleep(0.3)
        self.window.take()

    def clicks(self):
        checks, clicker, window = self.checks, self.clicker, self.window
        said = json.loads(clicker.output("check", "--json"))
        works = ("clicks", "moves_pointer", "is_wayland")
        able = all(said[w] for w in works) and said["hears_keys"] == self.hears_keys
        checks.that("it may click, move and hear keys", able and said["knows_pointer"] == self.sees_pointer, said)
        said = report(clicker.run("--cps 100 --clicks 137"))
        seen = strokes(window.take())
        exact = seen == pairs(LEFT, 137) and said["clicks"] == 137
        checks.that("exactly 137 clicks, each let go before the next", exact, (len(seen), said))
        for name, code in (("left", 272), ("right", 273), ("middle", 274), ("back", 275), ("forward", 276), ("a", KEY_A), ("space", 57)):
            said = report(clicker.run(f"--key {name} --clicks 3"))
            seen = strokes(window.take())
            checks.that(f"the {name} key or button", seen == pairs(code, 3), (seen, said))
        report(clicker.run("--taps 2 --cps 2 --clicks 4"))
        presses = [s.at_ns for s in window.take() if s.down]
        within = [(b - a) / 1e6 for a, b in zip(presses[::2], presses[1::2], strict=True)]
        checks.that("double clicks are 8 presses in close pairs", len(presses) == 8 and max(within) < 100, within)

    def places(self):
        points = [(100, 120), (700, 300), (1279, 799), (0, 0)]
        report(self.clicker.run("--cps 25 --clicks 8 " + " ".join(f"--at {x},{y}" for x, y in points)))
        places = [(int(s.x), int(s.y)) for s in self.window.take() if s.down]
        self.checks.that("clicks land on the points of a route, to the pixel", places == points * 2, places)
        self.person.move(321, 234)
        said = ending(self.clicker.drive("where"))
        self.checks.that(
            "the desktop, and the pointer where it can be, are known",
            said == f"{'321 234' if self.sees_pointer else '-1 -1'} 1280 800",
            said,
        )

    def until_clicking(self) -> bool:
        return eventually(lambda: len(self.window.seen) > 5)

    def start_key(self):
        checks, clicker, window, person = self.checks, self.clicker, self.window, self.person
        for name, option, held in (
            ("F6", "", ()),
            ("Ctrl+Shift+F6", "--start-key ctrl+shift+f6", ((KEY_LEFTCTRL, CTRL), (KEY_LEFTSHIFT, CTRL | SHIFT))),
        ):
            run = clicker.run(f"--cps 20 {option}")
            going = self.until_clicking()
            if held:
                person.key(KEY_F6, True)
                time.sleep(0.1)
                person.key(KEY_F6, False)
                time.sleep(0.1)
                checks.that("F6 alone does not stop it when the start key is Ctrl+Shift+F6", run.poll() is None)
            for code, modifiers in held:
                person.key(code, True, modifiers)
            person.key(KEY_F6, True, held[-1][1] if held else 0)
            time.sleep(0.06)
            person.key(KEY_F6, False, held[-1][1] if held else 0)
            for code, _ in reversed(held):
                person.key(code, False)
            said = report(run, 5)
            checks.that(f"{name} stops it", going and said["end"] == "start_key", said)
            seen = [s.down for s in window.take() if s.kind == "button"]
            checks.that("no button is left down", seen == [True, False] * (len(seen) // 2), seen)

        run = clicker.drive("run_while_held")
        time.sleep(0.5)
        person.key(KEY_F6, True)
        going = self.until_clicking()
        time.sleep(1.5)
        going = going and run.poll() is None
        person.key(KEY_F6, False)
        let_go_ns = time.monotonic_ns()
        said = ending(run, 5)
        late = (time.monotonic_ns() - let_go_ns) / 1e6
        checks.that(
            "it runs while the start key is held and ends when it is let go", going and "StartKey" in said and late < 200, (said, late)
        )
        window.take()

        run = clicker.run("--cps 20")
        self.until_clicking()
        told = clicker.toggle()
        said = report(run, 5)
        checks.that("bloodclicker toggle stops it", (told, said["end"]) == (0, "start_key"), (told, said))
        checks.that("toggle fails when nothing runs", clicker.toggle() == 1)
        window.take()

    def tap_start_key(self, seconds: float = 0.06):
        self.person.key(KEY_F6, True)
        time.sleep(seconds)
        self.person.key(KEY_F6, False)

    def start_keys(self):
        person, bits = self.person, {"ctrl": CTRL, "alt": 8, "shift": SHIFT}

        def tap(code: int, held: tuple[str, ...]):
            mask = sum(bits[m] for m in held)
            for m in held:
                person.key(MODIFIERS[m], True, mask)
            press = person.button if code in range(LEFT, FORWARD + 1) else partial(person.key, modifiers=mask)
            press(code, True)
            time.sleep(0.06)
            press(code, False)
            for m in held:
                person.key(MODIFIERS[m], False)

        def is_refused(code: int, held: tuple[str, ...]) -> bool:
            return cannot_start(code, held) or (self.desktop.kind == "sway" and code in UNHEARD_BY_SWAY)

        clicking = lambda: len(self.window.seen) > 5  # noqa: E731
        check_every_start_key(self.checks, self.clicker, clicking, tap, self.window.take, every_chord(), is_refused)

    def company(self):
        """The desktop, its shortcuts and a second Bloodclicker go on as before when one leaves."""
        checks, clicker, window = self.checks, self.clicker, self.window
        for name, seconds in (("briefly", 0.7), ("for long", 3.5)):
            window.take()
            run = clicker.run("--cps 20")
            self.until_clicking()
            self.tap_start_key(seconds)
            said = report(run, 5)
            checks.that(f"the desktop goes on when the start key is held {name} as a run ends", said["end"] == "start_key", said)
        report(clicker.run("--clicks 1"))
        window.take()
        self.tap_start_key()
        given_back = eventually(lambda: strokes(window.seen) == pairs(KEY_F6, 1), 1)
        checks.that("windows get the start key again once nothing listens", given_back, strokes(window.take()))

        run = clicker.run("--cps 20")
        self.until_clicking()
        other = clicker.drive("hear")
        time.sleep(1.5)
        other.terminate()
        other.wait(5)
        time.sleep(0.5)
        self.tap_start_key()
        said = report(run, 5)
        checks.that("the start key still works after another Bloodclicker left", said["end"] == "start_key", said)

        window.take()
        run = clicker.run("--cps 20")
        self.until_clicking()
        self.desktop.reload()
        time.sleep(0.5)
        self.tap_start_key()
        said = report(run, 5)
        checks.that("the start key still works after the desktop read its settings again", said["end"] == "start_key", said)
        window.take()
        checks.that("the desktop is still running", self.desktop.server.poll() is None)

    def hearing(self):
        for code, name in ((BACK, "Back button"), (MIDDLE, "Middle button"), (KEY_A, "A")):
            press = self.person.key if code == KEY_A else self.person.button
            hearing = self.clicker.drive("hear")
            time.sleep(3)
            press(code, True)
            time.sleep(0.1)
            press(code, False)
            heard = ending(hearing, 10)
            self.checks.that(f"the window can hear {name} being picked", heard == name, heard)
        self.window.take()

    def own_window(self):
        """A run that presses keys waits while the window of Bloodclicker has the keyboard."""
        home = self.desktop.folder / "settings"
        (home / "bloodclicker").mkdir(parents=True)
        (home / "bloodclicker/profiles.json").write_text(json.dumps({"profiles": [{"name": "Typing", "key": {"code": KEY_A}}]}))
        window = self.window
        app = subprocess.Popen([self.clicker.program], env=self.desktop.inside | {"XDG_CONFIG_HOME": str(home), "XDG_DATA_HOME": str(home)})
        self.clicker.runs.append(app)

        def gets_the_keyboard() -> bool:
            self.desktop.focus(app.pid)
            return eventually(lambda: not window.is_focused, 0.3)

        self.checks.that("its window opens and gets the keyboard", eventually(gets_the_keyboard, 20), app.poll())
        time.sleep(1)
        window.take()
        self.tap_start_key()
        time.sleep(1)
        self.checks.that("it does not type into its own window", strokes(window.take()) == [] and app.poll() is None)
        self.desktop.focus(os.getpid())
        typed = eventually(lambda: strokes(window.seen)[-10:] == pairs(KEY_A, 5))
        self.checks.that("it types once another window has the keyboard", window.is_focused and typed, strokes(window.seen))
        self.desktop.focus(app.pid)
        eventually(lambda: not window.is_focused)
        window.take()
        time.sleep(0.5)
        self.checks.that("it waits again when its own window gets the keyboard back", strokes(window.take()) == [])
        self.tap_start_key()
        self.desktop.focus(os.getpid())
        time.sleep(0.5)
        self.checks.that("the start key stops a run that waits", strokes(window.take()) == [])
        app.terminate()
        app.wait(5)
        time.sleep(0.5)
        window.take()

    def stops(self):
        if not self.sees_pointer:
            return
        for name, end, place, option in (
            ("the corner", "corner", (2, 797), "--corner-stop 30"),
            ("the edge", "edge", (640, 1), "--edge-stop 10"),
            ("moving the mouse", "moved", (700, 500), "--stop-when-moved"),
        ):
            self.person.move(600, 400)
            run = self.clicker.run(f"--cps 20 {option}")
            going = self.until_clicking()
            self.person.move(*place)
            said = report(run, 5)
            self.checks.that(f"{name} stops it", going and said["end"] == end, said)
            self.window.take()
        report_ = report(self.clicker.run("--cps 25 --clicks 20 --stop-when-moved --at 100,100 --at 900,700"))
        self.checks.that("its own moves do not count as moving the mouse", report_["end"] == "clicks", report_)
        self.person.move(600, 400)
        self.window.take()

    def leaving(self):
        for stop in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
            for way, start in (
                ("a run", lambda: self.clicker.run("--every 5s --hold 95")),
                ("a program that does not listen", lambda: self.clicker.drive("hold")),
            ):
                run = start()
                held = eventually(lambda: strokes(self.window.seen) == [(LEFT, True)])
                run.send_signal(stop)
                run.wait(5)
                seen = strokes(self.window.take())
                self.checks.that(f"{stop.name} to {way} lets go of a held button", held and seen == pairs(LEFT, 1), seen)

    def stops_after(self, name: str, change, tap=None, options: str = ""):
        """Whether the start key stops a run in the middle of which something changed."""
        self.window.take()
        run = self.clicker.run(f"--cps 20 {options}")
        going = self.until_clicking()
        change()
        time.sleep(0.5)
        (tap or self.tap_start_key)()
        said = report(run, 5)
        self.checks.that(f"the start key stops a run {name}", going and said["end"] == "start_key", said)
        self.window.take()

    def modes(self):
        """Modes of sway and submaps of Hyprland, which swap all shortcuts for others."""
        desktop = self.desktop
        for mode in MODES if desktop.kind == "sway" else MODES[:1]:
            self.stops_after(f"after the mode {mode!r} was entered", lambda mode=mode: desktop.enter_mode(mode))
            self.stops_after("that began in that mode and went on in the usual one", lambda: desktop.enter_mode("default"))
            for left_in in (mode, "default"):
                desktop.enter_mode(left_in)
                self.checks.that(f"windows get the start key again in the mode {left_in!r}", self.is_given_back())

    def changes(self):
        """What a user or the desktop may change while a run goes on."""
        for name, modifiers in OTHERS_HELD.items():
            self.stops_after(f"with {name} on or held", lambda: None, lambda modifiers=modifiers: self.tap_with(modifiers))
        self.stops_after("with a tap that is over at once", lambda: None, lambda: self.tap_start_key(0))
        for name, change, undo in self.disturbances():
            self.stops_after(f"after {name}", change)
            undo()
            time.sleep(0.5)
            self.stops_after(f"after {name} and back", lambda: None)
        if self.desktop.kind in ("sway", "hyprland"):
            for name, modifiers in (("", 0), (" with Caps Lock and Num Lock on", 18)):
                self.stops_after(
                    f"with the back button as start key{name}",
                    lambda: None,
                    lambda modifiers=modifiers: self.tap_back(modifiers),
                    "--start-key back --hold 1",
                )

    def tap_with(self, modifiers: int):
        self.person.key(KEY_LEFTSHIFT, True, modifiers)
        self.person.key(KEY_F6, True, modifiers)
        time.sleep(0.06)
        self.person.key(KEY_F6, False, modifiers)
        self.person.key(KEY_LEFTSHIFT, False, 0)

    def tap_back(self, modifiers: int):
        self.person.key(KEY_LEFTSHIFT, True, modifiers)
        self.person.button(BACK, True)
        time.sleep(0.06)
        self.person.button(BACK, False)
        self.person.key(KEY_LEFTSHIFT, False, 0)

    def lock(self):
        self.locker = subprocess.Popen(["swaylock", "--color", "000000"], env=self.desktop.inside, stderr=subprocess.DEVNULL)
        time.sleep(1)

    def unlock(self):
        self.locker.send_signal(signal.SIGUSR1)
        self.locker.wait(5)

    def disturbances(self):
        tell = self.desktop.tell
        if self.desktop.kind == "sway":
            yield (
                "the keyboard layout changed",
                lambda: tell('input * xkb_layout "us,de,ru"; input * xkb_switch_layout 2'),
                lambda: tell("input * xkb_layout us"),
            )
            yield "a screen was added and the old one went away", self.swap_screens, lambda: tell("output HEADLESS-1 enable")
        else:
            yield (
                "the keyboard layout changed",
                lambda: tell("eval", 'hl.config({ input = { kb_layout = "ru" } })'),
                lambda: tell("eval", 'hl.config({ input = { kb_layout = "us" } })'),
            )
            yield "a screen was added", lambda: tell("output", "create", "headless", "SECOND"), lambda: tell("output", "remove", "SECOND")
        yield "the screen was locked", self.lock, self.unlock
        yield "the settings were read again", self.desktop.reload, lambda: None

    def swap_screens(self):
        self.desktop.tell("create_output")
        self.desktop.tell("output HEADLESS-1 disable")

    def clashes(self):
        """The user has a shortcut of their own on the start key. It must not stop the start key, and must be there again afterwards."""
        fired = self.desktop.folder / "fired"
        for shortcut in SHORTCUTS_OF_SWAY if self.desktop.kind == "sway" else ("F6",):
            if self.desktop.kind == "sway":
                self.desktop.tell(f"{shortcut} exec touch {fired}")
            else:
                self.desktop.tell("eval", f'user_bind = hl.bind("{shortcut}", hl.dsp.exec_cmd("touch {fired}"))')
            self.checks.that(f"the user's own shortcut works: {shortcut}", self.fires(fired))
            self.stops_after(f"while the user has a shortcut on it: {shortcut}", lambda: None)
            self.checks.that(f"it is the user's again after a run: {shortcut}", self.fires(fired))
            run = self.clicker.run("--cps 20")
            self.until_clicking()
            run.kill()
            run.wait(5)
            self.checks.that(f"it is the user's again after SIGKILL: {shortcut}", self.fires(fired))
            if self.desktop.kind == "sway":
                self.desktop.tell("un" + shortcut)
            else:
                self.desktop.tell("eval", "user_bind:remove()")
        self.window.take()
        if self.desktop.kind == "sway":
            self.desktop.tell("""mode a\\"b\\'c bindsym Escape mode default""")
            run = self.clicker.run("--cps 20")
            going = self.until_clicking()
            self.desktop.tell("""mode a\\"b\\'c""")
            said = report(run, 9)
            self.checks.that("a run ends in a mode that no command can name", going and said["end"] == "refused", said)
            self.desktop.enter_mode("default")
        self.window.take()

    def fires(self, fired: Path) -> bool:
        def does() -> bool:
            fired.unlink(missing_ok=True)
            self.tap_start_key()
            return eventually(fired.exists, 0.5)

        return eventually(does, 4)

    def is_given_back(self) -> bool:
        """Whether a tap of the start key reaches a window."""

        def arrives() -> bool:
            self.window.seen = []
            self.tap_start_key()
            return eventually(lambda: strokes(self.window.seen) == pairs(KEY_F6, 1), 0.2)

        arrived = eventually(arrives, 4)
        self.window.take()
        return arrived

    def killed(self):
        checks, clicker, window = self.checks, self.clicker, self.window
        for name, code in (("left", LEFT), ("a", KEY_A)):
            run = clicker.run(f"--key {name} --every 5s --hold 95")
            held = eventually(lambda code=code: strokes(window.seen) == [(code, True)])
            run.kill()
            run.wait(5)
            eventually(lambda: len(window.seen) > 1, 3)
            time.sleep(0.3)
            seen = strokes(window.take())
            checks.that(f"SIGKILL lets go of {name}, once", held and seen == pairs(code, 1), seen)
            checks.that("windows get the start key again after SIGKILL", self.is_given_back())
        checks.that("nothing of it is left running", eventually(lambda: not processes_called(KEEPER), 5), processes_called(KEEPER))

        run = clicker.drive("run_while_held")
        time.sleep(0.5)
        self.person.key(KEY_F6, True)
        going = self.until_clicking()
        run.kill()
        run.wait(5)
        time.sleep(1.5)
        self.person.key(KEY_F6, False)
        alive = self.desktop.server.poll() is None
        checks.that("SIGKILL while the start key is held leaves the desktop well", going and alive and self.is_given_back())

        first, second = clicker.run("--cps 20"), clicker.run("--cps 20")
        self.until_clicking()
        first.kill()
        first.wait(5)
        time.sleep(2)
        self.tap_start_key()
        said = report(second, 5)
        checks.that("the start key still works after another Bloodclicker was killed", said["end"] == "start_key", said)
        time.sleep(0.3)
        window.take()

    def frozen(self):
        """Hyprland takes a release only from the device that pressed, so nobody else can let go there."""
        if self.desktop.kind == "hyprland":
            return
        run = self.clicker.run("--every 3s --hold 95 --clicks 1")
        held = eventually(lambda: strokes(self.window.seen) == [(LEFT, True)])
        run.send_signal(signal.SIGSTOP)
        let_go = eventually(lambda: strokes(self.window.seen) == pairs(LEFT, 1), 1)
        run.send_signal(signal.SIGCONT)
        said = report(run, 8)
        self.window.take()
        self.checks.that(
            "SIGSTOP lets go of a held button, and the run goes on after it", held and let_go and said["end"] == "clicks", said
        )

    def paused(self):
        window = self.window
        window.take()
        others = set(processes_called("bloodclicker"))
        terminal = Terminal(self.desktop.inside)
        terminal.type(f"{self.clicker.program} run --every 5s --hold 95\n")
        held = eventually(lambda: strokes(window.seen) == [(LEFT, True)])
        started = set(processes_called("bloodclicker")) - others
        terminal.type("\x1a")
        let_go = eventually(lambda: strokes(window.seen) == pairs(LEFT, 1), 2)
        states = {state_of(pid) for pid in started}
        self.checks.that(
            "Ctrl+Z in a terminal stops it with the button up", held and let_go and states == {"T"}, (states, strokes(window.seen))
        )
        terminal.type("fg\n")
        eventually(lambda: "T" not in {state_of(pid) for pid in started}, 2)
        self.tap_start_key()
        ended = eventually(lambda: {state_of(pid) for pid in started} == {"gone"}, 3)
        self.checks.that("after fg the start key stops it", ended, ({state_of(pid) for pid in started}, strokes(window.seen)))
        terminal.type("kill -9 %+\n")
        time.sleep(0.2)
        terminal.close()
        window.take()

    def speed(self):
        print_rate_header()
        for rate, seconds in RATES:
            said = report(self.clicker.run(f"--cps {rate} --clicks {rate * seconds}"))
            seen = self.window.take()
            got = print_rate(rate, [s.at_ns for s in seen if s.down])
            whole = strokes(seen) == pairs(LEFT, rate * seconds)
            self.checks.that(
                f"{rate}/s: every click arrived and the speed is within 1%", whole and abs(got / rate - 1) < 0.01, (len(seen), got, said)
            )

    def desktop_gone(self):
        run = self.clicker.run("--cps 100")
        going = self.until_clicking()
        self.desktop.server.kill()
        said = report(run, 10)
        self.checks.that("it stops when the desktop goes away", going and said["end"] == "refused", said)


def main():
    gc.disable()
    signal.signal(signal.SIGINT, signal.default_int_handler)
    kind, program, driver = sys.argv[1:4]
    parts = sys.argv[4:] or [
        "clicks",
        "places",
        "start_key",
        "company",
        "modes",
        "clashes",
        "changes",
        "hearing",
        "own_window",
        "stops",
        "leaving",
        "killed",
        "frozen",
        "paused",
        "speed",
        "desktop_gone",
    ]
    with tempfile.TemporaryDirectory(prefix="bc", dir="/tmp", ignore_cleanup_errors=True) as folder:
        desktop = Desktop(kind, Path(folder))
        try:
            refuse_where_somebody_works(desktop)
            test = Test(desktop, program, driver)
            try:
                for part in parts:
                    getattr(test, part)()
            finally:
                test.clicker.stop_all()
        finally:
            desktop.stop()
    test.checks.finish()


if __name__ == "__main__":
    main()
