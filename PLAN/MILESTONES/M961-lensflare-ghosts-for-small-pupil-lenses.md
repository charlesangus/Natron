# M961 - LensFlare Ghosts For Small-Pupil Lenses

LensFlare traces no visible ghosts for wide fisheyes whose small entrance pupil sits behind a large front element. The ghost preprocess grid (`initialGrid`, 16 rings from `kPreprocessDivisions`) spreads over the whole front surface, and `raysInsideGhost` keeps only the rays that pass inside the stop. When the pupil is smaller than about 1.4 times the ring spacing, almost no rays pass and the ghosts vanish. Found by natron-executor-7 in M471 - Lens Browser Previews (inbox 2026-12-19): in the package-time thumbnails of gate 50418501895, Canon EF8-15, Kinoptik Super-Tegea 1.9mm and Tegea 5.7mm, both Nikon Fisheye-Nikkor 6mm, Olympus OM Zuiko 8mm and Sigma 8mm F3.5 render only the light, with no ghost pixels. Every working lens has a pupil-to-ring-spacing ratio of at least 1.48; every failing one is at most 1.40. The probe scripts are in `.worktrees/m471/build/m471-probe/` on natron-executor-7's host.

The code lives on `feature/f31-lens-flares`.

## Scope

**In:**
- Seeding the preprocess grid where the light's beam actually reaches the stop, for any lens.
- The same grids on the CPU and GPU paths.
- Re-recording LensFlare goldens only where the output legitimately changes.

**Out:**
- Ghost shading, ghost count or the starburst: unchanged.

**Edge cases:**
- Lenses that already work keep their current grid, so their goldens do not move.
- A light outside the lens's field of view still gives no ghosts.

## Phase 961.1: Seed the grid inside the beam

- [x] M961.P1.T1 — Seed the ghost grid where the light's rays pass the stop (7255e8678b; unbuilt)
  - files: `Engine/Nodes/Generator/LensFlareGhosts.cpp` (`initialGrid` ~164, `raysInsideGhost` ~213, `preprocessGhosts` ~394), `Engine/Nodes/Generator/LensFlareGhosts.h` (`kPreprocessDivisions` ~87, `initialGrid` ~132), `Tests/Native/LensFlareGhosts_Test.cpp`
  - approach: in `preprocessGhosts`, when too few default-grid rays pass the stop, find where the light's beam actually crosses the front surface (scan along and across the light direction), or project the entrance pupil, and seed the grid there. Keep the default grid whenever enough rays pass, so working lenses are untouched. Keep `initialGrid` the single source of grids, so that the GPU path and `Tests/Native/NativeLensFlareGpu_Test.cpp` (~430, which builds grids with `initialGrid`) get the same grids.
  - verify: a new `LensFlareGhosts_Test` case loads one failing prescription from the lens database (Sigma 8mm F3.5) with the default light, and gets rays inside the stop for the ghost paths that the default grid left empty. The existing LensFlareGhosts and NativeLensFlareGpu tests stay green.
  - size: L

- [x] M961.P1.T2 — Render the failing lenses and update the goldens that legitimately change (4fb0252566)
  - files: `Tests/fixtures/native-golden/LensFlare/` (only goldens whose output changes), `Tests/Native/NativeLensFlare_Test.cpp`, `Tests/Native/NativeLensFlareGpu_Test.cpp`
  - approach: render the seven lenses listed above with the default light, CPU and GPU, and check that each now shows ghost pixels. Run the LensFlare golden tests: a golden that changes for a working lens is a regression in T1, not a re-record. Re-record only goldens of lenses that had no ghosts, keeping references at or under 256 px, half-float and compressed (LFS quota).
  - verify: the seven renders show ghost pixels; the LensFlare golden and CPU/GPU parity tests pass; `git diff --stat` on the fixtures lists only goldens of the previously failing lenses.
  - size: M

**Verification gate:** a fast gate (`build.sh --tests`) green with the LensFlare suites. The renders of the seven lenses, one file per lens, go to the user before sign-off.

## Decisions

- 2026-12-27 — **Per-ghost seeding (user):** the golden lens (Nikon 28-85mm) is under-sampled by the 16-ring grid too (52 of 160 ghosts with a real beam culled in the default scene). Any ghost the default grid measures empty gets a grid seeded over its beam footprint at the stop. Nikon 28-85 goldens (default, offAxis, coatingsSeed1, isolatedGhost, scaleWithFStop) re-record as an improvement with before/after renders for the user; dgauss50/planar50 unchanged. T2's "working lens goldens must not move" is replaced by this.
- 2026-12-27 (user): the seven fisheye ghost renders and the Nikon 28-85mm before/after goldens (gate3, 8f9be8a53b) approved.
- 2026-12-28 — merged into F31 - Lens Flares as d7ff98bf4c (#862); F31 then synced with main (e1a2a10da4, clean merge).
