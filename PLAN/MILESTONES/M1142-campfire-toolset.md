# M1142 - Campfire Toolset

Member of F70 - High-Res Pyro Looks: branches off and merges into `feature/f70-high-res-pyro-looks` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers.

A high-res toolset whose fire looks like a campfire: separate licking tongues of flame that pinch off and vanish, bright yellow at the base and orange at the tips, with a little thin smoke and drifting embers.

**Shared rules for the four looks (user, 2026-12-27):**
- Tuned and accepted in MoonRay. Cycles and Storm must show the same effect with no obvious fault, but need not match.
- As fine as fits a 12 GB GPU, and still solvable on the CPU. The tooltip and the network's note state voxel count, memory and cache size.
- Simple procedural props and particle embers or sparks are welcome; no shipped models.
- When today's Pyro controls cannot reach the look, stop, write up the gap with pictures, and ask for a new milestone in this Feature. This look then waits for it. No solver change is made here.
- The toolset creates no light, camera or render node. Pictures are made on M1139 - Lookdev Stage Toolset's stage.

## Scope
**In:**
- A fire about 1 m wide with flames 1 to 1.5 m high, over 120 frames, burning steadily from frame 1 through a pre-roll.
- Procedural logs and a ring of stones as props and colliders, with glowing charred log ends.
- Glowing ember particles carried upwards.

**Out:**
- Fire that spreads or burns the logs away. No milestone owns this.

**Edge cases:**
- Flames lap around the logs instead of passing through them.
- The fire is a light source: it lights the stones and floor in MoonRay and Cycles.

**Assumptions:**
- The solve fits in 12 GB at the detail the look needs. The first tuning run measures it; if it does not fit, report the trade-off before going coarser.

## Phase 1142.1: Build and tune
- [ ] M1142.P1.T1 — Reference board and targets
  - files: `.local/tmp/pyro-looks/campfire-toolset/` (not committed), this file
  - approach: collect real photographs or footage frames of the effect. Write five to eight checkable targets under `## Decisions` (shape at given frames, edge detail, density, colour, speed in metres per second). Read the matching pages in `.local/docs/houdini/pyro/` for the approach, and name no other application in anything committed.
  - verify: each target can be answered yes or no from a contact sheet.
  - size: M
- [ ] M1142.P1.T2 — Build the network
  - files: `Gui/Resources/PyPlugs/PyroCampfire.py` (new), `Gui/Resources/PyPlugs/PyroCampfire.svg` (new), `Gui/Resources/PyPlugs/pyroHighRes.py`, `Gui/GuiResources.qrc`
  - approach: noisy patches on the logs as flame and temperature sources with short pulses; PyroSolver with Create Flame Field and Emit Density From Flame at a low scale; logs and stones into Collision; PyroBuoyancy, PyroDissipate (fast on temperature), PyroTurbulence, PyroDisturb, PyroShred and light PyroSharpen; embers as a ParticleEmit layer with a fading emissive colour.
  - verify: the toolset builds as one undo step, and a coarse solve (4x the voxel size) runs without a node error.
  - size: L
- [ ] M1142.P1.T3 — Tune the simulation
  - files: `Gui/Resources/PyPlugs/pyroHighRes.py`
  - approach: Short flame lifespan and strong cooling give the distinct tips; shred and disturbance the torn edges; pulsed sources the licking. Most campfires fail by looking like one smooth cone, so the gaps between tongues are a target of their own. Sweep at coarse size with M1140 - High-Res Pyro Toolset Base's rig, then confirm at full detail, since fine voxels change the motion. Judge against T1's targets and keep every sheet.
  - verify: the motion and shape targets pass on a full-detail sheet, and the solve's peak GPU memory is under 12 GB.
  - size: L
- [ ] M1142.P1.T4 — Tune the material
  - files: `Gui/Resources/PyPlugs/pyroHighRes.py`
  - approach: blackbody emission from temperature plus the flame field, with thin smoke of low density. Hold the brightest core below flat white at the stage's default exposure. Tune in MoonRay on the Lookdev Stage under all three HDRIs with key and rim on, then check Cycles and Storm on the same cache.
  - verify: the look targets pass in MoonRay, and the Cycles and Storm frames show no banding, blocks, clipping to flat white or missing emission.
  - size: L

## Phase 1142.2: Finish
- [ ] M1142.P2.T1 — Toolset check and docs
  - files: `Tests/gui/m1142_campfire_toolset.py` (new), the Pyro toolset documentation page, `Gui/Resources/PyPlugs/PyroCampfire.py` (description)
  - approach: build the toolset, check its nodes and links, solve a few frames at a coarse voxel size on the CPU, and check one physical fact (the flame's height stays within its range once steady). Undo removes everything. State frame range, voxels, memory and cache size as measured in T3.
  - verify: the script passes in CI within the usual time limit.
  - size: M
- [ ] M1142.P2.T2 — Look approval
  - files: this file
  - approach: have an agent that did no tuning mark the final sheet against T1's targets beside the references. Then send the user the sheet, a short MoonRay clip and the target list. Fold feedback in until it passes.
  - verify: the independent marking passes every target; the pictures are with the user for the Feature's UAT.
  - size: M

**Verification gate:** full ctest green; the new GUI script passes; every target passes on full-detail MoonRay frames; Cycles and Storm frames are free of obvious faults; peak GPU memory is under 12 GB.
