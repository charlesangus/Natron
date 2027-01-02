# M925 - UDIM Files In Every Delegate

Goal: a `<UDIM>` texture file on disk shows every tile, with the same layout, in Storm, Cycles and MoonRay, through UsdPreviewSurface, `USDOpenPBR` and MaterialX builder `image`/`tiledimage` networks. A missing tile shows magenta with a warning, as live textures do.

Raised by natron-executor-5, 2026-12-17 (change-request, refs M426). Widened 2026-12-31 (user, via /cat-discuss) from Cycles-only UsdPreviewSurface textures to every material path, MaterialX included.

A `<UDIM>` texture file on disk never reaches hdCycles' `ImageTextureNode::tiles`: the pinned fork has no UDIM handling under `src/hydra`, and `tiles` is only filled when a parameter of that name is authored. So Cycles renders UDIM files wrongly, and only live textures get the scene-index fix from M426 - UDIM Textures In Delegates.

The MaterialX path has the same gap. The Cycles MaterialX backend turns `ND_image_*` into an `image_texture` node with only `filename` set (`Engine/Nodes/Scene/Mtlx/MtlxCyclesGeometry.cpp`, `expandImage`), and `tiledimage` is inlined onto it. Nothing under `Engine/Nodes/Scene/Mtlx/` handles `<UDIM>` or `tiles`, so `USDOpenPBR` and MaterialX builder networks pass a literal `<UDIM>` path. The MoonRay MaterialX backend passes the filename as a string to MoonRay's MaterialX image shaders; whether those expand `<UDIM>` is unverified. Storm's MaterialX path likely handles `<UDIM>` natively, but nothing tests it.


Acceptance sketch:
- A UsdPreviewSurface material reading a `<UDIM>` file on disk renders every tile correctly in Cycles.
- A `USDOpenPBR` material, and a MaterialX builder network with an `image` and a `tiledimage` node, reading a `<UDIM>` file on disk render every tile correctly in Storm, Cycles and MoonRay.
- The same scene shows the same tile layout in all three delegates.
- A missing tile renders magenta with a warning, as live textures do.

## Scope

**In:**
- Populating `ImageTextureNode::tiles` for UDIM files on disk on the UsdPreviewSurface path, in the Cycles fork or a Natron-side scene-index filter that lists the tiles found on disk.
- The same for the Cycles MaterialX backend's `image`/`tiledimage` expansion, sharing the tile listing with the path above.
- Checking MoonRay's MaterialX image shaders at the pinned commit for `<UDIM>` support, and patching or translating it if missing.
- Confirming Storm's MaterialX path with a test.
- A two-tile UDIM-file golden per delegate for an OpenPBR material, plus the Cycles UsdPreviewSurface case (≤256 px `.f32`).

**Out:**
- Live textures: already fixed by M426 - UDIM Textures In Delegates.
- `hextiledimage` with UDIM files, unless it falls out of the same tile listing for free.

## Phase 925.1: Disk tile lister and Cycles

- [x] M925.P1.T1 — Add a disk UDIM tile lister
  - files: `Engine/Nodes/Scene/UdimFileTiles.{h,cpp}` (new), the Engine CMake source list, `Tests/Scene/UdimFileTiles_Test.cpp` (new), `Tests/CMakeLists.txt`
  - approach: Given a resolved `<UDIM>` path, return the sorted tiles found on disk via `UsdShadeUdimUtils::ResolveUdimTilePaths` (empty layer), the gaps between 1001 and the highest tile found, and any tiles beyond 1100 (`LiveTextureSource::kLastUsdUdimTile`). Pure function, no cache.
  - verify: gtest on a temp dir with tiles 1001 and 1003 returns {1001, 1003} with gap {1002}; a path without the token returns empty.
  - size: M
- [x] M925.P1.T2 — Set Cycles `tiles` for UDIM files on disk
  - files: `Engine/Nodes/Scene/LiveTextureSceneIndex.cpp` (`filterNetwork`), `Tests/Scene/LiveTexture_Test.cpp`
  - approach: In `filterNetwork`, for Cycles, a `UsdUVTexture` or `cycles_image_texture` file that is not `natron://` and holds `<UDIM>` gets `tiles` = found tiles plus gaps. Cycles shows a listed tile that fails to load as `IMAGE_MISSING_RGBA` (1,0,1) (`src/util/types_image.h:18`). Post a warning naming the gaps. With no tile found: `replaceWithMissingColour` plus a warning. `hextiledimage` is left alone (Out).
  - verify: A unit test on an `HdMaterialNetworkInterface` network shows the `tiles` array authored, and the no-tile case becomes `cycles_value`.
  - size: M
- [x] M925.P1.T3 — Cycles UsdPreviewSurface UDIM-file golden
  - files: `Tests/Scene/USDRenderCycles_Test.cpp`, `Tests/fixtures/native-golden/USDRender/CyclesUdimFile.f32`
  - approach: Reuse `writeUdimQuad`/`createUdimGraph` (`USDRenderCycles_Test.cpp:2968-2987`). Write two tiny tile EXRs (1001 green, 1002 red) at test time, with no LFS source; golden ≤256 px. Add a gap case (1001, 1003) asserting magenta in 1002 and the warning.
  - verify: The test passes against the recorded golden.
  - size: M

