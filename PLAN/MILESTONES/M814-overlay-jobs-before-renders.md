# M814 - Overlay Jobs Before Renders

After a knob edit, the overlay remap and prepare jobs should start at once instead of waiting out the new viewer render. In the cloud GUI bench (`.local/vast/runs/cloud-gpu-20261204T203640Z`, all-30 record: `overlay_warp_remap_land_ms` 6984, `remap_probe_passes` 237), a LensDistortion k1 edit on Roto(30)→LensDistortion→SplineWarp→STMap waited about 6-7 s for the remap. An opus diagnosis found the cause is thread-pool priority: M435 - Overlays Deform Through Warps' overlay jobs go to `QThreadPool::globalInstance()->start()` at priority 0 (`Engine/OverlayPointMap.cpp` ~1142, ~1251; `Engine/OverlayDrawListMap.cpp` ~522, ~536, ~573; a `parallelForOnGlobalPool` ~801), while viewer NodeTasks run at `kInteractiveRunnablePriority` 2 (`Engine/RenderScheduler.cpp` ~537, ~3268-3280), parallel-for helpers at caller+1 = 3 (`Engine/PoolParallelFor.h` ~112-120) and ViewerHandoff fill/precompile at 8 (`Engine/ViewerHandoff.cpp` ~64-67). QThreadPool always starts the highest queued priority, so the remap waits out the whole chain render. Per-node abort is already fast (40-90 ms median, measured in M765 - Warp Chain Abort Latency). User decision 2026-12-05. M814 is a member of F25 - Overlay Flow and branches off `feature/f25-overlay-flow` after M766 - Roto Overlay Draw Speed merges there.

## Scope

**In:**
- Log enqueue-to-start times of overlay jobs and render tasks under an interactive chain render, then choose the fix: a priority picked against 0/2/3/8, a small dedicated overlay pool, or a reserved thread.
- Route every overlay job through the chosen mechanism (the call sites listed above).
- A headless test and a bench check of the knob-to-first-remap gap.

**Out:**
- Render abort latency (M765 - Warp Chain Abort Latency).
- Overlay draw cost (M766 - Roto Overlay Draw Speed).
- Selection-driven run rebuilds (M815 - Roto Selection Run Cache).

**Edge cases:**
- The choice must neither starve renders nor be starved, on many-core and modest machines alike (a 2-4 thread pool included).
- An overlay job must not pull in a full viewer render: a job that renders upstream images still goes through the render path at render priority.
- Overlay jobs queued behind each other keep their order; cancelled jobs still exit quickly.
- No-warp and non-overlay renders keep their current scheduling.

**Assumptions:**
- Unconfirmed: whether the dedicated pool or a priority change is better; the first task's log picks and records the choice as a Decision.
- The numbers above come from the cloud GPU VM bench; the GUI bench runs there, never locally.

## Phase 814.1: Measure and choose

- [x] M814.P1.T1 — Instrument overlay job and render task enqueue-to-start times
  - files: `Engine/OverlayPointMap.cpp` (~1142, ~1251), `Engine/OverlayDrawListMap.cpp` (~522, ~536, ~573, ~801), `Engine/RenderScheduler.cpp` (~537, ~3268-3280), `Engine/PoolParallelFor.h` (~112-120), `Tests/gui/m435_overlays_through_warps.py` or the bench probe fields in `tools/bench/gui`
  - approach: record enqueue and start timestamps per overlay job and per viewer NodeTask, expose them through the existing bench probe fields (no always-on logging cost), and report queue wait by priority class. Instrumentation stays cheap and off unless the probe is enabled.
  - verify: a local ctest of the probe on a synthetic chain render shows nonzero queue waits for priority-0 jobs behind priority-2 tasks; the probe fields appear in the bench output.
  - size: M

