# Forest-scale viewer benchmark

A synthetic forest far bigger than any real scene, and a bench that orbits the 3D viewer around it (or
around Island) in three draw modes: BBox, Budgeted with the viewer's default polygon budget, and Full.
There is no pass bar. The records are numbers to compare across builds and machines. A Full draw that
does not fit in VRAM shows up as slow frames, a timed-out or aborted record, or an out_of_memory record.
The run does not fail because of it.

| File | Purpose |
|---|---|
| `make_forest.py` | Writes the forest stage with pxr Python (no numpy) and prints one summary line. |
| `bench_viewer.py` | The Natron GUI script. It opens a stage in USDRead, frames it, orbits 360 degrees per mode and appends JSONL records. |
| `run_forest_bench.sh` | Runs `bench_viewer.py` under Xvfb in natron-dev (`--xvfb`) or on this display's GPU (`--host`), and writes `<out>/<label>.jsonl` plus `.done`. |

## The stage

```
python3 tools/bench/forest/make_forest.py --out build/bench/forest/forest.usdc     # full size
python3 tools/bench/forest/make_forest.py --instances 1000 --tris-per-tree 10000 \
    --out build/bench/forest/small.usdc                                           # local variant
```

- **Terrain:** a 4 km by 4 km heightfield (`--terrain-size`, `--terrain-res` cells a side, 2M triangles
  at the default 1024).
- **Tree prototypes:** `--prototypes` of them (default 10), written once under the class prim `/Trees`.
  Each tree is about `--tris-per-tree` triangles (default 1M). About 30% are recursive branch cylinders
  and the rest are leaf cards. The Render scope is purpose render, and it has a proxyPrim: a 96-triangle
  trunk and crown with purpose proxy.
- **Forest:** `/World/Forest` is a PointInstancer of `--instances` trees (default 1M). It references the
  prototypes as instanceable prims and gives each tree a random position on the terrain, a yaw and a
  scale. With `--nested 10` it instead instances 10 PointInstancers of 100k trees each, one per tile of
  the terrain.
- **Determinism:** everything is drawn from `--seed`, so the same arguments write the same bytes.

The summary line gives the instance count, the triangles per prototype, the terrain triangles and the
instanced total. At full size the instanced total is 10^12 triangles, which is what Full draw is asked to
draw. On this host, the stages came out at:

| Variant | File | Written in |
|---|---|---|
| `--instances 1000 --tris-per-tree 10000` | 13.9 MB (12 MB of it is the terrain) | 2.3 s |
| full size (1M instances, 1M tris per tree) | 222 MB | 38 s |

Keep `.usdc`. A `.usda` of the full size would be several GB of text.

## The bench

```
# Local check, under Xvfb in natron-dev (llvmpipe: the numbers prove the bench, not the viewer)
tools/bench/forest/run_forest_bench.sh --xvfb --appimage /path/in/checkout/Natron.AppImage \
    --stage build/bench/forest/small.usdc --steps 30 --mode-limit-s 300
# then wait for build/bench/forest/out/small-xvfb.jsonl.done

# GPU host or VM, the forest
tools/bench/forest/run_forest_bench.sh --host --appimage Natron.AppImage --stage forest.usdc

# GPU host or VM, Island (give it time to stream in before orbiting)
tools/bench/forest/run_forest_bench.sh --host --appimage Natron.AppImage --stage /data/island/island.usda \
    --label island --settle-s 20 --settle-rss-mb 256
```

- **Camera:** the viewer's own camera. It is framed on the stage, and `--pitch` can tilt it once. It is
  then tumbled by Alt+drag mouse moves of exact size, 900 px for 360 degrees, so every mode follows the
  same path.
- **Timing:** each move waits for its frame, and its time runs from the move to that frame's paint.
- **Modes:** BBox is USDRead's Levels initial draw (`--bbox-levels`). Budgeted is Geometry with the
  viewer's polygon budget on at its default limit. Full is Geometry with the budget off.
- **Before each orbit:** the mode waits until loads, draw changes and the budget have been quiet for
  `--settle-s`.
- **Stand-in:** it stays off, as in every GUI test, so each step times a real frame.

Records (see `bench_viewer.py` for every field):

- **`open`:** `first_frame_ms`.
- **`mode:bbox`, `mode:budgeted`, `mode:full`:**
  - the frame times: `switch_ms`, `frame_ms_mean`, `frame_ms_p50`, `frame_ms_p90`, `frame_ms_p99`,
    `frame_ms_max` and `fps`
  - the orbit's progress: `steps_done`, `step_timeouts` and `truncated`
  - memory: `peak_rss_mb`
  - for Budgeted only: the budget state
- **VRAM:** with `--host`, `vram_peak_mb` and the other memory fields come from `sample_vram.sh` (amdgpu
  sysfs or nvidia-smi).
- **Watchdog:** `tools/bench/heavy_scene_watchdog.sh` enforces a limit on each record's stage of the run
  and writes a record for any mode that never reported.

**Time budget:** one run should stay within about 30 minutes. Each mode's orbits stop at
`--mode-limit-s` (default 480 s) and the record is marked `truncated`. Lower `--steps` or `--reps` when a
machine is slow.
