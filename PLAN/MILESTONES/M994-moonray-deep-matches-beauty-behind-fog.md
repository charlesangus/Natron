# M994 - MoonRay Deep Matches Beauty Behind Fog

Flattened MoonRay deep matches the beauty render where a part-transparent (presence) surface sits in or behind fog. From natron-executor-5's inbox entry of 2026-12-21, found in M958 - MoonRay Deep Fog Test Flakes: flattened deep differs from the beauty pixel for pixel by up to 0.18 in red at 16 samples in `USDRenderMoonRayDeepTest.ACardInsideFogHeldOutBehindItMatchesItsOwnDeepSamplesCutAtTheHolder` (`Tests/Scene/USDRenderMoonRay_Test.cpp` ~4298). Cause, read from the source and not yet confirmed: `PathIntegrator.cc:742-745` resolves presence at random below throughput 0.25, and the flat pass includes the fog in that throughput while the second pass, which gives the deep surfaces, ignores volumes (`mIgnoreVolumes`). Needs M958 merged.

## Scope

**In:**
- Confirming the cause: one render with presence quality 1, or printing pixel 17,24, with the probe in `tools/moonray-deep/` (`fog-probe.sh`, `fog_probe.py`, `mr_probe.cpp`).
- A fix in the MoonRay fork (`charlesangus/moonray`, the `moonray/moonray` submodule): store each resolved presence per depth in `DeepParams` during the first pass and reuse it when `mIgnoreVolumes` is set; check the vectorised path too.
- A new openmoonray fork commit, the new pin in `tools/ci/local/deps/pins-image.json` (the `openmoonray` entry: `commit`, `submodule_commits["moonray/moonray"]`, `version`, `asset`), and the dev image rebuild that follows (`tools/ci/local/build-moonray.sh` reads those pins; `tools/ci/local/dev-image-tag.sh` hashes them, so the image tag changes and `.github/workflows/dev-image.yml` publishes it).
- Asserting deep against flat over the whole frame in that test, bound about 0.01.

**Out:**
- Other MoonRay deep behaviour (cut at holdout, opacity-only), covered by M958.
- Cycles and Natron Utility deep.

**Edge cases:**
- Reusing resolved presence must keep the flat (beauty) pass bit-identical to what it was.
- Multiple presence surfaces along one ray: store per depth index, and cap at the existing `DeepParams` depth limit.
- The probe renders are noisy; compare with fixed seeds and pixel samples (the test sets `pixelSamples(4)` ~4303).

**Assumptions:**
- Confirmed in the repo: the pin fields in `pins-image.json` (openmoonray commit a5254a1ef9ea, `moonray/moonray` submodule d9dd91a4e340) and the test at the line above. Unverified: the fork's `PathIntegrator.cc:742-745` and `DeepParams` (the fork source is not in this checkout), and the cause itself, which is task T1.

## Phase 994.1: Confirm and fix in the fork

- [ ] M994.P1.T1 — Confirm the cause
  - files: `tools/moonray-deep/mr_probe.cpp`, `tools/moonray-deep/fog-probe.sh`, `tools/moonray-deep/fog_probe.py` (read; extend only for a presence-quality option); the fork's `PathIntegrator.cc` (~742-745)
  - approach: in natron-dev, render the card-in-fog scene of the test with deep and flat at presence quality 1 (the MoonRay scene variable for presence quality) and compare pixel 17,24 and the frame; if the difference vanishes, the random presence resolution is the cause. Record the numbers in Decisions. If not, stop and report to the user with what was found.
  - verify: Decisions records deep-minus-flat with presence quality 1 and the default.
  - size: M
- [ ] M994.P1.T2 — Failing test: deep matches the beauty across the frame
  - files: `Tests/Scene/USDRenderMoonRay_Test.cpp` (the test at ~4298; its flat comparison near the end)
  - approach: render the beauty of the same scene (not held out) and assert flattened deep equals it per pixel within 0.01 in RGBA over the whole frame, with the fixed seed the test already uses. Mark nothing skipped: the test fails on main.
  - verify: it fails on main with a difference above 0.01 (about 0.18).
  - size: M
- [ ] M994.P1.T3 — Fork fix: reuse resolved presence in the deep pass
  - files: the fork's `moonray/moonray` `PathIntegrator.cc` and `DeepParams` (scalar and vectorised paths); a branch of `charlesangus/moonray`
  - approach: in the first (flat) pass store each resolved presence per depth in `DeepParams`; when `mIgnoreVolumes` is set, read the stored value instead of resolving at random. Commit to the fork, push, bump the `openmoonray` super-repository's submodule and note the new commits. Record the fork SHAs in Decisions.
  - verify: `fog-probe.sh` shows deep equals flat within noise on the T1 scene.
  - size: L
- [ ] M994.P1.T4 — New pin and image rebuild
  - files: `tools/ci/local/deps/pins-image.json` (`openmoonray` entry: `commit`, `version`, `asset`, `submodule_commits["moonray/moonray"]`; `sha256` stays null unless the asset is mirrored), `tools/ci/local/build-moonray.sh` (read), `tools/ci/local/dev-image-tag.sh`
  - approach: edit the pin to the new super-repository commit and moonray submodule SHA, set `version` to its first 12 hex digits and `asset` to `openmoonray-<version>.tar.gz`. Push the branch so `dev-image.yml` builds the new image tag; wait for it before the gate. A pin edit changes the image tag, so no gate may run against the old image.
  - verify: the dev image builds; `USDRenderMoonRayDeepTest.*` run on it.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests` on the new image, PR CI green, with the T2 test (whole-frame deep against flat, bound 0.01) passing five consecutive runs. Not applicable: GUI bench.
