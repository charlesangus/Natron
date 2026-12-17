# M366 - Mixed Pixel Aspect Tiles

A Crop-style tile with source pixel aspect 1 and output pixel aspect 2 reads black outside `bounds ∩ RoI` unless a larger cache entry exists, so its result varies with cache contents. Reported under M300 - Unified Tiered Cache, and it predates it. The user's framing (2026-11-07): pixel aspect is display metadata and a pixel is still a pixel, so first ask why RoI or cache keys convert by pixel aspect at all, before patching. The fix may change the documented GPU contract.

## Scope

**In:**
- An audit of every pixel aspect conversion in RoI, RoD and cache-key code, with the reason each exists.
- A design note answering whether pixel aspect should touch pixel-space RoI and cache keys at all, approved by the user.
- The fix the note chooses, with the tile's result independent of cache contents, and the GPU contract doc updated to match.

**Out:**
- Viewer display of non-square pixels, which stays display metadata.
- Any change to format or pixel aspect metadata propagation beyond what the fix needs.

**Edge cases:**
- Deep renders, which convert input RoI by the input's pixel aspect (`EffectInstanceRenderDeep.cpp` :433).
- Nodes that support multiple clip pixel aspects, against the forced clip pixel aspect path (`EffectInstance.cpp` ~:8221-8338).
- Proxy and mipmap scales combined with a pixel aspect other than 1.

## Phase 366.1: Why convert at all

- [x] M366.P1.T1 — Audit pixel aspect in RoI and cache keys
  - files: `Engine/EffectInstance.cpp` (`toPixelEnclosing`/`toCanonical` at ~942, 1118, 1519, 1691, 1742, 1800, 1914, 2347, 2872-2899, 3213, 4211, 8221-8338), `Engine/EffectInstanceRenderRoI.cpp` (:642, :781), `Engine/EffectInstanceRenderDeep.cpp`, `docs/cache-invalidation/image-caches.md`, `docs/cache-invalidation/keys.md`, a new `docs/pixel-aspect.md`
  - approach: on the default branch after M300 - Unified Tiered Cache lands, list each conversion with the pixel aspect it uses (node's or input's), what space it maps between, and whether removing it changes any pixel. Find the documented GPU contract on pixel aspect and quote it. Note the `_pixelAspect` key fields stored as a constant 1 in `image-caches.md`.
  - verify: the table is in `docs/pixel-aspect.md`, every listed site has a row, and the GPU contract text is quoted with its path.
  - size: M

- [x] M366.P1.T2 — Write the design and get it approved
  - files: `docs/pixel-aspect.md`, `## Decisions` here
  - approach: from the audit, propose either keeping RoI and cache keys in pixel space with no pixel aspect conversion (pixel aspect only scales canonical coordinates for display and transforms), or the narrowest fix that keeps today's model. Name the GPU contract change each implies. Send it to the user (`response`) and record the answer.
  - verify: the user's choice is recorded in `## Decisions`.
  - size: L

## Phase 366.2: Fix

- [x] M366.P2.T1 — Reproduce the cache-dependent tile
  - files: `Tests/` (a new `PixelAspectTile_Test.cpp`, registered in `Tests/CMakeLists.txt`)
  - approach: a graph with a pixel aspect 1 source feeding a Crop to a pixel aspect 2 output; render one tile with an empty cache and again after a larger entry is cached.
  - verify: the test fails on the default branch, the two renders differing outside `bounds ∩ RoI`.
  - size: M

