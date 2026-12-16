# M867 - GeoScatter Pscale Cache

GeoScatter re-scatters from scratch when only Pscale changes: the node hash moves, the cook runs `scatterGeometry` again (area-weighted picks, relax, attribute transfer) and writes a new P, so a Pscale drag on a heavy scatter re-samples every point and the viewer re-uploads them. This milestone keeps the last scattered points, keyed on the input's content hash and every knob except Pscale, and on a hit builds the output as a copy of them (pages shared) with only the pscale column written. Found in F41 - Native Geometry Scene Index UAT round 1 (Pscale drags on GeoScatter lagging, `.plan/PLAN/DECISIONS/2026-12-08-f41-uat-round-1-fixes.md`); filed from the inbox entry for M860 - Geometry Drag Transform Preview.

Code (origin/main, 2026-12-09): `Engine/Nodes/Geometry/GeoScatter.h` (`GeoScatterParams` ~60-75, `scatterGeometry` ~88, the node class ~96-162), `Engine/Nodes/Geometry/GeoScatter.cpp` (`scatterGeometry` ~338-479: sampling ~351-370, relax ~371, positions ~374-378, transfers and optional outputs ~380-421, the per-point loop writing transfers, N, pscale ~453, sourceprim and sourceprimuv ~423-476; `readParams` ~659; `renderGeometry` ~705 through `renderGeometryGenerator`). `GeoDetail` copies share every page and `GeoDetailBuilder(GeoDetail source)` detaches only what it writes (`Engine/GeoDetail.h` ~78-92, ~291); `GeoDetail::contentHash()` is cached per detail (~239). Downstream, `GeoUsdConvert::adoptUnchangedPartitions` compares pages, so an output whose P pages are the previous output's own serves a widths-only change (`Tests/Scene/GeoSceneIndex_Test.cpp` `APscaleChangeRebuildsOnlyWidths` ~940).

## Scope

**In:**
- Split `scatterGeometry` into the sampled points with everything but pscale, and the pscale write, keeping `scatterGeometry` as both for its callers and tests.
- A one-entry, thread-safe cache on the GeoScatter node: key = the input detail's `contentHash()` plus every `GeoScatterParams` field except `pscale`; value = the sampled detail without pscale.
- `renderGeometry` uses the cache: a hit copies the cached detail and writes pscale; a miss samples, stores, then writes pscale.
- Tests that a Pscale-only change does not re-sample and gives the same output as a fresh cook, and that every other knob, and an input change, does re-sample.

**Out:**
- Any knob change, new control or behaviour change of GeoScatter: M742 - GeoScatter Houdini Parity (F48 - Scatter Toolkit) owns the knob set.
- Abort checks inside the scatter, multithreading the sampling or relax.
- A general per-node "cheap tail" cache framework for other geometry nodes.
- The viewer side of a Pscale drag (sync, upload, the stale cue): F41's fixes and M868 - Scene Sync Lock Narrowing.

**Overlap with M742 - GeoScatter Houdini Parity (todo, F48):**
- M742.P1.T1 replaces the knob set, removing the Pscale knob; M742.P3.T2 adds an Output Radius Attribute (`pscale`) computed per point from the relax radius, plus density, id, prim num and prim uvw outputs. After M742 the cache's split stays useful: the key becomes every knob that moves or reorders points, and the cheap tail becomes the output attributes whose values do not feed sampling (output names, the radius attribute when its values do not change the positions). M742's implementer extends the key and the tail; this milestone names the split so that is a key edit, not a redesign.
- Both edit `GeoScatter.{h,cpp}` and `Tests/GeoScatter_Test.cpp`. Landing this first keeps M742's diff the larger, later rebase.

**Edge cases:**
- Two renders of the same node at once (different frames or contexts): lookup and store take a mutex; sampling runs outside it; the later store wins. Both outputs are correct either way.
- An animated knob: params are read at the render's time, so the key holds the values at that time; a different frame with the same values hits.
- Pscale equal to the cached output's: a hit still writes the column (cheap); the node's own geometry cache usually answers first anyway.
- Count 0, no polygons in the group, or a failing group pattern: no entry is stored for a failure; an empty result may be stored.
- The cached detail is dropped when replaced by a miss and when the node is destroyed. It shares pages with the latest output, so while that output is cached it costs no extra memory.

**Assumptions:**
- `contentHash()` on a 1M-point input costs once per input detail (it is cached and shared with copies), so the key is cheap on every cook after the first.
- The one-entry cache is not counted by the engine's cache memory accounting; its cost is at most one scatter result, which the node's output cache already holds.

## Phase 867.1: Split and cache

