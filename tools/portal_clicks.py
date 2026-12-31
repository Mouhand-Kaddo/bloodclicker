"""Clicks on a KDE or a GNOME started for this test alone, after answering the questions the desktop itself asks.

The desktop, its portal, its questions and the clicks are real. Only the person who answers and types is made up.
"""

import contextlib
import gc
import json
import os
import re
import shutil
import signal
import stat
import subprocess
import sys
import tempfile
import time
from collections.abc import Callable
from pathlib import Path
from xml.etree import ElementTree

import dbus
from clicker_under_test import (
    F_KEYS,
    KEY_F6,
    LEFT,
    MIDDLE,
    MODIFIERS,
    Checks,
    Clicker,
    cannot_start,
    check_every_start_key,
    eventually,
    every_chord,
    report,
)
from dbus.lowlevel import SignalMessage
from ei_person import Person
from uinput_clicks import Witness
from wayland_clicks import Test, pairs, refuse_where_somebody_works, strokes
from wayland_desktops import Desktop
from wayland_wire import Window

KEY_ESC, KEY_ENTER, KEY_LEFTALT, KEY_LEFTCTRL, KEY_LEFTSHIFT = 1, 28, 56, 29, 42
KEY_S, KEY_A, KEY_I, KEY_F7, KEY_F1 = 31, 30, 23, 65, 59
APP_ID = "io.github.mouhand_kaddo.Bloodclicker"
SCHEMAS = [
    *(f"org.gnome.{name}.keybindings" for name in ("desktop.wm", "mutter", "mutter.wayland", "shell")),
    "org.gnome.settings-daemon.plugins.media-keys",
]
MEDIA_KEYS = "org.gnome.settings-daemon.plugins.media-keys"
KEYS_HELD = {"Shift": 42, "Ctrl": 29, "Alt": 56, "Super": 125, "AltGr": 100}
KEYS_THAT_LOCK = {"Caps Lock": 58, "Num Lock": 69}
ROOT = Path(__file__).resolve().parent.parent
SHELLS = {
    "kde": ["kwin_wayland", "--virtual", "--width", "1280", "--height", "800", "--socket", "wayland-9"],
    "gnome": ["gnome-shell", "--headless", "--no-x11", "--virtual-monitor", "1280x800", "--wayland-display", "wayland-9"],
}


RESTARTS = {
    "kde": [("the desktop portal", "xdg-desktop-portal$")],
    "gnome": [
        ("the desktop portal", "xdg-desktop-portal$"),
        ("its GNOME part", "xdg-desktop-portal-gnome$"),
        ("all of it", "/usr/lib.*/xdg-desktop-portal"),
    ],
}


class PortalDesktop(Desktop):
    def __init__(self, kind: str, folder: Path):
        self.kind = kind
        self.folder = folder
        self.processes: list[subprocess.Popen] = []
        applications = folder / ".local/share/applications"
        applications.mkdir(parents=True)
        shutil.copy(ROOT / f"packaging/{APP_ID}.desktop", applications)
        self.address = f"unix:path={folder}/bus"
        self.outside = {
            "HOME": str(folder),
            "PATH": f"{ROOT}/dist/bin:/usr/bin",
            "LANG": "C.UTF-8",
            "XDG_SESSION_TYPE": "wayland",
            "XDG_CURRENT_DESKTOP": kind.upper(),
            "DBUS_SESSION_BUS_ADDRESS": self.address,
        } | ({"KDE_FULL_SESSION": "true", "KDE_SESSION_VERSION": "6"} if kind == "kde" else {})
        around = self.outside | {"XDG_RUNTIME_DIR": str(folder / "desktop"), "WAYLAND_DISPLAY": "wayland-9"}
        log = (folder / "bus.log").open("w")
        command = ["dbus-daemon", "--session", "--nofork", f"--address={self.address}"]
        self.processes.append(subprocess.Popen(command, env=around, stdout=log, stderr=log))
        eventually((folder / "bus").exists)
        if kind == "kde" and shutil.which("pipewire"):
            self.start_pipewire()
        self.server, _ = self.start("desktop", SHELLS[kind])

    def start_pipewire(self):
        """KDE before 6.8 lets nobody control the mouse where PipeWire does not run."""
        place = self.folder / "pipewire"
        place.mkdir(mode=0o700)
        self.outside["PIPEWIRE_RUNTIME_DIR"] = str(place)
        log = (self.folder / "pipewire.log").open("w")
        environment = self.outside | {"XDG_RUNTIME_DIR": str(place)}
        self.processes.append(subprocess.Popen(["pipewire"], env=environment, stdout=log, stderr=log))
        eventually((place / "pipewire-0").exists)

    def version(self) -> int:
        said = subprocess.run([SHELLS[self.kind][0], "--version"], capture_output=True, text=True, timeout=20).stdout
        return int(re.search(r"\d+", said)[0])

    def person(self) -> Person:
        until = time.monotonic() + 20
        while True:
            try:
                return Person(self.kind, self.address)
            except Exception as trouble:
                if time.monotonic() > until:
                    sys.exit(f"nobody could sit down at this desktop: {trouble}")
                time.sleep(0.2)