## Phase 925.2: Storm

- [x] M925.P2.T1 — Storm UDIM-file tests for UsdPreviewSurface and OpenPBR
  - files: `Tests/Scene/USDRenderStorm_Test.cpp`, golden `StormUdimFileOpenPbr.f32`
  - approach: Same quad and tiles. Storm picks `<UDIM>` up natively (`hdSt/materialNetwork.cpp:712`, `StormTextureBudget.cpp:481`). Add a builder network with `image` + `tiledimage`. Record what a gap and a no-tile set render.
  - verify: Goldens match, and the per-tile layout matches the M925.P1.T3 golden.
  - size: M
- [x] M925.P2.T2 — Storm missing-tile colour (only if M925.P2.T1 shows no magenta)
  - files: `Engine/Nodes/Scene/LiveTextureSceneIndex.{h,cpp}` (register for Storm, expose `replaceWithMissingColour`), `Tests/Scene/USDRenderStorm_Test.cpp`
  - approach: Apply the M925.P1.T1 lister in a Storm material filter: a no-tile set gets the missing colour plus a warning; gaps get a warning only (see Decisions).
  - verify: The no-tile test renders (1,0,1) and logs the warning.
  - size: M

- [x] M925.P2.T3 — Storm MaterialX UDIM files by per-tile expansion
  - files: `Engine/Nodes/Scene/LiveTextureSceneIndex.{h,cpp}` (the Storm material filter), `Tests/Scene/USDRenderStorm_Test.cpp`, `Tests/Scene/LiveTexture_Test.cpp`, golden `StormUdimFileOpenPbr.exr`
  - approach: In the Storm filter, rewrite a MaterialX `image`/`tiledimage` node whose file has `<UDIM>` into one `image` node per tile found by the M925.P1.T1 lister, each reading its tile with UVs offset into 0-1, selected by the tile under the UV (plain MaterialX nodes Storm compiles). Gaps stay black with the existing warning. Warn when the tile count would exceed Storm's sampler limit.
  - verify: `StormUdimFileOpenPbr` and a builder `image`/`tiledimage` case show every tile with the Cycles layout; unit test covers the rewrite.
  - size: L

## Phase 925.3: MaterialX in Cycles and MoonRay

Rebase onto F71 - MaterialX Closures And Bumps before this phase if it has landed: F71 rewrites `expandImage` in `MtlxCyclesGeometry.cpp` and changes `MtlxMoonRayExpansions.cpp`. Phases 925.1 and 925.2 do not touch F71's files.

