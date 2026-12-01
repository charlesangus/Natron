## Pending

### 2026-11-30 — change-request — USDRender spec-AOV self-deadlock (USDRenderNodeTest "flake")
- refs: M650 (found in its PR CI), none
- from: bosley-executor

Not a flake: a real re-entrant deadlock in main's USDRender. PR #417's debug ctest timed out in `USDRenderNodeTest.MetadataNamesInstancerPrototypesAndSkipsGuides` (passed on retry). The watchdog stack (run 46375451191, job 141706420696) shows the main thread blocked forever in `std::mutex::lock` inside `USDRender::clearSpecAovs()`, reached as: `USDRender::specAovs()` (holds the spec-AOV mutex) → `EffectInstance::getHash()` → `Node::getContentHash()` → `refreshDirtyHashes()` → `recomputeHashIfDirty()` → `USDRender::onNodeHashChanged()` → `clearSpecAovs()` → lock the same non-recursive mutex. Path: `Node::connectInput` → `refreshAllInputRelatedData` → `registerProducedLayers` → `getComponentsNeededAndProduced`. It only fires when the node hash is dirty at the moment specAovs reads it, hence intermittent; the GUI can hit it the same way (connecting an input to a USDRender) and hang. Fix: read the hash before taking the lock (or invalidate without locking from the hash callback, e.g. a generation counter), and add a regression test that connects an input while the hash is dirty. **Update 2026-11-30: fixed on M650's branch (91a80c5e5b, user decision) — drop this entry once M650 merges.** Small bug-fix milestone under the render/USD epic; also the "USDRenderNodeTest segfault in the legacy leg" noted in M423's Decisions (2026-11-20) may be related.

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

### 2026-12-01T03:45:00Z — change-request — Cycles engine construction segfaults intermittently in debug ctest
- refs: none
- from: bosley-executor-2 (seen on PR CI for M362 - Geometry Operators II and M413 - Geometry Modeling Ops; neither touches Hydra)

`ProgressiveRenderTest.ThePrimsSettingsAreTheEnginesAndTheCapAppliesOverThem` and `CyclesLightLevels.MatchedLevelsAgreeWithStormAndMoonRay` segfault inside `UsdImagingGLEngine::_CreateSceneIndexChainAndRenderer` (libusd_usdImagingGL +0x2d198) when a Cycles engine is built (`Engine/Nodes/Scene/HydraRenderImpl.cpp` `newEngine` ~841–879, inside `CyclesAovs::withSubdivision`/`withThreadBudget`'s task arena). Intermittent: passes on some runs of the same tree. Appeared after main's M650 - Delegate Preview Surface Refraction moved `NATRON_CYCLES_COMMIT` (e3ee3dca → f8b0523f, new dev image). Candidate race: Natron's scene-index registrations (`std::call_once` in CyclesAovs.cpp:609, MoonRayAovs.cpp:149, LiveTextureSceneIndex.cpp:472, SceneDrawFilter.cpp:359, StormTextureBudget.cpp:808, StormPtexBindingFilter.cpp:356, StormAddedPrimDedupe.cpp:133, and `SceneDrawFilter::registerForAllRenderers()` at HydraRenderImpl.cpp:852) can run while another thread builds an engine reading the unlocked `HdSceneIndexPluginRegistry`. Suggested milestone: symbolise +0x2d198 against the image's usdImagingGL (addr2line), hoist every scene-index registration into one process-start init, and repeat-test the two cases on the new image.

### 2026-12-01T05:00:00Z — change-request — Geometry file reader doesn't validate packed-detail references
- refs: M634
- from: bosley-executor (M634 - VDB Grids In Geometry Cache review)

The GeoFileFormat reader now validates `vdbGrid` references (M634), but packed-detail references (`kGeoPackedDetailAttr`) are still unchecked. They predate M634. A corrupt file with an out-of-range or wrong-typed packed-detail index can load into a detail that later fails or misbehaves. Validate them on read the way `checkGridRefs` does: missing, wrong type, or out of range raises GeoFileError naming the record. Add corruption tests. Small; any geometry-format milestone.

### 2026-12-01T06:00:00Z — change-request — Viewer renders after the UI context is gone; scheduler start window
- refs: M514
- from: bosley-executor (found fixing SchedulerAbortLatency on M514)

1. `ViewerInstance.cpp` has about 25 unguarded `_imp->uiContext->` uses that assume the UI context outlives renders. A render still preparing a frame when the context is cleared, for example at teardown, dereferences null and segfaults. Guard these, or stop renders before the context goes.
2. `GenericSchedulerThread::run()` has a small window between taking a queued task and marking itself active. A stop arriving in that window sees "not working" and is missed. Mark the thread active under `enqueuedTasksMutex`. M514 fixed the larger race, where a restart queued during an abort survived a stop.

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

### 2026-12-01T15:10:00Z — change-request — Flaky NatronUtilityRaster.PassesBatchedIntoOneSubmissionDrawWhatPassesWaitedForDraw
- refs: M514
- from: bosley-executor-2 (seen in M414 - Geometry Advanced Modeling's PR CI, run 46647441837; unrelated to the diff)

`Tests/Scene/NatronUtilityRaster_Test.cpp:2080` (from M514 - Utility Raster Mode): `executor.batchesJoined()` stayed at 5 when it should have increased, under the `interactive` trace. The test depends on timing: passes only join a batch if they arrive while one is open, and a loaded llvmpipe runner (the same job's watchdog showed a 225 s pipeline compile) can miss that window. Make the join deterministic, for example by holding the batch open with a test hook until the waiting passes are queued. Don't just retry it.

### 2026-12-01T15:10:00Z — change-request — Flaky USDRenderNodeTest.ACameraOnlyEditFindsTheSettingsSummaryWithoutEvaluatingTheScene
- refs: M650, M365
- from: bosley-executor-2 (seen in M416 - Geometry Deformers And Time's PR CI, run 46656182588; failed again on ctest's rerun in the same job; passed in M414's run; M416 touches nothing under USD)

`Tests/Scene/USDRender_Test.cpp:1037-1038`: `settingsSummaryEvaluationCount()` was 28 against an expected 27, and `settingsSummaryReadCount()` was 19 against 18. A stray evaluation counts toward the totals, probably a background or secondary-thread evaluation (or a previous test's late work) landing between the baseline and the check. Find where the extra evaluation comes from. Then either make the test wait for the node to be idle before taking the baseline, or count only the evaluations that the edit caused.

### 2026-12-01T15:15:00Z — change-request — Intermittent USDRenderStormTest and NatronUtilityCancelLatency failures
- refs: F21 member gates (M362, M413, M414, M416)
- from: bosley-executor-2

Two more tests failed now and then in F21 member gates' debug ctest, unrelated to the diffs, and passed on rerun. They are not in the Cycles engine-construction entry above:
- `USDRenderStormTest` crashed during a Hydra render. It may share the root cause with the engine-construction segfault; check that entry's fix against it first.
- `NatronUtilityCancelLatency` missed its cancel-latency bound on a loaded runner, the same pattern as `SchedulerAbortLatency`. Make the bound deterministic, for example by measuring the time from cancel to the next check rather than wall time, or by giving debug CI a calibrated margin.
