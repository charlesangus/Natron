# Render-scaling benchmarks

Scripts for measuring how Natron's graph construction and rendering scale with node count, and
for finding where the time goes. Everything runs in the `natron-dev` container against
`build/release`.

| File | Purpose |
|---|---|
| `graph_bench.py` | Builds one synthetic graph in NatronRenderer, renders it, appends a JSON result line. |
| `run_matrix.sh` | Runs `graph_bench.py` over topologies and sizes, one process per configuration. |
| `profile_run.sh` | Runs one configuration and samples its stacks with eu-stack once the graph is built; `SAMPLER=states` samples thread states instead. |
| `sample_stacks.sh` | The eu-stack sampler (needs `docker exec -u root --privileged` for ptrace). |
| `sample_states.sh` | Counts running threads from `/proc` without stopping the process; use it for concurrency. |
| `lib.sh` | Sourced by `run_matrix.sh` and `profile_run.sh`: cooldown, CPU frequency logging, and writing the clock into the result record. |
| `analyze_stacks.py` | Summarises eu-stack samples: busy/blocked/idle, activity, self and inclusive functions. |
| `compare.py` | Compares two result files per (topology, n, resolution, named), or two edit-latency files per configuration; exits non-zero on a regression past `--threshold`. |
| `baselines/edit-latency.jsonl` | The edit-latency baseline: all 32 configurations, 10 edits each, on the user's host. |
| `stream_bench.c` | Node-at-a-time vs tiled vs fused cost of a chain of point ops on this machine. |
| `page_fault_bench.c` | First-touch cost, huge-page coverage and THP counters of a fresh buffer allocated like `HostImageMemory`, with optional competing memcpy load. |
| `make_plates.py` | Writes the synthetic EXR plates and the deep sequence the plate-fed families read. |
| `gpu_region_bench.sh` | GPU Off/Auto comparison of spatial nodes (alone and between Grades) and the M82 comps from a Natron AppImage, as first-frame, re-render, jump and playback sessions; keeps each run's render profile. |
| `gpu_region_summary.py` | Splits the GPU region records of those profiles into per-phase times per region and per node. |
| `gpu-region-profile-sample.jsonl` | Region records in the current format, used by `gpu_region_summary.py --self-test`. |
| `raw_large_bench.sh`, `raw_large_bench.py` | Renders a camera raw file through the whole Develop RAW chain from a Natron AppImage at 1, 2 and 4 render threads (`BENCH_THREADS`) and prints time, speedup and peak RSS per count. |
| `cache_probe_bench.py` | Probe, miss and sampling cost of a disk tier holding 300,000 files, through the worker mode of `Tests`; see Disk tier probe bench. |
| `cache_hash_pair.sh` | Whether a release's `Natron` and `NatronRenderer` compute the same content hash, from an AppImage or bundle directory. |
| `edit_latency.sh`, `edit_latency_bench.py` | Edit-to-viewer latency of Read(raw) -> Develop RAW chain -> Grade or HSVKeyer -> Viewer from a Natron AppImage, with each node's cache state and device per edit; see Edit latency. |
| `admission_bench.sh` | Both cache admission policies over `edit_latency.sh`, alternating run by run, with peak RSS and disk writes; see Admission policy bench. |
| `reformat_filter_bench.sh`, `reformat_filter_bench.py` | CPU cost of a 4x Reformat downscale with Cubic and Lanczos 3, a main AppImage against a branch AppImage. |
| `utility_raster_bench.sh`, `utility_raster_bench.py` | Natron Utility Ray mode against Raster mode on a projected card with motion blur, from a Natron AppImage on a GPU: median and p95 frame time per mode and sample count, and the Ray over Raster ratios. |
| `utility_volume_bench.sh`, `utility_volume_bench.py` | Natron Utility volume cost from a Natron AppImage: a spot-lit scene bare, with a Fog Box and with a smoke VDB on the CPU and the GPU, median and p95 frame time per shot, each volume shot against its bare twin, and a `--compare` of two AppImages in one sitting. |
| `particle_gpu_bench.sh`, `particle_gpu_bench.py` | Particle solver with 1M live particles over 100 frames, CPU (`NATRON_GPU=off`) against the GPU resident path (`auto`), from a Natron AppImage on a GPU host: per-frame mean, median, p95, first frame and total, device memory added, fallback notes; see Particle GPU bench. |
| `particle_gpu_sweep.sh`, `particle_gpu_table.py` | Particle solver configs (emission type, count, substeps, birth rate) through `particle_gpu_bench.sh`, a before AppImage against an after AppImage, interleaved over reps, and markdown tables of frame times and the per-frame transfer, wait and birth breakdown; see Particle GPU sweep. |
| `classify.py` | Prints a boundedness verdict (CPU, bandwidth, IO, RAM, host overhead) per result record. |
| `bezier_keying_bench.py` | Keys Roto Beziers at 1..K frames in NatronRenderer and prints the keying time per K, the median per-edit cost and the log-log slope against K. |
| `geo_scale.py` | Times GeoTransform, GeoEdit, GeoDelete, GeoToUSD, `geoEncodePattern` and `geoExpandPoints` on a 10M-point grid with the bench-only `DISABLED_GeoBenchTest` suite (`Tests/GeoBench_Test.cpp`) of two `Tests` binaries, and prints median time and peak RSS per stage, before against after. |

Topologies: `chain` (N Grades in series), `mixed` (Grade/Blur/Transform/ColorCorrect in series),
`wide` (sources merged by a balanced tree), `comp` (seeded random DAG with fan-out and merges).
Per-node chains isolate one node's cost: `ccchain` and `blurchain` (N ColorCorrects or Blurs),
`xfchain` (N Transform + Grade pairs, since Transforms in series concatenate), `mergechain` (N
Merges, each with the same second source) and `mergesrcchain` (each Merge with a fresh
CheckerBoard). Take the marginal cost between two sizes, and subtract `chain` from `xfchain` and
`mergechain` from `mergesrcchain`.
Two fixed graphs measure GPU regions on spatial nodes: `gtg` (Grade -> Transform with motion blur
`BENCH_MOTION_BLUR`, default 1 -> Grade) and `gebg` (Grade -> Erode `BENCH_ERODE_SIZE`, default 6 ->
Blur -> Grade); `BENCH_N` does not apply to them.
Resolutions: `tiny` (32x32, isolates per-node overhead), `hd`, `uhd`. Sources are animated so
nothing is cached as frame-invariant.

```
tools/bench/run_matrix.sh tiny tiny 5 0 chain:10,100,1000 wide:10,100,1000
tools/bench/profile_run.sh chain1000 60 0.5 BENCH_TOPO=chain BENCH_N=1000 BENCH_FRAMES=40
python3 tools/bench/analyze_stacks.py build/bench/samples-chain1000.txt
python3 tools/bench/compare.py build/bench/results-before.jsonl build/bench/results-after.jsonl --threshold 1.5
```

Results land in `build/bench/results-<tag>.jsonl`, logs in `build/bench/logs/`.

### Expression evaluation

Three topologies measure Python knob expressions, each a CheckerBoard followed by N Grades in
series whose Gain (`gain`, dimension 0) is an expression:

| Topology | Expressions |
|---|---|
| `exprchain` | the first Grade is `1 + 0.1 * sin(frame)`, every later one `<previous>.white.getValue(0) * 1.001` |
| `exprfan` | the first Grade (the master) is `sin(frame / 10)`, every later one `<master>.white.getValue(0)` |
| `exprmixed` | Grades cycle through four kinds: `constant` (`2.0 * 0.5`), `frame` (`1 + 0.1 * sin(frame)`), `sibling` (`<previous>.white.getValue(0)`) and `clamp` (`min(max(<previous>.white.getValue(0) * 1.01, 0.5), 2.0)`) |

Their nodes are always named explicitly (`BENCH_NAMED` does not apply), so naming cost stays out
of the figures. The whole-frame timing is the same as for the other topologies. After it,
`graph_bench.py` calls `getValueAtTime` on every expression knob, in creation order, at
`BENCH_FRAMES` frames past the rendered range. At each frame a cold pass runs first and a warm
pass second. Expression results are cached per time, so the cold pass is the first evaluation at
that frame and the warm pass is a cache hit. A `getValue(0)` inside an expression reads at the
time the expression is evaluated for, so a sibling lookup in the cold pass never reads another
frame's result; it does hit the sibling's entry for the same frame, which the pass computed a
moment earlier. Each call is timed with `time.perf_counter_ns`, and
the record gains:

| Field | Meaning |
|---|---|
| `expr_evals` | evaluations per pass: expression knobs x frames |
| `expr_cold_us_per_eval`, `expr_warm_us_per_eval` | mean microseconds per `getValueAtTime` call in each pass, Python call overhead included |
| `expr_cold_ms_per_frame` | cold milliseconds for all of a frame's expressions |
| `expr_by_kind` | expression kind -> cold microseconds per evaluation |
| `expr_frames` | the frames the passes ran at |
| `cpu_count` | CPUs the process may run on (`sched_getaffinity`); `cpus` is the host's count |

The spec `expr` selects the expression rows, `exprchain` and `exprfan` at 3, 30, 300, 1000 and
5000 and `exprmixed` at those sizes and 20000. Graph building at the largest sizes can outlast
the default `BENCH_TIMEOUT` of 1800 s; raise it for those rows.

```
BENCH_TIMEOUT=7200 tools/bench/run_matrix.sh expr tiny 3 0 expr
tools/bench/run_matrix.sh expr-small tiny 3 0 exprchain:3,30 exprfan:3,30 exprmixed:3,30
```

## Realistic workloads

The generator-fed families above decode nothing and keep every image far below the cache budget,
so they cannot show IO or memory limits. These families read plates from disk:

| `BENCH_TOPO` | graph | nodes |
|---|---|---|
| `readchain` | Read (plate 1) -> N Grades -> Write | N + 1 |
| `footagecomp` | K = N/4 Reads cycling the three plates, each -> Grade -> Transform (translate drifting per frame) -> CImgBlur on every other branch, merged pairwise; the first half of the merges (the leaf level first) masked by a Roto node holding one ellipse or rectangle | about 4.5 K |
| `iobound` | K = N/2 Reads -> one Merge chain -> Write (writer compression `none`) | about N |
| `rambound` | the `wide` tree (CheckerBoard -> Grade leaves, Merge tree), meant for `BENCH_RES=uhd`: at N=192 its 64 leaf images of 133 MB (float RGBA) exceed the 7.5 GB cache budget of this 15 GB machine | about N |
| `deepcomp` | K = N/2 DeepReads of the deep sequence -> DeepMerge chain -> DeepToImage -> Merge over HD plate 1 -> Write | about N |

