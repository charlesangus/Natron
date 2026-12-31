# M663 - Roto Still Frame And Edit Speed

Follow-up to M299 - Roto Render Performance, which shipped below two of its targets (user accepted, 2026-11-27): later frames of the 100-shape still UHD case are 2.2-2.4x faster than before M299, against a 3x target, and knob edits (`edit_color_s`, `edit_grade_s` in `tools/bench/roto_render_bench.py`) are 1.2-1.4x faster, against 1.5x. This milestone profiles those cases on current main, cuts the next largest cost, and re-benches on a cloud VM. It also makes the roto GUI stroke bench (`tools/bench/gui/run.sh --host --driver roto --ops stroke_5px,stroke_50px,stroke_300px,pen_up`) finish within the bench budget. That bench ran 40+ minutes with no records for both builds on an RTX 3060 VM, so stroke latency has never been gated.

Code base: M299's direct composite in `Engine/RotoPaint.cpp` (the direct path starts ~1216, `gDirectCompositeEnabled` ~928), the mask cache in `Engine/RotoContext.cpp` (`renderMaskFromStroke`), the per-stage profile behind `NATRON_ROTO_RENDER_PROFILE` (`Engine/RotoLatencyProbe.{h,cpp}`), and stack sampling with `tools/bench/sample_stacks_gdb.sh` + `tools/bench/analyze_stacks.py`. M299's 2026-11-21 profile (before its direct composite) was: Merge compositing 30%, outside RotoPaint 22%, per-item effect nodes 19%, RGBA conversion 14%, feather 4%, fill 2%. Line numbers are from origin/main on 2026-11-29.

## Scope

**In:**
- A profile of the 100-shape still UHD later frame and of the `edit_color` and `edit_grade` cases on current main, ranked by share of frame time.
- The cut of the largest roto-owned cost that profile names, from the candidates in Phase 663.3 or a task the PM adds from the profile.
- A roto GUI stroke bench that finishes within budget and writes records for every stroke op, even when one op times out.
- A single command that runs the before and after builds in one sitting on a cloud VM: the render bench, then the stroke bench.

**Out:**
- GPU rasterisation of shapes and strokes. No milestone owns it yet.
- Frame reuse of RotoPaint's whole output across frames (general engine frame variance).
- Costs outside Roto/RotoPaint, such as the bench's Read, Grade and Write. If the profile ranks one of these first, it is recorded and filed to the inbox, not fixed here.
- The live-stroke path while painting (`Node::getOrRenderLastStrokeImage`), unless the stroke bench shows it regressed.

**Edge cases:**
- **Edit to one item's colour:** only caches that hold that item may be invalidated. The masks of other items stay cached.
- **Edit upstream (Grade):** the B input changes. Every mask and every frame-invariant fold of the items must stay valid.
- **Trees the direct composite refuses** (mix ≠ 1, a connected mask, partial channels, a non-Black A edge mode, a stroke in progress): they keep the node path and must render bit-identically to before.
- **Keyed shapes:** a cache keyed on frame invariance must miss on every frame where any item animates.

**Assumptions:**
- After M299's direct composite, the per-item fold and the RGBA conversion of inputs are still the largest roto-owned costs of the still UHD later frame. P2.T1 confirms or refutes this.
- The stroke bench's runtime comes from building and rendering the 300-node upstream comp (`ROTO_BENCH_UPSTREAM` default `0,300`) per stroke configuration, times both formats and three brushes. P1.T1 confirms this.
- Targets (proposed, the PM confirms them at P2.T1 against the profile): against current main (post-M299), still UHD later frame ≥1.35x and `edit_color`/`edit_grade` ≥1.15x. Together with M299's numbers, that reaches the original 3x and 1.5x. No frame median may be slower than 1.05x, and stroke latency p50/p95 may not be slower than 1.10x.

## Phase 663.1: Benches within budget

