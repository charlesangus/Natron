#!/usr/bin/env python3
"""Per-test ctest cost table and cost-balanced ctest sharding.

  ctest-costs.py record [--output Tests/ctest-costs.tsv] <log-or-dir>...
      Reads the `Test #N: name ... Passed 1.23 sec` lines of one or more ctest
      logs and writes `name<TAB>seconds` (median over the logs), sorted by name.
      A directory argument contributes only its ctest-shard<N>.log files, the
      per-shard logs of a gate; the combined ctest.log, shuffled-seed logs and
      stall-log directories would double-count or skew the samples.

  ctest-costs.py assign --shard i/n --jobs J [--costs TSV] [--build-dir DIR]
                        [--regex RE] [--label L] [--label-exclude LE]
      Prints the comma-separated ctest numbers of shard i, for `ctest -I
      0,0,0,<numbers>`. The partition is greedy longest-processing-time over
      the tests the run selects, so every shard job derives the same one.
      Pass the run's -R/-L/-LE filters: -I counts positions in the filtered
      list, so the numbers printed are positions in it.

  ctest-costs.py costdata --build-dir DIR [--table Tests/ctest-costs.tsv]
      Writes DIR/Testing/Temporary/CTestCostData.txt from the table so ctest
      starts the longest tests first. Lists every registered test, unfiltered.

  ctest-costs.py budget (--build-dir DIR | --labels-json FILE) --log LOG
                         [--seconds 60] [--label heavy] [--note-seconds 20]
                         [--costs Tests/ctest-costs.tsv] [--baseline 1.3]
                         [--no-scale] [--over-file PATH] [--recheck-log LOG]
      Reads a ctest log and exits 1 when a test without --label took longer
      than --seconds times the runner's slowdown, 2 when it cannot judge. The
      slowdown is the summed log time of the Passed tests that are also in
      --costs over their summed table cost, divided by --baseline and never
      below 1; per-test times are used rather than the ctest wall time, which
      depends on -j. A missing table, or one covering under half of the log's
      Passed tests, leaves the slowdown at 1 and the report says so.
      --no-scale skips the scaling. Failed and timed-out tests are skipped,
      since they already fail the job. A test is judged by its first result
      line, the parallel run, not a later serial re-run. Labels come from
      `ctest --show-only=json-v1` in --build-dir, or from a saved copy of that
      output given as --labels-json. Prints the violations slowest first, a
      non-failing note for labelled tests under --note-seconds, and the 10
      slowest tests overall.
      --over-file writes the names of the tests over the budget to PATH, one
      per line (empty when none), and marks the pass as a first pass: no
      ::error:: annotations, since a re-check decides.
      --recheck-log is the log of those tests re-run alone. A test then fails
      the budget only if it is also over the same limit there; one missing
      from that log, or failed in it, counts as still over. The slowdown and
      every other list still come from --log.
"""

import argparse
import json
import os
import re
import statistics
import subprocess
import sys

RESULT_RE = re.compile(
    r"Test\s+#\d+:\s+(\S.*?)\s+\.+\s*(?:\*+)?\s*"
    r"(?:Passed|Failed|Timeout|Exception[^0-9]*?|Not Run)\s+([0-9.]+)\s+sec"
)
LISTED_RE = re.compile(r"^\s*Test\s+#(\d+):\s+(.*?)\s*$")
TOTAL_RE = re.compile(r"^\s*Total Tests:\s*(\d+)\s*$")


PASSED_RE = re.compile(r"\sPassed\s+[0-9.]+\s+sec")
SLOWEST_COUNT = 10
MIN_COST_COVERAGE = 0.5

SHARD_LOG_RE = re.compile(r"^ctest-shard\d+\.log$")


def log_files(paths):
    for path in paths:
        if os.path.isdir(path):
            for name in sorted(os.listdir(path)):
                if SHARD_LOG_RE.match(name):
                    yield os.path.join(path, name)
        else:
            yield path


