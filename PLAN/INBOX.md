## Pending

### 2026-12-30T18:21:37Z — change-request
- refs: M1174
- From M1173.P1.T2 (decisions in M1173's file, 2026-12-30): when M1174 - MoonRay Closure Translation is elaborated or freshness-checked, (1) a `dielectric_bsdf` top of a `layer` with a base connected must be translated in R scatter mode, or the T lobe and the base count the same light twice; (2) note as approximations the inputs M1173's closure map drops (Burley retro-reflection, dielectric tint in R mode, thin film, Schlick `color82`/exponent, sheen mode). Filed by natron-executor-5.

### 2026-12-30T21:30:00Z — change-request
- refs: F58
- F58 - Cache Key Correctness's squash onto main (208dbaa36b, PR #891) deleted seven tests from Tests/CacheStress_Test.cpp with no replacement anywhere on main: NonHashedKnobSweep, ExpressionOutsideRange, RenderSettingEdit, AddLayersRegistryChange, DISABLED_WholeValueExpression_M72, ViewerABSwitch, ReadPinnedUntilReload, RawReadPinnedUntilReload. Their helpers (buildAddLayers, pinnedUntilReloadScript) remain with no callers, which points to a bad conflict resolution rather than an intended removal. Found by natron-executor-6 while merging main into F31 - Lens Flares. Suggest a follow-up milestone restoring them from 208dbaa36b^ (F31 also adds `HashSweep::applyBaseState(node);` to NonHashedKnobSweep, which should come back with it).
