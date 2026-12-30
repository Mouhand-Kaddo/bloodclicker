"""A Wayland client in plain Python: a window that writes down what it is sent, and a person who points and types."""

import array
import mmap
import os
import socket
import struct
import threading
import time
from dataclasses import dataclass

POINTER, KEYBOARD = 1, 2
UNASKED_SIZE = (1280, 800)
KEYMAP = (
    b'xkb_keymap { xkb_keycodes { include "evdev+aliases(qwerty)" }; xkb_types { include "complete" }; '
    b'xkb_compat { include "complete" }; xkb_symbols { include "pc+us+inet(evdev)" }; };\0'
)


@dataclass
class Seen:
    kind: str
    code: int
    down: bool
    at_ns: int
    x: float
    y: float


def text(value: str) -> bytes:
    data = value.encode() + b"\0"
    return struct.pack("I", len(data)) + data + bytes(-len(data) % 4)


def numbers(*values: int) -> bytes:
    return b"".join(struct.pack("I", value & 0xFFFFFFFF) for value in values)


class Connection:
    def __init__(self, path: str):
        self.socket = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.socket.settimeout(10)
        self.socket.connect(path)
        self.server = struct.unpack("3i", self.socket.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, 12))[0]
        self.last_id = 1
        self.unread = b""
        self.globals: dict[str, tuple[int, int]] = {}
        self.handlers = {1: self.hear_display}
        self.sending = threading.Lock()
        self.registry = self.new(self.hear_registry)
        self.send(1, 1, numbers(self.registry))
        self.round_trip()

    def new(self, handler=None) -> int:
        self.last_id += 1
        self.handlers[self.last_id] = handler or (lambda opcode, body: None)
        return self.last_id

    def send(self, thing: int, opcode: int, body: bytes = b"", fd: int | None = None):
        message = struct.pack("II", thing, (len(body) + 8) << 16 | opcode) + body
        attached = [(socket.SOL_SOCKET, socket.SCM_RIGHTS, array.array("i", [fd]))] if fd is not None else []
        with self.sending:
            self.socket.sendmsg([message], attached)

    def bind(self, interface: str, version: int, handler=None) -> int:
        name, offered = self.globals[interface]
        thing = self.new(handler)
        self.send(self.registry, 0, numbers(name) + text(interface) + numbers(min(version, offered), thing))
        return thing

    def hear_display(self, opcode: int, body: bytes):
        if opcode == 0:
            raise ConnectionError(body[12:].decode(errors="replace"))

    def hear_registry(self, opcode: int, body: bytes):
        if opcode == 0:
            name, size = struct.unpack_from("II", body)
            self.globals[body[8 : 7 + size].decode()] = (name, struct.unpack_from("I", body, len(body) - 4)[0])

    def receive(self):
        data, control, _, _ = self.socket.recvmsg(1 << 16, socket.CMSG_SPACE(64))
        if not data:
            raise ConnectionError("the desktop closed the connection")
        for _, _, fds in control:
            for (fd,) in struct.iter_unpack("i", fds):
                os.close(fd)
        self.unread += data
        at = 0
        while len(self.unread) - at >= 8:
            thing, size = struct.unpack_from("II", self.unread, at)
            if len(self.unread) - at < size >> 16:
                break
            self.handlers[thing](size & 0xFFFF, self.unread[at + 8 : at + (size >> 16)])
            at += size >> 16
        self.unread = self.unread[at:]

    def round_trip(self):
        answered = []
        self.send(1, 0, numbers(self.new(lambda opcode, body: answered.append(True))))
        while not answered:
            self.receive()


