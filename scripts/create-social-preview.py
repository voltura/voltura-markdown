"""Render both sharing cards from local site styles and native reader captures.

Development only. Run with uv run --no-project --with playwright python
scripts/create-social-preview.py. Pages serves the checked-in PNGs directly.
"""

from pathlib import Path
import argparse
import struct
from playwright.sync_api import sync_playwright

ROOT = Path(__file__).resolve().parents[1]
TEMPLATE = Path(__file__).with_name("social-preview.html").resolve()
CARDS = [("dark", 630, "social-preview.png"), ("light", 600, "social-preview-light.png")]


def main():
    options = argparse.ArgumentParser(description=__doc__)
    options.add_argument("--channel", choices=("chrome", "msedge", "chromium"), default="chrome")
    options.add_argument("--output", type=Path, default=ROOT / "site/assets")
    args = options.parse_args()
    rendered = {}
    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(channel=args.channel, headless=True)
        for theme, height, filename in CARDS:
            page = browser.new_page(viewport={"width": 1200, "height": height}, device_scale_factor=1)
            failures = []
            page.on("requestfailed", lambda request: failures.append(request.url))
            page.on("pageerror", lambda error: failures.append(str(error)))
            page.goto(TEMPLATE.as_uri() + "?" + theme)
            page.evaluate("() => Promise.all(Array.from(document.images, image => image.decode()))")
            page.evaluate("() => document.fonts.ready")
            if failures or not page.evaluate(
                """() => Array.from(document.fonts).some(f => f.status === 'loaded')
                   && document.querySelector('h1').getBoundingClientRect().right
                       >= document.querySelector('h1 span').getBoundingClientRect().right
                   && [...document.querySelectorAll('.brand, .window, .address')].every(element => {
                     const rect = element.getBoundingClientRect();
                     return rect.top >= 0 && rect.bottom <= innerHeight && rect.right <= innerWidth;
                   })"""
            ):
                raise RuntimeError(f"Check sharing card assets and layout for {theme}: {failures}")
            data = page.screenshot()
            if struct.unpack(">II", data[16:24]) != (1200, height):
                raise RuntimeError(f"Unexpected size for {filename}")
            rendered[filename] = data
            page.close()
        browser.close()
    args.output.mkdir(exist_ok=True, parents=True)
    for filename, data in rendered.items():
        (args.output / filename).write_bytes(data)
        print(filename, len(data))


if __name__ == "__main__":
    main()
