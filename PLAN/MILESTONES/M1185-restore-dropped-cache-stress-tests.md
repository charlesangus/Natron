# M1185 - Restore Dropped Cache Stress Tests

The squash of F58 - Cache Key Correctness onto main (208dbaa36b, PR #891) deleted eight tests from `Tests/CacheStress_Test.cpp` with no replacement: NonHashedKnobSweep, ExpressionOutsideRange, RenderSettingEdit, AddLayersRegistryChange, DISABLED_WholeValueExpression_M72, ViewerABSwitch, ReadPinnedUntilReload and RawReadPinnedUntilReload. Their helpers (`buildAddLayers`, `pinnedUntilReloadScript`) are still on main with no callers, so this was a bad conflict resolution, not an intended removal. Found by natron-executor-6 while merging main into F31 - Lens Flares.

## Phase 1185.1: Restore

- [ ] M1185.P1.T1 — Bring the eight tests back from 208dbaa36b^
  - files: `Tests/CacheStress_Test.cpp`
  - approach: Restore each test body from `git show 208dbaa36b^:Tests/CacheStress_Test.cpp`, adapted to any API F58 changed on main. NonHashedKnobSweep also gets `HashSweep::applyBaseState(node);` as F31 - Lens Flares adds it. Keep DISABLED_WholeValueExpression_M72 disabled. Any test that now fails because F58 changed the behaviour it checks goes to the PM with the failure, not deleted.
  - verify: `CacheStress*` ctests pass in a fast gate; the helpers `buildAddLayers` and `pinnedUntilReloadScript` have callers again.
  - size: M

**Verification gate:** fast gate green with the `CacheStress*` ctests, all eight restored tests present (one still DISABLED_).