class AskedClicker(Clicker):
    """Tells `on_new_key` whenever a start key is used that is not the one of the run before. GNOME remembers only the latest."""

    def __init__(self, program: str, driver: str, environment: dict[str, str], on_new_key: Callable[[], None]):
        super().__init__(program, driver, environment)
        self.on_new_key = on_new_key
        self.key = "f6"

    def uses(self, key: str):
        if key != self.key:
            self.key = key
            self.on_new_key()

    def run(self, options: str | list[str], asks: bool = True) -> subprocess.Popen:
        process = super().run(options)
        if not asks:
            return process
        words = options.split() if isinstance(options, str) else options
        self.uses(words[words.index("--start-key") + 1] if "--start-key" in words else "f6")
        return process

    def drive(self, *args: str) -> subprocess.Popen:
        process = super().drive(*args)
        self.uses("f6")
        return process


class PortalTest(Test):
    def __init__(self, desktop: PortalDesktop, program: str, driver: str):
        self.desktop = desktop
        self.checks = Checks()
        self.clicker = AskedClicker(program, driver, desktop.inside, self.allow_start_key)
        self.person = desktop.person()
        if desktop.kind == "gnome":
            eventually(self.is_in_overview, 10)
            time.sleep(1)
        self.window = Window(desktop.path)
        self.sees_pointer = False
        self.tries = 0
        self.is_gnome = desktop.kind == "gnome"
        self.asks_about_keys = self.is_gnome and self.desktop.version() >= 48
        self.hears_keys = not self.is_gnome or self.asks_about_keys
        self.token = desktop.folder / ".config/bloodclicker/desktop-permission"
        self.wait_for_a_first_click()
        self.checks.that("the window of this test has the keyboard", eventually(lambda: self.window.is_focused, 10))

    def come_to_the_front(self):
        """GNOME starts with an overview of all windows, and a mouse that comes too early may never reach the screen."""
        if self.is_gnome:
            with contextlib.suppress(dbus.DBusException):
                self.show_overview(False)
        self.tries += 1
        if self.tries % 5 == 0 and not self.window.is_entered:
            self.person = self.desktop.person()
        self.person.move(500, 300)
        self.person.move(600, 400)

    def is_asked(self, seconds: float = 8) -> bool:
        """Whether a question of the desktop took the keyboard away from the window."""
        asked = eventually(lambda: not self.window.is_focused, seconds)
        if asked:
            time.sleep(0.8)
        return asked

    def is_back(self) -> bool:
        """KDE 6.3 leaves the keyboard with nobody after its question, so the person clicks on the window as anybody would."""
        self.person.move(500, 300)
        self.person.move(600, 400)
        if eventually(lambda: self.window.is_focused, 2):
            return True
        self.person.button(MIDDLE, True)
        self.person.button(MIDDLE, False)
        return eventually(lambda: self.window.is_focused, 3)

    def allow_start_key(self):
        if self.asks_about_keys:
            self.checks.that("GNOME asks about the start key", self.is_asked())
            self.person.tap(KEY_LEFTALT, KEY_A)
            self.is_back()

    def allow_clicks(self):
        if self.desktop.kind == "gnome":
            self.person.tap(KEY_LEFTALT, KEY_I)
            time.sleep(0.3)
            self.person.tap(KEY_LEFTALT, KEY_S)
        else:
            self.person.tap(KEY_ENTER)

    def first_use(self):
        checks, clicker, window = self.checks, self.clicker, self.window
        clicker.output("check")
        checks.that("asking what works opens no question", not self.is_asked(1))
        run = clicker.run("--cps 20 --clicks 5")
        self.allow_start_key()
        checks.that("the first run opens the desktop's question", self.is_asked())
        checks.that("nothing is clicked before the answer", not [s for s in window.take() if s.kind == "button"])
        self.person.tap(KEY_ESC)
        said = report(run, 10)
        self.is_back()
        checks.that("a no ends the run", said["end"] == "refused" and not self.token.exists(), said)
        checks.that("a no is not followed by another question", not self.is_asked(2))
        window.take()

        run = clicker.run("--cps 20 --clicks 5")
        checks.that("a new run asks again", self.is_asked())
        run.send_signal(signal.SIGINT)
        said = report(run, 5)
        checks.that("Ctrl+C takes the question away and clicks nothing", said["end"] == "asked" and self.is_back(), said)
        checks.that("nothing was clicked", not [s for s in window.take() if s.kind == "button"])

        run = clicker.run("--cps 20 --clicks 5")
        asked = self.is_asked()
        self.kill_portal()
        said = report(run, 10)
        checks.that("a run ends when the portal dies while its question is open", asked and said["end"] == "refused", said)
        self.is_back()

        run = clicker.run("--cps 20 --clicks 5")
        self.is_asked()
        self.allow_clicks()
        said = report(run, 10)
        self.is_back()
        window.take()
        checks.that("a yes lets it click", said["end"] == "clicks", said)
        mode = stat.S_IMODE(self.token.stat().st_mode) if self.token.exists() else None
        checks.that("the permission is kept where only this user can read it", mode == 0o600, mode and oct(mode))

        run = clicker.run("--cps 20 --clicks 5")
        asked = self.is_asked(2)
        said = report(run, 10)
        seen = strokes([s for s in window.take() if s.kind == "button"])
        checks.that("the next run does not ask", not asked and said["end"] == "clicks" and seen == pairs(LEFT, 5), (asked, said, seen))
        window.take()

    def start_keys(self, held_sets: list[tuple[str, ...]]):
        """All start keys with these modifiers. One that the desktop uses is refused, and heard once the desktop leaves it alone."""
        chords = [(code, held) for code in F_KEYS for held in held_sets]
        used = [chord for chord in chords if self.uses_itself(*chord)]
        for code, held in used:
            name = "+".join((*held, f"f{F_KEYS.index(code) + 1}"))
            self.is_refused(f"{name}, which the desktop uses,", f"--start-key {name}", "already uses")
        for code, held in used:
            self.free(code, held)
        taps = iter(range(len(chords)))

        def tap(code: int, held: tuple[str, ...]):
            locks = tuple(KEYS_THAT_LOCK.values()) if next(taps) % 2 else ()
            for lock in locks:
                self.person.tap(lock)
            self.person.tap(*(MODIFIERS[m] for m in held), code)
            for lock in locks:
                self.person.tap(lock)

        clicking = lambda: len(self.window.seen) > 5  # noqa: E731
        check_every_start_key(self.checks, self.clicker, clicking, tap, self.window.take, chords, lambda code, held: False)

    def start_keys_plain(self):
        self.start_keys([(), ("shift",)])

    def start_keys_ctrl(self):
        self.start_keys([("ctrl",), ("ctrl", "shift")])

    def start_keys_alt(self):
        self.start_keys([("alt",), ("alt", "shift")])

    def start_keys_others(self):
        chords = [(code, held) for code, held in every_chord() if code not in F_KEYS or cannot_start(code, held)]
        clicker = Clicker(self.clicker.program, self.clicker.driver, self.desktop.inside)
        clicking = lambda: len(self.window.seen) > 5  # noqa: E731
        check_every_start_key(self.checks, clicker, clicking, lambda code, held: None, self.window.take, chords, lambda code, held: True)

    def shortcuts_of_gnome(self) -> list[tuple[str, str, str]]:
        """Schema, key and value of all shortcuts of GNOME with an F key."""
        lines = []
        for schema in SCHEMAS:
            command = ["gsettings", "list-recursively", schema]
            lines += subprocess.run(command, env=self.desktop.inside, capture_output=True, text=True, timeout=10).stdout.splitlines()
        return [tuple(line.split(" ", 2)) for line in lines if re.search(r"\bF\d+'", line)]

    def users_in_kde(self, code: int, held: tuple[str, ...]) -> list[list[str]]:
        bits = {"ctrl": 0x04000000, "alt": 0x08000000, "shift": 0x02000000}
        key = 0x01000030 + F_KEYS.index(code) + sum(bits[m] for m in held)
        self.accel = dbus.Interface(
            self.person.bus.get_object("org.kde.kglobalaccel", "/kglobalaccel", introspect=False), "org.kde.KGlobalAccel"
        )
        keys = dbus.Struct([dbus.Array([key, 0, 0, 0], signature="i")])
        users = self.accel.globalShortcutsByKey(keys, dbus.Struct([dbus.Int32(0)]), signature="(ai)(i)")
        return [[str(user[i]) for i in (2, 0, 3, 1)] for user in users if user[2] != "bloodclicker"]

    def uses_itself(self, code: int, held: tuple[str, ...]) -> bool:
        if not self.is_gnome:
            return bool(self.users_in_kde(code, held))
        wanted = {*held, f"f{F_KEYS.index(code) + 1}"}
        shortcuts = [text for _, _, value in self.shortcuts_of_gnome() for text in re.findall(r"'([^']+)'", value)]
        known = [re.sub("primary|control", "ctrl", text.lower()) for text in shortcuts]
        return any(set(re.findall(r"\w+", text)) == wanted for text in known)

    def free(self, code: int, held: tuple[str, ...]):
        if self.is_gnome:
            for schema, key, value in self.shortcuts_of_gnome():
                self.set_setting(schema, key, "[]" if "[" in value else "''")
            return
        for user in self.users_in_kde(code, held):
            self.accel.setForeignShortcutKeys(user, dbus.Array([], signature="(ai)"), signature="asa(ai)")

    def slow_settings(self):
        """The program that knows GNOME's shortcuts hangs. That may hold up neither the start for long nor the start key at all."""
        if not self.is_gnome:
            return
        tools = self.desktop.folder / "tools"
        tools.mkdir()
        (tools / "gsettings").write_text("#!/bin/sh\ntrap '' TERM\nsleep 600\n")
        (tools / "gsettings").chmod(0o755)
        inside = self.clicker.environment
        self.clicker.environment = inside | {"PATH": f"{tools}:{inside['PATH']}"}
        begun = time.monotonic()
        run = self.clicker.run("--cps 20")
        going = self.until_clicking()
        took = time.monotonic() - begun
        self.checks.that("a run starts soon although gsettings hangs", going and took < 3.5, took)
        self.set_setting("org.gnome.desktop.wm.keybindings", "minimize", "['<Super>j']")
        begun = time.monotonic()
        self.tap_start_key()
        said = report(run, 8)
        took = time.monotonic() - begun
        self.checks.that("the start key is heard while gsettings hangs", said["end"] == "start_key" and took < 0.5, (said, took))
        left = eventually(lambda: subprocess.run(["pgrep", "-f", "sleep 600"], capture_output=True).returncode == 1, 2)
        self.checks.that("nothing that hangs is left behind", left)
        self.clicker.environment = inside
        self.set_setting("org.gnome.desktop.wm.keybindings", "minimize", "['<Super>h']")
        self.window.take()

    def toggle_shortcut(self):
        """The way out of docs/linux.md for a GNOME that does not pass the start key on."""
        said = json.loads(self.clicker.output("check", "--json"))
        self.checks.that("the start key is said to be unheard", said["clicks"] and not said["hears_keys"], said)
        run = self.clicker.run("--cps 20")
        going = self.until_clicking()
        self.tap_start_key()
        time.sleep(0.5)
        self.checks.that("the start key alone does nothing there", going and run.poll() is None)
        run.send_signal(signal.SIGINT)
        report(run, 5)
        self.start_shortcut_of_readme()
        self.stops_after("through the shortcut of docs/linux.md", lambda: None)
        self.portal_window()

    def start_shortcut_of_readme(self) -> subprocess.Popen:
        """The program of GNOME that runs custom shortcuts belongs to its session, which this test does not have."""
        places = [folder for folder in ("/usr/libexec", "/usr/lib") if Path(folder, "gsd-media-keys").exists()]
        daemon = subprocess.Popen([f"{places[0]}/gsd-media-keys"], env=self.desktop.inside, stderr=subprocess.DEVNULL)
        self.clicker.runs.append(daemon)
        time.sleep(2)
        self.use_custom_shortcut("bloodclicker toggle")
        time.sleep(1)
        return daemon

    def held_shortcut(self):
        """GNOME runs a shortcut again and again while its key is held. That is one press, which stops the window for good."""
        if not self.is_gnome:
            return
        daemon = self.start_shortcut_of_readme()
        app = self.open_window()
        for seconds in (0.05, 0.3, 0.7, 1.0, 1.5):
            self.person.tap(KEY_F6)
            going = eventually(self.clicks_now, 5)
            time.sleep(1)
            self.tap_start_key(seconds)
            time.sleep(0.2)
            stopped = not self.clicks_now()
            time.sleep(0.4)
            stays = not self.clicks_now()
            self.checks.that(
                f"a tap starts the window and holding the key for {seconds} s stops it",
                (going, stopped, stays) == (True,) * 3,
                (going, stopped, stays),
            )
            if not stays:
                self.clicker.toggle()
                time.sleep(1)
        for ended in (app, daemon):
            ended.terminate()
            ended.wait(5)
        self.set_setting(MEDIA_KEYS, "custom-keybindings", "[]")
        self.window.take()

    def not_installed(self):
        """GNOME asks about start keys of programs that are in the app menu, and gives the others no answer that helps."""
        if not self.is_gnome:
            return
        entry = self.desktop.folder / f".local/share/applications/{APP_ID}.desktop"
        hidden = entry.rename(self.desktop.folder / "hidden")
        time.sleep(1)
        self.is_refused("a start key without an installed program", "--start-key f9", "or with tools/install")
        hidden.rename(entry)
        time.sleep(1)

    def early_tap(self):
        """The start key counts from the first click on, also while the desktop is still being told about it."""
        ends = []
        for _ in range(12):
            run = self.clicker.run("--cps 50 --clicks 100")
            eventually(lambda: self.window.seen)
            self.person.tap(KEY_F6)
            ends.append(report(run, 8)["end"])
            self.window.take()
        self.checks.that("a tap of the start key right after the first click stops it, 12 times", ends == ["start_key"] * 12, ends)

    def changes(self):
        """What a user or the desktop may change while a run goes on."""
        person = self.person
        for name, key in KEYS_HELD.items() if self.desktop.kind == "kde" else ():
            self.stops_after(f"with {name} held", lambda: None, lambda key=key: person.tap(key, KEY_F7), "--start-key f7")
        for name, key in KEYS_THAT_LOCK.items():
            self.stops_after(f"with {name} on", lambda key=key: person.tap(key))
            person.tap(key)
        self.stops_after("with a tap that is over at once", lambda: None, self.tap_at_once)
        self.stops_after("after the keyboard layout changed", lambda: self.use_layout("de"))
        self.use_layout("us")
        self.stops_after("after the keyboard layout changed back", lambda: None)
        self.stops_when_covered("the screen is locked", lambda: self.say_locked(True), lambda: self.say_locked(False))
        if self.desktop.kind == "gnome":
            self.stops_when_covered("the overview is open", lambda: self.show_overview(True), lambda: self.show_overview(False), "--key a")

    def really_locked(self):
        run = self.clicker.run("--cps 20")
        going = self.until_clicking()
        screen = self.person.bus.get_object("org.freedesktop.ScreenSaver", "/ScreenSaver", introspect=False)
        screen.Lock(dbus_interface="org.freedesktop.ScreenSaver")
        said = report(run, 15)
        self.checks.that("a run ends by itself on a KDE that is really locked", going and said["end"] == "refused", said)

    def clashes(self):
        """The desktop uses the start key itself. Nothing may be clicked with a start key that is known to be dead."""
        self.is_refused("a mouse button as start key", "--start-key back", "Choose one of F1 to F12")
        if self.desktop.kind == "kde":
            self.is_refused("a start key that KDE uses", "--start-key ctrl+f1", "already uses")
            self.stops_after("which KDE uses only together with Ctrl", lambda: None, lambda: self.person.tap(KEY_F1), "--start-key f1")
            self.ends_when_taken(self.take_from_bloodclicker)
            self.is_refused("a start key that was given to something else", "", "already uses")
            self.give_back()
            self.stops_after("which was given back to it", lambda: None)
            return
        minimize = ("org.gnome.desktop.wm.keybindings", "minimize")
        self.set_setting(*minimize, "['<Super>h', 'F6']")
        self.is_refused("a start key that GNOME uses", "", "already uses")
        self.set_setting(*minimize, "['<Super>F6']")
        self.stops_after("which GNOME uses only together with Super", lambda: None)
        self.ends_when_taken(lambda: self.set_setting(*minimize, "['F6']"))
        self.set_setting(*minimize, "['<Super>h']")
        self.stops_after("which GNOME uses no more", lambda: None)
        self.use_custom_shortcut("gnome-calculator")
        self.is_refused("a start key with a custom shortcut on it", "", "already uses")
        self.use_custom_shortcut("bloodclicker toggle")
        run = self.clicker.run("--cps 20 --clicks 5")
        said = report(run, 8)
        self.checks.that("a custom shortcut for bloodclicker toggle is no clash", said["end"] == "clicks", said)
        self.set_setting(MEDIA_KEYS, "custom-keybindings", "[]")
        self.give_bloodclicker("F10")
        self.is_refused("a start key that was changed in the settings of GNOME", "", "such as F7 or F8")
        self.give_bloodclicker("F10", KEY_F1)
        self.is_refused("F1 where the settings of GNOME say F10", "--start-key f1", "such as F7 or F8")
        self.give_bloodclicker("F6")
        self.stops_after("which was changed back", lambda: None)
        self.window.take()
        run = self.clicker.run("--start-key f9 --cps 20 --clicks 5", asks=False)
        asked = self.is_asked()
        self.person.tap(KEY_ESC)
        complaint = run.stderr.read()
        self.is_back()
        self.checks.that("a no to the start key clicks nothing", asked and "did not let" in complaint, complaint)
        clicks = [s for s in self.window.take() if s.kind == "button"]
        self.checks.that("and nothing arrived", not clicks, clicks)

    def is_refused(self, name: str, options: str, words: str):
        self.window.take()
        run = self.clicker.run(f"--cps 20 {options}", asks=False)
        said = report(run, 8)
        complaint = run.stderr.read()
        told = said["end"] == "refused" and words in complaint
        self.checks.that(f"{name} is refused before the first click", told and not self.window.take(), (said, complaint))

    def ends_when_taken(self, take: Callable[[], None]):
        run = self.clicker.run("--cps 20")
        going = self.until_clicking()
        take()
        said = report(run, 8)
        complaint = run.stderr.read()
        told = said["end"] == "refused" and "already uses" in complaint
        self.checks.that("a run ends when the desktop gets the start key for itself", going and told, (said, complaint))

    def take_from_bloodclicker(self):
        """What the settings of KDE do when somebody gives a key of Bloodclicker to something else."""
        name = "org.kde.kglobalaccel"
        keys = dbus.Interface(self.person.bus.get_object(name, "/kglobalaccel", introspect=False), "org.kde.KGlobalAccel")
        f6 = dbus.Array([dbus.Struct([dbus.Array([0x01000035, 0, 0, 0], signature="i")])], signature="(ai)")
        none = dbus.Array([], signature="(ai)")
        other = ["somebody", "other", "Somebody", "Other"]
        keys.setForeignShortcutKeys(["bloodclicker", "start-0-64", "Bloodclicker", ""], none, signature="asa(ai)")
        keys.doRegister(other, signature="as")
        keys.setShortcutKeys(other, f6, dbus.UInt32(6), signature="asa(ai)u")
        self.give_back = lambda: keys.unRegister(other, signature="as")

    def give_bloodclicker(self, key: str, code: int = KEY_F6):
        schema = "org.gnome.settings-daemon.global-shortcuts.application"
        value = f"[('start-0-{code}', {{'shortcuts': <['{key}']>, 'description': <'Start or stop clicking'>}})]"
        self.set_setting(f"{schema}:/org/gnome/settings-daemon/global-shortcuts/{APP_ID}/", "shortcuts", value)

    def use_custom_shortcut(self, command: str):
        path = "/org/gnome/settings-daemon/plugins/media-keys/custom-keybindings/custom0/"
        custom = f"{MEDIA_KEYS}.custom-keybinding:{path}"
        self.set_setting(custom, "name", "Mine")
        self.set_setting(custom, "command", command)
        self.set_setting(custom, "binding", "F6")
        self.set_setting(MEDIA_KEYS, "custom-keybindings", f"['{path}']")

    def set_setting(self, schema: str, key: str, value: str):
        self.ask_shell("gsettings", "set", schema, key, value)
        time.sleep(0.3)

    def tap_at_once(self):
        self.person.key(KEY_F6, True)
        self.person.key(KEY_F6, False)

    def use_layout(self, name: str):
        if self.desktop.kind == "gnome":
            self.ask_shell("gsettings", "set", "org.gnome.desktop.input-sources", "sources", f"[('xkb', '{name}')]")
        else:
            (self.desktop.folder / ".config/kxkbrc").write_text(f"[Layout]\nLayoutList={name}\nUse=true\n")
            self.ask_shell("dbus-send", "--session", "--type=signal", "/Layouts", "org.kde.keyboard.reloadConfig")
        time.sleep(0.5)

    def ask_shell(self, *command: str):
        said = subprocess.run(command, env=self.desktop.inside, capture_output=True, text=True, timeout=10)
        if said.returncode:
            print(f"note  {' '.join(command)}: {said.stdout.strip()} {said.stderr.strip()}")

    def say_locked(self, is_on: bool):
        """What the lock screen tells everybody. The desktops of this test have none, so the test says it."""
        name, path = ("org.gnome.ScreenSaver", "/org/gnome/ScreenSaver")
        if self.desktop.kind == "kde":
            name, path = ("org.freedesktop.ScreenSaver", "/ScreenSaver")
        news = SignalMessage(path, name, "ActiveChanged")
        news.append(is_on, signature="b")
        self.person.bus.send_message(news)
        self.person.bus.flush()

    def is_in_overview(self) -> bool:
        """GNOME has started once it shows its overview."""
        with contextlib.suppress(dbus.DBusException):
            shell = self.person.bus.get_object("org.gnome.Shell", "/org/gnome/Shell", introspect=False)
            return bool(shell.Get("org.gnome.Shell", "OverviewActive", dbus_interface="org.freedesktop.DBus.Properties"))
        return False

    def show_overview(self, is_on: bool):
        shell = self.person.bus.get_object("org.gnome.Shell", "/org/gnome/Shell", introspect=False)
        shell.Set(
            "org.gnome.Shell", "OverviewActive", dbus.Boolean(is_on, variant_level=1), dbus_interface="org.freedesktop.DBus.Properties"
        )

    def stops_when_covered(self, name: str, cover: Callable[[], None], uncover: Callable[[], None], options: str = ""):
        """The desktop keeps the start key to itself then, so the run has to end without it."""
        run = self.clicker.run(f"--cps 20 {options}")
        going = self.until_clicking()
        cover()
        said = report(run, 15)
        uncover()
        self.is_back()
        self.checks.that(f"a run ends by itself when {name}", going and said["end"] == "refused", said)
        self.stops_after(f"after {name} no more", lambda: None)

    def two_at_once(self):
        """GNOME gives a key to one program only, so the Bloodclicker that hears it tells the others."""
        first, second = self.clicker.run("--cps 20"), self.clicker.run("--cps 20")
        going = eventually(lambda: len(self.window.seen) > 20)
        self.person.tap(KEY_F6)
        ends = [report(run, 5)["end"] for run in (first, second)]
        self.checks.that("the start key stops every Bloodclicker that runs", going and ends == ["start_key"] * 2, ends)
        self.window.take()

    def killed(self):
        run = self.clicker.drive("hold")
        held = eventually(lambda: strokes(self.window.seen) == [(LEFT, True)])
        run.kill()
        let_go = eventually(lambda: strokes(self.window.seen) == pairs(LEFT, 1), 2)
        self.checks.that("SIGKILL lets go of a held button", held and let_go, strokes(self.window.take()))
        self.person.tap(KEY_F6)
        given_back = eventually(lambda: strokes(self.window.seen) == pairs(KEY_F6, 1), 2)
        self.checks.that("windows get the start key again after SIGKILL", given_back, strokes(self.window.take()))
        if self.desktop.kind == "kde":
            self.others_leave()

    def others_leave(self):
        """KDE knows all Bloodclickers as one program, so one that leaves must not take the start key from the rest."""
        for name in ("ended", "was killed"):
            first, second = self.clicker.run("--cps 20"), self.clicker.run("--cps 20")
            eventually(lambda: len(self.window.seen) > 20)
            if name == "ended":
                first.terminate()
            else:
                first.kill()
            first.wait(5)
            time.sleep(1.5)
            self.person.tap(KEY_F6)
            said = report(second, 4)
            self.checks.that(f"the start key still works after another Bloodclicker {name}", said["end"] == "start_key", said)
            self.window.take()

    def kill_portal(self):
        subprocess.run(["pkill", "-f", "/usr/lib.*/xdg-desktop-portal"], check=False)

    def lose_session(self) -> int:
        """Closes every session for shortcuts at GNOME's side, while the permission to click stays."""
        top = "/org/freedesktop/portal/desktop/session"
        backend = "org.freedesktop.impl.portal.desktop.gnome"
        closed = 0
        for owner in self.children(backend, top):
            for name in self.children(backend, f"{top}/{owner}"):
                session = self.person.bus.get_object(backend, f"{top}/{owner}/{name}", introspect=False)
                session.Close(dbus_interface="org.freedesktop.impl.portal.Session")
                closed += 1
        return closed

    def children(self, owner: str, path: str) -> list[str]:
        thing = self.person.bus.get_object(owner, path, introspect=False)
        tree = ElementTree.fromstring(str(thing.Introspect(dbus_interface="org.freedesktop.DBus.Introspectable")))
        return [node.get("name") for node in tree.findall("node")]

    def portal_stays_away(self):
        """Without the portal nobody could stop a run, so an open window must not click."""
        until = time.monotonic() + 12
        self.kill_portal()
        told = self.clicker.toggle()
        clicked = False
        while time.monotonic() < until:
            self.kill_portal()
            time.sleep(0.05)
            clicked |= bool(self.window.seen)
        self.checks.that("nothing clicks while the start key cannot be heard", told == 0 and not clicked)
        time.sleep(4)
        if self.clicks_now():
            self.clicker.toggle()

    def clicks_now(self) -> bool:
        self.window.take()
        time.sleep(0.4)
        return bool(self.window.take())

    def open_window(self) -> subprocess.Popen:
        home = self.desktop.folder / "settings"
        (home / "bloodclicker").mkdir(parents=True, exist_ok=True)
        (home / "bloodclicker/profiles.json").write_text(json.dumps({"profiles": [{"name": "Clicking", "amount": 20.0}]}))
        shutil.copy(self.token, home / "bloodclicker/desktop-permission")
        settings = {"XDG_CONFIG_HOME": str(home), "XDG_DATA_HOME": str(home)}
        app = subprocess.Popen([self.clicker.program], env=self.desktop.inside | settings)
        self.clicker.runs.append(app)
        time.sleep(4)
        self.person.move(20, 780)
        self.checks.that("the start key starts and stops the open window", self.key_works())
        return app

    def portal_window(self):
        app = self.open_window()
        app.terminate()
        app.wait(5)
        self.window.take()

    def icon(self):
        """GNOME finds the name and the icon of the window in the file for the app menu."""
        if not self.is_gnome:
            return
        app = self.open_window()
        self.kill_portal()
        self.person.bus.request_name("org.freedesktop.impl.portal.desktop.gnome", dbus.bus.NAME_FLAG_REPLACE_EXISTING)
        shell = self.person.bus.get_object("org.gnome.Shell.Introspect", "/org/gnome/Shell/Introspect", introspect=False)
        apps = [str(name) for name in shell.GetRunningApplications(dbus_interface="org.gnome.Shell.Introspect")]
        self.person.bus.release_name("org.freedesktop.impl.portal.desktop.gnome")
        self.checks.that("GNOME knows which app the window belongs to", f"{APP_ID}.desktop" in apps, apps)
        app.terminate()
        app.wait(5)
        self.window.take()

    def portal_restarted(self):
        """A window of Bloodclicker stays open while the programs that pass on the start key come and go."""
        app = self.open_window()
        for name, pattern in RESTARTS[self.desktop.kind]:
            subprocess.run(["pkill", "-f", pattern], check=False)
            time.sleep(4)
            self.checks.that(f"the start key still works after {name} restarted", self.key_works())
            told = self.clicker.toggle()
            going = eventually(self.clicks_now, 8)
            self.person.tap(KEY_F6)
            time.sleep(0.3)
            stopped = not self.clicks_now()
            self.checks.that(
                f"and it stops a run started another way after {name} restarted",
                (told, going, stopped) == (0, True, True),
                (told, going, stopped),
            )
            if not stopped:
                self.clicker.toggle()
        if self.desktop.kind == "gnome":
            self.person.tap(KEY_F6)
            going = eventually(self.clicks_now, 8)
            closed = self.lose_session()
            time.sleep(3)
            self.person.tap(KEY_F6)
            time.sleep(0.5)
            self.checks.that(
                "the start key stops a run after GNOME closed its sessions", going and closed and not self.clicks_now(), closed
            )
        if self.desktop.kind == "gnome":
            self.portal_stays_away()
        self.checks.that("and the start key works again afterwards", self.key_works())
        app.terminate()
        app.wait(5)
        self.window.take()

    def key_works(self) -> bool:
        self.person.tap(KEY_F6)
        going = eventually(self.clicks_now, 8)
        self.person.tap(KEY_F6)
        time.sleep(0.3)
        return going and not self.clicks_now()

    def portal_gone(self):
        run = self.clicker.run("--every 5s --hold 95")
        held = eventually(lambda: strokes(self.window.seen) == [(LEFT, True)])
        self.kill_portal()
        said = report(run, 15)
        seen = strokes(self.window.take())
        self.checks.that(
            "it stops, with the button up, when the permission is gone",
            held and said["end"] == "refused" and seen == pairs(LEFT, 1),
            (said, seen),
        )
        run = self.clicker.run("--cps 20 --clicks 3")
        said = report(run, 20)
        self.checks.that("the next run gets the permission back without a question", said["end"] == "clicks", said)
        self.window.take()


