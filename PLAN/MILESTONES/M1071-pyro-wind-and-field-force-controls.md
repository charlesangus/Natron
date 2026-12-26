# M1071 - Pyro Wind And Field Force Controls

Size L. Deps: M1072 (stacked on gate/f35-batch-2). Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b). Epic: E22 - Simulation And Solvers. Source: the M896 - Pyro Redesign Audit, Proof And UAT control audit (2026-12-25); the user decided every gap is added to F35 (user, 2026-12-25). Design: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md` (microsolver input-chain shape, M882 - Pyro Microsolver Interface). Reference control lists: `.local/docs/houdini/nodes/dop/*.md` (private; never named in code/docs). A port means every control: list each control, its default and behaviour.

## Goal
PyroWind gains Turn Speed, Join Speed, the control-field set, and Bound Control (Use Bound Control, Direction, Bound Range, Bound Control Ramp); today it has `windSpeed` and `windDirection` only. PyroFieldForce gains Treat As Wind (apply the force as a target velocity rather than an acceleration).

## Scope
**In:**
- PyroWind: Turn Speed `turnSpeed` (1; rate per second at which velocity across the wind dies away), Join Speed `joinSpeed` (1; rate per second at which velocity along the wind closes on Wind Speed), the control-field set (`addControlFieldKnobs`: Use Control Field off, Control Field `density`, Control Range (0, 1), Compute Control Range, Remap Control Field off, Control Ramp), Bound Control from `pyroBoundKnobSpecs` (Use Bound Control off, Bound Direction Y, Bound Range (0, 1), Bound Control Ramp identity).
- Wind action, with d the unit Wind Direction and W the Wind Speed, per face: v' = v·e^{-T} + d_a·[(v·d)(e^{-J} − e^{-T}) + W(1 − e^{-J})], T = w·turnSpeed·dt, J = w·joinSpeed·dt, w = control weight × bound weight (weights scale the rates, so results don't depend on substeps).
- PyroFieldForce: Treat As Wind `treatAsWind` (off) and Join Speed `joinSpeed` (1 per second, shown only with Treat As Wind; user 2026-12-25). With it on, the summed volumes × Scale are a target velocity: v' = v + (target − v)(1 − e^{−r·dt}), r = Join Speed (× density clamped at 0 in Scaled mode).
- PyroFieldForce: a single scalar volume pushes along its gradient (scaled like the vector case); vector volumes unchanged (user, 2026-12-25).
- A single-knob (non-row) Bound Control helper on PyroMicrosolverNode.
- Docs, GpuMatchesCpu parity, node knob tests and a GUI check.
**Out:**
- Stencil Field (M1075 - Pyro Stencil Fields And Filter Visualization).
- Dropped by the audit or design: per-node Time Scale, Visualize Wind / Visualization Field, Velocity Field binding, Use OpenCL, Torque Attribute/Scale Torque, Sampling Mode, Use/Max Distance, guide geometry; point-attribute force geometry (VolumeRasterizeAttributes covers it).
**Edge cases:**
- Turn Speed = Join Speed: the cross term vanishes; 1/1 is bit-identical to today's pull (existing tests stay).
- A wind along a world axis needs no interpolation (v·d = v_a where d_a ≠ 0).
- Oblique wind with T ≠ J reads v·d at each face from a pre-step velocity snapshot, sampled trilinearly (`sampleVelocity` / `sparseTileSampleVelocity`).
- Wind Speed 0 or a zero-length direction does nothing. Negative or non-finite Turn/Join Speed throws std::invalid_argument (knob minimum 0).
- A missing control field means full strength.
- Velocity background: the full wind × the control weight at the control field's background value; Bound Control leaves the background alone (user, 2026-12-25).
- Bound weight on a face is taken at the face's fractional index along the axis.
- Treat As Wind with several volumes: the target is their sum. A missing density in Scaled mode does nothing (existing note).
- Scalar gradient: central differences in world units; a scalar volume with no gradient (constant) gives no force.
**Assumptions:**
- Reference defaults for Turn/Join Speed are unknown; 1/1 keeps today's behaviour.
- The existing 1e-4 GpuMatchesCpu tolerance holds with float exp.

## Phase 1071.1: Solver
- [ ] M1071.P1.T1 — Wind turn/join, control field and bound on the CPU
  - files: `Engine/Geo/Pyro/PyroForces.{h,cpp}`, `Engine/Geo/Pyro/PyroControlField.{h,cpp}` (add `pyroBoundWeightAtIndex(terms, ramp, float indexAlongAxis)`), `Tests/Native/PyroForces_Test.cpp`
  - approach: `PyroWindSettings` gains `turnSpeed`, `joinSpeed`, `PyroControlSettings control`, `PyroBoundSettings bound`, plus `pyroValidateWind`. Rewrite `pyroApplyWind` with the Scope formula; skip the snapshot when speeds are equal or the wind is axis-aligned, otherwise copy the three velocity arrays first. Sample the control field at the face (`sampleScalarIndex`, as PyroVortex.cpp:213), bound weight from `faceIndex(a,…)`. Background per Edge cases.
  - verify: gtests: 1/1 bit-identical to the old pull; Join only keeps cross-wind velocity and closes the along-wind gap; Turn only keeps along-wind speed; substep independence; control at 0 leaves velocity alone; a bound split acts on half the domain; invalid speeds throw; existing wind tests green.
  - size: M
- [ ] M1071.P1.T2 — Wind kernel on the GPU
  - files: `Engine/Gpu/Kernels/pyro_wind.slang` + `pyro_wind.cmake` (new; imports `pyro_bound`), `Engine/Gpu/Kernels/pyro_forces.{slang,cmake}` (drop `pyro_wind_apply`), `Engine/Geo/Pyro/PyroForces.cpp` (`pyroApplyWindGpu`), the CMake list including kernel cmakes, `Tests/Native/PyroForces_Test.cpp`
  - approach: own params struct, static_assert-mirrored host struct, 4-byte members; bind velocity coords and neighbours, three snapshot buffers (copied into `ctx.scratch` only on the oblique, unequal-speed path, else stand-ins), control data and one ramp buffer packing control and bound ramps (offset | count<<16). One dispatch per axis, `-fp-mode precise`, lavapipe pitfalls respected.
  - verify: `TheWindStepRunsTheSameOnTheGpu` covers equal speeds, unequal speeds with an oblique wind, a ramped control and a ramped bound, each < 1e-4 on lavapipe.
  - size: L
- [ ] M1071.P1.T3 — Field Force Treat As Wind and scalar gradient on the CPU
  - files: `Engine/Geo/Pyro/PyroForces.{h,cpp}`, `Tests/Native/PyroForces_Test.cpp`
  - approach: `PyroFieldForceSettings::treatAsWind` and `joinSpeed`; per face w = 1 − e^{−r·dt}, v = v(1 − w), then for each volume v += w·scale·T_i in float (GPU pass order). `fieldForceActs` stays true when scale is 0 with Treat As Wind on. A volume naming a scalar field contributes its world-space gradient (central differences at the face) instead of `<name>.x/.y/.z`.
  - verify: gtests: velocity reaches the target and stops; two volumes pull toward their sum; Join Speed 2 closes faster than 1; Scaled mode with zero density leaves velocity alone; Off bit-identical to today; a linear-ramp scalar volume pushes along its gradient with the expected magnitude; a constant scalar volume gives no force.
  - size: M
- [ ] M1071.P1.T4 — Treat As Wind and scalar gradient on the GPU
  - files: `Engine/Gpu/Kernels/pyro_forces.slang`, `Engine/Geo/Pyro/PyroForces.cpp` (`pyroApplyFieldForceGpu`), `Tests/Native/PyroForces_Test.cpp`
  - approach: `windPass`, `treatAsWind`, `joinSpeed` in PyroForcesParams; a first per-axis pass scales v by (1 − w), then the per-volume passes add w·scale·T_i; a scalar volume's gradient sampled in the kernel.
  - verify: `TheFieldForceStepRunsTheSameOnTheGpu` covers treatAsWind on/off, vector and scalar volumes, both modes, < 1e-4.
  - size: M

## Phase 1071.2: Nodes
- [ ] M1071.P2.T1 — Single-knob Bound Control helper
  - files: `Engine/Nodes/Pyro/PyroMicrosolverNode.{h,cpp}`, `Tests/Native/PyroForceNodes_Test.cpp`
  - approach: `addBoundControlKnobs(page, what)` building plain knobs from `pyroBoundKnobSpecs` (script name = stem), with `readBoundSettings(time, view)` and `refreshBoundKnobs()` wrapping `pyroReadBound`/`pyroRefreshBoundKnobs` via `getKnobByName`. Reuse NativeKnobRepeat's knob creation if exposed, else a small spec→knob factory.
  - verify: a test node gets the four knobs with labels and defaults; the toggle enables the other three.
  - size: M
- [ ] M1071.P2.T2 — PyroWind knobs
  - files: `Engine/Nodes/Pyro/PyroWind.{h,cpp}`, `Tests/Native/PyroForceNodes_Test.cpp`
  - approach: Turn Speed and Join Speed (`geoAddDoubleKnob`, min 0, display 0–10), `addControlFieldKnobs` (hints say "the wind"), `addBoundControlKnobs(tr("the wind"))`; fill `readSettings`; a `knobChanged` override calling `controlKnobChanged` and refreshing the bound knobs, plus refresh on load.
  - verify: every new knob's label, script name and default; `readSettings` round-trips; `KnobLabels_Test` green.
  - size: M
- [ ] M1071.P2.T3 — PyroFieldForce Treat As Wind and Join Speed knobs
  - files: `Engine/Nodes/Pyro/PyroFieldForce.{h,cpp}`, `Tests/Native/PyroForceNodes_Test.cpp`
  - approach: `treatAsWind` ("Treat As Wind", off) and `joinSpeed` ("Join Speed", 1, min 0, secret unless Treat As Wind); tooltips give the target-velocity behaviour, the rate in each mode, and the scalar-gradient rule on the volumes knob.
  - verify: labels and defaults; visibility follows Treat As Wind; the settings reach the step.
  - size: M

## Phase 1071.3: Docs and GUI
- [ ] M1071.P3.T1 — Node docs
  - files: `Engine/Nodes/Pyro/docs/PyroWind.md`, `Engine/Nodes/Pyro/docs/PyroFieldForce.md`
  - approach: one bullet per new control with its default and behaviour, including the formula, background rule, weight order and the scalar-gradient rule. No reference product names.
  - verify: every knob in `initializeKnobs()` has a bullet.
  - size: M
- [ ] M1071.P3.T2 — GUI check
  - files: `Tests/gui/m885_pyro_forces.py`
  - approach: on a fresh PyroWind, Use Control Field and Use Bound Control enable their knobs; a short solve with Bound Range entirely below the smoke gives less +x drift than with the bound off; Treat As Wind with a constant volume target moves the smoke centre along +x; Join Speed shows only with Treat As Wind. 2D knobs use `.set(x, y)`.
  - verify: green under Xvfb.
  - size: M

**Verification gate:** ctest green, including PyroForces/PyroForceNodes GpuMatchesCpu on lavapipe at < 1e-4 and KnobLabels_Test; `Tests/gui/m885_pyro_forces.py` green under Xvfb; both docs pages updated; labels equal readable script names.

## Decisions
- 2026-12-25: velocity background is control-weighted, Bound Control leaves it alone (user). Treat As Wind eases toward the target at a Join Speed knob (default 1/s) — the reference puts the drag rate on the receiver, which smoke lacks (user). Scalar-volume gradient force added here (user).
- 2026-12-25: ships in one combined PR with M1070-M1075 (one PR CI, merge commit, per-milestone review), user.
