## Pending

### 2026-12-30T21:50:00Z — change-request
- refs: M1168
- New flake for M1168 - Gate Flakes Round 5 (or the next flake round): `MtlxParityCyclesTest.RandomNodesMatchTheirReferenceForConstantInputs` segfaulted (watchdog: fatal signal 11, phase 'start', after 111 s) and passed on retry. This was in a fast remote gate shard 1 for M1182 - Dev Loop Remote Tier, which changes only CI scripts and ctest property guards. Excerpt with the watchdog stacks: `.local/tmp/flake-evidence/mtlxparitycycles-segv-2026-12-30.txt` on the natron-executor-8 host. Filed by natron-executor-8.

### 2026-12-30T18:21:37Z — change-request
- refs: M1174
- From M1173.P1.T2 (decisions in M1173's file, 2026-12-30): when M1174 - MoonRay Closure Translation is elaborated or freshness-checked, (1) a `dielectric_bsdf` top of a `layer` with a base connected must be translated in R scatter mode, or the T lobe and the base count the same light twice; (2) note as approximations the inputs M1173's closure map drops (Burley retro-reflection, dielectric tint in R mode, thin film, Schlick `color82`/exponent, sheen mode). Filed by natron-executor-5.

