# M1225 - Viewer Survives Oversized Storm Draws

Member of F60 - 3D Viewer Performance Follow-ups: branches off and merges into `feature/f60-3d-viewer-performance-follow-ups` (PLAN-FORMAT §9b). Epic: E30. Follow-up from M798 - Forest Scale Viewer Benchmark (`tools/bench/forest/REPORT.md` on `milestone/m798-forest-scale-viewer-benchmark`; VM runs 2 and 3, RTX 3090). The viewer never presents an empty Storm image without saying so, and never hands the GPU a draw it cannot finish. First measure where Storm fails. Then detect a failed frame, report it in `natronSceneError` and node status, and rebuild Storm so later frames and modes draw. Then prevent the oversized draw: split it if the limit is per draw, or refuse it with an explicit error if the limit is per frame. The user holds M798 until this lands, then re-runs the forest.

## Scope

**In:**
- A VM threshold sweep, and a Decision on per-draw vs per-frame.
- Checks on GPU query results and the GL error/reset state for each frame, including the unsigned timer wrap at `Gui/SceneViewport.cpp:1582-1584`.
- Reporting a failed frame, rebuilding the engine and render context, and a guard against fail-rebuild loops.
- Splitting or refusing oversized draws, with gtests, an Xvfb GL test and a VM check.

**Out:**
- The budget counting render purpose (M1226 - Budget Counts Shown Purposes).
- Storm drawing only the budget (M1209 - Storm Draws Only The Budget).
- The forest re-run and its report (M798).
- Any `tools/bench/forest/` change in this diff.
- Reading dmesg or Xid inside Natron.
- Progressive multi-frame Full drawing.

**Edge cases:**
- A poisoned frame can look valid. Run 2's timing Full read a plausible 10.3 ms for an empty image, so the checks catch errors, resets and invalid queries, and P3 alone covers silent drops.
- A failure repeats on the same draw state. Hold Storm for that state instead of rebuilding every frame, and draw again once the draw mode, load set, stage or renderer changes.
- A real GPU reset loses the render context (`SceneViewport.cpp:18268`, `18758-18767`), not just the engine. Recreate it.
- GPU timers only run under `NATRON_BUDGET_PROFILE`. Release builds rely on the reset status, `glGetError` and the fence.
- dmesg may be unreadable on Vast (`run_forest_bench.sh:310-313` writes "dmesg not readable"). The robust-context reset status from P2 then answers "reset or silent" at P3.T4.

**Assumptions:**
- Storm's draw command uses `baseInstance` as the item index (`hdSt/pipelineDrawBatch.cpp:688`), so splitting inside Storm would mean patching pxr. Splitting goes in Natron's scene index instead.
- All share-group contexts can take `ResetNotification` without context creation failing on Mesa or NVIDIA.
- The viewer has a route to the source node's status. If none exists, a new E14 stub gets filed.

## Phase 1225.1: Measure

- [x] M1225.P1.T1 — Run the threshold sweep on a cloud RTX 3090
  - files: none committed. Recipe and outputs go in `.local/tmp/m1225-sweep/` and `.local/vast/runs/m1225-*`.
  - approach: Use the cloud-gpu skill, one VM, queued. Run M798's bench scripts from `.worktrees/m798` pinned at `b09e59ebcf` against the current F60 release AppImage; the bench is not copied into M1225. For each point, run `make_forest.py` then `run_forest_bench.sh --host --modes full` in its own Natron process, followed by a separate `--modes bbox` process to see whether the damage outlasts the process. Points: `--instances` 1000, 10000 and 100000 at the default 1M triangles per tree; `1000000 --tris-per-tree 10000`; `10000 --tris-per-tree 1000000`; plus a pair between the first passing and first failing points. Capture the screenshot, guard record, `<result>.xid.txt`, and `nvidia-smi -q` before and after each point.
  - verify: every point has a jsonl record, a screenshot and an xid or "not readable" file; the run log shows one process per point.
  - size: M
