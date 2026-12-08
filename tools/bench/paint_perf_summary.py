#!/usr/bin/env python3
"""Summarises the JSONL written by Tests/gui/m819_paint_perf.py against the paint latency targets.

Usage: python3 -I tools/bench/paint_perf_summary.py <m819_paint_perf.jsonl> [--from-stroke 8] [--to-stroke 39]

Prints p50 and p95 of pen-down to first frame, move to frame (every move of every stroke) and pen-up to
final frame, with the paint-idle settle time (pen-up to settled) as information, then one PASS or FAIL
line per target (p95 against 33, 16 and 50 ms) and the RSS steady-window line. The window runs from the row
of --from-stroke to the row of --to-stroke: RSS plus /dev/shm growth minus natronPaintPagesBytes growth
must stay within 64 MB. Exits 0 whatever the verdicts; 2 for unreadable input.
"""
import argparse
import json
import sys

TARGETS = (
    ("pen-down to first frame", 33.0),
    ("move to frame", 16.0),
    ("pen-up to final frame", 50.0),
)
STEADY_LIMIT_MB = 64.0


def number(value):
    return isinstance(value, (int, float)) and not isinstance(value, bool)


def percentile(samples, p):
    ordered = sorted(samples)
    rank = int(-(-p * len(ordered) // 1))
    return ordered[min(len(ordered) - 1, max(rank - 1, 0))]


def collect(rows):
    series = {"pen-down to first frame": [], "move to frame": [], "pen-up to final frame": [], "paint idle": []}
    for row in rows:
        if row.get("baseline") or row.get("header"):
            continue
        first = row.get("natronPenDownToFirstFrameMs")
        if number(first):
            series["pen-down to first frame"].append(float(first))
        moves = row.get("natronStrokeMoveToFrameMs")
        if isinstance(moves, list):
            series["move to frame"].extend(float(m) for m in moves if number(m))
        last = row.get("natronPenUpToFinalFrameMs")
        if number(last):
            series["pen-up to final frame"].append(float(last))
        if number(row.get("settle_ms")):
            series["paint idle"].append(float(row["settle_ms"]))
    return series


def describe(samples):
    if not samples:
        return "no samples"
    return "p50 %.1f ms, p95 %.1f ms, max %.1f ms over %d samples" % (
        percentile(samples, 0.5), percentile(samples, 0.95), max(samples), len(samples))


def combined_bytes(row):
    parts = (row.get("vm_rss_kb"), row.get("shm_bytes"), row.get("natronPaintPagesBytes"))
    if not all(number(p) for p in parts):
        return None
    return row["vm_rss_kb"] * 1024.0 + row["shm_bytes"], float(row["natronPaintPagesBytes"])


def steady_window(rows, first, last):
    by_stroke = {r["stroke"]: r for r in rows if number(r.get("stroke")) and not r.get("baseline")}
    begin, end = by_stroke.get(first), by_stroke.get(last)
    if begin is None or end is None:
        return None, "strokes %d-%d not both in the file (%d strokes)" % (first, last, len(by_stroke))
    a, b = combined_bytes(begin), combined_bytes(end)
    if a is None or b is None:
        return None, "strokes %d-%d lack vm_rss_kb, shm_bytes or natronPaintPagesBytes" % (first, last)
    rss_mb = (b[0] - a[0]) / 1048576.0
    pages_mb = (b[1] - a[1]) / 1048576.0
    return rss_mb - pages_mb, "strokes %d-%d: RSS+shm %+.1f MB, paint pages %+.1f MB" % (first, last, rss_mb, pages_mb)


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("jsonl")
    parser.add_argument("--from-stroke", type=int, default=8)
    parser.add_argument("--to-stroke", type=int, default=39)
    args = parser.parse_args(argv)
    try:
        with open(args.jsonl) as f:
            rows = [json.loads(line) for line in f if line.strip()]
    except (OSError, ValueError) as e:
        print("cannot read %s: %s" % (args.jsonl, e), file=sys.stderr)
        return 2

    header = next((r for r in rows if r.get("header")), {})
    print("%s: %d strokes, brush %s, renderer %s" % (
        args.jsonl, sum(1 for r in rows if number(r.get("stroke")) and not r.get("baseline")),
        header.get("brush", "unknown"), header.get("gl_renderer")))
    series = collect(rows)
    for name in ("pen-down to first frame", "move to frame", "pen-up to final frame", "paint idle"):
        print("%-24s %s" % (name, describe(series[name])))
    for name, target in TARGETS:
        samples = series[name]
        if not samples:
            print("FAIL %s p95 <= %.0f ms: no samples" % (name, target))
            continue
        p95 = percentile(samples, 0.95)
        print("%s %s p95 %.1f ms <= %.0f ms" % ("PASS" if p95 <= target else "FAIL", name, p95, target))
    growth, detail = steady_window(rows, args.from_stroke, args.to_stroke)
    if growth is None:
        print("FAIL RSS steady window: " + detail)
    else:
        print("%s RSS steady window: %.1f MB net of paint pages <= %.0f MB (%s)" % (
            "PASS" if growth <= STEADY_LIMIT_MB else "FAIL", growth, STEADY_LIMIT_MB, detail))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
