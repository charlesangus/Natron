# M1215 - Live Texture Warning Race

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).
Blocked on: elaboration at claim time (diagnose the post/rebuild ordering first); no upstream milestone.

## Goal

`USDRenderCyclesLiveTextureTest.AFailedUdimTileShowsMagentaAndWarns` (`Tests/Scene/USDRenderCycles_Test.cpp`) passes every time: a failed UDIM tile's "shows magenta" persistent message, once posted, stays on the material until the tile's failure clears.

## Context

- Fails `graph.material->hasPersistentMessage()` on release gates only: the message is posted, then gone when checked. Seen on run 53112688240 (M925 - UDIM Files In Every Delegate, first run and rerun) and on the F56 release gate at 9a37ff5db5 (`ctest-shard2.log`, before any M925 code). Passes on the fast preset at the same commit.
- Suspected race (natron-executor-7): `LiveTextureStore::prepare` posts via `flushWarnings()`, while `USDEmissiveMaterial::renderScene` (~line 289) rebuilds the message from `getLiveTextureWarnings()` → `getFailure(setUri)` and clears it when the set failure isn't recorded yet. `setFailureLocked` runs at the end of `prepare()`, and is skipped when `gaveUp`.
- Fix the ordering at the cause (record the failure before posting, or make the rebuild see the posted warning); never loosen the test. Gate with a release `--repeat-test` of the suite.
- Files are near M925 - UDIM Files In Every Delegate's; check overlap at claim.

## Decisions
- 2027-01-01 — Claimed by natron-executor-4. The flaky test exists only on feature/f56-delegate-render-fixes, but the LiveTextureStore/USDEmissiveMaterial post-versus-record ordering is on main, so the fix and a deterministic regression test land on main (branch milestone/m1215-live-texture-warning-race); F56 picks it up when it next merges main. Opus implementer diagnoses and fixes; the stub is elaborated from its diagnosis.