`BENCH_RES` (`hd` or `uhd`) picks the plate resolution and project format of `readchain`,
`footagecomp` and `iobound`; `deepcomp` always uses HD. Reads loop their 8-frame sequence (`before`
and `after` set to `loop`), so every timed frame decodes a different frame. DeepRead cannot loop:
`deepcomp` needs `1 + BENCH_FRAMES + BENCH_RANGE + 1` frames on disk and fails early otherwise, so
use `BENCH_FRAMES=3 BENCH_RANGE=3` with the default plates or regenerate them with a larger
`BENCH_PLATE_FRAMES`. The deep chain's sample count grows by one per merge (K samples per pixel at
the end, about 50 MB of samples per layer at HD), so keep `deepcomp` at N <= 16 on this machine.
The Roto shapes are not animated, so each Roto matte is rendered once per frame like any other
input.

Plates: `make_plates.py` writes, per resolution, `plate_<hd|uhd>_<1|2|3>.####.exr` (frames 1-8,
half-float RGBA; plates 1 and 2 ZIP, plate 3 PIZ), and `deep_hd.####.exr` (DeepFromImage of the
HD plate 1 image with a Z ramp from 1 to 100, written by DeepWrite). Each image is a checkerboard
mixed with full-frame noise reseeded per frame, so frames differ and compress as poorly as grainy
footage. Existing complete sequences are skipped and every sequence's size is logged.
`BENCH_PLATES_RES=hd|uhd|all` (default `all`), `BENCH_PLATES_DIR` (default `build/bench/fixtures`,
gitignored), `BENCH_PLATE_FRAMES` (default 8).

```
docker exec -e BENCH_PLATES_RES=all -e REPO="$PWD" -e OFX_PLUGIN_PATH="$PWD"/build/assets/Plugins natron-dev \
    bash -lc 'cd "$REPO" && xvfb-run --auto-servernum build/release/Renderer/NatronRenderer -b tools/bench/make_plates.py'
tools/bench/run_matrix.sh real-hd hd 3 0 readchain:30 footagecomp:64 iobound:16 deepcomp:16
tools/bench/run_matrix.sh real-uhd uhd 3 0 iobound:16 rambound:192
python3 tools/bench/classify.py build/bench/results-real-hd.jsonl build/bench/results-real-uhd.jsonl
```

`BENCH_KEEP=1 tools/bench/run_matrix.sh ...` copies each configuration's written frames to
`build/bench/keep/<tag>/` before deleting them, e.g. to compare the two scheduler modes byte for
byte (the EXR `capDate` header differs between runs).

IO counters: around every timed phase `graph_bench.py` reads `/proc/self/io` and records the
deltas. The top-level `io_rchar`, `io_wchar` (bytes passed through read/write calls, page-cache hits
included), `io_read_bytes`, `io_write_bytes` (block IO) and `majflt` (major page faults) cover the
timed frames; `io_phases` holds the same for `warm`, `frames` and `range`. `plate_bytes` is the plate
file bytes the graph decodes per frame (the mean frame size of each Read's sequence, summed over
Read and DeepRead nodes), `output_bytes` and `output_frames` the size and count of the frames the
writer produced, measured before `run_matrix.sh` deletes them. `compare.py` prints `io_r`/`io_w`
(block IO MB of the timed frames) with their ratio when both files have them; they are never
flagged. Plates just written sit in the page cache, so block reads are usually 0 unless the cache is
dropped first (`sync; echo 3 > /proc/sys/vm/drop_caches` as root on the host).

