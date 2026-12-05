# M797 - Cycles Preview Surface Displacement

Terrain from heightmaps should render with true displacement in Cycles. M251 - Cycles Rendering ignores UsdPreviewSurface `displacement` because it needs tessellation (decision 2026-11-05). Native Cycles networks already render true displacement (M353 - Cycles Native Shaders). This milestone maps the preview surface's `displacement` input to Cycles' displacement output. On meshes that author subdivision (M494 - Delegate Subdivision dicing) the method is Displacement And Bump; on other meshes it is bump only. MoonRay gets the same check.

Code (2026-12-05):
- The Cycles fork's Hydra material translation of UsdPreviewSurface (pinned by `tools/ci/local/build-cycles.sh`). The M251 per-input list is in `PLAN/MILESTONES/M251-cycles-rendering.md` Decisions, 2026-11-05.
- Subdivision: M494 - Delegate Subdivision (`subdivisionScheme`, dicing rate settings).
- MoonRay preview-surface translation in the MoonRay fork (`tools/ci/local/build-moonray.sh`).

## Scope

**In:**
- Cycles: a UsdPreviewSurface `displacement` input (constant or texture-driven) feeds a Displacement node (scalar height along the normal, midlevel 0) into the material's displacement output.
  - Method is Displacement And Bump when the bound mesh has `subdivisionScheme` ≠ none, otherwise Bump.
  - The dicing rate follows M494's render settings.
- MoonRay: check the same input. If it's ignored, map it to MoonRay's displacement (for example `NormalDisplacement`) in our fork, under the same subdivision rule.
- Storm: unchanged (no displacement). Documented.
- Docs: a note in USDPreviewSurface's docs on displacement per delegate.

**Out:**
- Utility renderer adaptive displacement: M289 - Utility Adaptive Subdivision.
- Vector displacement: no milestone (UsdPreviewSurface is scalar).

**Edge cases:**
- Displacement texture with no UVs: no displacement, and the delegate's existing missing-primvar warning applies.
- A large displacement on a coarse non-subdivided mesh: bump only, by design.

## Phase 797.1: Displacement

- [ ] M797.P1.T1 — Cycles preview-surface displacement
  - files: the Cycles fork's Hydra material translation (UsdPreviewSurface → Cycles nodes), `tools/ci/local/build-cycles.sh` (pin bump), `Tests/CyclesPreviewDisplacement_Test.cpp` (new), `Tests/fixtures/cycles_preview_displacement/` (128 px references)
  - approach: Wire `displacement` through a Displacement node into the output and set the method from the mesh's subdivision scheme. Remove `displacement` from the ignored-inputs list. Push the fork commit, then bump the pin.
  - verify: gtest render. A subdivided plane with a checker height texture shows silhouette displacement at a grazing camera (the reference matches). The same plane without subdivision shows shading only (a flat silhouette). Removing the input matches the undisplaced reference.
  - size: L
- [ ] M797.P1.T2 — MoonRay check and docs
  - files: the MoonRay fork's preview-surface translation (only if it ignores displacement), `tools/ci/local/build-moonray.sh`, `Tests/CyclesPreviewDisplacement_Test.cpp` (MoonRay case), `Engine/Nodes/Scene/docs/USDPreviewSurface.md`
  - approach: Render the same scene in MoonRay and patch it if needed, under the same rule. Document per-delegate behaviour.
  - verify: The MoonRay subdivided case shows silhouette displacement matching its reference.
  - size: M

**Verification gate:** CI green. Release gate green with `CyclesPreviewDisplacement_Test` passing for Cycles and MoonRay. Fork pins are pushed. Before/after screenshots of a terrain are shared.

## Decisions
- 2026-12-05 — True displacement on subdivided meshes, bump otherwise. MoonRay is checked the same way (user, grill).