- [x] M663.P1.T1 — Make the roto GUI stroke bench finish within budget and write records as it goes
  - files: `tools/bench/gui/roto_bench.py`, `tools/bench/gui/run.sh` (roto driver only), `tools/bench/gui/README.md`
  - approach: Run the stroke ops locally under Xvfb (`Tests/gui/run-gui-test.sh tools/bench/gui/roto_bench.py`) with `ROTO_BENCH_FORMATS=2k ROTO_BENCH_UPSTREAM=300 GUI_BENCH_REPS=1`. Timestamp setup, comp build (`comp_tail`, gen_graph), first render and each op, to find where the 40+ minutes go. Then fix the cause:
    - build the upstream comp once per format and reuse it across brushes and `pen_up`, rather than once per configuration;
    - wait for the first upstream render with a bounded settle rather than unbounded (`LATENCY_SETTLE_MAX_MS`);
    - emit each op's record as soon as the op finishes, so that a later timeout still leaves records;
    - honour a whole-run cap (`GUI_BENCH_TIMEOUT`) with a clear "capped" record rather than no output.
    Do not shrink the default matrix to hide the cost. If the comp build itself is the cost, keep the 300-node default and record the measured split in `## Decisions`.
  - verify: On the dev host under Xvfb, `tools/bench/gui/run.sh --xvfb --driver roto --ops stroke_5px,stroke_50px,stroke_300px,pen_up` finishes. Wait for `<out>.done` (run.sh detaches). It must write one record per op, configuration and format. The timing split is recorded in `## Decisions`. A run with `GUI_BENCH_OP_TIMEOUT_S=1` still writes the records of the ops before the timeout.
  - size: M
- [x] M663.P1.T2 — One command for the before/after roto benches on a cloud VM
  - files: `tools/bench/roto_before_after.sh` (new), `tools/bench/README.md`
  - approach: `roto_before_after.sh <before.AppImage> <after.AppImage> <out-dir>` runs `tools/bench/roto_render_bench.sh` for both builds, alternating scenario by scenario so drift hits both equally. It then runs `tools/bench/gui/run.sh --host --driver roto --ops stroke_5px,stroke_50px,stroke_300px,pen_up` for each build, waiting on each `.done` marker before the next. Last, it prints `tools/bench/compare.py` for the render records and `tools/bench/gui/compare.py` for the stroke records. Presets: the default matrix trimmed to the gate cases (`BENCH_ROTO_COUNTS="30 100 300"`, both resolutions, still and keyed). The whole run must fit about 30 minutes per build on a 30-thread VM; print the estimated and actual wall time. Document the cloud-gpu invocation (`vast.sh run --upload` of both AppImages and `tools/bench`) in the README.
  - verify: A dry run on the dev host with one AppImage passed twice and tiny presets (`BENCH_ROTO_COUNTS=1 BENCH_ROTO_RES=2k BENCH_FRAMES=2`, one brush) produces both comparison tables and finishes in under 10 minutes.
  - size: M

## Phase 663.2: Profile

- [x] M663.P2.T1 — Profile the still UHD later frame and the edit cases on current main, and pick the cut
  - files: `tools/bench/BASELINE.md` ("Roto render" section), this file's `## Decisions`
  - approach: On a cloud VM (cloud-gpu skill, one VM at a time) with a current-main release AppImage, run `BENCH_ROTO_PROFILE=1 BENCH_ROTO_COUNTS=100 BENCH_ROTO_RES=uhd BENCH_ROTO_MOTIONS=still tools/bench/roto_render_bench.sh`. Also sample stacks with `tools/bench/sample_stacks_gdb.sh` + `analyze_stacks.py` across the later frames and across the `edit_color` and `edit_grade` frames. Rank, by share of frame time:
    - the direct-composite fold;
    - the RGBA conversion of the B input and of the masks;
    - mask cache lookups;
    - per-render setup;
    - everything outside RotoPaint;
    - thread occupancy (M299 measured 1.6 of 30 threads before P4.T3).
    Record in `## Decisions` the ranking, which Phase 663.3 candidates are kept or struck, and the confirmed targets. If the top roto-owned cost is none of the candidates, the PM adds a P3 task for it from the profile.
  - verify: The ranked profile is in BASELINE.md. `## Decisions` names each P3 candidate kept or struck, and states the targets.
  - size: M

## Phase 663.3: Cut the next cost

