# M1073 - Pyro Disturb, Turbulence And Shred Controls

Size L. Deps: none inside F35. Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b). Epic: E22 - Simulation And Solvers. Source: the M896 - Pyro Redesign Audit, Proof And UAT control audit (2026-12-25); the user decided every gap is added to F35 (user, 2026-12-25). Design: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md` (microsolver input-chain shape, M882 - Pyro Microsolver Interface). Reference control lists: `.local/docs/houdini/nodes/dop/*.md` (private; never named in code/docs). A port means every control: list each control, its default and behaviour.

## Goal
PyroDisturb gains Rotational Force. PyroTurbulence gains Grain and Attenuation. PyroShred gains the reference microsolver's gradient-stretch model controls (Temperature Threshold, Threshold Width, Squash, Stretch, Clip Gradient, Modify Temperature Through Shredding, Temp Influence Rate); today it ports only the solver-level noise shredding, a design call no decision records. Decide at elaboration whether the gradient-stretch model is a mode of PyroShred or replaces the current model (ask the user).

## Scope
**In:**
- PyroDisturb `rotationalForce` (rotate velocity toward the disturbance without changing its speed; with Threshold Field `flame` it gives fire-style shredding, covering the reference solver's Shredding tab).
- PyroTurbulence `grain` (rename of `roughness`, same behaviour) and `attenuation`.
- PyroShred replaced by the gradient-stretch shred (user, 2026-12-25): `amount`, `temperatureField`, `temperatureThreshold`, `thresholdWidth`, `squash`, `stretch`, `clipGradient`, `modifyTemperature` (choice: Off, Shift Gradient Only, Shift Temperature; user 2026-12-25 "both as options"), `tempInfluenceRate`, the control set, `exportGuideField`. The noise knobs go.
- CPU and GPU for all of it, tests, docs pages, explosion toolset retune, one GUI script.
**Out:**
- Dropped with recorded reasons (audit rows 147-152, 173, 178): Time Scale, Use OpenCL, Stencil, Clear Temporary Fields, visualisation sets, field bindings, Control Influence.
- Toolset node lists (`Tests/gui/m895_pyro_toolsets.py:108-111`) stay as they are.
**Edge cases:**
- Rotation of a zero or near-zero velocity (|u| ≤ 1e-6) leaves the face alone.
- Rotation and shred read the velocity before the pass, through the `fromCopy` path (`PyroShape.cpp:579-611`).
- Face-wise rotation keeps |u| only at the sample point, not exactly per face; the docs say so.
- `thresholdWidth` 0 is a step. `clipGradient` caps |∇T| in field units per world unit. `attenuation` 1 is the identity.
- Shift Gradient Only shifts a scratch copy of temperature back along u·rate·dt and uses it only for the gradient (PyroShred writes velocity only). Shift Temperature writes the shifted temperature to the resident field (the step declares temperature written; GPU uses a scratch copy).
**Assumptions** (the reference gives no defaults or formulas):
- Rotation: v' = |u|·normalize(u + amount·w·dt·d).
- Attenuation: sign(p)·|p|^a on the curl potential; default 1, min 0.01.
- Shred: k = clamp(amount·f·c·min(|∇T|, clip)·dt, −1, 1); with s = clamp((T−t)/(width/2), −1, 1), f = −s·stretch for s<0 and −s·squash otherwise.
- Defaults: amount 0, temperatureThreshold 0.2, thresholdWidth 0.1, squash 1, stretch 1, clipGradient 1, modifyTemperature Off, tempInfluenceRate 0.1. `startsMotion()` is false for shred and for rotational disturb.

## Phase 1073.1: Disturb and Turbulence
- [ ] M1073.P1.T1 — PyroDisturb Rotational Force
  - files: `Engine/Geo/Pyro/PyroShape.{h,cpp}`, `Engine/Gpu/Kernels/pyro_shape.slang`, `Engine/Nodes/Pyro/PyroShapeForceNode.{h,cpp}`, `Tests/Native/PyroShape_Test.cpp`, `Tests/Native/PyroShapeNodes_Test.cpp`
  - approach: add `rotational` to `PyroDisturbanceSettings` and `PyroShapeForce` (update the size asserts at `PyroShape.cpp:101-102` and the slang twin). `FaceShaper::disturbance` samples u like shredding does and returns the axis component of the rotated vector, applied as a direct change, not accel·dt; use the `fromCopy` path when rotational. `PyroShapeStep::startsMotion` reads the settings (used at `PyroSolver.cpp:3524`). Bool knob "Rotational Force", default off. Slang helpers: no early returns, no variable-index fills.
  - verify: rotation keeps |u| at the sample point within 1e-5; zero velocity stays zero; `GpuMatchesCpu` gets a rotational case within 1e-5; knob table at `PyroShapeNodes_Test.cpp:670`.
  - size: M
- [ ] M1073.P1.T2 — PyroTurbulence Grain and Attenuation
  - files: `Engine/Geo/Pyro/PyroNoise.{h,cpp}`, `Engine/Gpu/Kernels/pyro_noise.slang`, `pyro_noise_test.slang`, `PyroShape.{h,cpp}`, `pyro_shape.slang`, `PyroShapeForceNode.cpp`, `Tests/Native/PyroNoise_Test.cpp`, `PyroShape_Test.cpp`, `PyroShapeNodes_Test.cpp`
  - approach: on Turbulence only, rename the knob `roughness` → `grain` ("Grain", default 0.5, read into `noise.roughness`). Add `attenuation` to `PyroNoiseSettings` (36 → 40 bytes; update every mirrored assert), applied to each potential sample in `pyroNoiseCurl` and its slang twin.
  - verify: attenuation 1 bit-identical to today; attenuation 2 changes the curl; noise GPU parity within 1e-5; knob table.
  - size: M

## Phase 1073.2: Shred
- [ ] M1073.P2.T1 — PyroShred gradient-stretch model (replaces noise shredding)
  - files: `PyroShape.{h,cpp}`, `pyro_shape.slang`, `PyroShapeForceNode.{h,cpp}`, `PyroShred.h`, `PyroShape_Test.cpp`, `PyroShapeNodes_Test.cpp`
  - approach: `PyroShreddingSettings` loses `noise`/`thresholdRange` and gains the fields above. `shreddingRate`, `thresholdNormal` (gradient ÷ voxelSize, then clip), `guideMask` and `shapeShred`/`shapeShredMask` (slang :181-249) use the new f. Drop the shred branch of `pyroShapeBlockSizeClamped` (:808-818). Shred knobs as listed, control set kept; `modifyTemperature` ≠ Off enables `tempInfluenceRate` in `refreshEnabledKnobs`. Modify Temperature per Edge cases (both modes).
  - verify: rewrite the tests at `PyroShape_Test.cpp:318-447` for stretch below the threshold, squash above, neutral at it, clip capping a steep gradient; Shift Gradient Only leaves temperature unchanged, Shift Temperature moves it. Shred drops the seed and deterministic-noise params (:1112, `PyroShapeNodes_Test.cpp:790`). GPU parity within 1e-5 for all three Modify Temperature modes.
  - size: L

## Phase 1073.3: Docs, toolset, GUI
- [ ] M1073.P3.T1 — Docs, toolset, GUI check
  - files: `Engine/Nodes/Pyro/docs/{PyroDisturb,PyroTurbulence,PyroShred}.md`, `Gui/Resources/PyPlugs/pyroToolsets.py:142-143`, new `Tests/gui/m1073_pyro_shape_controls.py`
  - approach: document every control with its default; PyroDisturb.md explains Rotational Force with Threshold Field `flame` for fire shredding. Retune the explosion PyroShred values for the new model. The GUI script checks labels, defaults and enabled states on all three nodes, and that a solve changes when Rotational Force is toggled.
  - verify: passes under Xvfb; labels equal readable script names.
  - size: M

**Verification gate:** ctest green, including every `GpuMatchesCpu` within 1e-5; `Tests/gui/m1073_pyro_shape_controls.py`, `Tests/gui/m887_pyro_shape.py` and `Tests/gui/m895_pyro_toolsets.py` pass under Xvfb; labels equal readable script names.

## Decisions
- 2026-12-25: PyroShred replaced by the gradient-stretch shred, solver-level shredding covered by PyroDisturb Rotational Force (user). Modify Temperature offers both behaviours as a choice: Shift Gradient Only and Shift Temperature (user).
- 2026-12-25: ships in one combined PR with M1070-M1075 (one PR CI, merge commit, per-milestone review), user.
- 2026-12-25: noise-driven velocity GPU parity stays at 1e-4 relative: the noise kernels agree only to ~1e-4 and attenuation adds a GPU pow() that is not correctly rounded; noise-free shred cases use 1e-5.
- 2026-12-26: attenuated cases loosen further: the attenuated turbulence step allows 1e-3 and the attenuated curl 5e-3 relative, because the curl's 0.01-step finite difference multiplies the GPU pow() rounding ~50x. Rounding only; no chain-rule rewrite. Rotational and shred parity now sample velocity at the exact lattice index on both sides (float world→index drift caused 1e-4-level gaps).