- [x] M1225.P1.T2 — Classify the failure and record the threshold
  - files: `.plan` M1225 `## Decisions`; a note in `.local/tmp/m1225-sweep/FINDINGS.md`
  - approach: From T1, bracket the failing instances × triangles. Decide whether the failure tracks triangles per draw item (a 1M × 10k pass beside a 10k × 1M fail) or per frame. Say whether it is a reset/watchdog (Xid, or a later process damaged) or a silent drop. Pick P3.T2 or P3.T3 and record the per-draw or per-frame limit with its margin.
  - verify: the Decision cites each point's result and names the P3 branch.
  - size: M

## Phase 1225.2: Detect and recover

- [ ] M1225.P2.T1 — Pure checks for Storm frame validity; fix the timer wrap
  - files: `Gui/SceneDrawTiming.{h,cpp}` (or a new `Gui/StormFrameCheck.{h,cpp}`), `Gui/SceneViewport.cpp:1565-1590`, `Tests/StormFrameCheck_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: One pure function takes the GPU timestamp pairs, `count_hydraItemsDrawn` against the instances submitted, the GL error codes and the reset status, and returns a verdict with a reason. A pair is invalid when end < begin, a stamp is zero, or the span is over 1e6 ms; the counter is invalid at ≥ 2^32 or above the submitted total. `collect()` stops sinking `double(end - begin)` for invalid pairs. The run-3 value of ~1.85×10^11 ms per read is a 2^64 ns wrap spread over the orbit.
  - verify: gtest cases for each invalid and valid case, with no `GTEST_SKIP`; ctest.
  - size: M
- [ ] M1225.P2.T2 — Robust contexts, and a check after each Storm render
  - files: `Gui/GuiGLRequirements.cpp:130-170`, `Gui/SceneViewport.cpp` (render thread around `18758` and the engine `Render` call)
  - approach: Request `QSurfaceFormat::ResetNotification` when GL_KHR or GL_ARB robustness exists; the render context already copies `share->format()`. After each Storm render, read `glGetGraphicsResetStatus`, `glGetError` (OUT_OF_MEMORY, CONTEXT_LOST) and, when profiling, the T1 verdict. Wait on a fence with M509's cancel-aware wait instead of blocking the UI. Record a failure for P2.T3.
  - verify: `Tests/gui/run-gl-tests.sh` under Xvfb passes, including `m172_gl_context_loss.py` and `gl_context_refusal.py`; `GuiGLRequirements_Test` passes.
  - size: L
- [ ] M1225.P2.T3 — Report a failed frame and rebuild Storm without a loop
  - files: `Gui/SceneViewport.cpp` (`discardFailedEngine` at 3797, `takeRenderError` use at 27011, `releaseEngineGL(true)` at 18885), `Gui/SceneViewport.h`, `Tests/SceneViewport_Test.cpp`
  - approach: A failed verdict calls `discardFailedEngine`, which sets the message and `natronSceneError` and clears the AOV frame so no stale or empty image is shown as valid. A reset also drops and recreates `renderContext`. Node status on the source node; no toast. Hold Storm for the failed draw state until that state changes. Add a test-only env hook that fails the next frame.
  - verify: a gtest of the hold/retry state machine; ctest.
  - size: L
- [ ] M1225.P2.T4 — Xvfb GL test for a large instancer and for recovery
  - files: `Tests/gui/m1225_storm_frame_failure.py`
  - approach: Build a PointInstancer stage inside the test (like `scene_draw_instances.py`), with 10^5 instances and ~2×10^7 triangles, which llvmpipe draws. Fail if Full draws nothing or BBox-after-Full counters are garbage. With the hook: the error is shown, `natronSceneEngineCount` goes up by one, and the next mode draws with the error cleared.
  - verify: passes under `run-gl-tests.sh` locally and in the gate.
  - size: M

## Phase 1225.3: Prevent

- [ ] M1225.P3.T1 — Estimate triangles per draw item and per frame
  - files: `Gui/SceneDrawFilter.{h,cpp}`, `Tests/SceneDrawFilter_Test.cpp`
  - approach: For each instancer prototype, instances × prototype triangles, summed over the frame, read from the filter's existing scene data. This is a pure function.
  - verify: gtest on synthetic instancer descriptions.
  - size: M
- [ ] M1225.P3.T2 — (if P1 says per draw) Split oversized instancers in the scene index
  - files: `Gui/SceneDrawFilter.cpp`, pick/selection mapping in `Gui/SceneViewport.cpp`, `Tests/SceneDrawFilter_Test.cpp`
  - approach: Split an instancer over the limit into child instancers of ≤ K instances each, keeping the original instance ids so pick, selection and highlight still resolve. The data drawn stays exact.
  - verify: gtests for the split and for mapping ids back; `scene_draw_instances.py` and `scene_armed_pick.py` pass.
  - size: L
- [ ] M1225.P3.T3 — (if P1 says per frame) Refuse an over-limit Full frame with an explicit error
  - files: `Gui/SceneViewport.cpp`, the Preferences setting file, `Tests/SceneViewport_Test.cpp`
  - approach: Before the render, if the P3.T1 estimate is over the limit (a setting defaulted from P1), don't submit. The error names the prims and the count; the rest of the scene draws, with bounding boxes in place of the refused prims (user, 2027-01-02).
  - verify: a gtest of the refusal decision; ctest.
  - size: M
- [ ] M1225.P3.T4 — VM verification on the M1225 AppImage
  - files: none committed (`.local/vast/runs/m1225-verify-*`)
  - approach: Re-run T1's points. Each is either a correct draw (trees and terrain visible, guard passes, no Xid) or the explicit error, and the BBox after it in the same process draws with sane counters. No timing lines.
  - verify: a results table recorded in `## Decisions`.
  - size: M