USUAL = [
    "clicks",
    "places",
    "start_key",
    "early_tap",
    "changes",
    "clashes",
    "slow_settings",
    "held_shortcut",
    "icon",
    "not_installed",
    "two_at_once",
    "killed",
    "leaving",
    "paused",
    "speed",
    "portal_restarted",
    "portal_gone",
    "desktop_gone",
]
WITHOUT_START_KEY = ["clicks", "places", "leaving", "toggle_shortcut", "held_shortcut", "speed", "desktop_gone"]


class KernelTest(PortalTest):
    """The user may write to /dev/uinput, so the clicks go to the kernel and need no permission. The start key still does."""

    def __init__(self, desktop: PortalDesktop, program: str, driver: str):
        super().__init__(desktop, program, driver)
        self.witness = Witness("/dev/host-input", goes_first=False)

    def presses(self) -> list[int]:
        return [s.at_ns for s in self.witness.seen if s.type == 1 and s.code == LEFT and s.value == 1]

    def is_up(self) -> bool:
        return [s.value for s in self.witness.seen if s.type == 1 and s.code == LEFT][-1:] != [1]

    def answered(self, name: str, answer: Callable[[subprocess.Popen], object], end: str):
        """GNOME offers no way to take a question back, so after Ctrl+C the person closes it."""
        self.witness.take()
        run = self.clicker.run("--cps 20", asks=False)
        asked = self.is_asked()
        time.sleep(2)
        before = self.presses()
        begun = time.monotonic()
        answer(run)
        said = report(run, 8)
        took = time.monotonic() - begun
        if not self.is_back():
            self.person.tap(KEY_ESC)
        self.checks.that("the question can be closed", self.is_back())
        self.checks.that("the kernel gets no click while GNOME asks about the start key", asked and not before, (asked, len(before)))
        self.checks.that(
            f"{name} ends the run at once without a click", said["end"] == end and took < 2 and not self.presses(), (said, took)
        )

    def stops_from_first_click(self, name: str):
        run = self.clicker.run("--cps 50", asks=False)
        going = eventually(self.presses, 5)
        self.tap_start_key()
        said = report(run, 5)
        time.sleep(0.1)
        self.checks.that(
            f"the start key stops a run {name}", going and said["end"] == "start_key" and self.is_up(), (said, len(self.presses()))
        )
        self.witness.take()

    def everything(self):
        said = json.loads(self.clicker.output("check", "--json"))
        self.checks.that("it may click and hear the start key", said["clicks"] and said["hears_keys"], said)
        if self.asks_about_keys:
            self.answered("Escape", lambda run: self.person.tap(KEY_ESC), "refused")
            self.answered("Ctrl+C", lambda run: run.send_signal(signal.SIGINT), "asked")
            self.answered_yes()
        for i in range(12):
            self.stops_from_first_click(f"at its first click ({i + 1})")
        focused = self.is_back()
        run = self.clicker.run("--cps 20 --clicks 5", asks=False)
        asked = self.is_asked(2)
        said = report(run, 5)
        passed = focused and not asked and said["end"] == "clicks" and len(self.presses()) == 5
        self.checks.that("nothing else is asked", passed, (focused, asked, said))
        self.witness.take()
        self.is_refused("a letter as start key", "--start-key a", "Choose one of F1 to F12")
        self.checks.that("and the kernel got no click", not self.presses(), len(self.presses()))
        if self.is_gnome:
            self.loses_ears()
        run = self.clicker.run("--every 5s --hold 95", asks=False)
        held = eventually(self.presses, 5)
        run.send_signal(signal.SIGINT)
        said = report(run, 5)
        time.sleep(0.1)
        self.checks.that("Ctrl+C lets go of a held button", held and said["end"] == "asked" and self.is_up(), said)

    def answered_yes(self):
        self.witness.take()
        run = self.clicker.run("--cps 50", asks=False)
        asked = self.is_asked()
        before = self.presses()
        self.person.tap(KEY_LEFTALT, KEY_A)
        going = eventually(self.presses, 5)
        self.tap_start_key()
        said = report(run, 5)
        self.is_back()
        passed = asked and not before and going and said["end"] == "start_key" and self.is_up()
        self.checks.that(
            "after Add it clicks, and the start key stops it from the first click on", passed, (asked, len(before), going, said)
        )
        self.witness.take()

    def loses_ears(self):
        """The program that passes on the start key dies in the middle of a run."""
        run = self.clicker.run("--cps 20", asks=False)
        going = eventually(self.presses, 5)
        self.kill_portal()
        time.sleep(4)
        self.tap_start_key()
        said = report(run, 15)
        self.checks.that(
            "a run that lost the start key can be stopped or ends by itself", going and said["end"] in ("start_key", "refused"), said
        )
        self.checks.that("with the button up", self.is_up())
        time.sleep(2)
        self.witness.take()
        self.stops_from_first_click("after that")


