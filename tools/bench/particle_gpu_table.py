#!/usr/bin/env python3
"""Markdown tables from the jsonl files particle_gpu_sweep.sh writes.

    python3 tools/bench/particle_gpu_table.py out/*.jsonl

The first table has one row per config: the before and after frame mean, median and p95 after the
warm-up, each the mean over reps with its standard deviation, and the after over before change of
each. The second has one row per config and build: the per-frame breakdown from the solver's
profile, each the mean over reps with its standard deviation. Skipped and failed runs are listed
below the tables.
"""

import json
import statistics
import sys

TIMES = (("mean", "steady_mean_ms", "frame_mean_ms"),
         ("median", "steady_median_ms", "frame_median_ms"),
         ("p95", "steady_p95_ms", "frame_p95_ms"))

BREAKDOWN = (("upload ms", "upload_ms"), ("upload MB", "upload_bytes"), ("readback ms", "readback_ms"),
             ("readback sync ms", "readback_sync_ms"), ("readback DMA ms", "readback_dma_ms"),
             ("readback build ms", "readback_build_ms"), ("readback MB", "readback_bytes"), ("syncs", "sync_counts_calls"), ("sync ms", "sync_counts_ms"),
             ("wait ms", "wait_ms"), ("rebase ms", "rebase_ms"), ("CPU births ms", "birth_cpu_ms"), ("record ms", "record_ms"),
             ("solve ms", "solve_ms"), ("submits", "submits"), ("births", "births_mean"), ("live", "live_mean"))

BUILDS = ("before", "after")


def load(paths):
    rows = []
    for path in paths:
        with open(path) as f:
            for number, line in enumerate(f, 1):
                if not line.strip():
                    continue
                try:
                    rows.append(json.loads(line))
                except ValueError as e:
                    sys.exit("%s:%d: %s" % (path, number, e))
    return rows


def value(row, *keys):
    for key in keys:
        v = row.get(key)
        if isinstance(v, (int, float)) and not isinstance(v, bool):
            return float(v)
    return None


def spread(values):
    values = [v for v in values if v is not None]
    if not values:
        return None, None
    return statistics.mean(values), statistics.stdev(values) if len(values) > 1 else 0.0


def cell(values, scale=1.0, digits=1):
    m, s = spread(values)
    if m is None:
        return "-"
    return "%.*f ±%.*f" % (digits, m * scale, digits, s * scale)


def config_label(row):
    return row.get("config") or "%s-%s-s%s" % (row.get("emission", "?"), row.get("particles", "?"),
                                               row.get("substeps", "?"))


def main(paths):
    if not paths:
        sys.exit("usage: particle_gpu_table.py <sweep.jsonl>...")
    rows = load(paths)
    order = []
    runs = {}
    notes = []
    for row in rows:
        name = config_label(row)
        if name not in runs:
            order.append(name)
            runs[name] = {}
        if row.get("skipped"):
            notes.append("%s: skipped, %s" % (name, row["skipped"]))
            continue
        if row.get("failed"):
            notes.append("%s: %s rep %s failed (exit %s)" % (name, row.get("build"), row.get("rep"),
                                                             row.get("exit")))
            continue
        build = row.get("build") or "before"
        runs[name].setdefault(build, []).append(row)
        if row.get("config_mode", "gpu") == "gpu" and row.get("profiled_frames") and not row.get("gpu_frames"):
            notes.append("%s: %s rep %s solved no frame on the GPU" % (name, build, row.get("rep")))
        if row.get("settled") is False:
            notes.append("%s: %s rep %s never reached a steady live count (warm-up capped at %s frames)"
                         % (name, build, row.get("rep"), row.get("warmup_frames")))

    builds = [b for b in BUILDS if any(b in runs[n] for n in order)]
    head = ["config", "reps"]
    for label, _, _ in TIMES:
        head += ["%s %s ms" % (b, label) for b in builds]
        if len(builds) == 2:
            head.append("%s Δ%%" % label)
    print("| " + " | ".join(head) + " |")
    print("|" + "---|" * len(head))
    for name in order:
        by_build = runs[name]
        if not by_build:
            continue
        line = [name, "/".join(str(len(by_build.get(b, []))) for b in builds)]
        for _, steady, whole in TIMES:
            means = {}
            for b in builds:
                vals = [value(r, steady, whole) for r in by_build.get(b, [])]
                line.append(cell(vals))
                means[b] = spread(vals)[0]
            if len(builds) == 2:
                if means["before"] and means["after"] is not None:
                    line.append("%+.1f" % (100.0 * (means["after"] - means["before"]) / means["before"]))
                else:
                    line.append("-")
        print("| " + " | ".join(line) + " |")

    print()
    head = ["config", "build", "GPU frames"] + [label for label, _ in BREAKDOWN]
    print("| " + " | ".join(head) + " |")
    print("|" + "---|" * len(head))
    for name in order:
        for b in builds:
            reps = runs[name].get(b)
            if not reps:
                continue
            gpu = "%d/%d" % (sum(int(r.get("gpu_frames") or 0) for r in reps),
                             sum(int(r.get("profiled_frames") or 0) for r in reps))
            line = [name, b, gpu]
            for label, key in BREAKDOWN:
                vals = [value(r, key) for r in reps]
                if key.endswith("_bytes"):
                    line.append(cell(vals, 1.0 / (1 << 20)))
                elif key in ("births_mean", "live_mean", "sync_counts_calls", "submits"):
                    line.append(cell(vals, digits=0))
                else:
                    line.append(cell(vals))
            print("| " + " | ".join(line) + " |")

    if notes:
        print()
        for note in notes:
            print("- " + note)


if __name__ == "__main__":
    main(sys.argv[1:])
