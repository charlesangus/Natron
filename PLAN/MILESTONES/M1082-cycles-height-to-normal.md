# M1082 - Cycles Height To Normal

Translate MaterialX's `ND_heighttonormal_vector3` in Cycles, so materials that make a normal from a height texture render instead of falling back to magenta. Blender's MaterialX export writes every bump this way. In `.local/tantive-iv` it is the only nodedef Cycles lists as unsupported, and it stops 10 of 12 materials (all but `glow` and `glass`): an image's channel feeds `heighttonormal`, which feeds `ND_normalmap_float`, which feeds the BSDFs' normals. Cycles' own Bump node does the equivalent work. Code references are to origin/main on 2026-12-26; re-check them at claim. Independent of F67 - Material Editing. Member of F71 - MaterialX Closures And Bumps.

## Scope

**In:**
- `heighttonormal` feeding a `normalmap` node, directly or through a nodegraph boundary, translated to one Cycles Bump node.
- Bump strength that follows MaterialX's definition of `scale`, at any UV scale.
- The `normalmap` node's own scale and normal input.
- The coverage list, the MaterialX docs and a parity test.

**Out:**
- MoonRay: M1175 - MoonRay Height To Normal.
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

- [x] M1082.P1.T1 — Settle how scale maps to Bump distance
  - files: the bundled MaterialX library's `heighttonormal` implementations, Cycles' Bump node source, `Engine/Nodes/Scene/Mtlx/MtlxCyclesGeometry.cpp` (`expandNormalMap` ~447, `expandBump` ~536)
  - approach: read the definition of `scale` in the bundled MaterialX version, including any constant factor, and derive the Bump distance that gives the same slope. It depends on how large a UV unit is on the surface. Check what Cycles exposes for that, such as derivatives through its Geometry or Texture Coordinate nodes. Record the formula, its cost in nodes and its limits under Decisions. No code.
  - verify: the Decisions entry gives the formula and a worked number for a unit plane with UVs 0 to 1, at `scale` 0.01.
  - size: L

- [x] M1082.P1.T2 — Translate the pair to a Bump node
  - files: `Engine/Nodes/Scene/Mtlx/MtlxCyclesGeometry.cpp`, `Engine/Nodes/Scene/Mtlx/MtlxCyclesBackend.cpp`, `Engine/Nodes/Scene/Mtlx/MtlxBackend.{h,cpp}`, `Tests/Scene/MtlxCyclesBackend_Test.cpp`
  - approach: in `expandNormalMap`, look for a `heighttonormal` source after nodegraph inlining, and emit one Bump node from its height, with distance = scale·s_n·L/16 where L is measured by the UV-unit probe in the 2026-12-30 Decisions entry; share the probe across every normalmap in the material with the same texcoord and normal. Don't encode a tangent-space normal and decode it again: Cycles' tangent and MaterialX's can differ. The backend may need a way to accept a node only when its reader consumes it; any other reader keeps today's error, with the new reason.
  - verify: gtest — the Blender pattern gives one main Bump plus the shared UV-unit probe (P1.T1 decision) and no normal map node; two readers give two; a `heighttonormal` read by a `mix` is untranslatable with the new reason; each constant case in Scope gives the surface's normal.
  - size: L

- [x] M1082.P1.T4 — Give ND_bump MaterialX's strength
  - files: `Engine/Nodes/Scene/Mtlx/MtlxCyclesGeometry.cpp` (`expandBump` ~536), `Tests/Scene/MtlxCyclesBackend_Test.cpp`
  - approach: `ND_bump` is `heighttonormal` plus `normalmap(scale)` (`stdlib_ng.mtlx` ~3041), but `expandBump` sets distance = scale, 16× too strong and blind to UV scale. Use the same distance = scale·L/16 and the shared UV-unit probe from M1082.P1.T2.
  - verify: gtest — an `ND_bump` at scale 0.01 on a UV-unit plane gives distance 6.25e-4 through the probe; it shares the probe with a `heighttonormal` pairing on the same texcoord.
  - size: M

- [x] M1082.P1.T3 — Coverage list and docs
  - files: `Tests/fixtures/mtlx/coverage-cycles.json`, `Tests/Scene/MtlxCoverage_Test.cpp`, `Engine/Nodes/Scene/docs/MaterialX.md` (~158)
  - approach: the coverage test asks about nodedefs one at a time, so let the list say that a nodedef translates only in a pairing, and what the pairing is. Regenerate or edit the docs' list the way it is produced today.
  - verify: `MtlxCoverage_Test` passes, and fails if the pairing entry is dropped or a supported node is listed.
  - size: M

## Phase 1082.2: Proof

