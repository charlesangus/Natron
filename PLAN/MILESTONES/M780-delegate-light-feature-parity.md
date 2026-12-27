# M780 - Delegate Light Feature Parity

This milestone extends M664 - Delegate Light Unit Parity's level testing past brightness by light type. A new table-driven suite, `DelegateLightFeatures`, is built on the shared `Tests/Scene/LightLevelsTestUtils.h`. It renders cylinder lights, colour temperature, diffuse and specular multipliers, `ShapingAPI` cones, softness, focus and IES profiles, `ShadowAPI` settings and each dome texture format on Storm, Cycles and MoonRay. Each result is compared with an analytic UsdLux reference taken from the pinned USD's `usdLux/schema.usda` formulas and `UsdLuxBlackbodyTemperatureAsRgb`. Where no closed form exists, the reference is the Natron Utility renderer, whose own UsdLux conformance is covered by `Tests/Scene/NatronUtilityLights_Test.cpp`. Each mismatch is fixed where it lives, as in M664:
- **Natron:** `Engine/Nodes/Scene/StormLightUnitsFilter.{h,cpp}` or other Natron-side translation.
- **The Cycles fork:** `charlesangus/cycles`, with hdCycles under `src/hydra/light.cpp`.
- **The hdMoonray fork:** `lib/hydramoonray/Light.cc`, inside the `charlesangus/openmoonray` super-repo.

Any deviation that cannot be fixed is pinned in the table as a known factor or "ignored" and recorded in `## Decisions`. Untested light features are a gap in the 2026-12-05 UsdLux coverage review.

## Scope

**Out:**
- Light filters: M779 - USD Light Filters probes their support.
- Light linking: M567 - USD Light Linking probes it.

## Phase 780.1: Feature test

- [x] M780.P1.T1 — Extend the shared light-level helper with the scenes, measurements and UsdLux references the feature cases need
  - files: `Tests/Scene/LightLevelsTestUtils.h`, `Tests/Scene/DelegateLightFeatures_Test.cpp` (new, reference self-tests only), `Tests/CMakeLists.txt`
  - approach: Add the following to the `LightLevelsTestUtils` namespace and leave every existing function's behaviour unchanged.
    - **Measurement.** A per-channel mean (`meanRgb`) and a region mean (the mean over a pixel rectangle) next to `meanLevel`, with the frame size as a parameter (default `kSize`).
    - **Scene options for `litCard`,** all defaulting to today's scene. The camera height is a parameter, so cone and shadow cases see a wide enough patch; today the frame spans about 4.2 units at z = 0. Also add an optional occluder card between the light and the card, and an optional specular surface: `specularColor` non-zero, roughness as a parameter.
    - **IES files.** An IES writer that writes a tiny LM-63 text profile to a temp directory, modelled on `kIesProfile` in `NatronUtilityLights_Test.cpp` ~381, and on `WhiteEnvironment` for cleanup.
    - **UsdLux reference functions,** coded from the formulas in the pinned `pxr/usd/usdLux/schema.usda` (a copy is at `.local/tmp/usd-src/src/pxr/usd/usdLux/schema.usda`): cone smoothstep with softness, focus with focusTint, IES angleScale and IES normalize. Colour temperature calls `UsdLuxBlackbodyTemperatureAsRgb` (`pxr/usd/usdLux/blackbody.h`).
    - **Cylinder reference.** A quadrature integrator that gives the irradiance at a card point from a uniformly emitting surface, used for the cylinder, which has no closed form.

    No fixture files: everything is generated at run time (LFS quota). The bundled gtest is old: no GTEST_SKIP and no ASSERT_TRUE on a raw pointer. Keep the `...OrSkip` print-and-return pattern.
  - verify: DelegateLightFeatures' reference self-tests pass. The integrator reproduces the closed-form disk and rect irradiance of `lightCases` within 0.5%. The cone, focus and IES functions match hand-computed values at three angles. ctest DelegateLightLevels and CyclesLightLevels print the same levels as before.
  - size: M
- [x] M780.P1.T2 — Generate one dome environment in every texture format
  - files: `Tests/Scene/LightLevelsTestUtils.h`, `Tests/Scene/DelegateLightFeatures_Test.cpp`
  - approach: Add a generator that writes one analytic environment, defined as a function of world direction, as small half-float EXRs in each `inputs:texture:format`: automatic (a latlong file), latlong, mirroredBall, angular and cubeMapVerticalCross. Use the direction conventions UsdLux documents for `DomeLight` under the default pole axis. Use a two-colour environment, one colour on the +Z hemisphere the card faces and another on -Z, so a wrongly oriented mapping shows up as the wrong colour, not just a wrong level. Keep each image at 64 px or less on its long side. The pole axis stays at Scene; `DomeLight_1` is not a case.
  - verify: DelegateLightFeatures self-test: sampling each generated image with the format's own inverse mapping at six axis directions returns the environment's colour there within 1%.
  - size: M