- [x] M867.P1.T1 — Split the scatter into sampled points and the pscale write
  - files: `Engine/Nodes/Geometry/GeoScatter.h` (~77-93), `Engine/Nodes/Geometry/GeoScatter.cpp` (`scatterGeometry` ~338-479), `Tests/GeoScatter_Test.cpp`
  - approach: add `bool scatterSamples(const GeoDetail& input, const GeoScatterParams& params, GeoDetailBuilder& output, std::string* errorMessage)` doing everything `scatterGeometry` does except the pscale attribute (ignores `params.pscale`), and `void writeScatterPscale(GeoDetailBuilder& output, double pscale)` adding the float32 point `pscale` attribute with that value on every live point. `scatterGeometry` calls both, so its output is unchanged (attribute order aside, which `contentHash` ignores). Document both in the header next to `scatterGeometry`. Gtest: for a grid with N, uv and Cd transfers and source prim outputs on, `scatterGeometry` equals `scatterSamples` then `writeScatterPscale` by `contentHash()`.
  - verify: `GeoScatter.*` green on release, zero FAILED lines.
  - size: M

- [x] M867.P1.T2 — One-entry sample cache on the node
  - files: `Engine/Nodes/Geometry/GeoScatter.h` (node class ~96-162), `Engine/Nodes/Geometry/GeoScatter.cpp` (`renderGeometry` ~705), `Tests/GeoScatter_Test.cpp`
  - approach: add a small class `GeoScatterSampleCache` in `GeoScatter.h` holding a mutex, the key (input `contentHash()` and a copy of `GeoScatterParams` with `pscale` set to 0, compared field by field with an `operator==` on the params minus pscale) and the sampled `GeoDetailConstPtr`, with `GeoDetailConstPtr find(U64 inputHash, const GeoScatterParams&) const`, `void store(U64, const GeoScatterParams&, GeoDetailConstPtr)`, `void clear()`, and `hits()`/`misses()` counters (atomics) for tests and logs. The node owns one. `renderGeometry`: read params; look up; on a miss run `scatterSamples` into a fresh builder, finish, store; then `GeoDetailBuilder builder(*samples)`, `writeScatterPscale`, `*outputDetail = std::make_shared<const GeoDetail>(builder.finish())`. Errors are returned as now and never stored. Keep the error text for a missing input. Gtest of the class alone: a pscale-only key hits, each other field (group, generateBy, count, density, seed, relaxPoints, relaxIterations, each transfer and output toggle) and another input hash miss.
  - verify: `GeoScatter.*` green on release and debug, zero FAILED lines.
  - size: M

- [x] M867.P1.T3 — Node-level test: a Pscale-only change does not re-sample
  - files: `Tests/GeoScatter_Test.cpp` (or a new fixture in the same file using `BaseTest`, as `Tests/GeoRender_Test.cpp` ~85-190 pulls a node with `evaluateGeometry`), `Engine/Nodes/Geometry/GeoScatter.h` (an accessor for the cache's counters, if T2 left none reachable from a node)
  - approach: build GeoPrimitive (grid) -> GeoScatter (count 20000, relax on, N and Cd transfer on); pull at frame 1; set Pscale; pull again: the cache's misses stay at 1 and hits rise by 1; the output's P values equal the first output's point for point, and its pscale is the new value on every point; a fresh GeoScatter with the new Pscale (cache empty) gives an equal `contentHash()`. Then change Seed: misses rise to 2 and P differs. Then change the GeoPrimitive's size: misses rise again. Bypass the node's own output cache where needed so the second pull really cooks (`EvaluateGeometryArgs` byPassCache, or a changed knob, as the GeoRender tests do).
  - verify: the new tests green on release and debug, zero FAILED lines; `--repeat-test GeoScatter:5` zero FAILED lines.
  - size: M

**Phase 867.1 gate:** `tools/ci/remote/build.sh release --tests` with `GeoScatter*`, `GeoRender*` and `GeoSceneIndex*` green, zero FAILED lines.

**Verification gate:** `tools/ci/remote/build.sh release --tests --gui "Tests/gui/m626_geo_drag_coverage.py Tests/gui/m559_geo_point_select.py"` green with zero FAILED/FAIL lines counted (the m626 pscale drag still settles on the right frame); PR CI (debug, release) green. The PR body reports, from a release run, the cook time of a Pscale-only change on a 1M-point scatter before and after (a printed measure from the T3 fixture at a larger count, not a gate).

## Decisions
- **Gate (2026-12-16):**
  - Gate 1 (49714906260, a0b6ba398e) passed ctest 1405 of 1407. `GeoScatterNodeTest.APscaleChangeDoesNotResample` failed because the fresh comparison node was served from the engine's geometry cache, which is keyed by node hash. Its pull now bypasses that cache (83081b2ba9).
  - The other failure was the known MoonRay deep failure, filed to the inbox.
  - Gate 2 (49721356935) passed `^Geo` 117/117, and `GeoScatterNodeTest` passed 5/5 repeats with 0 FAILED.
  - The 1M-point timing for the PR body is not a gate and was not run.
- **Shipped (2026-12-16):** PR #680 squash-merged to main as a5483ab432. Review fixes: purgeCaches clears the sample cache; attribute order and the inactive-knob key were declined. Gate 3 49725054994 passed `^Geo` 117/117, and PR CI 49728719747 is green.
