## Pending

### 2026-12-30T19:45:00Z — change-request
- refs: M1168
- New flake for M1168 - Gate Flakes Round 5 (or the next flake round): `CacheStressTest.IdentityAcrossScales` failed once and passed on retry in a fast remote gate (shard 2, M1180 - Heavy Ctest Tier stacked on M1179 - Ctest Longest-First Order; neither touches the cache or render code). Both `Tests/CacheStress_Test.cpp:1000` ("scheduled mip 1 from a cold cache") and `:1002` ("scheduled mip 1 again") reported "2560 samples differ; first at pixel (0,0) R: reference -0.122448, cached -0.146743", so the mip-1 render itself was nondeterministic, not the cache lookup. Excerpt: `.local/tmp/flake-evidence/cachestress-identityacrossscales-2026-12-30.txt` on the natron-executor-8 host. Filed by natron-executor-8.

### 2026-12-30T18:21:37Z — change-request
- refs: M1174
- From M1173.P1.T2 (decisions in M1173's file, 2026-12-30): when M1174 - MoonRay Closure Translation is elaborated or freshness-checked, (1) a `dielectric_bsdf` top of a `layer` with a base connected must be translated in R scatter mode, or the T lobe and the base count the same light twice; (2) note as approximations the inputs M1173's closure map drops (Burley retro-reflection, dielectric tint in R mode, thin film, Schlick `color82`/exponent, sheen mode). Filed by natron-executor-5.