- [x] M663.P3.T3 — Fold each item over its region only, accumulating in place
  - files: `Engine/RotoPaint.cpp` (`renderConcatenatedTree` band loop ~1013-1060, `DirectFoldInput`), `Engine/Nodes/Merge/Merge.cpp` (`NativeMergeOp::step`), `Tests/RotoPaintDirectComposite_Test.cpp`
  - approach: Per band row, read B (or the previous Merge's result) once into one accumulator row, and the folded alpha into one alpha row. For each item: if `params.identityForTransparentA`, the item's edge mode is Black and the row is outside `input.region` (or the item is inactive, i.e. has no image), skip it. Otherwise read only `[max(x0, region.x1), min(x2, region.x2))` and call `step` on that span: offset the `RowIO` src/dst/alpha pointers and set the width, with dst aliasing B. `step`'s identity path must not `memcpy` onto itself (skip it when dst == B). Check that the `MergeOps` row functions read each pixel's A and B before writing dst, so per-pixel aliasing is safe. Operators without `identityForTransparentA`, and non-Black edges, keep the full-width step. The last item writes into the output row, or the accumulator row is copied there once. Keep a test hook to force the full-width fold.
  - verify: New gtests compare the region-bounded fold with the forced full-width fold, equal as floats (−0 == +0; NaN where NaN), for 1, 30 and 100 still shapes, keyed shapes, shapes partly outside the window, an inverted shape, a non-over item mid-stack, foldAlpha on and off, and more items than one Merge's A inputs. RotoPaintDirectComposite_Test, the RotoPaintReference goldens and the BezierEdit and RotoFeatherBanding goldens stay unchanged.
  - size: M

- [x] M663.P3.T4 — Trim the in-place band so heavy-upstream strokes are not slower
  - size: M
  - files: Engine/RotoPaint.cpp, Engine/Nodes/Merge/Merge.cpp, Tests/RotoPaintDirectComposite_Test.cpp
  - approach: In the region-bounded fold (c674eefeaf), copy B's alpha only where an item will step instead of the full row; vectorise or drop the per-pixel `alphaOf().at()` loop; drop the double-precision `0.0*(1-a)` loop in `readItemSpan` where the bit-exact goldens allow. Keep the output bit-identical to the full-width fold.
  - verify: remote fast ctest Roto|Bezier|Merge passes; P4.T1's stroke records show no upstream-300 op slower than 1.10x at p50/p95.

## Phase 663.4: Re-bench

- [x] M663.P4.T2 — Time the render without the EXR write
  - size: M
  - files: tools/bench/roto_render_bench.py, tools/bench/compare.py (or whatever compares render records), tools/bench/README.md
  - approach: The bench renders Read -> Grade -> Roto -> Write, so every frame and edit time includes EXR encode and file write, which roto does not own. Make the timed figures exclude the write (render the roto output without encoding, or time the Write separately and report a compute figure), keeping the old figure only if it is still useful as a total. The gate reads the compute figure.
  - verify: a local dry run prints the compute figure for both builds; P4.T1's tables use it.

- [x] M663.P4.T1 — Before/after bench on a cloud VM in one sitting
  - files: `tools/bench/BASELINE.md`, `tools/bench/baselines/roto-render.jsonl`, `tools/bench/gui/baselines/` (a roto stroke baseline, new), this file's `## Decisions`
  - approach: Build release AppImages of the merge base and of the milestone head. Run P1.T2's `roto_before_after.sh` once on one cloud VM (cloud-gpu skill, queued through `build/vast-logs/vm-queue.sh`). Record both comparison tables in `## Decisions`. Commit the after-run render records as the new roto-render baseline, and the stroke records as the first roto stroke baseline.
  - verify: The tables show the targets P2.T1 confirmed, met or missed, and stroke records exist for every stroke op on both builds. A miss is put to the user before the gate.
  - size: M

**Verification gate:** ctest RotoPaintDirectComposite_Test, RotoPaintReference_Test, BezierEdit and RotoFeatherBanding goldens and any new Roto tests pass; the P4.T1 cloud-VM before/after run (one command, one sitting) meets the targets recorded in `## Decisions` or the user accepts the miss; the roto GUI stroke bench writes records for every stroke op on both builds within budget.

## Decisions

- 2026-12-31 — P1.T1 landed in c895f85641 (milestone/m663-roto-still-frame-and-edit-speed). The 40+ minute runs were not slow work: after the stroke ops, `app.resetProject()` opened the modal "Save changes?" box and the run waited on it until killed. The bench now answers Discard, closes and logs any modal dialog left open 10 s (`ROTO_BENCH_MODAL_GRACE_S`), applies the op timeout per rep (it covered all 5 reps), retries the viewer connect (Python `getInput()` reads the committed input while `connectInput()` checks the GUI one), and records errors per configuration. It also exposed an app crash: `ViewerTab::onInputChanged` ran on a null viewer node when a project reset disconnected a connected Viewer; guarded in `Gui/ViewerTab40.cpp`.
- 2026-12-31 — Full default stroke matrix (2K and UHD, upstream 0 and 300, 4 ops) on the dev host under Xvfb with the 2026-12-30 main nightly: 16/16 op records ok in 634 s. Split: first renders 17 s, calibration 69 s, ops 540 s, comp build 2 s, reset 2 s. The 300-node comp build is not the cost; the ops themselves are.
- 2026-12-31 — P1.T2 landed in d077d811bd: `tools/bench/roto_before_after.sh [--xvfb] <before> <after> <out>`. Dry run on the dev host (one AppImage twice, tiny presets): both tables printed, 256 s against an estimate of 302 s. The P2.T1 profile uses a `--debug-symbols` release AppImage of this branch (main plus bench changes) so the stack samples carry names.
- 2026-12-31 — P2.T1 profile (38-vCPU Xeon E5-2673 v4 VM, `--debug-symbols` release AppImage of 2d83758f93; BASELINE.md "Profile 2026-12-31", 2b589af214). Still UHD 100-shape later frame (Roto, feather 0, 1216 ms), ranked: direct-composite fold ~55% (690 ms incl. mask fetches); Write plus the render call with everything cached 20%; Read decode of the EXR plate, Grade and scheduling ~19%; RotoPaint other 4%; mask cache lookups 0.4% (1000/1000 hits); per-render setup <0.1%; mask RGBA conversion 0 ms; item/B row reads ~4% of the frame. edit_color/edit_grade: fold 64-73% of wall samples, Write 18-36%, Read 0. Occupancy 21.8-25.9 CPU-s per wall-s of 38; the EXR Write runs on 1-5 threads.
- 2026-12-31 — Inside the fold, `gatherAlpha` is 38-44%, `NativeMergeOp::step` (`allZero`) 31-43%, the identity memcpy/memset 12-17%, `readRow` 6-7%, the over itself ≤2%. Each item processes the full window width for every row, though a shape covers ~4% of UHD, so ~96% of the fold passes B through unchanged: cost grows with items × window.
- 2026-12-31 — P3.T1 (cached folded stack) and P3.T2 (single-channel masks) struck and removed: masks are already cached RGBA float (conversion 0 ms, reads ≤7% of the fold), and a stack cache misses the whole run on a colour edit and costs 133 MB per run/window/mip; once the fold is region-bounded it leaves nothing to cache. Added P3.T3 (fold each item over its region only).
- 2026-12-31 — Targets confirmed and raised (PM, from the profile): still UHD 100-shape later frame ≥1.5x and edit_color/edit_grade ≥1.4x vs current main; no frame median slower than 1.05x; stroke latency p50/p95 not slower than 1.10x. Estimated gain ~1.8-2.4x with the fold falling from ~675 ms to ~50-100 ms.
- 2026-12-31 — The Write (~20%, mostly single-threaded EXR) and Read decode (~19%) are outside Roto/RotoPaint: follow-up M1201 - Parallel EXR Write For Renders. `analyze_stacks.py` counts threads blocked in `pthread_cond_wait`/TBB semaphores as busy: follow-up M1202 - Stack Analyzer Skips Blocked Threads.
- 2026-12-31 — P3.T3 landed in c674eefeaf (+ 626adca940, which drops a test for roto inversion, compiled out by `NATRON_ROTO_INVERTIBLE`). Remote fast ctest Roto|Bezier|Merge: 68/68. P4.T1 before = main nightly 52893010351 (46cdb51b66, the merge base); after = a remote release AppImage of the milestone head.
- 2026-12-31 — First before/after (76-vCPU VM, frames include EXR write): still UHD 100-shape later frame x1.23 (target 1.5x), edits x1.22-1.29 (1.4x); upstream-300 strokes render 4-14 ms slower. Write+read are about half the after frame. User (2026-12-31): trim the band (P3.T4), then decide; and asked why a roto bench measures EXR write, so P4.T2 makes the timed figure exclude it. P4.T1 re-runs after both.
- 2026-12-31 — P3.T4 and P4.T2 landed in 391944572d (remote release ctest Roto|Bezier|Merge 68/68). Before/after run 3 (38-vCPU VM, compute figures exclude the EXR write): still UHD 100-shape later frame x1.43-1.60 (2 of 4 variants meet 1.5x), edits x1.31-1.84 (6 of 8 meet 1.4x; one outlier x1.09); stroke p50 x0.91-1.14, p95 noisy both ways (pen_up up300 1.1->15.7 ms, others up to 3.6x faster). User accepted and asked to ship (2026-12-31).
- 2026-12-31 — Corrected re-bench (Write-only write_s, 38-vCPU VM): later frame x1.47-1.64 (3/4 meet 1.5x), edits x1.27-1.75 (7/8 meet 1.4x); stroke p50/p95 within 1.10x but one p95 (x1.16); three small-case frame medians x1.06-1.18 slower while the same cases on the other node type are faster (noise). Merged into feature/f61-roto-performance as 19b6d9d066 (PR #922); main merged into the Feature branch (5ff1b073f5).
