# M911 - No-Render-Scale Cache Reuse

A node without render-scale support, rendered at mipmap level 1 or coarser with `highDefUpstream` off, pulls its inputs at that level. Those requests use an `ImageKey` with `fullScaleWithDownscaleInputs=false`. An input entry cached by a level-0 render carries `true`: `EffectInstance::outputCacheKey` (`Engine/EffectInstance.cpp` ~933) sets the flag to `renderMappedMipmapLevel == 0 && !pullsInputsAtScaleOne()`. `ImageKey::forEachServingKey` (`Engine/ImageKey.cpp` ~136) walks finer levels and other depths and layers by calling `forEntry`, which copies the requesting key and so keeps its flag. `fillHash` and `operator==` (~187, ~202) compare the flag. A finer entry with the other flag is therefore never found, and the input renders again. This is already on main; found during M366 - Mixed Pixel Aspect Tiles (inbox 2026-12-17, natron-executor-3).

Reproducer: `PixelAspectSameRatioTest.GoldenNoRenderScaleAtMipmap1` (`Tests/Native/PixelAspectSameRatio_Test.cpp` ~398), whose warm check is relaxed with `warmReadsCachedSource=false` for this reason.

## Scope

**In:**
- Make a request for an input of a no-render-scale node at level N find an entry cached by a level-0 render of the same node, and the reverse where it is valid.
- Tighten the repro test's warm check to zero source runs.
- A comment at the flag explaining what it means and why serving ignores it.

**Out:**
- Changing which level a no-render-scale node pulls its inputs at (`pullsInputsAtScaleOne`).
- Pixel-aspect handling of the key (M366 - Mixed Pixel Aspect Tiles).
- Serving coarser entries to finer requests: never valid.

**Edge cases:**
- The flag exists because a node that renders full-scale-then-downscale caches a full-scale result that differs from a downscaled render of its own inputs. A level-0 entry whose flag is `true` was rendered from level-0 inputs, so it is at least as good as a level-N entry for a level-N request: serving it is safe. The reverse (a `false` level-N entry serving a `true` level-0 request) never happens, since `forEachServingKey` only walks to finer levels.
- Entries at level 0 with the flag `false` (nodes that do pull at scale one) must keep matching only their own flag.
- Cache keys are hashed: any change to `fillHash` changes disk-cache keys. No migration is needed (cache is rebuildable; no backward compatibility in this fork).

**Assumptions:**
- The approach below (serve across the flag in `forEachServingKey`) is sufficient; if a test shows a level-0 `true` entry is not equivalent for a no-render-scale reader, fall back to dropping the flag from the key for nodes that don't pull at scale one.

## Phase 911.1: Fix and pin

- [ ] M911.P1.T1 — Serve across the full-scale flag
  - files: `Engine/ImageKey.{h,cpp}` (`forEachServingKey`, a private `withFullScale(bool)` copy helper, `forEntry`), callers `Engine/EffectInstance.cpp` (~1064 and ~2929) and `Engine/EffectInstanceRenderRoI.cpp` (~96, ~1079)
  - approach: when the requesting key has `_fullScaleWithDownscaleInputs == false` and the level visited is finer than the request, also visit the same key with the flag `true` (the flag is only ever true at level 0). Keep the existing order: finest-served last, same-flag first so exact matches win. Keep the flag in `fillHash` and `operator==`, so exact keys stay distinct. Comment the flag's meaning where it is declared.
  - verify: a unit test in `Tests/` (new `Tests/ImageKeyServing_Test.cpp`, or the existing ImageKey test file if present) that enumerates `forEachServingKey` for a `false`-flag level-2 request and checks the visited list contains the `true`-flag level-0 key and does not contain it for a `true` request of a coarser entry. Bundled old gtest: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - size: M
- [ ] M911.P1.T2 — Tighten the golden's warm check
  - files: `Tests/Native/PixelAspectSameRatio_Test.cpp` (`GoldenNoRenderScaleAtMipmap1` ~398 and `checkCase`'s `warmReadsCachedSource` parameter)
  - approach: drop the `false /*warmReadsCachedSource*/` argument and the comment above it, so the warm render of the Grade over the no-render-scale Blur must report zero runs of the source; remove the parameter if no other caller uses it.
  - verify: `ctest -R PixelAspectSameRatio` passes, and fails when T1 is reverted locally.
  - size: M
- [ ] M911.P1.T3 — Cache-equivalence check at proxy scale
  - files: `Tests/CacheEquivalence_Test.cpp` if present (otherwise the new test from T1)
  - approach: one case: render a no-render-scale node at level 0, then at level 1 with `highDefUpstream` off, and assert the second render's pixels equal a cold level-1 render and the upstream node ran once.
  - verify: the case passes; ctest for `CacheEquivalence*` green.
  - size: M

**Verification gate:** remote `build.sh release --tests` green; PR CI (debug asserts) green. No GUI check.

## Decisions

- 2026-12-17 — Recommended fix: serve across the flag rather than drop it from the key, since the flag still separates exact entries of nodes that render at full scale (inbox offered both; planner pick, change at review if the test in T3 disagrees).
- 2026-12-29 — T1 implemented (uncommitted, f58-pixel-aspect). A warm level-1 render now reads the source's level-0 entry and box-downscales it, as same-flag finer entries already are served; a cold level-1 render point-samples the noisy ParitySource, so warm-vs-cold bit equality can't hold. T2/T3 compare the warm result with a box downscale of the level-0 render (the served data) instead of a cold level-1 render, and still require zero source runs. The device-tier lookups in `Engine/RenderScheduler.cpp` (~1542, ~1655) get the same serving across the flag.
- 2026-12-29 — T3 as written can't pin T1: a no-render-scale node's level-0 and level-1 renders share its own flagged key, so level 1 is served from its own level-0 entry. T3 instead changes the node's settings between the two renders, so it re-renders at level 1 and must read the source's level-0 entry, compared bit for bit with T2's twin-graph reference (source rendered without render scale, same `downscaleMipmap`). T1 serves level-0 entries to level-N requests for every render-scale node, not only no-render-scale readers; the full suite runs in the gate.
- 2026-12-30 — Proxy reuse is not bit-exact (gate 2: downscaled level-0 Blur/Erode differ from native level-N renders). User chose to accept the difference (user): keep serving level-0 entries to level-N requests for every node; proxy-level output may depend on cache state; CacheStressTest Mip0AndMip1Requests and IdentityAcrossScales are rewritten to expect the downscaled reference when level 0 was cached first. Warm/cold equality still holds at level 0.
