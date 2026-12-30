"""Measures what a window really receives from a clicker, without endangering the desktop it runs on.

A small window opens under the pointer and never takes the focus or moves the pointer. The clicker starts only
when Windows says that the pointer is over that window, and is killed as soon as the pointer moves, something
covers the window, the clicks go somewhere else, or the time is up.

    python tools/measure-clicks.py -- dist/windows/bloodclicker.com run --cps {rate:g} --clicks {clicks} --start-key f24 --json

In the arguments, {rate}, {clicks} and {window} are filled in. The program must stop by itself after {clicks} clicks.
With --rehearse the program must post its messages to {window} instead of clicking; the window then stays hidden.
"""

import argparse
import ctypes
import gc
import itertools
import json
import math
import subprocess
import sys
import time
from ctypes import wintypes
from pathlib import Path

user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
psapi = ctypes.WinDLL("psapi", use_last_error=True)
advapi32 = ctypes.WinDLL("advapi32", use_last_error=True)

WS_POPUP = 0x80000000
WS_EX_TOPMOST = 0x8
WS_EX_TOOLWINDOW = 0x80
WS_EX_NOACTIVATE = 0x08000000
WM_MOUSEACTIVATE = 0x21
WM_LBUTTONDOWN = 0x201
WM_LBUTTONUP = 0x202
MA_NOACTIVATE = 3
SW_SHOWNOACTIVATE = 4
GWL_EXSTYLE = -20
PM_REMOVE = 1
QS_ALLINPUT = 0x4FF
VK_LBUTTON = 1
VK_RBUTTON = 2
SM_SWAPBUTTON = 23
MOUSE_UP = {False: 0x4, True: 0x10}
PER_MONITOR_V2 = -4
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
TOKEN_QUERY = 0x8
TOKEN_ELEVATION = 20
DOWN_OR_PRESSED_SINCE_LAST_ASKED = 0x8001

WINDOW_WIDTH = 260
WINDOW_HEIGHT = 180
MOVED_PIXELS = 8
CLICKING_SECONDS = 1.2
LONGEST_SECONDS = 1.5
START_SECONDS = 3.0
ASTRAY_SECONDS = 0.06
QUIET_SECONDS = 2.0
PATIENCE_SECONDS = 25.0

WNDPROC = ctypes.WINFUNCTYPE(ctypes.c_ssize_t, wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM)


class WindowClass(ctypes.Structure):
    _fields_ = [
        ("style", wintypes.UINT),
        ("procedure", WNDPROC),
        ("class_extra", ctypes.c_int),
        ("window_extra", ctypes.c_int),
        ("instance", wintypes.HINSTANCE),
        ("icon", wintypes.HANDLE),
        ("cursor", wintypes.HANDLE),
        ("background", wintypes.HANDLE),
        ("menu", wintypes.LPCWSTR),
        ("name", wintypes.LPCWSTR),
    ]


class MemoryCounters(ctypes.Structure):
    _fields_ = [("size", wintypes.DWORD), ("faults", wintypes.DWORD)] + [
        (name, ctypes.c_size_t)
        for name in (
            "peak_working_set",
            "working_set",
            "peak_paged_pool",
            "paged_pool",
            "peak_nonpaged_pool",
            "nonpaged_pool",
            "private",
            "peak_private",
        )
    ]


class ThreadInput(ctypes.Structure):
    _fields_ = [("size", wintypes.DWORD), ("flags", wintypes.DWORD)]
    _fields_ += [(name, wintypes.HWND) for name in ("active", "focus", "capture", "menu", "moving", "caret")]
    _fields_ += [("caret_place", wintypes.RECT)]