- [x] M814.P1.T2 — Run the all-30 bench, pick the mechanism and record it as a Decision
  - files: `tools/bench/gui` (overlay_warp case), this file's `## Decisions`
  - approach: run the instrumented all-30 case on the cloud GPU VM (cloud-gpu skill, one VM at a time) with a candidate priority and with a dedicated-pool prototype if the numbers call for it. Weigh against priorities 0/2/3/8 and against modest-machine thread counts. Put a departure from the planned approach to the user.
  - verify: the Decision lists measured queue waits for each candidate and the chosen mechanism.
  - size: L

## Phase 814.2: Implement and prove

- [x] ~~M814.P2.T1 — Move overlay jobs to the chosen mechanism~~ (dropped: see Decisions, 2026-12-09)
  - files: the call sites in `Engine/OverlayPointMap.cpp`, `Engine/OverlayDrawListMap.cpp`, and `Engine/PoolParallelFor.{h,cpp}` if the helper needs a priority or pool argument
  - approach: implement the P1.T2 choice at one shared entry point so no overlay job calls `QThreadPool::globalInstance()->start()` directly. Keep abort checks in the jobs.
  - verify: `OverlayPointMap_Test` and the existing overlay tests pass; the P1.T1 probe shows overlay jobs starting within the target while a chain render runs.
  - size: M

- [x] ~~M814.P2.T2 — Headless test: overlay job starts during an interactive chain render~~ (dropped: see Decisions, 2026-12-09)
  - files: `Tests/RenderScheduler_Test.cpp` or a new case in `Tests/OverlayPointMap_Test.cpp`
  - approach: run an interactive `RenderScheduler` chain render that occupies the pool, enqueue an overlay job through the real path, assert it starts within about 250 ms. Bundled gtest is old: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, `ASSERT_TRUE(ptr != nullptr)`.
  - verify: the test passes with the change and fails with the change reverted (run both and record).
  - size: M

## Phase 814.3: Bench

- [x] M814.P3.T1 — Cloud bench the knob-to-first-remap gap
  - files: `tools/bench/gui` overlay_warp case, `Tests/gui/m435_overlays_through_warps.py`
  - approach: run the all-30 case on the cloud GPU VM twice in one sitting, before and after if no earlier baseline applies, and read the knob-to-first-remap gap from the probe fields.
  - verify: the gap is under 1 s on both runs (was about 6.9 s); the viewer render time is no worse than the baseline.
  - size: M

**Verification gate:** the P2.T2 test under a 20x parallel repeat (and failing with the change reverted), the full ctest suite, `m435_overlays_through_warps.py` green, and the cloud GPU bench's all-30 knob-to-first-remap gap under 1 s on two runs.

## Decisions

- 2026-12-09 (user): no mechanism change; M814 closes with the recorder and the bench proof. The P1.T2 cloud bench (`.local/vast/runs/cloud-gpu-20261209T044808Z`, RTX 4060 Ti, EPYC 7713 x15, F25 at 838dce4d03 plus e65757b7d1) measured the all-30 knob-to-first-remap gap (`overlay_warp_remap_land_ms`) at 373 ms on all cores and 920 ms under `taskset -c 0-3`, against 6984 ms when this milestone was planned. Overlay job queue waits were 1.4 ms mean / 15.6 ms max (97 jobs) on all cores and 3.7 ms mean / 25.9 ms max (99 jobs) on 4 cores; render tasks waited 4.9 / 14.6 ms and 66 / 128 ms. Priority is no longer the bottleneck, so the priority and dedicated-pool candidates were not prototyped, and P2.T1 and P2.T2 are dropped. P3.T1 still runs for the two-run proof.
- 2026-12-09: P3.T1 passed (`.local/vast/runs/cloud-gpu-20261209T053510Z`, RTX 4060 Ti, one sitting): all-30 knob-to-first-remap gap 767 ms and 319 ms; overlay queue wait max 16.0 / 14.9 ms; viewer rep median 533.6 / 533.2 ms against 601.5 ms in the planning baseline (`cloud-gpu-20261204T203640Z`).
