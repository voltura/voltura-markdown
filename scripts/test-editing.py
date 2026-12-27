"""Exercise native editing, helpers, safe saves, and missing-file startup on a private desktop."""

import argparse
import ctypes as c
from ctypes import wintypes as w
import pathlib
import json
import subprocess
import time
import uuid
import os

from test_desktop import isolate

isolate()
options = argparse.ArgumentParser(description=__doc__)
options.add_argument("--capture", action="store_true")
options.add_argument(
    "--reload-only", action="store_true", help="Run the external-change and reload workflow only"
)
options.add_argument(
    "--print-dialogs",
    action="store_true",
    help="Also check print dialogs and PDF output; requires Microsoft Print to PDF",
)
args = options.parse_args()
if args.print_dialogs:
    os.environ["VMD_TEST_PRINT_TO_PDF"] = "1"
root = pathlib.Path(__file__).resolve().parents[1]
executable = pathlib.Path(os.environ.get("VMD_TEST_EXE", root / "build/Release/vmd-test.exe"))
folder = root / "build" / ("edit-test-" + uuid.uuid4().hex)
folder.mkdir()
u = c.WinDLL("user32", use_last_error=True)
u.SetProcessDpiAwarenessContext(c.c_void_p(-4))
callback = c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
for name in ("EnumWindows", "EnumChildWindows"):
    getattr(u, name).argtypes = ([w.HWND] if name == "EnumChildWindows" else []) + [callback, w.LPARAM]
u.GetWindowThreadProcessId.argtypes = [w.HWND, c.POINTER(w.DWORD)]
u.GetClassNameW.argtypes = [w.HWND, w.LPWSTR, c.c_int]
u.GetWindowTextW.argtypes = [w.HWND, w.LPWSTR, c.c_int]
u.GetWindowTextLengthW.argtypes = [w.HWND]
u.GetWindowLongW.argtypes = [w.HWND, c.c_int]
u.GetDlgItem.argtypes = [w.HWND, c.c_int]
u.GetDlgItem.restype = w.HWND
u.GetDlgCtrlID.argtypes = [w.HWND]
u.SendMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]
u.SendMessageW.restype = c.c_ssize_t
u.PostMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]
u.IsWindowVisible.argtypes = [w.HWND]
u.IsWindowEnabled.argtypes = [w.HWND]
u.GetWindowRect.argtypes = [w.HWND, c.POINTER(w.RECT)]
u.SetWindowPos.argtypes = [w.HWND, w.HWND, c.c_int, c.c_int, c.c_int, c.c_int, w.UINT]
u.GetDpiForWindow.argtypes = [w.HWND]
u.GetDpiForWindow.restype = w.UINT


def resize_window(width, height):
    scale = u.GetDpiForWindow(hwnd) / 96
    u.SetWindowPos(hwnd, None, 80, 80, round(width * scale), round(height * scale), 0x0014)


def class_name(hwnd):
    value = c.create_unicode_buffer(128)
    u.GetClassNameW(hwnd, value, len(value))
    return value.value


def text(hwnd):
    value = c.create_unicode_buffer(u.SendMessageW(hwnd, 0x000E, 0, 0) + 2)
    u.SendMessageW(hwnd, 0x000D, len(value), c.cast(value, c.c_void_p).value)
    return value.value.replace("\r\n", "\n").replace("\r", "\n")


def set_text(hwnd, value):
    buffer = c.create_unicode_buffer(value)
    u.SendMessageW(hwnd, 0x000C, 0, c.cast(buffer, c.c_void_p).value)


def windows(pid, parent=None):
    result = []

    @callback
    def visit(hwnd, unused):
        owner = w.DWORD()
        u.GetWindowThreadProcessId(hwnd, c.byref(owner))
        if owner.value == pid:
            result.append(hwnd)
        return True

    if parent:
        u.EnumChildWindows(parent, visit, 0)
    else:
        u.EnumWindows(visit, 0)
    return result


def wait(predicate, description):
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        value = predicate()
        if value:
            return value
        if process.poll() is not None:
            raise RuntimeError(f"App exited during {description}")
        time.sleep(0.01)
    details = (
        [(class_name(h), u.GetDlgCtrlID(h), text(h)[:150]) for h in windows(process.pid, hwnd)]
        if hwnd
        else []
    )
    top = [(class_name(h), text(h)[:300]) for h in windows(process.pid)]
    modal = [
        (
            text(h),
            [
                (class_name(child), u.GetDlgCtrlID(child), text(child), bool(u.IsWindowVisible(child)))
                for child in windows(process.pid, h)
            ],
        )
        for h in windows(process.pid)
        if class_name(h) == "#32770"
    ]
    raise RuntimeError(f"Timed out: {description}; windows={top}; controls={details}; dialogs={modal}")


def dialog(title):
    if title in ("Create Markdown file", "File changed", "Unsaved Markdown", "Reload Markdown"):
        required = 6
    elif title in ("Find", "Replace", "Print", "Print / PDF", "Recovered draft", "Document statistics"):
        required = 2
    else:
        required = 1
    return wait(
        lambda: next(
            (
                h
                for h in windows(process.pid)
                if class_name(h) == "#32770"
                and title in text(h)
                and u.IsWindowVisible(u.GetDlgItem(h, required))
                and u.IsWindowEnabled(u.GetDlgItem(h, required))
            ),
            None,
        ),
        title,
    )


def command(hwnd, action):
    u.PostMessageW(hwnd, 0x0111, action, 0)


def editor_window():
    return next((h for h in windows(process.pid, hwnd) if class_name(h) == "VolturaMarkdownEditor"), None)


def source_control(panel):
    # EnumChildWindows can see the new panel before its Rich Edit child exists.
    # Initial file verification also keeps that child read-only until it is safe to type.
    def writable():
        edit = u.GetDlgItem(panel, 100)
        if not edit or not u.IsWindowVisible(edit) or not u.IsWindowEnabled(edit):
            return None
        return None if u.GetWindowLongW(edit, -16) & 0x0800 else edit  # GWL_STYLE, ES_READONLY

    return wait(writable, "visible, writable Markdown source")


