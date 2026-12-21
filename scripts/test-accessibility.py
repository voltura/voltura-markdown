"""Test the native reader from a separate Windows UI Automation client."""

import ctypes as c
from ctypes import wintypes as w
import pathlib
import subprocess
import sys
import tempfile
import time

from test_desktop import isolate

isolate()
viewer, client = sys.argv[1:]
user = c.WinDLL("user32")
user.FindWindowW.restype = w.HWND
user.FindWindowW.argtypes = [w.LPCWSTR, w.LPCWSTR]
user.PostMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]
with tempfile.TemporaryDirectory() as folder:
    file = pathlib.Path(folder) / "accessible.md"
    file.write_text(
        "# Heading\n\nA [jump](#last) and some **bold** text.\n\n- [ ] Task\n\n"
        + "~~~cpp\nfirst();\nsecond();\nthird();\n~~~\n\n"
        + "".join(f"Paragraph {i} with sample text.\n\n" for i in range(250))
        + "## Last\n\nFinal section.\n",
        encoding="utf-8",
    )
    metrics = file.with_suffix(".jsonl")
    app = subprocess.Popen([viewer, str(file), "--no-preferences", "--metrics", str(metrics)])
    try:
        until = time.monotonic() + 10
        while not metrics.exists() or "first_content_ms" not in metrics.read_text(encoding="utf-8"):
            if app.poll() is not None or time.monotonic() >= until:
                raise RuntimeError("The test document failed to open")
            time.sleep(0.03)
        hwnd = user.FindWindowW("VolturaMarkdownWindow", None)
        assert hwnd
        subprocess.run([client, str(hwnd)], check=True, timeout=15)
        user.PostMessageW(hwnd, 0x0010, 0, 0)
        assert app.wait(5) == 0
    finally:
        if app.poll() is None:
            app.kill()
            app.wait(5)
