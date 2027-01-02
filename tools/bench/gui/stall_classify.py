#!/usr/bin/env python3
"""Sorts the stall monitor's stalls by cause, for roto_bench.py.

    stall_classify.py --run DIR [--json]
    stall_classify.py --self-test

Every time is milliseconds on CLOCK_MONOTONIC, shared by the stall log, jitter_canary.py and the
driver's time.monotonic(). A stall is checked in this order and takes the first class that fits:

    bench    the driver's own busy intervals and Python's garbage collections cover at least half of it
    vm       jitter_canary.py's gaps cover at least half of it, or the steal time of the canary's
             samples overlapping it adds up to at least half its length
    unattributed  neither of those, while no canary record overlaps it: the canary was not running,
             so nothing tells the machine stopping apart from Natron
    product  anything else; it carries its native stacks when the stall log has them, the pen motions
             it overlaps and the last overlay pass that overlaps it, as does an unattributed one

No class hides a stall: the classes only split the total.

--run re-classifies a finished run offline from DIR's CONTEXT_NAME, which roto_bench.py writes beside
the stall log: the logs it read, then per op its timed windows and the driver's busy intervals and
garbage collections that overlap them. It prints each op's summary as roto_bench.py does and, for
every product or unattributed stall, its start, length and first frames; --json prints the ops'
classified stalls as JSON lines instead.
"""
import json
import os
import sys

CLASSES = ("product", "vm", "bench", "unattributed")
STEAL_PERIOD_MS = 1000.0
CONTEXT_NAME = "stall-context.jsonl"


def read_jsonl(path):
    out = []
    if not path:
        return out
    try:
        f = open(path)
    except OSError:
        return out
    with f:
        for line in f:
            line = line.strip()
            if not line:
                continue
            try:
                out.append(json.loads(line))
            except ValueError:
                continue
    return out


def stall_span(s):
    """(start, end) of a stall log or canary gap record, or None."""
    try:
        start, duration = float(s["start_ms"]), float(s["duration_ms"])
    except (KeyError, TypeError, ValueError):
        return None
    return start, start + duration


def in_windows(span, windows):
    mid = (span[0] + span[1]) / 2.0
    return any(t0 <= mid <= t1 for t0, t1 in windows)


def covered(span, intervals):
    """How much of span the union of intervals covers."""
    lo, hi = span
    parts = sorted((max(lo, a), min(hi, b)) for a, b in intervals if b > lo and a < hi)
    total, end = 0.0, lo
    for a, b in parts:
        a = max(a, end)
        if b > a:
            total += b - a
            end = b
    return total


def canary_parts(records):
    """The canary's gaps as (start, end) and its steal samples as (start, end, steal_ms), each
    sample covering the time since the one before it."""
    gaps, steal = [], []
    prev_t = None
    for r in records:
        if "steal_ms" in r:
            try:
                t, ms = float(r["t_ms"]), float(r["steal_ms"])
            except (KeyError, TypeError, ValueError):
                continue
            steal.append((prev_t if prev_t is not None else t - STEAL_PERIOD_MS, t, ms))
            prev_t = t
            continue
        span = stall_span(r)
        if span is not None:
            gaps.append(span)
    return gaps, steal


