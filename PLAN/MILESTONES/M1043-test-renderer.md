# M1043 - Test Renderer

A small Hydra renderer built only for tests, with deliberately unusual conventions, so CI proves on every change that a renderer the app wasn't designed around works. The existing fixture (`Tests/fixtures/renderDelegates/plugInfo.json`) names a library that is missing on purpose, so nothing covers an unknown renderer that does load. Line numbers are from origin/main 15c739c11a (2026-12-23); re-check them at claim.

## Scope

**In:**
- A loadable renderer that draws a simple, exact image of meshes, publishes stats, and records the material networks and settings it was given.
- Tests of the generic integration through USDRender and the viewer's progressive render.

**Out:**
- Shipping it: it is never staged into an AppImage. The UAT build gets it as a separate folder (M1046 - Renderer Data Files).
- Its data file: M1046 - Renderer Data Files.
- Real third-party renderers: M645 - Aurora Delegate Evaluation.

**Edge cases:**
- Test executables that list renderers must opt in to it, so existing tests that count renderers don't change.

## Phase 1043.1: The renderer

- [ ] M1043.P1.T1 — Build the test renderer plug-in
  - files: `Tests/TestRenderer/` (new: plug-in, delegate, mesh, render pass, render buffer, `plugInfo.json`), `Tests/CMakeLists.txt`
  - approach: a shared library with one `HdRendererPlugin`. It takes only `mesh` rprims, `camera`, `material` and `distantLight` sprims, and ray casts triangles on its own thread, in passes, on the CPU. Two modes, chosen by a declared setting. "standard" keeps Hydra's conventions. "odd" writes depth as view distance with 1e10 on a miss, camera-space normals and an instance id offset by one, and reports progress as `passesDone` and `passesTotal`. It declares a bool, an int, a float and a menu-like string setting in the namespace `testrenderer`, and asks for the material context `testrenderer`, then `mtlx`. Its render stats include the settings and material networks received. Keep it free of Engine headers.
  - verify: a gtest makes it through `HdRendererPluginRegistry` and reads back a triangle with the exact colour, depth and ids in both modes.
  - size: L

- [ ] M1043.P1.T2 — Generic renderer tests in standard mode
  - files: `Tests/Scene/GenericRenderer_Test.cpp` (new), `Tests/CMakeLists.txt`
  - approach: render through USDRender and through `HydraRender::ProgressiveRender`. Cover colour, depth in scene units, normals, prim ids, an extra AOV, a generated settings page whose changed value reaches the delegate, an abort that returns within a second, and a Cube prim that appears because the generic integration tessellates it. Bundled gtest only: `INSTANTIATE_TEST_CASE_P`, no `GTEST_SKIP`.
  - verify: the new tests pass. A case that fails because shared code assumes a bundled renderer in the render loop is written as an expected known failure naming the code line, for the render-loop work to flip.
  - size: M

**Verification gate:** a remote `fast` gate with `--tests` is green, including the new tests, and a packaged AppImage's file list contains no test renderer.

## Decisions

- 2026-12-24 — Proof is a CI test renderer, then Aurora (user): Arnold needs its own SDK and an unreleased plug-in version for USD 26.08, and ProRender's Linux build is experimental with USD 22.05 the newest its release notes name.
