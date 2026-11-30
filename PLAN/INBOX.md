## Pending

### 2026-11-30 — change-request — USDRender spec-AOV self-deadlock (USDRenderNodeTest "flake")
- refs: M650 (found in its PR CI), none
- from: bosley-executor

Not a flake: a real re-entrant deadlock in main's USDRender. PR #417's debug ctest timed out in `USDRenderNodeTest.MetadataNamesInstancerPrototypesAndSkipsGuides` (passed on retry). The watchdog stack (run 46375451191, job 141706420696) shows the main thread blocked forever in `std::mutex::lock` inside `USDRender::clearSpecAovs()`, reached as: `USDRender::specAovs()` (holds the spec-AOV mutex) → `EffectInstance::getHash()` → `Node::getContentHash()` → `refreshDirtyHashes()` → `recomputeHashIfDirty()` → `USDRender::onNodeHashChanged()` → `clearSpecAovs()` → lock the same non-recursive mutex. Path: `Node::connectInput` → `refreshAllInputRelatedData` → `registerProducedLayers` → `getComponentsNeededAndProduced`. It only fires when the node hash is dirty at the moment specAovs reads it, hence intermittent; the GUI can hit it the same way (connecting an input to a USDRender) and hang. Fix: read the hash before taking the lock (or invalidate without locking from the hash callback, e.g. a generation counter), and add a regression test that connects an input while the hash is dirty. **Update 2026-11-30: fixed on M650's branch (91a80c5e5b, user decision) — drop this entry once M650 merges.** Small bug-fix milestone under the render/USD epic; also the "USDRenderNodeTest segfault in the legacy leg" noted in M423's Decisions (2026-11-20) may be related.

### 2026-11-30 — change-request — Viewer polygon budget: orbit frame rate and Island stall/apply time
- refs: M481
- from: bosley-executor (user: merge M481, follow up)

budget_orbit on a cloud RTX 3090 with the default 20M budget (results .local/vast/runs/cloud-gpu-20261130T153146Z): the city scene (5.6M polys, nothing demoted) orbits at 18 fps; Island (13.8 billion polys counted, 19.9M drawn) stalls 110-127 ms per camera stop, orbits at 10.7 fps, and the budget takes ~9.5 s to apply after a stop. M481's gate wanted ≥30 fps orbit and ≤100 ms stall. New milestone: profile the Storm draw of budgeted scenes (instancing, budget boxes draw cost, whether 20M is a sane default for 30 fps on this class of GPU and on modest GPUs), cut the per-stop main-thread stall below 100 ms, and bring the apply time down (the remaining O(scene) paths noted in M481's Decisions: held-box rebuild, applyBudget at a stop, SceneGraphModel::refresh per chunk). Re-run budget_orbit (build/vast-logs/m481-orbit.sh) as its gate.

### 2026-11-30T00:00:00Z — change-request — Kernel language dict attributes
- refs: none
- from: bosley-executor-2 (M362 - Geometry Operators II, user decision 2026-11-30: `d@` stays out of M362)

New milestone, E9 - USD And 3D: "Kernel Dict Attributes". Give the kernel language a dict type: `d@name` reads/writes of dict attributes (`eGeoStorageDict`, added by M362 - Geometry Operators II), plus core dict functions (keys, has, get/set by key, typed getters). Today kernels refuse to read a dict, naming the attribute, and untouched dicts pass through. Dict programs are CPU-only under M408 - Kernel Language GPU Backend. Depends on M362.