class Window(Connection):
    """A full-screen window of another program."""

    def __init__(self, path: str):
        self.seen: list[Seen] = []
        self.at = (-1.0, -1.0)
        self.size = self.asked_size = (0, 0)
        self.devices = 0
        self.is_focused = False
        self.is_entered = False
        super().__init__(path)
        compositor = self.bind("wl_compositor", 4)
        self.shm = self.bind("wl_shm", 1)
        self.shell = self.bind("xdg_wm_base", 1, self.hear_shell)
        self.seat = self.bind("wl_seat", 5, self.hear_seat)
        self.surface = self.new()
        self.send(compositor, 0, numbers(self.surface))
        self.role = self.new(self.hear_role)
        self.send(self.shell, 2, numbers(self.role, self.surface))
        self.toplevel = self.new(self.hear_toplevel)
        self.send(self.role, 1, numbers(self.toplevel))
        self.send(self.toplevel, 11, numbers(0))
        self.send(self.surface, 6)
        self.round_trip()
        while self.size == (0, 0):
            self.receive()
        self.round_trip()
        self.socket.settimeout(None)
        threading.Thread(target=self.watch, daemon=True).start()

    def watch(self):
        try:
            while True:
                self.receive()
        except OSError:
            return

    def hear_shell(self, opcode: int, body: bytes):
        self.send(self.shell, 3, body[:4])

    def hear_toplevel(self, opcode: int, body: bytes):
        if opcode == 0:
            self.asked_size = struct.unpack_from("ii", body)

    def hear_role(self, opcode: int, body: bytes):
        self.send(self.role, 4, body[:4])
        wanted = self.asked_size if min(self.asked_size) > 0 else UNASKED_SIZE
        if wanted != self.size:
            self.size = wanted
            self.paint()

    def paint(self):
        width, height = self.size
        size = width * height * 4
        fd = os.memfd_create("witness")
        os.ftruncate(fd, size)
        with mmap.mmap(fd, size) as pixels:
            pixels.write(b"\x40\x20\x20\xff" * (width * height))
        pool = self.new()
        self.send(self.shm, 0, numbers(pool, size), fd)
        buffer = self.new()
        self.send(pool, 0, numbers(buffer, 0, width, height, width * 4, 0))
        self.send(self.surface, 1, numbers(buffer, 0, 0))
        self.send(self.surface, 2, numbers(0, 0, width, height))
        self.send(self.surface, 6)
        os.close(fd)

    def hear_seat(self, opcode: int, body: bytes):
        if opcode != 0:
            return
        fresh = struct.unpack("I", body)[0] & ~self.devices
        self.devices |= fresh
        if fresh & POINTER:
            self.send(self.seat, 0, numbers(self.new(self.hear_pointer)))
        if fresh & KEYBOARD:
            self.send(self.seat, 1, numbers(self.new(self.hear_keyboard)))

    def hear_pointer(self, opcode: int, body: bytes):
        now = time.monotonic_ns()
        if opcode in (0, 2):
            x, y = struct.unpack_from("ii", body, 8 if opcode == 0 else 4)
            self.at = (x / 256, y / 256)
        if opcode in (0, 1):
            self.is_entered = opcode == 0
        if opcode == 3:
            _, _, code, state = struct.unpack("4I", body)
            self.seen.append(Seen("button", code, state == 1, now, *self.at))

    def hear_keyboard(self, opcode: int, body: bytes):
        if opcode in (1, 2):
            self.is_focused = opcode == 1
        if opcode == 3:
            _, _, code, state = struct.unpack("4I", body)
            self.seen.append(Seen("key", code, state == 1, time.monotonic_ns(), *self.at))

    def take(self) -> list[Seen]:
        time.sleep(0.15)
        seen, self.seen = self.seen, []
        return seen


class Person(Connection):
    """Someone at a mouse and keyboard of their own."""

    def __init__(self, path: str, size: tuple[int, int]):
        super().__init__(path)
        self.screen = size
        seat = self.bind("wl_seat", 1)
        mice, keyboards = self.bind("zwlr_virtual_pointer_manager_v1", 1), self.bind("zwp_virtual_keyboard_manager_v1", 1)
        self.mouse = self.new()
        self.send(mice, 0, numbers(seat, self.mouse))
        self.keyboard = self.new()
        self.send(keyboards, 0, numbers(seat, self.keyboard))
        fd = os.memfd_create("keymap")
        os.write(fd, KEYMAP)
        self.send(self.keyboard, 0, numbers(1, len(KEYMAP)), fd)
        os.close(fd)
        self.round_trip()

    def now(self) -> int:
        return time.monotonic_ns() // 1_000_000

    def move(self, x: int, y: int):
        width, height = self.screen
        self.send(self.mouse, 1, numbers(self.now(), 2 * x + 1, 2 * y + 1, 2 * width, 2 * height))
        self.send(self.mouse, 4)
        self.round_trip()

    def button(self, code: int, down: bool):
        self.send(self.mouse, 2, numbers(self.now(), code, down))
        self.send(self.mouse, 4)
        self.round_trip()

    def key(self, code: int, down: bool, modifiers: int = 0):
        self.send(self.keyboard, 1, numbers(self.now(), code, down))
        self.send(self.keyboard, 2, numbers(modifiers, 0, 0, 0))
        self.round_trip()
