#!/usr/bin/env python3
"""Summarises the JSONL written by Tests/gui/m819_paint_perf.py against the paint latency targets.

Usage: python3 -I tools/bench/paint_perf_summary.py <m819_paint_perf.jsonl> [--from-stroke 8] [--to-stroke 39]

The window runs from the row of --from-stroke to the row of --to-stroke, both included; every latency series,
the details and the verdicts take only its strokes. Within it, the fresh-row strokes (the first stroke to touch
its view row, the script's fresh_row) and the repeat-row strokes are also printed apart. Stroke 0, the cold
first stroke after the hover prepare, is printed on its own line whatever the window.
Prints p50 and p95 of pen-down to first frame, move to frame (every move of every stroke), pen-up to final
frame and pen-up to paint idle, the median split of the moves at or over the move p95 and of every stroke's
first move by natronStrokeMoveTimeline's moments, then one PASS or FAIL line per target (p95 against 33, 33, 50 and 50 ms) and
the RSS steady-window line. Pen-up to final frame is natronPenUpToFinalPixelsFrameMs, the last frame after
pen-up that changed pixels, or on builds without it natronPenUpToFinalFrameMs. Pen-up to paint idle is
natronPenUpToIdleMs, or on builds without it settle_ms, the script's polled wait for the view to settle.
A frame counts when the view draws it, with the live paint its render wrote: a move, and the pen-down, only
by the first drawn frame carrying paint that began reading the stroke after that input came, and the final
delivery by the first drawn frame carrying it. Builds before that credited every move to the next view
paint after any upload, shown or not, so their move numbers read lower.
The final frame's split by delivery, the final delivery's written time and frame by its sequence, the
first paint's dab counters and submits, the strokes that fell back to the CPU over the whole run
(natronGpuDabFallbacks, with their reasons), the GPU submits per paint that laid dabs (per stroke, from the
running natronGpuDabSubmits and natronGpuDabLays), the final paint's phases, the hand-off reasons and the prepare
outcomes are printed for information, as are the main thread's events and the view's paints during
the stroke and after pen-up, with the receivers of the longest events after pen-up by how often each was the
longest, the completion's and the delivery notice's waits for the main thread, and the time the script's own
settle checks held it. Over the window, RSS plus /dev/shm growth minus natronPaintPagesBytes growth
must stay within 64 MB. The visible line is the fewest pixels a grabbed stroke's footprint changed (the row's visible_px) against the
header's visible_min_px. Exits 0 whatever the verdicts; 2 for unreadable input.
"""
import argparse
import json
import sys

