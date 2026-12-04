#!/usr/bin/env python3
"""Build and run the firmware's host unit tests with the system C compiler."""

from __future__ import annotations

from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

FW = Path(__file__).resolve().parents[1]


def main() -> int:
    cc = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
    if not cc:
        print("No host C compiler found", file=sys.stderr)
        return 2
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_boot_settings"
        cmd = [
            cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-DTDOF_HOST_TEST",
            "-fsanitize=undefined", f"-I{FW / 'include'}",
            str(FW / "tests" / "test_boot_settings.c"),
            str(FW / "src" / "boot_ab.c"),
            str(FW / "src" / "settings.c"),
            "-o", str(exe),
        ]
        subprocess.run(cmd, check=True)
        return subprocess.run([str(exe)]).returncode


if __name__ == "__main__":
    raise SystemExit(main())