def first_results(path):
    """name -> (seconds, passed) from the first result line of each test.

    A serial re-run of a failure is logged later, so the first line is the
    parallel run's.
    """
    first = {}
    with open(path, errors="replace") as handle:
        for line in handle:
            match = RESULT_RE.search(line)
            if match and match.group(1) not in first:
                first[match.group(1)] = (float(match.group(2)),
                                         bool(PASSED_RE.search(line)))
    return first


def parse_log(path):
    return {name: seconds for name, (seconds, _ok) in first_results(path).items()}


def cmd_record(args):
    samples = {}
    for path in log_files(args.logs):
        for name, seconds in parse_log(path).items():
            samples.setdefault(name, []).append(seconds)
    if not samples:
        print("ctest-costs.py: no ctest result lines found", file=sys.stderr)
        return 1
    with open(args.output, "w") as out:
        for name in sorted(samples):
            out.write("%s\t%.2f\n" % (name, statistics.median(samples[name])))
    print("ctest-costs.py: wrote %d tests to %s" % (len(samples), args.output),
          file=sys.stderr)
    return 0


def load_costs(path):
    costs = {}
    with open(path) as handle:
        for line in handle:
            fields = line.rstrip("\n").split("\t")
            if len(fields) == 2:
                costs[fields[0]] = float(fields[1])
    return costs


def run_ctest(build_dir, *ctest_args):
    return subprocess.run(["ctest", *ctest_args], cwd=build_dir, check=True,
                          stdout=subprocess.PIPE, universal_newlines=True).stdout


def test_properties(json_text, prop_name):
    """name -> set of values of one ctest property, over the --show-only listing."""
    found = {}
    for test in json.loads(json_text).get("tests", []):
        values = set()
        for prop in test.get("properties", []):
            if prop.get("name") == prop_name:
                value = prop.get("value")
                values.update(value if isinstance(value, list) else [value])
        found[test["name"]] = values
    return found


def serial_names(json_text):
    return {name for name, values in test_properties(json_text, "RUN_SERIAL").items()
            if any(values)}


def partition(tests, costs, serial, jobs, shards):
    """tests: [(number, name)]. Returns (bins of numbers, predicted seconds per bin)."""
    default = statistics.median(costs.values()) if costs else 1.0
    weighted = []
    for number, name in tests:
        cost = costs.get(name, default)
        weighted.append((cost if name in serial else cost / jobs, name, number))
    weighted.sort(key=lambda item: (-item[0], item[1]))
    loads = [0.0] * shards
    bins = [[] for _ in range(shards)]
    for weight, _name, number in weighted:
        target = min(range(shards), key=lambda index: (loads[index], index))
        loads[target] += weight
        bins[target].append(number)
    return bins, loads


def cmd_assign(args):
    match = re.fullmatch(r"([1-9][0-9]*)/([1-9][0-9]*)", args.shard)
    if not match or int(match.group(1)) > int(match.group(2)):
        print("ctest-costs.py: bad --shard '%s'" % args.shard, file=sys.stderr)
        return 1
    index, shards = int(match.group(1)), int(match.group(2))
    costs = load_costs(args.costs)
    if args.list_file:
        listing = open(args.list_file).read()
    else:
        filters = []
        if args.regex:
            filters += ["-R", args.regex]
        if args.label:
            filters += ["-L", args.label]
        if args.label_exclude:
            filters += ["-LE", args.label_exclude]
        listing = run_ctest(args.build_dir, "-N", *filters)
    tests = []
    total = None
    for line in listing.splitlines():
        found = LISTED_RE.match(line)
        if found:
            tests.append((len(tests) + 1, found.group(2)))
        elif TOTAL_RE.match(line):
            total = int(TOTAL_RE.match(line).group(1))
    if not tests:
        print("ctest-costs.py: ctest -N listed no tests", file=sys.stderr)
        return 1
    if total is None or len(tests) != total:
        print("ctest-costs.py: listed %d tests in the ctest -N output but its total is %s; "
              "refusing a partition that could drop tests"
              % (len(tests), total if total is not None else "no total"), file=sys.stderr)
        return 1
    if args.json_file:
        json_text = open(args.json_file).read()
    else:
        json_text = run_ctest(args.build_dir, "--show-only=json-v1")
    bins, loads = partition(tests, costs, serial_names(json_text), args.jobs, shards)
    assigned = sorted(number for members in bins for number in members)
    if assigned != list(range(1, len(tests) + 1)):
        print("ctest-costs.py: partition does not cover every test exactly once",
              file=sys.stderr)
        return 1
    unknown = sum(1 for _n, name in tests if name not in costs)
    for position, load in enumerate(loads, 1):
        print("ctest-costs.py: shard %d/%d: %d tests, predicted %.0f s"
              % (position, shards, len(bins[position - 1]), load), file=sys.stderr)
    if unknown:
        print("ctest-costs.py: %d tests not in %s, costed at the median"
              % (unknown, args.costs), file=sys.stderr)
    print(",".join(str(number) for number in sorted(bins[index - 1])))
    return 0


