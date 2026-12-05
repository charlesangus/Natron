# Runs the overlay warp bench (Engine/OverlayWarpBench.h) in a background session; overlay_warp_bench.sh
# runs it from an AppImage:
#
#   Natron -b tools/bench/overlay_warp_bench.py
#
# The bench resets the project and builds its LensDistortion, SplineWarp and STMap chains itself.
# Its OVERLAY_WARP_BENCH lines go to stdout, followed by OVERLAY_WARP_BENCH_RESULT ok=<0|1>.
#
# Environment:
#   BENCH_FULL   0 runs every approach once over a single shape as a quick check (default 1: timed
#                within a budget at 1, 100 and 500 shapes)

import os
import sys

FULL = os.environ.get("BENCH_FULL", "1") != "0"


def main():
    ok = app.runOverlayWarpBench(FULL)
    print("OVERLAY_WARP_BENCH_RESULT ok=%d" % (1 if ok else 0))
    sys.stdout.flush()


main()
