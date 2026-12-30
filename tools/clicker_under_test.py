"""Starts the test driver and reports checks. Shared by all tests that really click."""

import contextlib
import itertools
import json
import os
import pty
import statistics
import subprocess
import sys
import threading
import time
from pathlib import Path

KEEPER = "let-go-of-keys"
RATES = [(10, 3), (100, 3), (500, 2), (1000, 2), (2000, 2), (5000, 2)]
LEFT, RIGHT, MIDDLE, BACK, FORWARD = 272, 273, 274, 275, 276
KEY_A, KEY_F6 = 30, 64


class Clicker:
    def __init__(self, program: str, driver: str, environment: dict[str, str] | None = None):
        self.program = program
        self.driver = driver
        self.environment = environment
        self.runs: list[subprocess.Popen] = []

    def output(self, *args: str) -> str:
        return subprocess.run([self.program, *args], env=self.environment, check=True, capture_output=True, text=True, timeout=20).stdout

    def run(self, options: str, apart: bool = False) -> subprocess.Popen:
        """Starts `bloodclicker run` and returns once it has said what it will do."""
        process = subprocess.Popen(
            [self.program, "run", "--json", *options.split()],
            env=self.environment,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            start_new_session=apart,
        )
        self.runs.append(process)
        opening = process.stderr.readline()
        while "to stop." not in opening and process.poll() is None:
            opening = process.stderr.readline()
        return process

    def drive(self, *args: str) -> subprocess.Popen:
        """Starts what the command line has no option for: `run_while_held`, `hold`, `where`, `screens` or `hear`."""
        process = subprocess.Popen([self.driver, *args], env=self.environment, stdout=subprocess.PIPE, text=True)
        self.runs.append(process)
        assert process.stdout.readline() == "ready\n"
        return process

    def toggle(self) -> int:
        return subprocess.run([self.program, "toggle"], env=self.environment, capture_output=True).returncode

    def stop_all(self):
        for process in self.runs:
            process.kill()


class Terminal:
    """A real terminal with a shell that has job control, as somebody uses it."""

    def __init__(self, environment: dict[str, str] | None = None):
        self.pid, self.screen = pty.fork()
        if self.pid == 0:
            os.execvpe("bash", ["bash", "--norc", "-i"], environment or dict(os.environ))
        threading.Thread(target=self.read, daemon=True).start()

    def read(self):
        with contextlib.suppress(OSError):
            while os.read(self.screen, 4096):
                pass

    def type(self, text: str):
        os.write(self.screen, text.encode())

    def close(self):
        with contextlib.suppress(OSError):
            os.kill(self.pid, 9)
        os.waitpid(self.pid, 0)
        os.close(self.screen)


def processes_called(name: str) -> list[int]:
    """Those that still run or wait to be collected."""
    found = []
    for folder in Path("/proc").glob("[0-9]*"):
        with contextlib.suppress(OSError):
            if (folder / "comm").read_text().strip() == name:
                found.append(int(folder.name))
    return found


def state_of(pid: int) -> str:
    try:
        return Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()[0]
    except OSError:
        return "gone"


def ending(process: subprocess.Popen, timeout: float = 60) -> str:
    """What it still says until it ends. It is killed when that takes too long."""
    impatience = threading.Timer(timeout, process.kill)
    impatience.start()
    said = process.stdout.read().strip()
    process.wait()
    impatience.cancel()
    return said


def report(process: subprocess.Popen, timeout: float = 60) -> dict:
    said = ending(process, timeout)
    return json.loads(said) if said else {"end": f"no report, status {process.returncode}"}


class Checks:
    def __init__(self):
        self.failures = 0

    def that(self, name: str, passed: bool, seen: object = ""):
        self.failures += not passed
        print(f"{'ok  ' if passed else 'FAIL'}  {name}" + ("" if passed else f"  saw: {seen}"), flush=True)

    def finish(self):
        print(f"{self.failures} failed" if self.failures else "All passed")
        sys.exit(1 if self.failures else 0)


def eventually(is_true, seconds: float = 5) -> bool:
    until = time.monotonic() + seconds
    while time.monotonic() < until:
        if is_true():
            return True
        time.sleep(0.01)
    return is_true()


def print_rate_header():
    print("asked/s  got/s     clicks  median us  stdev us  p1 us   p99 us  max us")


def print_rate(asked: int, times_ns: list[int]) -> float:
    gaps = sorted((b - a) / 1000 for a, b in itertools.pairwise(times_ns))
    got = (len(times_ns) - 1) / ((times_ns[-1] - times_ns[0]) / 1e9)
    low, high = gaps[len(gaps) // 100], gaps[len(gaps) * 99 // 100]
    print(
        f"{asked:<8} {got:<9.2f} {len(times_ns):<7} {statistics.median(gaps):<10.1f} "
        f"{statistics.pstdev(gaps):<9.1f} {low:<7.1f} {high:<7.1f} {gaps[-1]:.1f}",
        flush=True,
    )
    return got
