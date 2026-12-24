# M1044 - Render Loop Integrations

Take the renderer names out of the render loop. `HydraRenderImpl.cpp` (about 9,000 lines) names a renderer id on 69 lines and `USDRender.cpp` on 19, deciding engine creation, threads, cancel, stalls, sample counts, buffer conventions, warnings and deep output. Each becomes a trait or a hook on a per-engine `RendererSession` that the renderer's integration makes. Behaviour does not change for the four bundled renderers. Line numbers are from origin/main 15c739c11a (2026-12-23); re-check them at claim.

`RendererSession` lives as long as one engine and holds the per-renderer state now spread through `EngineEntry` and `ProgressiveRender::Implementation`: thread budget, log capture, stall watch, restart watch, progress counters and warnings. Both render paths use the same class.

## Scope

**In:**
- `HydraRenderImpl.{h,cpp}`, `USDRender.cpp`, `HydraHandoff.cpp`.
- Generic behaviour for unknown renderers wherever a bundled one had a special case.

**Out:**
- Splitting `HydraRenderImpl.cpp` for its own sake; only code that becomes a session or trait moves out.
- Fixing renderer bugs found on the way: file them for F55 - MoonRay Fixes, F56 - Delegate Render Fixes or F57 - Utility Renderer Batch.
- Gui files: M1045 - Viewer Renderer Traits.

**Edge cases:**
- Cycles sizes its device once per process, so its thread budget stays shared across sessions (`CyclesThreads`); the hook must keep the wait cancellable.
- MoonRay's log capture must start after the engine is made, whose creation loads the libraries that print (`HydraRenderImpl.cpp:4300`, `:7949`).
- An unknown renderer that reports no samples or percentage converges on Hydra's `IsConverged()` alone, as today.
- An unknown renderer's engine is destroyed on the thread that made it, as today.

**Assumptions:**
- M908 - MoonRay First Pass Blocks Cancel may change how a pass is abandoned. Whatever it lands becomes MoonRay's session behaviour; re-check these tasks at claim.
- The renderer fix batches keep landing on main (user, 2026-12-24), so each sync of the Feature branch may bring new renderer checks that must be moved by hand.

## Phase 1044.1: Session interface and engine creation

- [ ] M1044.P1.T1 — Add RendererSession and move engine creation onto it
  - files: `Engine/Nodes/Scene/Renderers/RendererSession.{h,cpp}` (new), `Engine/Nodes/Scene/Renderers/*Integration.cpp`, `Engine/Nodes/Scene/HydraRenderImpl.cpp`
  - approach: convert `makeEngine` for the render threads (`:3776-3900`) and for the viewer (`:7436-7450`, `:7916-7953`): the creation scope (Cycles' thread session and subdivision), settings applied last (`configureEngine`), log capture, and the built-in AOV set with its depth and normal names. Also `reapsEngine` (`:2552`), `followCyclesThreads` and the settings-in-place test for Nucleon Utility (`:4007`, `:7997`), `cyclesRateMoved` (`:777`) and MoonRay's thread-budget remake (`:4000`), as "does this change need a new engine" hooks.
  - verify: the Cycles, MoonRay, Storm and Nucleon Utility render tests pass unchanged, including `CyclesDelegate_Test`, `USDRenderCyclesSettings_Test` and the engine-count assertions in `ProgressiveRender_Test`.
  - size: L

## Phase 1044.2: Progress, cancel and buffers

- [ ] M1044.P2.T1 — Progress, restart and stall through the session
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp`, `Engine/Nodes/Scene/Renderers/*Integration.cpp`
  - approach: one `Progress read(stats)` hook returning samples, target, percentage and image count, replacing the branches at `:4335-4350`, `:8232` and `:8304-8310`. Move `RestartWatch::watches` (`:1005`), the stall watch and its log paths (`:1186`, `:1328`, `:8396`), the raised time limit (`:2630`), the lowered-cap remake (`:8136`) and the end-of-render frame check (`:8433`) into hooks.
  - verify: `ProgressiveRender_Test`, the abort tests and the MoonRay stall tests pass unchanged, run eight times over with no new failures.
  - size: L

- [ ] M1044.P2.T2 — Buffer conventions from traits
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp`, `Tests/Scene/GenericRenderer_Test.cpp`
  - approach: replace the depth branches (`:4986`, `:7540`), the highlight cap (`:3405`), instance-id decoding (`:5164`, `:8961`), deep reading (`:3654-3680`) and deep compaction (`:3981`) with traits read once per frame, never per pixel. Add the test renderer's odd mode through a test-registered integration, so view-distance depth, camera-space normals and offset ids come out right.
  - verify: image references stay bit-exact; the odd-mode tests give the same depth, normals and ids as standard mode.
  - size: L

- [ ] M1044.P2.T3 — Warnings and volume limits through the session
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp`, `Engine/Nodes/Scene/Renderers/*Integration.cpp`
  - approach: replace the volume limits (`:4175-4190`), support warning (`:4719`), rejected-material text (`:4740`, `:8376`), Nucleon Utility's device and warning stats (`:4746`) and the MoonRay headlight check (`:7103`) with hooks. For a generic renderer, check unsupported prims from the types its own live engine reports, so no extra delegate is made.
  - verify: `DelegateSupportWarnings` tests pass unchanged; a scene with BasisCurves on the test renderer warns that curves are not drawn.
  - size: M

## Phase 1044.3: The render node

- [ ] M1044.P3.T1 — USDRender and the handoff read traits
  - files: `Engine/Nodes/Scene/USDRender.cpp`, `Engine/Nodes/Scene/HydraHandoff.cpp`
  - approach: convert the 19 sites. Most Storm tests mean "draws through GL" (`:598`, `:1914`, `:2986`, `:3096`, `:3169`, `:4032`); `:3313` means "refines in place"; `:3580` is the deep AOV name; `:1771` is the built-in layer names. Nucleon Utility's cryptomatte, UV unwrap and GPU-frame paths (`:146`, `:1270`, `:2945`, `:3846`, `:4006`, `:4054`, `:4101`) become named capabilities, not one catch-all flag.
  - verify: every `USDRender*` test passes unchanged; the file names no renderer id.
  - size: L

**Verification gate:** a remote gate on `fast` and `release` with `--tests` is green with no image reference re-recorded; `Tests/gui` scripts that render with each bundled renderer pass; the three files contain no `isCycles`, `isMoonRay`, `isStorm` or `kRenderDelegate*Id`; the abort tests' median times are within 10% of main's on the same runner type.

## Decisions

- 2026-12-24 — Starts after M908 - MoonRay First Pass Blocks Cancel (user), which is changing the same loop.
- 2026-12-24 — F55 - MoonRay Fixes, F56 - Delegate Render Fixes and F57 - Utility Renderer Batch don't wait for this (user).
