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
- from: bosley-executor (M514 - Utility Raster Mode UAT, user 2026-11-30: approved as-is, motion blur as a follow-up)

New milestone, E19: "Utility Raster Motion Blur". Utility raster mode's motion blur renders one full pass per time sample, so cost is linear in samples: fine at 1, slow at the 32 fast-moving objects need. Investigate and implement what real-time engines do. Options:
- a per-pixel motion-vector pass with a velocity reconstruction filter, the tile-max and neighbour-max approach;
- a hybrid: a few true time samples (2–4), each blurred by the reconstruction filter over its sub-interval;
- per-object adaptive sample counts by screen-space velocity, so static and slow objects take one sample;
- emitting a motion-vector AOV for downstream use.

Measure quality against 32-sample ground truth, and cost, before choosing. Depends on M514.