- [x] M925.P3.T1 — Cycles MaterialX UDIM-file goldens
  - files: `Tests/Scene/USDRenderUdimFiles_Test.cpp` (new, clear of F71's Mtlx test files), goldens `CyclesUdimFileOpenPbr.f32` and `CyclesUdimFileTiledImage.f32`; `Engine/Nodes/Scene/Mtlx/MtlxCyclesGeometry.cpp` only if needed
  - approach: `USDOpenPBR`, plus a builder `image` + `tiledimage` network, over M925.P1.T3's tiles; M925.P1.T2 already sets `tiles`. If `expandImage` falls back to `default` (resolving a pattern, `MtlxCyclesGeometry.cpp:349-355`), resolve with `UsdShadeUdimUtils::ResolveUdimPath`, designed against F71's version of the file.
  - verify: Goldens match, and per-tile colours equal M925.P1.T3's.
  - size: M
- [x] M925.P3.T2 — MoonRay MaterialX UDIM files
  - files: `Engine/Nodes/Scene/Mtlx/MtlxMoonRayExpansions.cpp`, `Engine/Nodes/Scene/Mtlx/MtlxMoonRayBackend.cpp`, `Tests/Scene/USDRenderUdimFiles_Test.cpp`, golden `MoonRayUdimFileOpenPbr.f32`
  - approach: Find whether the installed `ND_image_*` DSO (moonshine a3c8667 under openmoonray ee4955e, classes read from `RDL2_DSO_PATH`, `MtlxMoonRayBackend.cpp:197`) expands `<UDIM>`. `ImageMap` at moonray ffb02ed does, with a missing-tile default colour (`dso/map/Image/ImageMap.json:17,25,33`). If the DSO does not, translate UDIM-path `image`/`tiledimage` nodes to `ImageMap` with default colour (1,0,1), plus a warning for gaps found by the M925.P1.T1 lister.
  - verify: Golden matches, a gap tile is magenta, and `MtlxMoonRayBackend_Test` covers the mapping.
  - size: L
- [x] M925.P3.T3 — Cross-delegate tile-layout test and docs
  - files: `Tests/Scene/USDRenderUdimFiles_Test.cpp`, `Engine/Nodes/Scene/docs/materialx-translation.md`
  - approach: One OpenPBR scene rendered in all three delegates; compare the mean colour of each tile region, not pixels. Document UDIM-file handling.
  - verify: The test passes.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh release --tests` green, including the new Cycles, Storm and MoonRay UDIM-file goldens (no `--gui` scripts: every check is a ctest).

## Decisions

- 2027-01-01 (natron-executor-7) — Review round 1 (Claude opus; codex exec failing): 6 fixed in 7fe607f5ce (cached thread-safe tile listing with warn-once, Storm cap from GL_MAX_TEXTURE_IMAGE_UNITS, Cycles UDIM coords unwrapped for any address mode, shared test helpers, MoonRay outside-tile magenta), 1 deferred to M1220 - Storm MaterialX Live UDIM Textures. Gate 53185044877 green. Merged into feature/f56-delegate-render-fixes as fc86f6b556 (PR #951).

- 2027-01-01 (natron-executor-7) — Phase 925.3 in 0b0a07d9e2 + c45bd6ad01, goldens c2bd4c5cc4. MoonRay's materialx_shaders reads `<UDIM>` in scalar mode but its ISPC path returns the fatal colour for any UDIM file (`image.ispc`/`tiledimage.ispc` check only `mTexture`), so the MoonRay filter uses the same per-tile expansion as Storm (v flipped, gaps end in the missing colour; an authored `default` no longer applies to gaps). Upstream fix is follow-up M1219 - MoonRay MaterialX UDIM Shader Fix. Cycles MaterialX: `expandImage` keeps the `<UDIM>` token; the existing filter sets `tiles`. The gate's golden-recording ctest list gained the UDIM-file suites (`remote-build.yml`).

- 2027-01-01 (user) — Storm's MaterialX path can't sample a `<UDIM>` file: USD 26.08 hdSt binds it as a `sampler2DArray` (`hdSt/codeGen.cpp:4193-4258`) while `materialXShaderGen.cpp:1014-1024` samples a `sampler2D`, so the shader fails to compile and the fallback draws. The user chose a Natron-side per-tile expansion in the Storm filter (M925.P2.T3) over patching hdSt or deferring. Storm's native gap is black and a tile-less set falls back to black, so M925.P2.T2 adds the missing colour; done in ff0434ba72, golden in 0dbb125f8c.

- 2027-01-01 (user) — Relative `<UDIM>` paths must be supported: the tile lister resolves them against the same anchor Natron uses for other relative texture paths, instead of listing no tiles. Done in 5d32271180: the anchor is USD's (the authoring layer, which UsdImaging already applies before the filter; the working directory when there is none, as the default resolver does). Known gap: a `./` path whose layer directory holds no tile 1001-1100 falls back to the working directory, because the renderer-plugin scene index has no stage.

- 2027-01-01 (natron-executor-7) — M925.P1.T1 and P1.T2 in 6a3c5a4730 on milestone/m925-udim-files-in-every-delegate (off feature/f56 1beb145d76), with the P1.T3 tests; P1.T3 stays open until its golden is recorded. Implementer choice: a `tiles` value already authored on the node is kept.

- 2027-01-01 (natron-executor-7) — Elaborated by an opus consultant. Natron-side fix, no Cycles fork change: the pin (18a83a2) has no UDIM code under `src/hydra`, but `tiles` is a node socket (`src/scene/shader_nodes.cpp:284`) that hdCycles maps by name, already used by M426 (`LiveTextureSceneIndex.cpp:516-518`).
- 2027-01-01 — One filter for both Cycles paths: `MtlxSceneIndex` runs before the live-texture filter (`EngineLifecycle.cpp:181-196`, `AppManager.cpp:827`), whose `fileParameter` covers `cycles_image_texture`; `tiledimage` inlines to `image`; UsdImaging keeps `<UDIM>` in the resolved path (`materialParamUtils.cpp:78-95`).
- 2027-01-01 — The lister uses `UsdShadeUdimUtils`, already used at `USDPreviewSurface.cpp:1056`.
- 2027-01-01 — Missing tiles for files on disk (nothing declares the tile set): no tile at all makes the whole texture magenta plus a warning in every delegate; a gap below the highest tile is magenta in Cycles and MoonRay (both support it) and a warning only in Storm unless M925.P2.T1 finds a cheap way. Confirmed by the user, 2027-01-01 (user).
- 2027-01-01 — Unconfirmed at elaboration: whether moonshine a3c8667's MaterialX image shaders expand `<UDIM>` (hence L on M925.P3.T2), and whether Storm's MaterialX path reads UDIM textures beyond the binding (M925.P2.T1 settles it).
- 2027-01-01 (user, F56 UAT round 1) — Sparse UDIM sets are normal practice (e.g. 1001-1002, 1011-1012): a gap is not an error. Gaps render with no missing colour and no warning in every delegate; only a set with no tile on disk is magenta + warning. Supersedes the earlier gap rule.
- 2027-01-01 (user) — Cycles gaps stay magenta where geometry actually samples a gap tile (kernel limit), with no warning; no fork change.
