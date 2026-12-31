# M671 - MikkTSpace Normal Map Decoding

The utility renderer decodes tangent-space normal maps in a per-triangle frame built from the triangle's position and UV edges. That frame lives in `applyNormalMap`, `Engine/Nodes/Scene/Utility/Kernels/PreviewSurface.slang` ~:249-281, called at `ShadeSurface.slang` ~:533. M313 - USDBakeTextures Node bakes in the MikkTSpace convention (per-vertex tangents), as other tools do. So a baked or imported tangent-space map seams on smooth meshes with skewed UVs in Natron's own renders. This milestone generates per-vertex MikkTSpace tangents on the utility renderer's meshes and decodes with them. It uses the `libs/mikktspace` that M313 - USDBakeTextures Node vendors. Filed from M313 - USDBakeTextures Node through the inbox (2026-11-29).

## Scope

**In:**
- Per-face-vertex MikkTSpace tangents, with a bitangent sign, for every utility-renderer mesh that has texture coordinates. They are built from its points, its shading normals and `st`, for each point step of a deforming mesh and on refined (subdivided) meshes.
- Decoding with the interpolated tangent and sign in the CPU and GPU paths.
- A seam-free render test against another delegate.

**Out:**
- Storm's and the external delegates' own normal-map decoding: Pixar's and the delegates' code is not patched here.
- Object-space normal maps and bump maps: unchanged.
- Changes to USDBakeTextures (M313 - USDBakeTextures Node) itself.

**Edge cases:**
- A mesh without `st`, or a face with degenerate UVs: keeps today's fallback frame (the comment at ~:264).
- Faceted meshes (no shading normals, `UtilityTypes.slang` ~:99): the tangents use the face normal, so the result matches MikkTSpace on flat shading.
- A deforming mesh: tangents per point step, interpolated over the shutter like the normals (`normalSteps`/`normalStride`).
- Instanced prototypes: tangents are computed once per prototype and shared.

**Assumptions:**
- Unconfirmed: the CPU path (`WavefrontCpu.cpp`) runs the same Slang kernels as the GPU path. If it has a separate C++ decoder, M671.P1.T2 changes that too.
- Unconfirmed: Cycles decodes normal maps with MikkTSpace tangents, so its render is a valid reference. M671.P1.T3 checks this in the bundled Cycles source before relying on it.
- `libs/mikktspace` is on main once M313 - USDBakeTextures Node merges.

## Phase 671.1: MikkTSpace tangents

- [x] M671.P1.T1 — Generate per-vertex tangents (8aa157e17a, milestone/m671-mikktspace-normal-map-decoding; built with the phase gate)
  - files: `Engine/Nodes/Scene/Utility/UtilityMesh.{h,cpp}`, `Engine/Nodes/Scene/Utility/UtilityScene.cpp`, `Engine/Nodes/Scene/Utility/Kernels/UtilityTypes.slang`, `Engine/Nodes/Scene/Utility/CMakeLists.txt`
  - approach: next to `syncNormals` (`UtilityMesh.h` ~:94), run mikktspace over the triangulated (or refined) mesh with its shading normals and `st`, giving a float4 per face-vertex (xyz tangent, w sign). Upload it as a new table after `kTableNormals` (`UtilityTypes.slang` ~:78), with steps and stride like the normals, for deforming meshes. Skip meshes without `st`. Link `libs/mikktspace`.
  - verify: gtest on `UtilityMesh`. A UV sphere's tangents are unit length, orthogonal to the normals and aligned with +u. A mirrored-UV quad gets a negative sign. A mesh without `st` gets no table.
  - size: L

- [x] M671.P1.T2 — Decode with the vertex tangent (9ae41a857f; built with the phase gate)
  - files: `Engine/Nodes/Scene/Utility/Kernels/PreviewSurface.slang`, `Engine/Nodes/Scene/Utility/Kernels/ShadeSurface.slang` (plus `WavefrontCpu.cpp` only if the CPU path decodes outside the Slang kernels)
  - approach: interpolate the hit's tangent and sign barycentrically, with the bitangent = sign * cross(N, T) as MikkTSpace specifies. Do not normalize per pixel before building the frame, matching the reference decoder. Pass that frame to `applyNormalMap` instead of the per-triangle edges when the mesh has the tangent table, and keep the current per-triangle path as the fallback.
  - verify: gtest. A flat quad with a constant (0.5, 0.5, 1) map shades exactly as no map. A known tilted texel on an axis-aligned quad gives the hand-computed normal on CPU and GPU (llvmpipe).
  - size: M