**Verification gate:** new gtests and ctest pass; `Tests/gui/run-gl-tests.sh` passes under Xvfb, including `m1225_storm_frame_failure.py` and `m172_gl_context_loss.py`; a remote gate with `--tests --gui` is green; the P3.T4 VM table shows no point with an empty image and no error, and no point damaging a later mode (correctness only, no GPU timing); PR CI is green.

## Decisions
- 2027-01-02 — User: the threshold sweep runs on the cloud RTX 3090 only (no N100 points). If the limit is per frame, Full may refuse an over-limit frame against a Preferences triangle limit defaulted from the sweep. A refused draw shows the rest of the scene plus bounding boxes for the refused prims, with an error naming them.
- 2027-01-02 — P1.T1 sweep (RTX 3090, .local/vast/runs/m1225-20270102T061752Z): 1e9 triangles draw (1.7 fps, ~0.58 s/frame); 1e10 and 1e11 fail with NVIDIA Xid 109 CTX SWITCH TIMEOUT (channel reset, VRAM 0.6-0.8 GB), including a false pass at 1M x 10k; later processes unaffected. Storm submits all 30 tree items in one multi-draw-indirect batch, so this run cannot separate a per-item from a per-batch limit (splitting only helps per item). P1.T2 needs a follow-up sweep varying prototypes (.local/tmp/m1225-sweep/FINDINGS.md). P2 proceeds in parallel: detection must use robust-context reset status, not the bench's value guards.
- 2027-01-02 — P1.T2 sweep 2 (RTX 3090, .local/vast/runs/m1225-20270102T065033Z): the limit is per draw item, not per frame or batch. Every point draws with no Xid: 1e9 tris as 4, 2 or 1 prototypes; 2e9, 3e9 and 5e9 tris with 10 prototypes (5e8 tris per item, 0.35 fps); and 1e10 tris with 100 prototypes (1e8 per item) as 1M x 10k and 100k x 100k (0.17-0.18 fps), in the same 3 batches sweep 1 used. Sweep 1's 1e10 failures put 1e9 tris in each item. So a 3090 fails between 5e8 and 1e9 tris per item, with the same 1e10-tri frame surviving when split finer. Branch: P3.T2 (split), not P3.T3. Split target: at most 2e7 tris per draw item, 25x under the largest passing item, so GPUs ~10x slower with shorter hang checks keep margin; draw items cost little. P3.T3 is not needed for survival and stays unchecked as not taken.
- 2027-01-02 — P2 gate (run 53264308306): gtests 7/7, m172_gl_context_loss passes; m1225_storm_frame_failure's one failure was the test stage's unauthored metersPerUnit (fixed in the script). gl_context_refusal.py only runs through its wrapper; run locally under Xvfb, the compatibility refusal passes, and the core-profile refusal fails on the F60 base too (M1226 AppImage), so it predates this milestone: follow-up M1233 - Core Profile GL Refusal Works. Dropped from this milestone's --gui gate list.
