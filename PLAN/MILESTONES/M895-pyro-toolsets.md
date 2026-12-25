# M895 - Pyro Toolsets

Size L. Deps: M881, M885, M886, M887, M889, M893.

Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers. Shared design: `PLAN/DECISIONS/2026-12-18-f35-uat-round-1-redesign.md` (supersedes parts of `2026-11-22-vdb-pyro-solver.md`); design calls and full breakdown: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md`.

Adds toolbar toolsets in the Pyro group that build networks (PyPlug toolsets: `Engine/Plugin.h:334`, `Gui/Resources/PyPlugs/SplitAndJoin.py`). Each builds source → solver (with its microsolver chain) → GeoFileCache → GeoToUSD → USDVolumeMaterial. None creates a light, camera or render stage.

## Scope
**In:**
- **Smoke:** a GeoPrimitive sphere → PyroSource (density + temperature) → PyroSolver. Forces: PyroBuoyancy → PyroDissipate (density 0.1, temperature 0.5) → PyroDisturb (light). Material: density only, no emission. It rises.
- **Fire:**
  - Source: flame + temperature.
  - Combustion: Emit Density From Flame on (Max, scale 0.5).
  - Forces: Buoyancy → Dissipate (temperature 0.3–0.6) → Turbulence.
  - Material: Blackbody from temperature, with a second emission from flame.
- **Explosion:**
  - Source Activation keyed on for 2–3 frames.
  - Flame Expansion Rate about 5–10.
  - Source temperature about 2–3, with a short Flame Lifespan.
  - Density Add, scale > 1.
  - Forces: Buoyancy → Dissipate (cooling about 0.5) → Disturb → Shred → Sharpen (density, vel).
  - Material: Blackbody, plus scatter from a VolumeBlur of the emission.
- **Colour Smoke:** Smoke plus a Cd source and Diffuse (Cd).
- **Collision:** VDBFromPolygons into the selected PyroSolver's Collision input.
- **Cache:** inserts GeoFileCache after the selected PyroSolver.
- Each toolset has an icon. Values are starting points (diagnosis §1–§3).

**Out:**
- Tuning beyond plausibility, which happens in UAT.
- Lights, cameras and render stages.

**Edge cases:**
- A node is selected: Smoke/Fire/Explosion/Colour Smoke use it as the emitter geometry.
- Run twice: names are unique.
- One undo removes the whole network.
- Collision or Cache with no PyroSolver selected: a message and nothing created.

## Phase 895.1: Toolsets
- [ ] M895.P1.T1 — Smoke, Fire and Colour Smoke
  - files: `Gui/Resources/PyPlugs/PyroSmoke.py`, `PyroFire.py`, `PyroColorSmoke.py` (new), icons, resource registration, `Tests/gui/m895_pyro_toolsets.py` (new)
  - approach: Python toolsets using the node API with `getGrouping()` "Pyro". Connect microsolvers through input 2. The undo group wraps the build.
  - verify: under Xvfb, each builds the expected node types and links. Smoke's density centroid rises by frame 24. Fire has non-zero density and its Storm render emits only where flame or hot.
  - size: M
- [ ] M895.P1.T2 — Explosion, Collision and Cache
  - files: `Gui/Resources/PyPlugs/PyroExplosion.py`, `PyroCollision.py`, `PyroCache.py` (new), icons, `Tests/gui/m895_pyro_toolsets.py`
  - approach: Values from diagnosis §2; Collision and Cache act on the selected solver.
  - verify: in the same script:
    - Explosion's bounds grow faster than Fire's over frames 1–12.
    - Explosion's density is above Fire's at frame 24.
    - Temperature has cooled after the burst.
    - One undo clears each network.
  - size: M

**Verification gate:** `Tests/gui/m895_pyro_toolsets.py` passes under Xvfb; screenshots of each toolset at frame 24 approved by the user.

## Decisions
- bc9371d9f9 (not yet compiled): P1.T1 and P1.T2. One shared builder `Gui/Resources/PyPlugs/pyroToolsets.py`; toolset files PyroSmoke/PyroFire/PyroColorSmoke/PyroExplosion/PyroCollision/PyroCache with 128 px icons.
- Engine/AppInstance.cpp `createNodeFromPythonModule` turned undo off for every Python-built network; now only container scripts, so a toolset undoes as one step.
- Chains gain nodes the spec omits: VolumeRasterizeAttributes between PyroSource and the solver, USDAssignMaterial to bind the material, and for Explosion a VolumeWrangle + VolumeBlur making the `scatter` field.
- Cooling comes from PyroDissipate on temperature (the solver has no cooling knob). Colour Smoke's material is density only (USDVolumeMaterial has no albedo-from-field); Cd is sourced and exported. Menu label "Color Smoke" (US spelling, matching Natron).
- Gate 1 running (tests + m895, m881, node_icons_present).
- 2026-12-25: gate 2 (51719877308) 339/342. Fixes in a81879b549: AppInstance records undo while a toolset runs (counter `_runningToolsets`; the PyPlug/tree-building flags had made getRecordingUndoRecorder refuse), so a build is one step named by the toolset's newUndoStep; Explosion densityEmissionScale 2→6 (burst emits only frames 1–3); test renders with renderBlocking and fails on an open modal before screenshots. Merged feature (M923) as 5b8f2f4201 for gate 3.
- 2026-12-25: No screenshot sign-off for the toolsets; the user checks the networks in UAT (user, 2026-12-25). Review r1 fixes in 1e36c03862; deferred findings: Cache in groups → M1068 - Pyro Cache Toolset Inside Groups; Storm lit-share bound left as is.
- 2026-12-25: combined gate gate/f35-batch-1 green for M895 (ctest 1767/1767, m895 GUI only failing check was M1068's); PR #826 PR CI green; merged into feature/f35-pyro as 8df61854af. Toolset networks are checked in F35 UAT (user).
