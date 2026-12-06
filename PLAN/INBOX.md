## Pending

### 2026-12-06T10:30:00Z — change-request
- refs: M689
- Flaky perf budget: `PhotoFilterPerf.Query100kUnder200ms` (`Tests/PhotoFilter_Test.cpp` ~596, unfiltered 100k query < 500 ms) fails in PR CI's debug build on shared runners — 507 ms on PR #565 (M688), 569.5 ms on PR #572 (M689) — while the same unchanged query runs ~270 ms on other debug runs and the path was confirmed byte-identical. Wall-clock budgets on shared debug runners are noise. Fix in the test: skip the absolute budget in debug builds (or scale it), keep it in release, or compare against a same-run baseline query instead of a fixed ms. Belongs with M764 - Gate Timing Flakes if still open, else a small F45 follow-up.

### 2026-12-06T09:00:00Z — change-request
- refs: M766
- Follow-ups from M766 - Roto Overlay Draw Speed. (1) Adaptive overlay curve density ignores zoom from a downstream linear transform drawn through the GL modelview: under a 2× downstream scale-up, Roto overlay curves get about one point per 8 screen pixels instead of 4. Fold the modelview scale into the pixel size `drawCurvesOverlay` passes to `Bezier::getOverlayPolygons` (needs a viewport accessor in Gui). (2) Two more flaky remote tests: `VolumeRenderCycles.TheStageRateScalesTheVelocity` failed once (run 47614746474) and passed on rerun; `VolumeRenderMoonRay.AnRgbEmissionFieldGlows` hung in MoonRay start-up (`mcrt_computation::Watcher::boot`, phase 'start', 300 s timeout, run 47615702338), the same family as the MoonRay engine hang filed on 2026-12-06T01:20. A third instance: `USDRenderMoonRayDeepTest.DeepMaxSamplesCapsEveryPixel` in M769's debug PR CI (run 47661688877) stalled 150 s in 'render deep' with the execComp process idle (state S, render threads sleeping, no DeepBuffer frames); its in-job rerun passed.

