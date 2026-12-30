# M426 - UDIM Textures In Delegates

UDIM live textures from M311 - UDIM Live Textures render in Cycles and MoonRay, not only
Storm. Split out of M311's Phase 311.4 (user, 2026-11-13) so F11 - Texture Painting does not
wait on F9 - Delegate Projection; this milestone waits for F9 to land instead (its `Deps` name
M343 - Live Textures In Delegates, an F9 member).

## Scope

**In:**
- Cycles and MoonRay show every declared UDIM tile of a live texture.
- A missing tile renders magenta with a warning, as in Storm.

**Out:**
- UDIM in Storm, the store and the resolver — M311 - UDIM Live Textures (done).
- Texture painting across tiles — F11 - Texture Painting.

## Phase 426.1: Delegates

- [x] M426.P1.T1 — Tile-patterned shared-memory names
  - files: `Engine/Nodes/Scene/LiveTextureSharedMemory.{h,cpp}`, `Engine/Nodes/Scene/LiveTextureSceneIndex.cpp`, `Tests/Scene/LiveTexture_Test.cpp`
  - approach: name tile files `natron-<session>-<hash(set URI)>.<tile>.natron`. For a `<UDIM>` URI the filter holds every declared tile (stand-ins included) and rewrites `file` to the same name with `<UDIM>` in the tile's place; unchanged tiles can be hard-linked into a new set version's name instead of copied. Single textures keep their current name; Storm's path is unchanged. Today `filterNetwork` looks up the whole set URI, finds no single buffer and shows the set magenta.
  - verify: gtest — substituting each declared tile for `<UDIM>` opens a file holding that tile's pixels; two sets share no file prefix; Storm's UDIM golden still matches.
  - size: M
- [x] M426.P1.T2 — UDIM live textures in Cycles
  - files: `Engine/Nodes/Scene/LiveTextureSceneIndex.cpp`, `Tests/Scene/USDRenderCycles_Test.cpp`, golden `CyclesUdimTiles.f32`
  - approach: in the Cycles branch of the filter, set a `tiles` `VtIntArray` parameter of the declared tiles next to the `alpha_type` override. hdCycles maps parameters onto sockets by name (`src/hydra/material.cpp`), converts int arrays (`node_util.cpp`), and `ImageTextureNode`'s `tiles` socket makes `add_image` substitute `%04d` (`src/scene/image.cpp`). There is no fork change.
  - verify: a two-tile CPU golden shows both tiles; a failed tile renders magenta with the store's warning; Storm's UDIM golden still matches.
  - size: M
- [x] M426.P1.T3 — UDIM live textures in MoonRay
  - files: `Tests/Scene/USDRenderMoonRay_Test.cpp`, golden `MoonRayUdimTiles.f32`; `Engine/Nodes/Scene/LiveTextureSceneIndex.cpp` only if needed
  - approach: first read UdimTexture at the pinned `moonray/moonray` submodule commit (`tools/ci/local/deps/pins-image.json`). hdMoonray passes a `<UDIM>` path straight to `ImageMap.texture`. T1's per-set names should be enough; patch only if MoonRay needs more.
  - verify: a two-tile CPU golden shows both tiles; two UDIM sets in one scene don't pick up each other's tiles.
  - size: M

**Verification gate:** the LiveTexture gtests and the Storm, Cycles and MoonRay UDIM goldens pass in a remote `build.sh release --tests --record-goldens --gui "Tests/gui/scene_live_texture_udim.py"` (new goldens are ≤256 px `.f32`); images of both delegates' two-tile goldens go to the user for sign-off.

## Decisions

- 2026-12-17: freshness check (opus consultant, natron-executor-5). Cycles needs no fork patch, because hdCycles already maps a `tiles` int-array parameter onto `ImageTextureNode`. Shared-memory names become per set and per tile, so `<UDIM>` substitution works in both delegates. The claim was handed back because M311's code is not on main until F11 - Texture Painting lands. UDIM files on disk (Read-based) never reach Cycles' `tiles` either, which is separate scope for the inbox.
- 2026-12-29: freshness check (natron-executor-7). F11 - Texture Painting has landed, so M311's UDIM code is on main; `filterNetwork` and the `alpha_type` override are still in `LiveTextureSceneIndex.cpp`. Tasks unchanged.
- 2026-12-29: P1.T1–T3 committed as 8d4df95234 on milestone/m426-udim-textures-in-delegates. T1 also changed `LiveTextureStore.{h,cpp}` (new `getHeldTiles`, hard-linked reused tiles). T3: MoonRay's UdimTexture at the pin globs the per-set prefix, so no MoonRay-side change was needed. Goldens are recorded by the gate.
- 2026-12-30 — Review r1 on #898 (4 low): fixed in 782fccc04b. UDIM sets read by a node that can't take tiles, or missing a declared tile, now show the missing colour with a logged reason. Cycles environment/MaterialX readers with a UDIM path now go to the missing colour instead of a tile-less pattern.
