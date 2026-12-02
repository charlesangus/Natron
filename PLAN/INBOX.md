## Pending

### 2026-12-02T06:30:00Z — change-request — NatronUtilityRaster suite times out on llvmpipe shader compiles
- refs: M514, M697
- from: bosley-executor-2 (M672 - Null-Safe Knob Keyframe Setter, PR CI run 46801361309)

ctest 828 `NatronUtilityRaster` hit its 300 s timeout in PR CI's debug Test leg. The watchdog stack shows the main thread inside `lvp_CreateComputePipelines` → `nir_opt_loop_unroll` (called from `gpu::GpuKernel::createPipeline` via `WavefrontGpu` in `expectUntracedMatchesTraced`). The test was still progressing, not deadlocked: `AnUnlitCardAndCubeDrawUntracedAsTraced` passed after 42 s, and the next test after 21 s. With 26 tests in one ctest entry, a slow runner pushes the whole suite past 300 s. Fix options: split the suite into several ctest entries (as Passes/Support/Fallback already are), raise its TIMEOUT, or share a pipeline cache across the suite's WavefrontGpu instances so each kernel compiles once. Unrelated to M672's change.

### 2026-12-02T04:30:00Z — change-request — m172 GUI script: a floated 2D viewer's host overlay captures blank
- refs: M172
- from: bosley-executor-2 (seen on M699 - Non-Blocking Viewport Engine Build's gates, then reproduced without M699 on the F21 build, run 46806367451)

`Tests/gui/m172_gl_context_loss.py` fails twice, deterministically: `[host-overlay] floated` and `floated-twice` measure 0 text pixels (docked 1496, need 448), and results.txt notes "could not save .../m172-host-overlay-floated.png". Both `widget.grab()` and the screen-grab fallback returned null for the floated 2D `ViewerGL`, so either the floated viewer is zero-size or uninitialised when captured, or it really stops drawing. It reproduces on main's code, with no M699. Find whether the viewer or the script is wrong; viewer and float changes since M172 (M514, F28, M481, F29) are suspects. Small, E10 or E2.

### 2026-12-02T03:00:00Z — change-request — A dimension reading two dimensions of one knob refreshes on only one
- refs: M638
- from: bosley-executor-2 (M638 - Self-Dimension Expression Listeners, review round 1 fixer)

`ListenerDim` holds one `targetDim`/`targetView` per listening dimension, so when an expression reads two dimensions of the same knob, for example `color.b = color.r + color.g` or `x = other.size.getValue(0) * other.size.getValue(1)`, the last registration replaces the first. A change to the other dimension then doesn't refresh the expression. This predates M638 for cross-knob reads, and M638 makes it reachable for self-reads too. Store a set of (dimension, view) targets per listener and refresh on any of them, with a test for both cases. Small, E14.

### 2026-12-02T01:30:00Z — change-request — Utility renderer stop latency over 500 ms under load
- refs: M697
- from: bosley-executor-2 (seen in the M672 - Null-Safe Knob Keyframe Setter gate, run 46781067111; passed on ctest's rerun)

`Backends/NatronUtilityCancelLatency` (`Tests/Scene/NatronUtilityCancel_Test.cpp:547`) failed with the renderer's own measured stop latency (`kUtilityStatStopLatencyMs`, added by M697 - Render Test Determinism) at 509 ms against the 500 ms bound. That number already excludes scheduling delay, so on a loaded runner the Utility renderer really took over 500 ms between the stop request and the stopped frame returning. Find which stage doesn't check for a stop often enough (a long pass, a BVH build, a GPU wait), and make it check. Don't raise the bound. Small, E19 or E2.

### 2026-12-02T00:30:00Z — change-request — Cancel before the writer takes its render
- refs: M698
- from: bosley-executor-2 (M698 - Writer Abort Atomicity)

A writer cancel (progress panel, node abort) that lands after `GenericSchedulerThread::startTask` queues a render but before the scheduler thread takes it doesn't abort that render: `abortThreadedTaskIfWorking` sees the thread idle, and the render then runs in full. Abort the head task not yet taken, so it never starts. Renders queued behind it by the writer's own queue must still run, because they advance through `notifyRenderFinished`. The M697/M698 stop-window hooks make it testable. Small, E14.

### 2026-11-30T00:00:00Z — change-request — Kernel language dict attributes
- refs: none
- from: bosley-executor-2 (M362 - Geometry Operators II, user decision 2026-11-30: `d@` stays out of M362)

New milestone, E9 - USD And 3D: "Kernel Dict Attributes". Give the kernel language a dict type: `d@name` reads/writes of dict attributes (`eGeoStorageDict`, added by M362 - Geometry Operators II), plus core dict functions (keys, has, get/set by key, typed getters). Today kernels refuse to read a dict, naming the attribute, and untouched dicts pass through. Dict programs are CPU-only under M408 - Kernel Language GPU Backend. Depends on M362.

### 2026-11-30T23:30:00Z — change-request — Packed geometry drops Bezier curves on USD export
- refs: none
- from: bosley-executor-2 (found while merging F21 - Geometry Operators into M362 - Geometry Operators II)

On `feature/f21-geometry-operators` (from M420 - Spline Curve Primitive), when `Engine/Nodes/Geometry/GeoUsdConvert.cpp` unpacks packed geometry for export, Bezier primitives inside the packed detail are dropped with the "Packed USD primitives ... dropped" warning, which names the wrong primitive type. Bezier curves inside packed geometry should export as bezier `BasisCurves` like top-level ones (or convert with an accurate message). Small fix; best landed before F21 ships, e.g. as a task in a remaining F21 member such as M413 - Geometry Modeling Ops, or a small new member.

### 2026-11-30T23:59:00Z — change-request — Cheaper motion blur for Utility raster mode
- refs: M514
- from: bosley-executor (M514 - Utility Raster Mode UAT, user 2026-11-30: approved as-is, motion blur as a follow-up; approach chosen by the user 2026-11-30)

New milestone, E19: "Utility Raster Motion Blur". Utility raster mode's motion blur renders one full pass per time sample, so cost is linear in samples. It is fine at 1 sample and slow at the 32 that fast-moving objects need. The blur must be done in the shader so overlapping edges are correct, not as a post effect.

- **Lead option (user): stochastic rasterization.** Draw each moving triangle once as its swept hull over the shutter. Give each pixel sub-sample its own time, using sample-rate shading at 8× or 16× MSAA, so 32 samples take 2–4 passes over moving prims only. The fragment shader tests coverage and computes depth and attributes at that sample's time, so the depth test resolves overlaps per sample. Static prims draw once as usual. Add per-object sample counts by screen-space velocity.
  - References: Akenine-Möller et al. 2007, "Stochastic Rasterization using Time-Continuous Triangles"; McGuire et al. 2010, "Real-Time Stochastic Rasterization on Conventional GPU Architectures".
- **Worth exploring (user): analytic time coverage.** Compute the exact time interval each triangle covers each pixel, keep the intervals in per-pixel lists in the style of order-independent transparency, and resolve visibility by depth over time. This could be exact and free of noise, but per-pixel memory is unbounded and the resolve is complex.
  - Reference: Gribel et al. 2011, "Analytical Motion Blur Rasterization with Compression".
- Out of scope: post-process velocity blur, which cannot get overlaps right. Ray-traced time belongs to the GPU path tracer, not this mode.

Measure quality against 32-sample ground truth, and cost, before committing to an approach. Depends on M514.

### 2026-11-30T23:59:30Z — change-request — Shader Parameter Node
- refs: M621, M352
- from: bosley-executor (M621 - Shader Constant Nodes Decision, user 2026-11-30)

New milestone in F2 - Native Shader Networks, E9: "Shader Parameter Node". A typed Parameter node (float, int, bool, vector, colour, string) for shader networks, authored as a `UsdShadeMaterial` interface input (`inputs:<name>`). Each wired shader input, in any renderer's network, connects to that input. The value is animatable as time samples. A "Show on builder panel" toggle exposes it on the USDMaterialBuilder, sharing M352.P2.T2's promotion path. It declares every shader target and authors nothing renderer-specific. It stays a separate registration from M482 - Geometry VOP Node's kernel Parameter. Start with a Hydra spike confirming that Storm, hdCycles and hdMoonRay resolve interface-input connections. Depends on M352.

### 2026-12-01T03:30:00Z — change-request — Python Effect methods crash on a deleted node
- refs: M516
- from: bosley-executor (found in M516 - Port Groups And Folding's GUI tests)

`Effect::getScriptName()` (`Engine/PyNode.cpp`) dereferences `getInternalNode()` without a null check. The handle keeps only a weak pointer (`NodeWPtr _node`), so calling it on a node deleted by `app.resetProject()` or a project load segfaults Natron (null read at 0x28) instead of raising a Python error. Other `Effect` and `Param` methods likely share the pattern. Every Python binding that resolves the internal node should raise a clear Python exception when the node is gone (see the Shiboken ownership note: return through typesystem inject-code so the error isn't swallowed). Add a test that resets the project and calls methods on a stale handle. Small; any E1 or Python-API milestone, or its own.

### 2026-12-01T05:00:00Z — change-request — Geometry file reader doesn't validate packed-detail references
- refs: M634
- from: bosley-executor (M634 - VDB Grids In Geometry Cache review)

The GeoFileFormat reader now validates `vdbGrid` references (M634), but packed-detail references (`kGeoPackedDetailAttr`) are still unchecked. They predate M634. A corrupt file with an out-of-range or wrong-typed packed-detail index can load into a detail that later fails or misbehaves. Validate them on read the way `checkGridRefs` does: missing, wrong type, or out of range raises GeoFileError naming the record. Add corruption tests. Small; any geometry-format milestone.

### 2026-12-01T06:00:00Z — change-request — Viewer renders after the UI context is gone
- refs: M514
- from: bosley-executor (found fixing SchedulerAbortLatency on M514)

1. `ViewerInstance.cpp` has about 25 unguarded `_imp->uiContext->` uses that assume the UI context outlives renders. A render still preparing a frame when the context is cleared, for example at teardown, dereferences null and segfaults. Guard these, or stop renders before the context goes.
(Item 2, the scheduler start window, moved to M697.P1.T4.)

### 2026-12-01T10:30:00Z — change-request — Flaky VolumeRenderCycles.TheStageRateScalesTheVelocity
- refs: M652, F1
- from: bosley-executor (seen in M348 - Volume Viewer Support's release gate, run 46615902695; passed on ctest's rerun)

`Tests/Scene/VolumeRender_Test.cpp:685` (from M652 - Cycles Shutter Dirtying Without Emulation, on F1): `darkened48Same` came out 4.7e-05 against an expected ~0.081, so the "same seconds at 48 fps blur" render didn't blur at all once. Probably a stale or undirtied Cycles render, or a race in velocity or shutter dirtying. Make it deterministic before F1 ships: find out why one render occasionally comes back unblurred. Don't just loosen the check.

### 2026-12-01T11:54:32Z — change-request
- refs: M561
- Deferred from M561 - Live Session Personal Viewers review (PR #439, round 1): two personal viewers can be placed on the same spot when two users join within one round trip, because each client computes placement from its own view of the graph. Finding: Engine/LiveSession/SessionPersonalViewer.cpp:170 — Personal-viewer placement is computed independently from each client's snapshot. Two clients joining before either creation reaches the other both place their viewers beside the same right-most viewer; the host accepts both recorded positions, leaving overlapping personal viewers.. Fix options: the host rewrites accepted CreateNode positions for personal viewers, or the host creates clients' viewers (contradicts the M561 decision that clients find or create their own). Small follow-up under F5 - Live Sessions V1.

### 2026-12-01T13:41:35Z — change-request
- refs: M314
- Follow-up from M314 - Paint-Through Inputs gate: Tests/gui/m314_paint_through.py waits for a Camera-mode sweep to land by watching bakeGeneration stay unchanged for 5 s (a heuristic; queued strokes replay over many bakes). Expose a deterministic paint-idle signal from USDTexturePaint (e.g. a viewport/Python property "no strokes pending, no bake in flight") and switch the GUI scripts (m314, m53, m315) to wait on it. Small, under F11 - Texture Painting.

### 2026-12-01T14:06:19Z — change-request
- refs: M314
- Follow-up from M314 - Paint-Through Inputs: in USDTexturePaint::enqueueDirectPaint a failed or cancelled Direct paint (ok == false) does not reschedule the catch-up, so strokes replayed during it wait for the next significant evaluate. Reschedule the catch-up on failure/cancel, with a test. Small, under F11 - Texture Painting.


### 2026-12-01T16:05:29Z — change-request
- refs: M430
- Follow-up found in M430 - Viewer 2D/3D Switch: in a narrow 3D viewer pane (~200 px), the top-right "Updating scene" stale cue (SceneStaleCueOverlay, placed by SceneViewport::placeStaleCue) draws over the left-aligned HUD mode line. This predates M430; the cue came from M481 - Viewer Polygon Budgets. Fix: move the cue below the HUD block, or clip it to the free width. Small; no Feature.

### 2026-12-01T21:40:00Z — change-request — Flaky USDRender camera-only-edit test
- refs: none
- from: natron-executor-4 (seen on M21 - Deep Tier-2 Nodes and M624 - Native Geometry Viewer Cutover gates, 2026-12-01)

`USDRenderNodeTest.ACameraOnlyEditFindsTheSettingsSummaryWithoutEvaluatingTheScene` (Tests/Scene/USDRender_Test.cpp:1037-1038) failed on two unrelated lanes' remote gates today and passed on ctest's rerun each time; the failing run also logged "The file's meters per unit is 0.01; the project's is 1. Match Project Units converts it." (Persistent variant). Small bug-fix milestone under the render/USD epic: find the ordering/state dependency and make it deterministic.


Update (bosley-executor-2, 2026-12-02): M697 - Render Test Determinism added a scene-worker settle (`SceneWorker::waitAllIdle`) to the camera-only test, and that test hasn't failed since. A sibling still flakes the same way: `USDRenderNodeTest.ASettingsScopeWithAFileIsEvaluatedOncePerFrame` (`USDRender_Test.cpp:1102`) gave 34 evaluations against 33 expected on the M698 gate (run 46797345929), again with the meters-per-unit message, and passed on rerun. Give every settings-summary counting test in that file the same settle before its baseline and before its check.
### 2026-12-01T23:40:00Z — change-request — USDGeoModify GUI script drives the GeoTransform handle
- refs: none
- from: natron-executor-4 (deferred from M612 - USDGeoModify Node review round 1, PR #463)

Once F40 - 3D Viewer Tools (with M604 - GeoTransform Viewer Handles) and F42 - Geometry USD Bridge Controls are both on main, change `Tests/gui/m612_usdgeomodify.py` to move the inner GeoTransform by dragging its viewer handle (model on `m604_geo_handles.py`) instead of setting translate through the knob, keeping the knob check. Small follow-up task; depends on F40 and F42 landing.

### 2026-12-01T23:30:00Z — change-request — USDVolume Level-Set Isosurface Display

New milestone in F22 - Native VDB (after F1 lands on main): level-set fields read by USDVolume (and any UsdVolVolume whose OpenVDBAsset `fieldClass` is `levelSet`) display in the viewer as an isosurface mesh, the same mesher, cache and async path F22 adds for native VDB prims. Needs a viewer-side loader for the field's grid (from `filePath` + `fieldName`, honouring time-sampled paths for sequences). Viewer-only; renders unchanged. User decision 2026-12-01 ("Isosurface mesh").