user32.DefWindowProcW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.DefWindowProcW.restype = ctypes.c_ssize_t
user32.CreateWindowExW.argtypes = [wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD]
user32.CreateWindowExW.argtypes += [ctypes.c_int] * 4 + [wintypes.HWND, wintypes.HMENU, wintypes.HINSTANCE, wintypes.LPVOID]
user32.CreateWindowExW.restype = wintypes.HWND
user32.WindowFromPoint.argtypes = [wintypes.POINT]
user32.WindowFromPoint.restype = wintypes.HWND
user32.UnregisterClassW.argtypes = [wintypes.LPCWSTR, wintypes.HINSTANCE]
user32.DestroyWindow.argtypes = [wintypes.HWND]
user32.ShowWindow.argtypes = [wintypes.HWND, ctypes.c_int]
user32.GetWindowLongW.argtypes = [wintypes.HWND, ctypes.c_int]
user32.DispatchMessageW.argtypes = [ctypes.POINTER(wintypes.MSG)]
user32.DispatchMessageW.restype = ctypes.c_ssize_t
user32.PeekMessageW.argtypes = [ctypes.POINTER(wintypes.MSG), wintypes.HWND, wintypes.UINT, wintypes.UINT, wintypes.UINT]
user32.SetProcessDpiAwarenessContext.argtypes = [ctypes.c_void_p]
user32.GetAsyncKeyState.restype = ctypes.c_short
user32.GetForegroundWindow.restype = wintypes.HWND
user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
user32.GetGUIThreadInfo.argtypes = [wintypes.DWORD, ctypes.POINTER(ThreadInput)]
kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
kernel32.OpenProcess.restype = wintypes.HANDLE
kernel32.QueryFullProcessImageNameW.argtypes = [wintypes.HANDLE, wintypes.DWORD, wintypes.LPWSTR, ctypes.POINTER(wintypes.DWORD)]
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
kernel32.GetModuleHandleW.restype = wintypes.HMODULE
kernel32.GetModuleHandleW.argtypes = [wintypes.LPCWSTR]
kernel32.GetCurrentThread.restype = wintypes.HANDLE
kernel32.QueryThreadCycleTime.argtypes = [wintypes.HANDLE, ctypes.POINTER(ctypes.c_ulonglong)]
kernel32.QueryProcessCycleTime.argtypes = [wintypes.HANDLE, ctypes.POINTER(ctypes.c_ulonglong)]
advapi32.OpenProcessToken.argtypes = [wintypes.HANDLE, wintypes.DWORD, ctypes.POINTER(wintypes.HANDLE)]
advapi32.GetTokenInformation.argtypes = [wintypes.HANDLE, ctypes.c_int, wintypes.LPVOID, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD)]
psapi.GetProcessMemoryInfo.argtypes = [wintypes.HANDLE, ctypes.POINTER(MemoryCounters), wintypes.DWORD]


class Unsafe(Exception):
    pass


def pointer():
    at = wintypes.POINT()
    if not user32.GetCursorPos(ctypes.byref(at)):
        raise Unsafe("the pointer cannot be read")
    return at


def button_state():
    return user32.GetAsyncKeyState(VK_RBUTTON if user32.GetSystemMetrics(SM_SWAPBUTTON) else VK_LBUTTON)


def is_down():
    return button_state() < 0


def was_pressed():
    """Whether the button is down or went down since anyone last asked, so a press that is over already still counts."""
    return bool(button_state() & DOWN_OR_PRESSED_SINCE_LAST_ASKED)


def open_owner(window):
    number = wintypes.DWORD()
    user32.GetWindowThreadProcessId(window, ctypes.byref(number))
    return kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, number)


def program_of(window):
    if not window:
        return "none"
    process = open_owner(window)
    if not process:
        return "unknown"
    path, length = ctypes.create_unicode_buffer(1024), wintypes.DWORD(1024)
    known = kernel32.QueryFullProcessImageNameW(process, 0, path, ctypes.byref(length))
    kernel32.CloseHandle(process)
    return Path(path.value).name if known else "unknown"


def administrator_text(window):
    process = open_owner(window) if window else None
    if not process:
        return "administrator: unknown"
    token, elevated, length = wintypes.HANDLE(), wintypes.DWORD(), wintypes.DWORD()
    known = advapi32.OpenProcessToken(process, TOKEN_QUERY, ctypes.byref(token))
    if known:
        known = advapi32.GetTokenInformation(token, TOKEN_ELEVATION, ctypes.byref(elevated), ctypes.sizeof(elevated), ctypes.byref(length))
        kernel32.CloseHandle(token)
    kernel32.CloseHandle(process)
    return f"administrator: {'yes' if elevated.value else 'no'}" if known else "administrator: unknown"


def evidence(pressed):
    """What the desktop looked like when a run failed."""
    state = ThreadInput(ctypes.sizeof(ThreadInput))
    user32.GetGUIThreadInfo(0, ctypes.byref(state))
    front = user32.GetForegroundWindow()
    return (
        f"button pressed: {'yes' if pressed else 'no'}, in front: {program_of(front)} ({administrator_text(front)}), "
        f"holding the mouse: {program_of(state.capture)}"
    )