def cmd_costdata(args):
    try:
        costs = load_costs(args.table)
    except OSError as error:
        print("ctest-costs.py: cannot read %s: %s" % (args.table, error.strerror),
              file=sys.stderr)
        return 1
    if not costs:
        print("ctest-costs.py: no costs in %s" % args.table, file=sys.stderr)
        return 1
    default = statistics.median(costs.values())
    try:
        listing = json.loads(run_ctest(args.build_dir, "--show-only=json-v1"))
        names = [test["name"] for test in listing.get("tests", [])]
    except (subprocess.CalledProcessError, OSError, ValueError, KeyError,
            AttributeError) as error:
        print("ctest-costs.py: cannot list tests: %s" % error, file=sys.stderr)
        return 1
    if not names:
        print("ctest-costs.py: ctest listed no tests", file=sys.stderr)
        return 1
    # ctest splits each cost line on spaces, so a name containing whitespace
    # would be misparsed.
    usable = [name for name in names if not re.search(r"\s", name)]
    directory = os.path.join(args.build_dir, "Testing", "Temporary")
    os.makedirs(directory, exist_ok=True)
    with open(os.path.join(directory, "CTestCostData.txt"), "w") as out:
        for name in usable:
            out.write("%s 1 %.2f\n" % (name, costs.get(name, default)))
        out.write("---\n")
    print("ctest-costs.py: wrote %d of %d tests (%d at the median, %d skipped for "
          "whitespace in the name)"
          % (len(usable), len(names), sum(1 for n in usable if n not in costs),
             len(names) - len(usable)), file=sys.stderr)
    return 0


SLOWDOWN_WARN = 2.0


def runner_slowdown(results, costs_path, baseline):
    """(slowdown, description, detail or None) of this run against the cost table."""
    try:
        costs = load_costs(costs_path)
    except OSError as error:
        return 1.0, "not scaled, cannot read the cost table %s (%s)" % (
            costs_path, error.strerror), None
    passed = [name for name, (_seconds, ok) in results.items() if ok]
    both = [name for name in passed if name in costs]
    expected = sum(costs[name] for name in both)
    if not passed or len(both) < MIN_COST_COVERAGE * len(passed) or expected <= 0:
        return 1.0, "not scaled, the cost table %s covers %d of %d passed tests" % (
            costs_path, len(both), len(passed)), None
    ratio = sum(results[name][0] for name in both) / expected
    slowdown = max(1.0, ratio / baseline)
    scaling = ("runner %.2fx the cost table, %.2fx after the %gx debug baseline"
               % (ratio, slowdown, baseline))
    detail = ("%d tests compared, %.0f s against %.0f s"
              % (len(both), ratio * expected, expected))
    return slowdown, scaling, detail


