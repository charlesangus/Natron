# M1042 - Renderer Integration Registry

Give every renderer one integration object that holds its facts and behaviour, and move every lookup outside the render loop onto it. Today `isCycles()`, `isMoonRay()`, `isStorm()` and `kRenderDelegateUtilityId` checks are spread over about 20 files, so a renderer the code doesn't know silently gets missing or wrong behaviour. This milestone adds the interface, the registry and a generic integration for unknown renderers, then converts settings, AOVs, support warnings and scene index registration. Behaviour does not change for the four bundled renderers. Line numbers are from origin/main 15c739c11a (2026-12-23); re-check them at claim.

The interface, in `Engine/Nodes/Scene/Renderers/`:
- `RendererTraits`: plain data. Settings namespaces, samples key, depth convention (window depth or view distance, and the miss value), depth and normal AOV names, normal space, instance-id offset, whether it draws through GL, whether its engine may be destroyed on another thread, highlight cap, deep AOV name and id encoding, volume limits, shader target, material render contexts, whether implicit surfaces need tessellating, and the name USD's scene index registry knows the renderer by.
- `RendererIntegration`: virtual hooks over the traits, whose base class is the generic renderer. Hydra's own conventions are the defaults.
- `RendererIntegrations::of(id)`: never null, returns a stable reference, MT-safe.

## Scope

**In:**
- The interface, registry, generic integration and one integration each for Storm, Cycles, MoonRay and Nucleon Utility.
- Converted lookups in `RenderSettingsKnobs`, `RenderSettingsPrim`, `DelegateSupport`, `AovLayers`, `USDRenderSettings`, `USDComponentOutput`, `RenderDelegates` and `EngineLifecycle`.

**Out:**
- `HydraRenderImpl.cpp`, `USDRender.cpp`, `HydraHandoff.cpp`: M1044 - Render Loop Integrations.
- Gui and the CI check: M1045 - Viewer Renderer Traits.
- Data files: M1046 - Renderer Data Files.
- Shading written by nodes: M1050 - Node Shading Through Integrations. Lights: M1051 - Lights Through Integrations.
- A binary adapter interface for vendors: none (user, 2026-12-24).
- Running renderers out of process so a crash can't take the app down: none (user, 2026-12-24).

**Edge cases:**
- An id with no installed plug-in gets the generic integration; `RenderDelegates::unavailableMessage()` still reports it.
- Node headers and test mains built under `Py_LIMITED_API` can't include USD (`RenderDelegates.h` says so), so the traits header stays free of USD types, or a USD-free accessor stays in `RenderDelegates.h`.
- Scene indices are registered by display name, not id: Storm's is `"GL"` and MoonRay's `"Moonray"`, each spelled out in several files. The registry name becomes one trait those files read, and two plug-ins sharing a display name log a warning.
- `RendererIntegrations::of()` may be called before the plug-in list exists, so making an integration must never load a plug-in.

**Assumptions:**
- Unverified: generic renderers can be given the implicit-surface tessellation by asking the delegate's rprim types without starting a render. `HydraRenderImpl.cpp:4715` warns that making a delegate may start one.

## Phase 1042.1: Interface

- [ ] M1042.P1.T1 — Add RendererTraits, RendererIntegration and the registry
  - files: `Engine/Nodes/Scene/Renderers/RendererTraits.h`, `Engine/Nodes/Scene/Renderers/RendererIntegration.{h,cpp}` (new), `Engine/CMakeLists.txt`, `Tests/Scene/RendererIntegration_Test.cpp` (new), `Tests/CMakeLists.txt`
  - approach: add the types described above. The base class is the generic renderer; its trait defaults are Hydra's conventions (window depth, `normal` AOV, no id offset, no GL, engine destroyed on its own thread as `reapsEngine()` does today for unknown delegates). `of(id)` returns the registered integration, or makes and keeps a generic one. Provide a test-only registration call. Convert no call site here.
  - verify: gtest — an unknown id gives the documented defaults; the same id gives the same object from two threads; a registered integration is returned for its id only.
  - size: L

