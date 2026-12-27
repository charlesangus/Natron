# M1143 - Gasoline Explosion Toolset

Member of F70 - High-Res Pyro Looks: branches off and merges into `feature/f70-high-res-pyro-looks` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers.

A high-res toolset whose explosion looks like a film gasoline explosion: a fast bright burst that rolls up into an orange fireball, folding in on itself as black, sooty smoke swallows the flame and rises into a mushroom.

**Shared rules for the four looks (user, 2026-12-27):**
- Tuned and accepted in MoonRay. Cycles and Storm must show the same effect with no obvious fault, but need not match.
- As fine as fits a 12 GB GPU, and still solvable on the CPU. The tooltip and the network's note state voxel count, memory and cache size.
- Simple procedural props and particle embers or sparks are welcome; no shipped models.
- When today's Pyro controls cannot reach the look, stop, write up the gap with pictures, and ask for a new milestone in this Feature. This look then waits for it. No solver change is made here.
- The toolset creates no light, camera or render node. Pictures are made on M1139 - Lookdev Stage Toolset's stage.

## Scope
**In:**
- A fireball about 15 m across at its widest, on the ground, over 120 frames.
- A ground plane, sparks and a few small debris trails as particles.
- Dark smoke that hides and reveals the fire inside it.

**Out:**
- Destroyed objects, shock waves and ground dust rings. No milestone owns these.

**Edge cases:**
- The first frames expand very fast: they take extra substeps, so the shape does not stretch or flicker between frames.
- The burst is uneven, made of several offset fuel pockets, never one smooth ball.

**Assumptions:**
- The solve fits in 12 GB at the detail the look needs. The first tuning run measures it; if it does not fit, report the trade-off before going coarser.

## Phase 1143.1: Build and tune
- [ ] M1143.P1.T1 — Reference board and targets
  - files: `.local/tmp/pyro-looks/gasoline-explosion-toolset/` (not committed), this file
  - approach: collect real photographs or footage frames of the effect. Write five to eight checkable targets under `## Decisions` (shape at given frames, edge detail, density, colour, speed in metres per second). Read the matching pages in `.local/docs/houdini/pyro/` for the approach, and name no other application in anything committed.
  - verify: each target can be answered yes or no from a contact sheet.
  - size: M
- [ ] M1143.P1.T2 — Build the network
  - files: `Gui/Resources/PyPlugs/PyroGasolineExplosion.py` (new), `Gui/Resources/PyPlugs/PyroGasolineExplosion.svg` (new), `Gui/Resources/PyPlugs/pyroHighRes.py`, `Gui/GuiResources.qrc`
  - approach: several offset, noise-shaped fuel pockets keyed on for the first few frames, with outward and upward start velocity; PyroSolver with Create Flame Field, Add Expansion, Emit Density From Flame and Advection Reflection off (see the Explosion spec's comment in `pyroToolsets.py`); a closed Y ground plane; PyroBuoyancy, PyroDissipate, PyroDisturb, PyroTurbulence, PyroShred and PyroSharpen; the blurred `scatter` field as in the existing Explosion; sparks and debris as particle layers.
  - verify: the toolset builds as one undo step, and a coarse solve (4x the voxel size) runs without a node error.
  - size: L
- [ ] M1143.P1.T3 — Tune the simulation
  - files: `Gui/Resources/PyPlugs/pyroHighRes.py`
  - approach: Expansion sets the size and speed of the burst; buoyancy with slow cooling the roll-up; disturbance and shred the cauliflower surface. Check that full detail keeps rolling folds and does not dissolve into fine noise. Sweep at coarse size with M1140 - High-Res Pyro Toolset Base's rig, then confirm at full detail, since fine voxels change the motion. Judge against T1's targets and keep every sheet.
  - verify: the motion and shape targets pass on a full-detail sheet, and the solve's peak GPU memory is under 12 GB.
  - size: L
- [ ] M1143.P1.T4 — Tune the material
  - files: `Gui/Resources/PyPlugs/pyroHighRes.py`
  - approach: black, dense, strongly absorbing smoke over blackbody fire, with fire showing in the creases and through gaps, and the scatter field giving a glow inside the smoke. Cooling turns yellow to orange to deep red before the soot covers it. Tune in MoonRay on the Lookdev Stage under all three HDRIs with key and rim on, then check Cycles and Storm on the same cache.
  - verify: the look targets pass in MoonRay, and the Cycles and Storm frames show no banding, blocks, clipping to flat white or missing emission.
  - size: L

## Phase 1143.2: Finish
- [ ] M1143.P2.T1 — Toolset check and docs
  - files: `Tests/gui/m1143_gasoline_explosion_toolset.py` (new), the Pyro toolset documentation page, `Gui/Resources/PyPlugs/PyroGasolineExplosion.py` (description)
  - approach: build the toolset, check its nodes and links, solve a few frames at a coarse voxel size on the CPU, and check one physical fact (the cloud widens quickly, then its density centroid rises). Undo removes everything. State frame range, voxels, memory and cache size as measured in T3.
  - verify: the script passes in CI within the usual time limit.
  - size: M
- [ ] M1143.P2.T2 — Look approval
  - files: this file
  - approach: have an agent that did no tuning mark the final sheet against T1's targets beside the references. Then send the user the sheet, a short MoonRay clip and the target list. Fold feedback in until it passes.
  - verify: the independent marking passes every target; the pictures are with the user for the Feature's UAT.
  - size: M

**Verification gate:** full ctest green; the new GUI script passes; every target passes on full-detail MoonRay frames; Cycles and Storm frames are free of obvious faults; peak GPU memory is under 12 GB.
