"""Capture native Markdown product previews for the site on a private Windows desktop.

Run after building the instrumented x64 Release target. Captures contain only
the client area of a window owned by this process. No preferences are changed.
"""

import argparse
import ctypes as c
from ctypes import wintypes as w
import json
import os
import pathlib
import subprocess
import sys
import tempfile
import time

from PIL import Image, features
from test_desktop import isolate

ROOT = pathlib.Path(__file__).resolve().parents[1]
TOOLS = ROOT / "scripts"
APP = ROOT / "build/Release/vmd-test.exe"
SAMPLES = ROOT / "assets/promo"
CASES = {
    "reader": ("islands", 932, 685),
    "split": ("islands", 1110, 715),
    "search": ("ferries", 1040, 670),
    "code": ("route", 1040, 670),
}

u = c.WinDLL("user32", use_last_error=True)
u.GetDpiForWindow.argtypes = [w.HWND]
u.GetDpiForWindow.restype = w.UINT
u.FindWindowW.argtypes = [w.LPCWSTR, w.LPCWSTR]
u.FindWindowW.restype = w.HWND
u.GetWindowThreadProcessId.argtypes = [w.HWND, c.POINTER(w.DWORD)]
u.GetWindowRect.argtypes = [w.HWND, c.POINTER(w.RECT)]
u.GetClientRect.argtypes = [w.HWND, c.POINTER(w.RECT)]
u.GetDlgItem.argtypes = [w.HWND, c.c_int]
u.GetDlgItem.restype = w.HWND
u.SetWindowPos.argtypes = [w.HWND, w.HWND, c.c_int, c.c_int, c.c_int, c.c_int, w.UINT]
u.SendMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]
u.PostMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]


def capture(mode, profile, output):
    sample, width, height = CASES[mode]
    metrics = profile / f"{mode}.jsonl"
    process = subprocess.Popen(
        [
            APP,
            SAMPLES / f"{sample}.md",
            "--metrics",
            metrics,
            "--no-preferences",
            "--test-association",
            "unknown",
        ],
        env={**os.environ, "LOCALAPPDATA": str(profile)},
    )
    try:

        def wait_for(key):
            limit = time.monotonic() + 15
            while process.poll() is None and time.monotonic() < limit:
                if metrics.exists() and any(
                    key in json.loads(line)
                    for line in metrics.read_text(encoding="utf-8").splitlines()
                    if line.endswith("}")
                ):
                    return
                time.sleep(0.04)
            raise RuntimeError(f"No {key} for {mode}")

        wait_for("first_content_ms")
        window = u.FindWindowW("VolturaMarkdownWindow", None)
        pid = w.DWORD()
        u.GetWindowThreadProcessId(window, c.byref(pid))
        if not window or pid.value != process.pid:
            raise RuntimeError("The preview window does not belong to this capture")
        u.SendMessageW(window, 0x0111, 104, 0)  # Exit the default fullscreen mode.
        scale = u.GetDpiForWindow(window) / 96
        client, frame = w.RECT(), w.RECT()
        u.GetClientRect(window, c.byref(client))
        u.GetWindowRect(window, c.byref(frame))
        dw = frame.right - frame.left - client.right
        dh = frame.bottom - frame.top - client.bottom
        if not u.SetWindowPos(
            window, None, 25, 25, round(width * scale) + dw, round(height * scale) + dh, 0x0014
        ):
            raise c.WinError(c.get_last_error())
        if mode == "split":
            u.SendMessageW(window, 0x0111, 161, 0)
            wait_for("source_units")
        if mode == "search":
            u.SendMessageW(window, 0x0111, 101, 0)
            query = c.create_unicode_buffer("ferry")
            u.SendMessageW(u.GetDlgItem(window, 200), 0x000C, 0, c.cast(query, c.c_void_p).value)
            wait_for("search_total")
        time.sleep(0.45)
        for turn in range(2):
            if turn:
                u.SendMessageW(window, 0x0111, 103, 0)
                time.sleep(0.35)
            target = profile / f"{mode}-{turn}.png"
            subprocess.run(
                [
                    sys.executable,
                    TOOLS / "capture-window.py",
                    str(process.pid),
                    target,
                    "VolturaMarkdownWindow",
                    metrics,
                    "--client",
                ],
                check=True,
                timeout=12,
                stdout=subprocess.DEVNULL,
            )
            with Image.open(target) as shot:
                theme = "light" if sum(shot.getpixel((8, 8))[:3]) > 380 else "dark"
                if turn and theme == previous:
                    raise RuntimeError("Both captures have the same appearance")
                previous = theme
                filename = output / f"{mode}-{theme}.webp"
                shot.save(filename, quality=91, method=6)
                print(filename.name, shot.size, filename.stat().st_size, flush=True)
        u.PostMessageW(window, 0x0010, 0, 0)
        if process.wait(timeout=5):
            raise RuntimeError("Native preview exited unexpectedly")
    finally:
        if process.poll() is None:
            process.kill()
            process.wait(5)


def main():
    isolate()
    options = argparse.ArgumentParser(description=__doc__)
    options.add_argument("--output", type=pathlib.Path, default=ROOT / "site/assets")
    options.add_argument("--only", choices=CASES)
    args = options.parse_args()
    if not features.check("webp"):
        options.error("Install Pillow with WebP support")
    u.SetProcessDpiAwarenessContext(c.c_void_p(-4))
    args.output.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory(dir=ROOT / "build") as profile:
        for mode in ([args.only] if args.only else CASES):
            capture(mode, pathlib.Path(profile), args.output)


if __name__ == "__main__":
    main()
