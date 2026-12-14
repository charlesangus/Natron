# M547 - Pyro Look And Post-Process

Make the sim renderable: `PyroBakeVolume` bakes smoke colour, scatter and fire emission into render-ready grids and binds a volume material (M347 - Volume Material Node); `PyroPostProcess` prepares the output (cull, resample, 16-bit, combine). `PyroSolver` gets the same controls on its Look tab and Output Post-Process section.

Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers. Shared design: `PLAN/DECISIONS/2026-11-22-vdb-pyro-solver.md`.

## Scope

**In:**
- `PyroBakeVolume`: General (Initialize, Assign Material, Max Vis Resolution); Smoke (Enable Smoke, Density Scale, Smoke Color, Density Range, Compute Range, Smoke Color Ramp, Shadow Color, Shadow Density, Ambient Shadow Scale); Scatter (Enable Scatter, Intensity Scale, Hot Core Scale, Color Mode, Source Range, Compute Range, Scatter Color Ramp, Temperature Scale, Temperature At 0 (K), Temperature At 1 (K), Enable Tone Mapping, Adaptation, Burn); Blur (Blur Scatter, Use Blur Steps, Number Of Blur Steps, Blur Step Falloff, Use World Space Radius Units, Filter Voxel Radius, Filter Radius, Blur Iterations, Downsample); both Masking groups (Enable Mask, Mask Center, Mask Width, Use Mask Ramp, Masking Ramp); Fire and Second Fire (Enable, Intensity Scale, Source Range, Compute Range, Fire Intensity Ramp, Color Mode, Fire Color Ramp, Temperature Scale, Temperatures At 0/1 (K), Enable Tone Mapping, Adaptation, Burn); bindings for every input and output volume; Bake Emission Volume and Bake Fire Density.
- `PyroSolver` Look tab: Max Vis Resolution, Smoke, Fire, Assign Material, Bindings, on the same bake core.
- `PyroPostProcess` and `PyroSolver`'s Output Post-Process: Add Wind To Velocity Field, Compute Min/Max Values, Combine Volumes, Use 16bit Float, Cull Volume, Resample Volumes, Voxel Size Scale, Flame Density, Vector VDBs, Cull Mask Volume, Density Volume, Flame Volume.
- Blackbody colour mode for fire and scatter.

**Out:**
- Convert To VDB: output is always VDB (see Decisions).
- Renderer-side volume bugs (M345 - VDB Rendering Fixes).

**Edge cases:**
- Assign Material with no volume material node available: the baked grids still output, with a warning.
- 16-bit float output: half grids; a renderer that reads them as float is unaffected.
- Max Vis Resolution only limits the viewer's preview grids, never the render output.

## Phase 547.1: Bake

- [x] M547.P1.T1 — Bake core and `PyroBakeVolume`
  - files: `Engine/Geo/Pyro/PyroBake.{h,cpp}`, `Engine/Nodes/Pyro/PyroBakeVolume.{h,cpp,reg.inc}`, `Tests/Native/PyroBake_Test.cpp`
  - approach: Per voxel, map density through range and ramp to smoke colour with shadow tint; scatter from a source field (temperature or flame) with a hot-core boost, blurred by the chosen steps and radius; fire intensity and colour from ramps or blackbody (Kelvin range, tone mapping with adaptation and burn); masks by centre, width and ramp; write `emission`, `Cd` and density grids. Bundled gtest is old: no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - verify: `PyroBake_Test`: blackbody at 1500 K gives a red-dominant emission and 6500 K near-white; density scale 2 doubles the density grid; a mask of width 0 at the centre zeroes scatter outside it.
  - size: L
- [x] M547.P1.T2 — Look tab and material assignment
  - files: `Engine/Nodes/Pyro/PyroSolver.{h,cpp}`, `Engine/Nodes/Pyro/PyroBakeVolume.{h,cpp}`, `Tests/Native/PyroBake_Test.cpp`
  - approach: `PyroSolver`'s Look tab calls the bake core on its output; Assign Material authors a binding to a volume material through M347 - Volume Material Node's API, with the bindings naming the grids the material reads.
  - verify: `PyroBake_Test`: a solver with Look on exports the baked `emission` grid; the bridged USD carries a material binding on the volume prim.
  - size: M

