# M676 - USDBakeTextures Binding Follow-ups

Follow-up to M313 - USDBakeTextures Node, from its review (round 1 on PR #422, deferred). Two items: a per-mesh bake can't win over an ancestor's `strongerThanDescendants` binding, and the bake nodes each carry their own copy of the abort adapter and `threadCount()`.

Code (on the F11 - Texture Painting branch since M313 merged into it):
- `Engine/Nodes/Scene/USDWrite.cpp` ~1470-1500: the bake's rebinding of meshes to `<material>_..._bakedTexture`, which already takes each mesh out of the original material's collection bindings and then binds it directly with `fallbackStrength`. ~2364: the abort-to-`cancelled` lambda, copied from `USDBakeTextures.cpp` ~507.
- `threadCount()` (and `perpendicular()`) repeated in `MaterialBake.cpp`, `MaterialBakeMaps.cpp`, `SceneRaster.cpp`.
- Tests: `Tests/Scene/USDWrite_Test.cpp` (bake rebinding), `Tests/Scene/MaterialBake_Test.cpp`, `Tests/Scene/USDBakeTextures_Test.cpp`.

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
  - files: Engine/Nodes/Scene/USDWrite.cpp, Tests/Scene/USDWrite_Test.cpp
  - approach: In USDWrite's bake rebinding (~1470-1500), after the collection exclusions, for each shown purpose walk the mesh's ancestors for a direct binding of the original material with strength `strongerThanDescendants`. Where one exists, a direct binding on the mesh can't beat it, so author on that ancestor (in the output layer) a collection binding, `strongerThanDescendants`, whose collection includes exactly the baked meshes under it, bound to the baked material; group all such meshes under one ancestor into one collection with a stable binding name. Collection bindings beat direct ones at the same prim, so the ancestor's binding still applies to its other meshes. Meshes without such an ancestor keep the current direct `fallbackStrength` binding.
  - verify: gtest in USDWrite_Test.cpp: an Xform bound strongerThanDescendants to material A over two meshes, one baked; on the composed output ComputeBoundMaterial gives the baked material for the baked mesh and A for the other.
  - size: M
- [ ] M676.P1.T2 — Share the bake abort adapter and threadCount()
  - files: Engine/Nodes/Scene/BakeCommon.h (new), Engine/Nodes/Scene/USDWrite.cpp, USDBakeTextures.cpp, MaterialBake.cpp, MaterialBakeMaps.cpp, SceneRaster.cpp, Engine/CMakeLists.txt if headers are listed
  - approach: Move the abort-to-`cancelled` adapter (USDWrite ~2364, USDBakeTextures ~507) and `threadCount()` / `perpendicular()` into one header, and make every copy use it. No behaviour change.
  - verify: USDWrite_Test, MaterialBake_Test and USDBakeTextures_Test pass unchanged; grep finds no remaining local copies.
  - size: M

**Verification gate:** USDWrite_Test, MaterialBake_Test and USDBakeTextures_Test pass in ctest; PR CI green against the F11 - Texture Painting branch.

## Decisions

- 2026-11-30 — Filed from the inbox (M313 review r1, PR #422): small follow-up under F11 - Texture Painting.
- 2026-11-30 — Freshness check: the rebinding and the copied abort lambda live in USDWrite.cpp (review findings on PR #422 anchored there), not USDBakeTextures.cpp; T1/T2 re-targeted, USDTexturePaint.cpp dropped from T2.
- 2026-11-30 — perpendicular() stays duplicated in MaterialBakeMaps.cpp and SceneRaster.cpp: the copies differ on degenerate cross products (1e-12/non-finite guard vs >0 check), so unifying would change behaviour, which is Out.
