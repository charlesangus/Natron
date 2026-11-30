## Pending

### 2026-11-30 — change-request — Connector goldens for geometry kinds and the rendering-colour edge
- refs: M351
- from: bosley-executor (Codex review r1 on PR #421, deferred)

Tests/gui/graph_connector_goldens.py now has a `kind_geometry` case (GeoPrimitive → GeoSubdivide) but no recorded golden yet (record it in the published image with --record-goldens and commit it). The rendering-colour edge state is still uncovered: holding it still for a comparison needs a small C++ test hook on Edge/NodeGui. Small follow-up under F2 - Native Shader Networks or E9.

### 2026-11-30 — change-request — USDBakeTextures follow-ups from review
- refs: M313
- from: bosley-executor (review r1 on PR #422, deferred)

1. A mesh whose material comes from an ancestor's strongerThanDescendants binding keeps that material after a per-mesh bake: our direct binding can't beat it. Fix needs rewriting/excluding that ancestor binding (as already done for collection bindings) or composing a check.
2. Refactor: share the bake abort adapter and threadCount() across MaterialBake / USDBakeTextures / USDTexturePaint via a common header.
Small follow-up milestone under F11 - Texture Painting.

### 2026-11-30 — change-request — M263 Phase 263.2: keep referenced-names-only, strike the shim tasks
- refs: M263, M266
- from: bosley-executor

M266 - Expression Namespace Spike chose **referenced-names-only** by its rule (uncached shim 1655 ns vs 375 ns per evaluation at N=5000; all six semantics checks pass for every form; table in M266's Decisions). Apply to M263 - Expression Interpreter Overhead: keep M263.P2.T3 (emit the sibling line only for identifiers the expression uses); strike M263.P2.T1 and M263.P2.T2 (native resolver as namespace) with the reason "M266: uncached shim 4.4× slower than referenced-names at N=5000; the native resolver waits for M265 - Native Expression Evaluator". Note the cached shim was within ~130 ns at N=5000, in case the user wants the rule revisited.

### 2026-11-30 — change-request — USDRender spec-AOV self-deadlock (USDRenderNodeTest "flake")
- refs: M650 (found in its PR CI), none
- from: bosley-executor

Not a flake: a real re-entrant deadlock in main's USDRender. PR #417's debug ctest timed out in `USDRenderNodeTest.MetadataNamesInstancerPrototypesAndSkipsGuides` (passed on retry). The watchdog stack (run 46375451191, job 141706420696) shows the main thread blocked forever in `std::mutex::lock` inside `USDRender::clearSpecAovs()`, reached as: `USDRender::specAovs()` (holds the spec-AOV mutex) → `EffectInstance::getHash()` → `Node::getContentHash()` → `refreshDirtyHashes()` → `recomputeHashIfDirty()` → `USDRender::onNodeHashChanged()` → `clearSpecAovs()` → lock the same non-recursive mutex. Path: `Node::connectInput` → `refreshAllInputRelatedData` → `registerProducedLayers` → `getComponentsNeededAndProduced`. It only fires when the node hash is dirty at the moment specAovs reads it, hence intermittent; the GUI can hit it the same way (connecting an input to a USDRender) and hang. Fix: read the hash before taking the lock (or invalidate without locking from the hash callback, e.g. a generation counter), and add a regression test that connects an input while the hash is dirty. **Update 2026-11-30: fixed on M650's branch (91a80c5e5b, user decision) — drop this entry once M650 merges.** Small bug-fix milestone under the render/USD epic; also the "USDRenderNodeTest segfault in the legacy leg" noted in M423's Decisions (2026-11-20) may be related.

### 2026-11-30 — change-request — Natron Utility CPU path-tracing is very slow in debug builds
- refs: M650
- from: bosley-executor

USDRenderUtilityPreviewRefractionTest renders 32×32 at 64 samples (ray depth 4, refraction depth 4) on the CPU Utility delegate and takes ~60-75 s per render in the debug PR CI build (watchdog shows the time in the wavefront workers' utilityShadeSurface). That's ~1 ms per sample path — worth profiling (debug asserts in hot loops? per-sample allocations?) and, if justified, making the CPU shade path cheaper; the M650 tests were split into one suite each as a stopgap.

### 2026-11-30 — change-request — MoonRay render hangs intermittently in USDRenderMoonRaySubdivisionTest
- refs: M460 (seen in its PR CI), none
- from: bosley-executor

PR #423's debug ctest timed out `USDRenderMoonRaySubdivisionTest.ForcePolygonGatesTheScheme` at 300 s (passed in 13.5 s on ctest's retry). Watchdog stack (run 46433068192, job 141904327349): the test thread waits forever in `RenderThread::runAndWait` ← `HydraRender::render` ← `USDRender::render`, i.e. the hdMoonray/Arras render never signals completion. Likely the same class as the arras orphaned-process / "Waiting for engine" issues fixed earlier (openmoonray d169038). Needs: a bounded wait with a clear error instead of hanging, and finding why the engine sometimes never completes (capture the mcrt/arras logs on timeout). Not caused by M460's deep changes as far as the stack shows (no deep output in that test).

### 2026-11-30 — change-request — Viewer polygon budget: orbit frame rate and Island stall/apply time
- refs: M481
- from: bosley-executor (user: merge M481, follow up)

budget_orbit on a cloud RTX 3090 with the default 20M budget (results .local/vast/runs/cloud-gpu-20261130T153146Z): the city scene (5.6M polys, nothing demoted) orbits at 18 fps; Island (13.8 billion polys counted, 19.9M drawn) stalls 110-127 ms per camera stop, orbits at 10.7 fps, and the budget takes ~9.5 s to apply after a stop. M481's gate wanted ≥30 fps orbit and ≤100 ms stall. New milestone: profile the Storm draw of budgeted scenes (instancing, budget boxes draw cost, whether 20M is a sane default for 30 fps on this class of GPU and on modest GPUs), cut the per-stop main-thread stall below 100 ms, and bring the apply time down (the remaining O(scene) paths noted in M481's Decisions: held-box rebuild, applyBudget at a stop, SceneGraphModel::refresh per chunk). Re-run budget_orbit (build/vast-logs/m481-orbit.sh) as its gate.

### 2026-11-30 — change-request — SceneWorker::post spawns a thread per call; segfault creating one (same MoonRay subdivision suite)
- refs: F28 (seen in PR #395 CI), none
- from: bosley-executor

Same suite as the MoonRay hang entry above, different symptom: PR #395 (F28 - Colour Warp, unrelated) debug ctest crashed `USDRenderMoonRaySubdivisionTest.MeshResolutionPrimvarOverridesOneMesh` with SIGSEGV in `memset` ← `_dl_allocate_tls_init` ← `std::thread::thread` ← `Natron::SceneWorker::post` ← `USDRender::postSettingsRead` ← `USDRender::getSettingsSummary` ← `outputFormat` ← `getPreferredMetadataAt` ← `refreshAllInputRelatedData` (run 46433071321, job 141954464768; passed on retry). A crash allocating a new thread's TLS points at thread exhaustion: SceneWorker::post appears to start a std::thread per call, and metadata refreshes call it often (and the MoonRay render hang may leave threads parked). **Correction 2026-11-30:** SceneWorker keeps one thread per worker and already coalesces posts (SceneNodeAuthoring.cpp:599); the unguarded std::thread creation (~:640) can throw, and exhaustion would come from many live scene nodes each holding a worker. Fix together with the hang entry: guard thread creation, consider a shared bounded pool instead of a thread per worker, coalesce repeated settings reads, and check for leaked threads after the subdivision suite.
