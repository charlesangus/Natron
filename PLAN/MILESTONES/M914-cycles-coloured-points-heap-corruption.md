# M914 - Cycles Coloured Points Heap Corruption

The prebuilt hdCycles in the dev image, built from the project's Cycles fork (`.local/forks/cycles`, `charlesangus/cycles`), corrupted the heap when it rendered a UsdGeomPoints prim with vertex `primvars:displayColor` and a bound material. Two crashes were seen:
- M852 - Utility Renderer Points's gate 49208827588 (b9cf882e50) aborted with `malloc(): invalid size (unsorted)` inside hdCycles' rprim sync, in `HdPrimvarsSchema::GetPrimvarNames` → `UsdGeomPrimvarsAPI::GetAuthoredPrimvars`. This came straight after a plain-spheres case, with no displayColor and no material, had rendered and released cleanly.
- An earlier abort was `free(): invalid next size (fast)` in `~UsdStage` at release.

The user narrowed M852's Cycles parity to uncoloured spheres (2026-12-13). Users who render coloured particles in Cycles hit this.

M363 - Geometry Display Extras has since fixed what is very likely the same bug on fork branch `natron/m363-primvar-size-check`:
- `b51f7a9ef` "drop a primvar whose length doesn't match its attribute instead of overrunning it" turns the release-build-only `assert` into a check.
- `624bebc41` copies float3 primvars at the 12-byte `packed_float3` stride. `Attribute::data_sizeof()` is 12 bytes for float3, but `ApplyPrimvars` used to convert to 16-byte `float3` and copy `n*16` bytes, overrunning every non-normal float3 primvar by about `4n` bytes.

The points path goes through the same code. `src/hydra/pointcloud.cpp` ~148-150 maps a vertex `displayColor` (or any colour-role primvar) to `ATTR_STD_VERTEX_COLOR`, and ~167 calls `ApplyPrimvars` (`src/hydra/util.cpp`), whose float3 branch now carries the fix. A `color3f[]` is a `VtVec3fArray`, so it takes that branch. Main's image already pins `624bebc410261bc9b19ed81536f2663eb9fdc805` (`tools/ci/local/deps/pins-image.json`, with the matching `Engine/Nodes/Scene/Shaders/manifest/cycles.json`). M852's crash predates that pin.

This milestone proves the coloured-points case is fixed by restoring colour parity in `Tests/Scene/NatronUtilityPointsParity_Test.cpp`. If the crash survives, it finds the remaining fault and fixes it in the fork.

## Scope

**In:**
- Colour restored to `NatronUtilityPointsParity`'s Cycles cases. `sphereStage()` gets vertex `primvars:displayColor` and a bound material again, and the Cycles comparison checks per-sphere mean colour as well as coverage, as M852's plan first described.
- A Cycles regression case: a coloured, material-bound points prim renders and releases cleanly several times in one process.
- If that still corrupts the heap, the fix lands in the Cycles fork, the image pin is bumped, and colour parity is restored.

**Out:**
- Bringing `624bebc41` into the other open fork branches, F24 - Deep Rendering and F26's: their owners take it when they next bump the pin (inbox note from M363).
- Natron Utility's own points renderer (M852 - Utility Renderer Points).
- Other primvar types (`float4`, `int`) unless the investigation finds the same fault there.

**Edge cases:**
- **A displayColor shorter or longer than the point count:** since `b51f7a9ef` this warns and drops the primvar instead of overrunning. The regression case authors one mismatched prim and expects a render with a warning, not a crash.
- **A constant displayColor:** handled separately via `set_color` (`pointcloud.cpp` ~155-161), not through `ApplyPrimvars`. Covered by one sphere in the test.
- **Widths and points primvars:** skipped by `PopulatePrimvars`, so not affected.

**Assumptions:**
- The image the gate uses is built from main's `pins-image.json`, not the stale `ARG NATRON_CYCLES_COMMIT` text in `tools/ci/local/README.md` (~197-222) or the Dockerfile comments (~39-50).
- M852 has merged, so the parity test is on main. Until then the file exists only on `m852-utility-renderer-points`.
- Point-cloud attribute sizing (`Attribute::element_size` for `ATTR_ELEMENT_VERTEX` on a PointCloud, `src/scene/attribute.cpp` ~35) equals the point count. This is not read yet. P1.T2 checks it if the crash survives.

## Phase 914.1: Prove or fix

