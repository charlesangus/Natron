# M769 - MoonRay Volume Deep Depth Fix

MoonRay volume deep segments come out too long on slanted pixels. The fork's `DeepBuffer.cc` (around lines 708–762 and 1362) takes the union of every pixel sample's volume ray distances, then converts that range to depth with the samples' mean ray direction, so a fog segment runs past the volume's true front and back by up to about 3% of depth at a frame corner with the default 3 px filter. Found in M258 - MoonRay Deep Output's gate, whose test was loosened to the filter's ray slant (3c6fa31716). This milestone converts each sample's ray-distance range to depth before merging, then tightens that test again. Fork fix plus one test change; no Natron engine code.

## Scope

**In:**
- Per-sample t→z conversion before volume segments merge, in the batch and progressive (pass-folding) paths of the MoonRay fork, with the openmoonray pin bumped and the image republished.
- Tight fog z/zback bounds in `Tests/Scene/USDRenderMoonRay_Test.cpp`.

**Out:**
- Surface (presence) deep depth: unchanged.
- MoonRay's DCX writer: not fixed (user, 2026-11-16).

**Edge cases:**
- On-axis pixels: segment depths unchanged within float rounding.
- A ray crossing a volume in pieces stays one pixel sample (M460 - MoonRay True Deep Patch decision, 2026-11-24); each piece converts with its own ray direction.

**Assumptions:**
- The openmoonray line F24 - Deep Rendering pins (natron/m460-deep-m496 or its successor) is the base; the F1/F24 openmoonray merge caveat in M460 - MoonRay True Deep Patch's decisions still applies.

## Phase 769.1: Per-sample depth in the fork

- [ ] M769.P1.T1 — Convert each volume sample to depth before merging
  - files: charlesangus/moonray (`lib/rendering/rndr/DeepBuffer.cc` ~708–762 and ~1362, plus wherever volume segments are recorded per sample), the openmoonray pin, `tools/ci/local/Dockerfile` if the image tag moves
  - approach: at record time, turn each sample's ray-distance entry/exit into depth with that sample's own ray direction, and merge segments in depth space; drop the mean-direction conversion. Keep progressive pass folding (mergeSegments) and the 2026-11-30 double-add fix intact. Push a new fork branch, bump openmoonray, pin it, publish the image.
  - verify: the fog probe on the new image: batch and progressive flatten RMSE no worse than M460's (≤ 6e-4); at a 32 px frame's corner with the 3 px filter, fog z/zback lie within 1e-4 relative of the volume's analytic front/back depth; `variants.sh` presence RMSE ≤ 1.1e-4 and opaque/glass unchanged.
  - size: L

## Phase 769.2: Tight test bounds

- [ ] M769.P2.T1 — Remove the filter-slant allowance from the MoonRay fog test
  - files: `Tests/Scene/USDRenderMoonRay_Test.cpp`
  - approach: revert the per-pixel ray-slant bound added in 3c6fa31716 to a fixed small tolerance on fog z/zback against the volume's true depth.
  - verify: `ctest -R MoonRay` green on the T1 image; the test fails on the previous image (confirms it now catches the overreach).
  - size: M

**Verification gate:** on the published image, the fog probe and `variants.sh` pass as in M769.P1.T1, and `ctest -R MoonRay` is green.

- 2026-12-05 — **Also in scope: false hard-surface blocking of volume rays (found in M258's gate).** In the `openexr2.0` deep format the sampler isn't the 8x8 grid, so rays' subpixel mask bits (`DeepBuffer.cc` ~198, ~457) collide; a ray that missed a presence surface can be treated as blocked by it (`isBlockedByHardSurface`, `DeepBuffer.h` ~249-267) and leaves the volume average. M258 made colour skip the same rays as alpha (moonray 814bd8e), so the result is consistent but averages fewer rays at presence edges. Fix: record per ray whether it actually hit the surface (or non-colliding masks), without changing hard-surface output.
- 2026-12-05 — **Also in scope: MoonRay flat alpha drops the fog in front of a presence surface (found in M258's review gate).** `PathIntegrator::computeRadiancePresence` sets `transparency = (1 - presence) * presenceTransparency` without the volume transmittance in front of the surface, so a half-presence card inside fog renders flat alpha 1 − 0.5·T_back instead of 1 − T_front·0.5·T_back (0.613 vs 0.820 measured). Colour is right. Fix both the scalar path (~1000, and the presence==0 early return) and the vectorized one (`PathIntegratorBundled.ispc`); then restore the alpha-vs-flat check in `ACardInsideFogHeldOutBehindItMatchesTheFlatRenderOfTheCutFog`.