- [x] M780.P1.T3 — Table-driven per-delegate feature test against UsdLux references
  - files: `Tests/Scene/DelegateLightFeatures_Test.cpp`, `Tests/SuiteProperties.cmake`
  - approach:
    - **Table.** One `FeatureCase` table, run by `StormMatchesUsdLux`, `CyclesMatchesUsdLux` and `MoonRayMatchesUsdLux` tests that use the same skip helpers and settings as `DelegateLightLevels_Test.cpp` (`cyclesSettings(true)`, `moonRaySettings()`, parity on). Each case has a name, a light USDA snippet, the scene options, a measurement (frame mean, per-channel mean or named regions) and a UsdLux expected value. It also has a per-delegate expectation: `matches`, `knownFactor` (scalar or RGB), or `ignored`. `ignored` means the render equals the same case with the feature removed, within noise, as in the honoured/ignored verdicts of `USDLightFilterDelegates_Test.cpp`.
    - **Cases.**
      - Cylinder: unnormalized and normalized, treatAsLine off.
      - Colour temperature: 3200 K and 9000 K on a sphere and on a dome.
      - Diffuse multiplier: 0.5 and 0 on the grey card.
      - Specular multiplier: 0 and 2 on the specular card. Expected: the specular part (level minus the specular-0 level) scales by the multiplier.
      - Cone angle: 20° inside and outside regions.
      - Cone softness: 0.5, regions at three radii across the fade.
      - Focus: 4, with and without focusTint.
      - IES profile: plain, angleScale ±0.5, normalize on.
      - Shadows, under an occluder: shadow enable off, shadow colour, shadow distance and shadow falloff.
      - Dome: each texture format from P1.T2.
    - **Runtime.** 32 px frames for mean cases and 64 px for region cases. Keep Cycles at `fixedSampling(64)` unless a region's noise exceeds a quarter of the tolerance.
    - **Tolerance.** `kTolerance` (5%), or a per-case tolerance with its reason in a comment.
    - **Output and pinning.** Print every level, expectation and ratio. Pin every deviation measured on the first gate as `knownFactor` or `ignored`, so the suite passes. Any later unexpected deviation fails.
    - **Registration.** Register the suite in `SuiteProperties.cmake` with `_natron_light_link_env` (REQUIRE_GL, plus CYCLES and MOONRAY when bundled), so no delegate passes by skipping. If the measured time is over 300 s, add a `_natron_long_suite_timeouts` entry with that time.
  - verify: ctest DelegateLightFeatures passes on the gate image with all three delegates present and none skipped. The printed table, with every pinned case and its factor, is recorded in `## Decisions`. The suite's wall time is recorded.
  - size: L
- [x] M780.P1.T4 — Trace each pinned deviation to its cause and owner
  - files: read-only: `.local/tmp/openusd-v25.08/pxr/imaging/hdSt/light.cpp` and `simpleLightingShader.cpp`, the Cycles fork's `src/hydra/light.cpp` at the pinned `cycles` commit in `tools/ci/local/deps/pins-image.json`, hdMoonray `lib/hydramoonray/Light.cc` at the pinned `openmoonray` `submodule_commits`, `Engine/Nodes/Scene/StormLightUnitsFilter.cpp`
  - approach: For each case P1.T3 pinned, find where the value is lost or mis-scaled: Hydra translation, delegate mapping, or a missing feature in the renderer core. Return one row per case: cause (file and line), owner (Natron, Storm filter, Cycles fork or hdMoonray fork) and verdict. The verdict is **fix** when the renderer core has the mechanism and only the translation is wrong or missing. It is **pin** when the core lacks the feature: Storm's fixed lighting shader (no IES or cone softness, latlong-only dome prefilter, `hdSt/light.cpp` ~246), or Cycles having no cylinder light. A fix behind `natron:matchLightLevels` keeps parity-off renders as the renderer gives them outside Natron (M664 user decision, 2026-12-18). No code change.
  - verify: every pinned case has a row with cause, owner and verdict, and the PM has recorded them in `## Decisions`. Each pin verdict is filed to `.plan/PLAN/INBOX.md`.
  - size: L

## Phase 780.2: Fixes

