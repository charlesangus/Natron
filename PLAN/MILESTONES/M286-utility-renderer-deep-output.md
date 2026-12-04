# M286 - Utility Renderer Deep Output

Render deep images from Natron Utility in-process, and settle the host-side deep transport
every Hydra delegate will use: a delegate's deep result leaves through a custom render buffer
resource that USDRender turns into a `DeepImage` — no file, no extra process. Raw per-sample
fragments are compacted by a shared deep compaction library (modelled on DeepThinner's
controls, trimmed to four) at render time, and the same library ships as a standalone
`DeepCompact` node for deep from any source.

## Scope

**In:**
- Deep fragments along each camera sample's primary ray: every surface hit with partial opacity (or ior = 1 transparency) records a fragment and the ray continues; an opaque or refractive surface records its fragment (refracted and reflected light baked into its colour) and ends the ray.
- Fragment channels: z (front; zBack = z for surfaces), premultiplied colour and alpha weighted by the pixel filter, plus every bound AOV from M285 - Utility Renderer AOVs that is meaningful per sample (data AOVs, lobes, light groups; Cryptomatte excluded — the ids are the deep sample's own `primId`).
- Per-pixel working bins on both backends: a fragment merges into an existing bin whose depth is within `Merge Distance`, otherwise opens a new bin; when the bins are full, the two closest adjacent bins merge.
- Shared compaction library `DeepCompaction` (no Hydra types) with four controls: `Merge Distance` (scene units, default 0.1), `Max Samples` per pixel (default 0 = unlimited), `Alpha Cull` threshold (default 0), `Occlusion Cutoff` (accumulated alpha, default 1.0 = off). Over budget, the closest adjacent pair merges first; samples behind the occlusion cutoff are dropped before merging.
- The host transport: `HdRenderBuffer::GetResource` returns a deep-buffer handle (sample counts, offsets, named channels) that HydraRenderImpl recognises for any delegate and converts into `DeepImage`; USDRender gains deep output.
- `DeepCompact` node (Engine/Nodes/Deep) exposing the same four controls on any deep input.
- A **deep opacity** output on USDRender: deep samples carrying only alpha, Z and ZBack, no colour or AOV channels, for holdouts and deep merges (project-wide decision `DECISIONS/2026-11-16-deep-opacity-output.md`). The `HydraDeepBuffer` handle can carry an opacity-only channel set, so Cycles and MoonRay use the same switch.

**Out:**
- Cycles and MoonRay filling the deep buffer — M257 - Cycles Deep Output and M258 - MoonRay Deep Output (now scoped by this transport).
- Volumes and volumetric zBack ranges — none.
- DeepThinner's contribution cull, volumetric collapse, colour-similarity merge and depth-range clip — none (user, 2026-11-01: "probably don't need all that").
- Deep Cryptomatte — none.

**Edge cases:**
- Pixel with no hits: zero samples.
- Fragments from different prims within `Merge Distance` merge (the user's rule is depth-only); the merged sample keeps the id of the higher-coverage contributor.
- Motion blur: fragments from different time buckets merge by depth like any others.
- `Max Samples` 1: the pixel collapses to one sample equal to the flattened result at the front depth.
- Accuracy: with Merge Distance 0, Max Samples unlimited and both culls off, the flattened deep image equals the flat render within 1e-4.
- Deep opacity: the flattened alpha equals the full deep render's flattened alpha; with opacity only, the working bins hold no colour or AOV channels, so per-pixel memory drops accordingly.
- Bins full on the GPU before compaction (fixed working capacity, setting `Working Samples`, default 32): closest adjacent pair merges in-kernel.

**Assumptions:**
- `HdRenderBuffer::GetResource(bool)` returning a `VtValue` that wraps a Natron-defined handle crosses the delegate/host boundary without RTTI issues since the delegate is compiled into a Natron library.
- USDRender can declare deep as its output kind by a knob on the typed-edge framework (M17 - Typed Edges Framework); if output kind is fixed per node, the deep render becomes a second output — confirm in `EffectInstance::producesDeepData()` callers.

## Phase 286.1: Compaction library and node

- [x] M286.P1.T1 — DeepCompaction library
  - files: `Engine/DeepCompaction.{h,cpp}` (new, globbed by Engine/CMakeLists.txt), `Tests/DeepCompaction_Test.cpp` (new; add to Tests/CMakeLists.txt as the sibling Deep tests are)
  - approach: operate on one pixel's front-to-back sorted sample run over `DeepImage`'s SoA channels (`getSampleTable()` counts/offsets, `getChannelForWriting`), plus a delegate-neutral span view so the Utility bins and the host converter can call it without a DeepImage. Order: alpha cull, occlusion cutoff, merge within distance, then enforce max samples by merging the closest adjacent pair. Premultiplied channels add and alpha composites as `a + b(1-a)`; document the exact merge rule in the header. Id channels keep the higher-coverage contributor. Thread-local scratch, no per-pixel allocation. Before coding, check whether M694's `Engine/DeepSampleOptimizer.h` has reached main and reuse its pair-merge core if so. Otherwise write standalone and record the overlap in Decisions.
  - verify: gtest — all controls off flattens bit-identical via `DeepFlatten::flattenToImage`; 20 samples compacted to 5 flatten within 1e-4; cutoff 0.999 drops samples behind accumulated alpha 0.999; distance 0.1 joins z 1.00 and 1.05 but not 1.2.
  - size: L

- [x] M286.P1.T2 — DeepCompact node
  - files: `Engine/Nodes/Deep/DeepCompact.{h,cpp,reg.inc}`, `Engine/Nodes/Deep/docs/DeepCompact.md`, `Tests/DeepNodes_Test.cpp` (add cases; or a new `Tests/DeepCompact_Test.cpp` registered in Tests/CMakeLists.txt)
  - approach: native deep node modelled on `DeepFromImage` (`renderDeepTwoPass`: count pass runs `DeepCompaction`, fill pass writes survivors) over `DeepCompaction`; knobs `mergeDistance` "Merge Distance", `maxSamples` "Max Samples", `alphaCull` "Alpha Cull", `occlusionCutoff` "Occlusion Cutoff"; every channel passes through; info text reports samples in/out for the last render. No AppManager edit.
  - verify: gtest — DeepRead of a fixture, then DeepCompact (Max Samples 4): every pixel has <=4 samples and DeepToImage matches the uncompacted flatten within tolerance.
  - size: M

## Phase 286.2: Deep from Natron Utility

- [x] M286.P2.T1 — Deep fragments and bins in the shared kernels, CPU executor
  - files: `Engine/Nodes/Scene/Utility/Kernels/DeepBins.slang` (new), `Engine/Nodes/Scene/Utility/Kernels/ShadeSurface.slang`, `Engine/Nodes/Scene/Utility/Kernels/UtilityTypes.slang`, `Engine/Nodes/Scene/Utility/UtilityKernels.{h,cpp}`, `Engine/Nodes/Scene/Utility/WavefrontCpu.{h,cpp}`, `Tests/Scene/NatronUtilityDeep_Test.cpp` (new)
  - approach: a new `UtilityAov::Deep` bit (registry in UtilityAovs.{h,cpp}, which must stay <=64) and a `KernelShadeParams` deep flag. When set, a camera ray's hit records fragment (z, premult colour, alpha from `surface.opacity`) and queues a deterministic continuation through partial-opacity or ior-1 surfaces instead of `continuePath`'s stochastic lobe pick; an opaque or refractive hit records its fragment and ends the ray. Fragments insert into fixed per-pixel bins (`Working Samples`, default 32) with merge-within-distance and closest-pair overflow, written once in shared Slang (`DeepBins.slang`) and consumed by the CPU executor. Deep is final-frame, so bins accumulate across sample passes with the pixel filter weight.
  - verify: gtest on the CPU executor — two 50%-opaque parallel cards give two samples per covered pixel at their depths; an opaque card behind adds a third and ends the ray; bin overflow merges the closest pair.
  - size: L

- [x] M286.P2.T5 — Deep bins on the GPU executor
  - files: `Engine/Nodes/Scene/Utility/WavefrontGpu.{h,cpp}`, `Engine/Nodes/Scene/Utility/GpuTracer.cpp`, `Engine/Nodes/Scene/Utility/UtilityKernels.cpp`, `Tests/Scene/NatronUtilityDeep_Test.cpp`
  - approach: allocate the bin buffer on the device, add its bytes to `batchBytesPerRay` (WavefrontGpu.cpp:2010) and the batch sizing at ~:2048, bind it to the DeepBins path of ShadeSurface, and download bins per tile into the deep film sink. The kernels are already shared (P2.T1), so this is binding, accounting and readback only.
  - verify: gtest — CPU and GPU bins agree within tolerance on the P2.T1 scene (Xvfb/llvmpipe locally, GPU gate remotely); a large frame's batch size drops by the bin bytes.
  - size: L

- [x] M286.P2.T6 — Per-sample AOV channels in deep fragments
  - files: `Engine/Nodes/Scene/Utility/Kernels/DeepBins.slang`, `Engine/Nodes/Scene/Utility/Kernels/AovData.slang`, `Engine/Nodes/Scene/Utility/Kernels/ShadeSurface.slang`, `Engine/Nodes/Scene/Utility/UtilityKernels.h`, `Engine/Nodes/Scene/Utility/WavefrontCpu.cpp`, `Tests/Scene/NatronUtilityDeep_Test.cpp`
  - approach: each fragment also carries the bound data/lobe/light-group AOVs of M285 (`wavefrontDataAovs`, `kernelDataAovFloats`, light-group planes; Cryptomatte excluded), written per fragment with the `aovStart()` layout of AovData.slang instead of once at the primary hit. Merge adds weighted values and keeps the heavier sample's id and Closest-kind values (`UtilityAovKind`). The slot count comes from the AOV mask, so the opacity-only mask in P2.T4 allocates none.
  - verify: gtest — a bound `N` and `primId` appear on every sample of the two-card scene, and a merged sample keeps the higher-coverage id.
  - size: L

- [x] M286.P2.T2 — Deep render buffer and final compaction
  - files: `Engine/Nodes/Scene/HydraDeepBuffer.h` (new, delegate-neutral handle with a layout version, sample counts, offsets, named channels), `Engine/Nodes/Scene/Utility/UtilityDeepBuffer.{h,cpp}` (new), `Engine/Nodes/Scene/Utility/UtilityAovs.{h,cpp}` (register `deep`), `Engine/Nodes/Scene/Utility/UtilityRenderPass.{h,cpp}` (`UtilityAovFilm` deep sink), `Engine/Nodes/Scene/Utility/UtilityRenderDelegate.cpp`, `Tests/Scene/NatronUtilityDeep_Test.cpp`
  - approach: depends on P1.T1, P2.T1 and P2.T6. A `deep` AOV is served by an `HdRenderBuffer` subclass whose `Resolve()` sorts bins front-to-back and runs `DeepCompaction` with the four delegate settings, and `GetResource` returns the `HydraDeepBuffer` wrapped in a `VtValue` (the delegate-neutral handle every delegate will return, per M257/M258).
  - verify: gtest — the resolved buffer's flatten equals the flat `color` render within 1e-4 with compaction off; Max Samples 2 caps every pixel.
  - size: L

- [x] M286.P2.T3 — USDRender deep output
  - files: `Engine/Nodes/Scene/USDRender.{h,cpp}` (polymorphic output kind via `resolveOutputDataKind`, `renderDeep`), `Engine/Nodes/Scene/HydraRenderImpl.{h,cpp}` (deep field on Request/Result; read `GetResource` into `HydraDeepBuffer`), `Engine/Nodes/Scene/docs/USDRender.md`, `Tests/Scene/USDRender_Test.cpp`
  - approach: depends on P2.T2. An output-kind knob makes USDRender produce deep; `renderDeep` requests the `deep` AOV plus the selected per-sample AOVs, converts the `HydraDeepBuffer` to a `DeepImage` with layers named as the flat AOVs. A delegate that returns no deep resource gives a node error naming it. Confirm first whether `Node.cpp:2900`'s deep-to-image edge conversion makes a second-output design unnecessary.
  - verify: gtest — USDRender (Natron Utility, deep) then DeepToImage equals the flat USDRender within tolerance; DeepMerge with a DeepFromImage card holds out correctly; Storm with deep requested gives the named error.
  - size: L

- [x] M286.P2.T4 — Deep opacity output
  - files: `Engine/Nodes/Scene/USDRender.{h,cpp}`, `Engine/Nodes/Scene/HydraRenderImpl.cpp`, `Engine/Nodes/Scene/HydraDeepBuffer.h`, `Engine/Nodes/Scene/Utility/UtilityDeepBuffer.cpp`, `Engine/Nodes/Scene/Utility/UtilityRenderPass.cpp`, `Engine/Nodes/Scene/docs/USDRender.md`, `Tests/Scene/USDRender_Test.cpp`
  - approach: unchanged in intent: `deepContent` ("Deep Content": Full / Opacity Only). Opacity Only requests `deep` with an opacity-only channel set recorded in `HydraDeepBuffer` (alpha, Z, ZBack); the bins allocate no colour or AOV slots because P2.T6's slot count comes from the AOV mask, so this task passes an empty mask. A delegate that ignores the flag still works: the host drops the extra channels at conversion. Expose the per-pixel bin float count on `UtilityDeepBuffer` so the test can compare allocations.
  - verify: gtest — Opacity Only gives a `DeepImage` with exactly alpha/Z/ZBack, flattened alpha equals Full's within 1e-4, bin floats per pixel are lower than Full's; DeepMerge holdout with the opacity-only render matches Full's.
  - size: M

**Verification gate:** full build and ctest green on both backends; a deep render of overlapping semi-transparent and opaque objects is merged with a 2D card via DeepMerge in the GUI under Xvfb and the screenshot is shared with the user.

## Decisions

- 2026-11-01 — **The transport is settled here, for every delegate (user):** a custom render-buffer resource converted host-side into `DeepImage`; M255 - Delegate Output Spikes' deep spike only asks whether Cycles and MoonRay can fill it.
- 2026-11-01 — **User-controlled compaction modelled on DeepThinner (user):** at minimum a merge distance in scene units and a per-pixel sample budget; Alpha Cull and Occlusion Cutoff added from DeepThinner's defaults-on passes.
- 2026-11-01 — **DeepCompact node in this milestone (user).**
- 2026-11-01 — **Refractive surfaces end the deep ray** with refracted light baked into their colour; only partial opacity and ior-1 transparency continue it.
- 2026-11-16 — **Deep opacity output (user, inbox):** every deep render path offers alpha+Z+ZBack-only deep; here as USDRender's Deep Content choice and an opacity-only channel set in `HydraDeepBuffer` (task P2.T4). See `PLAN/DECISIONS/2026-11-16-deep-opacity-output.md`.
- 2026-12-03 — Claimed by natron-executor-5. Main (with M285) merged into feature/f24-deep-rendering (fa37637fa9). The MoonRay fork pins had diverged (M460 deep at 7d524a9d vs main's 8aee2ff7), so the Feature branch temporarily uses main's pin, which lacks M460's deep patch; a fork merge branch `natron/merge-m460-main-2026-12-03` is being made and the pin follows as an F24 fix commit before any MoonRay deep member (M461, M258) starts. M286 does not depend on MoonRay.
- 2026-12-03 — **Freshness re-plan (PM, consultant) after M285:** no deep transport, DeepCompaction, DeepCompact or HydraDeepBuffer exists on main; M285's film is one sample per pixel (planes, aovOut), so deep bins need a parallel per-sample path. P2.T1 split into kernel+CPU (T1), GPU binding and memory (T5) and per-sample AOVs (T6); P1.T2 registers through `.reg.inc` (no AppManager edit); P2.T3 uses USDRender's `resolveOutputDataKind` (polymorphic, as NativeRead) plus a deep field on `HydraRenderImpl` Request/Result; check `Node.cpp` ~2900's deep-to-image edge conversion first. Scope wording about "four fixed outputs", "HydraRenderImpl recognises" and "typed-edge framework" is superseded by these tasks. M694's DeepSampleOptimizer (c43ad8f9b1) is not on main; P1.T1 reuses it if it lands, else records the overlap.
- 2026-12-03 — Phase 286.1 implemented in ced70baded (gating). DeepCompaction is standalone: M694's `Engine/DeepSampleOptimizer.h` is not on this branch, so the pair-merge maths overlaps DeepThinner and should be unified once M694 lands. Merge rule: alpha aA+aB(1-aA), other channels cA+cB(1-aA), z = zA, ids keep the larger contributor. DeepCompact updates its info label from the render thread (no precedent; watch in review). P2.T1 dispatched.
- 2026-12-03 — P2.T1 implemented (unbuilt; slangc clean). Bins: per pixel 2 header floats + 32 × 8-float bins (Σw·z, Σw, Σw·rgb, Σw·α, sample tag, sample α), z = view-space linear depth, merge within 0.001 (guess) else closest-pair overflow. Known issue to resolve in P2.T2/T3: with deep bound, the flat beauty becomes the additive sum of chained fragments rather than an over-composite, so a render that binds deep and color together needs the beauty composited from the bins (or deep traced in its own pass). `UtilityAov::Deep` is hidden from the AOV checklist until it has a plane.
- 2026-12-03 — P2.T6 implemented in 5f11c6decd (unbuilt; slangc clean). Bin stride = 8 base floats + deep AOV floats (data/lobe AOVs minus Cryptomatte, prim/instance ids as raw int bits) + 3 per light group; filtered kinds add weighted, closest kinds take the heavier (larger Σw·α) contributor. Same root issue as the beauty: with deep bound, the flat data and lobe planes are not meaningful (they hold the last fragment). P2.T2/T3 must either trace deep in its own pass or derive the flat outputs from the resolved bins, so binding deep never changes what flat AOVs show.
- 2026-12-03 — P2.T2 implemented (unbuilt). **Flat-with-deep resolved by a separate deep pass:** binding `deep` adds a `UtilityDeepFilm` drawn after the flat film, so flat outputs are unchanged by construction; deriving flat outputs from merged bins was rejected (closest-kind AOVs, edge mixing and dome misses are not recoverable). Costs to review: a second pass when flat AOVs are bound beside deep; bins ~2 GB at 1920x1080 with 32 working samples (GPU memory is a real limit, so batching must respect it); dome misses give no deep samples. HydraDeepBuffer v1: bottom-up row-major, counts (u32), offsets (u64), float channels Z, ZBack, A, R, G, B then `<layer>.<channel>` AOVs, premultiplied except ids.
- 2026-12-03 — F24 MoonRay pin restored: fork branches merged as `natron/merge-m460-main-2026-12-03` (openmoonray 3a39b21d, moonray 392db4f3; hdMoonray needed no merge), pinned in feature/f24-deep-rendering (e3f6b839d6, gate green 1184/1184). M461 and M258 can build on it; this lane merges the Feature branch before its PR.

**Shipped:** merged into feature/f24-deep-rendering as 5ac95518ab (PR #526), 2026-12-04. The deep output screenshots were hard to judge as stills; the user checks deep output in the F24 - Deep Rendering UAT instead (user, 2026-12-04), so the F24 steps .md must cover Nucleon Utility deep renders.
