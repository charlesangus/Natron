#!/usr/bin/env python3
"""A VM noise canary for bench sittings: a separate process that should never stop.

    jitter_canary.py [--parent PID] OUT.jsonl
    jitter_canary.py --self-test

Sleeps 5 ms at a time on time.monotonic(), the stall monitor's clock, and appends to OUT one
{"start_ms", "duration_ms"} line for every wake-up that came more than 20 ms after the one before
(start_ms is the earlier wake-up), and once a second a {"steal_ms", "t_ms"} line: the steal time
of the "cpu" line of /proc/stat since the previous such line, summed over every CPU, in ms. It is
pinned to no core and runs at normal priority, so it is scheduled as Natron is: a gap here that
overlaps a Natron stall says the machine stopped, not Natron.

It runs until SIGTERM or SIGINT, or until the process --parent names has gone.
"""
import json
import os
import signal
import sys
import tempfile
import time

SLEEP_S = 0.005
GAP_MS = 20.0
STEAL_PERIOD_MS = 1000.0
# After the "cpu" label: user nice system idle iowait irq softirq steal.
STEAL_FIELD = 8


def read_steal_ticks(path="/proc/stat"):
    """The cpu line's steal column in clock ticks, or None where it cannot be read."""
    try:
        with open(path) as f:
            for line in f:
                fields = line.split()
                if fields and fields[0] == "cpu":
                    return int(fields[STEAL_FIELD]) if len(fields) > STEAL_FIELD else None
    except (OSError, ValueError):
        return None
    return None


class Canary(object):
    def __init__(self, out, clock=time.monotonic, sleep=time.sleep, steal=read_steal_ticks, tick_ms=None):
        self.out = out
        self.clock = clock
        self.sleep = sleep
        self.steal = steal
        self.tick_ms = tick_ms if tick_ms is not None else 1000.0 / os.sysconf("SC_CLK_TCK")
        self.last_ms = clock() * 1000.0
        self.steal_at_ms = self.last_ms
        self.steal_ticks = steal()

    def write(self, record):
        self.out.write(json.dumps(record, sort_keys=True) + "\n")
        self.out.flush()

    def step(self):
        self.sleep(SLEEP_S)
        now = self.clock() * 1000.0
        if now - self.last_ms > GAP_MS:
            self.write({"start_ms": round(self.last_ms, 3), "duration_ms": round(now - self.last_ms, 3)})
        self.last_ms = now
        if now - self.steal_at_ms >= STEAL_PERIOD_MS:
            ticks = self.steal()
            if ticks is not None and self.steal_ticks is not None:
                self.write({"steal_ms": round((ticks - self.steal_ticks) * self.tick_ms, 3), "t_ms": round(now, 3)})
            self.steal_ticks = ticks
            self.steal_at_ms = now

    def run(self, keep_going):
        while keep_going():
            self.step()


def alive(pid):
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    return True


def main(argv):
    if argv == ["--self-test"]:
        return self_test()
    parent = None
    if len(argv) == 3 and argv[0] == "--parent":
        parent, argv = int(argv[1]), argv[2:]
    if len(argv) != 1:
        sys.stderr.write(__doc__)
        return 2
    stop = []
    signal.signal(signal.SIGTERM, lambda *_: stop.append(True))
    signal.signal(signal.SIGINT, lambda *_: stop.append(True))
    with open(argv[0], "a") as out:
        canary = Canary(out)
        checked = [canary.last_ms]

        def keep_going():
            if stop:
                return False
            if parent is not None and canary.last_ms - checked[0] >= STEAL_PERIOD_MS:
                checked[0] = canary.last_ms
                return alive(parent)
            return True

        canary.run(keep_going)
    return 0


def self_test():
    class Clock(object):
        def __init__(self, wakes):
            self.wakes = list(wakes)
            self.now = self.wakes.pop(0)

        def __call__(self):
            return self.now

        def sleep(self, _s):
            self.now = self.wakes.pop(0)

    tmp = tempfile.mkdtemp()
    stat_path = os.path.join(tmp, "stat")

    def write_stat(steal):
        with open(stat_path, "w") as f:
            f.write("cpu  100 0 50 1000 3 0 1 %d 0 0\ncpu0 100 0 50 1000 3 0 1 %d 0 0\nintr 1\n" % (steal, steal))

    write_stat(40)
    # 5 ms steps with two late wake-ups (30 ms and 20 ms exactly, which is not later than 20 ms),
    # then steps past one and two seconds.
    wakes = [10.000, 10.005, 10.010, 10.040, 10.045, 10.065, 10.070, 11.000, 11.005, 12.010]
    clock = Clock(wakes)

    def steal():
        return read_steal_ticks(stat_path)

    out_path = os.path.join(tmp, "canary.jsonl")
    with open(out_path, "w") as out:
        canary = Canary(out, clock=clock, sleep=clock.sleep, steal=steal, tick_ms=10.0)
        for _ in range(6):
            canary.step()
        write_stat(55)
        for _ in range(3):
            canary.step()
    lines = [json.loads(l) for l in open(out_path)]
    gaps = [l for l in lines if "duration_ms" in l]
    steals = [l for l in lines if "steal_ms" in l]
    assert [(g["start_ms"], g["duration_ms"]) for g in gaps] == [(10010.0, 30.0), (10070.0, 930.0), (11005.0, 1005.0)], gaps
    assert [(s["steal_ms"], s["t_ms"]) for s in steals] == [(150.0, 11000.0), (0.0, 12010.0)], steals
    assert read_steal_ticks(os.path.join(tmp, "missing")) is None
    with open(stat_path, "w") as f:
        f.write("cpu  1 2 3 4\n")
    assert read_steal_ticks(stat_path) is None
    for name in os.listdir(tmp):
        os.unlink(os.path.join(tmp, name))
    os.rmdir(tmp)
    print("jitter_canary.py self-test passed")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
