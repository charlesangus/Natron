# Forest-scale viewer benchmark

A synthetic forest far bigger than any real scene, and a bench that orbits the 3D viewer around it (or
around Island) in three draw modes: BBox, Budgeted with the viewer's default polygon budget, and Full.
There is no pass bar. The records are numbers to compare across builds and machines.

A Full draw too big for the GPU does not show up as slow frames on NVIDIA. At the forest's full size
(10^12 triangles) on an RTX 3090, Storm presents an empty image, with no trees and no terrain, at over
100 fps. Its GPU timer reads about 1.85e11 ms per frame and its items-drawn counter can read 2^32, while
the overlays (grid, level boxes, budget boxes) still draw. Storm's later passes in the same run are
spoiled the same way. The bench marks such a mode `fail` with `failed_reason` "storm frame invalid"
(see Records), so keep Full last in `--modes` and never open in it. A Full draw that overflows VRAM
without this can still show up as slow frames, a timed-out or aborted record, or an out_of_memory
record. The run does not fail because of either.

The guard does not catch every lost draw. In one run, a Full that followed Budgeted read a plausible
10 ms timer with the same empty image, so check the screenshot of any Geometry mode whose GPU time is far
below its triangle count (the 3090 managed about 3×10^9 triangles per second on Island).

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

# GPU host or VM, Island: load every payload, and give it time to stream in before orbiting
tools/bench/forest/run_forest_bench.sh --host --appimage Natron.AppImage --stage /data/island/island.usda \
    --label island --load-payloads --settle-s 20 --settle-rss-mb 256 --settle-timeout-s 1800 --min-rss-mb 25000

# A sampled profile pass, after the timing runs: gdb stacks of every thread while full runs
tools/bench/forest/run_forest_bench.sh --host --appimage Natron.AppImage --stage forest.usdc \
    --label forest-sampled --modes bbox,full --sample --sample-modes full --symbols natron-symbols.tar.gz
