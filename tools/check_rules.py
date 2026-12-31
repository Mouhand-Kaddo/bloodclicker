"""Repository rules that no off-the-shelf linter covers. Each message says what to do instead."""

import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MAX_FILE_BYTES = 1_000_000
SHELLS = {"sh", "bash", "cmd", "powershell", "pwsh"}

STRING = re.compile(r'"(?:\\.|[^"\\])*"')
PLAIN_COMMENT = re.compile(r"(?<!/)//(?!/)")
C_COMMENT = re.compile(r"//|/\*")
REAL_INPUT = re.compile(r"\b(?:SendInput|SetCursorPos|mouse_event|keybd_event|uinput|xcb_test_fake_input)\b")
REAL_NAMES = r"(?:Win32|Windows|WindowsSystem|WindowsTray|Linux|LinuxSystem|Libclick|Libtray)"
NESTED = r"\{(?:[^{}]|\{[^{}]*\})*\}"
REAL_HANDS = re.compile(rf"\bhands\.{REAL_NAMES}\b|\bprovide\s*\{{(?:[^{{}}]|{NESTED})*?\b{REAL_NAMES}\b")
FFI = re.compile(r"\bextern service\b")


def check_source(path: str, text: str) -> list[str]:
    problems = []
    package = path.split("/")[0]
    is_test = path.endswith("_tests.blood")
    for number, line in enumerate(text.splitlines(), 1):
        where = f"{path}:{number}"
        if not line.lstrip().startswith("///") and PLAIN_COMMENT.search(STRING.sub('""', line)):
            problems.append(f"{where}: comment in code. Rename or restructure so the code says it; /// docs are fine")
        if package != "hands" and (FFI.search(line) or REAL_INPUT.search(line)):
            problems.append(f"{where}: only hands/ may reach the system's mouse and keyboard. Go through click.Hands")
        for literal in STRING.findall(line):
            if literal[1:-1] in SHELLS and not is_test:
                problems.append(f"{where}: run the program directly with an argument list; a shell would interpret names")
    for found in REAL_HANDS.finditer(text) if is_test else ():
        number = text.count("\n", 0, found.end()) + 1
        problems.append(f"{path}:{number}: a test must not reach the real mouse or tray. Provide a fake instead")
    return problems


def check_c_source(path: str, text: str) -> list[str]:
    return [
        f"{path}:{number}: comment in code. Rename or restructure so the code says it"
        for number, line in enumerate(text.splitlines(), 1)
        if C_COMMENT.search(STRING.sub('""', line))
    ]


def check_package(package: str, files: list[str]) -> list[str]:
    if any(name.startswith(f"{package}/") and name.endswith("_tests.blood") for name in files):
        return []
    return [f"{package}/: has no *_tests.blood file. Add tests next to the code"]


def check_size(path: str, size: int) -> list[str]:
    if size <= MAX_FILE_BYTES:
        return []
    return [f"{path}: {size} bytes is too large for git. Generate it in tools/ instead"]


def main() -> int:
    listing = subprocess.run(
        ["git", "ls-files", "-z", "--cached", "--others", "--exclude-standard"],
        cwd=ROOT,
        check=True,
        capture_output=True,
        encoding="utf-8",
    )
    files = [name for name in listing.stdout.split("\0") if name and (ROOT / name).is_file()]
    problems = []
    for name in files:
        problems += check_size(name, (ROOT / name).stat().st_size)
        if name.endswith(".blood") and "/" in name:
            problems += check_source(name, (ROOT / name).read_text(encoding="utf-8"))
        if name.endswith((".c", ".h")):
            problems += check_c_source(name, (ROOT / name).read_text(encoding="utf-8"))
    members = re.search(r"members: \[(.*)\]", (ROOT / "workspace.blood").read_text(encoding="utf-8"))
    for package in re.findall(r'"([^"]+)"', members.group(1)):
        problems += check_package(package, files)
    print("\n".join(problems), end="\n" if problems else "")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
