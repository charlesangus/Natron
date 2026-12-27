# M1141 - Chimney Smoke Toolset

Member of F70 - High-Res Pyro Looks: branches off and merges into `feature/f70-high-res-pyro-looks` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers.

A high-res toolset whose smoke looks like it is coming from a chimney: a steady column that leaves a narrow flue, rolls into small tight curls, then bends and breaks up in a light breeze.

**Shared rules for the four looks (user, 2026-12-27):**
- Tuned and accepted in MoonRay. Cycles and Storm must show the same effect with no obvious fault, but need not match.
- As fine as fits a 12 GB GPU, and still solvable on the CPU. The tooltip and the network's note state voxel count, memory and cache size.
- Simple procedural props and particle embers or sparks are welcome; no shipped models.
- When today's Pyro controls cannot reach the look, stop, write up the gap with pictures, and ask for a new milestone in this Feature. This look then waits for it. No solver change is made here.
- The toolset creates no light, camera or render node. Pictures are made on M1139 - Lookdev Stage Toolset's stage.

## Scope
**In:**
- A 0.5 m flue and a plume about 10 m tall, over 240 frames, with a pre-roll so frame 1 already has a full plume.
- A simple procedural brick chimney stack as the prop and collider.

**Out:**
- Factory-scale plumes and cooling towers. No milestone owns these.

**Edge cases:**
- The plume leaves the simulated area at the top by fading out, never by a visible flat cut.
- Sourcing varies over time, so the column pulses gently and never looks like a repeating pattern.

**Assumptions:**
- The solve fits in 12 GB at the detail the look needs. The first tuning run measures it; if it does not fit, report the trade-off before going coarser.

## Phase 1141.1: Build and tune
- [ ] M1141.P1.T1 — Reference board and targets
  - files: `.local/tmp/pyro-looks/chimney-smoke-toolset/` (not committed), this file
  - approach: collect real photographs or footage frames of the effect. Write five to eight checkable targets under `## Decisions` (shape at given frames, edge detail, density, colour, speed in metres per second). Read the matching pages in `.local/docs/houdini/pyro/` for the approach, and name no other application in anything committed.
  - verify: each target can be answered yes or no from a contact sheet.
  - size: M
- [ ] M1141.P1.T2 — Build the network
  - files: `Gui/Resources/PyPlugs/PyroChimneySmoke.py` (new), `Gui/Resources/PyPlugs/PyroChimneySmoke.svg` (new), `Gui/Resources/PyPlugs/pyroHighRes.py`, `Gui/GuiResources.qrc`
  - approach: flue disk with noisy density and temperature → PyroSource → VolumeRasterizeAttributes → PyroSolver, started before frame 1; chimney geometry into the Collision input; forces PyroBuoyancy, PyroWind (light, growing with height through its Bound Control), PyroTurbulence, PyroDisturb, PyroDissipate.
  - verify: the toolset builds as one undo step, and a coarse solve (4x the voxel size) runs without a node error.
  - size: L
- [ ] M1141.P1.T3 — Tune the simulation
  - files: `Gui/Resources/PyPlugs/pyroHighRes.py`
  - approach: The exit speed and buoyancy give the straight lower column; turbulence and small-scale disturbance the curls; wind the lean; dissipation the soft thinning tail. Sweep at coarse size with M1140 - High-Res Pyro Toolset Base's rig, then confirm at full detail, since fine voxels change the motion. Judge against T1's targets and keep every sheet.
  - verify: the motion and shape targets pass on a full-detail sheet, and the solve's peak GPU memory is under 12 GB.
  - size: L
- [ ] M1141.P1.T4 — Tune the material
  - files: `Gui/Resources/PyPlugs/pyroHighRes.py`
  - approach: density only, no emission: a light grey-white smoke, bright at the edges against the rim light and darker in its core. Forward-scattering anisotropy matters more than density here. Tune in MoonRay on the Lookdev Stage under all three HDRIs with key and rim on, then check Cycles and Storm on the same cache.
  - verify: the look targets pass in MoonRay, and the Cycles and Storm frames show no banding, blocks, clipping to flat white or missing emission.
  - size: L

## Phase 1141.2: Finish
- [ ] M1141.P2.T1 — Toolset check and docs
  - files: `Tests/gui/m1141_chimney_smoke_toolset.py` (new), the Pyro toolset documentation page, `Gui/Resources/PyPlugs/PyroChimneySmoke.py` (description)
  - approach: build the toolset, check its nodes and links, solve a few frames at a coarse voxel size on the CPU, and check one physical fact (the density centroid rises over time and drifts downwind). Undo removes everything. State frame range, voxels, memory and cache size as measured in T3.
  - verify: the script passes in CI within the usual time limit.
  - size: M
- [ ] M1141.P2.T2 — Look approval
  - files: this file
  - approach: have an agent that did no tuning mark the final sheet against T1's targets beside the references. Then send the user the sheet, a short MoonRay clip and the target list. Fold feedback in until it passes.
  - verify: the independent marking passes every target; the pictures are with the user for the Feature's UAT.
  - size: M

**Verification gate:** full ctest green; the new GUI script passes; every target passes on full-detail MoonRay frames; Cycles and Storm frames are free of obvious faults; peak GPU memory is under 12 GB.