### 2026-12-06T09:00:00Z — change-request
- refs: M637
- Pre-existing GUI failure found while gating M637 - User Knob Property Persistence: `Tests/gui/m114_rebuild_undo.py` fails 9 of 40 (state tuple's first entry, the plugin-params compare, is False after the rebuild and throughout undo/redo), and fails identically on an AppImage without M637 (from-run 47564976232, script at main 4a5962d6ab). Last green 2026-10-24/25. Edit 1 (Blur Size = 7) does land; likely cause (unconfirmed): deleting the current User tab moves Qt to the Info page, whose refresh rewrites the non-persistent, non-undoable `nodeInfos` (`Gui/KnobGuiContainerHelper.cpp` ~1218-1235, `Engine/Node.cpp` ~9274), which `plugin_values` doesn't exclude. Fits M631 - Main GUI Check Failures, or a small new milestone: print the differing keys, then fix test-side (exclude `nodeInfos`/Info knobs) or product-side (don't refresh Info when the deleted tab was current).


### 2026-12-06T02:40:00Z — change-request
- refs: M765, M764
- New milestone, "Per-Node Abort Latency Isolation" (E14; user OK 2026-12-06). `WarpChainAbortLatencyTest`'s per-node tests (Tests/Native/WarpChainAbortLatency_Test.cpp, `measure()`) render with the cache bypassed for the whole chain, because the bypass flag is passed upstream (ParallelRenderArgs.cpp ~503). So the timed and aborted renders recompute every node above the target, and the abort can land in any of them. For STMap, last in the chain, it probably rarely lands in STMap itself. The tests therefore bound "chain up to the node" latency, not the node's own. Goal: each per-node test times and aborts only the target node's own work. Render with the cache on and evict only the target's cached image (or give upstream a pre-rendered cached input), so the abort lands in the target's loops. Keep the 500 ms bound, the mid-render guarantee (retry shorter delays; fail if the render finished first) and the post-abort correctness check, and keep the suite fast in debug under parallel ctest. The in-loop tests that M765 added, which abort at the first unit through AbortPollHook, already isolate their loops, so this is about the timer-based tests only.


### 2026-12-06T02:30:00Z — change-request
- refs: F2
- New milestone, "Stale Hash Gaps In Scene Layer Keys" (E14). Found while fixing an intermittent render race in F2 - Native Shader Networks. A displacement-method edit sometimes rendered the old bump frame. Two causes were fixed on the F2 branch: authoring read the knob's lagging `hasModifications()` flag, now replaced by `KnobI::differsFromDefault()`; and `SceneLayerEmitter::getKey` folded in stale stored hashes of extra hash sources, now refreshed in `getKey`, with `keyStillValid` refusing reuse while any source is stale. Two gaps remain. (1) A window of a few microseconds between a knob's value store and its hash invalidation; checking `KnobContentWrite::isSettled()` in `keyStillValid` would close it, but the check is global and could defeat layer reuse. (2) `NetworkBuilder.cpp` (`appendNodeContentHash`) and `NodeGroup.cpp` ~1776 also fold in stored hashes, so their callers may have the same stale-hash gap. Goal: an edit can never render as if it hadn't happened, without losing memo reuse. Test: repeat the scene-edit golden tests under parallel load, plus deterministic hash-mark hooks like `Node::setHashMarkTraceForTesting`.

### 2026-12-06T01:20:00Z — change-request
- refs: none
- Two flaky tests seen on remote gates on 2026-12-05, neither from the milestone gated. (1) `Backends/NatronUtilityCancelLatency.AStopCutsAHugeMeshsFrameShortWithinTheBound/0` (Cpu): a stop 100 ms into the frame took 505.8 ms against the 500 ms bound (run 47568656749, M258 - MoonRay Deep Output's gate); the other stop points took under 4 ms, so it looks like one slow cancel check on a busy runner. (2) `USDRenderMoonRaySubdivisionTest.ADicingCameraThatMissesTheMeshCoarsensIt`: MoonRay's render thread never finished, watchdog dump after 150 s in phase 'render', abort (run 47572316574, iteration 4 of 10; an earlier gate hit a 300 s ctest timeout on the same test). Both need a milestone: find the cancel check that misses the bound, and why MoonRay's render with a dicing camera that misses the mesh can hang.

### 2026-12-06T00:30:00Z — change-request
- refs: M689
- Pre-existing defect found while building M689 - Photo Batch Export Presets: `ProcessHandler` starts a background render with the writer's script name (`-w <name>`), so a Write node inside a group can't be rendered as a background process. Affects every background-render caller, not only photo export. Needs a small new milestone, or a task in whichever milestone owns render scheduling (M601 - Every Render A Scheduler Task area): pass the writer's fully qualified name and resolve it in the render process; check: a project whose only Write sits inside a Group renders in the background.

### 2026-12-05T23:40:00Z — change-request
- refs: M542
- Follow-up deferred from M542 - PyroSolver Node And Sourcing's review (PR #571), for F35 - Pyro (fits M548 - Pyro Quick Setups And Checkpoints or a small new member): the timeline cache line and the viewer's solved-frame display only look at `GeoSolverEnd` (`Gui/TimeLineGui.cpp`, `Gui/ViewerTab.cpp`), so `PyroSolver`'s cached frames don't show on the timeline. Generalise them over the shared `GeoSolverWalk` helper (Engine/Nodes/Loop/GeoSolverWalk.h, extracted in M542) or a solver-cache interface both nodes implement; check: play a PyroSolver 1–24 and the timeline shows frames 1–24 cached, an edit clears them.


### 2026-12-05T23:00:00Z — info
- refs: M508
- Re-filed by /cat-plan from a 20:30 change-request ("Dope Sheet Adds Roto Shapes Incrementally"), which duplicates M508 - Incremental Roto Dope Sheet Rows. An extra repro for its gate: M766 - Roto Overlay Draw Speed's GUI test, building 500 shapes with the Roto's settings panel open, saw `DopeSheet::onCurveContextItemsChanged` (`Gui/DopeSheet.cpp` ~1350) call `DSNode::rebuildItemRows` (~2310–2409) per new shape, deleting and recreating every row and reconnecting signals, with a cleanup loop searching the full row list per entry: at least quadratic, about 381 squares in 10 minutes under Xvfb. Useful check: adding the 500th shape to a 499-shape Roto with its panel open costs about the same as adding the first.

### 2026-12-05T22:30:00Z — change-request
- refs: M437
- Follow-ups deferred from M437 - CardProject25D's review (PR #570), for a new F25 milestone "CardProject25D Follow-ups": (1) the GPU single-map lens path still falls back to CPU: solve the inverse on the CPU from the existing cache, upload it as a 2-component offsets field to the existing map binding, and add a GPU parity test recorded in the published image; (2) no test drives a held-frame edit through the live viewer: add an `m437_cardproject25d.py` roto-hold step that drags a control point at the pan frame and asserts the Bezier keyframe lands at the projection frame; (3) mouse clicks on a held node's viewer-toolbar buttons (e.g. set-keyframe) still act at the timeline frame while keyboard shortcuts act at the held frame: route the toolbar button actions through the viewer's resolved placement for that node.

### 2026-12-06T00:30:00Z — change-request
- refs: none
- Follow-up (from M409 - Particle GPU Path): pipeline warm-up in the GPU framework. lavapipe (CI) and possibly real drivers compile a compute pipeline at its first submit, inside `GpuRecordContext::submitAndWait`'s 30 s device timeout. A large kernel (PopCollide's before it was slimmed) timed out on first use and silently fell back to the CPU. Proposal: create/compile pipelines ahead of the first timed submit (or exclude pipeline creation from the timeout, or give the first submit of a pipeline a longer limit), so a big kernel never fails or falls back on its first frame. Engine-wide `Engine/Gpu` change; affects every kernel.

### 2026-12-06T02:19:38Z — change-request
- from: natron-executor-networked-1
- refs: M478
- body: New milestone "Lens Focus Groups And Breathing" (E24, after M478 - Cinema And Vintage Lens Prescriptions). Traced lenses currently focus by shifting the image plane only, so focus breathing and close-focus behaviour of real lenses (moving inner/floating groups, front-anamorphic focusing cylinders that keep X and Y focus together) are not modelled; M478's anamorphic reconstructions show an X/Y focus split at close focus as a result. Goal: support multi-position focus in prescriptions (the patent tables' variable gaps per focus distance, as in the Leitz Prime and Master Prime examples, and Zemax multi-configuration focus) in Engine/Optics, the bundled lens format/converter, the lens tables and ZDefocus's focus control, so breathing and close-focus aberrations follow the real design. User asked for this follow-up on 2026-12-05.

### 2026-12-05T23:59:00-05:00 — change-request
- refs: none
- New E2 milestone, suggested name "GUI Watchdog Native Stacks": when the GUI-test watchdog (Tests/gui/guitest.py / run-gui-test.sh) times out, it records only Python faulthandler stacks, so a hang inside a C++ call (a modal dialog, a blocking quit) can't be told apart from a deadlock. Also record the active modal widget (QApplication.activeModalWidget() title/text) and, where available, native stacks (eu-stack or gdb batch) of the Natron process. Found in M631 - Main GUI Check Failures, where m275's hang at app.resetProject() had to be diagnosed by inference.