- [x] M914.P1.T1 — Restore colour to the Cycles points parity
  - files: `Tests/Scene/NatronUtilityPointsParity_Test.cpp` (`sphereStage()` ~161-195 and its comment, `PlainSpheresRenderInCyclesAndReleaseCleanly` ~199, `SpheresCoverAsInCycles` ~209, `expectCyclesRendersAndReleases`)
  - approach:
    - Give `sphereStage()` a vertex `color3f[] primvars:displayColor` with a distinct colour per sphere, and bind a material to the points: a UsdPreviewSurface reading displayColor. Drop the heap-corruption comment.
    - `SpheresCoverAsInCycles` also compares each sphere's mean colour between Natron Utility and Cycles. Use the tolerance M852 used for coverage, widened only for colour noise, with the reason in a comment.
    - Add `ColouredPointsRenderInCyclesAndReleaseCleanly`, which renders and releases the coloured stage five times in one process, plus one prim whose displayColor has one entry too few. That render succeeds with the primvar dropped.
    - Use the bundled old gtest: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - verify:
    - A remote gate with `--repeat-test '^NatronUtilityPointsParity$:10'` has no FAILED iteration and no `malloc()`/`free()` abort.
    - The PM records the result in `## Decisions`. If it is clean, P1.T2 is skipped and marked not needed.
  - size: M

- [x] M914.P1.T2 — (not needed) If the crash survives: fix it in the Cycles fork and bump the pin
  - files: in the fork (`.local/forks/cycles`, new branch `natron/m914-points-primvars` off `624bebc41`): `src/hydra/pointcloud.cpp` (`PopulatePrimvars` ~120-170), `src/hydra/util.cpp` (`ApplyPrimvars`), `src/scene/attribute.cpp` (`element_size`), `src/scene/geometry_attributes.cpp` (point-cloud attribute packing). In Natron: `tools/ci/local/deps/pins-image.json` (cycles `version`, `url`, `asset`, `sha256`), `Engine/Nodes/Scene/Shaders/manifest/cycles.json` (`source.commit`).
  - approach:
    - Reproduce in the published image under ASan, or with `MALLOC_CHECK_=3`, using P1.T1's stage.
    - Find the overrun. Likely candidates:
      - the point-cloud element count against the primvar length;
      - the device-side packing of `ATTR_STD_VERTEX_COLOR` for point clouds.
    - Fix it in the fork with a length check rather than an `assert`. Push the branch.
    - Bump the pin to the new commit: version, URL, asset, the SHA-256 of `<repo>/archive/<commit>.tar.gz`, and the manifest commit. This changes the dev-image tag (`tools/ci/local/dev-image-tag.sh`), so the gate rebuilds the image.
    - Keep the fork branch. Main pins it.
  - verify: As for P1.T1, on the bumped image: `--repeat-test '^NatronUtilityPointsParity$:10'` has no FAILED iteration and no allocator abort, and the full Cycles suites (`ctest -R Cycles`) pass.
  - size: L

**Verification gate:**
- A remote gate passes: `tools/ci/remote/build.sh release --tests --repeat-test '^NatronUtilityPointsParity$:10'`.
- No FAILED iteration (grep FAILED) and no allocator abort.
- The full ctest is green, including the `Cycles*` suites.
- PR CI (debug) is green.

## Decisions

- 2026-12-13 — Cycles parity narrowed to uncoloured spheres (user). hdCycles corrupts the heap on points with vertex displayColor and a material, which is a pre-existing Cycles-fork bug, filed as this follow-up. This milestone restores it.
- 2026-12-16 — M363 fixed the float3 primvar stride overrun and turned the length `assert` into a check on fork branch `natron/m363-primvar-size-check` (`b51f7a9ef`, `624bebc41`), and main's image pins `624bebc41`. Other open fork branches (F24/F26) need the commit when they next bump the pin.
- 2026-12-18 — Planned as verify-first (planner). The points path calls the same `ApplyPrimvars` float3 branch M363 fixed, so restoring colour parity on the current image is expected to pass. A fork fix is planned only if it doesn't.
- 2026-12-29: freshness check (natron-executor-7). Main's image now pins cycles `9d7eccb94ea5`, which contains `624bebc41`. M852 has merged, so the parity test is on main. If P1.T2 is needed, branch the fork off `9d7eccb94ea5`, not `624bebc41`.
- 2026-12-29: P1.T1 committed as 23d127c52f on milestone/m914-cycles-coloured-points-heap-corruption; gate pending.
- 2026-12-29 (natron-executor-7) — Gate run 52655965452 on 23d127c52f: full ctest 1861/1861, and `^NatronUtilityPointsParity$` repeated 10 times with no FAILED line and no allocator abort. The coloured-points crash is fixed by the pinned Cycles (`9d7eccb94ea5`, which contains `624bebc41`); P1.T2 is not needed.
