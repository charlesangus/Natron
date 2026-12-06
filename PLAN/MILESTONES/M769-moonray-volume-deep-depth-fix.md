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

## Phase 769.1: Volume deep and presence fixes in the fork (one image)

- [x] M769.P1.T1 — Rebase per-ray volume depth onto natron/m461-deepframe
  - files: charlesangus/moonray `lib/rendering/pbr/core/DeepBuffer.{h,cc}`, `lib/rendering/pbr/integrator/PathIntegrator.cc` (fork checkout `.local/forks/moonray-m461`)
  - approach: rebase a23316a (natron/m769-volume-depth, per-ray t→z before merging) onto ce38599. `setVolumeRayOrigin` takes both rayZ and frontTransmittance; `addVolumeSample` keeps ce38599's front transmittance on the renamed `mZ`; 568311b's optical-depth split and 814bd8e's blocked-ray colour work on depth and per-depth sigmaT; `isBlockedByHardSurface` compares in one space (hard-surface t converted with its own rayZ). Keep the 2026-11-30 single-add mergeSegments fix.
  - verify: diff review against ce38599: the behaviour of 0e3a43e, 568311b, 814bd8e, 5882617 and ce38599 is still present; compiles in T4's image.
  - size: M

- [x] M769.P1.T2 — Per-ray hard-surface blocking and the extinction of the bin holding a part-present surface
  - files: `DeepBuffer.{h,cc}` (~198, ~457–470 mask bits, `isBlockedByHardSurface` DeepBuffer.h ~247–267, mergeSegments ~995–1025 and ~1331), `PathIntegrator.cc` (presence continuation, ~1830)
  - approach: record per pixel sample which hard surfaces its ray actually hit or ended at, not the 8x8 mask bit that collides in the openexr2.0 format; block only on those. Rays stopped at a part-present card stop contributing extinction to bins past where they stopped, so bins on both sides of the card keep the fog's analytic extinction. Hard-surface output unchanged.
  - verify: P2.T3 green on T4's image; hard-surface samples unchanged (existing MoonRay deep tests).
  - size: L

- [x] M769.P1.T3 — Flat presence carries the front volume transmittance (alpha and RGB, scalar and ISPC)
  - files: `PathIntegrator.cc` (`computeRadiancePresence` ~1748–1886, transparency at ~1884; presence==0 early returns ~840 and ~1217), `PathIntegratorBundled.ispc` (~296 transparency, ~337 presence early out)
  - approach: flat counterpart of ce38599: scale the continuation's radiance and transparency by the in-front volume transmittance in both paths.
  - verify: P2.T2 green on T4's image; existing MoonRay presence, opaque and glass tests unchanged.
  - size: M

- [x] M769.P1.T4 — Pin and publish
  - files: charlesangus/openmoonray (new commit on 9e836218 bumping moonray), `tools/ci/local/Dockerfile` (`NATRON_MOONRAY_COMMIT`)
  - approach: push moonray natron/m769-volume-depth (force, rebased) and an openmoonray natron/m769-volume-depth commit whose parent is 9e836218; pin it on the lane; the lane's first remote gate builds the image (dev-image.yml, ~22 min).
  - verify: dev-image job green; build-moonray.sh SHA checks pass.
  - size: S

## Phase 769.2: Tests on the new image

- [x] M769.P2.T1 — Remove the filter-slant allowance from the MoonRay fog test, and carry the fog probe's criteria
  - files: `Tests/Scene/USDRenderMoonRay_Test.cpp` (~3104–3136)
  - approach: replace the per-pixel `spread` bounds (3c6fa31716) with fixed 1e-4-relative bounds on fog front/back depth at a 32 px frame's corner with the 3 px filter, batch and progressive. Add the fog probe's flatten check (batch and progressive flatten RMSE ≤ 6e-4) if no existing test covers it.
  - verify: green on T4's image; the new corner bounds are tighter than the overreach M258 recorded at the corner, so the old image would fail them.
  - size: M

- [x] M769.P2.T2 — Card in fog: flat alpha and RGB checked analytically
  - files: `Tests/Scene/USDRenderMoonRay_Test.cpp` (`ACardInsideFogHeldOutBehindItMatchesItsOwnDeepSamplesCutAtTheHolder`, ~3217–3340)
  - approach: render the whole scene flat; at 4,16 check alpha 1 − T_f·0.5·T_b (0.820) and R against the analytic 2.49, tolerance 0.02; keep the deep-cut reference.
  - verify: green on T4's image.
  - size: M

- [x] M769.P2.T3 — Deep fog either side of a part-present card matches the analytic density
  - files: `Tests/Scene/USDRenderMoonRay_Test.cpp`
  - approach: in the card-in-fog scene, each volume segment's −ln(1−A)/(zback−z) at pixel 15,12 (and the column-4 probe) within 2% of σ·slant, including the bins touching the card.
  - verify: green on T4's image.
  - size: M

**Verification gate:** on T4's image, a remote release gate is green with `ctest -R MoonRay` and then the full suite, including P2.T1 to P2.T3.

