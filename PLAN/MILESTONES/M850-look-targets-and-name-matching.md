# M850 - Look Targets And Name Matching

Fixes F43 - USD Asset Pipeline UAT step 2.3: a look baked from an ordinary scene (USDBakeLook on `/chair`) never binds through USDComponentMaterial. The node remaps the look's Source Root to `/ASSET` only (`USDComponentMaterial.cpp:503-508`), while USDComponentGeometry puts each input root at `/ASSET/geo/<root>` or `/ASSET/geo/render/<root>` (`SceneComponent.h:155-156`, `USDComponentGeometry.cpp:177,209,256`), so even an identical hierarchy misses. The tests hid it: `LookFileFromBakeLookApplies` uses a hand-built fixture with meshes directly at `/ASSET/seat`.

The user also expects looks to be reusable across differently shaped hierarchies. Decision (user, 2026-12-08): a Target pattern on USDComponentMaterial, plus an opt-in name-matching mode on USDApplyLook and USDComponentMaterial.

Member of F43 - USD Asset Pipeline: branches off and merges into `feature/f43-usd-asset-pipeline` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E27.

## Scope

**In:**
- USDComponentMaterial `targetPattern` "Target Pattern": a prim pattern (same syntax and matcher as USDApplyLook's Prim Pattern) choosing the prims the look binds to. Default: `/ASSET/geo/**/<leaf of the resolved Source Root>` written so it follows the Source Root (an empty knob means that default; show the effective pattern in the tooltip or a read-only line, following how USDApplyLook shows its resolved Source Root). The look's bindings are remapped to every match, as `remapLook` already does for several targets.
- Materials of a look applied by USDComponentMaterial land once under the component's material scope (`/ASSET/mtl/...`, the existing component convention), not copied under each target. Needs a separate materials prefix in `remapLook`/`LookMapping`; USDApplyLook keeps its current material placement.
- Name matching: `matchBy` "Match By" on USDApplyLook and USDComponentMaterial with Path (default, current behaviour) / Name. Name: each binding in the look is applied to the prim(s) under each target whose leaf name equals the bound prim's leaf name (GeomSubsets match by subset name under a matched mesh). A binding on the Source Root itself binds the target. Ambiguity (one look binding matching several prims under one target, or several look bindings mapping to one prim) warns, naming them; all matches are bound. A look binding that matches nothing warns, as today's missing-path warning does.
- Warnings: a Target Pattern that matches nothing warns, naming the pattern. Existing "scene has no prim at these paths" warning reports target-space paths that help (pattern, match mode).
- Tests: an end-to-end gtest that bakes a look off a separate `/chair` stage (USDBakeLook on real geometry with children and a subset) and applies it through real USDComponentGeometry nodes with Render and Proxy connected — Path mode binds `/ASSET/geo/render/chair/...`; Name mode binds a differently shaped hierarchy (e.g. `/ASSET/geo/render/stool/legs/seat`). USDApplyLook Name-mode tests. Replace the hand-built-fixture-only coverage.
- Docs for USDComponentMaterial and USDApplyLook; UAT steps updated (2.3 and section 1's apply steps).

**Out:**
- Looks baked as expression collections (option b) — not now.
- Changing USDBakeLook's output format.
- Name matching on USDAssignMaterial.

## Tasks

- [x] M850.P1.T1 — Target Pattern, material scope and Match By on both nodes, with tests and docs
  - size: L
  - files: `Engine/Nodes/Scene/USDComponentMaterial.cpp`, `Engine/Nodes/Scene/USDApplyLook.cpp`, `Engine/Nodes/Scene/SceneLook.{h,cpp}`, `Tests/Scene/USDComponentMaterial_Test.cpp`, `Tests/Scene/USDApplyLook_Test.cpp` (or the look test file), `Tests/Scene/ComponentBuilder_Test.cpp`, node docs.
  - verify: ctest `USDComponentMaterial*`, `*Look*`, `ComponentBuilder*`; GUI `Tests/gui/m586_component_builder.py`, `Tests/gui/m582_look_layers.py` (if present).

## Decisions

- 2026-12-08 — (user) Looks reuse across differently shaped hierarchies via Target Pattern + opt-in name matching; expression-collection looks not now.
- 2026-12-08 — Gate 48146055751 green; review round 1 (Claude, 8 fixed); PR CI failed only on unrelated retry-passing flakes (USDRenderViewerRefineTest, WarpChainAbortLatencyTest); merged into feature/f43-usd-asset-pipeline as 100f3d155f (#631).