- [x] M547.P1.T3 — Bind volume materials through `usdmaterialpath`
  - files: `Engine/Nodes/Geometry/GeoUsdConvert.cpp` (`planMaterials` volume guard ~3514, the non-mesh branch ~3659, hash ~4668, input-binding comparison ~3636-3658), `Engine/Nodes/Pyro/PyroBakeVolume.{h,cpp}`, `Engine/Nodes/Pyro/PyroSolver.cpp`, `Engine/Nodes/Geometry/docs/GeoToUSD.md`, a GeoUsdConvert test suite and `Tests/Native/PyroBake_Test.cpp`
  - approach: let `planMaterials` bind volume prims from the VDB primitives' `usdmaterialpath` (`kGeoUsdMaterialPathAttr`) exactly as it does points and curves (first material wins, warn on several); `authorMaterials` is already kind-agnostic. Assign Material becomes a toggle plus a Material Path string knob (label = readable script name) shared by both pyro nodes; while on, every output VDB primitive gets the path. Empty path → warning, grids output unbound; a path that is not a Material in GeoToUSD's input scene → GeoToUSD's existing `resolveTarget` warnings. The pyro node does not create the material.
  - verify: gtests — a volume with `usdmaterialpath` gets `material:binding` and `MaterialBindingAPI`; two materials on one volume bind the first and warn; USD→geo→USD keeps a volume's binding; pyro with Assign Material on stamps every VDB primitive; empty path warns.
  - size: M

- [x] M547.P1.T4 — Max Vis Resolution as a proxy-purpose volume
  - files: `Engine/Geo/Pyro/PyroBake.{h,cpp}` (downsample step), `Engine/Nodes/Pyro/PyroBakeVolume.{h,cpp}` (shared look knobs: Max Vis Resolution wiring and tooltip), `Engine/Nodes/Pyro/PyroSolver.cpp`, `Engine/Nodes/Geometry/GeoUsdConvert.h` (`kGeoUsdPurposeAttr` ~112-119, read only), `Tests/Native/PyroBake_Test.cpp`, `Tests/Scene/GeoVDBBridge_Test.cpp`
  - approach: when Enable Max Vis Resolution is on and a volume exceeds Max Vis Resolution, also output a box-filter downsampled copy; write `usdpurpose` = `render` on the originals and `proxy` on the copies, with distinct `path` values (`.../render/<field>` and `.../proxy/<field>`). Off: originals only, no purpose attribute. GeoToUSD already maps `usdpurpose` to USD `purpose`. Tooltip: the viewer shows the proxy-purpose copy; renders use the full-resolution render-purpose volume. Max Vis knobs stay outside PyroSolver's `solveHash`. Do not change the viewer's purpose defaults (separate milestone).
  - verify: gtest — bake through GeoToUSD gives two UsdVolVolume prims with purposes render/proxy and the proxy's voxel size coarser, its longest axis at most Max Vis Resolution voxels; knob off gives one prim with no authored purpose; editing Max Vis Resolution does not re-solve.
  - size: M