def went_astray(pressed_at, last_down, now, rate):
    return pressed_at is not None and now - max(pressed_at, last_down or 0) > ASTRAY_SECONDS + 2 / rate


def wait_for_quiet():
    end = time.perf_counter() + PATIENCE_SECONDS
    was = pointer()
    since = time.perf_counter()
    while time.perf_counter() - since < QUIET_SECONDS:
        time.sleep(0.02)
        at = pointer()
        if (at.x, at.y) != (was.x, was.y) or was_pressed():
            was, since = at, time.perf_counter()
        if since > end:
            raise Unsafe("the pointer keeps moving")


class Counter:
    def __init__(self, rehearse):
        self.rehearse = rehearse
        self.downs = []
        self.ups = 0
        self.home = pointer()
        self.procedure = WNDPROC(self.receive)
        instance = kernel32.GetModuleHandleW(None)
        self.name = f"bloodclicker-counter-{time.perf_counter_ns()}"
        user32.RegisterClassW(ctypes.byref(WindowClass(0, self.procedure, 0, 0, instance, None, None, 6, None, self.name)))
        self.handle = user32.CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            self.name,
            "Bloodclicker counter",
            WS_POPUP,
            self.home.x - WINDOW_WIDTH // 2,
            self.home.y - WINDOW_HEIGHT // 2,
            WINDOW_WIDTH,
            WINDOW_HEIGHT,
            None,
            None,
            instance,
            None,
        )
        if not self.handle:
            raise Unsafe("the counter window did not open")
        if not rehearse:
            user32.ShowWindow(self.handle, SW_SHOWNOACTIVATE)
        self.pump()

    def receive(self, window, message, wide, long):
        if message == WM_LBUTTONDOWN:
            self.downs.append(time.perf_counter_ns())
            return 0
        if message == WM_LBUTTONUP:
            self.ups += 1
            return 0
        if message == WM_MOUSEACTIVATE:
            return MA_NOACTIVATE
        return user32.DefWindowProcW(window, message, wide, long)

    def pump(self, most=64):
        message = wintypes.MSG()
        for _ in range(most):
            if not user32.PeekMessageW(ctypes.byref(message), None, 0, 0, PM_REMOVE):
                return
            user32.DispatchMessageW(ctypes.byref(message))

    def rest(self, milliseconds):
        user32.MsgWaitForMultipleObjects(0, None, False, milliseconds, QS_ALLINPUT)

    def danger(self):
        if self.rehearse:
            return None
        at = pointer()
        if max(abs(at.x - self.home.x), abs(at.y - self.home.y)) > MOVED_PIXELS:
            return "the pointer moved"
        if user32.WindowFromPoint(at) != self.handle:
            return "another window is in front"
        if not user32.GetWindowLongW(self.handle, GWL_EXSTYLE) & WS_EX_TOPMOST:
            return "the window lost its place on top"
        return None

    def close(self):
        user32.DestroyWindow(self.handle)
        user32.UnregisterClassW(self.name, kernel32.GetModuleHandleW(None))


def usage(process):
    memory = MemoryCounters(ctypes.sizeof(MemoryCounters))
    psapi.GetProcessMemoryInfo(int(process._handle), ctypes.byref(memory), ctypes.sizeof(memory))
    return memory.working_set, memory.private


def cycles_of(process):
    cycles = ctypes.c_ulonglong()
    kernel32.QueryProcessCycleTime(int(process._handle), ctypes.byref(cycles))
    return cycles.value


def cycles_per_second():
    before, after = ctypes.c_ulonglong(), ctypes.c_ulonglong()
    thread = kernel32.GetCurrentThread()
    best = 0
    for _ in range(5):
        begun = time.perf_counter()
        kernel32.QueryThreadCycleTime(thread, ctypes.byref(before))
        while time.perf_counter() - begun < 0.02:
            pass
        kernel32.QueryThreadCycleTime(thread, ctypes.byref(after))
        best = max(best, (after.value - before.value) / (time.perf_counter() - begun))
    return best


def release_button():
    if is_down():
        user32.mouse_event(MOUSE_UP[bool(user32.GetSystemMetrics(SM_SWAPBUTTON))], 0, 0, 0, 0)