TARGETS = (
    ("pen-down to first frame shown with its paint", 33.0),
    ("move to first frame shown with its paint", 33.0),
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
    ("final delivery (by sequence) first drawn frame", "natronPenUpFinalDeliveryFrameMs"),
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
    ("press event to pen-down handler", "natronPenDownPressToHandlerMs"),
    ("pen-down handler returned", "natronPenDownHandlerReturnedMs"),
    ("first paint queued", "natronStrokeFirstPaintQueuedMs"),
    ("first paint started", "natronStrokeFirstPaintStartedMs"),
    ("first paint submitted", "natronStrokeFirstPaintSubmittedMs"),
    ("first paint dabs", "natronStrokeFirstPaintDabs"),
    ("first paint dab misses", "natronStrokeFirstPaintDabMisses"),
    ("first paint dabs without pages", "natronStrokeFirstPaintDabsWithoutPages"),
    ("first paint empty batches", "natronStrokeFirstPaintEmptyBatches"),
    ("first paint submits", "natronStrokeFirstPaintSubmits"),
    ("refresh overlays", "natronStrokeRefreshOverlaysMs"),
    ("sync start", "natronStrokeSyncStartMs"),
    ("sync hold for final frame shown", "natronPenUpSyncShownHoldMs"),
    ("sync landed", "natronStrokeSyncLandedMs"),
    ("sync rewritten", "natronStrokeSyncRewrittenMs"),
    ("sync publish host", "natronStrokeSyncPublishHostMs"),
    ("balance", "natronStrokeBalanceMs"),
    ("trim start", "natronStrokeTrimStartMs"),
    ("trim end", "natronStrokeTrimEndMs"),
    ("first evaluate", "natronStrokeFirstEvaluateMs"),
    ("first lay host", "natronStrokeFirstLayHostMs"),
    ("first lay device", "natronStrokeFirstLayDeviceMs"),
    ("first sync held", "natronStrokeFirstSyncHeldMs"),
    ("first compose", "natronStrokeFirstComposeMs"),
    ("pen-up handler", "natronPenUpHandlerMs"),
    ("final completion ended", "natronStrokeFinalCompletionEndedMs"),
    ("main busy in stroke", "natronStrokeMainBusyMs"),
    ("main busy after pen-up", "natronPenUpMainBusyMs"),
    ("main events after pen-up", "natronPenUpMainEvents"),
    ("view paints after pen-up", "natronPenUpPaints"),
    ("longest view paint in stroke", "natronStrokePaintMaxMs"),
    ("longest view paint after pen-up", "natronPenUpPaintMaxMs"),
    ("view paints after pen-up total", "natronPenUpPaintTotalMs"),
    ("delivery notices that started a frame", "natronStrokeArrivalsStarted"),
    ("delivery notices with a frame rendering", "natronStrokeArrivalsRunning"),
    ("delivery notices with a frame on the GPU", "natronStrokeArrivalsInFlight"),
    ("delivery notices with a frame not yet shown", "natronStrokeArrivalsReady"),
    ("delivery notices refused otherwise", "natronStrokeArrivalsRefused"),
    ("script settle check longest", "settle_poll_max_ms"),
    ("script settle checks total", "settle_poll_total_ms"),
)
# Printed for information: name, then the later and the earlier row field; their difference.
WAITS = (
    ("completion wait for main", "natronStrokeFinalCompletionMs", "natronStrokeFinalWorkEndedMs"),
    ("delivery notice wait for main", "natronPenUpLastArrivalTakenMs", "natronStrokeFinalDeliveryPublishedMs"),
)
# Printed for information: name, then the row field holding a list of {at, ms, what}, longest first.
LONGEST = (
    ("longest main event in stroke", "natronStrokeMainLongest"),
    ("longest main event after pen-up", "natronPenUpMainLongest"),
)
# DETAILS that are counts rather than times.
COUNTS = ("host texels changed", "first paint dabs", "first paint dab misses", "first paint dabs without pages",
          "first paint empty batches", "first paint submits", "main events after pen-up", "view paints after pen-up",
          "delivery notices that started a frame", "delivery notices with a frame rendering",
          "delivery notices with a frame on the GPU", "delivery notices with a frame not yet shown",
          "delivery notices refused otherwise")
STEADY_LIMIT_MB = 64.0


# natronStrokeMoveTimeline entries' fields, in print order.
MOVE_TIMELINE = ("notice", "start", "rendered", "ready", "shown")
# natronPenDownFrames entries' <name>Ms fields, in print order.
FRAME_TIMES = ("start", "end", "execute", "stream", "consume", "choose", "import", "wait", "write", "mips", "warm")


def fixed(value):
    return "-" if not isinstance(value, (int, float)) or isinstance(value, bool) else "%.1f" % value


def number(value):
    return isinstance(value, (int, float)) and not isinstance(value, bool)


