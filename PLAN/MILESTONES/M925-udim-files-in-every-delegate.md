# M925 - UDIM Files In Every Delegate

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Raised by natron-executor-5, 2026-12-17 (change-request, refs M426). Widened 2026-12-31 (user, via /cat-discuss) from Cycles-only UsdPreviewSurface textures to every material path, MaterialX included.

A `<UDIM>` texture file on disk never reaches hdCycles' `ImageTextureNode::tiles`: the pinned fork has no UDIM handling under `src/hydra`, and `tiles` is only filled when a parameter of that name is authored. So Cycles renders UDIM files wrongly, and only live textures get the scene-index fix from M426 - UDIM Textures In Delegates.

The MaterialX path has the same gap. The Cycles MaterialX backend turns `ND_image_*` into an `image_texture` node with only `filename` set (`Engine/Nodes/Scene/Mtlx/MtlxCyclesGeometry.cpp`, `expandImage`), and `tiledimage` is inlined onto it. Nothing under `Engine/Nodes/Scene/Mtlx/` handles `<UDIM>` or `tiles`, so `USDOpenPBR` and MaterialX builder networks pass a literal `<UDIM>` path. The MoonRay MaterialX backend passes the filename as a string to MoonRay's MaterialX image shaders; whether those expand `<UDIM>` is unverified. Storm's MaterialX path likely handles `<UDIM>` natively, but nothing tests it.

Blocked on: M426 - UDIM Textures In Delegates (Deps: M426), for the delegate-side UDIM plumbing.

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