def recheck_verdicts(over, recheck, limit):
    """[(main seconds, name, re-check seconds or None, still over, verdict)]."""
    verdicts = []
    for seconds, name in over:
        if name not in recheck:
            verdicts.append((seconds, name, None, True, "missing from the re-check log"))
            continue
        again, ok = recheck[name]
        if not ok:
            verdicts.append((seconds, name, again, True, "failed on re-check"))
        elif again > limit:
            verdicts.append((seconds, name, again, True, "still over on re-check"))
        else:
            verdicts.append((seconds, name, again, False, "passed on re-check"))
    return verdicts


def cmd_budget(args):
    try:
        if args.labels_json:
            json_text = open(args.labels_json).read()
        else:
            json_text = run_ctest(args.build_dir, "--show-only=json-v1")
        labels = test_properties(json_text, "LABELS")
        results = first_results(args.log)
    except (subprocess.CalledProcessError, OSError, ValueError, KeyError,
            AttributeError) as error:
        print("ctest-costs.py: budget: %s" % error, file=sys.stderr)
        return 2
    judged = results
    if not results:
        print("ctest-costs.py: budget: no result lines in %s" % args.log, file=sys.stderr)
        return 2
    if not labels:
        print("ctest-costs.py: budget: no tests listed by ctest", file=sys.stderr)
        return 2
    recheck = None
    recheck_problem = None
    if args.recheck_log:
        try:
            recheck = first_results(args.recheck_log)
        except OSError as error:
            recheck = {}
            recheck_problem = "cannot read the re-check log %s (%s)" % (
                args.recheck_log, error.strerror)
    # The log holds only the parallel run, so a suite that failed or timed out
    # there and passed the serial re-run is judged by its parallel time. A test
    # missing from the listing is judged as not heavy.
    unlisted = sorted(name for name in results if name not in labels)
    if args.no_scale:
        slowdown, scaling, detail = 1.0, "not scaled, --no-scale", None
    else:
        slowdown, scaling, detail = runner_slowdown(results, args.costs, args.baseline)
    limit = args.seconds * slowdown
    over = sorted(((seconds, name) for name, (seconds, _ok) in judged.items()
                   if args.label not in labels.get(name, ()) and seconds > limit),
                  key=lambda item: (-item[0], item[1]))
    leave = sorted(((seconds, name) for name, (seconds, ok) in judged.items()
                    if ok and args.label in labels.get(name, ()) and seconds < args.note_seconds),
                   key=lambda item: (item[0], item[1]))
    if args.over_file:
        try:
            with open(args.over_file, "w") as out:
                for _seconds, name in over:
                    out.write(name + "\n")
        except OSError as error:
            print("ctest-costs.py: budget: cannot write %s: %s"
                  % (args.over_file, error.strerror), file=sys.stderr)
            return 2
    verdicts = recheck_verdicts(over, recheck, limit) if recheck is not None else None
    final = ([(seconds, name) for seconds, name, _again, still, _v in verdicts if still]
             if verdicts is not None else over)
    print("Test time budget: %s, budget %.0f s per test not labelled '%s' (%g s base; %s"
          "%d tests checked)"
          % (scaling, limit, args.label, args.seconds, detail + "; " if detail else "",
             len(judged)))
    if slowdown > SLOWDOWN_WARN:
        note = ("runner %.1fx slower than expected; a suite-wide slowdown from this PR "
                "would be hidden by the scaled budget" % slowdown)
        print()
        print("Warning: %s." % note)
        print("::warning::Test time budget: %s" % note, file=sys.stderr)
    if final:
        print()
        print("%d test(s) over the budget, slowest first:" % len(final))
        for seconds, name in final:
            print("  %8.2f s  %s" % (seconds, name))
        print()
        if args.over_file and verdicts is None:
            print("Each is re-run alone before the budget is judged.")
        else:
            print("Fix each by speeding the suite up or splitting it, or by adding it to "
                  "_natron_heavy_suites in Tests/SuiteProperties.cmake.")
    elif verdicts:
        print("No test is over the budget after the re-check.")
    else:
        print("No test is over the budget.")
    if verdicts:
        print()
        print("Re-check of the %d first-pass offender(s), each run alone, main time first:"
              % len(verdicts))
        for seconds, name, again, _still, verdict in verdicts:
            print("  %8.2f s  %s  re-check %s, %s"
                  % (seconds, name, "none" if again is None else "%.2f s" % again, verdict))
        if recheck_problem:
            print()
            print("The re-check counts every offender as still over: %s." % recheck_problem)
    if leave:
        print()
        print("Could leave '%s' (under %g s, not a failure):" % (args.label, args.note_seconds))
        for seconds, name in leave:
            print("  %8.2f s  %s" % (seconds, name))
    if unlisted:
        print()
        print("%d test(s) are not in the ctest listing and were judged as not '%s': %s"
              % (len(unlisted), args.label, ", ".join(unlisted)))
    if verdicts is not None:
        for seconds, name, again, still, verdict in verdicts:
            print("::%s::Test over the time budget: %s, %.2f s against %.2f s, re-check %s, %s"
                  % ("error" if still else "warning", name, seconds, limit,
                     "none" if again is None else "%.2f s" % again, verdict),
                  file=sys.stderr)
    elif not args.over_file:
        for seconds, name in over:
            ok = results[name][1]
            print("::error::Test over the time budget: %s, %.2f s against %.2f s%s"
                  % (name, seconds, limit,
                     "" if ok else " (failed in the parallel run, passed only on the re-run)"),
                  file=sys.stderr)
    print()
    print("%d slowest tests:" % SLOWEST_COUNT)
    slowest = sorted(((seconds, name) for name, (seconds, _ok) in judged.items()),
                     key=lambda item: (-item[0], item[1]))[:SLOWEST_COUNT]
    for seconds, name in slowest:
        print("  %8.2f s  %s" % (seconds, name))
    return 1 if final else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = parser.add_subparsers(dest="command", required=True)
    record = sub.add_parser("record")
    record.add_argument("--output", default="Tests/ctest-costs.tsv")
    record.add_argument("logs", nargs="+")
    record.set_defaults(func=cmd_record)
    assign = sub.add_parser("assign")
    assign.add_argument("--shard", required=True)
    assign.add_argument("--jobs", type=int, default=1)
    assign.add_argument("--costs", required=True)
    assign.add_argument("--build-dir", default=".")
    assign.add_argument("--regex", help="ctest -R of the run being sharded")
    assign.add_argument("--label", help="ctest -L of the run being sharded")
    assign.add_argument("--label-exclude", help="ctest -LE of the run being sharded")
    assign.add_argument("--list-file")
    assign.add_argument("--json-file")
    assign.set_defaults(func=cmd_assign)
    costdata = sub.add_parser("costdata")
    costdata.add_argument("--build-dir", required=True)
    costdata.add_argument("--table", default="Tests/ctest-costs.tsv")
    costdata.set_defaults(func=cmd_costdata)
    budget = sub.add_parser("budget")
    budget.add_argument("--build-dir", default=".")
    budget.add_argument("--labels-json", help="saved `ctest --show-only=json-v1` output")
    budget.add_argument("--log", required=True)
    budget.add_argument("--seconds", type=float, default=60)
    budget.add_argument("--label", default="heavy")
    budget.add_argument("--note-seconds", type=float, default=20)
    budget.add_argument("--costs", default="Tests/ctest-costs.tsv")
    # The cost table comes from NDEBUG remote-gate shards; a normal PR debug
    # leg runs about 1.3x their per-test times.
    budget.add_argument("--baseline", type=float, default=1.3)
    budget.add_argument("--no-scale", action="store_true")
    budget.add_argument("--over-file", help="write the over-budget test names here")
    budget.add_argument("--recheck-log", help="ctest log of the over-budget tests re-run alone")
    budget.set_defaults(func=cmd_budget)
    args = parser.parse_args()
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