def percentile(samples, p):
    ordered = sorted(samples)
    rank = int(-(-p * len(ordered) // 1))
    return ordered[min(len(ordered) - 1, max(rank - 1, 0))]


def collect(rows):
    series = {"pen-down to first frame shown with its paint": [], "move to first frame shown with its paint": [], "pen-up to final frame": [], "pen-up to paint idle": []}
    series.update((name, []) for name, _ in DETAILS)
    series.update((name, []) for name, _, _ in WAITS)
    series.update((name, []) for name, _ in LONGEST)
    reasons = {"first hand-off": {}, "final hand-off": {}}
    longest_what = {name: {} for name, _ in LONGEST}
    for row in rows:
        if row.get("baseline") or row.get("header"):
            continue
        first = row.get("natronPenDownToFirstFrameMs")
        if number(first):
            series["pen-down to first frame shown with its paint"].append(float(first))
        moves = row.get("natronStrokeMoveToFrameMs")
        if isinstance(moves, list):
            series["move to first frame shown with its paint"].extend(float(m) for m in moves if number(m))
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
        for name, later, earlier in WAITS:
            if number(row.get(later)) and number(row.get(earlier)):
                series[name].append(float(row[later]) - float(row[earlier]))
        for name, field in LONGEST:
            events = row.get(field)
            if isinstance(events, list) and events and isinstance(events[0], dict) and number(events[0].get("ms")):
                series[name].append(float(events[0]["ms"]))
                what = str(events[0].get("what"))
                longest_what[name][what] = longest_what[name].get(what, 0) + 1
        for name, field in (("first hand-off", "natronStrokeFirstHandOff"), ("final hand-off", "natronStrokeFinalHandOff")):
            reason = row.get(field)
            if isinstance(reason, str) and reason:
                reasons[name][reason] = reasons[name].get(reason, 0) + 1
    return series, reasons, longest_what


def move_splits(rows):
    """Every move with a timeline entry, as (index in its stroke, ms to frame, timeline dict)."""
    moves = []
    for row in rows:
        if row.get("baseline") or row.get("header"):
            continue
        latencies, timeline = row.get("natronStrokeMoveToFrameMs"), row.get("natronStrokeMoveTimeline")
        if not isinstance(latencies, list) or not isinstance(timeline, list):
            continue
        for index, (ms, entry) in enumerate(zip(latencies, timeline)):
            if number(ms) and isinstance(entry, dict):
                moves.append((index, float(ms), entry))
    return moves


def median_split(entries):
    parts = []
    for key in MOVE_TIMELINE:
        values = [float(e[key]) for e in entries if number(e.get(key))]
        parts.append("%s %s" % (key, fixed(percentile(values, 0.5)) if values else "-"))
    return " ".join(parts) + " (ms after the move, %d moves)" % len(entries)


def submits_per_paint(rows, strokes):
    """Per stroke in strokes, the GPU submits over the paints that laid dabs, from the rows' running totals."""
    ratios = []
    before = None
    for row in rows:
        if row.get("baseline") or row.get("header"):
            continue
        now = (row.get("natronGpuDabSubmits"), row.get("natronGpuDabLays"))
        if not all(number(n) for n in now):
            continue
        if before is not None and now[1] > before[1] and row.get("stroke") in strokes:
            ratios.append(float(now[0] - before[0]) / float(now[1] - before[1]))
        before = now
    return ratios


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


def in_window(rows, first, last):
    """The stroke rows from stroke first to stroke last, both included."""
    return [r for r in rows if number(r.get("stroke")) and not r.get("baseline") and first <= r["stroke"] <= last]


def fresh_rows(rows):
    """Per stroke, whether it is the first to touch its view row: the script's fresh_row, or on files without it
    the first stroke of each of the 8 rows the script cycles over."""
    fresh = {}
    seen = set()
    for row in rows:
        if not number(row.get("stroke")) or row.get("baseline"):
            continue
        if isinstance(row.get("fresh_row"), bool):
            fresh[row["stroke"]] = row["fresh_row"]
            continue
        lane = row["stroke"] % 8
        fresh[row["stroke"]] = lane not in seen
        seen.add(lane)
    return fresh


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
    windowed = in_window(rows, args.from_stroke, args.to_stroke)
    print("latency window: strokes %d-%d (%d strokes)" % (args.from_stroke, args.to_stroke, len(windowed)))
    series, reasons, longest_what = collect(windowed)
    for name, _ in TARGETS:
        print("%-24s %s" % (name, describe(series[name])))
    splits = move_splits(windowed)
    if splits:
        tail = percentile([ms for _, ms, _ in splits], 0.95)
        print("move split, moves at or over p95 %.1f ms: %s" % (tail, median_split([e for _, ms, e in splits if ms >= tail])))
        print("move split, every move: %s" % median_split([e for _, _, e in splits]))
        print("move split, first move of each stroke: %s" % median_split([e for i, _, e in splits if i == 0]))
    fresh = fresh_rows(rows)
    for label, wanted in (("fresh-row strokes", True), ("repeat-row strokes", False)):
        part = collect([r for r in windowed if fresh.get(r["stroke"]) is wanted])[0]
        print("%s:" % label)
        for name, _ in TARGETS:
            print("  %-22s %s" % (name, describe(part[name])))
    first = [r for r in rows if r.get("stroke") == 0 and not r.get("baseline")]
    if first:
        cold = collect(first)[0]
        print("stroke 0 (first after prepare): " + "; ".join(
            "%s %s" % (name, describe(cold[name])) for name, _ in TARGETS))
    for stroke in (0, 1):
        frames = next((r.get("natronPenDownFrames") for r in rows if r.get("stroke") == stroke and not r.get("baseline")), None)
        if not frames:
            continue
        print("stroke %d frames from press to first paint (ms from press):" % stroke)
        for frame in frames:
            print("  " + " ".join("%s %s" % (key, fixed(frame.get(key + "Ms"))) for key in FRAME_TIMES)
                  + " streamed %.1f MB deliveries %s passes %s" % (
                      frame.get("streamBytes", 0) / 1048576.0 if number(frame.get("streamBytes")) else 0.0,
                      frame.get("deliveries"), frame.get("passes")))
    for name, _ in DETAILS:
        if series[name]:
            print("  %-28s %s" % (name, describe(series[name], "" if name in COUNTS else " ms")))
    for name, _, _ in WAITS:
        if series[name]:
            print("  %-28s %s" % (name, describe(series[name])))
    for name, _ in LONGEST:
        if series[name]:
            print("  %-28s %s" % (name, describe(series[name])))
            for what, n in sorted(longest_what[name].items(), key=lambda item: -item[1])[:3]:
                print("    %3d x %s" % (n, what))
    ratios = submits_per_paint(rows, set(r["stroke"] for r in windowed))
    if ratios:
        print("  %-28s %s" % ("submits per GPU paint", describe(ratios, "")))
    for name in ("first hand-off", "final hand-off"):
        if reasons[name]:
            print("  %-28s %s" % (name, counts(reasons[name])))
    for name, field in (("prepare outcomes", "natronPaintPrepareOutcomes"), ("prepare adoptions", "natronPaintPrepareAdoptions")):
        by_reason = last_counts(rows, field)
        if by_reason is not None:
            print("  %-28s %s" % (name, counts(by_reason)))
    fallbacks = last_counts(rows, "natronGpuDabFallbacks")
    if fallbacks is not None:
        total = sum(n for n in fallbacks.values() if number(n))
        print("  %-28s %s" % ("natronGpuDabFallbacks", "%d%s" % (total, " (%s)" % counts(fallbacks) if total else "")))
    resident = [r["natronPaintPreparedResidentBytes"] for r in rows if number(r.get("natronPaintPreparedResidentBytes"))]
    if resident:
        print("  %-28s %.1f MB at most, %.1f MB last" % ("prepared resident", max(resident) / 1048576.0, resident[-1] / 1048576.0))
    info_only = header.get("brush") == "Smear"
    for name, target in TARGETS:
        samples = series[name]
        exempt = info_only and name == TARGETS[0][0]
        if not samples:
            if exempt:
                print("%s: no samples (info only: Smear press changes no pixels)" % name)
                continue
            print("FAIL %s p95 <= %.0f ms: no samples" % (name, target))
            continue
        p95 = percentile(samples, 0.95)
        if exempt:
            print("%s p95 %.1f ms (info only: Smear press changes no pixels)" % (name, p95))
            continue
        print("%s %s p95 %.1f ms <= %.0f ms" % ("PASS" if p95 <= target else "FAIL", name, p95, target))
    visible = [(r["stroke"], r["visible_px"]) for r in rows
               if not r.get("baseline") and number(r.get("stroke")) and number(r.get("visible_px"))]
    wanted = header.get("visible_min_px", 50)
    if visible:
        least = min(count for _, count in visible)
        print("%s visible: min %d changed pixels over %d grabbed strokes (%s), at least %s wanted" % (
            "PASS" if least >= wanted else "FAIL", least, len(visible),
            ", ".join("%d: %d" % item for item in visible), wanted))
    elif header.get("wiring", "paint") == "paint":
        print("FAIL visible: no stroke was grabbed for changed pixels")
    growth, detail = steady_window(rows, args.from_stroke, args.to_stroke)
    if growth is None:
        print("FAIL RSS steady window: " + detail)
    else:
        print("%s RSS steady window: %.1f MB net of paint pages <= %.0f MB (%s)" % (
            "PASS" if growth <= STEADY_LIMIT_MB else "FAIL", growth, STEADY_LIMIT_MB, detail))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
