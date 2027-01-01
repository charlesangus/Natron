# M492 - Image-Driven Warp Providers

IDistort, STMap and IWarp become providers in M153 - Distortion Concatenation's chain, so they can fold into a downstream warp, not just consume one (M153 Decisions, 2026-11-17). Their inverse map comes from a UV image, which is known only after it renders. The provider uses M179 - Render Graph Continuation's probe → extend → continue sequence. Its UV image renders over the window pulled back from downstream, as a probe. The frame is then extended to request only the source footprint those UVs point at. Then the continuation samples the source once, through the composed map.

Acceptance sketch:
- STMap → Transform and Transform → IDistort → Transform each resample the source once, and match the unchained result in the interior.
- The source request covers only the UV footprint (with the filter radius), not the full RoD.
- A chain of two image-driven providers composes with one probe per provider, inside M179's depth limit.

## Scope

**Out:**
- LensCorrect per-channel coordinates: M153's follow-up.

**Edge cases:**
- UVs containing NaN or pointing outside the source: "no source" NaN travels as in M153, and the read is black.
- A UV footprint covering the whole source: the request is the whole source, with no special casing.
- Provider declines (mask, mix ≠ 1, STMap output mode): the chain ends before it, as M153's providers do.

**Assumptions:**
- Unconfirmed: the probe's UV render is cached and reused by the continuation, not rendered twice.

## Phase 492.1: Engine Support For Image Steps

- [ ] M492.P1.T1 — Let a continuation request further rounds before its render
  - files: `Engine/EffectInstance.h` (2876-3067), `Engine/EffectInstance.cpp` (1694-1914), `Engine/RenderScheduler.{h,cpp}` (1856-2510), `Engine/GpuRegionTask.cpp` (436-445), `Tests/ContinuationTestEffects.h`, `Tests/RenderContinuation_Test.cpp`
  - approach: Add an optional second callback form to `RenderContinuation` that returns another `RenderContinuation`; leave the existing form and its users (LoopEnd, CardProject25D) unchanged. Loop in `executeTask`, `executeRegion` and `runRenderContinuationInline`: `extendRequestPass`, `createExtension` under a new generation, park, callback, until no requests remain. Keep every round's root pins and held results until the body ends, and append all rounds to `report.continuationInputs`. Each round adds one to the depth checked against `kMaxRenderContinuationDepth`. Check abort before each round.
  - verify: `RenderContinuation.TwoRoundsRenderEachRequestOnce` (pool sizes 1 and N, scheduled and direct: right value, `CountingTestRegistry::renders` 1 per request, `getUnplannedPulls()` 0); `RoundsCountTowardsTheDepthLimit` (8 pass, 9 fail with a message); `AbortBetweenRoundsDrainsThePool`; all existing `RenderContinuation.*` unchanged.
  - size: L

- [ ] M492.P1.T2 — Add an image step to `InverseWarpChain`, a resumable prepare and a coordinate-field map
  - files: `Engine/InverseWarpChain.{h,cpp}`, new `Engine/CoordinateFieldWarpMap.{h,cpp}`, `Engine/CMakeLists.txt`, `Tests/Native/InverseWarpChain_Test.cpp`
  - approach: Add `appendImageStep` and `hasImageStep()`. Split `prepare(window, support)` into a builder that runs analytic steps, stops at an image step reporting its window, accepts that step's map and resumes; publish the finished chain into the `prepareShared` cache, and let lookup accept an entry whose window contains the asked one. Never publish an aborted or partial build. `CoordinateFieldWarpMap : InverseWarpMap` holds float x and y per pixel of a window plus the provider's crop. `mapRow` skips NaN points, applies the crop rule of `LensInverseWarpMap` (`LensDistortion.cpp:263-360`), interpolates bilinearly (any contributing non-finite corner gives NaN), then applies an optional wrap, and composes J = D·J with D from the grid as `coordJacobiansWithinBounds` does. `pullBack` is the bounding box of finite mapped points grown by support·|D|, checked for abort per row. `packGpu` returns false for now, so the step reports `eGpuStepUnsupported`.
  - verify: `InverseWarpChain.ImageStepStopsThePrepareAtItsWindow`, `FieldMapMatchesClosedForm` (affine field, 1e-4 px), `FieldJacobianMatchesFiniteDifferences`, `FieldNaNTravels`, `FieldPullBackContainsEveryMappedPoint`, `FieldPullBackMayCoverTheWholeSource`, `AbortedBuildIsNotPublished`.
  - size: L

