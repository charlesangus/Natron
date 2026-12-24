# M1052 - Renderer Capabilities And Conformance

Finish the separation: define what happens for a renderer we know nothing about where today's code just assumes, build support notes from facts instead of fixed text, run one shared test suite against every renderer, and widen the CI check so renderer names can't creep back. Line numbers are from origin/main 15c739c11a (2026-12-23); re-check them at claim.

## Scope

**In:**
- Camera exposure and motion blur rules for any renderer.
- Support notes in tooltips and warnings, built from traits.
- A conformance suite run on the four bundled renderers and the test renderer, and usable on an outside one.
- The wider CI check.

**Out:**
- Fixing a bundled renderer that fails a conformance case: pinned as a known difference and filed as a follow-up.
- Nucleon Utility applying camera exposure: M986 - Natron Utility Camera Exposure. If it lands first, its rule becomes the trait's value.
- Light levels by feature: M780 - Delegate Light Feature Parity owns those cases; the suite runs them.

**Edge cases:**
- Hydra has a setting for exposure compensation. A renderer that declares or reads it may expose its own image, so the default for unknown renderers is to turn it off and apply exposure ourselves, with a trait to say otherwise.
- A renderer with no motion blur support renders sharp, with no error.

**Assumptions:**
- Unverified: turning exposure compensation off is enough to stop third-party renderers from exposing twice; some read the camera's exposure directly. The conformance suite has a case for it.

## Phase 1052.1: Rules for unknown renderers

- [ ] M1052.P1.T1 — Exposure and motion blur as traits
  - files: `Engine/Nodes/Scene/USDRender.cpp`, `Engine/Nodes/Scene/HydraRenderImpl.cpp`, `Engine/Nodes/Scene/Renderers/RendererTraits.h`, `Engine/Nodes/Scene/Renderers/RendererDataFile.cpp`, `Tests/Scene/GenericRenderer_Test.cpp`
  - approach: a trait says who applies the camera's exposure (we do, the renderer does), replacing the Nucleon Utility exclusion at `USDRender.cpp:2945` and Storm's setting at `:3169`; the viewer path at `HydraRenderImpl.cpp:7447` follows the same trait. A second trait says whether velocities must be turned into motion samples, which only Cycles' registration does today (`CyclesAovs::registerSceneIndices`). Both can be set in a data file.
  - verify: the exposure and motion tests pass unchanged for the bundled renderers; the test renderer's image at exposure 1 is exactly twice that at 0, in USDRender and in the viewer.
  - size: L

- [ ] M1052.P1.T2 — Support notes built from traits
  - files: `Engine/Nodes/Scene/USDRenderGeometrySettings.cpp`, `Engine/Nodes/Scene/USDCamera.cpp`, `Engine/Nodes/Scene/USDVolumeMaterial.cpp`, `Engine/Nodes/Scene/USDLight.cpp`, `Engine/ViewerInstance.cpp`, `Gui/SceneTopBar.cpp`, `Engine/Nodes/Scene/Renderers/RendererIntegration.h`
  - approach: list every tooltip that says which renderers do or don't support something. Where a trait or hook already holds the fact, build the sentence from it with one shared function; where the text explains one renderer's own control, move it into that integration's table. Leave prose that is about a renderer by nature, such as Storm's scene lights.
  - verify: tooltips for the bundled renderers read the same or better, listed before and after in the PR; the test renderer appears in the geometry settings' notes.
  - size: M

## Phase 1052.2: Conformance suite

- [ ] M1052.P2.T1 — Shared conformance suite
  - files: `Tests/Scene/RendererConformance_Test.cpp` (new), `Tests/CMakeLists.txt`, `Engine/Nodes/Scene/docs/adding-a-renderer.md`
  - approach: `INSTANTIATE_TEST_CASE_P` over renderer ids. Cases: colour and alpha of an unlit card, depth in scene units, normals, ids, exposure, light levels through `LightLevelsTestUtils.h`, transparent background, a settings change, an abort within a second, a switch mid-render, a moving object's blur, and warnings for unsupported prims. `NATRON_CONFORMANCE_RENDERER` adds an outside renderer by id. A known difference is a table entry with its reason; an entry that starts to pass fails the test.
  - verify: passes for Storm, Cycles, MoonRay, Nucleon Utility and the test renderer, with known differences listed; the guide explains running it on a new renderer.
  - size: L

## Phase 1052.3: Keep it that way

- [ ] M1052.P3.T1 — Widen the CI check to renderer strings
  - files: `tools/ci/check_renderer_names.sh`, `.github/workflows/checks.yml`
  - approach: outside the integration folder and each renderer's own files, also reject string literals that carry a renderer's prefix or name: `"cycles_`, `"cycles:`, `"moonray:`, `"storm:`, `inputs:cycles`, `primvars:moonray`, and exact `"cycles"`, `"moonray"`, `"Moonray"`, `"GL"` where they name a renderer. Keep a short allow list with a reason per entry. Move any stragglers it finds.
  - verify: passes on the branch; fails on a temporary `"cycles_math"` in a node file; shellcheck is clean.
  - size: M

**Verification gate:** a remote gate on `fast` and `release` with `--tests` and `--gui` is green, the conformance suite included; the widened check passes.

## Decisions

- 2026-12-24 — Added after a gap review (user): exposure had no rule for unknown renderers, support notes were fixed text, and the first CI check missed string names.
