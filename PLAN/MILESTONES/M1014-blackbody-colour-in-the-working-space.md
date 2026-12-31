# M1014 - Blackbody Colour In The Working Space

Follow-up from M893 - Volume Look In USDVolumeMaterial (review finding, PR #777).

**Goal:** USDVolumeMaterial's Blackbody emission produces the same colour in every renderer whatever the project working space is. Today Storm (natronVolume.glslfx) and MoonRay (RampMap Planck stops) author `getBlackbodyEmission`'s linear Rec.709 values unchanged, while Cycles' `blackbody` node converts into the scene's own working space; every other colour knob on the node is documented as "in the project working space". The tooltip currently documents the mismatch.

The default project (ACES 2.0 Studio, working space ACEScg) is already wrong for Storm and MoonRay: their Rec.709 numbers are read as ACEScg. Cycles is right there only because the preference config Natron exports as `OCIO` (Engine/Settings.cpp ~3070) has ACEScg as `scene_linear`, and Cycles reads that config (cycles fork src/util/colorspace.cpp ~767-822, src/scene/shader.cpp ~995-1010), never the project's. The matrix comes from `ProjectColorManagement::getWorkingToXYZ` (Engine/ProjectColorManagement.h ~207), as RawInputColor.cpp ~495-506 uses it.

## Scope

**In:**
- Storm and MoonRay Blackbody colour converted XYZ → project working space; re-authored when the working space or config changes.
- Cycles Blackbody colour brought into the project working space per Q1.
- Render tests in ACEScg and Linear Rec.709 that compare each renderer's hue with the working-space Planck colour; tooltip updated.

**Out:**
- Cycles textures, sky and other colour paths that use Cycles' own `scene_linear` (LiveTextureSceneIndex.cpp ~509-510): a new stub, "Cycles Colour Config Follows The Project", if Q1 = A.
- Other Planck/temperature colours (lights, white balance).

**Edge cases:**
- Working space with no matrix (log, e.g. ACEScct; `getWorkingToXYZ` false): keep linear Rec.709 and add a node status warning beside the empty-temperature one (USDVolumeMaterial.cpp ~1555-1557). No toast.
- No project or invalid config: Rec.709, as today.
- Animated Kelvin Min/Max: the matrix is constant, so only the existing time samples (USDVolumeMaterial.cpp ~1183-1196) carry over.
- Negative components after conversion: clamp to 0 in the working space, not before.
- Exports bake working-space numbers, like the node's other colours.
- Storm default volume material (StormVolumeDefaultMaterial.cpp) never turns the blackbody on; the new glslfx inputs default to the Rec.709 rows, so it is unchanged.

**Assumptions:**
- Storm and MoonRay render outputs are read back as working-space values with no conversion.
- Cycles runs in-process and shares `OCIO::GetCurrentConfig()` with Natron.
- `setValueFromID("Linear Rec.709 (sRGB)")` on the project `workingSpace` knob works as in Tests/ProjectOCIO_Test.cpp ~250-256.
- A push to hidden `ocioConfigFile`/`ocioWorkingSpace` knobs re-authors a scene node (pattern from USDOpenPBR; its re-author path is unchecked — P1.T2 proves it).

## Open questions

- Q1 (user): should Cycles' `scene_linear` follow the project config and working space (B: Cycles fork change or `OCIO::SetCurrentConfig`; fixes textures too; pin bump, process-wide), or should M1014 compensate locally after `cycles_blackbody` (A: self-contained; identity in the default setup; still correct after a later B)? Consultant recommends A plus a stub for B. Phase 1014.3 depends on it.

## Phase 1014.1: Working-space Planck colour for Storm and MoonRay

- [x] M1014.P1.T1 — Failing authoring tests: MoonRay ramp colours and Storm inputs in the working space
  - files: Tests/Scene/USDVolumeMaterial_Test.cpp
  - approach: New TEST_Fs beside TheBlackbodyIsAuthoredForMoonRay (~1042), in the default ACEScg project and again after switching the project `workingSpace` knob to "Linear Rec.709 (sRGB)" (helper as Tests/ProjectOCIO_Test.cpp ~250). Expected colour = inverse(getWorkingToXYZ) · Rec709→XYZ · getBlackbodyEmission(t), built in the test from existing API only, so it compiles today. Assert the RampMap `colors` within 1e-4 relative. For Storm, assert three authored row inputs (`blackbodyXyzToWorkingR/G/B`) equal the rows of inverse(getWorkingToXYZ). Old gtest: no GTEST_SKIP.
  - verify: builds; the ACEScg cases fail and the Rec.709 MoonRay case passes.
  - size: M → sonnet
- [x] M1014.P1.T2 — Convert the Planck colour into the working space for MoonRay, re-authoring on change
  - files: Engine/Nodes/Scene/USDVolumeMaterial.{h,cpp}
  - approach: Add `getBlackbodyEmission(double kelvin, const double xyzToWorking[9])`, applying the matrix to blackbodyXYZ (~410) then clamping; the one-argument form keeps the Rec.709 matrix (~442-444). Add a helper that inverts the project's getWorkingToXYZ and returns false for no matrix. Use it in MoonRay's colorsAt (~1174-1181). Add hidden non-persistent `ocioConfigFile`/`ocioWorkingSpace` KnobStrings as OcioSpaceKnobs.cpp ~87-102 does, so Project::pushOCIOConfigToNode (Project.cpp ~558-569, NodeMain.cpp ~239) re-authors the node. Add the no-matrix status warning (Scope edge case).
  - verify: T1's MoonRay cases pass; a new case switches the working space after authoring and sees the ramp colours change.
  - size: M → sonnet
- [x] M1014.P1.T3 — Storm shader takes the XYZ→working matrix
  - files: Engine/Nodes/Scene/shaders/natronVolume.glslfx, Engine/Nodes/Scene/USDVolumeMaterial.{h,cpp}
  - approach: Add vec3 params `blackbodyXyzToWorkingR/G/B`, defaulting to the Rec.709 rows, and replace the constant `xyzToRec709` in natronVolumeBlackbody (glslfx ~427-432; mind GLSL's column-major mat3). Add kUSDVolumeMaterialStorm* defines (h ~130) and author the rows in Storm's blackbodyOk (cpp ~1445-1449) from T2's helper.
  - verify: T1's Storm case passes; TheStormShaderCarriesTheBlackbodyWeights (~1524) still passes.
  - size: M → sonnet

## Phase 1014.2: Render parity for Storm and MoonRay

- [x] M1014.P2.T1 — Render tests compare the hue with the working-space Planck colour
  - files: Tests/Scene/USDVolumeMaterial_Test.cpp (USDVolumeMaterialStorm ~1614), Tests/Scene/MoonRayVdbMapRender_Test.cpp (~664)
  - approach: Run the existing BrightensAndWhitens loops in ACEScg and Linear Rec.709 (INSTANTIATE_TEST_CASE_P or two TEST_Fs). Weight luminance with getWorkingLuma, not hard-coded Rec.709 weights. Add b/r and g/r checks against the working-space expected colour within 5%.
  - verify: USDVolumeMaterialStorm and MoonRayVdbMapRender pass in both spaces; reverting T2/T3 locally fails the ACEScg case.
  - size: M → sonnet

## Phase 1014.3: Cycles (depends on Q1; tasks written for option A)

- [ ] M1014.P3.T1 — Cycles' XYZ→scene_linear matrix, computed as Cycles does
  - files: Engine/Nodes/Scene/USDVolumeMaterial.cpp (or a small CyclesColour helper beside CyclesSettings.cpp), Tests/Scene/USDVolumeMaterial_Test.cpp
  - approach: Mirror get_xyz_to_scene_linear_rgb (cycles colorspace.cpp ~767-822) on OCIO::GetCurrentConfig(): the aces_interchange role with the AP0→XYZ D65 matrix, else the XYZ role, else Rec.709. Combine it with T2's XYZ→working to get a matrix from Cycles' space to the working space, reporting identity within 1e-5.
  - verify: unit test: identity in the default setup; with the project working space set to Linear Rec.709, it equals ACEScg→Rec.709 within 1e-4.
  - size: M → sonnet
- [ ] M1014.P3.T2 — Author the correction after cycles_blackbody
  - files: Engine/Nodes/Scene/USDVolumeMaterial.cpp (~962-1020), Tests/Scene/USDVolumeMaterial_Test.cpp (~903, ~1023)
  - approach: When T1's matrix is not identity, insert three `cycles_vector_math` dot_product nodes (one row each) and a combine node between blackbody `Color` and the sink; otherwise keep today's direct connection. Update TheBlackbodyIsAuthoredForCyclesAndStorm to follow the inserted nodes.
  - verify: authoring test: direct connection in ACEScg, matrix nodes with T1's rows in Linear Rec.709.
  - size: M → sonnet
- [ ] M1014.P3.T3 — Cycles render hue in both working spaces
  - files: Tests/Scene/USDVolumeMaterial_Test.cpp (USDVolumeMaterialCycles ~1717)
  - approach: As P2.T1. Replace the 0.25 hue tolerance (~1766) with 5% against the working-space colour, and use getWorkingLuma.
  - verify: USDVolumeMaterialCycles passes in both spaces.
  - size: M → sonnet

## Phase 1014.4: Documentation

- [x] M1014.P4.T1 — Tooltip says the Planck colour is in the working space
  - files: Engine/Nodes/Scene/USDVolumeMaterial.cpp (~538-542)
  - approach: Replace "Unlike the other colours ... only while that is linear Rec.709." with "Like the other colours of this node, the Planck colour is in the project working space; a working space with no linear matrix to CIE XYZ, such as a log one, gives linear Rec.709 and a warning." No other edits.
  - verify: the string compiles; clang-format clean.
  - size: S → haiku

**Verification gate:** `tools/ci/remote/build.sh fast --tests` green, including USDVolumeMaterialTest, USDVolumeMaterialStorm, USDVolumeMaterialCycles, USDVolumeMaterialMoonRay and MoonRayVdbMapRender in both the ACEScg and Linear Rec.709 cases. No GUI script (no UI change). The F56 - Delegate Render Fixes UAT adds: a blackbody volume in an ACEScg project looks the same hue in Storm, Cycles and MoonRay.

## Decisions

- 2026-12-31 (natron-executor-7) — Elaborated by an opus consultant. Relevant decisions: DECISIONS/2026-10-02-project-ocio-full-replacement.md, 2026-08-31-aces-via-ocio-builtin-config.md. Phase 1014.3 waits on Q1; a pin bump that changes Cycles' colorspace.cpp would silently break option A, which P3.T3's render test catches.
- 2026-12-31 (natron-executor-7) — P1.T1 0442db0367 (milestone/m1014-blackbody-colour-in-the-working-space): fixture USDVolumeMaterialBlackbodySpaceTest, 4 tests; uncompiled, the phase builds once.
- 2026-12-31 (natron-executor-7) — P1.T2+T3 7bd4d45cee: getBlackbodyEmission(kelvin, xyzToWorking) clamps after the conversion, as the edge case says; T1's expected colour and TheBlackbodyIsAuthoredForMoonRay now follow that (T1 clamped in Rec.709 first, and its exact Rec.709 matrix was 1.6e-4 off the node's rounded constants). Storm uses three row dot products rather than a mat3. Re-author path confirmed by reading: the pushed hidden knobs evaluate and dirty the hash. Uncompiled.
- 2026-12-31 (natron-executor-7) — P2.T1+P4.T1 1b8717fe8a: Storm and MoonRay render loops in both working spaces (new MoonRay fixture MoonRayVdbMapRenderBlackbodyTest), getWorkingLuma weights, g/r and b/r within 5% (unmeasured). Tooltip and docs keep a Cycles caveat until Phase 1014.3. Uncompiled.