- 2026-12-05 — **Also in scope: false hard-surface blocking of volume rays (found in M258's gate).** In the `openexr2.0` deep format the sampler isn't the 8x8 grid, so rays' subpixel mask bits (`DeepBuffer.cc` ~198, ~457) collide; a ray that missed a presence surface can be treated as blocked by it (`isBlockedByHardSurface`, `DeepBuffer.h` ~249-267) and leaves the volume average. M258 made colour skip the same rays as alpha (moonray 814bd8e), so the result is consistent but averages fewer rays at presence edges. Fix: record per ray whether it actually hit the surface (or non-colliding masks), without changing hard-surface output.
- 2026-12-05 — **Also in scope: MoonRay flat alpha drops the fog in front of a presence surface (found in M258's review gate).** `PathIntegrator::computeRadiancePresence` sets `transparency = (1 - presence) * presenceTransparency` without the volume transmittance in front of the surface, so a half-presence card inside fog renders flat alpha 1 − 0.5·T_back instead of 1 − T_front·0.5·T_back (0.613 vs 0.820 measured). Fix both the scalar path (~1000, and the presence==0 early return) and the vectorized one (`PathIntegratorBundled.ispc`); then restore the alpha-vs-flat check in `ACardInsideFogHeldOutBehindItMatchesTheFlatRenderOfTheCutFog`.
- 2026-12-05 — **Widened: the same flat-path bug hits colour, not only alpha.** The fog behind a part-present surface is added without the in-front fog transmittance for RGB too. M258 - MoonRay Deep Output's card-in-fog test (gate run 47536021217, probe pixel 4,16) measured flat R 2.7333 = front 2.1427 + T_f·card + 0.5·behind 0.9026 (no T_f on the behind term); the analytic and deep-held-out answer is 2.49. The fix is the flat counterpart of fork commit ce38599 in `PathIntegrator::computeRadiancePresence`, applied to the radiance as well as the transparency. M258's test already compares against the deep render of the cut scene plus an analytic colour check; once fixed, add a check of flat RGB against the same analytic value (2.49 at 4,16).
- 2026-12-05 — **Also in scope: deep volume extinction is wrong in the bin holding a part-present surface (found in M258's gate).** In M258 - MoonRay Deep Output's card-in-fog scene at pixel 15,12 (fog σ 0.25, slant 1.0022, analytic 0.2505/unit), the whole-scene render gives 0.1156 and 0.1155/unit for 11.664–12.021 and 12.021–14.339 (the card, presence 0.5, sits at 12.021), but 0.2452 and 0.2871/unit for the neighbouring bins. With the fog cut at z = 13, 12.021–13.0105 gives A 0.15939, R 0.60545 (0.1755/unit, R/A 3.80 where emission/extinction is 4). Neither matches the analytic fog; the bin's extinction looks averaged with rays stopped at the card. Fix in the fork's deep volume segment recording (likely alongside the per-ray hard-surface fix above), and add a test that checks MoonRay's deep fog segments on both sides of a part-present card against the analytic density.
- 2026-12-06 — **Elaborated (opus consultant, PM calls).** The four fixes above fold into P1.T1–T3 on one rebased fork branch and one openmoonray commit on 9e836218, so one image build (~22 min) covers them. Docker is down on this host and the fork cannot compile locally, so a second agent reviews the fork diff before T4. **PM call:** the fog probe and `variants.sh` need `docker run`; their pass criteria move into gtests (P2.T1–T3), as M461 did with `MoonRayDeepFrame`, rather than onto a VM. **PM call:** "fails on the previous image" is shown by the new bounds being tighter than the overreach M258 recorded, not by a second gate on the old pin.
- 2026-12-06 — **Phase 1 in the fork (moonray natron/m769-volume-depth 575f6c8; openmoonray 67242f4 on 9e836218; pin 806cab500c).** T2 cause: in fog, path throughput falls below 1 − presenceQuality, so a 0.5 card goes stochastic and about half the rays stop at it; in the bin holding the card those rays counted as unblocked with only the in-front sigmaT, averaging the bin toward vacuum (−ln(0.45·e^−0.669 + 0.55·e^−0.089)/2.675 ≈ 0.116, as measured). Fix: a per-pixel-sample ray end (`mEndZ`) replaces the colliding 8x8 mask bits; in the bin where a ray ends its sigmaT is stretched over the bin, and extinction and radiance use the same counted-bin test. T3: scalar flat radiance already carried the front fog (throughput multiplied before the continuation copy); scalar alpha and the vectorised path (radiance and alpha, via `RayState::mPresenceFrontTransparency` in a former pad slot, set in `ShadeBundleHandler`) were fixed. An opus review found no compile blockers; its fixes: cutouts and presence-0 surfaces leave rays unblocked, vectorised presence 0 keeps the front volume radiance, material-less continuations keep the front alpha. **Known gap (not fixed):** a holdout volume in front of a part-present surface gives vectorised alpha `Tm·(1−p)·(1 − T_f·t_1)` more than scalar; an exact fix needs another RayState field and a prediction of the surface's shading path. Gtests cover progressive only (Arras has no batch mode).
- 2026-12-06 — **Gated.** Gate run 47603813444 built the image (fork compiled) and failed only the card-in-fog extinction at 15,12 (0.2407 / 0.2407 / 0.1684 per unit vs 0.2505). Cause (opus consultant): the progressive combine in `mergeSegments` treated a stored ray that had stopped at the card in an early pass as vacuum behind the stored segments. Fix moonray 9ce5d61 (a per-pixel count of stored samples that continue past the stored back), openmoonray fe7387a, pin 9fdf4a7bc6. Gate run 47615702338: MoonRay tests green, deep test 3/3. Full gate run 47646332324: 1209/1209, `VolumeRenderMoonRay` 5/5 (its earlier timeout was a MoonRay start-up hang, filed to the inbox).
