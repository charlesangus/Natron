#!/usr/bin/env python3
"""Summarises the JSONL written by Tests/gui/m819_paint_perf.py against the paint latency targets.

Usage: python3 -I tools/bench/paint_perf_summary.py <m819_paint_perf.jsonl> [--from-stroke 8] [--to-stroke 39]

Prints p50 and p95 of pen-down to first frame, move to frame (every move of every stroke), pen-up to final
frame and pen-up to paint idle, then one PASS or FAIL line per target (p95 against 33, 16, 50 and 50 ms) and
the RSS steady-window line. Pen-up to final frame is natronPenUpToFinalPixelsFrameMs, the last frame after
pen-up that changed pixels, or on builds without it natronPenUpToFinalFrameMs. Pen-up to paint idle is
natronPenUpToIdleMs, or on builds without it settle_ms, the script's polled wait for the view to settle.
The final frame's split by delivery, the final delivery's written time and frame by its sequence, the
first paint's dab counters, the final paint's phases, the hand-off reasons and the prepare
outcomes are printed for information. The window runs from the row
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
    ("pen-up to paint idle", 50.0),
)
# Printed for information: name, then the row field.
DETAILS = (
    ("pen-up to device frame", "natronPenUpToFinalDeviceFrameMs"),
    ("pen-up to host frame", "natronPenUpToHostFrameMs"),
    ("pen-up to changed host frame", "natronPenUpToChangedHostFrameMs"),
    ("pen-up to any final frame", "natronPenUpToFinalFrameMs"),
    ("host texels changed", "natronPenUpHostTexelsChanged"),
    ("final delivery published", "natronStrokeFinalDeliveryPublishedMs"),
    ("final delivery written", "natronStrokeFinalDeliveryWrittenMs"),
    ("final delivery (by sequence) written", "natronPenUpFinalDeliveryWrittenMs"),
    ("final delivery (by sequence) frame", "natronPenUpFinalDeliveryFrameMs"),
    ("non-final hand-off after pen-up", "natronPenUpNonFinalHandOffMs"),
    ("catch-up paint after pen-up", "natronPenUpCatchUpPaintMs"),
    ("final paint queued", "natronStrokeFinalPaintQueuedMs"),
    ("final paint started", "natronStrokeFinalPaintStartedMs"),
    ("final paint ended", "natronStrokeFinalPaintEndedMs"),
    ("final work ended", "natronStrokeFinalWorkEndedMs"),
    ("final completion on main", "natronStrokeFinalCompletionMs"),
    ("last delivery notice taken", "natronPenUpLastArrivalTakenMs"),
    ("final evaluate", "natronStrokeFinalEvaluateMs"),
    ("final lay host", "natronStrokeFinalLayHostMs"),
    ("final lay device", "natronStrokeFinalLayDeviceMs"),
    ("final sync held", "natronStrokeFinalSyncHeldMs"),
    ("final compose", "natronStrokeFinalComposeMs"),
    ("first paint queued", "natronStrokeFirstPaintQueuedMs"),
    ("first paint started", "natronStrokeFirstPaintStartedMs"),
    ("first paint submitted", "natronStrokeFirstPaintSubmittedMs"),
    ("first paint dabs", "natronStrokeFirstPaintDabs"),
    ("first paint dab misses", "natronStrokeFirstPaintDabMisses"),
    ("first paint dabs without pages", "natronStrokeFirstPaintDabsWithoutPages"),
    ("first paint empty batches", "natronStrokeFirstPaintEmptyBatches"),
    ("refresh overlays", "natronStrokeRefreshOverlaysMs"),
    ("sync start", "natronStrokeSyncStartMs"),
    ("sync landed", "natronStrokeSyncLandedMs"),
    ("sync rewritten", "natronStrokeSyncRewrittenMs"),
    ("sync publish host", "natronStrokeSyncPublishHostMs"),
    ("balance", "natronStrokeBalanceMs"),
    ("trim start", "natronStrokeTrimStartMs"),
    ("trim end", "natronStrokeTrimEndMs"),
)
# DETAILS that are counts rather than times.
COUNTS = ("host texels changed", "first paint dabs", "first paint dab misses", "first paint dabs without pages",
          "first paint empty batches")
STEADY_LIMIT_MB = 64.0


def number(value):
    return isinstance(value, (int, float)) and not isinstance(value, bool)


def percentile(samples, p):
    ordered = sorted(samples)
    rank = int(-(-p * len(ordered) // 1))
    return ordered[min(len(ordered) - 1, max(rank - 1, 0))]


def collect(rows):
    series = {"pen-down to first frame": [], "move to frame": [], "pen-up to final frame": [], "pen-up to paint idle": []}
    series.update((name, []) for name, _ in DETAILS)
    reasons = {"first hand-off": {}, "final hand-off": {}}
    for row in rows:
        if row.get("baseline") or row.get("header"):
            continue
        first = row.get("natronPenDownToFirstFrameMs")
        if number(first):
            series["pen-down to first frame"].append(float(first))
        moves = row.get("natronStrokeMoveToFrameMs")
        if isinstance(moves, list):
            series["move to frame"].extend(float(m) for m in moves if number(m))
        last = row.get("natronPenUpToFinalPixelsFrameMs")
        if not number(last) or last < 0:
            last = row.get("natronPenUpToFinalFrameMs")
        if number(last):
            series["pen-up to final frame"].append(float(last))
        idle = row.get("natronPenUpToIdleMs")
        if not number(idle):
            idle = row.get("settle_ms")
        if number(idle):
            series["pen-up to paint idle"].append(float(idle))
        for name, field in DETAILS:
            if number(row.get(field)) and row[field] >= 0:
                series[name].append(float(row[field]))
        for name, field in (("first hand-off", "natronStrokeFirstHandOff"), ("final hand-off", "natronStrokeFinalHandOff")):
            reason = row.get(field)
            if isinstance(reason, str) and reason:
                reasons[name][reason] = reasons[name].get(reason, 0) + 1
    return series, reasons


def last_counts(rows, field):
    """The counts by reason of the last row holding field, which the build keeps as running totals."""
    for row in reversed(rows):
        value = row.get(field)
        if isinstance(value, dict):
            return value
    return None


def counts(by_reason):
    return ", ".join("%s %s" % (k, by_reason[k]) for k in sorted(by_reason)) or "none"


def describe(samples, unit=" ms"):
    if not samples:
        return "no samples"
    return "p50 %.1f%s, p95 %.1f%s, max %.1f%s over %d samples" % (
        percentile(samples, 0.5), unit, percentile(samples, 0.95), unit, max(samples), unit, len(samples))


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
    series, reasons = collect(rows)
    for name in ("pen-down to first frame", "move to frame", "pen-up to final frame", "pen-up to paint idle"):
        print("%-24s %s" % (name, describe(series[name])))
    for name, _ in DETAILS:
        if series[name]:
            print("  %-28s %s" % (name, describe(series[name], "" if name in COUNTS else " ms")))
    for name in ("first hand-off", "final hand-off"):
        if reasons[name]:
            print("  %-28s %s" % (name, counts(reasons[name])))
    for name, field in (("prepare outcomes", "natronPaintPrepareOutcomes"), ("prepare adoptions", "natronPaintPrepareAdoptions")):
        by_reason = last_counts(rows, field)
        if by_reason is not None:
            print("  %-28s %s" % (name, counts(by_reason)))
    resident = [r["natronPaintPreparedResidentBytes"] for r in rows if number(r.get("natronPaintPreparedResidentBytes"))]
    if resident:
        print("  %-28s %.1f MB at most, %.1f MB last" % ("prepared resident", max(resident) / 1048576.0, resident[-1] / 1048576.0))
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