def check_scrollbar_clipping(edit):
    g = c.WinDLL("gdi32")
    g.CreateRectRgn.argtypes = [c.c_int] * 4
    g.CreateRectRgn.restype = w.HANDLE
    g.PtInRegion.argtypes = [w.HANDLE, c.c_int, c.c_int]
    g.PtVisible.argtypes = [w.HDC, c.c_int, c.c_int]
    g.DeleteObject.argtypes = [w.HANDLE]
    u.GetWindowRgn.argtypes = [w.HWND, w.HANDLE]
    u.GetClientRect.argtypes = [w.HWND, c.POINTER(w.RECT)]
    u.GetWindowDC.argtypes = [w.HWND]
    u.GetWindowDC.restype = w.HDC
    u.ReleaseDC.argtypes = [w.HWND, w.HDC]
    region = g.CreateRectRgn(0, 0, 0, 0)
    try:
        client = w.RECT()
        u.GetClientRect(edit, c.byref(client))
        assert u.GetWindowRgn(edit, region), "Source must have an explicit visible region"
        assert g.PtInRegion(region, client.right // 2, client.bottom // 2), "Source text remains visible"
        assert not g.PtInRegion(region, client.right, client.bottom // 2), "Native vertical bar is excluded"
        assert not g.PtInRegion(region, client.right // 2, client.bottom), "Native horizontal bar is excluded"
        dc = u.GetWindowDC(edit)
        try:
            assert dc, "Source window drawing context"
            assert not g.PtVisible(
                dc, client.right, client.bottom // 2
            ), "Native DC cannot paint vertical bar"
            assert not g.PtVisible(
                dc, client.right // 2, client.bottom
            ), "Native DC cannot paint horizontal bar"
        finally:
            if dc:
                u.ReleaseDC(edit, dc)
    finally:
        g.DeleteObject(region)


def capture(name, target=None):
    if not args.capture:
        return
    time.sleep(0.1)  # Let native modal initialization and its first paint finish.
    from PIL import Image

    g = c.WinDLL("gdi32")
    for function in ("CreateCompatibleDC", "CreateCompatibleBitmap", "SelectObject"):
        getattr(g, function).restype = w.HANDLE
    g.CreateCompatibleDC.argtypes = [w.HDC]
    g.CreateCompatibleBitmap.argtypes = [w.HDC, c.c_int, c.c_int]
    g.SelectObject.argtypes = [w.HDC, w.HANDLE]
    g.DeleteObject.argtypes = [w.HANDLE]
    g.DeleteDC.argtypes = [w.HDC]
    u.GetWindowDC.argtypes = [w.HWND]
    u.GetWindowDC.restype = w.HDC
    u.ReleaseDC.argtypes = [w.HWND, w.HDC]
    u.PrintWindow.argtypes = [w.HWND, w.HDC, w.UINT]
    target = target or hwnd
    rect = w.RECT()
    u.GetWindowRect(target, c.byref(rect))
    width, height = rect.right - rect.left, rect.bottom - rect.top
    dc = u.GetWindowDC(target)
    memory = g.CreateCompatibleDC(dc)
    bitmap = g.CreateCompatibleBitmap(dc, width, height)
    previous = g.SelectObject(memory, bitmap)
    try:
        assert u.PrintWindow(target, memory, 2)
        buffer = c.create_string_buffer(width * height * 4)
        g.GetBitmapBits.argtypes = [w.HANDLE, w.LONG, c.c_void_p]
        assert g.GetBitmapBits(bitmap, len(buffer), buffer)
        Image.frombytes("RGB", (width, height), buffer.raw, "raw", "BGRX").save(folder / name)
    finally:
        g.SelectObject(memory, previous)
        g.DeleteObject(bitmap)
        g.DeleteDC(memory)
        u.ReleaseDC(target, dc)


def filename_edit(picker):
    return wait(
        lambda: next(
            (
                h
                for h in windows(process.pid, picker)
                if class_name(h) == "Edit" and u.GetDlgCtrlID(h) in (1148, 1152, 1001)
            ),
            None,
        ),
        "native Save As filename field",
    )


def check_dialog_theme(target, dark):
    u.GetPropW.argtypes = [w.HWND, w.LPCWSTR]
    u.GetPropW.restype = w.HANDLE
    wait(lambda: u.GetPropW(target, "VolturaDialogColors"), "dialog theme attached")
    dwm = c.WinDLL("dwmapi")
    dwm.DwmGetWindowAttribute.argtypes = [w.HWND, w.DWORD, c.c_void_p, w.DWORD]
    night = w.BOOL()
    assert dwm.DwmGetWindowAttribute(target, 20, c.byref(night), c.sizeof(night)) == 0
    assert bool(night.value) == dark


def check_external_reload():
    global process, hwnd
    path = folder / "external.md"
    initial = (
        "# Original\n\n"
        + "".join(f"A paragraph to preserve the reading position {i}.\n\n" for i in range(100))
        + "## Final section\n\nTail.\n"
    )
    path.write_text(initial, encoding="utf-8")
    metrics = folder / "external.jsonl"
    process = subprocess.Popen(
        [
            str(executable),
            str(path),
            "--no-preferences",
            "--test-association",
            "mismatch",
            "--metrics",
            str(metrics),
        ]
    )
    hwnd = None

    def visible(classname):
        return next(
            (h for h in windows(process.pid) if class_name(h) == classname and u.IsWindowVisible(h)),
            None,
        )

    def change_notice():
        return visible("VolturaMarkdownFileChange")

    def association():
        return visible("VolturaMarkdownAssociation")

    def rendered_documents():
        return metrics.read_text(encoding="utf-8").count('"first_content_ms"') if metrics.exists() else 0

    def scroll():
        return u.SendMessageW(hwnd, 0x802C, 7, 0) - 1

    class GuiInfo(c.Structure):
        _fields_ = (
            [("size", w.DWORD), ("flags", w.DWORD)]
            + [(name, w.HWND) for name in ("active", "focus", "capture", "menu", "move", "caret")]
            + [("rect", w.RECT)]
        )

    def focus():
        info = GuiInfo()
        info.size = c.sizeof(info)
        u.GetGUIThreadInfo.argtypes = [w.DWORD, c.POINTER(GuiInfo)]
        assert u.GetGUIThreadInfo(u.GetWindowThreadProcessId(hwnd, None), c.byref(info))
        return info.focus

    def tab_to(target):
        for _ in range(40):
            if focus() == target:
                return
            u.PostMessageW(focus() or hwnd, 0x0100, 9, 0)
            time.sleep(0.04)
        raise AssertionError("Reload notice button is unreachable by Tab")

    try:
        hwnd = wait(lambda: visible("VolturaMarkdownWindow"), "reader with open file")
        wait(association, "default-app notice before external edit")
        command(hwnd, 165)
        chooser = dialog("Document outline")
        set_text(u.GetDlgItem(chooser, 210), "final sec")
        wait(lambda: text(u.GetDlgItem(chooser, 212)) == "Final section", "filter reader outline")
        capture("reader-outline.png", chooser)
        command(chooser, 1)
        wait(lambda: scroll() > 900, "reader outline jump")
        command(hwnd, 166)
        wait(lambda: scroll() == 0, "back to reader start")
        command(hwnd, 167)
        wait(lambda: scroll() > 900, "forward to last heading")
        u.PostMessageW(hwnd, 0x0104, 0x25, 1 << 29)
        wait(lambda: scroll() == 0, "Alt+Left after outline")
        print("PASS: filtered reader outline, Back and Forward preserve the reading position")
        u.PostMessageW(hwnd, 0x0100, 0x22, 0)  # Page Down
        wait(lambda: scroll() > 100, "reading position away from the start")
        time.sleep(0.5)
        before_focus = focus()
        before_rewrite = path.stat()
        path.write_text(initial.replace("Original", "Modified"), encoding="utf-8")
        assert path.stat().st_size == before_rewrite.st_size
        os.utime(path, ns=(before_rewrite.st_atime_ns, before_rewrite.st_mtime_ns))
        toast = wait(change_notice, "reader external edit")
        assert text(toast) == "File was modified \u2014 reload?"
        assert text(u.GetDlgItem(toast, 153)) == "Reload"
        assert text(u.GetDlgItem(toast, 154)) == "Dismiss"
        assert focus() == before_focus, "the notice must preserve focus"
        assert not association(), "file notice should have priority"
        capture("file-change-dark.png", toast)
        command(hwnd, 103)
        capture("file-change-light.png", toast)
        tab_to(u.GetDlgItem(toast, 153))
        tab_to(u.GetDlgItem(toast, 154))
        u.PostMessageW(u.GetDlgItem(toast, 154), 0x0100, 13, 0)
        wait(association, "default-app notice restored after Dismiss")
        time.sleep(3.2)
        assert not change_notice(), "the same disk version must stay dismissed"

        before = scroll()
        u.PostMessageW(focus() or hwnd, 0x0100, 0x74, 0)  # F5
        wait(lambda: rendered_documents() == 2, "F5 reload after Dismiss")
        assert abs(scroll() - before) < 45, ("F5 must preserve reader scroll", scroll(), before)
        assert not change_notice()
        command(hwnd, 161)
        panel = wait(editor_window, "editor after F5 reload")
        wait(lambda: not association(), "Default-app notice hidden when editing")
        edit = source_control(panel)
        wait(
            lambda: text(edit) == initial.replace("Original", "Modified"),
            "F5 loaded the updated file",
        )
        command(hwnd, 164)
        wait(lambda: not editor_window(), "reader after checking F5 content")

        replacement = path.with_suffix(".tmp")
        updated = initial.replace("Original", "Reworked")
        original_stat = path.stat()
        replacement.write_text(updated, encoding="utf-8")
        assert replacement.stat().st_size == original_stat.st_size
        os.utime(replacement, ns=(original_stat.st_atime_ns, original_stat.st_mtime_ns))
        replacement.replace(path)
        toast = wait(change_notice, "external replacement after Dismiss")
        before = u.SendMessageW(hwnd, 0x8028, 0, 0)
        command(toast, 153)
        wait(lambda: rendered_documents() == 3, "reader reload completed")
        after = u.SendMessageW(hwnd, 0x8028, 0, 0)
        assert abs(after - before) < 45, (after, before)
        before = scroll()

        path.unlink()
        toast = wait(change_notice, "deleted open file")
        command(toast, 153)
        wait(lambda: change_notice() and rendered_documents() == 4, "failed reload finished")
        assert abs(scroll() - before) < 5, ("failed reload must keep the view", scroll(), before)
        path.write_text(updated, encoding="utf-8")
        wait(change_notice, "restored file is available for retry")
        command(toast, 153)
        wait(lambda: rendered_documents() == 5 and not change_notice(), "retry finished")
        command(hwnd, 161)
        panel = wait(editor_window, "editor after reader reload")
        edit = source_control(panel)
        wait(lambda: text(edit) == updated, "reader reload read the replacement")
        set_text(edit, updated + "\nUnsaved draft\n")
        path.write_text("# Outside editor\n", encoding="utf-8")
        toast = wait(change_notice, "editor external edit")
        u.PostMessageW(edit, 0x0100, 0x75, 0)  # F6 reaches the toast from the source field.
        reload_button = u.GetDlgItem(toast, 153)
        wait(lambda: focus() == reload_button, "editor keyboard focus on Reload")
        u.PostMessageW(reload_button, 0x0100, 13, 0)
        command(dialog("Reload Markdown"), 7)
        assert "Unsaved draft" in text(edit) and change_notice()
        command(toast, 153)
        command(dialog("Reload Markdown"), 6)
        wait(lambda: text(edit) == "# Outside editor\n" and not change_notice(), "confirmed editor reload")

        path.write_text("# Clean reload\n", encoding="utf-8")
        command(wait(change_notice, "clean editor external edit"), 153)
        wait(lambda: text(edit) == "# Clean reload\n" and not change_notice(), "clean editor reload")
        set_text(edit, "# Saved here\n")
        command(hwnd, 162)
        wait(lambda: " *" not in text(hwnd), "editor saved")
        assert path.read_text(encoding="utf-8") == "# Saved here\n"
        time.sleep(3.2)
        assert not change_notice(), "saving here must not show an external-change notice"

        command(hwnd, 164)
        wait(lambda: not editor_window(), "back to reading mode")
        path.write_text("# Changed before opening another file\n", encoding="utf-8")
        wait(change_notice, "notice on old file")
        second = folder / "second.md"
        second.write_text("# Second document\n", encoding="utf-8")
        command(hwnd, 100)
        open_dialog = wait(lambda: visible("#32770"), "Open dialog")
        filename = wait(
            lambda: next(
                (
                    h
                    for h in windows(process.pid, open_dialog)
                    if class_name(h) == "Edit" and u.GetDlgCtrlID(h) in (1148, 1152, 1001)
                ),
                None,
            ),
            "Open filename field",
        )
        set_text(filename, str(second))
        command(open_dialog, 1)
        wait(lambda: text(hwnd).startswith("second.md") and not change_notice(), "new file clears old notice")
        path.write_text("# Another update to the old file\n", encoding="utf-8")
        time.sleep(3.2)
        assert not change_notice(), "old file changes must be ignored"
        second.write_text("# New file changed\n", encoding="utf-8")
        wait(change_notice, "new file is monitored")
        print(
            "PASS: reader and editor external file changes, F5 after dismissal, scroll, retry and draft safety"
        )
    finally:
        if process.poll() is None:
            process.terminate()
            process.wait(timeout=10)


check_external_reload()
if args.reload_only:
    raise SystemExit(0)


for accept in (False, True):
    path = folder / ("new å.md" if accept else "declined.md")
    metrics = folder / ("accept.jsonl" if accept else "decline.jsonl")
    process = subprocess.Popen([str(executable), str(path), "--no-preferences", "--metrics", str(metrics)])
    hwnd = None
    try:
        hwnd = wait(
            lambda: next((h for h in windows(process.pid) if class_name(h) == "VolturaMarkdownWindow"), None),
            "reader window",
        )
        choice = dialog("Create Markdown file")
        check_dialog_theme(choice, True)
        capture("create-dark.png", choice)
        command(choice, 6 if accept else 7)
        if not accept:
            time.sleep(0.15)
            assert not path.exists() and not editor_window()
            u.PostMessageW(hwnd, 0x0010, 0, 0)
            process.wait(timeout=10)
            print("PASS: declined missing startup file leaves empty reader")
            continue
        panel = wait(editor_window, "new-file editor")
        u.PostMessageW(hwnd, 0x0100, 0x7A, 0)  # F11: inspect a normal-size window.
        time.sleep(0.1)
        resize_window(1100, 780)
        edit = source_control(panel)
        canvas = next(h for h in windows(process.pid, hwnd) if class_name(h) == "VolturaMarkdownCanvas")
        wait(lambda: u.IsWindowVisible(canvas) and u.IsWindowVisible(edit), "default wide live preview")
        assert text(u.GetDlgItem(panel, 12)) == "Split (active)"
        assert not path.exists(), "Create must defer disk writes until Save"
        code_source = '# test\n\n```json\n{\n\t"sip": "sop",\n\t"hip: "hop"\n}\n```\n\nsdfdf\n'
        for entry in ("typed", "pasted"):
            set_text(edit, "")
            previous_rows = len(metrics.read_text().splitlines())
            if entry == "typed":
                for character in code_source:
                    if character == "\n":
                        u.SendMessageW(edit, 0x0100, 13, 1)
                    u.SendMessageW(edit, 0x0102, 13 if character == "\n" else ord(character), 1)
                    time.sleep(0.01)
            else:
                value = c.create_unicode_buffer(code_source)
                u.SendMessageW(edit, 0x00C2, 1, c.cast(value, c.c_void_p).value)
            assert text(edit) == code_source, (entry, repr(text(edit)))

            def code_painted():
                rows = [
                    json.loads(line)
                    for line in metrics.read_text().splitlines()[previous_rows:]
                    if line.endswith("}")
                ]
                return any(
                    row.get("source_units") == len(code_source)
                    and row.get("code_blocks") == 1
                    and row.get("full_width_code_blocks") == 1
                    and row.get("code_buttons") == 1
                    for row in rows
                )

            wait(code_painted, f"{entry} JSON fence has a block and copy button")
            for mode in ("dark", "light"):
                if mode == "light":
                    command(hwnd, 103)
                    time.sleep(0.15)
                capture(f"code-{entry}-{mode}.png")
                if args.capture:
                    from PIL import Image

                    u.SendMessageW(canvas, 0x802D, 0, 0)
                    frame, canvas_rect = w.RECT(), w.RECT()
                    u.GetWindowRect(hwnd, c.byref(frame))
                    u.GetWindowRect(canvas, c.byref(canvas_rect))
                    image_path = folder / f"code-{entry}-{mode}.png"
                    with (
                        Image.open(image_path) as screenshot,
                        Image.open(str(metrics) + ".canvas.bmp") as preview,
                    ):
                        screenshot.paste(
                            preview, (canvas_rect.left - frame.left, canvas_rect.top - frame.top)
                        )
                        screenshot.save(image_path)
            command(hwnd, 103)
        set_text(edit, "")
        print("PASS: typed and pasted JSON fences render a code block with a copy button")

        # Exercise the actual split handle in both layouts and themes, before typing.
        def bounds_in_panel(window):
            rect = w.RECT()
            u.GetWindowRect(window, c.byref(rect))
            u.MapWindowPoints(None, panel, c.byref(rect), 2)
            return rect

        u.GetClientRect.argtypes = [w.HWND, c.POINTER(w.RECT)]
        u.MapWindowPoints.argtypes = [w.HWND, w.HWND, c.c_void_p, w.UINT]
        for width, height, vertical in ((1100, 780, True), (850, 780, False)):
            resize_window(width, height)
            time.sleep(0.15)
            for night in (True, False):
                if not night:
                    command(hwnd, 103)
                time.sleep(0.1)
                panel_rect = w.RECT()
                u.GetClientRect(panel, c.byref(panel_rect))
                before = bounds_in_panel(canvas)
                gap = round(4 * u.GetDpiForWindow(hwnd) / 96)
                x = before.left - gap if vertical else panel_rect.right // 2
                y = (before.top + before.bottom) // 2 if vertical else before.top - gap
                delta = round(80 * u.GetDpiForWindow(hwnd) / 96)
                end_x, end_y = (x + delta, y) if vertical else (x, y + delta)

                def drag(start_x, start_y, finish_x, finish_y):
                    u.SendMessageW(panel, 0x0201, 1, start_x | (start_y << 16))
                    u.SendMessageW(panel, 0x0200, 1, finish_x | (finish_y << 16))
                    u.SendMessageW(panel, 0x0202, 0, finish_x | (finish_y << 16))

                drag(x, y, end_x, end_y)
                after = bounds_in_panel(canvas)
                movement = after.left - before.left if vertical else after.top - before.top
                assert abs(movement - delta) <= 2, "split grip must resize the preview"
                assert text(edit) == "", "split drag must not edit the draft"
                time.sleep(0.1)
                capture(
                    f"split-{'vertical' if vertical else 'horizontal'}-{'dark' if night else 'light'}.png"
                )
                if args.capture:
                    # PrintWindow cannot capture the D2D child. Composite its
                    # software-rendered test capture into the native chrome image.
                    from PIL import Image

                    u.SendMessageW(canvas, 0x802D, 0, 0)
                    canvas_image = Image.open(str(metrics) + ".canvas.bmp")
                    frame, canvas_rect = w.RECT(), w.RECT()
                    u.GetWindowRect(hwnd, c.byref(frame))
                    u.GetWindowRect(canvas, c.byref(canvas_rect))
                    image_path = (
                        folder
                        / f"split-{'vertical' if vertical else 'horizontal'}-{'dark' if night else 'light'}.png"
                    )
                    with Image.open(image_path) as screenshot:
                        screenshot.paste(
                            canvas_image, (canvas_rect.left - frame.left, canvas_rect.top - frame.top)
                        )
                        screenshot.save(image_path)
                drag(end_x, end_y, x, y)
                # Watch every resize step with populated content. An intermediate
                # full-window canvas move can copy source pixels into the preview.
                set_text(edit, code_source)
                time.sleep(0.5)

                def probe(index):
                    return u.SendMessageW(hwnd, 0x802E, index, 0)

                u.SendMessageW(panel, 0x0201, 1, x | (y << 16))
                for step in list(range(1, 17)) + list(range(15, -1, -1)):
                    move_x = x + round(delta * step / 16) if vertical else x
                    move_y = y if vertical else y + round(delta * step / 16)
                    viewport = probe(3)
                    u.SendMessageW(panel, 0x0200, 1, move_x | (move_y << 16))
                    assert probe(0) == 1, "drag must move the canvas directly to its final bounds"
                    assert probe(1) == 1, (
                        "drag must present one completed preview before returning",
                        vertical,
                        night,
                        step,
                        probe(0),
                        probe(1),
                    )
                    assert probe(2) == 0, "resize must keep formatted preview active"
                    assert probe(3) == viewport, "split drag must not relayout the whole application"
                    assert (
                        u.SendMessageW(hwnd, 0x8029, 0, 0) == 1
                    ), "each drag frame needs a matching D2D buffer"
                u.SendMessageW(panel, 0x0202, 0, x | (y << 16))
                assert text(edit) == code_source, "rapid resizing must preserve the source"
                # Emulate stale document pixels left behind by a moved pane.
                # A normal paint (without WM_ERASEBKGND) must clear the whole
                # margin, including the space between the scrollbar and grip.
                source_rect, preview_rect = bounds_in_panel(edit), bounds_in_panel(canvas)
                margin = (
                    w.RECT(source_rect.right, source_rect.top, preview_rect.left, panel_rect.bottom)
                    if vertical
                    else w.RECT(0, source_rect.bottom, panel_rect.right, preview_rect.top)
                )
                g = c.WinDLL("gdi32")
                g.CreateSolidBrush.argtypes = [w.DWORD]
                g.CreateSolidBrush.restype = w.HBRUSH
                g.DeleteObject.argtypes = [w.HANDLE]
                g.GetPixel.argtypes = [w.HDC, c.c_int, c.c_int]
                g.GetPixel.restype = w.DWORD
                u.GetDC.argtypes = [w.HWND]
                u.GetDC.restype = w.HDC
                u.ReleaseDC.argtypes = [w.HWND, w.HDC]
                u.FillRect.argtypes = [w.HDC, c.POINTER(w.RECT), w.HBRUSH]
                u.InvalidateRect.argtypes = [w.HWND, c.POINTER(w.RECT), w.BOOL]
                u.UpdateWindow.argtypes = [w.HWND]
                dc = u.GetDC(panel)
                poison = g.CreateSolidBrush(0xFF00FF)
                u.FillRect(dc, c.byref(margin), poison)
                g.DeleteObject(poison)
                u.ReleaseDC(panel, dc)
                u.InvalidateRect(panel, c.byref(margin), False)
                u.UpdateWindow(panel)
                dc = u.GetDC(panel)
                sample_x = margin.left + 1 if vertical else margin.right // 3
                sample_y = margin.top + 20 if vertical else margin.top + 1
                actual = g.GetPixel(dc, sample_x, sample_y)
                u.ReleaseDC(panel, dc)
                expected = 0x191310 if night else 0xFDFBFA
                assert actual == expected, (
                    "divider margin retains stale document pixels",
                    vertical,
                    night,
                    hex(actual),
                )
                set_text(edit, "")
                time.sleep(0.5)
            command(hwnd, 103)  # Restore dark theme.
        resize_window(1100, 780)
        print(
            "PASS: split grips resize both layouts/themes with one final canvas move and completed preview per drag step"
        )
        navigation_source = (
            "[Jump](#%64estination-1)\n\n## Destination\n\n" + "Paragraph before destination.\n\n" * 200
        )
        destination_markup = "<table><tr><td><h2>Destination</h2></td></tr></table>"
        navigation_source += destination_markup + "\n\n" + "Paragraph after destination.\n\n" * 80
        set_text(edit, navigation_source)
        wait(lambda: "0 warnings" in text(u.GetDlgItem(panel, 9)), "navigation fixture validation")
        time.sleep(0.7)
        u.SendMessageW(edit, 0x00B6, 0, -u.SendMessageW(edit, 0x00CE, 0, 0))
        wait(lambda: u.SendMessageW(hwnd, 0x8028, 0, 0) == 1, "source drives preview to link")
        scale = u.GetDpiForWindow(hwnd) / 96
        point = round(40 * scale) | (round(8 * scale) << 16)
        u.SendMessageW(canvas, 0x0201, 1, point)
        u.SendMessageW(canvas, 0x0202, 0, point)
        destination_line = u.SendMessageW(edit, 0x0436, 0, navigation_source.rindex(destination_markup))
        wait(
            lambda: u.SendMessageW(edit, 0x00CE, 0, 0) >= destination_line - 1,
            "preview heading link moves source to destination",
        )
        time.sleep(0.5)  # Allow lazy look-ahead to run after navigation.
        assert (
            u.SendMessageW(edit, 0x00CE, 0, 0) >= destination_line - 1
        ), "Heading navigation must not snap back"
        print("PASS: encoded duplicate-heading links reach the second heading and survive lazy layout")
        scroll_image = folder / "scroll.svg"
        scroll_image.write_text(
            '<svg xmlns="http://www.w3.org/2000/svg" width="400" height="1200">'
            '<rect width="400" height="1200" fill="blue"/></svg>',
            encoding="utf-8",
        )
        footer_tables = (
            "<table>\n<tfoot><tr><td>Footer without spans</td></tr></tfoot>\n"
            "<tbody><tr><td>Body without spans</td></tr></tbody>\n</table>\n"
            '<table>\n<tfoot><tr><td colspan="2">Footer with spans</td></tr></tfoot>\n'
            '<tbody><tr><td colspan="2">Body with spans</td></tr></tbody>\n</table>\n'
        )
        scroll_source = (
            "# Scroll å\n\n"
            + (
                f"![]({scroll_image.as_posix()})\n\n"
                '<div data-example="<p>Hidden attribute</p>">\n<!--\n<p>Hidden comment</p>\n'
                + "Hidden source line å.\n" * 120
                + "-->\n<table>\n"
                + '<tbody><tr><td colspan="2">Before HTML image</td></tr></tbody>\n' * 20
                + "</table>\n"
                + footer_tables
                + f'<p>HTML caption</p>\n<img src="{scroll_image.as_posix()}">\n</div>\n\n'
            )
            * 5
            + "## Aligned section\n\n"
            + "Paragraph after images.\n\n" * 80
        )
        set_text(edit, scroll_source)
        wait(lambda: "0 warnings" in text(u.GetDlgItem(panel, 9)), "scroll fixture validation")
        time.sleep(0.7)
        for marker in ("<tbody>", "<tfoot>", "<p>HTML caption"):
            position = scroll_source.index(marker)
            target_line = u.SendMessageW(edit, 0x0436, 0, position)
            u.SendMessageW(edit, 0x00B6, 0, target_line - u.SendMessageW(edit, 0x00CE, 0, 0))
            wait(
                lambda: abs(u.SendMessageW(hwnd, 0x8028, 0, 0) - 1 - position) < 3,
                "preview anchors ignore hidden markup and retain table row-group locations",
            )
        section = scroll_source.index("## Aligned section")
        line = u.SendMessageW(edit, 0x0436, 0, section)
        u.SendMessageW(edit, 0x00B6, 0, line - u.SendMessageW(edit, 0x00CE, 0, 0))
        wait(
            lambda: abs(u.SendMessageW(hwnd, 0x8028, 0, 0) - 1 - section) < 3,
            "source section aligns after tall Markdown and HTML images",
        )
        for direction in (0, 1, 0):  # Native preview scrollbar scrolls both panes.
            u.SendMessageW(hwnd, 0x0115, direction, 0)
            time.sleep(0.1)
        assert u.SendMessageW(edit, 0x00CE, 0, 0) < line, "preview scrolling moves source backwards"
        u.SendMessageW(hwnd, 0x0115, 6, 0)  # SB_TOP
        wait(lambda: u.SendMessageW(edit, 0x00CE, 0, 0) == 0, "preview returns source to top")
        print(
            "PASS: source and preview align across hidden markup, reordered footers, table bands, and tall images in both directions"
        )
        wrapped_source = (
            "# Wrapped source\n\n"
            + ("A long protocol paragraph with `inline code` and readable words. " * 30 + "\n\n") * 8
            + "### AI Assistant\n\n"
            + "Following paragraph.\n\n" * 80
        )
        set_text(edit, wrapped_source)
        time.sleep(0.8)
        wrapped_lines = u.SendMessageW(edit, 0x00BA, 0, 0)
        assert wrapped_lines > wrapped_source.count("\n") + 40, "split source must wrap long paragraphs"
        assert text(edit) == wrapped_source, "soft wrapping must not alter source"
        heading = wrapped_source.index("### AI Assistant")
        heading_line = u.SendMessageW(edit, 0x0436, 0, heading)
        u.SendMessageW(edit, 0x00B6, 0, heading_line - u.SendMessageW(edit, 0x00CE, 0, 0))
        wait(
            lambda: abs(u.SendMessageW(hwnd, 0x8028, 0, 0) - 1 - heading) < 3,
            "wrapped source heading aligns with preview",
        )
        for direction in (0, 1, 0):
            u.SendMessageW(hwnd, 0x0115, direction, 0)
            time.sleep(0.1)
        assert u.SendMessageW(edit, 0x00CE, 0, 0) < heading_line
        command(panel, 12)
        wait(
            lambda: u.SendMessageW(edit, 0x00BA, 0, 0) == wrapped_source.count("\n") + 1,
            "full-width source restores unwrapped lines",
        )
        command(panel, 12)
        wait(lambda: u.SendMessageW(edit, 0x00BA, 0, 0) == wrapped_lines, "split source wraps again")
        assert text(edit) == wrapped_source, "view changes preserve source"
        capture("wrapped-source.png")
        print("PASS: split source wraps long paragraphs, synchronizes both ways, and preserves text")
        set_text(edit, scroll_source)
        time.sleep(0.8)
        for mode in ("dark", "light"):
            if mode == "light":
                command(hwnd, 103)
                time.sleep(0.15)
            # Let lazy layouts settle before reaching the final bottom boundary.
            for settle in range(4):
                u.SendMessageW(hwnd, 0x0115, 7, 0)  # SB_BOTTOM
                time.sleep(0.3)
            bottom_position = u.SendMessageW(hwnd, 0x8028, 0, 0)
            u.SendMessageW(edit, 0x0115, 6, 0)  # Source SB_TOP.
            wait(lambda: u.SendMessageW(hwnd, 0x8028, 0, 0) == 1, "source returns preview to top")
            u.SendMessageW(edit, 0x0115, 7, 0)  # Source SB_BOTTOM.
            wait(
                lambda: u.SendMessageW(hwnd, 0x8028, 0, 0) == bottom_position,
                f"{mode} source bottom reaches preview bottom across tall images and tables",
            )
            for step in range(5):
                u.SendMessageW(edit, 0x020A, ((-120) & 0xFFFF) << 16, 0)
                time.sleep(0.03)
                assert (
                    u.SendMessageW(hwnd, 0x8028, 0, 0) == bottom_position
                ), f"{mode} source wheel moved preview away from bottom"
            bottom_samples = []
            for step in range(30):
                u.SendMessageW(canvas, 0x020A, ((-120) & 0xFFFF) << 16, 0)
                for sample in range(20):
                    time.sleep(0.01)
                    position = u.SendMessageW(hwnd, 0x8028, 0, 0)
                    bottom_samples.append(position)
            assert all(position == bottom_position for position in bottom_samples), (
                f"{mode} preview moved at bottom: {bottom_position} -> "
                f"{min(bottom_samples)}..{max(bottom_samples)} (last {bottom_samples[-1]})"
            )
            for step in range(80):
                # Exercise both source-driven and preview-driven rapid scrolling.
                u.SendMessageW(hwnd, 0x0115, 1 if step % 20 < 10 else 0, 0)
                delta = -120 if step % 20 < 10 else 120
                u.SendMessageW(edit, 0x020A, (delta & 0xFFFF) << 16, 0)
                check_scrollbar_clipping(edit)
            capture(f"scrollbar-{mode}.png")
        command(hwnd, 103)
        time.sleep(0.15)
        print("PASS: native scrollbar areas stay excluded during rapid scrolling in both themes")
        source = "# Hello å\n\nText and [broken](#missing).\n"
        set_text(edit, source)
        wait(lambda: "1 warning" in text(u.GetDlgItem(panel, 9)), "live validation")
        assert u.SendMessageW(hwnd, 0x0011, 0, 1) == 0, "dirty draft must veto update restart"
        command(panel, 9)
        time.sleep(0.1)
        capture("editor-dark.png")
        u.SendMessageW(edit, 0x00B1, 2, 7)
        command(panel, 64)
        statistics = dialog("Document statistics")
        summary = "\n".join(text(h) for h in windows(process.pid, statistics) if class_name(h) == "Static")
        assert "Selection\n1 word" in summary and "5 characters" in summary, summary
        assert "Line 1" in summary and "Column 3" in summary, summary
        capture("statistics-dark.png", statistics)
        command(statistics, 2)
        wait(lambda: not u.IsWindowVisible(statistics), "close statistics")
        assert text(edit) == source
        print("PASS: optional statistics report source, selection and position without changing the draft")
        for action, title in ((51, "Replace"),):
            command(panel, action)
            find = dialog(title)
            check_dialog_theme(find, True)
            set_text(u.GetDlgItem(find, 0x480), "Hello")
            if title == "Replace":
                set_text(u.GetDlgItem(find, 0x481), "World")
            capture(title.lower() + "-dark.png", find)
            command(hwnd, 103)
            time.sleep(0.1)
            check_dialog_theme(find, False)
            capture(title.lower() + "-light.png", find)
            command(hwnd, 103)
            if title == "Replace":
                replace_all = next(
                    h for h in windows(process.pid, find) if text(h).replace("&", "") == "Replace All"
                )
                u.PostMessageW(replace_all, 0x00F5, 0, 0)  # BM_CLICK
                wait(lambda: "World" in text(edit), "themed Replace All")
                u.SendMessageW(edit, 0x00C7, 0, 0)
                wait(lambda: text(edit) == source, "themed Replace All undo")
                # All three dialog actions must use the reader's word boundaries.
                prefix = "𐐀cat cat𠀀 _cat cat_ cat\u0301 écat cat猫 "
                set_text(edit, prefix + "cat. cat!")
                u.SendMessageW(edit, 0x00B1, 0, 0)
                set_text(u.GetDlgItem(find, 0x480), "cat")
                set_text(u.GetDlgItem(find, 0x481), "dog")
                whole = u.GetDlgItem(find, 0x410)
                if not u.SendMessageW(whole, 0x00F0, 0, 0):
                    u.SendMessageW(whole, 0x00F5, 0, 0)
                u.SendMessageW(u.GetDlgItem(find, 1), 0x00F5, 0, 0)
                position = len(prefix.encode("utf-16le")) // 2
                assert u.SendMessageW(edit, 0x00B0, 0, 0) == position + ((position + 3) << 16)
                u.SendMessageW(u.GetDlgItem(find, 0x400), 0x00F5, 0, 0)
                wait(lambda: text(edit) == prefix + "dog. cat!", "replace a whole word")
                u.PostMessageW(replace_all, 0x00F5, 0, 0)
                wait(lambda: text(edit) == prefix + "dog. dog!", "replace remaining whole words")
                set_text(edit, source)
                print("PASS: whole-word Find Next, Replace and Replace All agree")
            command(find, 2)
            wait(lambda: not u.IsWindowVisible(find), "close find dialog")
        print("PASS: Replace follows dark/light theme while open")
        command(panel, 3)
        unsaved = dialog("Unsaved Markdown")
        check_dialog_theme(unsaved, True)
        capture("unsaved-dark.png", unsaved)
        command(unsaved, 2)
        for night in (True, False):
            if not night:
                command(hwnd, 103)
                time.sleep(0.1)
            pickers = [(54, "Open"), (20, "Save As")]
            if args.print_dialogs:
                pickers.append((60, "Print"))
            for action, title in pickers:
                command(panel, action)
                picker = dialog(title)
                if title in ("Open", "Save As"):
                    wait(
                        lambda: any(
                            class_name(h) == "SHELLDLL_DefView" for h in windows(process.pid, picker)
                        ),
                        "Explorer-style " + title + " dialog",
                    )
                    assert not u.GetPropW(picker, "VolturaDialogColors")
                else:
                    check_dialog_theme(picker, night)
                mode = "dark" if night else "light"
                capture(title.lower().replace(" ", "-") + "-" + mode + ".png", picker)
                if title == "Print":
                    cancel = next(
                        h for h in windows(process.pid, picker) if text(h).replace("&", "") == "Cancel"
                    )
                    u.PostMessageW(cancel, 0x00F5, 0, 0)
                else:
                    command(picker, 2)
                wait(lambda: not u.IsWindowVisible(picker), "cancel " + title)
        command(hwnd, 103)
        print("PASS: Explorer-style Open/Save and themed print pickers in both app themes")
        command(hwnd, 103)
        time.sleep(0.15)
        capture("editor-light.png")
        # Make the whole insertion one undoable change, including a multiline helper.
        u.SendMessageW(edit, 0x00B1, 2, 7)
        command(panel, 5)
        wait(lambda: "**Hello**" in text(edit), "bold selection")
        u.SendMessageW(edit, 0x00C7, 0, 0)
        assert text(edit) == source
        u.SendMessageW(edit, 0x00B1, 2, 7)
        command(panel, 11)
        wait(lambda: "<u>Hello</u>" in text(edit), "underline selection")
        u.SendMessageW(edit, 0x00C7, 0, 0)
        assert text(edit) == source
        u.SendMessageW(edit, 0x00B1, len(source), len(source))
        command(panel, 30)
        table = dialog("Insert table")
        check_dialog_theme(table, False)
        capture("table-light.png", table)
        set_text(u.GetDlgItem(table, 201), "2")
        set_text(u.GetDlgItem(table, 202), "3")
        command(table, 1)
        wait(lambda: "| Header 1 | Header 2 | Header 3 |" in text(edit), "table insertion")
        command(panel, 7)
        link = dialog("Insert link")
        set_text(u.GetDlgItem(link, 201), "Home")
        set_text(u.GetDlgItem(link, 202), "https://voltura.se")
        command(link, 1)
        wait(lambda: "[Home](<https://voltura.se>)" in text(edit), "link insertion")
        image_path = folder / "image #1%20&copy; å.svg"
        image_path.write_text(
            '<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24"><rect width="24" height="24" fill="blue"/></svg>',
            encoding="utf-8",
        )
        at = len(text(edit))
        u.SendMessageW(edit, 0x00B1, at, at)
        for night in (True, False):
            command(hwnd, 103)
            command(panel, 15)
            image_dialog = dialog("Insert image")
            check_dialog_theme(image_dialog, night)
            capture("image-" + ("dark" if night else "light") + ".png", image_dialog)
            command(image_dialog, 2)
        command(panel, 15)
        image_dialog = dialog("Insert image")
        set_text(u.GetDlgItem(image_dialog, 201), "Local image")
        set_text(u.GetDlgItem(image_dialog, 202), str(image_path))
        command(image_dialog, 1)
        wait(
            lambda: "![Local image](<image%20%231%2520%26copy;%20å.svg>)" in text(edit),
            "reserved-character image insertion",
        )
        at = len(text(edit))
        u.SendMessageW(edit, 0x00B1, at, at)
        before_placeholder = text(edit)
        command(panel, 15)
        image_dialog = dialog("Insert image")
        command(image_dialog, 204)
        wait(lambda: "![Image description](<path/to/image.png>)" in text(edit), "image placeholder")
        u.SendMessageW(edit, 0x00C7, 0, 0)
        assert text(edit) == before_placeholder
        draft = text(edit)
        command(hwnd, 162)
        wait(lambda: path.exists() and " *" not in text(hwnd), "first save")
        assert path.read_text(encoding="utf-8") == draft
        command(panel, 2)
        wait(lambda: not u.IsWindowVisible(edit), "draft preview")

        def preview_painted():
            if not metrics.exists():
                return False
            return any(
                row.get("edit_preview_painted") and row["source"] == 0 and row["first_kind"] == 1
                for row in (
                    json.loads(line) for line in metrics.read_text().splitlines() if line.endswith("}")
                )
            )

        wait(preview_painted, "formatted heading preview paint")
        time.sleep(0.2)
        capture("preview-light.png")
        command(panel, 2)
        wait(lambda: u.IsWindowVisible(edit), "return to source")
        assert text(edit) == draft
        command(panel, 12)
        canvas = next(h for h in windows(process.pid, hwnd) if class_name(h) == "VolturaMarkdownCanvas")
        wait(lambda: u.IsWindowVisible(canvas) and u.IsWindowVisible(edit), "live preview panes")
        live_source = draft + "\n## Live update\n"
        set_text(edit, live_source)

        def live_painted():
            return any(
                row.get("live") and row.get("source_focus") and row.get("source_units") == len(live_source)
                for row in (
                    json.loads(line) for line in metrics.read_text().splitlines() if line.endswith("}")
                )
            )

        wait(live_painted, "live revision painted without moving editor focus")
        # Content refreshes must not run the window-resize path or move its
        # icons. Exercise repeated revisions in both themes and pane layouts.
        for narrow in (False, True):
            resize_window(720 if narrow else 1100, 780)
            for dark_refresh in (True, False):
                command(hwnd, 103)
                time.sleep(0.2)
                viewport = u.SendMessageW(hwnd, 0x802E, 3, 0)
                icon_paints = u.SendMessageW(hwnd, 0x802E, 4, 0)
                canvas_before = w.RECT()
                u.GetWindowRect(canvas, c.byref(canvas_before))
                for revision in range(3):
                    live_source += "More live text.\n"
                    set_text(edit, live_source)
                    wait(live_painted, "stable live content refresh")
                    assert (
                        u.SendMessageW(hwnd, 0x802E, 3, 0) == viewport
                    ), "typing must not resize the application"
                    assert (
                        u.SendMessageW(hwnd, 0x802E, 4, 0) == icon_paints
                    ), "typing must not repaint unchanged header icons"
                    canvas_after = w.RECT()
                    u.GetWindowRect(canvas, c.byref(canvas_after))
                    assert bytes(canvas_before) == bytes(
                        canvas_after
                    ), "preview geometry must stay stable while typing"
        resize_window(1100, 780)
        print("PASS: repeated live revisions preserve preview geometry in both themes and layouts")
        source_rect, preview_rect = w.RECT(), w.RECT()
        u.GetWindowRect(edit, c.byref(source_rect))
        u.GetWindowRect(canvas, c.byref(preview_rect))
        assert source_rect.right < preview_rect.left, "Wide live preview must be side by side"
        capture("live-light.png")
        resize_window(720, 780)
        u.GetWindowRect(edit, c.byref(source_rect))
        u.GetWindowRect(canvas, c.byref(preview_rect))
        assert source_rect.bottom < preview_rect.top, "Narrow live preview must stack"
        assert u.IsWindowVisible(u.GetDlgItem(panel, 10)), "Narrow toolbar needs overflow"
        resize_window(1100, 780)
        command(panel, 12)
        wait(lambda: not u.IsWindowVisible(canvas), "disable live preview")
        command(hwnd, 125)
        wait(lambda: not u.IsWindowVisible(panel), "help while editing")
        command(hwnd, 161)
        wait(lambda: u.IsWindowVisible(panel) and " *" in text(hwnd), "return from help to modified editor")
        assert text(edit) == live_source
        u.SendMessageW(edit, 0x00B1, len(live_source), len(live_source))
        command(panel, 13)
        wait(lambda: "```\ncode\n```" in text(edit), "code toolbar helper")
        draft = text(edit)
        command(hwnd, 162)
        wait(lambda: " *" not in text(hwnd), "save live-edited source")
        if args.print_dialogs:
            command(panel, 60)
            print_dialog = dialog("Print")
            assert any(
                "Microsoft Print to PDF" in text(h) for h in windows(process.pid, print_dialog)
            ), "PDF test printer must be selected before printing"
            check_dialog_theme(print_dialog, False)
            command(print_dialog, 1)
            pdf_dialog = dialog("Save As")
            assert not u.GetPropW(pdf_dialog, "VolturaDialogColors")
            pdf_path = folder / "themed-print.pdf"
            set_text(filename_edit(pdf_dialog), str(pdf_path))
            command(pdf_dialog, 1)
            completed = dialog("Print / PDF")
            assert pdf_path.read_bytes().startswith(b"%PDF") and pdf_path.stat().st_size > 1000
            command(completed, 2)
            print("PASS: themed print selection and PDF destination produce a valid PDF")
        # Save As uses the native chooser and leaves the old file intact.
        command(hwnd, 163)
        save_dialog = dialog("Save As")
        name_edit = filename_edit(save_dialog)
        guarded_path = folder / "overwrite-guard.md"
        guarded_path.write_text("keep", encoding="utf-8")
        set_text(name_edit, str(guarded_path))
        command(save_dialog, 1)
        overwrite = wait(
            lambda: next(
                (
                    h
                    for h in windows(process.pid)
                    if class_name(h) == "#32770"
                    and text(h) == "Confirm Save As"
                    and any(
                        class_name(child) == "Button" and text(child) == "&No"
                        for child in windows(process.pid, h)
                    )
                ),
                None,
            ),
            "native overwrite confirmation",
        )
        assert not u.GetPropW(overwrite, "VolturaDialogColors")
        capture("overwrite-light.png", overwrite)
        no_button = next(
            h for h in windows(process.pid, overwrite) if class_name(h) == "Button" and text(h) == "&No"
        )
        u.PostMessageW(no_button, 0x00F5, 0, 0)
        save_dialog = dialog("Save As")
        name_edit = filename_edit(save_dialog)
        assert guarded_path.read_text(encoding="utf-8") == "keep"
        second_path = folder / "saved-as.md"
        set_text(name_edit, str(second_path))
        command(save_dialog, 1)
        wait(lambda: second_path.exists() and "saved-as.md" in text(hwnd), "Save As completion")

        def saved_paths_match():
            values = [
                row["edit_saved_path_matches"]
                for row in (
                    json.loads(line) for line in metrics.read_text().splitlines() if line.endswith("}")
                )
                if "edit_saved_path_matches" in row
            ]
            return len(values) >= 3 and all(values)

        wait(saved_paths_match, "file actions follow Save As without preview")
        assert path.read_text(encoding="utf-8") == draft
        set_text(edit, draft + "\nunsaved\n")
        second_path.write_text("external", encoding="utf-8")
        command(hwnd, 162)
        conflict = dialog("File changed")
        command(conflict, 2)
        time.sleep(0.1)
        assert second_path.read_text(encoding="utf-8") == "external" and "unsaved" in text(edit)
        command(hwnd, 162)
        conflict = dialog("File changed")
        second_path.write_text("changed again while confirming", encoding="utf-8")
        command(conflict, 6)
        wait(lambda: not u.IsWindow(conflict), "first conflict closed")
        conflict = dialog("File changed")
        assert second_path.read_text(encoding="utf-8") == "changed again while confirming"
        command(conflict, 6)
        wait(lambda: " *" not in text(hwnd), "explicit overwrite")
        assert "unsaved" in second_path.read_text(encoding="utf-8")
        set_text(edit, draft + "discard me")
        command(hwnd, 164)
        unsaved = dialog("Unsaved Markdown")
        check_dialog_theme(unsaved, False)
        capture("unsaved-light.png", unsaved)
        command(unsaved, 2)
        time.sleep(0.1)
        assert editor_window(), "Cancel must preserve editing"
        command(hwnd, 164)
        command(dialog("Unsaved Markdown"), 7)
        wait(lambda: not editor_window(), "discard draft")
        wait(
            lambda: u.SendMessageW(hwnd, 0x8029, 0, 0) == 1,
            "reader rendering buffer matches canvas after leaving live edit",
        )
        assert "discard me" not in second_path.read_text(encoding="utf-8")
        for window_width in (1100, 720):
            resize_window(window_width, 780)
            command(hwnd, 161)
            panel = wait(editor_window, "reopen saved document for scaling regression")
            edit = source_control(panel)
            if not u.IsWindowVisible(edit):
                command(panel, 2)
            if text(u.GetDlgItem(panel, 12)) != "Split (active)":
                command(panel, 12)
            wait(lambda: u.IsWindowVisible(canvas), "live preview before returning to reader")
            time.sleep(0.3)  # Let the posted preview layout and paint finish before leaving.
            u.GetWindowRect(canvas, c.byref(preview_rect))
            u.GetWindowRect(hwnd, c.byref(source_rect))
            if window_width == 1100:
                assert preview_rect.right - preview_rect.left < source_rect.right - source_rect.left - 100
            else:
                u.GetWindowRect(edit, c.byref(source_rect))
                assert source_rect.bottom < preview_rect.top, "Compact live preview must be stacked"
            wait(lambda: u.SendMessageW(hwnd, 0x8029, 0, 0) == 1, "preview rendering buffer matches canvas")
            command(hwnd, 164)
            wait(lambda: not editor_window(), "leave live editing without resizing parent")
            wait(
                lambda: u.SendMessageW(hwnd, 0x8029, 0, 0) == 1,
                "reader rendering buffer matches expanded canvas",
            )
        print("PASS: leaving side-by-side and stacked live editing keeps reader scaling correct")
        # Reader mode stays non-editable; Ctrl+N equivalent menu action creates untitled drafts.
        command(hwnd, 160)
        panel = wait(editor_window, "untitled draft")
        assert "Untitled" in text(hwnd)
        command(hwnd, 164)
        wait(lambda: not editor_window(), "finish clean untitled draft")
        resize_window(720, 780)
        command(hwnd, 160)
        panel = wait(editor_window, "compact untitled draft")
        wait(
            lambda: text(u.GetDlgItem(panel, 12)) == "Split"
            and text(u.GetDlgItem(panel, 17)) == "Source (active)",
            "compact source-first mode",
        )
        wait(lambda: not u.IsWindowVisible(canvas), "compact source/preview toggle")
        command(hwnd, 164)
        wait(lambda: not editor_window(), "finish compact untitled draft")
        wait(
            lambda: u.SendMessageW(hwnd, 0x8029, 0, 0) == 1,
            "reader rendering buffer matches canvas after leaving compact edit",
        )
        assert (
            u.SendMessageW(hwnd, 0x0011, 0, 1) == 1
        ), "Clean untitled reader must allow manual-update restart"
        u.SendMessageW(hwnd, 0x0016, 0, 1)  # Cancel simulated session end and clean its snapshot.
        u.PostMessageW(hwnd, 0x0010, 0, 0)
        process.wait(timeout=10)
        print(
            "PASS: missing-file create, helpers, validation, live/toggle preview, save/Save As, conflict, discard/cancel, restart veto, new draft"
        )
    finally:
        if process.poll() is None:
            process.terminate()
            process.wait(timeout=10)
# Sustained typing must checkpoint even without an idle pause. Keep all recovery data isolated.
profile = folder / "profile"
environment = {**os.environ, "LOCALAPPDATA": str(profile)}
recovery_dir = profile / "Voltura" / "Markdown" / "Recovery"
process = subprocess.Popen([str(executable), "--no-preferences"], env=environment)
try:
    hwnd = wait(
        lambda: next((h for h in windows(process.pid) if class_name(h) == "VolturaMarkdownWindow"), None),
        "recovery test window",
    )
    command(hwnd, 160)
    panel = wait(editor_window, "recovery test editor")
    edit = source_control(panel)
    for index in range(50):
        u.SendMessageW(edit, 0x0102, ord("x"), 1)
        time.sleep(0.08)
    assert text(edit) == "x" * 50, "Recovery test must type into the native source control"
    snapshots = list(recovery_dir.glob("*.draft"))
    assert snapshots, "Continuous typing must write recovery data before the first typing pause"
    process.kill()
    process.wait(timeout=10)
    recovered = subprocess.run(
        [str(root / "build/Release/edit_tests.exe"), "--list-recovery"],
        env=environment,
        capture_output=True,
        check=True,
    )
    assert b"xxxxxxxxxx" in recovered.stdout, "A crashed process must expose its checkpoint for recovery"
finally:
    if process.poll() is None:
        process.kill()
        process.wait(timeout=10)
print("PASS: continuous-typing recovery checkpoint and crashed-session discovery")

# A normal discard waits for owned recovery cleanup before process exit.
process = subprocess.Popen([str(executable), "--no-preferences"], env=environment)
try:
    hwnd = wait(
        lambda: next((h for h in windows(process.pid) if class_name(h) == "VolturaMarkdownWindow"), None),
        "discard recovery test window",
    )
    command(hwnd, 160)
    panel = wait(editor_window, "discard recovery test editor")
    edit = source_control(panel)
    recover_button = wait(lambda: u.GetDlgItem(panel, 16), "Recover command")
    wait(lambda: u.IsWindowVisible(recover_button), "automatic discovery of crashed draft")
    command(panel, 16)
    chooser = dialog("Recover draft")
    set_text(u.GetDlgItem(chooser, 210), "no such draft")
    wait(lambda: not u.IsWindowEnabled(u.GetDlgItem(chooser, 1)), "empty recovery filter")
    set_text(u.GetDlgItem(chooser, 210), "xxxxxxxx")
    wait(lambda: "xxxxxxxx" in text(u.GetDlgItem(chooser, 212)), "draft preview")
    capture("recover-draft.png", chooser)
    command(chooser, 1)
    command(dialog("Recovered draft"), 2)
    wait(lambda: text(edit).startswith("xxxxxxxx") and " *" in text(hwnd), "unsaved recovered source")
    assert not u.IsWindowVisible(recover_button), "restored draft no longer offered in this editor"
    print("PASS: Recover appears after a crash, filters and previews drafts, then opens an unsaved copy")
    set_text(edit, "discard recovery")
    wait(lambda: list(recovery_dir.glob(f"{process.pid}-*.draft")), "discard checkpoint")
    u.PostMessageW(hwnd, 0x0010, 0, 0)
    command(dialog("Unsaved Markdown"), 7)
    process.wait(timeout=10)
    assert not list(recovery_dir.glob(f"{process.pid}-*.draft")), "Discard must not reappear as recovery"
finally:
    if process.poll() is None:
        process.kill()
        process.wait(timeout=10)
print("PASS: normal discard drains recovery cleanup")
print(f"Artifacts: {folder}")