def classify(stalls, windows, busy, gc, canary, pens=(), draws=()):
    """Each stall whose midpoint falls in one of windows, as a dict with its class.

    stalls and canary are records read from the stall log and the canary log; busy and gc are
    (start, end) intervals; pens and draws are the overlay draw probe's pen motion and overlay pass
    records."""
    gaps, steal = canary_parts(canary)
    watched = gaps + [(a, b) for a, b, ms in steal]
    bench = [(a, b) for a, b in busy] + [(a, b) for a, b in gc]
    out = []
    for s in stalls:
        span = stall_span(s)
        if span is None or not in_windows(span, windows):
            continue
        length = span[1] - span[0]
        half = length / 2.0
        entry = {"start_ms": round(span[0], 3), "stall_ms": round(length, 3)}
        if covered(span, bench) >= half:
            entry["class"] = "bench"
        elif covered(span, gaps) >= half or sum(ms for a, b, ms in steal if b > span[0] and a < span[1]) >= half:
            entry["class"] = "vm"
        else:
            entry["class"] = "product" if any(b > span[0] and a < span[1] for a, b in watched) else "unattributed"
            if s.get("stacks"):
                entry["stacks"] = s["stacks"]
            hits = [r for r in pens if float(r["start_ms"]) < span[1] and float(r["end_ms"]) > span[0]]
            entry["pen_ms"] = [round(float(r["pen_ms"]), 3) for r in hits]
            entry["roto_hover_ms"] = [round(float(r.get("roto_hover_ms", 0.0)), 3) for r in hits]
            entry["ctx_wait_ms"] = [round(float(r.get("ctx_wait_ms", 0.0)), 3) for r in hits]
            passes = [r for r in draws if "pen_ms" not in r and stall_span(r) is not None
                      and stall_span(r)[0] < span[1] and stall_span(r)[1] > span[0]]
            if passes:
                entry["overlay_pass"] = max(passes, key=lambda r: float(r["start_ms"]))
        out.append(entry)
    return out


def counts(classified):
    return dict(("stalls_" + c, sum(1 for e in classified if e["class"] == c)) for c in CLASSES)


def summary(classified):
    """The printed form of an op's stalls, one count per class."""
    c = counts(classified)
    return "stalls: %d (%s)" % (len(classified), ", ".join("%s %d" % (k, c["stalls_" + k]) for k in CLASSES))


def resolve_log(run_dir, path):
    """A log the context names: where it was written, else the same name in run_dir or its parent, so
    a run copied off the machine that recorded it still resolves."""
    if not path:
        return ""
    for candidate in (path, os.path.join(run_dir, os.path.basename(path)),
                      os.path.join(os.path.dirname(os.path.abspath(run_dir)), os.path.basename(path))):
        if os.path.isfile(candidate):
            return candidate
    return ""


def classify_run(run_dir):
    """Each op of the run in run_dir as (context record, classified stalls)."""
    context = read_jsonl(os.path.join(run_dir, CONTEXT_NAME))
    logs = next((r for r in context if r.get("type") == "logs"), {})
    stalls = read_jsonl(resolve_log(run_dir, logs.get("stalls") or "stalls.jsonl"))
    canary = read_jsonl(resolve_log(run_dir, logs.get("canary") or "canary.jsonl"))
    draws = read_jsonl(resolve_log(run_dir, logs.get("overlay_draw") or "overlay-draw.jsonl"))
    out = []
    for op in context:
        if op.get("type") != "op":
            continue
        windows = [tuple(w) for w in op.get("windows", [])]
        pens = [r for r in draws if "pen_ms" in r and any(t0 <= float(r["start_ms"]) <= t1 for t0, t1 in windows)]
        out.append((op, classify(stalls, windows, [tuple(b) for b in op.get("busy", [])],
                                 [tuple(g) for g in op.get("gc", [])], canary, pens, draws)))
    return out


def frame_text(frame):
    return frame.get("function") or "%s+%s" % (os.path.basename(str(frame.get("module", "?"))), frame.get("offset", "?"))


def print_run(run_dir, as_json=False, out=sys.stdout):
    ops = classify_run(run_dir)
    if not ops:
        out.write("no %s in %s\n" % (CONTEXT_NAME, run_dir))
        return 1
    for op, classified in ops:
        if as_json:
            out.write(json.dumps({"op": op.get("op"), "topology": op.get("topology"), "n": op.get("n"),
                                  "stall_classes": classified}, sort_keys=True) + "\n")
            continue
        out.write("%s %s n=%s: %s\n" % (op.get("op"), op.get("topology"), op.get("n"), summary(classified)))
        for e in classified:
            if e["class"] not in ("product", "unattributed"):
                continue
            stacks = e.get("stacks") or [[]]
            frames = " < ".join(frame_text(f) for f in stacks[0][:4])
            out.write("    %s %.0f ms at %.3f%s\n" % (e["class"], e["stall_ms"], e["start_ms"],
                                                     (": " + frames) if frames else ""))
    return 0