- [x] M366.P2.T2 — Add a same-aspect bit-identical guard test
  - files: new `Tests/Native/PixelAspectSameRatio_Test.cpp` (picked up by the `Native/*_Test.cpp` glob), new goldens under `Tests/fixtures/native-golden/PixelAspectSameRatio/`
  - approach: graphs whose source and every node share one ratio, run at project ratio 1 and at 2: Crop (Format extent), Position, a concatenated Transform chain, Blur, LensDistortion, and a node without render scale at mipmap 1. Also a DeepConstant→DeepCrop flatten. Each is rendered through the cache (`renderNodePlanesDirect`, `byPassCache` false) cold, then warm, and compared with `NativeGolden`. Record the goldens on this tree, before any engine change. Keep them at 64x48 f32 (LFS). Old gtest: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`.
  - verify: `PixelAspectSameRatio*` replays its own recorded goldens, and cold equals warm in every case.
  - size: M
- [x] M366.P2.T3 — Drop `_pixelAspect` from image cache keys
  - files: `Engine/ImageKey.h`/`.cpp`, `Engine/Image.cpp` (:817 disk identity), `Engine/ImageSerialization.h`, `Engine/ViewIdxSerialization.h`, plus the ImageKey constructor callers: `EffectInstance.cpp` (:1016), `EffectInstanceRenderRoI.cpp`, `EffectInstanceRenderDeep.cpp` (:691), `GpuRegionTask.cpp` (:809-820), `RotoContext.cpp`, `DeepImageKey.*`, and the tests `RenderScheduler_Test`, `GpuResidency_Test`, `DeepNodes_Test`, `DeepRenderPipeline_Test`, `ViewerRootOnDevice_Test`
  - approach: a mechanical removal of the parameter, field, hash append, equality term and disk-identity bytes. The value is always 1, so no pixel changes (audit K1-K7). No legacy archive compatibility.
  - verify: `CacheDiskTier_Test`, `CacheHostTier_Test`, `DeepImageCache_Test`, `RenderScheduler_Test`, `GpuResidency_Test` and `PixelAspectSameRatio*` all pass.
  - size: M
- [x] M366.P2.T4 — Plan a level-0 pixel RoI alongside the canonical one in the request pass
  - files: `Engine/ParallelRenderArgs.h`, `Engine/ParallelRenderArgs.cpp`, new `Tests/RequestPassPixelRoI_Test.cpp`
  - approach: add `RectI finalPixelRoI` (level 0, the node's own grid) to `FrameViewRequestFinalData`. Add a `readPar` to `RequestPassItem` (0 means the visited node's own ratio) and `NodeFrameRequest::getFrameViewPixelRoI(time, view, level, RectI*)`, which uses `downscalePowerOfTwoSmallestEnclosing`. In `visitRequestPassItem` (~:1193), merge `canonicalRenderWindow.toPixelEnclosing(0, readPar ? readPar : par)` next to `finalRoi`. Every item producer (inputs :1325, identity :1225-1250, context requests, roots, `extendRequestPass`) still leaves `readPar` at 0. The early-out and `newWork` stay canonical. Keep infinite RoIs infinite, not overflowing ints. Invariant I1: `finalPixelRoI.downscale(l) == finalRoi.toPixelEnclosing(l, ownPar)` at every level. Nested floor/ceil by 2^l is exact, and `finalRoi` merges by bounding box.
  - verify: the new test checks I1 over chains with a ratio-2 node, mipmap 1, an identity hop, a node that pulls inputs at scale one, and a continuation extension. `RenderContinuation_Test`, `RenderContextRequest_Test`, `NativeLoopFeedback_Test` and `IdentityHop_Test` pass.
  - size: M
- [x] M366.P2.T5 — Read the planned pixel RoI in the scheduler, getImage and the prefetch
  - files: `Engine/RenderScheduler.cpp` (S1 :772-774), `Engine/EffectInstance.cpp` (`getImage` G4 :2391; `lookupFrameStore` keeps its own-ratio RoD clip, C5), `Engine/ParallelRenderArgs.cpp` (P2 :474-500)
  - approach: `task.roi` = `getFrameViewPixelRoI` at the task level. In a request-pass render, `inputPixelRoI` and the prefetch's `inputRoIPixelCoords` come from the input's planned pixel RoI at `renderMappedMipmapLevel` / `upstreamMipmapLevel`. Fallbacks (clipGetImage bounds, the TLS RoI, the RoD) keep today's conversions. `pixelRoI` (G2) stays at the clip ratio. Because of I1, this changes no pixel or region.
  - verify: `RenderScheduler_Test`, `SchedulerEquivalence_Test`, `FrameStoreHandoff_Test`, `CacheEquivalence_Test`, `NativeCropGpu_Test` and `PixelAspectSameRatio*` pass unchanged.
  - size: M
- [x] M366.P2.T6 — Switch over: convert each input RoI once, at the consumer's clip ratio
  - files: `Engine/ParallelRenderArgs.cpp`, `Engine/EffectInstance.cpp` (getImage), `Engine/Nodes/Image/ResampleExecutor.cpp`/`.h`, `Tests/Native/NativeCropGpu_Test.cpp`, plus the changed goldens
  - approach: input visit items set `readPar = metadata->getPixelAspectRatio(inputNb)` of the consumer. Edges of identity, context and continuation requests stay at 0. The visit merges and early-outs on `finalPixelRoI`. The node's own actions get the item's canonical window when `readPar` equals its own ratio, otherwise `pixel.toCanonical(0, ownPar, rod)`. That keeps same-ratio regions exact. In getImage's request-pass branch, `pixelRoI` equals `inputPixelRoI`, the planned region. Fallbacks convert once: consumer canonical at the clip ratio, the input RoD at the input's own ratio. The prefetch fallback (ParallelRenderArgs.cpp ~:485) does the same. `resampleGpuSourceRoI` (N5, :883-893) switches to `par(sourceInput)`. Rewrite the contract text at ResampleExecutor.h:238-243 and .cpp :888-891 and :931-933 to say "at the source clip's pixel aspect ratio". In `InputRegionIsTheNodesRegionOfInterest`, `sourcePar` becomes Crop's `par(0)`.
  - verify: `PixelAspectTileTest.CropTileDoesNotDependOnTheCache` passes. `PixelAspectSameRatio*`, `native-parity/Position/par2*` and `CheckerBoard/par2*` stay bit-identical. Goldens may change only for mixed-ratio graphs, a black strip becoming real pixels (NativeCropGpu "format reformat soft anamorphic", any mixed NativePositionGpu / NativeLensDistortion* / LensModels* / NativeSwitch anamorphic case). The PR lists each changed golden with its source and clip ratios.
  - size: L
- [x] M366.P2.T7 — Deep path: input RoI at the clip ratio
  - files: `Engine/EffectInstanceRenderDeep.cpp` (D3 :419), `Tests/Native/PixelAspectTile_Test.cpp`
  - approach: `inputRoI` uses `getRenderMetadata(...)->getPixelAspectRatio(i)` (this node's clip) instead of the input's own ratio. Add `DeepTileDoesNotDependOnTheCache`: a DeepConstant at ratio 1 into a single-ratio deep node whose output ratio is 2 (DeepReformat or DeepCrop with a format), one tile flattened cold, then again after a larger source entry is cached.
  - verify: the new case passes, and `DeepRenderPipeline_Test`, `DeepImageCache_Test`, `DeepTransform_Test`, `DeepFlatten_Test` and the deep `PixelAspectSameRatio*` case pass.
  - size: M
- [x] M366.P2.T8 — Retire the canonical final RoI
  - files: `Engine/ParallelRenderArgs.h`/`.cpp`, `Engine/EffectInstance.h`, `Tests/RenderContinuation_Test.cpp`, `Tests/Native/NativeLoopFeedback_Test.cpp`
  - approach: remove `finalRoi` and `getFrameViewCanonicalRoI`. `RequestPassNewWork.roi` becomes a level-0 `RectI`. `getContextNodeRequests` and the passthrough check (:152) use `finalPixelRoI`, converted to own canonical where an action needs canonical.
  - verify: `RenderContinuation_Test`, `NativeLoopFeedback_Test`, `RenderContextRequest_Test`, `PixelAspectTile_Test` and `PixelAspectSameRatio*` pass.
  - size: M
- [x] M366.P2.T9 — Update the docs
  - files: `docs/pixel-aspect.md` (an Outcome section; mark Option B declined), `docs/cache-invalidation/image-caches.md` (:32), `docs/cache-invalidation/gpu.md` (:77-78), `docs/cache-invalidation/keys.md`, `Engine/Nodes/README.md` (:1241-1243)
  - approach: state the model. Pixel aspect is applied once, where a consumer's RoI action answers, at its clip ratio. It is not in image keys. Record that transformInputRois (T1) and the identity-split RoD intersection (RR7) are unchanged. Remove the "pixel aspect 1" probe wording.
  - verify: `rg -n "_pixelAspect|pixel aspect 1" docs Engine` finds nothing stale, and each audit row Option A changed is marked done in the note.
  - size: M

**Verification gate:** full ctest passes, including `PixelAspectTile_Test` (Crop and deep cases) and `PixelAspectSameRatio*` bit-exact against goldens recorded in P2.T2. The only golden changes are mixed-ratio cases listed in the P2.T6 PR, each a black strip becoming source pixels, accepted by the user. The GPU contract text in ResampleExecutor.h matches docs/pixel-aspect.md.

## Decisions

- 2026-11-07 — Its own milestone, design first (user): pixel aspect is display metadata and a pixel is still a pixel, so question the conversions before patching.
- 2026-12-16 — P1.T1 audit done (35df727d74, docs/pixel-aspect.md, 73 rows).
  - Root cause: Crop's source clip is forced to the output aspect (2), so getImage reports and clips at that aspect, but the source is rendered for the canonical RoI converted at its own aspect (1). The columns in between read black unless a larger cached entry fills them. The GPU, matrix Resample and deep paths split the same way.
  - The P1.T2 proposal (Option A: carry pixel RoIs end to end, a large rewrite; Option B: scale input RoIs by inputPar/clipPar in getRegionsOfInterest_public, 3 code files; recommended: B) is with the user (Needs: response).
  - Noted separately: transformInputRois uses the node's own aspect on both sides.
- 2026-12-16 — Design (user): Option A, pixel RoIs end to end. Each input RoI is converted to pixels once, where the consumer's RoI action answers. From there pixel RoIs are carried through the request pass, scheduler, getImage, frame store, deep and GPU paths, and `_pixelAspect` is dropped from image cache keys. The GPU contract text (ResampleExecutor.h) changes to "at the source clip's pixel aspect ratio". P2.T2 is split per subsystem before dispatch. Option B (a one-site inputPar/clipPar scale) was declined.

- 2026-12-16 — P2.T2 split for Option A into T2–T9 (opus consultant). Steps T2–T5 preserve behaviour, holding invariant I1 (the pixel RoI equals the old canonical RoI converted at the node's own ratio). T6 is the single ratio switch-over, applied together in the request pass, getImage, the prefetch and the GPU. T7 is deep. PM defaults (reversible): PixelAspectTile_Test stays red until T6, and the intermediate gates run targeted ctest regexes that exclude it. transformInputRois (T1) and the identity-split RoD intersection (RR7) stay out of scope and are filed to the inbox. The user approves the mixed-ratio golden changes at T6.
- 2026-12-16 — T1–T3 verified. Gate run 49910583243 on the Image_Test fix: fast ctest 1412/1413. The only failure is PixelAspectTileTest, red as intended, with "2160 values differ between an empty cache and one holding a larger source entry", which confirms P2.T1. The 14 PixelAspectSameRatio goldens were recorded (660 KB) and committed as 2b2d3d0514. The recording also rewrote USDRender/NatronUtility goldens with ulp-level changes; those were discarded.
- T4 (79c59722eb), T5 (3279f04bb2) and T7 (ff7a9a6dd0) are committed but not yet verified. Notes from the T5 implementer:
  - Infinite RoI sides stay at INT_MIN/INT_MAX, where the old code produced, e.g., INT_MIN/2. Renders clip to the RoD either way.
  - getFrameViewPixelRoI also accepts a view -1 entry.
  - The scheduler reads metadata under the context args.
- T7's deep repro uses a DeepMerge whose A input is ratio 2, because no other deep node changes the ratio.
- 2026-12-16 — T4, T5 and T7 verified (run 49921733739, at 2b2d3d0514): fast ctest 1413/1414. The one failure is the expected PixelAspectTileTest Crop case. The PixelAspectSameRatio* goldens matched bit-exact, and DeepTileDoesNotDependOnTheCache passed. USDRenderMoonRayDeepTest passed only on retry, its third time today.
- T6 is 10b915b81d. One deviation from the brief: finalRoi, newWork and the identity check keep the unclipped own-ratio window, and only the node's actions get the RoD-clipped one, because clipping would break I1. The implementer found no recorded goldens with mixed ratios; only the NativeCropGpu anamorphic GPU-vs-CPU checks and PixelAspectTile are expected to change.
- 2026-12-16 — Milestone gate at 6e535c244e (run 49940532277): fast ctest 1413/1414. PixelAspectTileTest now passes (Crop and deep), and the PixelAspectSameRatio* goldens are bit-exact. The one failure, USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull, also failed its automatic rerun. A ×12 repeat on this branch (run 49958915223) passed that case 12/12 and also passed a full ctest 1414/1414. One iteration failed a different case, AnAbortedDeepRenderReturnsWithinASecond, an abort-latency timing check running 4 in parallel. Judged a pre-existing flake: it failed in the same way on M323 branches that touch no deep or pixel-aspect code. Every graph in that test has a single ratio, where T6/T7 reduce to the old conversions. Filed to the inbox.
- 2026-12-17 — The review round-1 fixes (5e0166d649) gated 1413/1414. The failure was the new warm-cache check in GoldenNoRenderScaleAtMipmap1, which failed at ratio 1 too. It was diagnosed as behaviour already on main (fullScaleWithDownscaleInputs blocks finer-level serving) and filed to the inbox. That case now checks only that cold and warm are bit-exact.
- 2026-12-17 — Shipped. Round-2 review was clean. PR CI 49986297947 was green: debug build and tests passed, and the release job passed on rerun after a runner OOM in ld. Squash-merged as 9fda5a1ebf (PR #692).
