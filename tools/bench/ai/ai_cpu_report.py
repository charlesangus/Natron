# Writes ai-cpu-ab.md and ai-cpu-ab.json from the records of ai-cpu-ab.sh and prints the table.
#
#   python3 -I ai_cpu_report.py <results.jsonl> <out-dir> <ai-threads>
import json
import os
import platform
import sys

ORDER = ("denoise", "upscale4", "upscale2", "raw", "flow")


def first_line(path, key):
    try:
        with open(path) as f:
            for line in f:
                if line.startswith(key):
                    return line.split(":", 1)[1].strip()
    except OSError:
        pass
    return ""


def host_info():
    mem_kb = first_line("/proc/meminfo", "MemTotal").split()
    return {
        "cpu": first_line("/proc/cpuinfo", "model name"),
        "logical_cpus": os.cpu_count(),
        "mem_gb": round(int(mem_kb[0]) / 1048576, 1) if mem_kb else None,
        "kernel": platform.release(),
        "machine": platform.machine(),
    }


def main():
    results_path, out_dir, threads = sys.argv[1], sys.argv[2], sys.argv[3]
    latest = {}
    with open(results_path) as f:
        for line in f:
            if line.strip():
                r = json.loads(line)
                latest[(r["case"], r["label"])] = r
    rows = []
    for case in ORDER:
        b, a = latest.get((case, "before")), latest.get((case, "after"))
        if b is None and a is None:
            continue
        ref = a or b
        row = {"case": case, "node": ref.get("node"), "model": ref.get("model"), "input": ref.get("input"),
               "before_s": b.get("median_s") if b and b.get("ok") else None,
               "after_s": a.get("median_s") if a and a.get("ok") else None,
               "before_times_s": b.get("times_s") if b else None, "after_times_s": a.get("times_s") if a else None,
               "before_error": b.get("error") if b and not b.get("ok") else None,
               "after_error": a.get("error") if a and not a.get("ok") else None}
        row["speedup"] = round(row["before_s"] / row["after_s"], 2) if row["before_s"] and row["after_s"] else None
        rows.append(row)

    host = host_info()
    ref = next(iter(latest.values()), {})
    lines = [
        "# AI CPU A/B: ONNX Runtime (before) against OpenVINO (after)",
        "",
        "Host: %s, %s logical CPUs, %s GB, kernel %s. AI Device = cpu, AI Threads = %s (0 = every core)."
        % (host["cpu"] or "unknown", host["logical_cpus"], host["mem_gb"], host["kernel"], threads),
        "",
        "| Node | Model | Input | Before median s | After median s | Speedup (before / after) |",
        "|---|---|---|---|---|---|",
    ]
    for r in rows:
        def cell(v, err):
            return "%.3f" % v if v is not None else "failed (%s)" % (err or "no result")
        lines.append("| %s | %s | %s | %s | %s | %s |" % (
            r["node"], r["model"], r["input"] or "", cell(r["before_s"], r["before_error"]),
            cell(r["after_s"], r["after_error"]), "%.2fx" % r["speedup"] if r["speedup"] else "n/a"))
    lines += ["", "Medians of the timed renders after one untimed warm-up render. A speedup above 1 means OpenVINO is faster."]
    text = "\n".join(lines) + "\n"
    with open(os.path.join(out_dir, "ai-cpu-ab.md"), "w") as f:
        f.write(text)
    with open(os.path.join(out_dir, "ai-cpu-ab.json"), "w") as f:
        json.dump({"host": host, "ai_threads": int(threads), "ai_providers": ref.get("ai_providers"), "rows": rows}, f, indent=1)
    print(text)


main()
