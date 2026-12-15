# M753 - Time Nodes On Geometry

TimeWarp and Retime accept geometry (VDB volumes included), not only images. M726 - Polymorphic FrameHold
And TimeOffset made the two pure route nodes polymorphic through `TimeRouteNode` and left the
sampling time nodes for a follow-up; this is it (user decision 2026-12-03 during F21 - Geometry Operators
UAT, "hybrid time nodes"; inbox 2026-12-03T14:00 from bosley-executor-2, refs M726). A single-sample
result (Nearest, Fractional, or Blend/Box landing on a whole frame) routes the geometry to the input at
that time, as FrameHold and TimeOffset do. Blend and Box build a geometry frame blend: P and the other
numeric attributes are interpolated between the input frames when their topology matches, and the
result falls back to Nearest when it changes. Velocity is rescaled by the node's speed at that frame.
`TimeSampledEffect` (`Engine/Nodes/Time/TimeSampledEffect.h` ~84-140) is image-only and its `route`,
`getFramesNeeded`, `isOpIdentity` and render entry points are `FINAL` today. Epic E9.

## Scope

**In:**
- `TimeSampledEffect` nodes TimeWarp and Retime declare a polymorphic Source and output (images, deep, raw data, geometry incl. VDB), and refuse a USD scene with the same behaviour and message pattern as `TimeRouteNode` (connection refused, an edge that comes to carry a scene puts the node in error, `renderScene` fails, wiring the output into a scene input is refused).
- Single-sample results route every kind through the existing identity-at-time hop (`EffectInstanceRenderGeometry.cpp` ~355-403 for geometry; the deep path as M726 verified).
- Geometry frame blend for `Sample::eBlend` (Blend between two whole frames; Box over the shutter's whole frames, up to `kMaxBoxSpan`): weighted mean of point P and every numeric float attribute on every class (point, vertex, primitive, detail) when every frame's topology and attribute set match; integer and string attributes, groups and topology from the frame with the largest weight; normals and `orient`-style unit attributes renormalised after the mean.
- Fallback to Nearest (the frame with the largest weight, earlier on a tie) when topology, point count or attribute layout differ between the frames, or when any frame holds a volume primitive.
- Velocity rescale: a point (or vertex) `v` attribute is multiplied by the node's signed speed at the output frame (Retime: its speed; TimeWarp: the slope of Lookup), in single-sample and blended results alike. At speed 1 a single-sample result stays a pure route.
- Docs for TimeWarp and Retime (`Engine/Nodes/Time/docs/TimeWarp.md`, `Retime.md`) and their node descriptions: what each filter does on geometry.

**Out:**
- USD scene inputs: M754 - Time Nodes On USD Scenes (until then they are refused, as M726 does).
- TimeBlur on geometry: averaging positions over a shutter gives a mean pose, not motion blur; geometry motion blur comes from velocity or USD time samples in the renderer (planner call, see Decisions). TimeBlur stays image/deep-only.
- Voxel-wise blending of VDB grids between frames: volumes route with Nearest in Blend/Box (see Decisions).
- Blending deep images between frames: deep routes single samples; Blend/Box on deep fall back to Nearest (see Decisions).
- Topology-changing interpolation (point matching by id across frames).

**Edge cases:**
- Fractional filter: the input is cooked at a fractional frame, so every output frame of a slow retime cooks a distinct sub-frame upstream (no cache sharing). Documented in the node docs; Blend cooks only whole frames, which upstream caches share across output frames.
- Box over many frames: each frame's detail is evaluated, accumulated into the running sum and released before the next, so memory stays at about two details; cancel is checked between frames and every few thousand points so renders cancel fast.
- Retime "Black" outside the range and TimeWarp landing outside the source: an empty detail, as `Route::black()` gives today.
- Reverse / negative TimeWarp slope: speed is negative, so `v` flips sign. A held section (slope 0): `v` becomes 0.
- A frame whose detail fails to evaluate: the node fails with that frame's error (no silent fallback).
- Attribute present on one frame only: layout mismatch → Nearest.
- Disconnected Source: black for images, empty detail for geometry, as today.

**Assumptions:**
- `GeoDetail::topology()` exposes enough to compare two details' topologies cheaply (vertex→point and primitive→vertex tables, primitive types); if no equality helper exists, P2.T1 adds one beside `GeoTopology`.
- The geometry evaluator already evaluates every input at every time `getFramesNeeded()` lists before `renderGeometry()` runs (`EffectInstance.h` ~2010-2027), so `TimeSampledEffect::getFramesNeeded` (~208) already drives the blend's pulls.

## Decisions

- 2026-12-03 — Hybrid time nodes (user, F21 UAT): TimeWarp/Retime on geometry interpolate matching topology and fall back to Nearest otherwise; USD time remapping is a separate Feature (M754).
- 2026-12-04 — TimeBlur excluded (planner; "other TimeSampledEffect nodes where sensible" in the request): its only job is a shutter average, which on geometry is a mean pose; planner to confirm with the user.
- 2026-12-04 — VDB and deep take Nearest under Blend/Box (planner): the request asks for P and attribute interpolation; voxel blending (VDBCombine-style) and deep sample blending are larger, separate features. Raise as follow-ups if the user wants them.
- 2026-12-04 — Speed-1 single samples stay pure routes (planner): rescaling `v` needs a copy-on-write render; at speed 1 it would cost a copy for nothing.
- 2026-12-14 — Freshness check at claim (natron-executor-4): M726's `TimeRouteNode` machinery is on main (F21 squash 86d2fb7804); nothing since touches the time nodes. Line hints updated. P1.T1: the refusal becomes free helpers because `TimeSampledEffect` is a `StagedImageEffect` and `TimeRouteNode`'s overrides are FINAL; polymorphic spec per class. P1.T2 rewritten: identity is decided in `route()`, not `isOpIdentity`, so a geometry single sample at speed ≠ 1 always leaves the pure route (a `v` test isn't possible there; without `v` the output detail still shares the input's pages) — accepted, costs one cache entry per output frame. Speed is a ±0.5-frame central difference of the input-time mapping, one-sided at a Bounce/Loop fold. P2.T1 (L) split into the pure GeoTimeBlend function with its tests (T1) and the node wiring (new T3); order T1, T3, T2.
- 2026-12-14 — P2.T3's test uses output frame 2, not 3 (PM, implementer): with speed 0.5 and the default In of 1, output frame 3 maps to source frame 2.0; frame 2 maps to 1.5, halfway between source frames 1 and 2, which is what the test is meant to check. `RetimeBlendTakesTheNearestGeometryFrame` from P1.T1 was removed: matching topology now blends.
- 2026-12-14 — Gate (PM): P1.T1 targeted run 49356548355 green (7/7); full gate g1 (run 49370185775, release, 91a0ac4001) 1403/1403 green, AppImage packaged; UAT AppImage + steps in build/appimages. PR #665 opened; Codex review round 1.
- 2026-12-14 — Review round 1 (Codex, PR #665): 1 major, 3 minor, 4 nits, all fixed in a69a977ab1. Box/Blend geometry pulls its input itself (`pullsInputInRender`) and accumulates one frame at a time (`GeoTimeBlendAccumulator`: base frame plus one running weighted-difference set, pages no frame changes stay shared), so memory no longer grows with the Box span; deep Blend/Box plans, reads and bounds only its heaviest frame; TimeWarp speed is the Lookup curve's derivative (symmetric ±0.001 difference under an expression); cancel checks scale with work. Re-gate run 49401373800: 1403/1403, AppImage replaced. Needs: uat.

## Phase 753.1: Polymorphic routing and velocity

- [x] M753.P1.T1 — TimeWarp and Retime take every kind and refuse scenes
  - files: `Engine/Nodes/Time/TimeSampledEffect.h` (class ~84-142), `Engine/Nodes/Time/TimeSampledEffect.cpp` (`route` ~190-205, `sample()`, `getFramesNeeded` ~209), `Engine/Nodes/Time/TimeRouteNode.h` (scene refusal ~65-120 → free helpers), `Engine/Nodes/Time/Retime.h` (`kRetimeInputs` ~64 deleted, `kRetimeNodeSpec` ~68-80), `Engine/Nodes/Time/TimeWarp.h` (`kTimeWarpInputs` ~43 deleted, `kTimeWarpNodeSpec` ~47-58), `Engine/Nodes/README.md` (polymorphic section), `Tests/TimeRouteKinds_Test.cpp`
  - approach: set `.inputs = kTimeRouteInputs` and `.outputKind = eDataKindPolymorphic` in `kRetimeNodeSpec` and `kTimeWarpNodeSpec` and delete their local input arrays (per class, not in the base: TimeBlur keeps its image Source). `TimeSampledEffect` derives from `StagedImageEffect`, not `ImageNode<OP>`, and `TimeRouteNode`'s refusal overrides are FINAL, so factor the refusal into free helpers (e.g. `sceneRefusalMessage(label)`, an inline `routeRefusesScene(source)`) that both classes call from their own overrides (`canRefuseInputKinds`, `inputRefusesDataKind`, `renderScene`, `sceneRefusal`), keeping FrameHold and TimeOffset behaviour identical. In `route()`, a Source that `producesSceneData()` returns `Route::none()` (test before `sample()`). For a non-image Source (kind via `getInput(0)->producesGeometryData()` etc.) whose sample is `eBlend`, answer the Nearest route (largest weight, earlier on a tie, as `Route::input(0, t)`) (P2.T1 replaces it for geometry; deep and volumes keep it). Image behaviour is unchanged bit for bit.
  - verify: new tests in `Tests/TimeRouteKinds_Test.cpp` (reuse its GeoFileCache fixture ~120-135): `RetimeNearestRoutesGeometry` (speed 0.5, Nearest: output at frame t equals the source at round(t·0.5) by content hash), `TimeWarpRoutesGeometryAtTheLookup`, `RetimeRoutesDeep`, `ARetimeRefusesAScene` and `ATimeWarpRefusesAScene` (mirroring `ASceneIsRefused` ~385 and `EvaluatingASceneThroughATimeNodeFailsWithTheMessage` ~513); `NativeRetime*`, `NativeRetimeGpu*`, `NativeTimeWarp*`, `NativeTimeBlur*` unchanged.
  - size: M

- [x] M753.P1.T2 — Rescale velocity by the node's speed
  - files: `Engine/Nodes/Time/TimeSampledEffect.h/.cpp` (new virtual `double speed(double time, ViewIdx view) const`, default 1; a `renderGeometry` override), `Engine/Nodes/Time/Retime.cpp` (`mapSource` ~356), `Engine/Nodes/Time/TimeWarp.cpp` (Lookup ~116), `Tests/TimeRouteKinds_Test.cpp`
  - approach: identity comes from `route()` (`isOpIdentity` is FINAL and always false; the hop is `EffectInstanceRenderGeometry.cpp` ~373-424). `route()` returns `Route::none()` for a geometry Source when the sample is single and `speed(time) != 1`; the new `renderGeometry` override then calls `NativeEffectBase::renderGeometryFromInput` (`NativeEffectBase.h` ~644) at the sampled time and multiplies a point or vertex `v` attribute (float32 x3, vector type info, as `GeoCopyToPoints.cpp` ~1098 writes it) by the speed in the builder; without `v` the builder is a no-op and the detail stays shared copy-on-write. Speed is the slope of the node's input-time mapping: a central difference over ±0.5 frame of Retime's mapped input time (covers Speed, Ranges, Reverse) and of TimeWarp's Lookup; at a Bounce/Loop fold use the one-sided difference inside the output frame's own segment. At speed 1 a single sample stays a pure route. Do not touch image or deep paths.
  - verify: `RetimeScalesVelocityBySpeed` (speed 2 doubles `v`, P unchanged; Reverse flips its sign), `TimeWarpHoldZeroesVelocity` (flat Lookup → `v` = 0), `SpeedOneKeepsTheRoute` (content hash of the output equals the input's).
  - size: M

## Phase 753.2: Geometry frame blend

- [x] M753.P2.T1 — Geometry frame blend as a pure function
  - files: new `Engine/Nodes/Time/GeoTimeBlend.h/.cpp` (the blend, unit-testable without a node; added to the Engine sources list), `Engine/Geo/GeoTopology.h` (add a `sameLayout`-style equality helper; only `contentHash()` ~200 exists), `Engine/GeoDetail.h` (`topology()` ~146, read-only use), `Tests/GeoTimeBlend_Test.cpp` (new, registered in `Tests/CMakeLists.txt`)
  - approach: input: details with weights. If every detail matches the first in topology, point/vertex/primitive counts and attribute layout (names, classes, storage, tuple size) and none holds a volume primitive, build the output from the largest-weight frame with `GeoDetailBuilder` and replace each float attribute (P included) by the weighted mean, accumulated one frame at a time; renormalise attributes whose type info says normal or unit quaternion; leave integer/string attributes and groups as the largest-weight frame has them. Otherwise return the largest-weight frame unchanged (earlier on a tie). Take a cancellation callback, checked between frames and inside the per-attribute loops (chunked).
  - verify: `GeoTimeBlend_Test.cpp`: two frames of a moving box at weights (0.25, 0.75) give P at the lerp to 1e-6 and a float point attribute likewise; normals stay unit; an int attribute comes from the heavier frame; a changed point count, a changed primitive type and an attribute present in one frame only each return the heavier frame unchanged (content hash); a detail with a VDB volume returns the heavier frame; a 31-frame Box over a translating point gives the mean position; a cancel flagged mid-blend returns within 100 ms.
  - size: L

- [x] M753.P2.T3 — Retime and TimeWarp blend geometry through GeoTimeBlend
  - files: `Engine/Nodes/Time/TimeSampledEffect.cpp` (`route` returns `Route::none()` for a multi-sample geometry `eBlend`; `renderGeometry` evaluates the input at each `times[i]`, calls GeoTimeBlend, then applies P1.T2's velocity scale), `Tests/TimeRouteKinds_Test.cpp`
  - approach: replace P1.T1's Nearest answer for geometry `eBlend` with the blend; deep and volumes keep Nearest. Nothing is cached beyond what the geometry cache keys by node hash and time.
  - verify: `RetimeBlendInterpolatesGeometry` (speed 0.5, Blend, frame 3 → halfway between source frames 1 and 2) and `RetimeBlendFallsBackWhenTopologyChanges` in `TimeRouteKinds_Test.cpp`.
  - size: M

- [x] M753.P2.T2 — Document geometry behaviour of TimeWarp and Retime
  - files: `Engine/Nodes/Time/docs/TimeWarp.md`, `Engine/Nodes/Time/docs/Retime.md`, the `description` strings in `Engine/Nodes/Time/Retime.h` (~68-80) and `Engine/Nodes/Time/TimeWarp.h`, the Filter knob tooltip in `TimeSampledEffect.cpp` `createFilterKnobs`
  - approach: add a short "Geometry, VDB and deep" section to each page: what Nearest/Fractional/Blend/Box do per kind, the topology fallback, the velocity rescale, the sub-frame cooking cost of Fractional, and that USD scenes are refused. Add "Works on images, deep images, geometry and raw data." to the descriptions, as FrameHold's says. No other application names; no port-audit tables.
  - verify: `git grep -n -i -E "geometry" Engine/Nodes/Time/docs/TimeWarp.md Engine/Nodes/Time/docs/Retime.md` shows the new sections; the docs build/registration test that checks node docs (if any, `git grep -l "docs/" Tests`) passes.
  - size: M

**Verification gate:** build + ctest `TimeRouteKinds*`, `GeoTimeBlend*`, `NativeRetime*`, `NativeRetimeGpu*`, `NativeTimeWarp*`, `NativeTimeBlur*`, `GeoTrailGraph*` pass; PR CI green; a UAT AppImage with its steps `.md` (TimeWarp and Retime on an animated GeoFile and on a VDB, Blend on matching and changing topology, a USD input refused) accepted by the user.
- 2026-12-15 — UAT (user, build a69a977ab1): approved apart from the `v` special case. Remove the velocity scaling by speed from Retime/TimeWarp geometry renders: `v` passes through unchanged, and users recompute or scale it themselves (e.g. in a wrangle); the special case is fragile. No further UAT needed after the change.
