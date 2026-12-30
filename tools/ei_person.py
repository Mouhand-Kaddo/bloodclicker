"""Someone at a mouse and keyboard on KDE or GNOME, who can also press the buttons of the desktop's own questions.

The person comes in through doors that only the desktop's own programs should use, and that Bloodclicker leaves alone.
"""

import select
import socket
import struct
import threading
import time

import dbus

SENDER = 2
NEEDED = ("connection", "callback", "pingpong", "seat", "device", "pointer", "pointer_absolute", "button", "keyboard")
HEADER = struct.Struct("QII")


def text(value: str) -> bytes:
    data = value.encode() + b"\0"
    return struct.pack("I", len(data)) + data + bytes(-len(data) % 4)


def read_text(body: bytes, at: int) -> str:
    size = struct.unpack_from("I", body, at)[0]
    return body[at + 4 : at + 3 + size].decode()


def door_of_kde(bus: dbus.Bus) -> int:
    kwin = dbus.Interface(bus.get_object("org.kde.KWin", "/org/kde/KWin/EIS/RemoteDesktop"), "org.kde.KWin.EIS.RemoteDesktop")
    fd, _ = kwin.connectToEIS(3)
    return fd.take()


def door_of_gnome(bus: dbus.Bus) -> int:
    name = "org.gnome.Mutter.RemoteDesktop"
    path = dbus.Interface(bus.get_object(name, "/org/gnome/Mutter/RemoteDesktop"), name).CreateSession()
    session = dbus.Interface(bus.get_object(name, path), f"{name}.Session")
    session.Start()
    return session.ConnectToEIS(dbus.Dictionary({"device-types": dbus.UInt32(3)}, signature="sv")).take()


class Person:
    def __init__(self, kind: str, address: str):
        self.bus = dbus.bus.BusConnection(address)
        self.socket = socket.socket(fileno=door_of_kde(self.bus) if kind == "kde" else door_of_gnome(self.bus))
        self.sending = threading.Lock()
        self.unread = b""
        self.serial = 0
        self.sequence = 0
        self.connection = self.seat = 0
        self.capabilities = 0
        self.devices: dict[int, dict[str, int]] = {}
        self.awake: set[int] = set()
        until = time.monotonic() + 5
        while not all(self.device_with(part) for part in ("pointer_absolute", "button", "keyboard")):
            if time.monotonic() > until:
                raise TimeoutError("the desktop gave the person no mouse and keyboard")
            self.receive(0.1)
        threading.Thread(target=self.stay, daemon=True).start()

    def stay(self):
        try:
            while True:
                self.receive(1)
        except OSError:
            return

    def send(self, thing: int, opcode: int, body: bytes = b""):
        with self.sending:
            self.socket.sendall(HEADER.pack(thing, HEADER.size + len(body), opcode) + body)

    def receive(self, patience: float):
        if not select.select([self.socket], [], [], patience)[0]:
            return
        data, _, _, _ = socket.recv_fds(self.socket, 1 << 16, 8)
        if not data:
            raise ConnectionError("the desktop closed the door")
        self.unread += data
        while len(self.unread) >= HEADER.size:
            thing, size, opcode = HEADER.unpack_from(self.unread)
            if len(self.unread) < size:
                break
            self.hear(thing, opcode, self.unread[HEADER.size : size])
            self.unread = self.unread[size:]

    def hear(self, thing: int, opcode: int, body: bytes):
        if thing == 0:
            self.shake_hands(opcode, body)
        elif thing == self.connection:
            if opcode == 1:
                self.seat = struct.unpack_from("Q", body)[0]
            if opcode == 3:
                self.send(struct.unpack_from("Q", body)[0], 0, struct.pack("Q", 0))
        elif thing == self.seat:
            if opcode == 2 and read_text(body, 8)[3:] in ("pointer", "pointer_absolute", "button", "keyboard"):
                self.capabilities |= struct.unpack_from("Q", body)[0]
            if opcode == 3:
                self.send(self.seat, 1, struct.pack("Q", self.capabilities))
            if opcode == 4:
                self.devices[struct.unpack_from("Q", body)[0]] = {}
        elif thing in self.devices:
            self.hear_device(thing, opcode, body)

    def shake_hands(self, opcode: int, body: bytes):
        if opcode == 0:
            self.send(0, 0, struct.pack("I", 1))
            self.send(0, 2, struct.pack("I", SENDER))
            self.send(0, 3, text("person"))
            for name in NEEDED:
                self.send(0, 4, text(f"ei_{name}") + struct.pack("I", 1))
            self.send(0, 1)
        if opcode == 2:
            self.serial, self.connection = struct.unpack_from("=IQ", body)

    def hear_device(self, device: int, opcode: int, body: bytes):
        if opcode == 0:
            del self.devices[device]
            self.awake.discard(device)
        if opcode == 5:
            self.devices[device][read_text(body, 8)[3:]] = struct.unpack_from("Q", body)[0]
        if opcode in (7, 8):
            self.serial = struct.unpack_from("I", body)[0]
            self.awake.discard(device)
        if opcode == 7:
            self.sequence += 1
            self.send(device, 1, struct.pack("II", self.serial, self.sequence))
            self.awake.add(device)

    def device_with(self, part: str) -> tuple[int, int] | None:
        return next(((device, parts[part]) for device, parts in list(self.devices.items()) if device in self.awake and part in parts), None)

    def do(self, part: str, body: bytes):
        device, thing = self.device_with(part)
        self.send(thing, 1, body)
        self.send(device, 3, struct.pack("=IQ", self.serial, time.monotonic_ns() // 1000))

    def move(self, x: int, y: int):
        self.do("pointer_absolute", struct.pack("ff", x, y))

    def button(self, code: int, down: bool):
        self.do("button", struct.pack("II", code, down))

    def key(self, code: int, down: bool, modifiers: int = 0):
        self.do("keyboard", struct.pack("II", code, down))

    def tap(self, *codes: int):
        for down, order in ((True, codes), (False, codes[::-1])):
            for code in order:
                self.key(code, down)
                time.sleep(0.03)
