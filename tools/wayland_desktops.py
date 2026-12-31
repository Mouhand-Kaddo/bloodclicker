"""Starts a Hyprland or a sway of its own, without a screen, that shares nothing with a desktop somebody is using."""

import os
import subprocess
import sys
import time
from pathlib import Path

from wayland_door import open_door

LEFT_OUT = (
    "DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET", "HYPRLAND_INSTANCE_SIGNATURE", "HYPRLAND_CMD", "SWAYSOCK", "I3SOCK",
    "NOTIFY_SOCKET", "XDG_SESSION_ID", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "XDG_CURRENT_DESKTOP",
)  # fmt: skip
HYPRLAND_CONFIG = """
hl.config({ misc = { disable_hyprland_logo = true, disable_splash_rendering = true }, animations = { enabled = false },
            general = { border_size = 0, gaps_in = 0, gaps_out = 0 }, decoration = { rounding = 0 },
            ecosystem = { no_update_news = true, no_donation_nag = true }, xwayland = { enabled = false } })
hl.monitor({ output = "", mode = "1280x800", position = "0x0", scale = 1 })
hl.define_submap("resize", function() hl.bind("escape", hl.dsp.submap("reset")) end)
"""
SWAY_CONFIG = """
output * resolution 1280x800 position 0 0
default_border none
xwayland disable
mode "resize" bindsym Escape mode default
mode "odd; (l)ock, it's $HOME" bindsym Escape mode default
mode "it's "'"'"quoted" bindsym Escape mode default
"""


class Desktop:
    def __init__(self, kind: str, folder: Path):
        self.kind = kind
        self.folder = folder
        self.processes: list[subprocess.Popen] = []
        kept = {name: value for name, value in os.environ.items() if name not in LEFT_OUT}
        self.outside = kept | {"HOME": str(folder), "DBUS_SESSION_BUS_ADDRESS": "unix:path=/nonexistent"}
        self.server = self.start_hyprland() if kind == "hyprland" else self.start_sway("desktop", "pixman")

    def start(self, name: str, command: list[str], **settings: str) -> tuple[subprocess.Popen, Path]:
        runtime = self.folder / name
        runtime.mkdir(mode=0o700)
        log = (self.folder / f"{name}.log").open("w")
        environment = self.outside | {"XDG_RUNTIME_DIR": str(runtime)} | settings
        process = subprocess.Popen(command, env=environment, stdout=log, stderr=log)
        self.processes.append(process)
        until = time.monotonic() + 15
        while not list(runtime.glob("wayland-?")):
            if process.poll() is not None or time.monotonic() > until:
                self.stop()
                sys.exit(f"{name} did not start:\n{(self.folder / f'{name}.log').read_text()[-3000:]}")
            time.sleep(0.05)
        self.path = str(next(iter(runtime.glob("wayland-?"))))
        self.inside = self.outside | {"XDG_RUNTIME_DIR": str(runtime), "WAYLAND_DISPLAY": Path(self.path).name}
        return process, runtime

    def start_sway(self, name: str, renderer: str) -> subprocess.Popen:
        config = self.folder / "sway.conf"
        config.write_text(SWAY_CONFIG)
        settings = {"WLR_BACKENDS": "headless", "WLR_RENDERER": renderer, "WLR_RENDERER_ALLOW_SOFTWARE": "1"}
        process, runtime = self.start(name, ["sway", "-c", str(config)], **settings)
        self.inside["SWAYSOCK"] = str(next(iter(runtime.glob("sway-ipc.*.sock"))))
        return process

    def start_hyprland(self) -> subprocess.Popen:
        config = self.folder / "hyprland.lua"
        config.write_text(HYPRLAND_CONFIG)
        command = ["Hyprland", "--config", str(config)]
        quiet = {"HYPRLAND_NO_SD_VARS": "1", "HYPRLAND_NO_SD_NOTIFY": "1", "HYPRLAND_NO_SD_TARGET": "1", "HYPRLAND_NO_RT": "1"}
        self.outside["NODEVICE_SELECT"] = "1"
        if screen := os.environ.get("BLOODCLICKER_TEST_SCREEN"):
            process, runtime = self.start("desktop", command, AQ_DRM_DEVICES=screen, LIBSEAT_BACKEND="seatd", **quiet)
        else:
            self.start_sway("around", "gles2")
            no_seat = {"LIBSEAT_BACKEND": "seatd", "SEATD_SOCK": "/nonexistent"}
            door = str(self.folder / "door")
            open_door(door, self.path)
            process, runtime = self.start("desktop", command, WAYLAND_DISPLAY=door, **no_seat, **quiet)
            self.inside.pop("SWAYSOCK", None)
        self.inside["HYPRLAND_INSTANCE_SIGNATURE"] = next(iter((runtime / "hypr").iterdir())).name
        return process

    def focus(self, pid: int):
        focus = f'hl.dsp.focus({{ window = "pid:{pid}" }})'
        command = ["hyprctl", "dispatch", focus] if self.kind == "hyprland" else ["swaymsg", f"[pid={pid}] focus"]
        subprocess.run(command, env=self.inside, capture_output=True, timeout=10)

    def tell(self, *words: str):
        command = ["hyprctl", *words] if self.kind == "hyprland" else ["swaymsg", "--", *words]
        said = subprocess.run(command, env=self.inside, capture_output=True, text=True, timeout=10)
        if said.returncode or "error" in said.stdout.lower():
            print(f"note  {' '.join(command)}: {said.stdout.strip()} {said.stderr.strip()}")

    def enter_mode(self, name: str):
        if self.kind == "hyprland":
            self.tell("dispatch", f'hl.dsp.submap("{"reset" if name == "default" else name}")')
        else:
            self.tell("mode", '"' + name.replace('"', """"'"'\"""") + '"')

    def reload(self):
        command = ["hyprctl", "reload"] if self.kind == "hyprland" else ["swaymsg", "reload"]
        subprocess.run(command, env=self.inside, check=True, capture_output=True, timeout=10)

    def stop(self):
        for process in reversed(self.processes):
            process.terminate()
            try:
                process.wait(5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
