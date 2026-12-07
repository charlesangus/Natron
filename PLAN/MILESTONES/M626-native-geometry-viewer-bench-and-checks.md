# M626 - Native Geometry Viewer Bench And Checks

Last member of F41 - Native Geometry Scene Index. Prove the cutover: no flash frames, every viewer feature on native geometry still works, and drags are faster on heavy geometry. Before (main) and after (the Feature) are measured in one sitting on the N100.

## Scope

**In:**
- A presented-frame coverage check that catches a grey or partial frame during knob drags.
- GUI checks across pick, selection, highlight, framing, handles, guides and delegate switching.
- A one-command bench comparing a main AppImage with the Feature's AppImage.

**Out:**
- GPU-host timings, under the project-wide rule against GPU-host timing gates.

**Edge cases:**
- The bench stays inside the ~30 min N100 budget. Trim reps or sizes rather than overrun.

## Phase 626.1: Checks and bench

- [x] M626.P1.T1 — Presented-frame coverage check on knob drags
  - files: `Gui/SceneViewport.cpp` (`presentRenderTarget`), new `Tests/gui/m626_geo_drag_coverage.py`
  - approach: add an env-gated per-present record of the fraction of background pixels, and which `paintGL` branch drew the frame. The script drags GeoTransform translate on a Box, GeoScatter count and GeoScatter pscale (inside a range where points don't merge), and fails on any presented frame whose coverage drops below the steady frames, or if the drag doesn't end on the final value.
  - verify: the script passes on the Feature build under Xvfb, and fails when a blank clear is forced (temporary local edit, not committed).
  - size: M
- [x] M626.P1.T2 — Native geometry viewer GUI regression set
  - files: new `Tests/gui/m626_geo_viewer_features.py`, the remote GUI check list
  - approach: one script covering prim, marquee and component pick, selection tint, display highlight, framing, prim handles, GeoDisplay guides, and a Storm → Cycles → Storm switch with native points visible in each.
  - verify: the script passes under Xvfb and in the remote GUI checks (`build.sh --gui`).
  - size: M
- [x] M626.P1.T3 — Before/after drag bench on the N100
  - files: new `tools/bench/geo_viewer_drag_bench.py`, reusing `tools/bench/edit_latency_bench.py` and `tools/bench/geo_scale.py`
  - approach: one command takes two AppImages (main and the Feature). It runs a GeoTransform drag on a Box, a 1M-point and a 5M-point mesh, plus a GeoScatter count drag, and records p95 step-to-screen latency and the USD resync count per step. It writes a table to the report.
  - verify: the bench runs end to end on the N100 within the 30 min budget and prints both columns.
  - size: M

- [x] M626.P1.T4 — Million-copy orbit at 30 fps or better
  - files: `tools/bench/geo_instancing_bench.py`, `tools/bench/README.md`
  - approach: M623 - Native Geometry Scene Index Instancing's `million_copy_orbit` preset measured ~29.8 fps at every copy count, before and after, so its orbit driver paces at ~30 Hz. First make the driver issue orbit steps as fast as frames present (or measure presented frames independently of the drive rate) and prove it can exceed 30 fps on a trivial scene; then run `million_copy_orbit` before (main) and after the cutover in one sitting on a cloud RTX 3090.
  - verify: the trivial scene reports well above 30 fps; `million_copy_orbit` after the cutover orbits at ≥30 fps on a cloud RTX 3090 (user target, 2026-11-30); numbers in `## Decisions`.
  - size: M

- [x] M626.P1.T5 — Publish dirtied locators so the bench can prove points-only steps
  - files: `Engine/Nodes/Geometry/GeoSceneIndex.cpp` (dirty notices), `Gui/SceneViewport.cpp` (property publishing), `tools/bench/geo_viewer_drag_bench.py`
  - approach: count the dirty locators the native scene index sends, keyed by locator (e.g. `primvars/points`, `xform`, topology, other), cheaply enough to stay on in release, and publish the counts as a viewer property next to `natronGeoIndexAdded`; the bench reads them per step and reports whether points-only steps sent only `primvars/points`.
  - verify: a unit test that a points-only update of a served mesh dirties only `primvars/points`, and the bench table shows the locator counts.
  - size: M

- [x] M626.P1.T6 — Points-only steps cost O(points), with timing spans
  - files: `Engine/Nodes/Geometry/GeoUsdConvert.cpp` (`adoptUnchangedPartitions`, `buildValues`, `computeSignature`), `Engine/Nodes/Geometry/GeoSceneIndex.cpp` (`update`), `Gui/SceneDrawTiming.h`, `Gui/SceneViewport.cpp`, `Gui/GeoDisplay.cpp`
  - approach: the T3 bench put translate drags 1.22–1.27x slower at p95 than main (box, 1M, 5M), with exactly one points+extent dirty per step. Reuse the previous VtArrays for every property whose source columns share pages with the previous detail (topology, normals, st, other primvars), so only changed arrays are rebuilt; compare by identity before element-wise; replace the per-vertex signature vectors with column page identity. Add env-gated timing spans (NATRON_DRAW_STATE_TIMING) around editStage and inside GeoSceneIndex::update to split edit cost from Storm sync/draw.
  - verify: unit tests that a points-only update reuses unchanged arrays (identical VtArray data pointers) and still serves exactly the new points; the T3 bench rerun meets the gate (never slower, faster at 1M+).
  - size: L

- [x] M626.P1.T7 — Polygon budget culls native packed copies one by one
  - files: `Gui/SceneDrawBoxes.cpp` (`nativeUnits`), `Engine/Nodes/Scene/SceneDrawFilter.cpp` (`applyBudget`), `tools/bench/geo_instancing_bench.py`, tests under `Tests/`
  - approach: T4's first RTX 3090 run: million_copy_orbit main ~30 fps, Feature 4 fps. `nativeUnits` makes one unit per instancer partition with no per-instance data, so the budget demotes it whole but `applyBudget` cannot mask a served instancer and every copy draws. Give native instancer partitions per-instance units like `readInstances`, and mask served native instancers in `applyBudget` as stage instancers are. Bench: drop `print(..., flush=True)` (StreamCatcher has no flush) and record `natronSceneBudget` per segment.
  - verify: unit tests for per-copy native units and masking; T4 rerun.
  - size: L

**Verification gate:** M626.P1.T1 and T2 pass under Xvfb and in the remote GUI checks. The bench shows p95 step-to-screen is never worse than main at any size and clearly faster at 1M points and above, and points-only steps send only `primvars/points` dirties, with no resync. Bench table, coverage results and screenshots go to the user at F41 - Native Geometry Scene Index's UAT.

## Decisions
- 2026-11-26 — Perf bar (user): faster on heavy, never slower. An absolute fps target was rejected as a guess before measurement.
- 2026-12-07 (natron-executor-4): no viewer property names the dirtied locators, so the bench could not show that points-only steps send only `primvars/points` dirties. Added T5 to publish locator counts.
- 2026-12-07 (natron-executor-4): a translate that leaves the old bounds dirties `extent` along with `primvars/points`, and that is correct, since the extent changed. The gate's 'only `primvars/points` dirties' is read as points, or points plus extent, with no xform, topology or other dirties and no prim added or removed. The bench verdict and `natronGeoIndexDirtied` (pointsOnly, pointsAndExtent, xform, topology, other) report it that way.
- 2026-12-07 (natron-executor-4): gate g2 (run 47758690645) passed its Test job, including T5's GeoSceneIndex dirty-count tests. GUI-only gate g3 (run 47764197229, g2's AppImage, scripts at bc48e550d5) passed both scripts: m626_geo_drag_coverage 25 checks, m626_geo_viewer_features 90. T1 still needs its negative check on a forced blank frame.
- 2026-12-07 (natron-executor-4, T1 verify): the first negative run (a build blanking every 5th fresh present) failed translate only, because the scatter scenes were ~4% points and the band was absolute. The check now judges geometry coverage g = 1 − background against [0.6·min, max/0.6] of the before/after frames, frames the scatter, needs 10 or more fresh frames per drag, and always logs every frame. Positive GUI-only run g4 (from g2 run 47758690645) passed with 37-44 fresh frames per drag. Negative run n2 (from run 47765033393) failed all three drags, with 8-9 blank frames each.
- 2026-12-07 — T3 bench (N100, llvmpipe, 2x10 steps), p95 ms main→feature: box 588→740 (1.26x), 1M 5385→6845 (1.27x), 5M 27381→33352 (1.22x), scatter 2901→2914 (same); points-only verdict PASS at every translate size. Fails the never-slower bar; T6 added. Report build/m626-bench/t3b.
- 2026-12-07 — T6 rebench (886a87038f, gate run 47806796148 green), p95 ms main→feature: box 315→296 (0.94x), 1M 4879→6146 (1.26x), 5M 19796→14618 (0.74x), scatter 1555→1631 (1.05x); 1M median 4037→3300 (0.82x). The 1M p95 is two ~6.1 s outliers (about two cycles in one step, one with an extra dirty); diagnosing with timing spans. Report build/m626-bench/t6.
- 2026-12-07 — 1M recheck, 2 rounds (40 samples per build, same AppImages): p95 main 7279 → feature 3504 ms (0.48x), median 3852 → 2869. Main also showed 6–9 s spikes in its first round, so the single-round 1M outliers were host noise. Gate met on the N100: box 0.94x, 1M 0.48x, 5M 0.74x, scatter 1.05x (inside the bench's 10% 'same' band); points-only verdict PASS at every translate size, no resyncs. Report build/m626-bench/t6-timing. The bench's draw-timing capture got no records and was dropped; the C++ spans remain for heavy_scene_bench.
- 2026-12-07 — T4 run 1 (RTX 3090, vsync on): trivial_cube_orbit main 30.0 / feature 30.2 fps; million_copy_orbit main 29.9 (one segment 57.7) / feature 4.0 fps. The 30 fps ceiling is the viewer's two-swaps-per-frame present path under vsync (both builds; inbox entry filed for a viewer milestone); T4 measures with __GL_SYNC_TO_VBLANK=0 so the bench shows work, not vsync. The 4 fps is a Feature regression: T7.
- 2026-12-07 — T4 run 2 (RTX 3090, T7 build bbf9fa9c53, gate run 47871930624 green, __GL_SYNC_TO_VBLANK=0): trivial_cube_orbit main 30.0 / feature 29.9 fps; million_copy_orbit main 30.0 (one segment 57.2) / feature 29.5 fps. Budget now identical on both: counted 1e9 faces, drawn 2e7 of limit 2e7, 980000 copies demoted. The env var did not lift the ~30 fps ceiling, so it is the viewer's present path (inbox: Viewer Presents Once Per Frame), not vsync alone. Runs .local/vast/runs/cloud-gpu-20261207T181844Z.
- 2026-12-07 — T4 closed at parity (user, option A): F41 matches main on the RTX 3090 (trivial 29.9 vs 30.0, 1M copies 29.5 vs 30.0), both held by the viewer's two-swaps-per-frame present path. The fps targets (trivial well above 30, 1M copies ≥30) move to the new milestone 'Viewer Presents Once Per Frame' (inbox), scheduled separately.
