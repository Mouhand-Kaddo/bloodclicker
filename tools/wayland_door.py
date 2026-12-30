"""Lets Hyprland run inside a sway that is a little too old for it, by passing on everything both say to each other.

Hyprland asks for version 6 of xdg_wm_base and sway offers 5. The newer version only adds a hint that Hyprland can do without.
"""

import contextlib
import os
import socket
import struct
import threading

NAME = struct.pack("I", 12) + b"xdg_wm_base\0"
OFFERED, WANTED = NAME + struct.pack("I", 5), NAME + struct.pack("I", 6)
HEADER = struct.Struct("II")
MOST_BYTES, MOST_FILES = 1 << 16, 253


def whole_messages(data: bytes) -> int:
    end = 0
    while len(data) - end >= HEADER.size:
        size = HEADER.unpack_from(data, end)[1] >> 16
        if size < HEADER.size or end + size > len(data):
            break
        end += size
    return end


def pass_on(source: socket.socket, target: socket.socket, said: bytes, meant: bytes):
    data, files = b"", []
    with contextlib.suppress(OSError):
        while True:
            part, new_files, _, _ = socket.recv_fds(source, MOST_BYTES, MOST_FILES)
            if not part:
                break
            data += part
            files += new_files
            end = whole_messages(data)
            if end:
                ready, data = data[:end].replace(said, meant), data[end:]
                sent = socket.send_fds(target, [ready], files)
                target.sendall(ready[sent:])
                for file in files:
                    os.close(file)
                files = []
    for side in (source, target):
        with contextlib.suppress(OSError):
            side.shutdown(socket.SHUT_RDWR)


def open_door(path: str, behind: str):
    """Takes connections at `path` and hands them to the desktop at `behind`, for as long as this program runs."""
    door = socket.socket(socket.AF_UNIX)
    door.bind(path)
    door.listen()

    def welcome():
        while True:
            guest = door.accept()[0]
            host = socket.socket(socket.AF_UNIX)
            host.connect(behind)
            threading.Thread(target=pass_on, args=(guest, host, WANTED, OFFERED), daemon=True).start()
            threading.Thread(target=pass_on, args=(host, guest, OFFERED, WANTED), daemon=True).start()

    threading.Thread(target=welcome, daemon=True).start()
