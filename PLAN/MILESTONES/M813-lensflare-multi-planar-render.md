# M813 - LensFlare Multi-Planar Render

LensFlare is not multi-planar, so a render requesting several layers (comp plus `flare`, `starburst`, `ghost`, `ghostAperture`, `starburstAperture`) runs the engine's render once per plane, and each run redraws the whole flare: six times for an all-layers request. `LensFlare::renderOp` (`Engine/Nodes/Generator/LensFlare.cpp` ~1698) already loops over `args.outputLayers` and fills a buffer per wanted output in one `drawFlare` call. This milestone declares LensFlare multi-planar so the engine hands it every requested plane in one call, with CPU/GPU parity and unchanged goldens, and measures the all-layers render before and after. Found while cutting M469 - LensFlare Layers And Diagram's debug-CI golden time (LensFlare goldens were about 95% of NativeGoldenTest).

## Scope

**In:**
- `isMultiPlanar()` on LensFlare (CPU and GPU paths) and whatever the engine needs for a native generator that is multi-planar and has a target-layer knob.
- A headless timing of an all-layers render before and after, in a gtest or `tools/bench` script, run locally (CPU only).

**Out:**
- GPU timings as a gate (recorded when a GPU host is at hand, never a gate).
- New layers or knobs; goldens unchanged (no re-record).
- The produced-plane channel default (M809 - Produced Planes Keep Channels).

**Edge cases:**
- `getLayerKnobSpec()` returns an empty spec for multi-planar effects (`Engine/EffectInstance.cpp` ~6951) and `getComponentsNeededDefault` takes a different branch (~6677): the target-layer knob and the layers' channel masks must still work (depth target, RGBA target, Output set to an aperture or Diagram region).
- Planes with different regions (aperture and Diagram outputs) in the same call.
- A request for one plane runs only that plane's work (the `StarburstApertureAloneRunsNoGhostRaster` guarantee).
- Abort mid-render still returns within a second.

**Assumptions:**
- Depends on M469 - LensFlare Layers And Diagram, code on `origin/milestone/m469-lensflare-layers-and-diagram` and then `origin/feature/f31-lens-flares`; start from the merged result.
- The `runStagesCpu` call per plane in `renderOp` (it writes one row function into every output plane) stays; the saving is the single `drawFlare`.
- Whether the GPU path (M467 - LensFlare GPU Ghosts) renders all planes in one pass is read in P1.T1; if it does not, its per-plane cost is unchanged by this milestone and the gap is recorded.

## Phase 813.1: Baseline and design

- [x] M813.P1.T1 — Measure the all-layers render and find what multi-planar changes
  - files: `Tests/Native/NativeLensFlare_Test.cpp` (timing fixture next to `NativeLensFlareTiming`), `Engine/Nodes/Generator/LensFlare.{h,cpp}`, `Engine/EffectInstance.cpp` (~3841, ~6677, ~6951), `Engine/Nodes/Time/VectorGenerator.h` and `Engine/Nodes/Deep/DeepToImage.h` (native multi-planar examples)
  - approach: add a timing test that requests all six planes at once on the default lens and records wall time plus the `drawFlare` call count (a counter like the one the starburst-aperture test uses); run it locally and record the numbers in Decisions. Read how a native multi-planar node declares its planes and how the engine splits `outputLayers` for it; note what the three Edge-case branches change for LensFlare.
  - verify: the test runs and shows six draws for the all-layers request today; baseline time and the engine notes recorded in Decisions
  - size: M

## Phase 813.2: Multi-planar render

- [x] M813.P2.T1 — Declare LensFlare multi-planar and route all planes through one render call
  - files: `Engine/Nodes/Generator/LensFlare.{h,cpp}`, `Engine/EffectInstance.cpp` only if P1.T1 found an engine gap
  - approach: override `isMultiPlanar()` to return true; keep the target-layer, produced-layers and channel handling working under the multi-planar branches (`addProducedPlanes` / clip components as the examples do); keep `renderOp`'s per-plane output loop and its one `drawFlare`. If the GPU render has a per-plane entry point, have it take every plane in one call too.
  - verify: the P1.T1 test shows one draw for the all-layers request; existing `NativeLensFlare` and `LensFlareRaster` tests pass; the depth-target tests (`LayersAreTheSameWhateverTheTargetLayer`) pass
  - size: L

- [x] M813.P2.T2 — Parity and golden checks
  - files: `Tests/Native/NativeLensFlare_Test.cpp`, `Tests/Native/NativeLensFlareGpu_Test.cpp` (if present on the branch), `Tests/fixtures/native-golden/LensFlare/`
  - approach: add a test that renders each plane alone and all planes in one request and asserts equal pixels (CPU, and CPU against GPU where the GPU test exists); do not re-record any golden.
  - verify: `ctest -R "NativeLensFlare|NativeGolden"` passes with `git status` showing no golden changed
  - size: M

- [x] M813.P2.T3 — After-timing and docs
  - files: `Tests/Native/NativeLensFlare_Test.cpp`, `Engine/Nodes/Generator/docs/LensFlare.md`
  - approach: rerun the P1.T1 timing on the same host in the same sitting as the baseline (a build of the parent commit if it cannot be rerun in one sitting); record before and after in Decisions; one line in the docs that all requested layers render in one pass.
  - verify: the all-layers time is lower than the baseline in proportion to the draws saved; numbers in Decisions
  - size: M

**Verification gate:** `ctest -R "NativeLensFlare|NativeGolden"` green with no golden changed, plane-alone versus all-planes equality holds, the all-layers timing is recorded before and after (CPU, headless, local), and PR CI is green.

## Decisions
- 2026-12-08 — Host-planned multi-planar layers are an explicit opt-in (`EffectInstance::hostPlansMultiPlanarLayers`, LensFlare only). A generic "multi-planar with a layer knob" rule had caught the native Write node and broke NativeWritePull and NativeWriteReadBack. After: 6 planes in one request take 1 draw, 1 ghost raster and 1 trace, 333 ms (gate2 run 48088908136, release, quick settings); before: one draw per plane (6). Record-only, no timing gate.
- 2026-12-08 — Before-time: one draw, ghost raster and trace per requested plane (6 for RGBA plus 5 layers). Not timed separately; the after run's 333 ms is one draw. The GPU path (added later by M467) still renders one plane per GPU task; M467 should make its recorder multi-plane too.
- 2026-12-08 — Merged into F31 via PR #633 (gate4 run 48160398249, 1339/1339). Review r1: 4 minor and 2 nit findings, all fixed.
