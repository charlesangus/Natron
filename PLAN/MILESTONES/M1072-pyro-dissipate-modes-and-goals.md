# M1072 - Pyro Dissipate Modes And Goals

Size L. Deps: none inside F35. Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b). Epic: E22 - Simulation And Solvers. Source: the M896 - Pyro Redesign Audit, Proof And UAT control audit (2026-12-25); the user decided every gap is added to F35 (user, 2026-12-25). Design: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md` (microsolver input-chain shape, M882 - Pyro Microsolver Interface). Reference control lists: `.local/docs/houdini/nodes/dop/*.md` (private; never named in code/docs). A port means every control: list each control, its default and behaviour.

## Goal
PyroDissipate gains the Mode choice (Subtraction Rate, Lifespan, Half-Life, alongside today's rate-based mode), Goal Value and Goal Tolerance, Goal Color, Bound Control, and Maximum Limit (Minimum Limit skipped: Clamp Below covers it, user 2026-12-25). Today only rate-based dissipation and Clamp Below exist.

## Scope
**In:**
- Per row of Fields To Dissipate: Mode (Dissipation Rate, Subtraction Rate, Lifespan, Half-Life), one knob per mode, only the active one shown.
- Per row: Goal Value, Goal Color (used when the row's field is a vector field; user 2026-12-25), Use Goal Tolerance and Goal Tolerance.
- Per row: Use Maximum Limit and Maximum Limit.
- Per row: Use Bound Control, Bound Direction, Bound Range, Bound Control Ramp.
- Bound Control is a shared helper (geo terms, slang module, row knob specs); M1071 - Pyro Wind And Field Force Controls reuses it for PyroWind.
- CPU and GPU match within the existing 1e-5 parity tolerance. Docs page, node tests, GUI script.
**Out:**
- Minimum Limit (user, 2026-12-25: Clamp Below covers it).
- Time Scale (design call 7). Diffusion (PyroDiffuse, design call 11). Stencil Field (Control Field covers it; M1075 - Pyro Stencil Fields And Filter Visualization covers nodes without one). Use OpenCL (PyroSolver `useGpu`). Enable Dissipation (a row with an empty Field).
- Mode, goal and limits on the colour set (Color Dissipation, Default Color, Default Alpha); it stays as it is.
- The single-knob Bound Control wrapper for PyroWind (M1071 - Pyro Wind And Field Force Controls).
**Edge cases:**
- Lifespan or Half-Life of 0 empties to the goal at once, like Rate ≥ 1.
- Subtraction moves toward the goal from either side and never passes it.
- Goal Tolerance is symmetric (|v − goal| ≤ tolerance snaps to the goal), per component on vector fields.
- Maximum Limit and tolerance apply even at a rate of 0. Order per voxel: dissipate, tolerance, Maximum Limit, then the node-wide Clamp Below.
- Bound Range with max ≤ min is the step, as PyroRemap. The bound weight multiplies the control-field weight.
- Clamp Below still zeroes density below Clamp Threshold whatever the goal.
**Assumptions:**
- Defaults (reference values unknown): Mode Dissipation Rate; Subtraction Rate 0.1; Lifespan 10; Half-Life 5; Goal Value 0; Goal Color (0, 0, 0); Goal Tolerance 0.001, off; Maximum Limit 1, off; Bound Direction Y; Bound Range (0, 1) world units; Bound Control Ramp identity.

## Phase 1072.1: Engine

- [ ] M1072.P1.T1 — Shared bound-control weight
  - files: `Engine/Geo/Pyro/PyroControlField.{h,cpp}`, `Engine/Gpu/Kernels/pyro_bound.slang` (new import-only module, no .cmake, like `pyro_noise.slang`), `Tests/Native/PyroFieldPasses_Test.cpp`
  - approach: `PyroBoundSettings { bool use; int axis (0..2); PyroRemapSettings remap /* ramp always on */ }`, `pyroValidateBound`, `PyroBoundTerms` (axis, origin along the axis, voxel size, PyroRemapTerms), and `float pyroBoundWeight(terms, remap, int voxelIndexAlongAxis)`: centre coordinate as `SparseTileField::indexToWorld` (and `sparseTileIndexToWorld` in slang), linear remap, then ramp. Mirror it in slang with one return per function (lavapipe).
  - verify: CPU gtests: weight 0 below the range, 1 above, follows a step ramp, and the step range.
  - size: M
- [ ] M1072.P1.T2 — Dissipate modes, goals, limit and bound on the CPU
  - files: `Engine/Geo/Pyro/PyroDissipate.{h,cpp}`, `Tests/Native/PyroFieldPasses_Test.cpp`
  - approach: `PyroDissipateField` gains `mode` (eRate / eSubtract), `amount`, `useTolerance`/`tolerance`, `useMax`/`max`, `PyroBoundSettings bound`; `target` stays the goal (the node fills it from Goal Value or Goal Color). The node resolves modes to two kernels: Half-Life H → rate 1 − 2^(−1/H) (double, cast once); Lifespan L → subtraction 1/L. Per voxel w = control × bound; rate mode keeps the current formula; subtract mode moves s·w·dt toward the target, clamped at it; then tolerance, Maximum Limit, Clamp Below. Extend `DissipateTerms` so the GPU reads the same floats. Validate finite values. Old gtest only.
  - verify: gtests: subtraction is linear and stops at the goal from above and below; Lifespan equals Subtraction Rate 1/L; Half-Life halves in H seconds whatever the substeps; a non-zero goal; tolerance snap; Maximum Limit; a bound split halves the domain. Existing dissipate tests stay green.
  - size: L
- [ ] M1072.P1.T3 — GPU kernel mirror and parity
  - files: `Engine/Gpu/Kernels/pyro_dissipate.slang`, `Engine/Geo/Pyro/PyroDissipate.cpp` (GPU half), `Tests/Native/PyroFieldPasses_Test.cpp` (`GpuMatchesCpu`)
  - approach: flags kSubtract, kTolerance, kMax, kBound and matching params (update the `static_assert`, 4-byte members); control and bound ramps packed into the one ramp buffer with the existing offset | count<<16 encoding; bind the lattice coords buffer only when kBound is set (stand-in otherwise) and derive the axis index from slot, tile coord and local offset. Keep `-fp-mode precise`; no early returns in inlined helpers, no variable-index array fills.
  - verify: `GpuMatchesCpu` covers each mode, a goal, tolerance, Maximum Limit and a bound with a ramp, < 1e-5 on lavapipe.
  - size: L

## Phase 1072.2: Node, docs and GUI

- [ ] M1072.P2.T1 — PyroDissipate row knobs and shared bound row specs
  - files: `Engine/Nodes/Pyro/PyroMicrosolverNode.{h,cpp}` (shared `pyroBoundKnobSpecs(what)` returning RepeatedKnobSpecs and `pyroReadBound(getKnob, time, view)`), `Engine/Nodes/Pyro/PyroDissipate.{h,cpp}`, `Gui/Resources/PyPlugs/pyroToolsets.py`, `Tests/gui/m886_pyro_fire.py`, `Tests/Native/PyroFieldNodes_Test.cpp`
  - approach: rename the row stem `rate` to `dissipationRate` ("Dissipation Rate"; no backward compatibility); give `_rows()` in pyroToolsets.py a rate-stem argument so PyroDiffuse names stay, and update `TEMPERATURE_RATE_PARAM`. Add row stems mode, subtractionRate, lifespan, halfLife, goalValue, goalColor (Color, 3), useGoalTolerance, goalTolerance, useMaximumLimit, maximumLimit, plus the bound specs (useBoundControl, boundDirection X/Y/Z, boundRange, boundControlRamp, identity). `readSettings` resolves the mode and picks the scalar or vector goal; `refreshRowKnobs` hides inactive mode knobs (setSecret) and enables tolerance, limit and bound knobs from their toggles. Tooltips never name the reference product.
  - verify: `PyroFieldNodes_Test`: every new knob's label and default, mode resolution, Goal Color used for a Cd row. `KnobLabels_Test` green. py_compile of both scripts.
  - size: L
- [ ] M1072.P2.T2 — Docs page
  - files: `Engine/Nodes/Pyro/docs/PyroDissipate.md`
  - approach: each new control with its default and behaviour in the existing bullet style: mode formulas, goal and tolerance, Maximum Limit, bound, per-voxel order; rename Rate.
  - verify: every knob in `rowSpec()`/`initializeKnobs()` has a bullet; no reference product names.
  - size: M
- [ ] M1072.P2.T3 — GUI check under Xvfb
  - files: `Tests/gui/m1072_pyro_dissipate_modes.py` (new)
  - approach: a fresh PyroDissipate: switching Mode shows exactly one per-mode knob and the toggles enable their knobs (as drawn in the panel). Then a short solve of a density source with Lifespan mode and Bound Control on Y: density in the upper half is lower than in the lower half (probing as in `m886_pyro_fire.py`). 2D knobs use `.set(x, y)`.
  - verify: passes on a remote gate.
  - size: M

**Verification gate:** full ctest green (lavapipe `GpuMatchesCpu` included); `Tests/gui/m1072_pyro_dissipate_modes.py`, `Tests/gui/m886_pyro_fire.py` and `Tests/gui/m895_pyro_toolsets.py` pass under Xvfb; the docs page lists every control; `KnobLabels_Test` green.

## Decisions
- 2026-12-25: Goal Color per row (user). Minimum Limit skipped; Clamp Below covers it (user). Bound Control is a shared helper here; M1071 - Pyro Wind And Field Force Controls depends on this milestone for it.
- 2026-12-25: ships in one combined PR with M1070-M1075 (one PR CI, merge commit, per-milestone review), user.
