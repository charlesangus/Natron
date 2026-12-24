# M1045 - Viewer Renderer Traits

Take renderer names out of the GUI, then make CI reject new ones. `Gui/SceneViewport.cpp` checks for Storm on 38 lines, `Gui/ViewerTab.cpp` on two, and `Gui/GuiApplicationManager10.cpp` checks for Storm and Nucleon Utility. Nearly all of them ask one of two questions: does this renderer draw through GL on the viewer's own thread, or does it refine in the background? Line numbers are from origin/main 15c739c11a (2026-12-23); re-check them at claim.

## Scope

**In:**
- The three Gui files, on the traits from M1042 - Renderer Integration Registry.
- A CI check that keeps renderer names out of shared code.

**Out:**
- Merging Storm's GL drawing path with the background path. Storm keeps its own path, chosen by a trait.
- New viewer features.
- Checking for renderer strings such as `"cycles_math"`: M1052 - Renderer Capabilities And Conformance widens the check once the nodes are clean.

**Edge cases:**
- Storm-only features (live paint, the native geometry scene index, paced filling) each test their own named capability, so another GL renderer doesn't get them by accident.
- A plug-in that needs an OpenGL context but doesn't say so is reported unavailable by its own `IsSupported`, as today.

## Phase 1045.1: Convert the viewer

- [ ] M1045.P1.T1 — SceneViewport reads traits
  - files: `Gui/SceneViewport.cpp`, `Gui/SceneViewport.h`
  - approach: keep the active renderer's traits beside `rendererId`, updated together under the same lock, so paint code does no lookup. Replace each comparison with the question it asks: draws through GL (`:5958`, `:5989`, `:7684`, `:8094`, `:10187-10697`, `:22627-22826`), supports live paint (`:3048-3055`), takes the native geometry scene index (`:3178`), paced filling (`:3215-3237`, `:3641`, `:17209`), blank boxes (`:3534`). Initial values (`:1866-1890`, `:2212`, `:2344`, `:13166`) use the viewer's starting renderer role.
  - verify: `SceneViewport` tests pass unchanged; the file names no renderer id.
  - size: L

- [ ] M1045.P1.T2 — ViewerTab and the GPU release path read traits
  - files: `Gui/ViewerTab.cpp`, `Gui/GuiApplicationManager10.cpp`
  - approach: `ViewerTab.cpp:2399` and `:2510` ask whether the renderer refines in the background. `GuiApplicationManager10.cpp:1312-1316` asks which renderers hold GPU memory of ours; make that a trait too.
  - verify: `USDRenderNodeTest.FreeGpuMemory*` and the viewer progress GUI scripts pass unchanged.
  - size: M

- [ ] M1045.P1.T3 — GUI script that switches between every renderer
  - files: `Tests/gui/renderer_switching.py` (new)
  - approach: at 1920x1080, show a scene in Storm, Cycles, MoonRay and Nucleon Utility in turn, then switch while each background renderer is part-way. Check the image drawn, the progress text and that the GUI thread never stalls for 100 ms. M971 - Renderer Switch Mid-Render Leaves Viewer Stuck saw a freeze on this path once; if it reproduces, record it there rather than fixing it here. Use `.set(x, y)` for 2D knobs, and don't call `parentItem()`.
  - verify: the script passes on the remote GUI gate.
  - size: M

## Phase 1045.2: Keep it that way

- [ ] M1045.P2.T1 — CI check against renderer names in shared code
  - files: `tools/ci/check_renderer_names.sh` (new), `.github/workflows/checks.yml`
  - approach: follow `tools/ci/check_serialization_layering.sh`. Fail on `isCycles(`, `isMoonRay(`, `isStorm(`, `kRenderDelegate*Id`, `kMoonRayRendererId` and includes of a renderer's own headers in `Engine/` and `Gui/`, outside `Engine/Nodes/Scene/Renderers/` and a short list of each renderer's own files. The message says to add a trait or hook. Remove the `is*()` helpers that have no callers left.
  - verify: the check passes on the branch, fails on a temporary added `isStorm(` in `USDRender.cpp`, and shellcheck is clean.
  - size: M

**Verification gate:** a remote `fast` gate with `--tests` and `--gui` covering the viewer scripts and `renderer_switching.py` is green; the new CI check runs and passes.

## Decisions

- 2026-12-24 — The viewer moves in this Feature, not later (user), so the CI check needs no exemption for it.