- [x] M1082.P2.T1 — Compare the bump with a reference
  - files: `Tests/Scene/USDRenderCyclesMtlx_Test.cpp`, a small committed `.usda` fixture and height image under `Tests/fixtures/mtlx/`
  - approach: render a plane with a smooth analytic height, a sine, under a directional light. The expected normal, and so the shading, follows from MaterialX's formula, so no reference image is needed. Repeat at UV scales 1 and 4, and with a negative `scale`. Also render the Blender-shaped BSDF network with an image height.
  - verify: gtest — mean and peak shading are within a stated tolerance of the analytic value at both UV scales; the negative case is mirrored; the Blender-shaped material renders with no fallback warning.
  - size: L

- [x] M1082.P2.T2 — Render the Tantive asset
  - files: none committed; render script and images under `.local/tmp/`
  - approach: load `.local/tantive-iv/Star Wars Tantive IV Model - cleaned.usdc` through `USDRead` and `USDRender` with Cycles, from the gate's AppImage. Compare with a build of main. List every material that still falls back, with its reason. The asset is never committed. The headless rig in `.local/tmp/tiv-gap/` (`mk.py`, `full.py`, `r.py`, `go.sh`) already renders the ship and a 12-sphere sheet from an AppImage in seconds. Expect missing hull parts: see the opacity entry under Decisions.
  - verify: no material falls back in Cycles; before and after images go to the user, one file each. If another cause turns up, it is reported with the shader's name rather than worked around.
  - size: M

**Verification gate:** the release gate is green with an AppImage; `Mtlx*_Test` and `USDRenderCyclesMtlx_Test` pass; no Tantive material falls back in Cycles. The user's acceptance of the Tantive render is collected at the UAT of F71 - MaterialX Closures And Bumps.

## Decisions

- 2026-12-26 — **Its own milestone, ahead of any editing (user):** it is small, and it helps every Blender MaterialX export without the user touching a shader.
- 2026-12-26 — **Bump, an approximation (user):** a close match is accepted.
- 2026-12-30 — **Confirmed by rendering (cat-plan):** a release AppImage renders the 12 Tantive materials with 10 falling back in Cycles, and the warning names only `ND_heighttonormal_vector3`. With every `normalmap` input replaced by a flat normal, nothing falls back. The mixed and layered BSDFs already translate, with approximation notes for `ND_layer_bsdf`.
- 2026-12-30 — **The asset's own opacity hides hull parts (user: leave it to them):** Blender's exporter baked a surface opacity of exactly 0 into `main_body`, `main_body_middle`, `grills` and `main_body_front_inside`, and 0.54 into `main_body_middle_gunner`. Natron renders that as authored. The user repairs the asset. Missing parts in an acceptance render of the unrepaired file are not a translation failure.
- 2026-12-30 — **Scale maps to Bump distance through a measured UV unit (M1082.P1.T1, consultant):** MaterialX 1.39's `heighttonormal` uses a fixed 1/16 (`SOBEL_SCALE_FACTOR`), so its normal is normalize(N − s_n·(scale/16)·(h_u·T̂ + h_v·B̂)) and screen space cancels. Cycles' Bump with strength 1 gives normalize(N − distance·∇h), so distance = scale·s_n·L/16, with L the world length of one UV unit. Cycles exposes no derivatives, but Bump's distance is linkable: one probe Bump per UV axis (height = that UV component, distance 1, same normal input) gives g = |B − (B·N)N|/(B·N), and L = 1/√(g_u·g_v); below ε (no or constant UVs) a select uses L = 1 world unit, so the no-UV approximation is a static note, not a per-mesh report. Cost: one main Bump, two probe Bumps, a Separate XYZ and about 14 math nodes, shared per texcoord and normal. Anisotropic or skewed UVs get the geometric-mean L; a connected tangent is ignored since Bump builds its frame from dP. Worked number: unit plane, UVs 0–1, s_n 1, scale 0.01 → distance 6.25e-4 (1.5625e-4 at UV scale 4). M1175 - MoonRay Height To Normal uses the same k = scale·s_n/16.
- 2026-12-30 — **`ND_bump` fixed here too (cat-pm):** the consultant found `expandBump` 16× too strong; it shares the probe, so M1082.P1.T4 fixes it in this milestone rather than a follow-up.
- 2026-12-30 — **Tantive render (M1082.P2.T2):** gate-3 AppImage (7f4e15e0bd) renders the ship in Cycles with no fallback; main fell back on all 10 hull materials (`ND_heighttonormal_vector3`). Remaining notes are approximations only (`ND_layer_bsdf` base/top, `ND_normalmap_float` in, glass OpenPBR inputs). Before/after/opaque images sent to the user; renders under `.local/tmp/f71-tiv/`.
