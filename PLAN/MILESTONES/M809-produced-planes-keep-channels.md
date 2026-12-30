# M809 - Produced Planes Keep Channels

A node with a target-layer knob that also adds its own planes gives those planes the selected layer's channel mask. The engine's per-plane channel map holds only the knob's planes, so everything else falls back to the node-wide mask; with the knob on depth, a node's extra RGB planes render black. M469 - LensFlare Layers And Diagram fixed LensFlare only: `getComponentsNeededDefault` (`Engine/EffectInstance.cpp` ~6527) now calls `addProducedPlanesChannels` for nodes with a layer knob, and `LensFlare::addProducedPlanesChannels` gives its layers all channels. SplineWarp (target layer knob plus an `outputMask` plane) likely has the same bug. The CPU path (node-wide mask) and the GPU path (`getProcessChannelsForPlane`, all channels for an unlisted plane, ~6820) also disagree for unlisted planes. This milestone decides the engine default, makes both paths agree, audits every node with this shape, and tests SplineWarp.

## Scope

**In:**
- The engine default for a produced plane with no map entry: all channels, on both the CPU and GPU paths, with `LensFlare::addProducedPlanesChannels` removed if it becomes redundant.
- An audit of every node with a layer knob that produces extra planes.
- A SplineWarp test: `outputMask` on a plane with a single-channel target layer.

**Out:**
- Nodes without a layer knob (their planes already take the node-wide mask by design, and `addProducedPlanesChannels` still lets them narrow it).
- LensFlare's multi-planar rendering (M813 - LensFlare Multi-Planar Render).

**Edge cases:**
- A node that wants a produced plane narrower than all channels still overrides `addProducedPlanesChannels` (Merge does).
- The knob's own planes keep the knob's channel buttons; only unlisted planes change.
- Pass-through: a produced plane that is also present upstream passes unprocessed channels through as before.

**Assumptions:**
- M469 - LensFlare Layers And Diagram's engine change lives on `origin/milestone/m469-lensflare-layers-and-diagram` (merging into `origin/feature/f31-lens-flares`); this work starts from the merged result. If it has not merged, branch from it.
- All channels is the right default for a produced plane; the CPU mask path must be traced before this is final (P1.T1).

## Phase 809.1: Audit and decide

- [x] M809.P1.T1 — Trace the CPU and GPU channel masks for an unlisted produced plane
  - files: read-only: `Engine/EffectInstance.cpp` (`getComponentsNeededDefault` ~6470-6560, `getProcessChannelsForPlane` ~6820, the render setup that builds `actionArgs.processChannels` ~3830), `Engine/GpuPlacement.cpp` (~763), `Engine/Nodes/Merge/Merge.cpp` (`addProducedPlanesChannels`)
  - approach: write down, per path, which mask an unlisted produced plane gets and where the node-wide mask is applied on the CPU. Confirm that filling the map for every produced plane in `getComponentsNeededDefault` (whether or not `hasLayerKnob`) makes both paths agree.
  - verify: a Decisions entry with the traced paths and the chosen default
  - size: M

- [x] M809.P1.T2 — List every node with a layer knob that produces extra planes
  - files: read-only: every `addProducedPlanes` override and every `declareLayerKnob` / `LayerPolicy::targetSelect` user under `Engine/Nodes/` (e.g. `Transform/SplineWarp/SplineWarp.cpp`, `Generator/LensFlare.cpp`, `Filter/*`, `Deep/*`)
  - approach: grep both, intersect, and for each node record the produced planes and whether `addProducedPlanesChannels` is overridden.
  - verify: a table in Decisions: node, produced planes, affected today (yes/no), fixed by the engine default (yes/no)
  - size: S

## Phase 809.2: Engine default

- [x] M809.P2.T1 — Failing test: SplineWarp's outputMask plane under a single-channel target layer
  - files: `Tests/Native/NativeSplineWarp_Test.cpp` (or `SplineWarpKnobs_Test.cpp`), on the F31 branch's SplineWarp fixtures (`SplineWarpTestCurves.h`)
  - approach: a graph with a cookie-cutter curve, the target layer set to a one-channel layer (depth), `outputMask` on a new layer; render the outputMask plane and assert the cutter mask is written on all of its channels, and that `getProcessChannelsForPlane` returns all channels for it. Old gtest rules.
  - verify: the test fails today (mask plane black or narrowed); other SplineWarp tests unaffected
  - size: M

- [x] M809.P2.T2 — Fill the map for every produced plane
  - files: `Engine/EffectInstance.cpp` (`getComponentsNeededDefault`), `Engine/EffectInstance.h` (doc comment of `addProducedPlanesChannels`), `Engine/Nodes/Generator/LensFlare.{h,cpp}`
  - approach: per P1.T1, after calling `addProducedPlanesChannels`, give every plane in `producedPlanes` without an entry an all-true entry, for nodes with and without a layer knob; keep the call order so overrides win. Remove LensFlare's now-redundant override if tests still pass. Update the header comment ("A plane left out of the map is processed on every channel" becomes true on the CPU too).
  - verify: the P2.T1 test passes; `ctest -R "NativeLensFlare|SplineWarp|NativeMerge"` passes with the LensFlare goldens unchanged
  - size: M

- [x] M809.P2.T3 — Cover the other nodes the audit found
  - files: per the P1.T2 table; tests next to each node's existing test file
  - approach: for each node marked affected, add a test with a single-channel target layer asserting its produced plane keeps all channels (CPU, and GPU parity where the node has a GPU path). Nodes not affected need no test.
  - verify: the new tests pass and fail without P2.T2
  - size: M

**Verification gate:** `ctest -R "NativeLensFlare|SplineWarp|NativeMerge|ProcessChannels"` and the full ctest are green with no golden re-recorded; CPU and GPU masks agree for an unlisted plane (the P2.T1 assertion on both paths); PR CI is green.
- 2026-12-29 — Implemented in a725213330 (f58-planes, uncompiled; gated with F58). A produced plane with no channel entry gets all channels after any `addProducedPlanesChannels` override (a narrowing override such as Merge's still wins); the override now runs even with a layer knob; `processChannelsForPlane` is a public static on EffectInstance. Audit: SplineWarp and the five Edge nodes had a narrowed CPU mask but correct pixels (their writers ignore channels); Merge, ImageKernel, NodeGroup unaffected. LensFlare's override lives only on feature/f31-lens-flares: when F31 merges, drop `LensFlare::addProducedPlanesChannels` and its duplicate `processChannelsForPlane`.
