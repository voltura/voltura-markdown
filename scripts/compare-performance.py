"""Compare two local, instrumented x64 Release builds on the same private desktop."""

import argparse
import ctypes
import json
import pathlib
import platform
import re
import statistics
import subprocess
import sys
import tempfile
import time

from benchmark import ROOT, document, folder, launch
from test_desktop import isolate


def search(app, path):
    result = subprocess.run(
        [
            sys.executable,
            ROOT / "scripts/test-search.py",
            "--document",
            path,
            "--query",
            "Voltura",
            "--executable",
            app,
            "--measure-only",
        ],
        capture_output=True,
        check=True,
        timeout=60,
    )
    report = next(json.loads(line) for line in result.stdout.splitlines() if line.startswith(b"{"))
    return {
        "search_first_ms": report["first_match"]["search_match_paint_ms"],
        "search_count_ms": report["count"]["search_count_ms"],
        "search_next_ms": report["next_match"]["search_match_paint_ms"],
        "results": report["count"]["search_total"],
        "next_anchor": report["next_match"]["search_anchor"],
    }


def scroll(directory, output, animate):
    output.unlink(missing_ok=True)
    subprocess.run(
        [
            directory / "vmd-test.exe",
            ROOT / "tests/showcase.md",
            "--scroll-benchmark",
            output,
            "--no-preferences",
            "--exit-after",
            "35000",
        ]
        + (["--benchmark-animations"] if animate else []),
        capture_output=True,
        check=True,
        timeout=45,
    )
    result = json.loads(output.read_text(encoding="utf-8").splitlines()[-1])
    if not result["passed"] or min(result["scroll_paint_samples"], result["scroll_input_samples"]) < 1:
        raise RuntimeError(f"Scroll benchmark failed: {result}")
    return result


def editor(directory):
    result = subprocess.run([directory / "edit_tests.exe"], capture_output=True, check=True, timeout=60)
    values = {
        name.decode(): float(value)
        for name, value in re.findall(rb"(?m)^(editor_\w+_ms)=([\d.]+)", result.stdout)
    }
    if not values:
        raise RuntimeError(f"No native typing samples from {directory}")
    return values


def compare(pair, before, after):
    for key in ("results", "next_anchor", "characters", "blocks", "benchmark_forces_animation"):
        if before.get(key) != after.get(key):
            raise RuntimeError(f"Different content in comparison {pair}: {key}")


def summarize(pairs):
    summary = {}
    for key in pairs[0]["before"].keys() & pairs[0]["after"].keys():
        if (key.endswith("_ms") or key == "peak_working_set_bytes") and isinstance(
            pairs[0]["before"][key], (int, float)
        ):
            before = [sample["before"][key] for sample in pairs]
            after = [sample["after"][key] for sample in pairs]
            delta = [b - a for a, b in zip(before, after)]
            summary[key] = {
                "before": statistics.median(before),
                "after": statistics.median(after),
                "median_paired_change": statistics.median(delta),
            }
    return dict(sorted(summary.items()))


def main():
    isolate()
    options = argparse.ArgumentParser(description=__doc__)
    options.add_argument(
        "--baseline",
        type=pathlib.Path,
        required=True,
        help="Directory holding the previous instrumented Release executables",
    )
    options.add_argument("--candidate", type=pathlib.Path, default=ROOT / "build/Release")
    options.add_argument("--runs", type=int, default=6, help="Measured pairs per scenario, excluding warmup")
    options.add_argument("--sizes", type=int, nargs="+", default=[1024, 1024**2, 10 * 1024**2, 100 * 1024**2])
    options.add_argument("--output", default="compare.json")
    options.add_argument(
        "--cpu-mask",
        type=lambda value: int(value, 0),
        help="Optional Windows affinity mask for this benchmark process and its children only",
    )
    options.add_argument(
        "--scenarios",
        nargs="+",
        choices=("open", "search", "editor", "scroll", "animated"),
        default=("open", "search", "editor"),
    )
    args = options.parse_args()
    scenarios = set(args.scenarios)
    if args.runs < 1 or any(size < 1 for size in args.sizes):
        options.error("Use positive sizes and at least one pair")
    if pathlib.Path(args.output).name != args.output or not args.output.endswith(".json"):
        options.error("Output must be a JSON filename within build/bench")
    if args.cpu_mask is not None:
        if not 0 < args.cpu_mask < 2 ** (8 * ctypes.sizeof(ctypes.c_size_t)):
            options.error("Use a nonempty CPU mask that fits the host pointer size")
        set_affinity = ctypes.WinDLL("kernel32", use_last_error=True).SetProcessAffinityMask
        set_affinity.argtypes = [ctypes.c_void_p, ctypes.c_size_t]
        if not set_affinity(-1, args.cpu_mask):  # GetCurrentProcess pseudo-handle
            raise ctypes.WinError(ctypes.get_last_error())
    builds = {"before": args.baseline.resolve(), "after": args.candidate.resolve()}
    required = [] if scenarios == {"editor"} else ["vmd-test.exe"]
    if "editor" in scenarios:
        required.append("edit_tests.exe")
    for directory in builds.values():
        for name in required:
            if not (directory / name).is_file():
                options.error(f"Missing test executable {directory / name}")
    folder.mkdir(parents=True, exist_ok=True)
    output = {
        "platform": platform.platform(),
        "builds": {side: str(path) for side, path in builds.items()},
        "pairs": args.runs,
        "cpu_mask": args.cpu_mask,
        "production_bytes": {
            side: (path / "vmd.exe").stat().st_size if (path / "vmd.exe").exists() else None
            for side, path in builds.items()
        },
        "scenarios": {},
    }

    def run(name, sample):
        pairs = []
        for iteration in range(-1, args.runs):
            order = list(builds)
            if iteration % 2:
                order.reverse()
            pair = {}
            for side in order:
                try:
                    pair[side] = sample(builds[side])
                except subprocess.CalledProcessError as error:
                    sys.stderr.buffer.write(error.stdout or b"")
                    sys.stderr.buffer.write(error.stderr or b"")
                    raise
                time.sleep(0.1)
            compare(name, **pair)
            if iteration >= 0:
                pairs.append(pair)
                summary = summarize(pairs)
                output["scenarios"][name] = {"medians": summary, "samples": pairs}
                (folder / args.output).write_text(json.dumps(output, indent=2), encoding="utf-8")
        print(name, json.dumps(summary), flush=True)

    with tempfile.TemporaryDirectory(dir=folder) as temp:
        metric = pathlib.Path(temp) / "startup.jsonl"
        for size in args.sizes if "open" in scenarios else ():
            path = document(size)
            run(f"open_{size}", lambda directory: launch(directory / "vmd-test.exe", path, metric))
        if "search" in scenarios:
            path = document(10 * 1024**2)
            run("search_10MiB", lambda directory: search(directory / "vmd-test.exe", path))
        if "editor" in scenarios:
            run("native_editor", editor)
        for mode in ("scroll", "animated"):
            if mode in scenarios:
                run(
                    mode,
                    lambda directory: scroll(
                        directory, pathlib.Path(temp) / "scroll.jsonl", mode == "animated"
                    ),
                )


if __name__ == "__main__":
    main()
