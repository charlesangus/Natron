# M1215 - Live Texture Warning Race


## Goal

`USDRenderCyclesLiveTextureTest.AFailedUdimTileShowsMagentaAndWarns` (`Tests/Scene/USDRenderCycles_Test.cpp`) passes every time: a failed UDIM tile's "shows magenta" persistent message, once posted, stays on the material until the tile's failure clears.

## Context

- Fails `graph.material->hasPersistentMessage()` on release gates only: the message is posted, then gone when checked. Seen on run 53112688240 (M925 - UDIM Files In Every Delegate, first run and rerun) and on the F56 release gate at 9a37ff5db5 (`ctest-shard2.log`, before any M925 code). Passes on the fast preset at the same commit.
- Suspected race (natron-executor-7): `LiveTextureStore::prepare` posts via `flushWarnings()`, while `USDEmissiveMaterial::renderScene` (~line 289) rebuilds the message from `getLiveTextureWarnings()` → `getFailure(setUri)` and clears it when the set failure isn't recorded yet. `setFailureLocked` runs at the end of `prepare()`, and is skipped when `gaveUp`.
- Fix the ordering at the cause (record the failure before posting, or make the rebuild see the posted warning); never loosen the test. Gate with a release `--repeat-test` of the suite.
- Files are near M925 - UDIM Files In Every Delegate's; check overlap at claim.

## Phase 1215.1: Close the warning window

- [x] M1215.P1.T1 — Record and post live-texture warnings under one lock
  - files: `Engine/Nodes/Scene/LiveTextureStore.{h,cpp}`, `Engine/Nodes/Scene/USDEmissiveMaterial.cpp`, `Engine/Nodes/Scene/USDPreviewSurface.cpp`, `Engine/Nodes/Scene/USDLayerTexturePaint.cpp`, `Engine/Nodes/Scene/SceneNodeAuthoring.h`, `Tests/Scene/LiveTexture_Test.cpp`
  - approach: the race is a check-then-act window in the consumer (it reads no failure, `prepare()` records and posts, the consumer then clears on its stale read), plus three posts with no recorded failure (`gaveUp`, the main-thread branch recording only tile URIs, the shared-memory export failure). A recursive warnings lock, taken before `_mutex`, covers record+post in the store and read+set/clear in every consumer; `addFailureLocked()` records the set failure on the three paths.
  - verify: release gate with `--tests --repeat-test LiveTextureUdimTest:50`; new tests `AConsumerThatReadNoFailureDoesNotClearTheWarningPostedAfterItsRead` and `AFailureWarnedByAnAbortedPrepareIsKeptForTheConsumer` pass every iteration; PR CI green on release and debug-assert legs.
  - size: L

**Verification gate:** release `--tests --repeat-test LiveTextureUdimTest:50`; PR CI green. The original F56-only test repeats once F56 merges main.

## Decisions
- 2027-01-01 — Claimed by natron-executor-4. The flaky test exists only on feature/f56-delegate-render-fixes, but the LiveTextureStore/USDEmissiveMaterial post-versus-record ordering is on main, so the fix and a deterministic regression test land on main (branch milestone/m1215-live-texture-warning-race); F56 picks it up when it next merges main. Opus implementer diagnoses and fixes; the stub is elaborated from its diagnosis.
- 2027-01-02 — Merged to main as 0fd0f571ba (PR #958, squash). Final gate run 53228641604: 2019/2019 no retries, LiveTextureUdimTest 50/50; final PR CI 53239148361 green. Main had moved disjointly (M988 - Deep Merge Keeps Largest Object ID, M987 - Knob Dependency Fixes), merged without another CI cycle. F56 picks the fix up when it next merges main.
