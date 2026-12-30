# M915 - Unpublished On-The-Fly Planes

A multi-plane effect can write planes nobody asked for in this render: Natron asks for `Motion.Forward`, the plug-in can only render forward and backward together, so it also gets `Motion.Backward`. Those planes are allocated on the fly by `EffectInstance::allocateImageLayerAndSetInThreadLocalStorage` (`Engine/EffectInstance.cpp` ~4275, reached from `OfxClipInstance::getImage` ~1306). That function calls `allocateImageLayer` (~3222), which goes through `getOrCreateFromCacheInternal`, so the plane is created inside the published cache entry and written in place. Two renders of the same key then write one buffer, and an aborted render leaves partial pixels cached.

M201 - Trimap Removal (in progress) fixed this for the main output planes: they render into a private image and are published on success (M201.P2.T1). The on-the-fly planes were never covered, because the trimap never covered them either (finding 8 of M201's review, inbox 2026-12-18, natron-executor-5). This milestone routes them through the same path.

Deps: M201 - Trimap Removal. Its publish helper and the private-image bookkeeping on the `LayerToRender` entries are what this milestone reuses; it must not add a second publish path.

## Scope

**In:**
- On-the-fly planes render into a private image and are published to the cache entry only when the render succeeds and is not aborted, by the same helper M201 uses for the main output planes.
- Aborted, failed and retracted renders publish nothing for these planes.
- A test with a plug-in that writes an unrequested plane, covering overlap and abort.

**Out:**
- The main output planes (done by M201 - Trimap Removal).
- GPU renders (already private-then-publish, `Engine/GpuRegionTask.cpp`).
- Changing which planes a plug-in may write, or the plane negotiation.

**Edge cases:**
- Furnace plug-ins: `allocateImageLayerAndSetInThreadLocalStorage` already turns the cache off for them (`uk.co.thefoundry.furnace`); that stays.
- Host frame threading: the function runs once per thread, and each thread allocates a temp image of its render window only. The private image must still be per render, with threads pasting into it by rect.
- A plane already in the cache (a complete entry from an earlier render): the private render must not lose it; publish follows the same "paste into the entry under its write lock" rule as the main planes.
- `OnTheFlyCachedPlanes` (`EffectInstance.h` ~2918) is walked when a render is not kept (`EffectInstanceRenderRoI.cpp` ~1845); after this change that walk must still drop the planes that were published.

**Assumptions:**
- M201's publish helper accepts images that are not in `layersToRender->layers`. If it is keyed on that map, the first task extends it rather than duplicating it.

## Phase 915.1: Private render and publish

- [ ] M915.P1.T1 — Allocate on-the-fly planes as private images
  - files: `Engine/EffectInstance.cpp` (`allocateImageLayerAndSetInThreadLocalStorage` ~4275, `allocateImageLayer` ~3222, the on-the-fly branch of `tiledRenderingFunctor` ~4128-4264), `Engine/EffectInstance.h` (`LayerToRender`, `OnTheFlyCachedPlanes`), `Engine/EffectInstanceRenderRoI.cpp` (~1845-1860)
  - approach: read `M201.P2.T1`'s landed code first (the private image setup and the publish step after a successful render in `EffectInstanceRenderRoI.cpp`). Make `allocateImageLayer(..., createInCache)` allocate the plane privately for the on-the-fly case (no `getOrCreateFromCacheInternal` entry yet) and record the cache key and params in `OnTheFlyCachedPlanes` so publication can find or create the entry later. In `tiledRenderingFunctor` keep the `tmpImage` paste for the cache-backed case, now into the private image.
  - verify: the render of an effect that writes an unrequested plane still returns the same pixels (`TwoPlaneRender_Test`, `AddLayersRender_Test` green); a debug-asserts build does not trip the `tmpImage` bounds assert.
  - size: L
- [ ] M915.P1.T2 — Publish the planes with the main planes, on success only
  - files: `Engine/EffectInstanceRenderRoI.cpp` (the publish block M201 added, near the `keepRenderedInCache` decision ~1838), `Engine/EffectInstance.cpp`
  - approach: iterate `onTheFlyPlanes->images` (under its lock) in the same publish step as `layersToRender->layers`, with the same failure, abort, stale-hash and `holdsAnotherRequestsPass` / `refiningPassOf` conditions. On a failure or abort nothing is published and the private images are dropped. Remove the `removeFromNodeCache` walk over on-the-fly planes if publication makes it unreachable.
  - verify: T2's tests below; whole `ctest` green in the debug build with assertions live.
  - size: M

## Phase 915.2: Tests

- [ ] M915.P2.T1 — Test: an unrequested plane is never published partially or shared
  - files: new `Tests/OnTheFlyPlanes_Test.cpp` (or beside `Tests/TwoPlaneRender_Test.cpp`), `Tests/TwoPlaneTestEffect.h` or an OFX test plug-in in `Tests/OfxTestPlugins/natronTest/` that renders a second plane, `Tests/CMakeLists.txt`
  - approach: reuse the pattern of M201's `RenderSchedulerConcurrent_Test.cpp`. Cases: (1) two renders of overlapping RoIs of one key, both returning Ok, with the unrequested plane matching a single-render reference and its bitmap fully rendered; (2) one render aborted partway: the cache holds either nothing or a complete plane for the unrequested layer, never partial pixels, and a following render is correct; (3) the plane is requested later and is served from the cache without rendering. The test plug-in must write a deterministic, region-dependent pattern so torn pixels show. Bundled old gtest: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`; make sure the cache is cleared with `removeAllImagesFromCache(true)` and that the key is not cached before submitting (see the M201 gate 4 and 5 decision).
  - verify: the suite passes; with T1 and T2 reverted locally, case 2 fails.
  - size: M

**Verification gate:** remote `build.sh release --tests` green, then PR CI (debug asserts) green. A bench is not required: the extra copy applies only to the rare unrequested planes. No GUI check.

## Decisions

- 2026-12-18 — Filed from M201's review round 1 (finding 8, deferred by the M201 owner): it predates M201 and was out of its scope.
- 2026-12-29 — Implemented in a725213330 (f58-planes, uncompiled; gated with F58). On-the-fly planes are one private `createUnpublishedImage` per plane per render, shared across threads/tiles, and publish with the main planes via `publishUnpublished` (so failure, abort, stale hash, refining pass and re-render all block them). The old `removeFromNodeCache` walk is gone. Tests call `renderRoI` directly on two threads, since the scheduler always requests every plane. Known gap kept: worker-thread temp images outside the calling thread's state are still not pasted (host frame threading).
