# M1082 - Cycles Height To Normal

Translate MaterialX's `ND_heighttonormal_vector3` in Cycles, so materials that make a normal from a height texture render instead of falling back to magenta. Blender's MaterialX export writes every bump this way. In `.local/tantive-iv` it is the only nodedef Cycles lists as unsupported, and it stops 11 of 12 materials: an image's channel feeds `heighttonormal`, which feeds `ND_normalmap_float`, which feeds the BSDFs' normals. Cycles' own Bump node does the equivalent work. Code references are to origin/main on 2026-12-26; re-check them at claim. Independent of F67 - Material Editing.

## Scope

**In:**
- `heighttonormal` feeding a `normalmap` node, directly or through a nodegraph boundary, translated to one Cycles Bump node.
- Bump strength that follows MaterialX's definition of `scale`, at any UV scale.
- The `normalmap` node's own scale and normal input.
- The coverage list, the MaterialX docs and a parity test.

**Out:**
- MoonRay: its maps can't sample their neighbours, so it stays unsupported there. M1080 - USDEditMaterial Node marks it for the user to replace.
- `blur` and other convolutions in Cycles: none.
- Falling back to a material's preview surface instead of magenta: none.

**Edge cases:**
- `heighttonormal` read by anything other than `normalmap`: still unsupported, and the reason says only the `normalmap` pairing translates.
- One `heighttonormal` read by several `normalmap` nodes: each gets its own Bump.
- Constant or unconnected height: the surface's own normal.
- `scale` of 0: the surface's own normal. A negative one inverts the bump.
- Mesh without UVs: `scale` is defined per UV unit, so the node uses the Bump node's object-space distance and reports the approximation.
- Connected `texcoord`: used for the scale, since it defines the UV unit.

**Assumptions:**
- Cycles' Bump gives a close match, not an exact one: MaterialX measures the slope in UV space, and Cycles measures it across the shaded surface (user accepted this, 2026-12-26).

## Phase 1082.1: Translation

- [ ] M1082.P1.T1 — Settle how scale maps to Bump distance
  - files: the bundled MaterialX library's `heighttonormal` implementations, Cycles' Bump node source, `Engine/Nodes/Scene/Mtlx/MtlxCyclesGeometry.cpp` (`expandNormalMap` ~447, `expandBump` ~536)
  - approach: read the definition of `scale` in the bundled MaterialX version, including any constant factor, and derive the Bump distance that gives the same slope. It depends on how large a UV unit is on the surface. Check what Cycles exposes for that, such as derivatives through its Geometry or Texture Coordinate nodes. Record the formula, its cost in nodes and its limits under Decisions. No code.
  - verify: the Decisions entry gives the formula and a worked number for a unit plane with UVs 0 to 1, at `scale` 0.01.
  - size: L

- [ ] M1082.P1.T2 — Translate the pair to a Bump node
  - files: `Engine/Nodes/Scene/Mtlx/MtlxCyclesGeometry.cpp`, `Engine/Nodes/Scene/Mtlx/MtlxCyclesBackend.cpp`, `Engine/Nodes/Scene/Mtlx/MtlxBackend.{h,cpp}`, `Tests/Scene/MtlxCyclesBackend_Test.cpp`
  - approach: in `expandNormalMap`, look for a `heighttonormal` source after nodegraph inlining, and emit one Bump node from its height, using M1082.P1.T1's distance and the two scales. Don't encode a tangent-space normal and decode it again: Cycles' tangent and MaterialX's can differ. The backend may need a way to accept a node only when its reader consumes it; any other reader keeps today's error, with the new reason.
  - verify: gtest — the Blender pattern gives one Bump and no normal map node; two readers give two; a `heighttonormal` read by a `mix` is untranslatable with the new reason; each constant case in Scope gives the surface's normal.
  - size: L

- [ ] M1082.P1.T3 — Coverage list and docs
  - files: `Tests/fixtures/mtlx/coverage-cycles.json`, `Tests/Scene/MtlxCoverage_Test.cpp`, `Engine/Nodes/Scene/docs/MaterialX.md` (~158)
  - approach: the coverage test asks about nodedefs one at a time, so let the list say that a nodedef translates only in a pairing, and what the pairing is. Regenerate or edit the docs' list the way it is produced today.
  - verify: `MtlxCoverage_Test` passes, and fails if the pairing entry is dropped or a supported node is listed.
  - size: M

## Phase 1082.2: Proof

- [ ] M1082.P2.T1 — Compare the bump with a reference
  - files: `Tests/Scene/USDRenderCyclesMtlx_Test.cpp`, a small committed `.usda` fixture and height image under `Tests/fixtures/mtlx/`
  - approach: render a plane with a smooth analytic height, a sine, under a directional light. The expected normal, and so the shading, follows from MaterialX's formula, so no reference image is needed. Repeat at UV scales 1 and 4, and with a negative `scale`. Also render the Blender-shaped BSDF network with an image height.
  - verify: gtest — mean and peak shading are within a stated tolerance of the analytic value at both UV scales; the negative case is mirrored; the Blender-shaped material renders with no fallback warning.
  - size: L

- [ ] M1082.P2.T2 — Render the Tantive asset
  - files: none committed; render script and images under `.local/tmp/`
  - approach: load `.local/tantive-iv/Star Wars Tantive IV Model.usdc` through `USDRead` and `USDRender` with Cycles, from the gate's AppImage. Compare with a build of main. List every material that still falls back, with its reason. The asset is never committed.
  - verify: no material falls back in Cycles; before and after images go to the user, one file each. If another cause turns up, it is reported with the shader's name rather than worked around.
  - size: M

**Verification gate:** the release gate is green with an AppImage; `Mtlx*_Test` and `USDRenderCyclesMtlx_Test` pass; the user accepts the Tantive render.

## Decisions

- 2026-12-26 — **Its own milestone, ahead of any editing (user):** it is small, and it helps every Blender MaterialX export without the user touching a shader.
- 2026-12-26 — **Bump, an approximation (user):** a close match is accepted.