- [ ] M1042.P1.T2 — Write the four bundled integrations
  - files: `Engine/Nodes/Scene/Renderers/{Storm,Cycles,MoonRay,Utility}Integration.{h,cpp}` (new), `Engine/CMakeLists.txt`, `Tests/Scene/RendererIntegration_Test.cpp`
  - approach: fill each renderer's traits from its existing code (`CyclesAovs`, `MoonRayAovs`, `StormSettings`, `UtilitySettings`, `DelegateSupport::VolumeLimits::moonRay()`), calling those namespaces rather than copying their bodies. Register all four from one function called where `registerMtlxCyclesBackend()` is in `Engine/AppManager.cpp:811`, and from the test mains.
  - verify: gtest — a table asserts each trait of the four renderers against today's values, including `CyclesAovs::depthToDistance` (1e10 becomes infinity), MoonRay's `cameraDepth` and camera-space normals, and Storm's 65504 cap.
  - size: L

## Phase 1042.2: Convert the lookups

- [ ] M1042.P2.T1 — Settings lookups through the integration
  - files: `Engine/Nodes/Scene/RenderSettingsKnobs.cpp`, `Engine/Nodes/Scene/RenderSettingsPrim.cpp`, `Engine/Nodes/Scene/USDRenderSettings.cpp`
  - approach: replace the chains at `RenderSettingsKnobs.cpp:560-585` (the scope a throwaway delegate is made in, and the settings it is made with) and `:635` (`curatedFor`), and at `RenderSettingsPrim.cpp:62`, `:117` (namespaces) and `:585` (`transparentBackground`) with hooks. Declared namespaces still win over the trait. The knobs' script names must not change.
  - verify: `RenderSettingsKnobs_Test`, `RenderSettingsPrim_Test` and `USDRenderCyclesSettings_Test` pass unchanged; neither file names a renderer id.
  - size: M

- [ ] M1042.P2.T2 — AOV, support and default-renderer lookups through the integration
  - files: `Engine/Nodes/Scene/DelegateSupport.cpp`, `Engine/Nodes/Scene/AovLayers.cpp`, `Engine/Nodes/Scene/RenderDelegates.{h,cpp}`, `Engine/Nodes/Scene/USDComponentOutput.cpp`
  - approach: replace `availableAovs()` (`DelegateSupport.cpp:330-342`) and `layoutFromName()` (`AovLayers.cpp:188-200`) with hooks. For a generic renderer, `availableAovs()` returns the AOV descriptors the engine offered the last time one was made, empty until then, so nothing is created only to ask. Replace the hard-coded choices with named roles: the viewer's starting renderer (Storm) and the thumbnail renderer (Nucleon Utility, `USDComponentOutput.cpp:775`, `:1862`).
  - verify: `AovLayers_Test`, `RenderDelegates_Test` and `MoonRayAovs_Test` pass unchanged; a new case shows a generic renderer's AOV list filling in after its first engine.
  - size: M

- [ ] M1042.P2.T3 — Scene index registration through the integration
  - files: `Engine/Nodes/Scene/EngineLifecycle.cpp`, `Engine/AppManager.cpp`, `Engine/Nodes/Scene/Renderers/*Integration.cpp`
  - approach: turn the list in `registerAllSceneIndices()` (`EngineLifecycle.cpp:170-200`) and the MaterialX and material-settings registrations in `AppManager.cpp:811-814` into one hook per integration, called in the same order, because the comment there says order decides which index applies first. Move MoonRay's start-up and tear-down (`MoonRayRuntime::setUp`, `endRenderProcesses`) behind set-up and tear-down hooks. The generic integration registers implicit-surface tessellation for a renderer whose traits ask for it.
  - verify: a gtest records the scene index chain of each bundled renderer before and after and finds the same order; the Cycles, MoonRay and Storm render tests pass unchanged.
  - size: L

**Verification gate:** a remote `fast` gate with `--tests` is green with no image reference re-recorded; the converted files contain no `isCycles`, `isMoonRay`, `isStorm` or `kRenderDelegate*Id`, apart from the constants' own definitions.

## Decisions

- 2026-12-24 — Layered support (user): any Hydra plug-in renders sensibly by default, a data file improves it without a rebuild, and deep integration is an in-tree C++ adapter.
- 2026-12-24 — All four bundled renderers move, the viewer included (user), so two systems never coexist.
- 2026-12-24 — No crash isolation for third-party plug-ins (user, accepted default): same exposure as today.
