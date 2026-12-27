# M1144 - Coloured Dust Burst Toolset

Member of F70 - High-Res Pyro Looks: branches off and merges into `feature/f70-high-res-pyro-looks` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers.

A high-res toolset whose coloured smoke looks like a puff of coloured powder thrown into the air: a sudden burst of saturated dust with fine, fingered edges that slows quickly, hangs and slowly settles.

**Shared rules for the four looks (user, 2026-12-27):**
- Tuned and accepted in MoonRay. Cycles and Storm must show the same effect with no obvious fault, but need not match.
- As fine as fits a 12 GB GPU, and still solvable on the CPU. The tooltip and the network's note state voxel count, memory and cache size.
- Simple procedural props and particle embers or sparks are welcome; no shipped models.
- When today's Pyro controls cannot reach the look, stop, write up the gap with pictures, and ask for a new milestone in this Feature. This look then waits for it. No solver change is made here.
- The toolset creates no light, camera or render node. Pictures are made on M1139 - Lookdev Stage Toolset's stage.

## Scope
**In:**
- A burst about 3 m across over 96 frames, from two or three colours that meet and partly mix.
- Colour set by one row of colour controls on the source.
- A fine grain of particles at the edges.

**Out:**
- Coloured smoke grenades and continuous coloured plumes; the getting-started Color Smoke covers the latter.

**Edge cases:**
- Colours stay saturated where they meet and do not turn grey or brown.
- Colour fills the whole cloud, with no black or uncoloured rim where density is thin.

**Assumptions:**
- The solve fits in 12 GB at the detail the look needs. The first tuning run measures it; if it does not fit, report the trade-off before going coarser.

## Phase 1144.1: Build and tune
- [ ] M1144.P1.T1 — Reference board and targets
  - files: `.local/tmp/pyro-looks/coloured-dust-burst-toolset/` (not committed), this file
  - approach: collect real photographs or footage frames of the effect. Write five to eight checkable targets under `## Decisions` (shape at given frames, edge detail, density, colour, speed in metres per second). Read the matching pages in `.local/docs/houdini/pyro/` for the approach, and name no other application in anything committed.
  - verify: each target can be answered yes or no from a contact sheet.
  - size: M
- [ ] M1144.P1.T2 — Build the network
  - files: `Gui/Resources/PyPlugs/PyroDustBurst.py` (new), `Gui/Resources/PyPlugs/PyroDustBurst.svg` (new), `Gui/Resources/PyPlugs/pyroHighRes.py`, `Gui/GuiResources.qrc`
  - approach: two or three offset clumps with density, `Cd` and a strong outward start velocity, keyed on for one to three frames; no buoyant heat; PyroSolver advecting and exporting `Cd`; heavy early drag, PyroDisturb and PyroTurbulence for the fingers, a slight downward pull for settling, very light PyroDiffuse on `Cd`; a particle layer advected or thrown with the burst.
  - verify: the toolset builds as one undo step, and a coarse solve (4x the voxel size) runs without a node error.
  - size: L
- [ ] M1144.P1.T3 — Tune the simulation
  - files: `Gui/Resources/PyPlugs/pyroHighRes.py`
  - approach: The burst must stop within about half a second and then hang, because dust has mass and no lift. Start velocity noise gives the fingers. Sweep at coarse size with M1140 - High-Res Pyro Toolset Base's rig, then confirm at full detail, since fine voxels change the motion. Judge against T1's targets and keep every sheet.
  - verify: the motion and shape targets pass on a full-detail sheet, and the solve's peak GPU memory is under 12 GB.
  - size: L
- [ ] M1144.P1.T4 — Tune the material
  - files: `Gui/Resources/PyPlugs/pyroHighRes.py`
  - approach: density as thick matte powder coloured by `Cd`: high scattering, almost no absorption. Set the material's Color Field (M1148 - Volume Scatter Colour Field) to `Cd`. Tune in MoonRay on the Lookdev Stage under all three HDRIs with key and rim on, then check Cycles and Storm on the same cache.
  - verify: the look targets pass in MoonRay, and the Cycles and Storm frames show no banding, blocks, clipping to flat white or missing emission.
  - size: L

## Phase 1144.2: Finish
- [ ] M1144.P2.T1 — Toolset check and docs
  - files: `Tests/gui/m1144_coloured_dust_burst_toolset.py` (new), the Pyro toolset documentation page, `Gui/Resources/PyPlugs/PyroDustBurst.py` (description)
  - approach: build the toolset, check its nodes and links, solve a few frames at a coarse voxel size on the CPU, and check one physical fact (the cloud reaches most of its final width in the first 15 frames and gains little height after that). Undo removes everything. State frame range, voxels, memory and cache size as measured in T3.
  - verify: the script passes in CI within the usual time limit.
  - size: M
- [ ] M1144.P2.T2 — Look approval
  - files: this file
  - approach: have an agent that did no tuning mark the final sheet against T1's targets beside the references. Then send the user the sheet, a short MoonRay clip and the target list. Fold feedback in until it passes.
  - verify: the independent marking passes every target; the pictures are with the user for the Feature's UAT.
  - size: M

**Verification gate:** full ctest green; the new GUI script passes; every target passes on full-detail MoonRay frames; Cycles and Storm frames are free of obvious faults; peak GPU memory is under 12 GB.
