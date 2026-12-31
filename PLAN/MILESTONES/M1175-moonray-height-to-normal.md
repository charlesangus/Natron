# M1175 - MoonRay Height To Normal

Translate MaterialX's `ND_heighttonormal_vector3` for MoonRay, so height-driven bumps render. A MoonRay map can't sample its neighbours, but the translator can write the height's nodes out again with the UVs shifted a little, and take the slope from the difference. That needs only the `ND_*` map shaders already shipped, so there is no fork change. In `.local/tantive-iv` every bump is an image channel read through UVs, which this covers. Code references are to origin/main on 2026-12-30; re-check them at claim. Member of F71 - MaterialX Closures And Bumps, and independent of its other members.

## Scope

**In:**
- `heighttonormal` whose height depends on UVs, through any chain of supported nodes, giving MaterialX's encoded tangent-space normal.
- Use through `normalmap` on any surface or closure, and directly by any other node.
- The coverage list, docs and a parity test.

**Out:**
- `blur`: none.
- Heights that vary by position, noise without a UV input or a non-UV primvar: still unsupported, with a reason that says the height must come from UVs.
- Cycles: M1082 - Cycles Height To Normal, which uses Cycles' own Bump node.

**Edge cases:**
- Constant height: the flat normal, with no extra nodes.
- Height mixing UV-driven and position-driven parts: unsupported, since only part of the slope would show.
- `texcoord` of another UV set, or UVs read through `geompropvalue`: shifted the same way.
- An image with no `texcoord` connected: it uses the default UVs, which are shifted.
- Several images of different sizes in one height: the smallest step wins.
- An image whose size can't be read, or a `natron://` live texture: a default step of 1/2048.
- The node's own `texcoord` input connected: it defines the UV space of the slope. If it isn't the UV the height reads, the material is unsupported.
- `scale` connected, zero or negative: works, since it is only a multiply.
- Mesh without UVs: flat, as MoonRay gives one constant UV.

**Assumptions:**
- Repeating the height's nodes costs up to three times its texture reads, which is acceptable. P2.T1 measures it.

## Phase 1175.1: Translation

- [x] M1175.P1.T1 — Settle the formula and the step
  - files: the bundled MaterialX library's `heighttonormal` implementation, `Engine/Nodes/Scene/Mtlx/MtlxMoonRayExpansions.cpp` (`expandTexcoord` ~86), `Engine/Nodes/Scene/Mtlx/MtlxMoonRaySurfaces.cpp` (`bindNormalMap` ~585)
  - approach: read MaterialX's definition with its constant scale factor, and write the normal in terms of the height's change along U and V. Work out the signs, since MoonRay's texcoord is (u, -v) and is corrected with a multiply. Choose forward or central differences and the step: one texel of the image, read from the file's header at translation, if that is cheap enough. Check how MoonRay filters the shifted lookups. Agree the scale factor with M1082.P1.T1 of M1082 - Cycles Height To Normal. No code.
  - verify: the Decisions entry gives the formula, signs and step, and a worked number for a sine height at `scale` 0.01.
  - size: M

- [x] M1175.P1.T2 — Write the shifted copies
  - files: `Engine/Nodes/Scene/Mtlx/MtlxMoonRayExpansions.cpp`, `Engine/Nodes/Scene/Mtlx/MtlxMoonRayBackend.cpp` (`kRejectedCategories` ~64), `Tests/Scene/MtlxMoonRayBackend_Test.cpp`
  - approach: stop rejecting the category and expand the node instead. Walk the native nodes that feed the height and copy only those that depend on UVs, sharing the rest. In a copy, every UV source gets an `add` of the step, and an image with no `texcoord` gets the default UVs plus the step. Then build the slope, scale, normalize and encode with the installed math shaders, per the 2026-12-30 formula entry. Fold the `normalmap`'s own scale into k rather than `bindNormalMap`'s [0, 1] dial, so negative and >1 scales work. Read the step from the image header with OIIO (header only, cached per resolved path). Fail with the Scope's reason on a position-dependent source. Name copies so repeated translation gives the same names.
  - verify: gtest on translated networks — an image through an extract gives the expected copies and shares its unshifted nodes; constant height adds none; noise on position fails with the reason; two `heighttonormal` nodes don't collide.
  - size: L

- [x] M1175.P1.T3 — Coverage list and docs
  - files: `Tests/fixtures/mtlx/coverage-moonray.json`, `Tests/Scene/MtlxCoverage_Test.cpp`, `Engine/Nodes/Scene/docs/MaterialX.md` (MoonRay section)
  - approach: remove the nodedef from the unsupported list. Use the conditional entry M1082.P1.T3 of M1082 - Cycles Height To Normal adds if it has merged; otherwise add one saying the height must come from UVs. Describe the limit and the cost in the docs.
  - verify: `MtlxCoverage_Test` passes, and fails if the entry is dropped.
  - size: M

- [x] M1175.P1.T4 — Conditional coverage entry after M1082's format lands
  - files: `Tests/fixtures/mtlx/coverage-moonray.json`, `Tests/Scene/MtlxCoverage_Test.cpp` if needed
  - approach: M1082.P1.T3 of M1082 - Cycles Height To Normal adds a `conditional` map (`{ "condition": text, "readBy": [...] }`, `readBy` optional) to the coverage lists, built on a `readers` field of `MtlxNodeMapping`. Once this branch is rebased onto the Feature branch with M1082 in it, add `ND_heighttonormal_vector3` to MoonRay's `conditional` with the condition "height must come from UVs" and no `readBy`.
  - verify: `MtlxCoverage_Test` passes, and fails if the entry is dropped.
  - size: M