- [x] M671.P1.T3 — Seam-free baked map test (f40a13469f; built with the phase gate)
  - files: `Tests/Scene/UtilityNormalMap_Test.cpp`, `Tests/CMakeLists.txt`, a ≤256 px half-float reference crop under `Tests/fixtures/`
  - approach: bake a tangent-space map from a high-detail smooth sphere onto a low-poly sphere with skewed UVs, using M313's USDBakeTextures path. Render it with the utility renderer: compare pixels either side of the UV seam (within a tolerance), and compare the whole crop with a Cycles render of the same scene (after confirming Cycles decodes with MikkTSpace). Use the bundled gtest only (no `GTEST_SKIP`; return early when Cycles is absent).
  - verify: release gate runs the test green. The seam difference is within the tolerance, and the Cycles comparison passes.
  - size: L

**Verification gate:** release gate green per `.local/build-mode`; the `UtilityMesh` tangent tests and `UtilityNormalMap_Test` pass on CPU and on GPU (llvmpipe).

## Decisions

- T1 computes tangents at shade-table build (`WavefrontShadeTables`), not in `UtilityMesh::Sync`: per-step points and normals exist only after `atShutter`. Cached per geometry by topology/points/normals/st versions. New table `kTableTangents` = 14; `GeometryRecord` gains `tangentOffset/Steps/Stride` (80 → 92 bytes). w = 0 marks corners with no MikkTSpace frame (fallback hook for T2). Test suite `NatronUtilityTangents`. The phase is built and tested once, after T2 and T3.
- T2: frame built in Surface.slang `tangentFrame()` (shutter + barycentric blend, sign from the nearest corner, flipped for mirrored instances); falls back to the per-triangle frame when any corner sign is 0. CPU path shares the Slang kernels. Test suite `NatronUtilityNormalMap` uses constant normals (no texel scale/bias case) — T3's baked map covers a textured decode.
- T3: the baker can't project high-detail onto low-poly, so the test bakes through `SceneRaster::bakeUV` (shadingFrame) with an analytic high-detail normal, renders a jittered skewed-UV 12x8 sphere, and checks seam jump/max/mean error against an analytic n·L reference (each tolerance also asserts the old decode misses it by 2x), plus a gain-fitted Cycles comparison. Cycles uses MikkTSpace (fork `src/scene/mesh.cpp` ~:186, `src/kernel/svm/tex_coord.h`). Baker's normalized tangent is follow-up M1193 - Baker Unnormalized Tangent Frame. Phase gate: fast --tests --repeat-test UtilityNormalMap:5 on f40a13469f.
- Phase gate 1 (52897374050) on f40a13469f: rest green; NatronUtilityTangents failed on a 1e-8-wide south-pole sliver (float cos(-pi/2) ≠ 0 kept pole points apart) — test sphere now uses coincident pole points; UtilityNormalMap Cycles comparison failed on 9 silhouette pixels Cycles' filter mixes with background — those are now excluded (≤2% allowed). Seam tests measured max 0.034 / mean 0.0029 / seam 0.0026 vs old decode 0.166 / 0.0158 / 0.0295. Fix 400823d944 (tests only); gate 2 runs our three suites.
- Gate 2 (52922754755): the tangent test fixed; the Cycles worst pixel stayed at 0.256, with the old decode at 0.238, so it is a renderer difference, not the decode. The Cycles comparison now checks mean (with the 2x old-decode miss) and seam only, and prints the worst pixel; max stays bounded against the analytic reference (9e51e81447).
- Gate 3 (52926304964) on 9e51e81447: the three suites passed. At the Cycles worst pixel (16, 31), Cycles is 0.0024 while Utility is 0.258 and the reference 0.274, so Cycles is dark there. Draft PR #913 into feature/f57-utility-renderer-batch; review round 1.
- Review round 1 (Claude; Codex exec failed): 2 medium, 7 low. 8 fixed in aadacb772b: object-space decode with back-face negation as Cycles does, a motion-step sign fallback, a vertex-binding check, and discriminating tests (unnormalized frame, back face, mirrored instance); the Cycles seam bound dropped as non-discriminating. 1 declined (the tangent copies each serve a purpose). Gate 4 (52933801645): ctest 1902/1902 (retries were the known CacheStressTest, OverlayPointMapTest, USDRenderCyclesProjectionTest). The repeat step never ran because `UtilityNormalMap` also matched `NatronUtilityNormalMap`. Round 2 reviews the fix diff.
- Review round 2 (Claude): 1 medium, 2 low, all fixed (47572091d6): a unit face normal for faceted scaled instances, a reverse Cycles coverage check, a shared binding check. Gate 5 (52973258615): 1901/1902; the reverse coverage check compared against the analytic reference's mask (764 > 74); now against Utility's own coverage (0acc0cd337). Seam now max 0.026 / mean 0.0020. Gate 6 runs our three suites.
- Gate 6 (52979364478): three suites green. Merged into feature/f57-utility-renderer-batch as 04ac663684 (PR #913); main then merged into the Feature branch (5b3fc97ef8).