def main():
    gc.disable()
    kind, program, driver = sys.argv[1:4]
    parts = sys.argv[4:] or USUAL
    signal.signal(signal.SIGINT, signal.default_int_handler)
    if parts == ["kernel"]:
        if os.environ.get("BLOODCLICKER_THROWAWAY_MACHINE") != "yes":
            sys.exit("This clicks on the whole computer. Run it only in a throwaway sandbox: tools/test-boat")
        visit(kind, program, driver, parts).finish()
    checks = visit(kind, program, driver, parts)
    if kind == "kde" and not sys.argv[4:]:
        checks.failures += visit(kind, program, driver, ["really_locked"]).failures
    checks.finish()


def visit(kind: str, program: str, driver: str, parts: list[str]) -> Checks:
    with tempfile.TemporaryDirectory(prefix="bc", dir="/tmp", ignore_cleanup_errors=True) as folder:
        desktop = PortalDesktop(kind, Path(folder))
        try:
            refuse_where_somebody_works(desktop, may_reach_kernel=parts == ["kernel"])
            test = (KernelTest if parts == ["kernel"] else PortalTest)(desktop, program, driver)
            try:
                if parts == ["kernel"]:
                    test.everything()
                    return test.checks
                if parts is USUAL and not test.hears_keys:
                    parts = WITHOUT_START_KEY
                for part in ("first_use", *parts):
                    getattr(test, part)()
            finally:
                test.clicker.stop_all()
                if parts == ["kernel"]:
                    test.witness.close()
        finally:
            if os.environ.get("BLOODCLICKER_LOGS"):
                for log in Path(folder).glob("*.log"):
                    print(f"-- {log.name}\n{log.read_text(errors='replace')[-6000:]}")
            desktop.stop()
    return test.checks


if __name__ == "__main__":
    main()
