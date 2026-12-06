#!/usr/bin/env python3
"""Run the terrain fetch-ahead benchmark in interleaved off/on pairs and print a table.

    python3 run_bench.py --runner build/mbgl-test-runner --tiles /path/to/tiles

The runner is the unit test binary; the benchmark is its TerrainTileWarming.Bench test. Every run
is its own process over the same camera path. Within each pair the order alternates (off then on,
on then off), and one run of every path is thrown away first, so neither setting gets the cold
start. Use --wrapper "xvfb-run -a" and the environment of your platform's headless OpenGL.
"""

import argparse
import csv
import os
import re
import shlex
import statistics
import subprocess
import sys

# The camera paths, in screen points per second and degrees per second
PATHS = {
    "slow pan": "journey=pan;speed=150;seconds=12",
    "fast pan": "journey=pan;speed=600;seconds=6",
    "gentle turn": "journey=turn;turn=8;seconds=6",
    "fast turn": "journey=turn;turn=20;seconds=6",
    # Zoom 15 needs about a quarter of the tiles of zoom 14
    "slow pan z15": "journey=pan;speed=150;seconds=12;zoom=15",
    "fast pan z15": "journey=pan;speed=600;seconds=6;zoom=15",
}

# Each request takes `latency` seconds and then its bytes at `rate` bytes per second, 20 at a time
LINKS = {
    "fast link": (0.1, 2.0e6),
    "poor link": (0.4, 0.4e6),
}

# (column, field, format, note); fields not in the line are skipped
METRICS = [
    ("missed tile-seconds while moving", lambda f: f["motionMissImage"] + f["motionMissDem"], "{:.1f}"),
    ("missed tile-seconds until loaded", lambda f: f["missImage"] + f["missDem"], "{:.1f}"),
    ("requests", lambda f: f["viewRequests"] + f["aheadRequests"], "{:.0f}"),
    ("MB downloaded", lambda f: f["viewMB"] + f["aheadMB"], "{:.2f}"),
    ("peak memory (MB)", lambda f: f["residentPeakMB"], "{:.0f}"),
    ("frame mean while moving (ms)", lambda f: f["frameMeanMs"], "{:.0f}"),
    ("frame p95 while moving (ms)", lambda f: f["frameP95Ms"], "{:.0f}"),
    ("render time, whole run (s)", lambda f: f["renderSeconds"], "{:.1f}"),
]


def one_run(args, spec, link, on):
    latency, rate = LINKS[link]
    # What a path sets itself, such as its zoom, comes last and wins
    base = f"pitch={args.pitch};zoom={args.zoom};latency={latency};rate={rate};tiles={args.tiles}"
    base += f";warming={int(on)};size={args.size};start={args.start}"
    spec = f"{base};{spec}"
    env = dict(os.environ, WARM_BENCH=spec)
    env.setdefault("EGL_PLATFORM", "surfaceless")
    env.setdefault("LIBGL_ALWAYS_SOFTWARE", "1")
    command = shlex.split(args.wrapper) + [args.runner, "--gtest_filter=TerrainTileWarming.Bench"]
    out = subprocess.run(command, env=env, capture_output=True, text=True, timeout=600).stdout
    for line in out.splitlines():
        if line.startswith("WARMBENCH"):
            return {k: (float(v) if re.fullmatch(r"-?[\d.]+", v) else v) for k, v in re.findall(r"(\w+)=(\S+)", line)}
    sys.exit("no WARMBENCH line from:\n" + out[-2000:])


def make_table(rows, args):
    lines = [
        f"Medians of {args.pairs} pairs, with the range in brackets. Pitch {args.pitch:g}, zoom {args.zoom:g}, "
        f"{args.size} points, 20 requests at once.",
    ]
    for link in args.links.split(","):
        latency, rate = LINKS[link]
        lines += [
            "",
            f"{link}: {latency * 1000:.0f} ms and {rate / 1e6:.1f} MB/s per request",
            "",
            "| path | fetch ahead | " + " | ".join(m[0] for m in METRICS) + " |",
            "|---|---|" + "---|" * len(METRICS),
        ]
        for name in args.paths.split(","):
            for setting in ("off", "on"):
                mine = [r for r in rows if r["link"] == link and r["path"] == name.strip() and r["fetch ahead"] == setting]
                cells = []
                for _, get, fmt in METRICS:
                    values = [get(r) for r in mine]
                    cells.append(f"{fmt.format(statistics.median(values))} ({fmt.format(min(values))} to {fmt.format(max(values))})")
                lines.append(f"| {name.strip()} | {setting} | " + " | ".join(cells) + " |")
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--runner", required=True, help="path to mbgl-test-runner")
    parser.add_argument("--tiles", required=True, help="the directory prepare_tiles.py wrote")
    parser.add_argument("--pairs", type=int, default=5)
    parser.add_argument("--paths", default=",".join(PATHS), help="comma-separated: " + ", ".join(PATHS))
    parser.add_argument("--links", default=",".join(LINKS), help="comma-separated: " + ", ".join(LINKS))
    parser.add_argument("--pitch", type=float, default=60)
    parser.add_argument("--zoom", type=float, default=14, help="zoom of the view")
    parser.add_argument("--size", default="160x240", help="in points; small, so that a software renderer keeps up")
    parser.add_argument("--start", default="37.7400,-119.5900")
    parser.add_argument("--wrapper", default="", help='for example "xvfb-run -a"')
    parser.add_argument("--out", default="bench-results")
    parser.add_argument("--from-csv", help="only make the table from the runs.csv of an earlier run")
    args = parser.parse_args()
    os.makedirs(args.out, exist_ok=True)
    if args.from_csv:
        with open(args.from_csv) as f:
            rows = [{k: (float(v) if re.fullmatch(r"-?[\d.]+", v) else v) for k, v in r.items()} for r in csv.DictReader(f)]
        print(make_table(rows, args))
        return

    rows = []
    for link in args.links.split(","):
        for name in args.paths.split(","):
            spec = PATHS[name.strip()]
            one_run(args, spec, link, False)  # thrown away: the files are read once, the caches warm
            for pair in range(args.pairs):
                order = (False, True) if pair % 2 == 0 else (True, False)
                for on in order:
                    fields = one_run(args, spec, link, on)
                    rows.append({"link": link, "path": name.strip(), "pair": pair + 1,
                                 "fetch ahead": "on" if on else "off", **fields})
                    print(f"{link:10} {name:12} pair {pair + 1} {'on ' if on else 'off'} "
                          f"moving {fields['motionMissImage'] + fields['motionMissDem']:7.1f}  "
                          f"requests {fields['viewRequests'] + fields['aheadRequests']:4.0f}", flush=True)

    with open(os.path.join(args.out, "runs.csv"), "w", newline="") as f:
        first = ("link", "path", "pair", "fetch ahead")
        columns = sorted({k for r in rows for k in r}, key=lambda k: (k not in first, first.index(k) if k in first else 0, k))
        writer = csv.DictWriter(f, columns)
        writer.writeheader()
        writer.writerows(rows)

    table = make_table(rows, args)
    with open(os.path.join(args.out, "table.md"), "w") as f:
        f.write(table + "\n")
    print("\n" + table)


if __name__ == "__main__":
    main()
