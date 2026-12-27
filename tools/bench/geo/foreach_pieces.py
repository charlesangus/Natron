#!/usr/bin/env python3
# For-each scale bench: a GeoForEachEnd over 10,000 connectivity pieces (a cube copied onto every
# point of a 100 x 100 grid), each piece moved and rotated by a GeoTransform driven by loop.t, cooked
# at 1 thread and at every hardware thread. Geometry has no headless render target, so the cook runs
# in the Tests binary: GeoForEachTest.PiecesBench pulls the GeoForEachEnd directly, bypassing the
# cache, and prints one line per thread count. No threshold: the times are reported, not judged.
# GeoForEachEnd also prints its stage timings under the bench variable; they follow as a table, one
# column per thread count. "sum." and "wait." rows add up every thread's time, so they can exceed the
# wall time; "outside" is the pull's time around GeoForEachEnd's own cook (cache store, summaries).
#
#   tools/bench/geo/foreach_pieces.py [--tests build/release/Tests/Tests] [--out results.jsonl]
#
# Run it where the Tests binary runs (inside natron-dev for a container build).

import argparse
import json
import os
import re
import subprocess
import sys
import time

LINE = re.compile(r"^\[ foreach  \] pieces (\d+) threads (\d+): ([0-9.]+) ms$")
STAGE = re.compile(r"^\[ foreach  \] stage (\S+) threads (\d+): ([0-9.]+) ms$")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tests", default=os.path.join("build", "release", "Tests", "Tests"),
                        help="the Tests binary (default: build/release/Tests/Tests)")
    parser.add_argument("--out", help="JSON-lines file the result is appended to")
    args = parser.parse_args()

    if not os.access(args.tests, os.X_OK):
        sys.exit("no Tests binary at %s: pass --tests" % args.tests)

    env = dict(os.environ, NATRON_GEOFOREACH_BENCH="1")
    started = time.time()
    proc = subprocess.run([args.tests, "--gtest_filter=GeoForEachTest.PiecesBench"], env=env,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    wall_s = time.time() - started

    runs = []
    stages = {}
    for line in proc.stdout.splitlines():
        match = LINE.match(line.strip())
        if match:
            runs.append({"pieces": int(match.group(1)), "threads": int(match.group(2)), "ms": float(match.group(3)),
                         "stages": stages})
            stages = {}
            continue
        match = STAGE.match(line.strip())
        if match:
            stages[match.group(1)] = float(match.group(3))
    if proc.returncode != 0 or not runs:
        sys.stdout.write(proc.stdout)
        sys.exit("the bench failed (exit %d, %d timings)" % (proc.returncode, len(runs)))

    for run in runs:
        print("pieces %d threads %3d: %10.1f ms" % (run["pieces"], run["threads"], run["ms"]))
    if len(runs) >= 2 and runs[-1]["ms"] > 0:
        print("speed-up at %d threads: %.2fx" % (runs[-1]["threads"], runs[0]["ms"] / runs[-1]["ms"]))

    for run in runs:
        if "total" in run["stages"]:
            run["stages"]["outside"] = run["ms"] - run["stages"]["total"]
    names = []
    for run in runs:
        names.extend(name for name in run["stages"] if name not in names)
    if names:
        print()
        print("%-16s" % "stage (ms)" + "".join("%12s" % ("threads %d" % run["threads"]) for run in runs))
        for name in names:
            cells = [run["stages"].get(name) for run in runs]
            print("%-16s" % name + "".join("%12s" % ("-" if cell is None else "%.1f" % cell) for cell in cells))

    if args.out:
        with open(args.out, "a") as f:
            f.write(json.dumps({"bench": "geo_foreach_pieces", "time": started, "wall_s": wall_s, "runs": runs}) + "\n")


if __name__ == "__main__":
    main()