- [ ] M492.P1.T3 — Plan, probe and render image-step chains generically on the CPU
  - files: `Engine/EffectInstance.{h,cpp}` (3198-3657, 1855-1912), `Engine/ParallelRenderArgs.cpp` (380, 985-1051, 1251, 1448-1468), `Engine/EffectInstanceRenderRoI.cpp` (970, 1617-1662), `Engine/RenderScheduler.cpp` (2050-2163, 2427-2438), `Engine/GpuPlacement.cpp` (424, 1114), `Tests/WarpChainTestEffects.h`, `Tests/WarpChainConcat_Test.cpp`
  - approach: Add provider virtuals: does this step need images at (time, view); which inputs, layers and pixel regions it reads for a window; build the map from those planes. `tryConcatenateTransforms` appends an image step for such a provider. In `transformInputRois`, prepare only up to the first image step, plan its images as dependencies through the `appendContextRequestItems` path (honouring the provider's input contexts), and plan no Source. Skip that Source in pre-render (`ParallelRenderArgs.cpp:380`). An engine-owned continuation, not one per node, then reads the planned images, builds the map, requests the next provider's images or finally the Source over `getSourcePixels`, and publishes the prepared chain. The offer must be per task (its chain has an image step), so other tasks of the same nodes keep their placement; until P3 such tasks go to the CPU. In the walk, end the chain before an image step when current depth plus rounds would exceed 8, and do not cache that fallback result. If the consumer has its own continuation, end the chain before the image step.
  - verify: with a test image provider, `WarpChainConcat.ImageStepRequestsOnlyTheFootprint` (Source region equals the known footprint plus support), `ImageIsRenderedOnce` (scheduled and direct), `TwoImageStepsUseTwoRounds`, `NineImageStepsRenderWithTheChainSplit` and `NineNestedSegmentsRenderWithoutFailing`, `ChainsWithoutImageStepsOfferNoContinuation`, `TransformChainCatIsBitIdentical` unchanged.
  - size: L

## Phase 492.2: CPU Providers

- [ ] M492.P2.T1 — Make IDistort and STMap providers
  - files: `Engine/Nodes/Transform/IDistort.{h,cpp}` (268-358, 506-930), `Engine/Nodes/Transform/STMap.{h,cpp}` (399-464, 677-805, 842-1165), `Tests/Native/NativeIDistort_Test.cpp`, `Tests/Native/NativeSTMap_Test.cpp`
  - approach: Move each node's coordinate row (IDistort `coordRow`, STMap 1020-1042) into a helper shared by `renderOp` and the provider, with identical direct output. Fill a `CoordinateFieldWarpMap` over the asked window grown by two pixels (interpolation plus Jacobian) from the UV and Map planes, keeping each input's edge mode. STMap: call `uvAlphaChannel()` and turn alpha <= 0 into NaN where Map is not 0; apply wrap U/V in `getSourceDomain` after interpolation; wrap None outside the domain is NaN. `canOfferInverseWarp` returns input Source and declines for a mask, mix != 1, partial channels, an output mask layer, a missing UV or Source, or STMap routing to Black. Follow the provider's `getConcatenationEdgeMode`. Poll `RenderCancellation` per row; an aborted build returns no map.
  - verify: `NativeIDistort.TransformIDistortTransformMatchesUnchainedInside` and `NativeSTMap.STMapTransformMatchesUnchainedInside` (smooth UVs and source, resampling tolerance, no task for the folded nodes in `run.graph`); `NaNAndOutsideUVsReadBlackThroughAChain`; `UVAlphaZeroReadsBlackThroughAChain`; `WrapModesThroughAChain`; `ChainEndsBeforeADecliningProvider` for each decline; existing goldens unchanged.
  - size: L

- [ ] M492.P2.T2 — Make IWarp (ITransform and ICornerPin) a provider
  - files: `Engine/Nodes/Transform/IWarp.{h,cpp}` (265-277, 496-573, 700-1182), `Tests/Native/NativeIWarp_Test.cpp`
  - approach: Without a Map, offer the constant matrix from `pixelMatrixFn` as a matrix map (`eGpuStepMatrix`), with no image and no probe. With a Map, offer an image step: evaluate `TransformInterp::MatrixCurve` and `TransformInterp::sourceSample` at each Map pixel into a `CoordinateFieldWarpMap`, sharing the code with `renderOp`; points without a source are NaN. Decline for time blur, directional blur, mask, mix != 1, partial channels, an output mask layer, a missing Source or an unresolved Map channel. Poll `RenderCancellation` per row.
  - verify: `NativeIWarp.MappedITransformThenTransformMatchesUnchainedInside`, the same for ICornerPin, `UnmappedIWarpChainsWithoutAContinuation` (`continuationCount()` 0), `BlurredIWarpEndsTheChain`; existing goldens unchanged.
  - size: M

## Phase 492.3: GPU, Acceptance And Docs

- [ ] M492.P3.T1 — Pack and map coordinate fields in `warpchain.slang`
  - files: `Engine/InverseWarpChain.{h,cpp}`, `Engine/CoordinateFieldWarpMap.cpp`, `Engine/Gpu/Kernels/warpchain.slang` (1-221), `Tests/Native/WarpChainGpu_Test.cpp`
  - approach: Add `kGpuTagImage = 4` and `eGpuStepImage = 16`. The block holds flags, crop rect, grid origin and size, wrap modes and domain, then two floats per grid pixel. Add `warpChainImage` to the tag dispatch, using FF arithmetic for position and interpolation so results match `mapRow`, with NaN corners giving false. All consumer kernels import this file. Avoid early returns inside inlined helpers and push-constant loops, which crash lavapipe. Do not widen any consumer's allowed-step mask here, so placement still chooses the CPU.
  - verify: `WarpChainGpuTest.CoordinateFieldsMatchTheCpu` (points and Jacobians, every wrap and crop, NaN holes), `MatrixFieldMatrixMatchesTheCpu`; existing `WarpChainGpuTest.*` pass.
  - size: L

- [ ] M492.P3.T2 — Place and render image-step chains on the GPU
  - files: `Engine/GpuPlacement.cpp` (424, 781, 1055-1119), `Engine/GpuRegionTask.cpp` (1136-1200, 1286-1332, 2413-2450), `Engine/Nodes/Transform/WarpGpu.h` (107-113), `Engine/Nodes/Image/ResampleExecutor.cpp` (905), `SplineWarp.cpp` (2794), `LensDistortion.cpp` (1471), `Tests/WarpChainGpuPlacement_Test.cpp`, `Tests/GpuRegionFallback_Test.cpp`
  - approach: Define one shared constant for the allowed steps, including `eGpuStepImage`, and use it at all four sites. A task with an image step starts its own region and is marked as supporting its continuation. Bind the final Source request from `report.continuationInputs` to the redirected input's slot; otherwise 1309-1310 fails with "a connected input has no task to read". Size it with `chainInputRoIOf` from the published prepared chain. A chain over the scratch limit (1183) falls back to the CPU as today. Weigh the step through `addMapGpuWeights`.
  - verify: `WarpChainGpuPlacementTest.TransformIDistortTransformRendersOnTheGpu`, `STMapTransformRendersOnTheGpu`, `MappedITransformTransformRendersOnTheGpu`, `TwoImageProvidersRenderOnTheGpu` (consumer placed on the GPU, CPU parity at resampling tolerance, UV rendered once); `GpuRegionFallback` case with `setMaxStorageBufferBytesForTests` (CPU render, same pixels).
  - size: L

- [ ] M492.P3.T3 — Add acceptance and abort tests, and update the docs
  - files: `Tests/WarpChainConcat_Test.cpp`, `Tests/Native/WarpChainAbortLatency_Test.cpp`, `Engine/Nodes/Transform/docs/{STMap.md:42-50,IDistort.md:39-47,ITransform.md:33,55,ICornerPin.md:33,48}`, `Engine/Nodes/docs/edge-policy.md:303`, `Engine/Nodes/README.md` (1190-1240, 1605-1660)
  - approach: Run real nodes on both CPU and GPU. Docs: replace "offers nothing to concatenate" with what is offered and declined, seam behaviour and the footprint-only request; describe rounds and image steps in the README, and fix its stale "renders on the CPU" line. Name no other application.
  - verify: `WarpChainConcat.STMapTransformRequestsOnlyTheUVFootprint` (request strictly inside the RoD), `FootprintOverTheWholeSourceRequestsTheWholeSource`, `STMapIDistortTransformUsesOneProbePerProvider` (each UV renders once, two rounds), `NaNUVsReadBlack`; `WarpChainAbortLatencyTest.ImageProviderChainReturnsPromptlyAfterAnAbort` during the UV render, field build and second round; `rg -n "never offers|offers nothing"` finds nothing in the four node docs.
  - size: L

**Verification gate:** full `ctest` including the lavapipe GPU legs; every existing warp golden and `WarpChain*`, `InverseWarpChain`, `RenderContinuation` and `GpuRegionFallback` test green; clang-format clean against main; Xvfb scripts `Tests/gui/m113_warp.py` and `m148_splinewarp.py` pass.

## Decisions

- 2026-12-31 (user): M492 waits for F13 - ZDefocus Rework to land on main before P1.T1 starts, because M294's continuation/scheduler/placement changes that P1.T1 and P3.T2 rebuild exist only on F13's branch. At restart: fresh §5a check against main (a 2026-12-31 check found only line-number drift, plus: P1.T1 leaves LensDistortion's continuation unchanged; P1.T3 sizes the Source request at the source's own pixel aspect as transformInputRois does since M910; P3.T2's own-region rule builds on F13's one-continuation-per-region rule in placeGraph). No overlap with other doing rows.

- 2026-12-21 — Elaborated after the claim (M153 - Distortion Concatenation and M179 - Render Graph Continuation done).
  - The engine owns the probe, not each consumer: six consumers would otherwise repeat it. The first UV is a planned dependency: this is what makes its render reusable.
  - Each provider costs one round, and each round counts towards the limit of 8; past it the chain splits: a long comp must not start failing where it renders today.
  - Coordinates, not pixels, are interpolated, and wrap follows interpolation: a Repeat wrap would otherwise smear across the tile edge. The footprint is a plain bounding box: a whole-source footprint then needs no special case.
  - An unmapped IWarp is a plain matrix step: its map needs no image. "STMap output mode" needs no new code: it is LensDistortion's mode and already declines in `canChainSource`.
- 2026-12-21 — **Stacking: neither.** M324 touches `STMap::uvAlphaChannel` (`STMap.cpp:421-435`, 4-channel UV alpha), `STMap.md:16`, `NativeSTMap_Test.cpp` and `SplineWarp::canOfferInverseWarp` (`SplineWarp.cpp:2004-2034`); M492 calls `uvAlphaChannel` and never copies its rule. M501 rewrites much of `LensDistortion.cpp` (hunks in `getInverseWarpMap` ~1182, `renderOp` ~1242, GPU RoI and render ~1507-1530), where M492 only widens the step mask at 1471; it also edits `CardProject25D`, a continuation user, so the API change stays additive. Neither branch touches the chain, scheduler, IDistort or IWarp. Whichever lands second rebases. Paths below are relative to ``.
- 2026-12-21 — **Stub assumption: confirmed, with a condition.** Reuse comes from the frame store, not the image cache: `planExtensionReuse` pins finished work (`RenderScheduler.cpp:2333-2341`), and a resumed task does not probe again. It holds only if the UV already rendered over the needed region, so the first UV must be a planned dependency; planned but unrendered work renders again (tests `ExtensionOfPlannedWorkOnlyReusesIt`, `DirectProbeAndRenderReadTheOneRenderOfAVaryingControl`).
- 2026-12-21 — UV seams: always interpolate coordinates, and always chain. PM default on the consultant's recommendation, not confirmed by the user: a hard jump in the UVs samples a thin line of in-between source positions, where an unchained render blends the two sides' colours. Snapping at jumps would need a threshold and could alias steep, legitimate warps.
- 2026-12-21 — **Risks and unsettled:** no build or test was run. I did not find the hook for keeping the depth-fallback result out of the cache; without one, a node's cached pixels could depend on which node was viewed. A Source that another branch also plans but has not yet rendered can render twice.
- 2026-12-21 — Overlap recheck: conflicts with M294 - ZDefocus Engine Revisit and M478 - Cinema And Vintage Lens Prescriptions, both earlier on the board. Their branches add `RenderContinuation::state`, a probe guard and one-continuation-per-region merging in the functions P1.T1 rewrites (`runRenderContinuationInline`, `executeTask`, `executeRegion`, `probeRenderContinuation`) and the placement code P3.T2 changes. This milestone starts no task until both are `done`. Before P1.T1 starts, settle with that code in view: which round's state `renderContinuationState()` and `RegionReport::continuationState` carry, that the probe guard covers every round, and that an image-step continuation reports the inputs its probe reads (`renderContinuationReadsInput`).
- 2026-12-21 — GPU coordinates: pack them on the CPU and upload (user), as P3.T1 and P3.T2 describe. Keeping them on the device is a follow-up milestone, filed to the inbox.