- [x] M780.P2.T1 — Natron side: correct the Storm and Natron-owned deviations P1.T4 marked "fix"
  - files: `Engine/Nodes/Scene/StormLightUnitsFilter.{h,cpp}`, other Natron files P1.T4 names, `Tests/Scene/DelegateLightFeatures_Test.cpp`
  - approach: Extend the Storm-only filtering scene index from M664 (per render instance, gated on `natron:matchLightLevels`) for corrections that are data-only. Examples: a focus mapping onto Storm's spot falloff, or a colour-temperature normalisation. Forward dirtying of each input it reads, as the filter does for `intensity`, `normalize` and `radius`. Apply other Natron-side fixes where P1.T4 located them. Flip each fixed case to `matches`. If P1.T4 assigned none here, record "none" in `## Decisions` and check the box.
  - verify: ctest DelegateLightFeatures, with the fixed Storm cases at `matches`. DelegateLightLevels (including its Storm parity-off and live-edit tests), USDRenderStormTest and StormPtexBindingFilter pass.
  - size: M
- [x] M780.P2.T2 — Cycles fork: correct the deviations P1.T4 assigned to hdCycles, and re-pin
  - files: Cycles fork `src/hydra/light.cpp` (branch `natron/f38-lights`, stacked on M782 - Geometry Light Node's commits and pin), `tools/ci/local/deps/pins-image.json` (`cycles` `url`, `version`, `asset`, `sha256`), `Tests/Scene/DelegateLightFeatures_Test.cpp`
  - approach: Fix each assigned case in hdCycles' light sync, gated on `natron:matchLightLevels` as Cycles' existing parity correction is. Push the branch. Re-pin per `tools/ci/local/README.md` "Cycles layer" (the pin now lives in `pins-image.json`, not the Dockerfile ARGs the README names) and run `tools/ci/local/check-image-pins.sh`. Flip the fixed cases. If none were assigned, record "none" and make no re-pin.
  - verify: on the rebuilt image, DelegateLightFeatures' Cycles cases pass with the fixed ones at `matches`. CyclesLightLevels, DelegateLightLevels, CyclesDelegate, USDRenderCyclesTest and USDLightLinkDelegates pass.
  - size: L
- [x] M780.P2.T3 — hdMoonray fork: correct the deviations P1.T4 assigned to MoonRay, and re-pin
  - files: hdMoonray fork `lib/hydramoonray/Light.cc` (branch `natron/f38-lights`, stacked on M782 - Geometry Light Node's commits and pin), the `charlesangus/openmoonray` gitlink on a branch from F38's pinned `openmoonray` commit, `tools/ci/local/deps/pins-image.json` (`openmoonray` `commit`, `submodule_commits`, `version`, `asset`, `sha256`), `Tests/Scene/DelegateLightFeatures_Test.cpp`
  - approach: Fix each assigned case in hdMoonray's light translation, honouring `natron:matchLightLevels` as M664's branch `natron/m664-light-parity` does. Push hdMoonray before the super-repo, then follow the README "MoonRay layer" steps 1–5 (`mirror.py --snapshot-only`, then `upload`), with no force-push. Before cutting the branch, check that the M496 arras fix (`natron/v2026.29.1-m496`) is an ancestor of the base. Flip the fixed cases. If none were assigned, record "none" and make no re-pin.
  - verify: on the rebuilt image with `NATRON_TEST_REQUIRE_MOONRAY=1`, DelegateLightFeatures' MoonRay cases pass with the fixed ones at `matches`. DelegateLightLevels, MoonRayDelegate, USDRenderMoonRayTest, USDRenderMoonRayLiveTextureTest and USDLightFilterDelegates pass.
  - size: L

## Phase 780.3: Docs

- [x] M780.P3.T1 — State per-delegate support for each light feature in the USDLight docs
  - files: `Engine/Nodes/Scene/docs/USDLight.md`
  - approach: Add a "Renderer support" section after "Shadow" with a table in the style of `docs/USDLightFilter.md`'s. Rows: Cylinder, Color Temperature, Diffuse, Specular, Cone Angle, Cone Softness, Focus, Focus Tint, IES File, IES Angle Scale, IES Normalize, each Shadow input, and each Dome Texture Format. Columns: Storm, Cycles, MoonRay. Cells are "yes", "approximate" (with a short note) or "no", taken from the final DelegateLightFeatures table and `## Decisions`. Add one sentence saying the table describes Light Unit Parity on. No other application is named. In "Types", link the existing "MoonRay has no portal light" line to the table.
  - verify: every row matches the suite's final expectation for that case. Review the table against the printed gate table. `tools/docs` builds, if the doc build lints node docs.
  - size: M

**Verification gate:** on the image with any new Cycles and openmoonray pins, run `ctest -R '^(DelegateLightFeatures|DelegateLightLevels|CyclesLightLevels|CyclesDelegate|MoonRayDelegate|USDRenderStormTest|USDRenderCyclesTest|USDRenderMoonRayTest|USDRenderMoonRayLiveTextureTest|StormPtexBindingFilter|USDLightLinkDelegates|USDLightFilterDelegates|USDLightTest)$'`. It passes with `NATRON_TEST_REQUIRE_GL=1`, `NATRON_TEST_REQUIRE_CYCLES=1` and `NATRON_TEST_REQUIRE_MOONRAY=1`, with no delegate skipped. Every remaining `knownFactor` or `ignored` case has a `## Decisions` entry, and USDLight docs state support for every case.

## Decisions
- 2026-12-26 — (planning) A new suite, DelegateLightFeatures, on the shared `LightLevelsTestUtils.h`, rather than more cases in DelegateLightLevels. This keeps each ctest entry's runtime and timeout bounded and leaves M664's suite as its own regression check. "One table-driven test" is the `FeatureCase` table shared by the three delegate tests.
- 2026-12-26 — (planning) Fix-or-pin rule: fix when the renderer core has the mechanism and only translation is wrong; pin when the core lacks the feature (Storm's fixed lighting shader, Cycles' missing cylinder light). Pins are filed to the inbox, not fixed here. Every fix honours Light Unit Parity (`natron:matchLightLevels`), so parity-off renders still match each renderer outside Natron.
- 2026-12-26 — (planning) Fork branches are cut from the pins on `feature/f38-scene-authoring-and-lighting` (cycles `40694da2c173`, openmoonray `75d119c5f067`), which differ from main's (`9d7eccb94ea5`, `f995909beb43`). Check after the F38 main sync (d643813254) which pins F38 now carries; cut from those. Both re-pins ride one image build and one gate.
- 2026-12-26 — (planning) The reference renderer is the Natron Utility renderer (`kRenderDelegateUtilityId`); it is a reference only, not a measured column. Dome-format conventions (mirroredBall, angular) follow UsdLux wording, cross-checked against the Utility renderer if the spec is ambiguous.
- 2026-12-26 — Fork work shares one branch per fork, `natron/f38-lights`, with M782 - Geometry Light Node (which pins first); one pin chain, no conflicting branches.
- 2026-12-26 — Gate 1 (run 52007800338, fast) feature table: Storm 45/129, Cycles 24/129, MoonRay 42/129 match UsdLux. Pinned at 93889d1586 (Storm 14 ignored / 2 knownFactor / 1 knownLevel; Cycles 17 / 6; MoonRay 15 / 4); added `knownLevel` (Storm draws no shadow) and `knownFactors` (Cycles cone softness, one factor per probe). Table: `.local/tmp/m780-feature-table.txt`.
- 2026-12-26 — P1.T4 trace (`.local/tmp/m780-p1t4-trace.md`). **Fix** — Storm filter: cylinder scale (×2 unnormalized, ×1/π normalized), cone+focus on sphere lights by retyping shaped sphereLight → diskLight. Cycles fork: colour temperature via UsdLux blackbody RGB under parity, diffuse/specular 0 via ray-visibility flags, cone softness + focus/focusTint + IES (candela scale, emission-direction lookup, angleScale, normalize) as one shaping-graph change, mirroredBall dome. hdMoonray fork: colour temperature via UsdLuxBlackbodyTemperatureAsRgb under parity, diffuse 0 via visible_diffuse_*, shadow:distance → max_shadow_distance, shadow:enable via a private shadow-link category. **Pin** (renderer limits): Storm — no cone softness/focusTint/IES, no shadows, latlong dome only; Cycles — no cylinder light, diffuse/specular only at 0, no shadow colour/distance/falloff, no angular/cubeMap dome; MoonRay — diffuse/specular only at 0, no focus, no IES, no shadow colour/falloff, latlong dome only. **Test** — ies aimed-up case needs cone:angle 180; IES baseline floor too high (every IES row reads ignored); MoonRay gloss reference renders 0 so specular matches are vacuous.
- 2026-12-26 — (user) Dome texture formats: document the per-renderer latlong limits here; no conversion in the render path (dome textures are latlong in practice). A generic spherical conversion node is follow-up M1112 - Spherical Projection Convert.
- 2026-12-27 — Gate 3 (run 52057573016, fast, e241885b56): DelegateLightFeatures passes with all three delegates (81 s wall time; no long-suite timeout needed). Final probe matches: Storm 20/43, Cycles 34/43, MoonRay 20/43; every other probe pinned as a renderer limit with its reason. Forks: Cycles 5f60d9b05e7b, hdMoonray 04777093f854 (openmoonray 64940618d627). P1-P2 code: 296c42eaba, 93889d1586, 7eb7ed146d, f171736e9b, e241885b56.
- 2026-12-27 — Final gate (run 52092181806, release, 94ddfb3603 with F38/M782 merged in): all 21 suites pass, including USDGeometryLight*, with Cycles and MoonRay required.
- 2026-12-27 — Review round 1 (Codex): 9 fixed, 1 declined (wide-cone fallback is a bug fix). M1119's leak fixed here too. Gate 6 green (run 52143941792, 21 suites). Merged into F38 as 4bf876dec8 (PR #859).