## Phase 1175.2: Proof

- [x] M1175.P2.T1 — Compare the bump with a reference
  - files: `Tests/Scene/USDRenderMoonRayMtlx_Test.cpp`, the height image and `.usda` fixture under `Tests/fixtures/mtlx/` (shared with M1082.P2.T1 of M1082 - Cycles Height To Normal if it has merged)
  - approach: render a plane with a sine height on a `standard_surface` under a directional light, where the expected shading follows from MaterialX's formula. Repeat at UV scales 1 and 4 and with a negative `scale`. Time a 2K image height against the same material without the bump.
  - verify: gtest — mean and peak shading are within a stated tolerance of the analytic value at both UV scales; the negative case is mirrored; the bump leans the same way as in Cycles; the timing is recorded under Decisions.
  - size: L

**Verification gate:** the release gate is green; `Mtlx*_Test` and `USDRenderMoonRayMtlx*_Test` pass. The Tantive with its bumps in MoonRay is checked at the Feature's ship, once M1174 - MoonRay Closure Translation is in too.

## Decisions

- 2026-12-30 — **Shifted copies in the translator, not a fork shader (cat-plan):** it needs no fork change or image rebuild, and any UV-driven height works. A fork map that re-evaluates its input at a shifted UV would do the same at the cost of new C++ and ISPC code.
- 2026-12-30 — **Forward differences, one texel, k = scale/16 (M1175.P1.T1, consultant):** encoded = 0.5·normalize(−k·D_u, −k·D_v, 1) + 0.5 with k = scale·s_n/16 (MaterialX 1.39's `SOBEL_SCALE_FACTOR`, the same constant as M1082 - Cycles Height To Normal), D_u = (h(u+δ_u, v) − h)/δ_u and likewise for v: the centre plus two copies. Add the step after `expandTexcoord`'s (1, −1) multiply, so it is in MaterialX's (u, v); before it, the v step is (0, −δ_v). MoonRay decodes with X = dPds and Y = N×X, so the bump leans toward −∇h as in Cycles. δ = 1/width and 1/height from the image header (`OIIO::ImageInput::open(...)->spec()`, path resolved as `MtlxCyclesGeometry.cpp` ~343 does), smallest over the height's images; 1/2048 for `natron://`, UDIM or unreadable files. All three lookups share the state's footprint, so shifts never change mip level: primary rays get the exact texel slope, while indirect diffuse and glossy rays use closest-texel lookups on coarse mips and give a noisy bump on secondary bounces, which is accepted and documented. Worked number: h = 0.5·sin(2π·4u), 1024² image, scale 0.01 → at u = 0, D = 12.5651 (exact 12.5664), encoded (0.496073, 0.5, 0.999985), a 0.45° tilt.
- 2026-12-30 — **Coverage split in two (cat-pm):** M1082's conditional-entry format sits on a `readers` field its own translation adds, so it can't be cherry-picked here. P1.T3 removes the nodedef from the unsupported list and writes the docs now; P1.T4 adds the conditional entry after the rebase.
- 2026-12-30 — **Normal maps decode before `RgbToNormalMap` (gate 1 finding):** the first combined gate showed the bump shading too weak and the flat plane tilted. `bindNormalMap` (from F26 - MaterialX Translation) fed the raw tangent-space colour to `RgbToNormalMap`, which passes its input through unchanged, and DwaBase reads a NormalMap's output as a render-space normal (`EvalAttribute.h` ~176-196). It now puts MoonRay's `ND_normalmap_*` decoder (scale 1; the dial still carries the scale) between the colour and the converter, so the X = dPds, Y = N×X frame above holds through that decoder. A render-space model reproduced every measured gate-1 number to 3 decimals. The fix touches every MoonRay material with a normal map; goldens with normal maps may need re-recording, and `LiveTexture_Test.cpp` ~2126 still treats (0.5, 0.5, 1) as neutral for `RgbToNormalMap`.
- 2026-12-30 — **MoonRay's decoder mirrors V (gate 2 finding):** with no bitangent bound, MoonRay's `ND_normalmap_*` builds B = normalize(dPds × N), the opposite of MaterialX's N × T, so the earlier "Y = N×X" here is wrong: MoonRay's Y is X×N. Every translated normalmap therefore uses the `ND_normalmap_vector2` decoder with its y scale negated, which matches MaterialX exactly in the gate-2 model (U rising ±0.6473 measured vs model; V flipped sign before the fix). The bump test's peak-position check now wraps within one period, as the Cycles sibling's does; its U failures were whole-period offsets.
- **Default bitangent is dropped (gate 4).** A normal map not bound to the surface normal gets MaterialX's `defaultgeomprop="Bworld"` resolved into an `ND_bitangent_vector3` connection; on MoonRay's decoder a bound bitangent replaces its own dPds×N and would undo the V flip, so `flipNormalMapBitangent` erases that connection (any other bitangent source is kept). Code 7e263dd7ca; test-helper fix 6d89ae071e.
- 2026-12-31 — **Bump cost (M1175.P2.T1 timing, gate 5 run 52882430667):** heighttonormal on a 2048×2048 height at 512×512 px renders in 17.06 s bumped, 12.49 s with no normal input (×1.37) and 14.36 s with the image read once (×1.19) — well under the 3× texture-read cost assumed for three shifted reads.