def self_test():
    def stall(start, duration, **extra):
        r = {"start_ms": start, "duration_ms": duration}
        r.update(extra)
        return r

    windows = [(0.0, 10000.0)]
    stalls = [
        stall(100.0, 60.0),                      # busy covers 40 of 60: bench
        stall(1000.0, 60.0),                     # busy covers 20 of 60: product
        stall(2000.0, 60.0),                     # a 40 ms canary gap inside it: vm
        stall(3000.0, 60.0),                     # a 10 ms canary gap beside it: product
        stall(4000.0, 60.0),                     # busy and a canary gap both cover it: bench first
        stall(5000.0, 60.0),                     # two GC runs cover 35 of it: bench
        stall(6100.0, 60.0),                     # 30 ms of steal in the sample overlapping it: vm
        stall(7100.0, 60.0),                     # 10 ms of steal only: product
        stall(8000.0, 60.0, stacks=[[{"module": "libNatronGui.so", "offset": "0x12"}]]),
        stall(20000.0, 60.0),                    # outside every window: not classified
        stall(9990.0, 100.0),                    # its midpoint is past the window: not classified
        {"start_ms": "x"},
    ]
    busy = [(90.0, 140.0), (1000.0, 1020.0), (3990.0, 4050.0)]
    gc = [(5000.0, 5020.0), (5010.0, 5035.0)]
    canary = [
        stall(2010.0, 40.0),
        stall(3070.0, 10.0),
        stall(4000.0, 60.0),
    ] + [{"steal_ms": 0.0, "t_ms": t} for t in (1000.0, 2000.0, 3000.0, 4000.0, 5000.0, 6000.0)] + [
        {"steal_ms": 30.0, "t_ms": 7000.0},
        {"steal_ms": 10.0, "t_ms": 8000.0},
        {"steal_ms": 0.0, "t_ms": 9000.0},
        {"steal_ms": 0.0, "t_ms": 10000.0},
    ]
    pens = [{"start_ms": 8010.0, "end_ms": 8020.0, "pen_ms": 10.0, "roto_hover_ms": 4.0, "ctx_wait_ms": 2.5},
            {"start_ms": 9000.0, "end_ms": 9010.0, "pen_ms": 10.0, "roto_hover_ms": 4.0}]
    draws = [{"start_ms": 7990.0, "duration_ms": 20.0}, {"start_ms": 8030.0, "duration_ms": 5.0},
             {"start_ms": 8100.0, "duration_ms": 5.0}, pens[0]]
    got = classify(stalls, windows, busy, gc, canary, pens, draws)
    classes = [(e["start_ms"], e["class"]) for e in got]
    assert classes == [(100.0, "bench"), (1000.0, "product"), (2000.0, "vm"), (3000.0, "product"),
                       (4000.0, "bench"), (5000.0, "bench"), (6100.0, "vm"), (7100.0, "product"),
                       (8000.0, "product")], classes
    last = got[-1]
    assert last["stacks"] == [[{"module": "libNatronGui.so", "offset": "0x12"}]], last
    assert last["pen_ms"] == [10.0] and last["roto_hover_ms"] == [4.0] and last["ctx_wait_ms"] == [2.5], last
    assert last["overlay_pass"] == {"start_ms": 8030.0, "duration_ms": 5.0}, last
    assert "stacks" not in got[1] and "overlay_pass" not in got[1] and got[1]["pen_ms"] == [], got[1]
    assert counts(got) == {"stalls_bench": 3, "stalls_vm": 2, "stalls_product": 4, "stalls_unattributed": 0}, counts(got)
    assert summary(got) == "stalls: 9 (product 4, vm 2, bench 3, unattributed 0)", summary(got)
    assert covered((0.0, 10.0), [(2.0, 6.0), (4.0, 8.0), (20.0, 30.0)]) == 6.0
    # With no canary record over it, a stall the driver does not explain cannot be told apart from
    # the machine stopping.
    assert classify([stall(0.0, 60.0)], windows, [], [], []) == [{"start_ms": 0.0, "stall_ms": 60.0,
                                                                  "class": "unattributed",
                                                                  "pen_ms": [], "roto_hover_ms": [],
                                                                  "ctx_wait_ms": []}]
    assert [e["class"] for e in classify([stall(0.0, 60.0), stall(12000.0, 60.0)], [(0.0, 20000.0)], [], [],
                                         [{"steal_ms": 0.0, "t_ms": 1000.0}])] == ["product", "unattributed"]
    self_test_run_dir(stall)
    print("stall_classify.py self-test passed")
    return 0