`classify.py <results.jsonl>...` prints one line per record: the verdicts and the numbers behind
them. The thresholds are heuristics (see the script's docstring): RAM-bound when `rss_peak_mb` is
at least 80% of the cache budget (half of total RAM, or `BENCH_CACHE_MB`) or the timed frames took
major page faults; IO-bound when block IO or the plate plus output file bytes per frame reach half
of `BENCH_DISK_GBPS` (default 2); bandwidth-bound when the estimated bytes moved per frame (pixels
x 16 x (2 x nodes + merges)) reach half of `BENCH_STREAM_GBPS` (default 7); host-overhead-bound
when the frame takes under 1 ms per node at parallelism <= 1.3; CPU-bound when parallelism is at
least 70% of the cores with no other signal; otherwise under-occupied. Natron prints nothing when
its cache evicts, so there is no purge count.

`BENCH_DRY_RUN=1 BENCH_TOPO=<topo> BENCH_N=<n> python3 tools/bench/graph_bench.py` builds a graph
against stand-in objects on the host and prints its node counts, without Natron.

A whole-process eu-stack takes 0.15-0.3 s on the heavy scene (up to 1.5 s on a slow VM), so
`SAMPLE_INTERVAL_S` below that does not raise the rate. Most of that cost is fixed per eu-stack run,
not per thread: the main thread alone of a heavy-scene `Natron.bin` (with library symbols from
`SYMBOLS`) took a median 250-320 ms a sample, p90 305-330 ms, so the main thread is sampled at about
3-4 Hz and each further thread walked costs about as much again. 20 Hz would need a tracer that stays
attached between samples. `SAMPLE_TID_COMM=<regex of thread names>` makes
`sample_stacks.sh` walk only the main thread and the matching threads (`eu-stack -1`);
`heavy_scene_stack_window.py` prints the achieved sample period. `SAMPLE_TID_COMM='^$'` walks the main
thread alone and `SAMPLE_TID_COMM=.` every thread, each on its own; unset, one eu-stack takes the whole process.
The scene viewer's render thread is named `NatronSceneRndr`, and the main thread is always walked, so
main and render threads alone, which is the default unless `SAMPLE_TID_FRAME` is set: `SAMPLE_TID_COMM='^NatronSceneRndr$'`; `SAMPLE_TID_COMM=` (set, empty) takes the whole-process sample. (The main thread's comm is
`Natron.bin`, shared with the worker and TBB threads, so putting it in the regex would walk all of them.)
The alternative, for a build without the name, is `SAMPLE_TID_FRAME=<regex of a frame>`, which finds
threads by a frame of a whole-process sample taken every `SAMPLE_DISCOVER_S` (default 10):
`SAMPLE_TID_COMM='^$' SAMPLE_TID_FRAME='HdEngine::Execute'`. `heavy_scene_gpu_host.sh` samples
only while a scenario runs and puts `SYMBOLS` under `out/symbols`. `heavy_scene_fixture_check.py --rejudge
RESULTS OUT.jsonl` re-applies the fixture check to an existing results file, writing a copy.

eu-stack stops the process while it walks stacks, so samples in which no thread looks busy are
an artifact; take concurrency from `sample_states.sh` instead. perf is not installed in the
container and the container has no package network.

`BENCH_NAMED=1` (the default) gives every node an explicit name, which skips the default
unique-name search in `NodeCollection::checkNodeName`; set it to 0 to measure the default
`app.createNode()` path.

`BENCH_SETTINGS="name=value;name=value"` sets Natron settings for a run. `run_matrix.sh` and
`profile_run.sh` expand it into repeated `--setting name=value` arguments for NatronRenderer, and
`graph_bench.py` records the string as `settings` (empty when unset). `compare.py` only matches
records with the same `settings`, and records without the field count as empty.
To compare runs made under different settings, pass `--pair-settings BEFORE_SETTINGS AFTER_SETTINGS`:
rows of the first file whose `settings` equal the first value pair with rows of the second file whose
`settings` equal the second, and `default` selects rows with empty `settings`. For example
`compare.py --pair-settings default someKnob=1 before.jsonl after.jsonl`
prints the ratios of the second file's rows to the first's.


With `BENCH_RANGE` > 0 the record carries `range_frames`, `range_wall_s`, `range_cpu_s` and
`range_parallelism` (`range_cpu_s / range_wall_s`, null without a range). `compare.py` prints the
range per-frame wall time (`range_wall_s / range_frames`) and `range_parallelism` as extra columns
when both files have them.

`SAMPLER=states tools/bench/profile_run.sh <name> <count> <interval> VAR=...` writes the
running-thread histogram to `build/bench/states-<name>.txt`.

## Methodology

This host (Intel N100) drops its CPU clock after roughly 10-16 s of full load. Runs of different
length or thermal state are therefore not comparable: 3-frame HD rows run mostly at full clock,
while 20-frame runs throttle. Compare only runs of equal length that started from the same state.

- Cooldown: before each configuration `run_matrix.sh` and `profile_run.sh` wait until the 1-minute
  load average is below `BENCH_MAX_LOAD` (default 0.5, at most `BENCH_COOLDOWN_TIMEOUT` seconds,
  default 600), then sleep `BENCH_COOLDOWN` seconds (default 60).
- Clock log: while a configuration runs, `/sys/devices/system/cpu/cpu*/cpufreq/scaling_cur_freq`
  is sampled every 0.5 s into `build/bench/freq-<tag>-<topo>-<n>.txt` (`freq-<name>.txt` for
  `profile_run.sh`), one line of `epoch_seconds khz_cpu0 khz_cpu1 ...`. `run_matrix.sh` adds the
  mean and minimum over all CPUs to the result record as `cpu_khz_mean` and `cpu_khz_min`.
  `compare.py` prints `khz_mean` for both sides and prints a `note:` when they differ by more
  than 10%.
- OpenMP: `OMP_WAIT_POLICY`, `GOMP_SPINCOUNT`, `OMP_THREAD_LIMIT` and `OMP_DISPLAY_ENV` are
  forwarded into the container when set on the host, e.g.
  `OMP_WAIT_POLICY=passive tools/bench/run_matrix.sh ...`.
- `analyze_stacks.py` counts threads parked in `gomp_barrier_wait_end`,
  `gomp_team_barrier_wait_end` or `gomp_thread_start` as idle (or blocked when inside a render),
  not busy.
- The writer's compression is set to `none` and read back as `[bench] writer compression=<value>`
  in the log. Earlier records were written with an invalid option (`No Compression`) that was
  silently ignored, so all of them wrote ZIP-compressed half-float EXR.
- Render stats: `BENCH_RENDER_STATS=1` makes `graph_bench.py` save the project after the timed frames
  and render frame 2 once more with `NatronRenderer --render-stats -w` (`app.render` cannot enable
  stats), recording `tasks_run` and `max_concurrent_tasks` from the `-stats.txt` file. It is a separate
  cold render; Legacy reports 0.

## GPU region bench

`tools/bench/gpu_region_bench.sh <Natron.AppImage> [out-dir]` (default `build/bench/gpu-region`) runs each
case with `NATRON_GPU=off` and `NATRON_GPU=auto` with
`NATRON_RENDER_PROFILE`, interleaved, the order flipping each round (`BENCH_ROUNDS`, default 3). Nothing is
warmed up: pipeline compile, host import and pinning, pool warm-up and first-frame placement are part of
every number. Kinds (`BENCH_KINDS`, run in this order):

| kind | what runs |
| --- | --- |
| `a-cold` | one frame in a fresh process, with `XDG_CACHE_HOME` pointing at an empty temp dir (the pipeline disk cache lives in `$XDG_CACHE_HOME/Natron/gpu-pipelines`) |
| `a-warm` | the same, with the case's cache dir primed by an untimed run the first time it is needed |
| `bc` | one session on the primed cache: the frame (`first`), `BENCH_RERENDERS` (default 4) re-renders of it after a small knob change (`b`), then a jump to `BENCH_JUMP_FRAME` (`c`) |
| `playback` | `BENCH_PLAYBACK_FRAMES` (default 4) frames as one range in a fresh process; secondary |

Cases: each of `BENCH_NODES` (default `erode40 blur100 sk xf`; `xfmb blur25 iir25 iir100 erode6` also
exist) alone (`node`) and between two Grades (`gxg`) at every size in `BENCH_SIZES` (default `uhd 7680x4320
16384x16384 24576x24576`), then the comps in `BENCH_COMPS` (default the three in `comps/`) at
`BENCH_COMP_SIZES` (default `uhd 7680x4320`). The 8K comps add a project format in-process; the comps'
own coordinates (ramp points, box sizes) stay UHD-sized. The knob that changes between re-renders is the
node's own (Transform scale, Blur size, Erode size, ScreenKeyer screenGain), or the first Grade's
multiply if the node lacks it; for comps it is `fg_grade1`, `glow_thresh` or `plate_grade`.

- The AppImage runs under `env -u LD_LIBRARY_PATH` with `--appimage-extract-and-run`
  (`BENCH_APPIMAGE_ARGS`), because a host Qt on that path shadows the image's and the host has no FUSE.
  `BENCH_APP_ARGS` (default `-b`) goes before the script.
- Before every run the script reads `MemAvailable` and skips the case, logging the reason to
  `<out-dir>/skips.log`, when its estimate exceeds it: `BENCH_NEED_NODE` / `BENCH_NEED_GXG` (default 6 / 9)
  float RGBA frames, doubled for playback; `BENCH_COMP_NEED_GB` (default 4) per UHD comp, scaled by pixel
  count. Before each run it waits for CPUs under 5% busy and `Dirty` + `Writeback` under 256 MB after a `sync`.
- Each run writes into its own directory under `BENCH_RENDER_BASE` (default `<out-dir>/render`, absolute),
  created by the driver and removed after the run; `graph_bench.py` deletes each render's files and syncs
  outside the timed interval. Render times are taken in-process around the render call; point
  `BENCH_RENDER_BASE` at tmpfs to keep write-back off disk altogether.
- Per run: `<tag>.log`, `<tag>.prof.*`, `<tag>.marks.jsonl` (each render's label, frame and time),
  `results.jsonl` and `driver.jsonl` (process wall and exit status). The tag is
  `<case>-<size>-<gpu mode>-<kind>-r<round>`. A run whose log already holds its result is not repeated.
- `BENCH_DRY_RUN=1` prints the planned and skipped cases with the memory probe and renders nothing.

`graph_bench.py` runs one session itself with `BENCH_SESSION=a|bc|playback` (and `BENCH_TOPO=ntp
BENCH_COMP=<.ntpz>` for a comp); see its header for the variables.

`python3 -I tools/bench/gpu_region_summary.py [--skip-frames N] [--import-rate GBPS] <out-dir>/<tag>.prof...`
reads each run (a file, or a prefix: the profile appends a suffix) and prints its case, GPU mode and kind;
with a `.marks.jsonl` beside it, a per-render table (render time, Write task time, difference) and the
regions grouped by render label (`first`, `b`, `c`, ...). Per region (members joined by `+`) it prints the
mean per run of: plan, wall, kernel, exposed and hidden transfer, upload, download, record, acquire,
submit/wait, prepare wait, other, pipelined floor, imports and pool misses, fallbacks and retries; then per
member node its kernel time and share of the region's wall. With marks the first frame is kept, since it
carries the one-time costs; without them it is skipped as before. `--skip-frames` overrides either.

The pipelined floor is `max(0, T - K*(n-1)/n)` with T the exposed plus hidden transfer ms, K the kernel ms
and n the strips (1 when unstripped). `--import-rate` takes a measured GpuBench host-import rate in GB/s and
computes T as `(uploadBytes + downloadBytes) / rate` instead.

Which fields lie in `wallMs`: `kernelMs`, `transferExposedMs`, `recordMs`, `acquireMs` and
`submitWaitMs` are inside it; `planMs` and `prepareMs` are outside (a region costs
`planMs + prepareMs + wallMs`);
`transferHiddenMs` overlaps kernels, and `uploadMs`/`downloadMs` are transfer totals of which only the
exposed part is in the wall. `other` = `wallMs` minus the five inside parts. Pipelined regions
overlap recording and waiting with kernels, so `other` can go negative there. A node's kernel time is
its task record's `wallNs` (device timestamps). `pred xfer` is the record's `predictedTransferMs`, the
transfer time placement's transfer model predicts for the region's `uploadBytes` and `downloadBytes`, to
compare with `uploadMs + downloadMs`; it reads `n/a` when the model knows no bandwidth (`null`).
`--self-test` checks the breakdown, the floor and the labelling on `gpu-region-profile-sample.jsonl`.

## Disk tier probe bench

`cache_probe_bench.py` needs a built `Tests` and nothing else; it runs by hand, not in ctest.

```
python3 tools/bench/cache_probe_bench.py --tests build/release/Tests/Tests --dir <directory on the disk under test>
```

`docs/cache/tiered-cache.md` (Assumed costs) says what each number means and what it decides. Results are appended to
`build/bench/cache-probe.jsonl`; the exit code is non-zero when `miss_per_frame_ms` passes the 30 ms estimate.

## Utility raster bench

`utility_raster_bench.sh` runs a Natron AppImage on a Vulkan device with ray queries and the raster visibility
capability; it runs by hand, not in ctest. It renders frame 1 of a projected-card shot with motion blur (the
camera pans past a static projector while the card slides and turns) through a one-frame Write, in Ray and Raster
mode alternately, at 9 and 36 samples a pixel, and writes the median and p95 frame times, the Ray over Raster
ratios and each mode's measured blur to `<out-dir>/results.jsonl`. It exits 3 when Raster falls back to Ray, a
render fails, either mode's last image has no motion blur (plate edges and card silhouette both smeared wider than
W / 240 pixels), or the two modes' images are identical.

```
tools/bench/utility_raster_bench.sh <Natron.AppImage> [out-dir]
BENCH_SIDES=2 BENCH_REPS=1 BENCH_WARMUPS=0 BENCH_SIZE="480 270" tools/bench/utility_raster_bench.sh <Natron.AppImage> [out-dir]
BENCH_BLUR_CHECK="a.png b.png" python3 -I tools/bench/utility_raster_bench.py
```

The last line runs only the blur gate on existing PNGs. The gtest version of the bench, which times the executor
without the node graph: `NATRON_UTILITY_RASTER_BENCH=1 build/release/Tests/Tests --gtest_filter='NatronUtilityRasterPart2.Bench*'`.
On llvmpipe the numbers say nothing about hardware; run it on the GPU host.

Raster quality against pass count: the `BenchRasterPassesQualityAndCost` test draws four scenes (overlapping fast
quads, a spinning card, a deforming mesh, a static and a moving card carrying a projected plate) at 32 and 64 passes
and prints one JSON record each (`utility_raster_passes`) with the RMSE, mean error, and the error where surfaces
overlap and along edges against a frame drawn at 256 passes, with the passes, submissions, raster, compute and total
GPU time, the raster stage's CPU time and the profile stages. `NATRON_UTILITY_RASTER_BENCH_FULL=1` draws 1920x1080
against 1024 passes. It runs on lavapipe too, where only the errors mean anything:

```
BENCH_RASTER_PASSES=build/release/Tests/Tests python3 -I tools/bench/utility_raster_bench.py
BENCH_RASTER_PASSES_LOG=saved-test-output.txt python3 -I tools/bench/utility_raster_bench.py
```

## Utility volume bench

`utility_volume_bench.sh` renders one spot-lit scene (a camera, a backdrop card and a spot light) three ways through a
one-frame Write in Natron Utility: bare, with a USDFogBox, and with a USDVolume of `Tests/fixtures/volume-sphere.0001.vdb`.
Each is timed on the CPU and the GPU (`BENCH_DEVICES`), five renders after one warmup, in alternating order, with a new
Seed each so the node cache never answers. It prints the median and p95 frame time per shot and device and each volume
shot's cost against the bare shot, as seconds added and as a ratio, and writes `frame`, `summary` and `relative` records
to `<out-dir>/results.jsonl`; `NATRON_UTILITY_PROFILE` is set, so each frame's renderer total is recorded too. With
five reps the p95 is the slowest render. It exits 3 when a render fails.

```
tools/bench/utility_volume_bench.sh <Natron.AppImage> [out-dir]
tools/bench/utility_volume_bench.sh --compare <before.AppImage> <after.AppImage> [out-dir]
BENCH_DEVICES=CPU BENCH_REPS=2 tools/bench/utility_volume_bench.sh <Natron.AppImage> [out-dir]
BENCH_COMPARE="a.jsonl b.jsonl" python3 -I tools/bench/utility_volume_bench.py
```

`BENCH_VOLUME_ANISOTROPY` (unset by default, which authors nothing) sets the Anisotropy of the fog and smoke shots' volume
material, so the same shot can be benched with a Henyey-Greenstein phase: the Fog Box and the USDVolume expose no
anisotropy, so each volume gets a `USDVolumeMaterial` with that value through a `USDAssignMaterial` on its prim. That
material replaces the volume's own, so its Color and Emission are the USDVolumeMaterial defaults; compare a run with the
variable against another with it, not against one without. The value is logged and written as `anisotropy` on every
`frame`, `summary` and `relative` record (`none` when unset), and `--compare` prints and records each side's value.

`BENCH_VOLUME_ABSORPTION="r g b"` (unset by default) binds the same `USDVolumeMaterial` through the same
`USDAssignMaterial` route with that Absorption Color, each channel 0 to 1, so the march takes per-channel extinction and
transmittance; it combines with `BENCH_VOLUME_ANISOTROPY`. Its value is logged and written as `absorption` on every
record (`none` when unset), and `--compare` prints and records each side's value. The spot light is aimed at the smoke
and bright enough to light it, so the shots show the scattering these two controls change.

`BENCH_VOLUME_EMISSION_RAMP=1` (unset by default) binds the same `USDVolumeMaterial` through the same
`USDAssignMaterial` route in its Ramp emission mode with an Emission Strength of 1, so the march maps each volume's
density through the 16-stop emission ramp; it combines with the two above. Its value is logged and written as
`emission_ramp` on every record (`none` when unset), and `--compare` prints and records each side's value.

`--compare` runs the two AppImages alternately over `BENCH_ROUNDS` rounds (default 2), splitting the reps between them so
clock drift lands on both, after one discarded launch of each AppImage (`BENCH_WARM_LAUNCH=0` skips it) so the first side
does not pay for mounting and paging in its image, and with the shot order flipped between launches so one shot is not
always the one that follows the Fog Box. It then prints each shot's median and p95 on either side, the ratio and a verdict: a change
within the largest of `BENCH_NOISE` (5%), `BENCH_NOISE_S` (0.1 s, as a fraction of the shorter median) and a
rough 95% band on the difference of the medians is "within noise". The band is twice the two sides' median standard errors
combined (1.4826 x MAD x 1.2533 / sqrt(reps) each), so a single slow rep does not widen it. Verdicts compare medians only. The same
AppImage given twice should report nothing beyond noise. A full default run is 30 renders per AppImage at 640x360; on the
N100 cut `BENCH_REPS` or `BENCH_SIZE` first if it nears 30 minutes. The last line compares two saved results files without
Natron; `BENCH_DRY_RUN=1` writes the stage and lists the renders.

## Page-fault bench

`page_fault_bench.c` faults a fresh anonymous buffer and reports what the kernel did, with no Natron
involved. Build and run on the host; it is plain C.

```
gcc -O2 -pthread -o page_fault_bench tools/bench/page_fault_bench.c
page_fault_bench [-s GiB] [-a mmap|aligned|mmap2m] [-t write|rw|populate] [-n THREADS] [-l LOAD_THREADS] [-j]
```

- `-a`: `mmap` is a plain small-page mapping; `aligned` is `aligned_alloc(2 MiB)` plus `MADV_HUGEPAGE`, as
  `HostImageMemory::rawAlloc` does for large buffers; `mmap2m` is an `mmap` aligned to 2 MiB plus
  `MADV_HUGEPAGE`.
- `-t`: `write` stores one byte per 4 KiB; `rw` does `p[off] = p[off]` per 4 KiB, as `GpuImportPreparer::touch`
  does; `populate` uses `MADV_POPULATE_WRITE` (kernel 5.14+, else it exits with a message).
- `-n` threads (default: all online CPUs) each fault a contiguous slice of whole 2 MiB pages. `-l` starts that
  many threads streaming `memcpy` over their own 256 MiB buffers to compete for memory bandwidth.
- One line per run: fault GB/s, minor faults (`getrusage`), `AnonHugePages` of the buffer's VMA, the
  `thp_fault_alloc`, `thp_fault_fallback` and `thp_split_pmd` deltas, the time to free the buffer, and the
  THP `enabled`, `defrag` and `use_zero_page` settings. `-j` prints the same fields as one JSON object.
- It refuses a buffer (plus load buffers) above half of `MemAvailable`. The vmstat deltas are system-wide, so
  run it on an otherwise quiet host.

## Raw GPU bench

`raw_gpu_bench.sh` times the first frame of the raw Develop chain (Read, RawPrepare, RawHotPixels,
RawDenoise, RawTemperature, RawHighlights in Clip mode, RawDemosaic, RawInputColor, Write to EXR) with
`NATRON_GPU=off` and `auto`, one fresh process per render, no warm-up and an empty `XDG_CACHE_HOME`.

```
tools/bench/raw_gpu_bench.sh --app <Natron.AppImage> [--rounds 3] [--out DIR] [--big FILE] [--dry-run]
```

- Cases: the RAF with Markesteijn 1-pass and 3-pass, the CR2 with AMaZE, plus `--big FILE` (or a raw of
  60 MB or more found in `build/assets` or `Tests/fixtures`). Off and auto alternate per case, the order
  flipping each round.
- `DIR/results.jsonl` has one line per render: case, mode, round, first-frame ms, GPU region count (from the
  `NATRON_RENDER_PROFILE` records, so region membership can be checked in `DIR/<tag>.prof*`), exit status,
  boot id and `MemAvailable`. `DIR/table.txt` has the median first-frame ms off and auto and the speed-up.
- A case is skipped, with a line in `DIR/skips.log`, when `MemAvailable` is below the raw file size times
  `BENCH_NEED_FACTOR` (default 40, at least 4 GiB). `--dry-run` lists the cases and the memory probe.

## Scene edit-to-frame latency

`scene_edit_bench.py` times how long an edit takes to reach the scene viewer: from setting a knob
to the first finished frame drawn after the viewer synced the edit. It runs inside Natron under
Xvfb through the GUI test runner, configured by environment variables (see the script's
docstring), and appends one JSON line per run to `$NATRON_GUI_TEST_OUT/scene_edit_bench.jsonl`.

```
# Once: a 1M-prim file (the natron-dev image's python3 has pxr).
docker exec natron-dev python3 tools/bench/scene_edit_bench.py make-file build/bench/prims1m.usdc --prims 1000000

# A 30-node chain, editing the head (needs a scene op such as USDEditTransform; without one it chains
# Dots and edits USDRead's frame offset).
docker exec -e BENCH_SCENE=chain -e BENCH_N=30 -e BENCH_LABEL=after natron-dev \
    Tests/gui/run-gui-test.sh tools/bench/scene_edit_bench.py build/release/App/Natron

# The 1M-prim file, editing USDRead's frame offset.
docker exec -e GUI_TEST_TIMEOUT=1800 -e BENCH_SCENE=file -e BENCH_FILE=build/bench/prims1m.usdc -e BENCH_LABEL=after natron-dev \
    Tests/gui/run-gui-test.sh tools/bench/scene_edit_bench.py build/release/App/Natron
```

Run each configuration with a build from before the long-lived scene (`BENCH_LABEL=before`) and
one from after, one at a time in the container. Builds from before lack the
`natronSceneSyncedAtMs` and `natronSceneLastPaintMs` properties, so their latencies are rounded to
the 50 ms poll and marked `"approximate": true`; their open times are exact. Compare
`edit_ms_median` against `open_ms`: an upstream edit on the 1M-prim file should cost far less than
opening it. `engines_after` should equal `engines_before` (1) after the phase. The record keeps
nothing about the machine: note the host with the numbers.

The USDRender half of the gate (edit to rendered frame on a USDRender node) needs USDRender's
per-node long-lived stage and is not covered here yet.

## Edit latency

`edit_latency.sh <Natron.AppImage> [out-dir]` (default `build/bench/edit-latency`) runs
`edit_latency_bench.py` in the GUI through `Tests/gui/run-gui-test.sh`, once per configuration:
edited node (`grade` or `hsv`), viewer zoom (`fit` or `100`), edited node's panel (`closed` or `open`),
`NATRON_GPU` (`off` or `auto`) and the auto-proxy preference (`off` or `on`). Each run builds the Canon
fixture -> RawPrepare -> RawTemperature -> RawHighlights -> RawDemosaic -> RawInputColor -> edited node
-> Viewer, makes a few untimed edits, then changes one knob of the edited node `BENCH_EDITS` times
(default 20). It needs the render profile, so it sets `NATRON_RENDER_PROFILE`.

`<out-dir>/edit_latency.jsonl` gets one line per edit: `latency_ms` (knob set to the profile file
being written with the first completed viewer frame; the file's modification time, so a few
milliseconds of granularity), `detect_ms` (the same as seen by a 50 ms poll, an upper bound), the root
node and mip level, `upstream_executed` and `nodes` (per node: device, cache state, executed, GPU
region, wall time), `hashes_before` and `hashes` (each node's content hash across the edit) and `loadavg`.
A summary table prints at the end, then the attribution table from
`python3 -I tools/bench/edit_latency_bench.py --classify <out-dir>`, which reads the JSON lines and each
configuration's render profile, gives every upstream execution a cause and exits 1 if any stays
unclassified (causes and code paths: `docs/perf/interactive-edit-attribution.md`). Use a fresh out-dir per
run: the JSON lines append, and the classifier expects one render profile per configuration. Edits are set
programmatically, so the draft switch auto-proxy makes at the start of a pointer drag is not exercised.

Further dimensions, each a space-separated list: `BENCH_SCENARIOS` (`chain`, the default, or `offbranch`, see
Admission policy bench), `BENCH_RAMS` (the `maxRAMPercent` preference; `default` leaves it alone),
`BENCH_POLICIES` (`NATRON_CACHE_ADMISSION`; `default` leaves it unset) and `BENCH_REPS` (repetitions of the
whole matrix). Runs land in `<out-dir>/<scenario>-<case>-<zoom>-panel-<panel>-gpu-<gpu>-proxy-<proxy>-ram-<ram>-adm-<policy>-rep-<rep>/`.
Every line also carries `scenario`, `policy`, `ram_percent`, `rep`, `vm_hwm_mb` and `vm_rss_mb` (`/proc/self/status`),
`io_write_bytes` (`write_bytes` of `/proc/self/io` since just before the first render) and `io_write_bytes_edit`
(across this edit), and `tier_bytes`, `tier_files` and `tier_fs` (allocated bytes, file count and filesystem
type of the disk tier's directory), all read once the edit has settled.

```
tools/bench/edit_latency.sh build/appimages/Natron.AppImage build/bench/edit-latency
BENCH_CASES=grade BENCH_ZOOMS=fit BENCH_PANELS=closed BENCH_GPUS=off BENCH_AUTOPROXYS=off BENCH_EDITS=5 \
    tools/bench/edit_latency.sh build/appimages/Natron.AppImage build/bench/edit-latency-smoke
```

Under Xvfb the GPU is unused, so `NATRON_GPU=auto` only means something against a real display:
set `GUI_TEST_HOST_DISPLAY=:0` (and `XAUTHORITY`) to run on the host's display. `BENCH_GPUS=force` also
accepts lavapipe, a CPU Vulkan device; its region counts are usable and its timings are not.

### Baseline and comparison

`tools/bench/baselines/edit-latency.jsonl` is the `edit_latency.jsonl` of a full 32-configuration run with
`BENCH_EDITS=10`, taken on a host with a Radeon RX 7900 XTX. To compare a fresh run, which needs the same
hardware to mean anything:

```
python3 -I tools/bench/compare.py tools/bench/baselines/edit-latency.jsonl build/bench/edit-latency/edit_latency.jsonl
```

`compare.py` detects edit-latency files by their `upstream_executed` field. Per (case, zoom, panel, gpu,
autoproxy) it prints median and p95 `latency_ms` and median `upstream_executed`, each as before->after with the
delta, and the timed-out edits as before->after of the edits recorded. Timed-out edits are left out of the
statistics. `--threshold` (default 1.5) flags a median, p95 or upstream ratio beyond it, and a configuration
that has more timeouts after than before, no completed edit after, or is missing from the new file; any flag
makes the exit status 1.

## Admission policy bench

```
tools/bench/admission_bench.sh build/appimages/Natron.AppImage build/bench/admission
```

runs `edit_latency.sh` over 3 repetitions x scenarios `chain` and `offbranch` x cases `grade` and `hsv` x
`maxRAMPercent` as shipped and at 1 x policies `all` and `priorityFloor`, 48 runs with the policy loop
innermost, at fit zoom, panel closed, `NATRON_GPU=off`, auto-proxy off and 10 recorded edits. Every list can
be overridden through its `BENCH_*` variable. The out-dir must be new. It extracts the AppImage under
`<out-dir>/tmp`, so the throwaway HOME and its disk tier sit on the out-dir's disk instead of a `/tmp` that
may be tmpfs, and every run starts with an empty tier. `<out-dir>/host.txt` records the machine and the matrix,
`<out-dir>/edit_latency.jsonl` gets one line per edit, and the end of the run prints a table per configuration,
repetitions pooled: median and p95 latency, median upstream executions, off-branch executions and latency, and the
median over runs of peak RSS, bytes written and tier size, followed by the attribution table.

The `chain` scenario cannot separate the policies: every node of it is on the active viewer's branch, which
admits under both (`docs/cache/tiered-cache.md`, Admission). `offbranch` adds RawInputColor -> 8
(`BENCH_OFFBRANCH_NODES`) Grades, each with an animated multiply, -> Merge A, with the edited node on Merge B,
viewed by a second Viewer in a pane of its own. A middle-button press in Viewer1 makes it the active viewer, so
only the chain and the edited node carry the branch signal. Every edit renders both viewers. The off-branch
Grades keep their hashes, and being animated they have no static-output reason, so under `priorityFloor` a Grade
whose remembered cost stays under `admissionCostMs` (16 ms) is not stored and runs again on every edit, while `all`
stores it. Its line holds an `offbranch` object for the second viewer's frame: `latency_ms`, `upstream_executed`,
`offbranch_executed` (of the K Grades) and per-node `nodes` with their wall times, which show which side of 16 ms
each Grade fell. At `maxRAMPercent` 1 the cache is under pressure, which is where demotions write to the
disk tier. A `tier_bytes` of 0 there means 1% of the host's RAM still held everything; the preference has no
step below 1, so add load instead, for example `BENCH_OFFBRANCH_NODES=32`.

`io_write_bytes` counts every write of the Natron process, the render profile included; `tier_bytes` is the
disk tier alone. Neither `cache_probe_bench.py` nor `cache_hash_pair.sh` is part of this matrix: the first
measures probe and miss cost of a full tier from a build tree's `Tests` and does not depend on the policy, and the
second checks that an AppImage's `Natron` and `NatronRenderer` share tier files. Run `cache_hash_pair.sh` once on
the AppImage under test if the numbers are meant to cover a renderer reusing the GUI's tier.

## Bezier keying cost

`bezier_keying_bench.py` builds finished feathered Beziers in a Roto node and keys every control
and feather point at frames 1..K through the Python roto API, auto-keying on. It prints the keying
wall time per K, the median cost of one point edit at the largest K and the least-squares slope of
log(time) against log(K). A slope near 2 means each edit costs time proportional to the shape's
keyframe count; near 1 means a constant cost per edit. Presets are environment variables, since
NatronRenderer passes no arguments to the script (see the docstring).

```
# 1 shape x 24 points x 50, 100 and 200 keys.
tools/ci/local/devshell.sh bash -lc "cd $PWD && BENCH_LABEL=before BENCH_OUT=build/bench/bezier-keying.jsonl \
    build/release/Renderer/NatronRenderer -b tools/bench/bezier_keying_bench.py"

# Heavy: 30 shapes x 24 points x 200 keys.
tools/ci/local/devshell.sh bash -lc "cd $PWD && BENCH_BEZIER_HEAVY=1 BENCH_LABEL=before BENCH_OUT=build/bench/bezier-keying.jsonl \
    build/release/Renderer/NatronRenderer -b tools/bench/bezier_keying_bench.py"
```

Run both with a build from before the incremental GUI copy (`BENCH_LABEL=before`) and one from
after (`BENCH_LABEL=after`). The record keeps nothing about the machine: note the host with the
numbers. `Tests/BezierEditScaling_Test.cpp` prints the same single-shape figures from the engine
directly, without the Python binding's overhead, and fails a release build when keying stops
scaling linearly with the keyframe count.

## Roto render throughput

`roto_render_bench.py` times one Roto scenario per NatronRenderer run: Read (a looping checkerboard
plate) -> Grade -> Roto or RotoPaint -> Write. Shape scenarios build N closed 24-point Beziers
through the Python roto API, still or keyed on every frame, with a feather of 0 or more pixels.
Stroke scenarios load a RotoPaint project of solid brush strokes. Frames 1..`BENCH_FRAMES` render one
at a time, then the last frame renders again unchanged, after one item's colour changes and after
the Grade's multiply changes. Each run appends one JSON line: `frame_cold_s` (frame 1),
`frame_wall_med_s` and `frame_p95_s` (frames 2 on), `rerender_s`, `edit_color_s`, `edit_grade_s`,
`build_s` and `rss_before_mb`, keyed by `topo` (`roto_<node>_<shapes|strokes>_<still|keyed>_f<feather>`),
`n`, `res` and `settings`, so `compare.py` diffs two result files and prints the roto fields too.

`roto_render_bench.sh` runs the matrix against an AppImage (`--appimage-extract-and-run`, no
`LD_LIBRARY_PATH`, `xvfb-run` when there is no display). It writes the plates first, then runs
every node x count x feather x motion x resolution, then the stroke projects it finds. Every run has
`NATRON_CACHE_DISK_TIER=off`: the disk tier persists across processes (at the `diskTierLocation`
setting, which `NATRON_DISK_CACHE_PATH` does not move), so a scenario would otherwise reuse the
outputs of an identical scene run before it.

| Variable | Default | Meaning |
|---|---|---|
| `BENCH_ROTO_NODES` | `roto rotopaint` | node kinds of the shape scenarios |
| `BENCH_ROTO_COUNTS` | `1 30 100 300` | shape counts |
| `BENCH_ROTO_FEATHERS` | `0 20` | feather distances in pixels |
| `BENCH_ROTO_MOTIONS` | `still keyed` | still shapes, or a keyframe on every frame |
| `BENCH_ROTO_RES` | `2k uhd` | 2K_DCP (2048x1080) and UHD_4K (3840x2160) |
| `BENCH_ROTO_STROKES` | `50 300` | stroke projects to render; empty for none |
| `BENCH_FRAMES` | `12` | frames per scenario |
| `BENCH_THREADS` | unset | `--setting renderThreads=N`, recorded as `settings` |
| `BENCH_LABEL` | empty | free text in every record |
| `BENCH_ROTO_PROFILE` | `0` | `1` writes `NATRON_ROTO_RENDER_PROFILE` per scenario to `<out>/profile/` |
| `BENCH_PLATES_DIR`, `BENCH_ROTO_STROKES_DIR` | `build/bench/fixtures` | plates and stroke projects |

The single-run variables (`BENCH_ROTO_NODE`, `BENCH_ROTO_SOURCE`, `BENCH_N`, `BENCH_RES`,
`BENCH_ROTO_FEATHER`, `BENCH_ROTO_MOTION`, `BENCH_ROTO_PLATES_ONLY`, ...) are in the script's header.

```
# The stroke projects, once per machine: 50 and 300 strokes at 2K and UHD.
GUI_TEST_TIMEOUT=3600 Tests/gui/run-gui-test.sh tools/bench/gui/make_roto_strokes.py build/release/Natron.AppImage

tools/bench/roto_render_bench.sh main.AppImage build/bench/roto-render/main
tools/bench/roto_render_bench.sh branch.AppImage build/bench/roto-render/branch
tools/bench/compare.py build/bench/roto-render/main/results.jsonl build/bench/roto-render/branch/results.jsonl
```

`make_roto_strokes.py` paints the strokes through synthetic pen events on the viewer, as
`gui/roto_bench.py` does, since the Python API cannot create strokes. It sets every stroke's life
time to All and saves `roto_strokes_<count>_<2k|uhd>.ntp`, which holds no images; an existing project
is kept, so every machine renders the same strokes once it has them.

### Per-stage profile

With `NATRON_ROTO_RENDER_PROFILE=<path>` set, Natron and NatronRenderer append one JSON line per
mask render and per RotoPaint render to the file. A mask line has `kind` `mask`, the node and item
script names, `type` (`bezier` or `stroke`), `time`, `mipmap`, `hit` (cache hit), `pixels`,
`total_ms`, `other_ms` and `<stage>_ms` / `<stage>_calls` for `cache_lookup`, `allocate`, `polygon`,
`feather_setup`, `fill`, `feather` and `conversion`. A `rotopaint` line has the node, `time`,
`mipmap`, `items`, `pixels` (the RoI area) and the stages `setup` (curves by render order, the
tree nodes and the bottom merge) and `tree` (the merge tree render). Stage times are exclusive: a
stage nested in another counts only in the inner one, and `other_ms` is the rest of the total. The
masks a RotoPaint render draws on its own thread also count in its `tree_ms`. Unset, the timers cost
one branch each.

## Packed-copy orbit

`geo_instancing_bench.py` times the geometry viewer on packed copies. Preset `million_copy_orbit`
(the default, chosen with `BENCH_PRESET`) builds GeoPrimitive (`type` grid, `gridRows` 25,
`gridColumns` 40: 1,000 quads, `gridSize` 0.05) as the Source of a GeoCopyToPoints with
`packAndInstance` on, whose Target is a GeoScatter (`generateBy` count, `count` 1,000,000) over a
second GeoPrimitive grid of `gridSize` 10 x 10, and connects Viewer1 to it. It reports
`cook_to_first_frame_ms` (from connecting the viewer to the first frame presented with the scene in
it, so the cook and the scene sync are included), then orbits like `budget_orbit` (Alt-drag with the
interaction stand-in Off) for `BENCH_ORBIT_REPS` segments (default 3) of `BENCH_ORBIT_S` seconds
(default 4), and reports `orbit_fps` per segment and their median. The median is judged against 30 fps
only on a real GPU; elsewhere the verdict is `not_valid`. A run takes a few minutes, far inside the
bench runtime budget. Preset `copy_orbit_10k` (or `BENCH_COPIES`) is a cheap check that the bench runs.

The driver issues an Alt-drag move whenever the viewer has presented a frame since the last move (with a
100 ms fallback), rather than on a fixed timer, so it never paces the result. `orbit_fps` (also
`presentedFps`) is the presented-frame count over each segment's wall time; `driveRate` is the mouse moves
issued per second. Preset `trivial_cube_orbit` (one 0.5 cube, no copies) must report well above 30 fps on
a GPU; if it does not, the driver or the viewer's frame path is the cap rather than the copies.

On the GPU host, from the repository root, with the display and AppImage of a heavy scene run:

```
GUI_TEST_HOST_DISPLAY="$DISPLAY" BENCH_GPU=1 GUI_TEST_TIMEOUT=1800 \
  NATRON_GUI_TEST_OUT=build/bench-gpu/out/copy-orbit-after BENCH_LABEL=after \
  Tests/gui/run-gui-test.sh tools/bench/geo_instancing_bench.py <Natron.AppImage>
```

On a cloud GPU, run the same command through the cloud-gpu skill's VM (a real Xorg on its NVIDIA
GPU), with the AppImage staged there. The result is the `RESULT` line in `results.txt` and one JSON
line in `<preset>.json`, both under `NATRON_GUI_TEST_OUT`.

A before and after comparison runs in one sitting on one host: run the command for the AppImage
without the change and again for the one with it, one after the other, each with its own
`NATRON_GUI_TEST_OUT` and `BENCH_LABEL`, so the two share a GPU and driver state.

## Heavy scene fixtures

`heavy_scene_make.py` generates the two scenes the scene-viewer budgets run against, under
`build/bench`: a payload city (about 300 blocks of buildings, `/World/BlockN/BM`, one `.usdc` payload
per building, about 1M prims once loaded and a few thousand before, `extentsHint` authored on nine
in ten buildings) and a 1M-prim flat file. It needs the pxr module, so run it in the natron-dev
container. The fixtures are never committed; only the generator is.

```
docker exec natron-dev bash -lc "cd $PWD && python3 tools/bench/heavy_scene_make.py"
```

`heavy_scene_gpu_host.sh fixtures` makes them on a host without pxr, through the dev image, under
`build/bench-gpu`.

Any other scene runs with `BENCH_FIXTURE=scene` and `BENCH_FILE`. `heavy_scene_rows.py` picks the rows
the actions use from its composed stage, in a process of its own under the AppImage's `natron-python`,
and the bench caches them under `BENCH_ROWS_DIR`. An action with no row to act on gets a `skipped`
record.

## Heavy scene budgets

`heavy_scene_bench.py` runs one action per scenario against a heavy scene inside Natron and prints
one JSON line per scenario: the longest main-thread gap (10 ms heartbeat), the layers the action
loaded, and the action's own numbers, each marked `pass`, `fail`, `not_valid` or `not_applicable`
against the scene-graph budgets. Frame rate and time to first frame need a real GPU: without
`BENCH_GPU=1`, or on a software renderer, they are measured but marked `not_valid`. Stall and
unrequested-payload checks are valid under llvmpipe. The scenarios are the harness's `ACTIONS` table
(`open`, `edit`, `orbit`, `load`, `twirl`, `node_switch`, `workflow`, and the draw state scenarios below); `BENCH_SCENARIOS` picks
and orders them.

The heartbeat is Natron's own when it runs with `NATRON_MAIN_HEARTBEAT=1`, which
`heavy_scene_gpu_host.sh` sets: a 10 ms timer in C++ that the Python lock cannot delay, read through the
`natronMainHeartbeat` child of the application (`natronMainGapMaxMs`, `natronMainGapMaxAt`,
`natronMainGapsOver100`; setting `natronMainGapReset` or `natronMainGapSample` to a new value clears or
samples it). Without that variable the bench falls back to a Python timer, and `native_heartbeat` in
each record says which one measured it.

Every record also carries `stall_at`, the epoch seconds the longest gap began at, to find it in stack
samples; `stalls_over_budget`, each gap over 100 ms in the windows the scenario judged, as
`[ms, epoch seconds it began]`; `load_edit_times`, the epoch seconds `natronSceneLoadEdits` moved at during the scenario, as
seen by the heartbeat; and `main_wait_ms` and `main_wait_max_ms`, how much the viewer's
`natronSceneMainWaitMs` and `natronSceneMainWaitMaxMs` rose over the scenario (the main thread's
blocking waits on the render thread and on the stage's lock; the second is a running maximum, so it
rises only when the scenario's longest wait beats every earlier one), null when the viewer does not
publish them.

`open` reports `first_frame_ms`, from setting the file to the first frame finished after the scene
reached the viewer, and `open_substeps_ms`: `initial_draw`, `filename` and `connect` (the knob sets and
the viewer connection) and `to_first_frame` (from the connection to that frame).

Loads count as over when nothing is pending or composing, every posted draw change is presented, no
reveal runs, and the loaded layer count, load edits, prims added and posted changes have held still for
`BENCH_SETTLE_S` (2 s). `load_all`, `reveal_load_all`, the scenarios that start from a settled scene and
the workflow's Geometry (Load Payloads) block and reopen wait for that, bounded by the scenario limit, and keep the
counts before and after and the wait in a `*_settle` field; the time judged ends where the still window
began.

`reveal_cancel_paced` sets a small fixed reveal batch (an eighth of the scene's prims, so the row needs at
least four batches) through `setDrawRevealBatch` and fixes the fill's admission batch to a sixteenth of the
scene's prims through `setDrawFillBatch` (the reveal batch does not bound admission), so the fill needs at
least 16 passes; the paced defaults are restored after it, and the fill batch is the overshoot bound. If
the fill had already finished when the cancel landed, the scenario is `not_applicable` with that reason; when
the cancel lands mid-fill, the check that the fill stops within bound is unchanged.

With `NATRON_DRAW_STATE_TIMING=1`, `reveal_wide`, `reveal_load_all`, `reveal_cancel_paced` and the
workflow's block add `<name>_draw_steps`: every frame the viewer presented during the reveal, as
percentiles (p50, p90, p99, max, mean) of each part of its critical path and the 20 worst by
`picture_ms`.

`load`, after `open`, asks the viewer to load `BENCH_LOAD_PATHS` (one building by default;
`/World/BlockN` with `BENCH_LOAD_DESCENDANTS=1` is a larger load, and the paths can name several)
while moving the mouse in a tumble until the result is on screen. It reports `load_ms`,
`load_mouse_moves`, `load_move_gap_ms` (the longest wait between two moves), `load_hold_ms` (how long
the last batch held the viewer lock), `load_edits` and `load_failures`; the stall budget covers the
whole load, and the requested payload files do not count as unrequested.

`twirl`, after `open`, docks the Scene Graph panel beside the viewer and opens an unloaded payload row
in its tree (`BENCH_TWIRL_PATH`; `/World/Block0/B1` on the city), tumbling the view until the row is
loaded and the result is on screen. The stall budget covers the time from the twirl on, not the
docking. It reports `twirl_ms` (which includes the wait for the twirled row's children, `twirl_below_rows_wait_ms`), `twirl_rows`, `twirl_rows_wait_ms` (the wait for the model's worker to read down to the row, before the timed span), `twirl_mouse_moves`, `twirl_move_gap_ms` and the same
`load_hold_ms`, `load_edits` and `load_failures`.

`node_switch`, after `open` (on the flat file for the design's budget), docks the Scene Graph panel,
sets it to follow the node selection and selects `BENCH_SWITCH_NODES` (default 4) USDEditTransforms
off USDRead in turn, each read into a stage of the panel's own, then the first again, whose stage the
panel keeps. The stall budget covers the switching, not the docking or the node creation. It reports
`switch_ms` per switch (each includes the selection's 150 ms settle), `switch_max_ms`,
`cached_switch_ms` and `cached_switch_composes`, which is 0 when the kept stage is reused.

The draw state scenarios drive the viewer's `setDrawState`, `clearDrawState` and `setDrawRevealBatch`
and act on rows `heavy_scene_rows.py` picks, or the fixture's own (`BENCH_ROOT`, `BENCH_BRANCH`,
`BENCH_SIBLING_ROW`, `BENCH_WIDE_ROW`, `BENCH_REVEAL_BRANCH` override them). Each carries `filter_bound`, judged: a viewer
whose engine lost the filter fails rather than reporting a cheap nothing.

| Scenario | What it does | Reports |
| --- | --- | --- |
| `populate_full`, `populate_pruned` | Open the file, in place of `open`; pruned sets `bbox` on the root first | `first_frame_ms`, `prims_added_upstream`, `prims_added_ms`, `hidden_sent` |
| `load_all` | Loads the root with descendants; `BENCH_LOAD_ALL=1` picks rows from the loaded scene | `load_ms`, `prims_added_upstream`, `load_hold_ms` |
| `prune_restore` | `bbox` then clear on the branch | `prune_*` and `restore_*`: `apply_ms`, `frame_ms`, `total_ms`; hidden and shown notices |
| `sibling_state` | The same on one row among many, twice | `sibling_*`; `sibling_resynced_paths` budget 0 |
| `reveal` | Row `bbox`, then `full` at `BENCH_REVEAL_BATCH` prims per frame, up to `BENCH_REVEAL_MAX_S` (default 500 µs per scene prim, 120 s at least, half the scenario's limit at most) | `reveal_prims`, `reveal_frames`, `reveal_fps`, `reveal_worst_frame_ms`, `reveal_complete` |
| `reveal_cancel` | Starts a reveal at 50 prims per frame, then `bbox` after three frames' worth | `cancel_total_ms`, `cancel_was_active`, `cancel_stopped` |
| `noedit` | Sets, clears, reveals and cancels on the branch | `stage_edits`, budget 0, counting stage change notices and edit counts |
| `sibling_shot` | Screen grabs around one change on the sibling row, the branch and the root as control | `*_shot_changed_*`, `*_shot_frame_coverage`, `shot_reading`; `control_changed_pixels` at least 1 |
| `orbit10k`, `boxes_shot` | orbit10k: `children` on every prim above the depth whose geometry-holding prims number nearest `BENCH_BOXES`, so each prim at that depth is one box, then, once that is on screen, an orbit; boxes_shot: `bbox` on the root and a grab | `orbit_fps`, `boxes_drawn`, `box_depth`, `boxes_presented_ms`, `stand_in_mode` (orbit10k forces Off and restores the previous mode), `paint_count` (orbit10k); skipped until the viewer publishes `natronSceneDrawBoxes` |
| `draw_budget` | once the loads settled, an unjudged warm-up `bbox` and clear on the sibling row; then `bbox` then clear on the sibling row and on the widest row, `BENCH_BUDGET_REPEATS` times (default 2), then once more each with a trace | `draw_changes`, one entry per change; `sibling_picture_ms_max`, `wide_picture_ms_max`; `traced_stall_ms`; `warmup_change_ms` and `warmup_restore_ms` |
| `budget_orbit` | the polygon budget at its defaults: an orbit of `BENCH_BUDGET_ORBIT_S` (default 2) seconds, a stop, a wait for the stop's budget to reach the screen, `BENCH_BUDGET_STOPS` times (default 10); the interaction stand-in is Off during it and restored; not applicable when the viewer publishes no `natronSceneBudget` or the Viewer's budget is off | `budget_stops` (per stop: `applied_ms`, `stall_ms`, `worst_frame_ms`, `frames`, `counted`, `drawn`, `demoted`, `culled`, `masked`, `faced_meshes`), `budget_orbit_fps`, `budget_stop_stall_ms`, `budget_stop_worst_frame_ms`; budgets `budget_orbit_fps` at least 30 (GPU only), `budget_stop_stall_ms` and `budget_stop_worst_frame_ms` at most 100, `budget_stops_applied` equal to the stops; judged on Island as well as the city |

`frame_ms` is `total_ms` less `apply_ms`: from the call to the image that shows the change, without the
render thread's time sending notices. `total_ms` is polled every 50 ms, so it bounds the time rather
than measuring it. Frame figures are valid only on a real GPU, like the rest.

The 100 ms budget covers both the main-thread stall and the time from a change to the image that
shows it. `time_to_picture_ms` is judged on the worst untraced change of `prune_restore`,
`sibling_state` and `draw_budget` (and per row of `draw_budget`, as `time_to_picture_<row>_ms`); it is
valid only with `NATRON_DRAW_STATE_TIMING=1` on a real GPU. With that variable set the viewer keeps a
record per frame that takes in a change, from the slot call to the paint that presents it, and
publishes the last 256 as `natronSceneDrawTimings`; without it the viewer does none of this. Each
change's timings then gain the parts of `picture_ms`, each starting where the one before ends:

| Field | From, to |
| --- | --- |
| `queue_ms` | the slot call, the render thread's apply |
| `apply_ms` | the filter's notices to the render index (its Hydra prim inserts and removals included) |
| `wait_frame_ms` | the apply, the start of the frame's render calls |
| `render_ms` | the engine's render calls: Hydra sync, draw item regather, batch rebuild, GL submission |
| `gpu_tail_ms` | the GPU finishing after the last call; the render thread waits for it only in this mode |
| `handoff_ms` | the frame's arrival on the main thread |
| `present_ms` | the paint that shows it |

with `render_passes`, `rendered_on_paint` (the frame was rendered by the paint itself, so there is no
GPU tail or handoff), `coalesced_changes` (changes taken in by the same frame), `hidden_sent` and
`shown_sent`. A traced change runs `TraceCollector` and `HdPerfLog` from its apply to the end of its
frame and adds `stages_ms` and `stage_counts` (render-thread wall time and calls per scope:
`sync` for `HdRenderIndex::SyncAll`, `regather` for `HdSt_RenderPass::_UpdateDrawItems`, `batchRebuild`
for `HdStCommandBuffer::_RebuildDrawBatches`, `executeDraw` for `HdStCommandBuffer::ExecuteDraw`, and
the others in `Gui/SceneDrawTiming.cpp`'s table; nested scopes are counted in both), `counter_deltas` and
`counter_values` (HdPerfLog's `rebuildBatches`, `drawItemsFetched` and the like), `trace_collect_ms`,
and `trace_thread_found` (false: the scopes were summed over every thread). The viewer reads a trace on
a thread of its own after the frame, so `trace_collect_ms` is in none of the other parts; the record
says `tracePending` until then, and `draw_budget` waits for it before the next change. Tracing slows
the change, so traced changes and their stall are never judged.
`sibling_shot` skips while payloads are unloaded, as nothing is drawn for the control to change.

Every record carries `gl_renderer`, `gl_vendor`, `peak_rss_mb`, `peak_rss_gb` and
`mem_available_min_gb`. `heavy_scene_watchdog.sh` watches the run from outside Natron, so a hung run
still leaves a record: `timed_out` past the wall-clock limit (`BENCH_SCENARIO_LIMIT_S`,
`BENCH_OPEN_LIMIT_S`), `out_of_memory` when its memory or swap guard ends the process, `aborted` when
the process ends on its own, and `skipped` for the scenarios left in that process.

```
docker exec -e BENCH_FIXTURE=flat -e BENCH_SCENARIOS=open,orbit -e GUI_TEST_TIMEOUT=1800 -e NATRON_MAIN_HEARTBEAT=1 natron-dev \
    Tests/gui/run-gui-test.sh tools/bench/heavy_scene_bench.py build/release/Natron.AppImage
```

On a host with a real GPU, from a checkout of the branch under test:

```
DISPLAY=:0 XAUTHORITY=$HOME/.Xauthority tools/bench/heavy_scene_gpu_host.sh gate /path/to/Natron.AppImage
```

`gate` runs, one fresh process each: flat open; city open with a one-building load, a one-block load
with descendants, and 30 blocks with descendants at once, the mouse moving throughout; a city twirl;
the draw state scenarios on flat, on the fully loaded city and on Lobby, with `populate_pruned` runs of
their own on flat and the city; then Lobby's building, block and twirl runs, and Island's building and twirl runs last, skipped under
`ISLAND_MIN_RAM_GB`. Each scene's draw run ends with `draw_budget` and runs with
`NATRON_DRAW_STATE_TIMING=1`, so the gate holds the budget records and its `prune_restore` and
`sibling_state` times to picture are valid; the timing costs a `glFinish` on every frame that takes in
a change, reveal steps included. The results go to `build/bench-gpu/heavy-scene-gate.jsonl`.

```
DISPLAY=:0 XAUTHORITY=$HOME/.Xauthority tools/bench/heavy_scene_gpu_host.sh budget /path/to/Natron.AppImage
```

```
DISPLAY=:0 XAUTHORITY=$HOME/.Xauthority tools/bench/heavy_scene_gpu_host.sh polybudget /path/to/Natron.AppImage
```

`polybudget` runs `budget_orbit` after `populate_full` and `load_all` on the city and on Island (textures
staged next to the scene), under Island's RAM guard, with `NATRON_DRAW_STATE_TIMING=1`. Ten stops of two
seconds of orbit each, about a minute per scene plus the loads. The results go to
`build/bench-gpu/heavy-scene-polybudget.jsonl`. Locally it runs under Xvfb on the city
(`BENCH_FIXTURE=city BENCH_LOAD_ALL=1 BENCH_SCENARIOS=populate_full,load_all,budget_orbit
Tests/gui/run-gui-test.sh tools/bench/heavy_scene_bench.py <AppImage>`); frame figures are not valid there.

`budget` runs only `draw_budget`, with `NATRON_DRAW_STATE_TIMING=1`, for a budget table without the gate: on flat after `populate_full`, on
the city and Lobby after `populate_full` and `load_all`, and on Island after `populate_full`, under its
RAM guard. Both modes end with `heavy_scene_budget_table.py`'s table: each scene's stall and time to
picture against 100 ms, one line per change with the parts above, and each traced change's stages and
counters. The results go to `build/bench-gpu/heavy-scene-budget.jsonl`. The script's header
lists its environment; `SCENE_DIR`, `LOBBY_DIR` and `ISLAND_DIR` say where the scenes are, and Docker
is only needed while the fixtures are missing.

### Waived budgets

A budget with status `waived` is measured and recorded (`value`, `limit`, and a `reason`) but is not a
failure: it stays out of `failed_checks`, and every other check and budget of the action still applies.
`BUDGET_WAIVERS` in `heavy_scene_bench.py` lists them, keyed by (`BENCH_LABEL`, action, budget name);
a waiver applies only where the budget would have failed. Today: `stall_ms` of `draw_budget`,
`reveal_wide` and `reveal_cancel_paced` on `accept-island-loaded` (the fully loaded Island), because Qt
composites the window behind a multi-second steady GPU frame ("steady-frame composite behind the GPU
frame; deferred to M481 - Viewer Polygon Budgets", user decision 2026-11-19). Remove the rows when
M481 - Viewer Polygon Budgets lands.

### End-to-end budget run

`workflow` chains what a user does on one scene in one process: `open`, a twirl into a payload,
Geometry on one asset, Geometry (Load Payloads) on a block, a pattern node (a USDEditTransform with a `primPattern`,
`BENCH_PATTERN` or the branch's descendants) inserted below USDRead and viewed, a switch to that node
with the Scene Graph panel following the selection, a prim selected in the inspector, a project save,
and a reset and reopen of the saved project. Each step has its own `ms`, `stall_ms`, `stall_at`, `stalls_over_budget`, `started_at` and `ended_at` (the
epoch seconds the longest gap began at and `stall_ms` was measured over, to find the step in stack samples) and numbers under
`workflow_steps`, and its own budgets in the record: `<step>_stall_ms` (100 ms, the setup before a
step not counted), `full_asset_picture_ms` (100 ms, valid with `NATRON_DRAW_STATE_TIMING=1` on a real
GPU), `full_load_block_complete` and `full_load_block_worst_frame_ms` (the reveal finishes with no
gap over 100 ms between painted frames), `reopen_first_frame_ms` (2 s, on a scene with payloads, from the
project reset on, with `reset_ms` and `first_frame_after_load_ms` beside it; the reopen's stall covers the
reset, the load and the loads that follow; the first frame is the first one presented after the load, not the
fill's end), `fill_complete_ms` (from the load to the scene's fill completing, waited for apart from the first
frame within `BENCH_FILL_LIMIT_S`, default 600; reported with no budget, `null` if the wait ran out), `pattern_node`'s `create_ms` and `reconnect_ms` (its stall
still the whole step), and
the first-frame and unrequested-payload budgets over the whole run. The save is judged as a stall: a
`saveProjectAs` call that blocks the main thread over 100 ms fails. A scene with nothing for a step
(flat has no payloads to twirl or load) gets `not_applicable` there. The reopen leaves the process's
nodes gone, so `workflow` has to be the last scenario of its run; scenarios after it are skipped.

On a GPU host, from a checkout of the branch under test, one command runs it on both fixtures, Lobby
and Island, with the loaded reveal, cancel and orbit scenarios beside it:

```
DISPLAY=:0 XAUTHORITY=$HOME/.Xauthority tools/bench/heavy_scene_gpu_host.sh acceptance /path/to/Natron.AppImage
```

`acceptance` runs one fresh process per line: `workflow` on flat, the city, Lobby and Island; on the
loaded city, Lobby and Island `populate_full`, `load_all`, `reveal_wide`, `reveal_cancel_paced` and
`orbit10k`; and `reveal_load_all` on the unloaded city. Island (119,220 meshes, 30.9M instances) is
looked for by name under `ISLAND_DIR` or `SCENE_DIR` (the main checkout's `.local` by default) and
skipped with a message and a `skipped` record when it is absent or when less than `ISLAND_MIN_RAM_GB`
is available; its loaded run raises `BENCH_PICK_LIMIT_S` to an hour, as picking rows from the fully
loaded scene is slow. The fixtures are made through the dev image when `build/bench-gpu` lacks them.
The results go to `build/bench-gpu/heavy-scene-acceptance.jsonl`, with the table and the pass, fail and
did-not-finish counts at the end. A single scene runs the same way through `ONLY_LABELS`
(`accept-city`, `accept-island`, ...), or by hand:

```
BENCH_FIXTURE=city BENCH_SCENARIOS=workflow NATRON_DRAW_STATE_TIMING=1 NATRON_MAIN_HEARTBEAT=1 BENCH_GPU=1 \
    Tests/gui/run-gui-test.sh tools/bench/heavy_scene_bench.py /path/to/Natron.AppImage
```

Every GPU-host run also records GPU memory and stamps its logs. `sample_vram.sh` reads the amdgpu
card's `mem_info_vram_used` and `mem_info_gtt_used` (the card with the most VRAM, or `VRAM_CARD`) every
0.25 s, or every `SAMPLE_INTERVAL_S` with `SAMPLE=1`, into `out/<label>.vram`, and `heavy_scene_vram.py`
adds `vram_peak_mb`, `gtt_peak_mb`, `vram_delta_mb`, `gtt_delta_mb` (and the start, end and total) to each
record and prints them in the run log. With no amdgpu card it samples `nvidia-smi`'s `memory.used` for
the NVIDIA GPU with the most memory (`VRAM_CARD=nvidia<index>` picks one) into the same file; the gtt
fields are null there. The counters are the device's, the desktop's use included.

The GL drivers' shader caches live in `SHADER_CACHE_DIR` (default `<fixture dir>/shader-cache`) for every
run, through `__GL_SHADER_DISK_CACHE`, `__GL_SHADER_DISK_CACHE_PATH`, `__GL_SHADER_DISK_CACHE_SKIP_CLEANUP`
and `MESA_SHADER_CACHE_DIR`; `run-gui-test.sh` and the AppImage pass them through. Each run's HOME is
thrown away, so without it every open would compile its shaders again. Every mode first runs
`warmup-city` (the city's `open`) to fill the cache; its record says `result` `warmup`, `warmup` true and
`shader_cache` `cold` when the cache was empty before it, and counts toward neither pass nor fail. The
other records say `shader_cache` `warm`. With `ONLY_LABELS` the warm-up runs only on an empty cache or
when the labels name it.

After each run `heavy_scene_fixture_check.py` reads its `natron.log` for the scene's files failing to
open: `Could not load sublayer`, `Could not open asset` (a reference or payload that did not resolve or
open), `Unable to open ptex`, `Unable to read Texture` and `Cannot open image`. Any of them makes the run's
`pass` and `fail` records `fixture_incomplete` (the judged result kept as `judged_result`), counted as did
not finish, and every record of the run gets `fixture_check`: the count of each kind and the first five
paths.
`out/<label>/natron.ts.log` is `natron.log` with each line prefixed by its epoch seconds; Natron's stdout
is made line buffered for it through coreutils' `libstdbuf.so` (`LOG_LINEBUF=0` turns that off).

`BISECT` sets Natron's environment for every run from a comma list of variants: `lights<N>`
(`HDST_MAX_LIGHTS=N`; Storm's default is 16), `nolights` (`USDIMAGING_ENABLE_SCENE_LIGHTS=0`), `bindless`
(`HGIGL_ENABLE_BINDLESS_TEXTURE=1`), `noglthread` (`mesa_glthread=false`), `hud` (`GALLIUM_HUD` GPU load,
VRAM, GTT and fps, dumped to `out/<label>.hud/`) and `shaderlog` (`TF_DEBUG=HD_BUFFER_ARRAY_INFO
HDST_LOG_DRAWING_SHADER_PROGRAM_MISSES`). Records carry it as `bisect`; the results file and the `out/`
files take the variants' names, so variants do not overwrite each other. A quick Island bisect:

```
BISECT=noglthread ONLY_LABELS=accept-island,accept-island-loaded DISPLAY=:0 \
    tools/bench/heavy_scene_gpu_host.sh acceptance /path/to/Natron.AppImage
```

## Particle GPU bench

`particle_gpu_bench.sh` times the particle solver on the CPU path and on the GPU resident path with
the same scene: an emptied cube feeding a `ParticleSolverBegin`, a `ParticleEmit` on a grid, `ParticleForce`
gravity and `ParticleDrag` (optionally `ParticleInteract`), a `ParticleSolverEnd`, then a `GeoDelete` that
drops every point and a `GeoFileCache` that renders the frames, so the time is the solve and not a
write. Particles live `BENCH_RAMP_FRAMES` (10) frames and are born at `BENCH_PARTICLES` over that
many frames, so the live count reaches 1M at frame 10 and then holds, with births and deaths every
frame. Frames render one at a time, in order, each timed around `app.render`.

```
DISPLAY=:0 XAUTHORITY=$HOME/.Xauthority tools/bench/particle_gpu_bench.sh /path/to/Natron.AppImage [out-dir]
```

Two NatronRenderer processes run, `NATRON_GPU=off` then `NATRON_GPU=auto` (`BENCH_GPU_MODE`); the
solver block has no placement knob of its own, the weight-based placement puts a block this large on
the GPU when a hardware device is available. It prints the device name, one row per run (mean,
median, p95, first-frame and total time, device memory added from `nvidia-smi`, count of "Ran on the
CPU" fallback notes) and the CPU over GPU ratios. The first frame is a CPU frame on an empty stream and
includes the first kernel compile, so read the median and p95 for the steady state. `BENCH_INTERACT=1`
adds a `ParticleInteract` (very slow on the CPU at 1M particles; shrink `BENCH_PARTICLES` with it). The
default run is two 100-frame solves, with a 900 s limit each. Results land in
`<out-dir>/results.jsonl`, logs in `<out-dir>/logs`.

## Particle GPU sweep

`particle_gpu_sweep.sh` runs `particle_gpu_bench.sh` over a preset's configs, each config once per
AppImage per rep (`BENCH_REPS`, 3), before then after, so drift between runs hits both builds. A
config names its emission type (points, surface or volume), particle count, substeps and birth
rate per second (0: the particles all come from the begin input and none are born); a `-cpu` config
runs with `NATRON_GPU=off`. Each run writes the solver's per-frame profile (`NATRON_PARTICLE_PROFILE`),
and the bench averages it after the warm-up: the time to fill the solver at the birth rate.

```
tools/bench/particle_gpu_sweep.sh --list [preset...]
tools/bench/particle_gpu_sweep.sh <preset> <out-dir> <before.AppImage> [<after.AppImage>]
python3 tools/bench/particle_gpu_table.py <out-dir>/*.jsonl
```

The solve profile: setting `NATRON_PARTICLE_PROFILE=<file>` makes the particle solver append one JSON line to the file
for every frame it solves; an empty value writes none. A line has the node name, `frame`, `view`,
`path` (`gpu` or `cpu`), `live` and `births` counts, `substeps` and `resident_hit` (the frame
continued from particles already on the GPU). A frame solved on the CPU fills only these and
`total_ms`. The GPU frames add:

- `upload_bytes`, `upload_ms`: the initial upload of the particles and of the births.
- `birth_uploads`: transfers of born particles, one per frame when a frame's births are batched.
- `readback_bytes`, `readback_ms`: the readback of the particles, with `readback_ms` the sum of
  `readback_sync_ms` (waiting for the device to finish and give the counts), `readback_dma_ms` (the
  download of the columns) and `readback_build_ms` (building the output on the host).
- `sync_counts_calls`, `sync_counts_ms`: the stops to read the particle counts back.
- `submits`, `waits`, `wait_ms`: device submissions, and the times the host blocked on them.
- `rebases`, `rebase_ms`: the end-of-frame step that keeps the particles on the GPU for the next
  frame, which blocks on the device apart from `waits`.
- `birth_cpu_ms`, `birth_batches`: time the emitters took to give birth on the CPU, and the
  batches the frame's births were given in.
- `gpu_births`, `birth_table_uploads`: births the device sampled itself, and the source tables
  uploaded for them.
- `record_ms`, `total_ms`: recording the device work, and the whole frame.

Presets: `quick` (one config, to probe a host), `baseline` (surface at 1M over substeps 1, 4, 8 and
rates 0, 5k, 1M; each emission type and 100k, 1M, 5M at 4 substeps and 1M/s; the CPU at 100k and 1M),
and `option-a` to `option-d` (the configs that resident state, births appended on the device,
per-frame birth batches and device birth sampling each change). `--list` prints each preset's
configs and its estimated time from `BENCH_FRAMES` (48) and `BENCH_REPS`. A 5M config runs only when
`nvidia-smi` reports 12 GB free and is listed as skipped otherwise. Records go to
`<out-dir>/<preset>.jsonl`, run logs to `<out-dir>/runs/<config>/<build>-r<rep>`, and the sweep ends by
printing the table: before and after mean, median and p95 with their change, then one row per
config and build with upload, readback, count syncs, waits, CPU births, recording and solve time.

On a rented GPU VM (the cloud-gpu skill's `vast.sh`), a probe and then the baseline on the same VM:

```
V=~/.claude/skills/cloud-gpu/vast.sh
$V run --upload tools/bench=tools/bench --upload before.AppImage=before.AppImage \
    -- 'mkdir -p out && bash tools/bench/particle_gpu_sweep.sh quick out before.AppImage'
$V run --on <id> -- 'bash tools/bench/particle_gpu_sweep.sh baseline out before.AppImage'
```

Pass a second AppImage (`--upload after.AppImage=after.AppImage`) for a before and after table.

## Geometry viewer drag bench (geo_viewer_drag_bench.py)

Before/after knob drags in the 3D view, a main AppImage against the Feature's, in one sitting. One
command, no Docker; each size is one Natron launch per AppImage under a private Xvfb with
`LD_LIBRARY_PATH` unset and a fresh HOME that has `checkForUpdates=false`:

    python3 tools/bench/geo_viewer_drag_bench.py <main.AppImage> <feature.AppImage>

Sizes (`--sizes`, default `box,1m,5m,scatter`): `box` drags GeoTransform translate on a cube; `<N>m`
(`1m`, `5m`, `2.5m`) the same on a GeoPrimitive grid of about N million points; `scatter` drags
GeoScatter count. `--reps` drags per launch (2), `--steps` knob changes per drag (10), `--rounds`
repeats of the whole sequence (1), `--budget-min` (30) after which a launch is skipped. The estimated
runtime is printed first (about 27 min for the defaults on the N100); builds alternate which goes first
from size to size.

It records p95 step-to-screen (knob change to the first frame presented once the viewer has taken the
change in and caught up, polled every millisecond from the view's `natronScene*` properties), the USD
stage's resynced paths per step, the native scene index's prim add and remove notices per step (n/a on a
build that does not publish them) and the Hydra input dirties per step (one per dirtied prim, not per
locator). On builds that publish `natronGeoIndexDirtied`, the native scene index's dirties per step are
split by locator class: points-only/step (exactly `primvars/points`), points+extent/step (points plus
the extent a move past the old bounds adds) and other/step (xform, topology or anything else). The
Feature rows carry a points-only verdict: PASS when a translate drag (`box`, `<N>m`) sent points or
points+extent dirties, no other dirty, and no prim add or remove notice; FAIL otherwise; n/a for main,
for `scatter`, and where the classes are not published. Output:
`build/bench/geo-viewer-drag-<time>/report.md` (also printed), `cells.json`, and per launch a
`natron.log` and `drag_result.json`.