```

- **Camera:** the viewer's own camera. It is framed on the stage, and `--pitch` can tilt it once. It is
  then tumbled by Alt+drag mouse moves of exact size, 900 px for 360 degrees, so every mode follows the
  same path.
- **Timing:** each move waits for its frame, and its time runs from the move to that frame's paint.
- **Modes:** BBox is USDRead's Levels initial draw (`--bbox-levels`). Budgeted is Geometry with the
  viewer's polygon budget on at its default limit. Full is Geometry with the budget off. With
  `--load-payloads`, Budgeted and Full use Geometry (Load Payloads).
- **Open:** the stage opens in `--open-draw` (default Budgeted with `--load-payloads`, else the first
  mode), and the open record waits for the settled view. With `--load-payloads` that wait is the whole
  load, so no mode's record times it, and BBox runs on a loaded stage. Opening in Full is refused unless
  `--allow-open-full`, and a Full that is not the last of `--modes` draws a warning, since a Full draw too
  big for the GPU spoils every Storm pass after it.
- **Before each orbit:** the mode waits until loads, draw changes and the budget are quiet, the fill is
  complete (`natronSceneFillComplete`, which takes in texture and budget box uploads) and a paint has
  landed after the quiet window opened, all for `--settle-s`. The wait is capped by `--settle-timeout-s`.
- **Stand-in:** it stays off, as in every GUI test, so each step times a real frame. Each step still
  records whether it showed the stand-in.
- **Vsync:** `--host` turns it off (`NATRON_GL_SWAP_INTERVAL=0`, `__GL_SYNC_TO_VBLANK=0`). With it on,
  each step waits for the display's refresh, so a 60 Hz display holds every step at 33 ms.
- **Profile spans:** `--host` also sets `NATRON_BUDGET_PROFILE=1`, `NATRON_DRAW_STATE_TIMING=1` and
  `NATRON_GPU_TIMER_EAGER=1`. The environment can override each. The records' `natron_env` says what
  was set.

Records (see `bench_viewer.py` for every field):

- **Every record:** `gl_renderer`, `gl_swap_interval` (`natronGlSwapInterval`, 0 with vsync off),
  `natron_env`, `open_draw`, `stack_sampled` and `symbols`.
- **`open`:** `first_frame_ms`, then `load_ms` (to the settled view, with every payload in when loading),
  `rss_mb_settled` and `budget_settled` (the budget's counted and drawn polygons at rest).
- **`mode:bbox`, `mode:budgeted`, `mode:full`:**
  - the switch: `apply_ms`, `switch_ms` (the change to the start of the quiet window), `settle_wall_ms`,
    `switch_stall_ms` (`settle_wall_ms - switch_ms - settle_s`, the main thread blocked by the switch),
    `settle_poll_gap_max_ms` (the longest the settle's 100 ms poll was held off) and
    `switch_draw_timings` (the five slowest draw timing records of the switch)
  - `first_step_ms`, the first orbit step, which takes in what the switch left; the frame times of the
    other steps: `frame_ms_mean`, `frame_ms_p50`, `frame_ms_p90`, `frame_ms_p99`, `frame_ms_max` and
    `fps`
  - the orbit's progress: `steps_done`, `step_timeouts` and `truncated`
  - what each step drew, in `steps`: its frame time, whether it showed the stand-in, the fill's progress
    and completeness, the purposes shown (proxy, render, guide) and the latest Storm frame's cost and
    passes; summed up in `stand_in_steps`, `fill_complete_steps` and `purposes_seen`
  - the profile spans of the orbit: `orbit_spans` (totals), `orbit_spans_per_frame_ms`, and
    `gpu_split_ms`, the GPU time per presented frame of Hydra's draws, Storm's cull, the overlay pass and
    the budget boxes
  - memory: `peak_rss_mb` and `rss_mb_settled`. Below `--min-rss-mb`, the record's result is `fail`
    with a `failed_reason`: an Island that never loaded its payloads.
  - Storm validity: a GPU span over 1e6 ms for one read, or `count_hydraItemsDrawn` of 2^32 or more per
    frame, makes the result `fail` with `failed_reason` "storm frame invalid" and the offending values
    in `storm_invalid`. `after_full` is true for a mode that ran after Full, or after an open in Full.
  - `screenshot`: a grab of the screen once the mode settled, `<out>/<label>/<label>-<mode>.png`
    (`--no-shots` leaves it out)
  - for Budgeted only: the budget state
- **VRAM:** with `--host`, `vram_peak_mb` and the other memory fields come from `sample_vram.sh` (amdgpu
  sysfs or nvidia-smi).
- **Kernel log:** with `--host`, `<result>.xid.txt` holds the `dmesg` lines naming an NVIDIA Xid (GPU
  reset, fault or watchdog kill), "no Xid lines in dmesg", or why dmesg could not be read. It covers
  the whole boot, so compare the timestamps with the run's.
- **Watchdog:** `tools/bench/heavy_scene_watchdog.sh` enforces a limit on each record's stage of the run
  and writes a record for any mode that never reported.

## Profiling

`--sample` (with `--host`) takes gdb stack samples of every thread of Natron, one every
`--sample-interval` seconds (default 1), into `<out>/<label>.jsonl.stacks`. The samples run only while
a mode of `--sample-modes` runs, from its switch to the end of its orbit, never during the open or the
load. Each sample stops the process, so a sampled run's frame times are skewed: run it after the timing
runs, and keep only its stacks. `heavy_scene_stack_window.py` folds one mode's samples into the top stacks
of the main and render threads:

```
python3 tools/bench/heavy_scene_stack_window.py out/forest-sampled.jsonl.stacks \
    --results out/forest-sampled.jsonl --label forest-sampled --scenario mode:full --symbols out/symbols
```

gdb names the libraries' exported frames on its own. Natron's own frames need `--symbols`: the
`natron-symbols.tar.gz` that `tools/ci/remote/build.sh --debug-symbols` downloads with its AppImage, or
the directory it unpacks to. A tarball is unpacked into `<out>/symbols`. Without gdb, or when gdb cannot
attach, the run goes on without samples, and `<result>.stacks.err` says why.

**Time budget:** one run should stay within about 30 minutes. Each mode's orbits stop at
`--mode-limit-s` (default 480 s) and the record is marked `truncated`. Lower `--steps` or `--reps` when a
machine is slow. Island's `--load-payloads` open takes about 10 minutes of that on its own.