def self_test_run_dir(stall):
    import io
    import shutil
    import tempfile

    def write_jsonl(path, records):
        with open(path, "w") as f:
            for r in records:
                f.write(json.dumps(r) + "\n")

    root = tempfile.mkdtemp(prefix="stall_classify_")
    try:
        # As run.sh lays a run out: the canary and the draw log in the work dir, the stall log and
        # the context in the label's directory below it, named by paths that no longer exist.
        run_dir = os.path.join(root, "roto-mixed")
        os.mkdir(run_dir)
        write_jsonl(os.path.join(run_dir, "stalls.jsonl"), [
            stall(100.0, 60.0),                   # inside op a, covered by its busy interval: bench
            stall(1000.0, 60.0, stacks=[[{"module": "/x/lib/libNatronGui.so", "offset": "0x12"},
                                         {"module": "/x/lib/libNatronEngine.so", "offset": "0x34"}]]),
            stall(2000.0, 60.0),                  # inside op b, a canary gap covers it: vm
            stall(5000.0, 60.0),                  # between the ops' windows: no op's stall
            stall(7000.0, 60.0),                  # inside op b, after the canary stopped: unattributed
        ])
        write_jsonl(os.path.join(root, "canary.jsonl"), [stall(2000.0, 60.0)] +
                    [{"steal_ms": 0.0, "t_ms": t} for t in (1000.0, 2000.0, 3000.0)])
        write_jsonl(os.path.join(root, "overlay-draw.jsonl"), [
            {"start_ms": 1010.0, "end_ms": 1020.0, "pen_ms": 10.0, "roto_hover_ms": 3.0}])
        write_jsonl(os.path.join(run_dir, CONTEXT_NAME), [
            {"type": "logs", "stalls": "/gone/roto-mixed/stalls.jsonl", "canary": "/gone/canary.jsonl",
             "overlay_draw": "/gone/overlay-draw.jsonl"},
            {"type": "op", "op": "a", "topology": "mixed", "n": 1, "windows": [[0.0, 1500.0]],
             "busy": [[90.0, 150.0]], "gc": []},
            {"type": "op", "op": "b", "topology": "mixed", "n": 30, "windows": [[1900.0, 2500.0], [6500.0, 7500.0]],
             "busy": [], "gc": []},
        ])
        ops = classify_run(run_dir)
        assert [(op["op"], [e["class"] for e in c]) for op, c in ops] == [
            ("a", ["bench", "product"]), ("b", ["vm", "unattributed"])], ops
        assert ops[0][1][1]["pen_ms"] == [10.0], ops[0][1][1]
        out = io.StringIO()
        assert print_run(run_dir, out=out) == 0
        lines = out.getvalue().splitlines()
        assert lines == [
            "a mixed n=1: stalls: 2 (product 1, vm 0, bench 1, unattributed 0)",
            "    product 60 ms at 1000.000: libNatronGui.so+0x12 < libNatronEngine.so+0x34",
            "b mixed n=30: stalls: 2 (product 0, vm 1, bench 0, unattributed 1)",
            "    unattributed 60 ms at 7000.000",
        ], lines
        out = io.StringIO()
        assert print_run(run_dir, as_json=True, out=out) == 0
        assert [json.loads(l)["op"] for l in out.getvalue().splitlines()] == ["a", "b"]
        assert print_run(root, out=io.StringIO()) == 1
    finally:
        shutil.rmtree(root)


if __name__ == "__main__":
    if sys.argv[1:] == ["--self-test"]:
        sys.exit(self_test())
    if len(sys.argv) in (3, 4) and sys.argv[1] == "--run" and sys.argv[3:] in ([], ["--json"]):
        sys.exit(print_run(sys.argv[2], as_json=sys.argv[3:] == ["--json"]))
    sys.stderr.write(__doc__)
    sys.exit(2)
