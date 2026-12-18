"""Times a SceneRayCaster build plus 10k downward rays on the Island stage, cold and warm.

Run inside NatronRenderer (NatronEngine only exists in its embedded interpreter):

  BENCH_STAGE=/path/to/island.usda NatronRenderer -b tools/bench/scene_ray_caster_island.py

Environment:
  BENCH_STAGE  the stage to open (default /home/bosley/git/Natron/.local/usd/island.usda)
  BENCH_RAYS   rays per phase (default 10000)
  BENCH_SEED   random seed for the ray origins (default 783)

Prints one line: stage open, cold build + casts, and warm build + casts (a second caster for
the same stage, time and purpose) with their hit counts, and the mesh BVHs built in all.
"""

import os
import random
import sys
import time

import NatronEngine
from pxr import Usd, UsdGeom, UsdUtils

STAGE = os.environ.get("BENCH_STAGE", "/home/bosley/git/Natron/.local/usd/island.usda")
RAYS = int(os.environ.get("BENCH_RAYS", "10000"))
SEED = int(os.environ.get("BENCH_SEED", "783"))
DOWN = [0.0, -1.0, 0.0]


def castPhase(cacheId, origins):
    start = time.perf_counter()
    caster = NatronEngine.SceneRayCaster(cacheId, 1.0, 0)
    if not caster.isValid():
        sys.exit("no caster for the cached stage")
    hits = 0
    for origin in origins:
        if caster.intersect(origin, DOWN).hit:
            hits += 1
    return time.perf_counter() - start, hits


def main():
    start = time.perf_counter()
    stage = Usd.Stage.Open(STAGE)
    if not stage:
        sys.exit("cannot open " + STAGE)
    openSeconds = time.perf_counter() - start

    cacheId = UsdUtils.StageCache.Get().Insert(stage).ToLongInt()

    cache = UsdGeom.BBoxCache(Usd.TimeCode(1.0), [UsdGeom.Tokens.default_, UsdGeom.Tokens.render])
    box = cache.ComputeWorldBound(stage.GetPseudoRoot()).ComputeAlignedRange()
    lo, hi = box.GetMin(), box.GetMax()
    height = hi[1] + 0.1 * (hi[1] - lo[1]) + 1.0
    rng = random.Random(SEED)
    origins = [[rng.uniform(lo[0], hi[0]), height, rng.uniform(lo[2], hi[2])] for _ in range(RAYS)]

    coldSeconds, coldHits = castPhase(cacheId, origins)
    warmSeconds, warmHits = castPhase(cacheId, origins)

    print("SceneRayCaster island: open %.3fs, cold build+10k %.3fs (%d hits), "
          "warm build+10k %.3fs (%d hits), mesh BVHs built %d"
          % (openSeconds, coldSeconds, coldHits, warmSeconds, warmHits,
             NatronEngine.SceneRayCaster.meshBuildCount()))
    sys.stdout.flush()


main()
