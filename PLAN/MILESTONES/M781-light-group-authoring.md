# M781 - Light Group Authoring

Cycles and Nucleon Utility already render light-group AOVs. The Cycles fork reads a light's group from `inputs:cycles:lightgroup` (`src/hydra/light.cpp` ~212) and geometry's from `primvars:cycles:lightgroup`. `UtilityLight.cpp` ~233 reads `inputs:lightgroup` or `inputs:cycles:lightgroup`. `AovLayers.cpp` names the `cycles:lightgroup:<g>` and `lightgroup:<g>` layers. But no node assigns a light to a group, and requesting the AOVs means typing them into USDRenderSettings' Custom AOVs table. MoonRay per-light AOVs need a light path expression naming the light's label, and how hdMoonray sets a light's label is unknown. This milestone closes the light-group gap from the 2026-12-05 UsdLux coverage review.

## Scope

**In:**
- A Light Group knob (string, empty = none) on USDLight, authoring the neutral `inputs:lightgroup`, which Utility reads, plus Cycles' `inputs:cycles:lightgroup` and MoonRay's mapping from P1.T1.
- USDRenderSettings lists the light groups found on its input stage as tickable AOVs per renderer (`cycles:lightgroup:<g>`, `lightgroup:<g>` for Utility, MoonRay's LPE form), alongside M256's checklist.
- A MoonRay fork change if P1.T1 finds no way to label a light from USD.
- Docs, ctest coverage, an Xvfb GUI script with screenshots at 1920x1080.

**Out:**
- Light groups on emissive geometry (`primvars:cycles:lightgroup`): authored with USDSetAttribute today; a knob for it belongs to M782 - Geometry Light Node.
- A light-group column in M573 - USDLightMixer Node: no milestone.
- Storm: no light-group AOVs.
- The world's light group: already the `lightgroup` knob in USDRenderSettings' Cycles World group.

**Edge cases:**
- Empty Light Group: nothing authored.
- A group name with characters a layer name can't hold: `AovLayers` already maps names; a name that still fails is warned about in USDRenderSettings.
- Lights inside unloaded payloads: not listed (no payload loading without user action); their groups can still be typed into Custom AOVs.
- A group present on the stage for one frame only: listed while it exists; a ticked group that vanishes keeps its RenderVar and renders black.

**Assumptions:**
- hdMoonray translates a light attribute to MoonRay's light `label`, usable in a `lpe:` AOV such as `C<RD>[<L.'group'>]`. Unverified; P1.T1 settles it.

## Phase 781.1: MoonRay probe

- [x] M781.P1.T1 — Find how a USD light gets a MoonRay label (a07871754f; test unbuilt)
  - files: `build/forks/hdMoonray/lib/hydramoonray/Light.cc` (read), `Tests/Scene/USDRenderMoonRay_Test.cpp`
  - approach: Read hdMoonray's light sync for a label or `moonray:*` attribute pass-through on lights (primvar overrides exist for geometry in `Primvars.cc` ~183). Write a test rendering two labelled sphere lights with one `lpe:` AOV per label, and check that the AOVs split the lighting. Record the attribute, the LPE form and whether a fork change is needed in `## Decisions`.
- 2026-12-25 (user): the four GUI screenshots (Light Group knob, Cycles Light Groups list, key and fill layers; GUI regate 51832897762) approved.
  - verify: the test passes with the found attribute, or a fork change is recorded as needed and P1.T2 is kept.
  - size: M
- [x] M781.P1.T2 — (not needed: hdMoonray passes moonray:label through) hdMoonray reads the light group as the light's label (only if P1.T1 needs it)
  - files: hdMoonray fork light sync, openmoonray super-repo submodule pointer, `tools/ci/local/Dockerfile` (`NATRON_MOONRAY_COMMIT`), `Tests/Scene/USDRenderMoonRay_Test.cpp`
  - approach: Map `inputs:lightgroup` (or a `moonray:label` input if one is closer to upstream) onto the RDL light's `label`. Commit to the hdMoonray fork's Natron branch, bump the submodule in `charlesangus/openmoonray` `natron/v2026.29.1`, and re-pin per `tools/ci/local/README.md`. If P1.T1 found an existing path, check this task off as not needed and record that.
  - verify: on the rebuilt image, P1.T1's test passes with the group attribute alone.
  - size: M

## Phase 781.2: Authoring

- [x] M781.P2.T1 — Light Group knob on USDLight
  - files: `Engine/Nodes/Scene/USDLight.{h,cpp}`, `Tests/Scene/USDLight_Test.cpp`
  - approach: A `lightGroup` string knob ("Light Group") after the common inputs, on every type, authoring `inputs:lightgroup` and `inputs:cycles:lightgroup` when non-empty, plus the MoonRay attribute from P1.T1 if it differs. Write them through one function, which M1051 - Lights Through Integrations later moves into the renderers' integrations. Not animatable.
  - verify: ctest USDLight: empty authors nothing; a name authors the attribute(s); a Cycles render with two grouped lights gives two `cycles:lightgroup:*` layers that sum to the beauty's direct light.
  - size: M
- [x] M781.P2.T2 — Stage light groups in the USDRenderSettings AOV checklist
  - files: `Engine/Nodes/Scene/USDRenderSettings.{h,cpp}`, `Engine/Nodes/Scene/docs/USDRenderSettings.md`, `Tests/Scene/USDRenderSettings_Test.cpp` (or the existing render settings test)
  - approach: Find where M256 fills the per-renderer AOV checklist. Add a "Light Groups" sub-list per renderer, filled from the distinct group attributes on the input stage's lights (and geometry primvars), listed off the UI thread with a generation counter as other stage listings do. Ticking one authors a RenderVar: Cycles `cycles:lightgroup:<g>`, Utility `lightgroup:<g>`, MoonRay the LPE from P1.T1. A ticked group missing from the stage stays listed, marked missing.
  - verify: ctest: two groups on the input list per renderer; ticking authors the right RenderVar per renderer; a removed group stays ticked and marked missing.
  - size: L

## Phase 781.3: Docs and GUI check

- [x] M781.P3.T1 — Docs and GUI script
  - files: `Engine/Nodes/Scene/docs/USDLight.md`, `Tests/gui/m781_light_groups.py` (new)
  - approach: Document Light Group and the per-renderer attributes. The GUI script sets two lights' groups, ticks both groups for Cycles in USDRenderSettings, renders, and screenshots the parameters panel and each light-group layer in the viewer at 1920x1080.
  - verify: the script passes under Xvfb and the user OKs the screenshots.
  - size: M

**Verification gate:** build and ctest green (USDLight, USDRenderSettings, USDRenderCycles, USDRenderMoonRay with `NATRON_TEST_REQUIRE_MOONRAY=1`, Utility AOV tests) on the image carrying any new MoonRay pin; the M781 GUI script passes under Xvfb with screenshots approved by the user.

## Decisions

- 2026-12-24 — `inputs:lightgroup` is the shared attribute, with each renderer's own written beside it (user): a renderer's private name shouldn't be the format every other renderer reads.
- 2026-12-25 — **MoonRay light label:** hdMoonray's light sync (Light.cc ~195-236) asks the delegate for `moonray:<attr>` for every RDL Light attribute, and USD's LookupLightParamAttribute falls back to the plain prim attribute, so a light's MoonRay label is the attribute `moonray:label` (no `inputs:` prefix). No fork change (P1.T2 not needed). Per-group AOV: `lpe:C<RD>[<L.'<group>'>]`. Unverified until the first MoonRay test run.
- 2026-12-26 — Merged into F38 - Scene Authoring And Lighting as 417a302810 (#829). gate4 1748/1749 (GeoDisplayMarkers flake only); PR CI 51934610486 green.
