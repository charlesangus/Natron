# M676 - USDBakeTextures Binding Follow-ups

Follow-up to M313 - USDBakeTextures Node, from its review (round 1 on PR #422, deferred). Two items: a per-mesh bake can't win over an ancestor's `strongerThanDescendants` binding, and the bake nodes each carry their own copy of the abort adapter and `threadCount()`.

Code (on the F11 - Texture Painting branch since M313 merged into it):
- `Engine/Nodes/Scene/USDBakeTextures.cpp` (abort handling ~500-507: `getAbortState`, `AbortableRenderInfo`; the collection-binding exclusion that item 1 should mirror), `MaterialBake.cpp` (`threadCount()` ~126), `MaterialBakeMaps.cpp` (`threadCount()` ~65), `USDTexturePaint.cpp`.
- Tests: `Tests/Scene/MaterialBake_Test.cpp`, `Tests/Scene/USDBakeTextures_Test.cpp`.

## Scope

**In:**
- Baked meshes under an ancestor `strongerThanDescendants` binding get their baked material.
- One shared header for the bake nodes' abort adapter and thread count.

**Out:**
- Any change to what is baked or how.

**Edge cases:**
- An ancestor binding that also covers meshes that were not baked keeps applying to those.

## Phase 676.1: Binding and shared helpers

- [ ] M676.P1.T1 — Beat an ancestor strongerThanDescendants binding on baked meshes
  - files: Engine/Nodes/Scene/USDBakeTextures.cpp, Tests/Scene/USDBakeTextures_Test.cpp
  - approach: When authoring a baked mesh's binding, compute the winning binding with `UsdShadeMaterialBindingAPI::ComputeBoundMaterial`. If it comes from an ancestor binding marked `strongerThanDescendants`, handle it the way collection bindings are already handled: in the output layer, author the baked binding at the ancestor level for exactly the baked meshes (a collection binding on the ancestor, stronger-than-descendants, listing them), leaving the ancestor's original binding in force for the rest. Read how the collection case is done first and reuse it.
  - verify: gtest: an Xform with a strongerThanDescendants binding over two meshes, one baked; ComputeBoundMaterial gives the baked material for the baked mesh and the original for the other.
  - size: M
- [ ] M676.P1.T2 — Share the bake abort adapter and threadCount()
  - files: Engine/Nodes/Scene/BakeCommon.h (new), Engine/Nodes/Scene/USDBakeTextures.cpp, MaterialBake.cpp, MaterialBakeMaps.cpp, USDTexturePaint.cpp, Engine/CMakeLists.txt if headers are listed
  - approach: Move the abort adapter (built on `getAbortState`/`AbortableRenderInfo`) and `threadCount()` into one header, and make all four files use it. No behaviour change.
  - verify: MaterialBake_Test, USDBakeTextures_Test and the USDTexturePaint tests pass unchanged; no remaining local copies (grep).
  - size: M

**Verification gate:** MaterialBake_Test, USDBakeTextures_Test and the USDTexturePaint tests pass in ctest; PR CI green against the F11 - Texture Painting branch.

## Decisions

- 2026-11-30 — Filed from the inbox (M313 review r1, PR #422): small follow-up under F11 - Texture Painting.
