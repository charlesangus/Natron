## Pending

### 2026-12-02T19:00:00Z — change-request — Flaky ProgressiveRenderTest.AMoonRayRenderShowsItsImagesBetweenSampleCounts
- refs: M678
- from: bosley-executor-2 (seen on M708 - Viewer Renders Without UI Context's gate 2, run 46926635545; passed on ctest's rerun)

`Tests/Scene/ProgressiveRender_Test.cpp:2462`: `waitUntil(sameCount() >= kFrames, "three frames of one sample count")` timed out after 120 s (also a failure at :618). The MoonRay progressive render never published three frames at one sample count. Possibly the same MoonRay stall as M678 - MoonRay Hang And SceneWorker Threads; fold it in there or fix on its own. Don't loosen the wait. Diagnosis (2026-12-02, also seen in M708 PR CI run 46951160064): not a stall — the render ends `converged 1, samples 2 of 2, restarts 1, frames 3, error ''`. MoonRay publishes at most 12 frames/s (`MoonRaySettings.cpp:222`) and the 32x32, 2-thread render can converge before a third frame at one sample count (`moonRaySamplesOf` reads 1 until done). Fix in the test: make the render reliably outlast three frame intervals (larger image or a higher `maxFps` in the test settings), not a longer wait.

### 2026-12-02T18:00:00Z — change-request — Scheduler task stranded when an abort lands as the thread goes idle
- refs: M703
- from: bosley-executor-2 (found fixing M703 - Writer Cancel Before Start review round 1)

In `GenericSchedulerThread::run()`, an abort can land after the thread has decided to go idle but before it writes the idle state. A task queued in that window goes into `queuedTaskWhileProcessingAbort`, and the next reset only moves that queue back when the state is Aborted, so the task is stranded until a later abort moves it (a writer render that never starts). Pre-existing; make the idle transition and the abort-queue hand-back atomic, with a stop-window test. Small, E14.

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

### 2026-12-01T11:54:32Z — change-request
- refs: M561
- Deferred from M561 - Live Session Personal Viewers review (PR #439, round 1): two personal viewers can be placed on the same spot when two users join within one round trip, because each client computes placement from its own view of the graph. Finding: Engine/LiveSession/SessionPersonalViewer.cpp:170 — Personal-viewer placement is computed independently from each client's snapshot. Two clients joining before either creation reaches the other both place their viewers beside the same right-most viewer; the host accepts both recorded positions, leaving overlapping personal viewers.. Fix options: the host rewrites accepted CreateNode positions for personal viewers, or the host creates clients' viewers (contradicts the M561 decision that clients find or create their own). Small follow-up under F5 - Live Sessions V1.

### 2026-12-01T13:41:35Z — change-request
- refs: M314
- Follow-up from M314 - Paint-Through Inputs gate: Tests/gui/m314_paint_through.py waits for a Camera-mode sweep to land by watching bakeGeneration stay unchanged for 5 s (a heuristic; queued strokes replay over many bakes). Expose a deterministic paint-idle signal from USDTexturePaint (e.g. a viewport/Python property "no strokes pending, no bake in flight") and switch the GUI scripts (m314, m53, m315) to wait on it. Small, under F11 - Texture Painting.

### 2026-12-01T14:06:19Z — change-request
- refs: M314
- Follow-up from M314 - Paint-Through Inputs: in USDTexturePaint::enqueueDirectPaint a failed or cancelled Direct paint (ok == false) does not reschedule the catch-up, so strokes replayed during it wait for the next significant evaluate. Reschedule the catch-up on failure/cancel, with a test. Small, under F11 - Texture Painting.


### 2026-12-01T23:40:00Z — change-request — USDGeoModify GUI script drives the GeoTransform handle
- refs: none
- from: natron-executor-4 (deferred from M612 - USDGeoModify Node review round 1, PR #463)

Once F40 - 3D Viewer Tools (with M604 - GeoTransform Viewer Handles) and F42 - Geometry USD Bridge Controls are both on main, change `Tests/gui/m612_usdgeomodify.py` to move the inner GeoTransform by dragging its viewer handle (model on `m604_geo_handles.py`) instead of setting translate through the knob, keeping the knob check. Small follow-up task; depends on F40 and F42 landing.

### 2026-12-01T23:30:00Z — change-request — USDVolume Level-Set Isosurface Display

New milestone in F22 - Native VDB (after F1 lands on main): level-set fields read by USDVolume (and any UsdVolVolume whose OpenVDBAsset `fieldClass` is `levelSet`) display in the viewer as an isosurface mesh, the same mesher, cache and async path F22 adds for native VDB prims. Needs a viewer-side loader for the field's grid (from `filePath` + `fieldName`, honouring time-sampled paths for sequences). Viewer-only; renders unchanged. User decision 2026-12-01 ("Isosurface mesh").

### 2026-12-02T17:10:00Z — bug — Remote Build Dispatch Lookup Gives Up Too Early

`tools/ci/remote/build.sh` waits a hard-coded 300 s (`FIND_TIMEOUT_SECS`, line 109) for the dispatched remote-build.yml run to appear. On 2026-12-02 under load, three dispatches (F22 #518cffd6, #ec320bd1; M354 #edf17761) appeared 5–6 min later and ran, but build.sh had already exited "no run with token … appeared", so the gate reported failure with stale local results and a relaunch started a duplicate run. Fix: make the wait longer (e.g. 900 s) and overridable by env, and on timeout print the token so the run can be adopted; ideally a `--attach <run-id>` mode that collects an existing run's ctest/GUI/goldens results.
