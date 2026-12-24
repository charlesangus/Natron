# M893 - Volume Look In USDVolumeMaterial

Size L. Deps: M884.

Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers. Shared design: `PLAN/DECISIONS/2026-12-18-f35-uat-round-1-redesign.md` (supersedes parts of `2026-11-22-vdb-pyro-solver.md`); design calls and full breakdown: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md`.

Moves PyroBakeVolume's look into `USDVolumeMaterial`, with blackbody in each renderer's shader. It also fixes the viewer default shading, then deletes PyroBakeVolume. It depends on M884 because the solver's Look page used `PyroBake` until then.

## Scope
**In:**
- **Viewer fix** in `Engine/Nodes/Scene/StormVolumeDefaultMaterial.cpp:555-571`:
  - Emission names become `emission`, `flame`, `flames`, `fire`; `temperature` and `heat` never glow by default.
  - The density fallback never picks `flame` (`:526-549`).
- **USDVolumeMaterial gains:**
  - Emission Mode: Grid / Ramp / Blackbody.
  - Blackbody: Temperature Field, Kelvin range (Min/Max), Intensity, and Normalize.
  - A second emission (Field, colour or ramp, Strength).
  - A scatter emission grid binding.
- Authored per renderer:
  - Cycles: the `blackbody` node (`Engine/Nodes/Scene/docs/shaders/cycles/cycles_blackbody.md`).
  - Storm: a Planck function ported into the volume glslfx.
  - MoonRay: `OpenVdbMap` → a ramp tabulating Planck → `BaseVolume.emission_color`, if the spike passes (Q1).
- Deleting `PyroBakeVolume.*`, `Engine/Geo/Pyro/PyroBake.*`, `PyroBake_Test` and `Tests/gui/m547_pyro_look.py`.

**Out:**
- Proxy split / Max Vis Resolution: dropped; VDBResample covers it.
- Generating the scatter grid (M895 toolsets use VolumeBlur).

**Edge cases:**
- Blackbody with no temperature grid bound: no emission and a node warning.
- A MoonRay render with a Blackbody material when the spike fails: per the Q1 answer.
- A temperature grid normalized 0–1 (as the solver writes it): the Kelvin range maps 0 → Min and 1 → Max.

**Assumptions:**
- MoonRay's `OpenVdbMap` can read a grid of the bound volume, including volumes served from memory (m802), and `BaseVolume.emission_color` accepts a map binding. The manifest lists both nodes (`Engine/Nodes/Scene/Shaders/manifest/moonray.json`); M893.P1.T1 proves it.

## Phase 893.1: Spike and viewer
- [x] M893.P1.T1 — MoonRay blackbody route spike
  - files: `.local/tmp/f35/moonray-blackbody-spike.md` (report only), scratch USD under `build/`
  - approach: Author by hand a MoonRay volume material that drives emission_color from OpenVdbMap(temperature) through a RampMap, on a file VDB and on a served volume. Render one frame each.
  - verify: the report shows both renders, plus a yes/no for file and served volumes. On "no", the PM raises Q1's fallback with the user before M893.P2.T2.
  - size: M
- [x] M893.P1.T2 — Viewer default emission
  - files: `Engine/Nodes/Scene/StormVolumeDefaultMaterial.cpp`, `Tests/Native/StormVolumeDefaultMaterial_Test.cpp`
  - approach:
    - Edit the name list and the density fallback.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: a density+temperature volume has no emission; a volume with `flame` emits from `flame`; a flame-only volume does not use `flame` as density.
  - size: M

## Phase 893.2: Material
- [x] M893.P2.T1 — Blackbody in Cycles and Storm
  - files: `Engine/Nodes/Scene/USDVolumeMaterial.{h,cpp}`, the Storm volume glslfx, `Tests/Native/USDVolumeMaterial_Test.cpp`
  - approach:
    - Add Emission Mode and the Blackbody knobs (labels are the readable script names). Port the Planck colour from `PyroBake.h` (`kPyroBakeReferenceKelvin`) into the glslfx, and author the Cycles `blackbody` → emission colour graph.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - The authored USD has the expected shader graph per mode and renderer.
    - A Storm render of a temperature ramp increases monotonically in luminance and shifts red → white.
  - size: L
- [x] M893.P2.T2 — Blackbody in MoonRay
  - files: `USDVolumeMaterial.cpp` (MoonRay authoring), `Tests/Native/USDVolumeMaterial_Test.cpp`
  - approach:
    - Author the spike's route, with the Planck ramp tabulated at the Kelvin range. On Q1's fallback, implement the chosen option instead.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: the authored MoonRay graph matches the expectation; a MoonRay render of the ramp fixture is monotonic (GPU host or CI leg that has MoonRay).
  - size: M
- [x] M893.P2.T3 — Second emission, scatter emission and bake deletion
  - files: `USDVolumeMaterial.cpp`, `Engine/Nodes/Pyro/PyroBakeVolume.*` (delete), `Engine/Geo/Pyro/PyroBake.*` (delete), `Tests/Native/PyroBake_Test.cpp` (delete), `Tests/gui/m547_pyro_look.py` (delete), `Tests/gui/m893_volume_look.py` (new), CMake
  - approach: Add a second emission and a scatter emission as extra grid bindings with colour and strength, then delete the bake.
  - verify: under Xvfb, the GUI script renders fire with blackbody and scatter in Storm. Renders go to the user. The build has no PyroBake references.
  - size: M

- [x] M893.P2.T4 — MoonRay ones grid for Blackbody emission
  - files: `GeoUsdConvert` served-volume writer, `MoonRayVolumeFields` filter, `Geo` VDB file helpers (`geoEnsureVDBFile`), USD export path, `Tests/Scene/MoonRayVdbMapRender_Test.cpp`, `Tests/Scene/USDVolumeMaterial_Test.cpp`
  - approach: served volumes gain an unbound constant-tile vec3 ones grid; the MoonRay field filter binds it as `field:emission` for Blackbody materials, and for volumes read from .vdb files writes a combined file (grids + ones) per volume and frame and rebinds every field to it; exports strip the helper grid; Storm never sees it as an emission field.
  - verify: the render tests drop the fixture's hand-written ones grid and still glow, for a served volume and a file-read volume; an exported volume has no helper grid; the Storm default material ignores it.
  - size: L

**Verification gate:** full ctest green including `StormVolumeDefaultMaterial_Test` and `USDVolumeMaterial_Test`; `Tests/gui/m893_volume_look.py` passes under Xvfb; renders approved; spike report attached to the PR.

## Decisions
- Review round 1 (review 6487003536: 3 medium, 13 low): 14 fixed in 529f2fa55e (incl. all renderers clamp Blackbody temperature to Kelvin Min/Max), 1 declined (exports keep the helper grid when not copying live textures), 1 deferred to M1014 - Blackbody Colour In The Working Space. Gate 7 running (tests + GUI m893, m886).
- Gate 5 ctest 1577/1577, GUI m886 133/133, m881 21/21; m893_volume_look fixed in 5b2ceab749 (script mis-measured; material fine), 51/51 on --from-run 51435150525. P2.T3 checked off (P1.T1 spike covered by the MoonRay render tests). Renders sent to the user. Draft PR #777, review round 1 (Claude opus; Codex exhausted).
- Gate 4 cancelled for the feature merge after M892 - Volume Activate, Vector And Precision Ops landed (1d4487b9fa: PyroPostProcess deletion wins, lists unioned). m886_pyro_fire.py now reads each grid's max from the VDBWrite'd file with a pure-Python OpenVDB reader (78262f9ea0), since no node reports a volume's value range. Gate 5 running with GUI m893, m886, m881, node_icons.
- P2.T3 in a96cab09b3 (second + scatter emission in all three renderers, PyroBake deleted, m893_volume_look.py). MoonRay Ramp always uses the map-node chain; Grid mode stays on the cheap vec3-emission path (PM call: avoids combined-file writes on every default MoonRay volume). Gate 4 running with GUI m893, m886, m881, node_icons.
- m886_pyro_fire.py now measures field maxima via PyroPostProcess Compute Min/Max + VDBWrite + parsing `pyroMax` metadata. M892 - Volume Activate, Vector And Precision Ops deletes PyroPostProcess, so after merging feature this measurement needs another route (no range-reporting node remains).
- Gate 2 (run 51367937989, 0ec8d30188) compiled; 9 own failures fixed in fe54b8c365 (MoonRay density fallback keeps flames; served-file readers skip the ones grid; test expectations for sorted grid names, render brightness). Gate 3 (run 51389585059, fe54b8c365) green: 1578 tests incl. MoonRay Blackbody renders (retry-only USDRenderNodeTest); P2.T2 and P2.T4 checked off.
- 2026-12-18 (user): if the MoonRay OpenVdbMap → Planck ramp → emission_color spike fails, write a custom MoonRay volume shader for exact blackbody colour inside this milestone (an L task, new build artefact), rather than a flat colour or a MoonRay-only baked grid.
- 2026-12-18 (user suggestion, adopted): the MoonRay (and Cycles) fire look is an editable USDMaterialBuilder network, not a compiled shader: `OpenVdbMap` (bake .vdb) → `RgbToFloatMap` → `RampMap` (blackbody ramp, as `kFireRamp`) → `BaseVolume.emission_color`; Cycles uses its `cycles_volume` terminal with the same ramp; Storm stays on `natronVolume.glslfx` (the builder has no Storm target). The spike proves the network renders coloured fire from the bake's per-frame .vdb. A compiled MoonRay shader is written only if the map cannot read that grid. A single MaterialX network was assessed and rejected: no `blackbody` mapping in either backend, and MoonRay/Storm per-voxel reads hit the same grid-read limit. Analysis by consultant, 2026-12-18.
- 2026-12-18 (user): the MoonRay route now builds on M897 - MoonRay In-Memory VDB Maps. M893.P1.T1's spike narrows to the blackbody ramp network; the bake-grid read is M897's spike. M893.P2.T2 depends on M897. The compiled-shader fallback is dropped.
- 2026-12-19 — Open issue from the M897 spike: MoonRay emits only through a vec3 grid bound as `field:emission` (emission = grid × emission_color). The MoonRay fire network needs such a grid (e.g. a constant-tile grid of ones, negligible memory, or a bound flame grid); settle at M893 start with the user (they ruled out a baked emission-colour grid, not a binding grid).
- 2026-12-19 — The M882 knob map (`.local/tmp/f35/knob-map.md`, open items listed in M882's Decisions) assigns knobs to this milestone; read it at start.
- 2026-12-23 (user): MoonRay's `field:emission` binding is a served constant-tile vec3 grid of ones over the volume's bounds (M897's in-memory path); `emission_color` carries the whole blackbody ramp, so MoonRay matches Cycles and Storm.
- 2026-12-23 (user): the old smoke Color Mode, Smoke Density Range, Compute Smoke Density Range and Smoke Color Ramp are dropped; smoke keeps one constant colour and density scale.
- 2026-12-23 (user): the old blackbody Tone Mapping, Adaptation and Burn are dropped; the blackbody set is Temperature Field, Kelvin Min/Max, Intensity and Normalize.
- 2026-12-23: P1.T2 746972aa1f on milestone/m893-volume-look-in-usdvolumematerial (tests extend Tests/Scene/StormVolumeDefaultMaterial_Test.cpp). P1.T1's MoonRay ramp spike is folded into P2.T2's MoonRay render test on the CI leg: no Docker or MoonRay on this host, and M897 already proved the served-grid read.
- 2026-12-23: P2.T1 8a57ea9a8e. Use Emission Ramp became Emission Mode (Grid / Ramp / Blackbody). Cycles: cycles_blackbody gives colour only, so brightness is a fitted Planck-luminance math chain (within 3% for 500–12000 K) × Intensity; Cycles' colour clamps outside 800–12000 K, where Storm keeps following the spectrum. Storm computes Planck relative to 2000 K. Emission Color Field is ignored in Blackbody mode. Gate 1 running (first compile).
- 2026-12-23: P2.T2 network part 215c7af896: Blackbody authors OpenVdbMap(Temperature Field) → RgbToFloatMap → RampMap (20 Planck stops, MoonRay's maximum) → emission_color, emission_intensity = Intensity. The ones grid cannot be served on its own: hdMoonray requires all fields from one .vdb file.
- 2026-12-23 (user): served volumes carry an extra unbound constant-tile ones grid in their served file; volumes read from .vdb files get a combined file (their grids + ones) written per volume and frame by the MoonRay field filter (`MoonRayVolumeFields`), only for MoonRay Blackbody renders; exports strip the helper grid. Patching hdMoonray/MoonRay to take emission from a second file is follow-up row M1013 - MoonRay Emission From A Second VDB File.
- 2026-12-23: P2.T4 0ec8d30188. The ones grid `__natronMoonRayOnes` takes the union of the source grids' active topology (inactive 0 outside, so nothing glows outside the density), pruned to tiles. Export copies and strips it only when Export Live Textures is on; otherwise the layer references the cache file directly. Gate 1 (51358284327) cancelled as stale; gate 2 running at 0ec8d30188 (first compile of P2.T1, P2.T2 and P2.T4).
- Gate 7 (run 51442672926): GUI m893 52/52, m886 133/133; the one real ctest failure was a test bug (the combined-file check ran after render()'s cache clear). Test fixed in 7d30e9f4df; gate 8 (run 51459907164) green: 1577/1577. Review replies posted; PR #777 ready, PR CI 51469858813 running. Merge waits on the user's approval of the four renders.
- Renders (dark, fire, scatter, viewer) approved (user, 2026-12-23). Merged feature after M890 as 079ef3430b; gate 9 and PR CI 51475635536 running.
