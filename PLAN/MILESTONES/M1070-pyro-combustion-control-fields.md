# M1070 - Pyro Combustion Control Fields

Size L. Deps: none inside F35. Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b). Epic: E22 - Simulation And Solvers. Source: the M896 - Pyro Redesign Audit, Proof And UAT control audit (2026-12-25); the user decided every gap is added to F35 (user, 2026-12-25). Design: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md` (microsolver input-chain shape, M882 - Pyro Microsolver Interface). Reference control lists: `.local/docs/houdini/nodes/dop/*.md` (private; never named in code/docs). A port means every control: list each control, its default and behaviour.

## Goal
Give PyroSolver's Combustion page a control-field set for each of Smoke, Temperature and Expansion, as the reference solver has: Use Control Field, Control Field, Control Range, Remap Control Field and Control Field Ramp. Today the Combustion page (`Engine/Nodes/Pyro/PyroSolver.cpp` ~1419-1478) has only the flame remap. Reuse the existing remap/control-field knob helpers the microsolvers use.

## Scope

**In:**
- Smoke, Temperature and Expansion each get a control set on PyroSolver's Combustion page. Script names: `use<X>ControlField`, `<x>ControlField`, `<x>ControlRange`, `compute<X>ControlRange`, `remap<X>ControlField`, `<x>ControlRamp`, with X = Density, Temperature, Expansion (18 knobs). Labels come from `labelOf` (e.g. "Use Density Control Field", "Density Control Ramp"). Defaults are `PyroControlSettings`: use off, field `density`, range 0 to 1, remap off, linear ramp 0→1. Compute is a button and goes on all three sets.
- Behaviour: w = PyroRemap(control.remap)(c), where c is the control field's value at the voxel. The density emission becomes `densityFlame(flame) * scale * w`, before Max or Add. The temperature emission becomes `temperatureFlame(flame) * scale * w`, before Pull or Add. Divergence becomes `rate * expansionFlame(flame) * w`.
- CPU and GPU (`pyro_combustion.slang`) agree within the existing 1e-5 parity tolerance.
- Docs: `Engine/Nodes/Pyro/docs/PyroSolver.md` Combustion section.

**Out:**
- Control sets on other pages or microsolvers (M1071 - Pyro Wind And Field Force Controls, M1072 - Pyro Dissipate Modes And Goals, M1073 - Pyro Disturb, Turbulence And Shred Controls).
- Re-laying out the existing Combustion knobs, and adding a Compute button to Expansion Flame Range.
- Side-input control volumes: the control is a field the simulation already holds.

**Edge cases:**
- A missing, empty or vector Control Field gives w = 1, plus a note "there is no scalar <f> field, so the <density emission|temperature emission|expansion> is not scaled". The note appears only when Use is on and that output runs.
- The control field is read at the top of the voxel loop, before the pass writes anything, so `density`, `temperature`, `flame` or `divergence` as a control sees its pre-pass value; `flame` is read before it burns.
- GPU: the same buffer may be bound to a RW binding and to a control binding (dissipate precedent, `PyroDissipate.cpp:367`). Each control is read once, before any write.
- Expansion still runs at dt 0, and the control applies there too.
- A step range (max ≤ min) and a non-finite range or ramp follow `pyroValidateRemap`; the throw names "density control", "temperature control" or "expansion control".
- The control knobs are enabled only when their output is on (Create Flame Field plus Emit/Add) and Use is on; the ramp also needs Remap. A control set while its output is off has no effect and gives no note.
- The Combustion page grows by 18 knobs, 3 of them ramps; it stays flat and scrolls, each set right after its output's flame ramp.

**Assumptions:**
- The reference gives no defaults; the `PyroControlSettings` defaults (field `density`, use off) are the port defaults. The Compute Control Range button is not in the reference; it matches the microsolver control sets.
- The push-constant block grows from 72 to 108 bytes, under the 128-byte Vulkan minimum that lavapipe meets.

## Phase 1070.1: Engine

- [ ] M1070.P1.T1 — Control weights in the combustion pass, CPU and GPU
  - files: `Engine/Geo/Pyro/PyroCombustion.{h,cpp}`, `Engine/Gpu/Kernels/pyro_combustion.slang`, `Tests/Native/PyroFieldPasses_Test.cpp`, `Tests/Native/PyroCombustion_Test.cpp`
  - approach: Add `PyroControlSettings expansionControl` to `PyroCombustionSettings`, and `densityControl` and `temperatureControl` to `PyroCombustionPassSettings`; validate all three in `pyroValidateCombustion{Settings,Pass}`. In `CombustionTerms`, resolve each control index (use && scalar field present, else -1); `pyroCombustionNote` adds the missing-field note. CPU loop: read the three weights first, then multiply each output as in Scope. GPU: flag bits 10-15 (three controls, three steps) and per-control low, invRange and ramp in `PyroCombustionParams` (C++ mirror and slang struct; `static_assert` to 108); bindings 5-7 as read-only control buffers (missing control → empty stand-in, read only behind its flag); ramps packed into the existing ramp buffer. Reuse the single-return `combustionRemap` (lavapipe miscompiles early returns); no loops over push-constant arrays.
  - verify: `expectCombustion` extended with the weights; new `PyroFieldPasses` tests (each control scales only its own output — spatial, linear, ramped and step; a missing control leaves full strength and notes it; a `density` control of the density emission reads the pre-pass value); `InvalidSettingsAreRefused` covers a non-finite control range; `GpuMatchesCpu` case with all three controls on (one ramped, one step, one controlled by `density`) at < 1e-5. Old bundled gtest: no GTEST_SKIP, no ASSERT_TRUE(ptr).
  - size: L

## Phase 1070.2: PyroSolver knobs, docs and GUI check

- [ ] M1070.P2.T1 — Combustion page control knobs
  - files: `Engine/Nodes/Pyro/PyroSolver.{h,cpp}`, `Tests/Native/PyroSolver_Test.cpp`
  - approach: A `ControlKnobs` struct (use, field, range, compute, remap, ramp) and `addControlKnobs` mirroring `PyroMicrosolverNode::addControlFieldKnobs` (tooltips say what the control scales); a `readControl` reader (first name via `pyroSplitNames`, ramp sampled at `kPyroControlRampSamples`); fill the three settings in `readCombustionSettings`; enable rules per Scope in the refresh (`PyroSolver.cpp:~1686`); Use and Remap toggles in the `refreshing` list (`~1862`); Compute buttons call `computeFieldRange(<field knob value>, range, button)` in `onKnobChanged`.
  - verify: the 18 rows added to `EveryKnobIsOnItsPageUnderItsReadableName` ("Combustion holds nothing else" enforces them); new tests: defaults match `PyroControlSettings`; set knobs reach `readStepSettings(t).combustion`; enable states follow Create Flame, Emit/Add, Use and Remap; Compute Control Range with no solved frame keeps the range.
  - size: M

- [ ] M1070.P2.T2 — Document the control sets
  - files: `Engine/Nodes/Pyro/docs/PyroSolver.md`
  - approach: A "Control fields" list after the flame-range bullets (`:186`): each knob by label, its default, what it scales, missing-field behaviour and the pre-pass read. Plain language; never name the reference product.
  - verify: every new label appears exactly once; no reference names (`rg -i`).
  - size: M

- [ ] M1070.P2.T3 — GUI check of the controls
  - files: `Tests/gui/m1070_pyro_combustion_controls.py` (new, modelled on `Tests/gui/m886_pyro_fire.py`)
  - approach: PyroSource with flame only into a CPU PyroSolver. Toggle Use and Remap from Python and check `getEnabled` on the set (needs the GUI; ctest calls the refresh by hand). Solve a few frames with Use Density Control Field on and Density Control Field = `temperature` (0 everywhere): density ~0, and > 0 with Use off.
  - verify: passes under Xvfb.
  - size: M

**Verification gate:** full ctest green, including `PyroFieldPasses_Test` (CPU and lavapipe `GpuMatchesCpu`), `PyroCombustion_Test` and `PyroSolver_Test`; `Tests/gui/m1070_pyro_combustion_controls.py` passes under Xvfb; `PyroSolver.md` updated; labels equal readable script names.

## Decisions
- 2026-12-25: elaborated (opus consultant). PyroSolver can't call the microsolver control helper (member of another base class), so it mirrors it; the engine side (`PyroControlSettings`, `PyroRemap`) is reused unchanged.
- 2026-12-25: ships in one combined PR with M1070-M1075 (one PR CI, merge commit, per-milestone review), user.