- [x] M547.P1.T5 — Volume material reads the baked colour emission grid
  - files: `Engine/Nodes/Scene/USDVolumeMaterial.cpp` (Cycles attribute node ~522-558, Storm field reader ~598-623), the Storm volume shader `natronVolume.glslfx`, `Engine/Nodes/Pyro/docs/PyroBakeVolume.md`, the USDVolumeMaterial docs, `Tests/gui/m547_pyro_look.py`, the USDVolumeMaterial tests
  - approach: the bake writes `emission` as a float3 colour grid but the material reads emission as a scalar (Cycles `Fac`, Storm `HwFieldReader_float`), so fire renders grey. Add a colour emission field to USDVolumeMaterial (an Emission Color Field name; Cycles: `attribute` node `Color` into the volume shader's emission colour, times strength; Storm: a float3 field reader and shader input), keeping the scalar emission path unchanged when no colour field is named. PyroBakeVolume's Assign Material docs say to name `emission` there and set Emission Strength above 0. The GUI script sets both and keeps its red-dominant checks.
  - verify: the M547 release gate's `m547_pyro_look.py` storm and cycles "lit centre is red-dominant" checks pass; USDVolumeMaterial's existing tests and GUI checks stay green.
  - size: L

## Phase 547.2: Post-process

- [x] M547.P2.T1 — `PyroPostProcess` and Output Post-Process
  - files: `Engine/Geo/Pyro/PyroPost.{h,cpp}`, `Engine/Nodes/Pyro/PyroPostProcess.{h,cpp,reg.inc}`, `Engine/Nodes/Pyro/PyroSolver.{h,cpp}`, `Tests/Native/PyroPost_Test.cpp`
  - approach: Cull by a mask volume or below a threshold (prune), resample by voxel size scale, half-float conversion, combine named vector components into vector grids, add wind to velocity, compute and store min/max metadata, and fold flame into density by Flame Density.
  - verify: `PyroPost_Test`: culling a below-threshold region drops its leaves; voxel size scale 2 halves per-axis active voxels within tolerance; 16-bit output round-trips within half precision.
  - size: M

## Phase 547.3: Proof

- [x] M547.P3.T1 — GUI check: rendered fire and docs
  - files: `Tests/gui/m547_pyro_look.py`, `Engine/Nodes/Pyro/docs/PyroBakeVolume.md`, `Engine/Nodes/Pyro/docs/PyroPostProcess.md`
  - approach: M543's fire through `PyroBakeVolume` with Assign Material → `GeoToUSD` → `USDRender` in Storm and Cycles; docs written fresh, naming no other application.
  - verify: the script passes under Xvfb; renders sent with SendUserFile for the Feature's UAT.
  - size: M

**Verification gate:** full ctest green including `PyroBake_Test` and `PyroPost_Test`; `Tests/gui/m547_pyro_look.py` passes under Xvfb.

## Decisions

- 2026-11-22 — **Convert To VDB dropped (/cat-plan):** native volumes are always VDB, so the toggle has nothing to switch.
- 2026-12-14 — **P1.T1 landed with three items moved to P1.T2 (PM):** Max Vis Resolution (needs a viewer-vs-final-render signal in geometry renders), Assign Material's binding and its no-material warning, and handing Shadow Color/Density/Ambient Shadow Scale to the material. The blur is a hand-written dilate plus 3-axis box passes. Labels drop "(K)" to stay the readable script name; tooltips say kelvin.
- 2026-12-14 — **P1.T2 partial (PM):** the Look tab bakes after the sim cache, keyed by a `solveHash` without the look knobs, so look edits re-bake without re-solving; an Enable Look knob (default off) keeps the default output density-only. PyroBakeVolume renamed `densityRange`/`computeDensityRange`/`blur` to `smokeDensityRange`/`computeSmokeDensityRange`/`scatterBlur` to share script names with the solver. Assign Material only warns: native→USD conversion binds materials on meshes, curves and points, never volumes (follow-up task P1.T3). Max Vis Resolution is inert: no viewer-vs-final signal exists in geometry renders.
- 2026-12-14 — **Material binding route (PM, from an opus consultant):** volumes bind like meshes/points/curves, through the `usdmaterialpath` primitive attribute that GeoToUSD turns into `material:binding` (P1.T3); the material is a `USDVolumeMaterial` the user points Material Path at. Shadow Color/Density/Ambient Shadow Scale need new `USDVolumeMaterial` controls per renderer plus a Create Material action: filed as a follow-up; until then those knobs are inert and their tooltips say so.
- 2026-12-14 — **Max Vis Resolution through USD purpose (user):** the pyro nodes output a downsampled proxy-purpose copy next to the full render-purpose volume (P1.T4), so the viewer draws real authored data and renders get full resolution; the viewer purpose defaults (currently render on) change in a separate milestone, so until it lands both volumes show in the viewer unless Render purpose is turned off.
- 2026-12-14 — **P1.T3 done (code: a0d7f45203).**
- 2026-12-14 — **P1.T4 done (code: f0085ac26b):** one proxy prim per purpose holding all fields (`<path>/render`, `<path>/proxy`), not one prim per field, so a material binding covers every field; one integer downsample factor for all grids keeps fields aligned. `usdpurpose`/`path` names are duplicated in `PyroBake.h` because Engine/Geo cannot include GeoUsdConvert.h.
- 2026-12-14 — **P2.T1 done (code: a35ba6fb3f):** solver output order is export + Look bake, then post-process, then the Max Vis proxy, then the material stamp (post before bake would miss the baked grids; the proxy needs unresampled grids). 16-bit is the save-as-half flag plus half-rounded values; grids stay float in memory. Cull with a mask keeps mask-active voxels at or above the threshold, without one drops voxels below it; Combine takes the max; Post-Process is its own page on PyroSolver.
- 2026-12-14 — **Review round 1 (Codex, PR #657):** 6 findings fixed in 57bc32fcbe. Blur cost bounded by design (running-sum box passes, steps over 8 voxels run on a ceil(r/8)-downsampled copy, one dilation per step), no size cap; Downsample stays the user lever. Proxy downsample is tile-aware. `solveHash` uses each sim knob's content hash (expressions included) instead of falling back to the render hash. Fire density with Smoke off raises the input density. No test yet for the expression `solveHash` case.
- 2026-12-14 — **Fire colour reaches the render through a colour emission field on USDVolumeMaterial (PM):** gate 49221137005 rendered the lit fire grey: the bake's float3 `emission` grid was read as a scalar and Emission Strength defaulted to 0. P1.T2 requires the binding to name the grids the material reads, so the material gains a colour emission field (P1.T5) instead of colouring fire from the material's own ramp, which would bypass the Look. Same gate: the Max Vis proxy is now checked against the built level-set grids (narrow-band rebuild added a voxel), culling uses `pruneInactive` so kept leaves are not merged into tiles, and the empty-path warning is posted together with the notes (063fced29e).

- 2026-12-14 — **Max Vis proxy fit (review round 2, b69528434b, PM):** the factor comes from grid bounds (exact for fog and vector grids, built once); level sets are predicted from surface size plus their fixed-width narrow band, rebuilt to check, with at most 4 tries. A level set whose band alone cannot fit the limit gets no proxy rather than a narrowed band, since a narrower band changes the values the viewer shows (viewer shows data exactly); if no proxy fits, nothing is authored and the render volume shows as before.