def measure(command, rate, rehearse, speed):
    clicks = max(2, round(rate * CLICKING_SECONDS))
    if not rehearse:
        wait_for_quiet()
    counter = Counter(rehearse)
    process = None
    stopped = pressed_at = found = None
    most_working = most_private = cpu = 0
    try:
        stopped = counter.danger()
        if stopped:
            raise Unsafe(f"{stopped}; {evidence(False)}")
        filled = [part.format(rate=rate, clicks=clicks, window=counter.handle) for part in command]
        was_pressed()
        started = time.perf_counter()
        process = subprocess.Popen(filled, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        looked = 0.0
        while process.poll() is None:
            counter.pump()
            now = time.perf_counter()
            stopped = counter.danger()
            if not rehearse and pressed_at is None and was_pressed():
                pressed_at = now
            last_down = counter.downs[-1] / 1e9 if counter.downs else None
            if not stopped and len(counter.downs) < clicks and went_astray(pressed_at, last_down, now, rate):
                stopped = "the clicks went somewhere else"
            if not stopped and counter.downs and now - counter.downs[0] / 1e9 > LONGEST_SECONDS:
                stopped = "the time is up"
            if not stopped and not counter.downs and now - started > START_SECONDS:
                stopped = "no click came"
            if stopped:
                found = evidence(pressed_at)
                process.kill()
                break
            if now - looked > 0.05:
                looked = now
                working, private = usage(process)
                most_working, most_private = max(most_working, working), max(most_private, private)
            counter.rest(1)
        process.wait(5)
        found = found or evidence(pressed_at or (not rehearse and was_pressed()))
        cpu = cycles_of(process) / speed
        end = time.perf_counter() + 0.25
        while time.perf_counter() < end:
            counter.pump()
            counter.rest(1)
    finally:
        if process and process.poll() is None:
            process.kill()
            process.wait(5)
        if process and not rehearse:
            release_button()
        counter.close()
    if stopped == "the time is up" and len(counter.downs) >= clicks:
        stopped = None
    if stopped and stopped != "the time is up":
        raise Unsafe(f"{stopped}; {found}")
    if not counter.downs:
        raise Unsafe(f"no click arrived; {found}")
    said = process.stdout.read().decode(errors="replace").strip()
    result = summary(rate, None if stopped else clicks, counter, cpu, most_working, most_private, stopped, said)
    if stopped or len(counter.downs) < clicks:
        result["desktop"] = found
    return result


def summary(rate, sent, counter, cpu, working, private, stopped, said):
    downs = counter.downs
    span = (downs[-1] - downs[0]) / 1e9 if len(downs) > 1 else 0
    gap = 1e9 / rate
    errors = sorted(abs(b - a - gap) / 1000 for a, b in itertools.pairwise(downs))
    return {
        "asked": rate,
        "received_rate": round((len(downs) - 1) / span, 1) if span else 0,
        "sent": sent,
        "received": len(downs),
        "released": counter.ups,
        "lost_percent": round(100 * (1 - len(downs) / sent), 3) if sent else None,
        "error_mean_us": round(sum(errors) / len(errors), 1) if errors else None,
        "error_p99_us": round(errors[math.ceil(len(errors) * 0.99) - 1], 1) if errors else None,
        "cpu_percent_of_a_core": round(100 * cpu / (span * len(downs) / (len(downs) - 1)), 1) if span else None,
        "peak_working_set_mb": round(working / 1e6, 1),
        "peak_private_mb": round(private / 1e6, 1),
        "stopped": stopped,
        "said": said,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--rates", default="10,100,500,1000,2000,5000")
    parser.add_argument(
        "--rehearse", action="store_true", help="for a program that posts to {window} and sends no real clicks; the window stays hidden"
    )
    parser.add_argument("command", nargs="+")
    options = parser.parse_args()
    options.command[0] = str(Path(options.command[0]).resolve(strict=True))
    user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(PER_MONITOR_V2))
    gc.disable()
    speed = cycles_per_second()
    for rate in (float(text) for text in options.rates.split(",")):
        try:
            print(json.dumps(measure(options.command, rate, options.rehearse, speed)), flush=True)
        except Unsafe as reason:
            print(f"Stopped at {rate:g} clicks a second: {reason}.", file=sys.stderr)
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
