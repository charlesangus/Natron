# M692 - Deep Mattes And Noise

Part of the full DeepC parity split of M21 - Deep Tier-2 Nodes (user, 2026-12-01). Adds the matte base (DeepC's DeepCMWrapper) and the matte and noise nodes: DeepPositionMatte, DeepIDMatte, DeepNormalMatte (a new design with no DeepC equivalent) and DeepNoise, with FastNoise vendored under libs/. A member of F23 - Deep Nodes.

## Scope

**In:**
- DeepMatteOpBase: ColorBase controls plus input data, unpremult position=on, output, operation (7 modes, default replace) (DeepCMWrapper.cpp:80-95, DeepCMWrapper.h:9).
- DeepPositionMatte (7 controls), DeepIDMatte (4), DeepNormalMatte (~5), DeepNoise (22: 12 noise controls plus a grade block).
- libs/FastNoise vendored (MIT).

**Out:**
- DeepColorOpBase and DeepGrade — M21 - Deep Tier-2 Nodes (DeepNoise reuses its grade math).
- DeepWorldPosition — M694 - Deep World And Sample Tools.
- Hue, matrix, lookup — M691 - Deep Hue Matrix Lookup.

**Edge cases:**
- Default output channels are rgb (DeepCWrapper.h:41); the audit confirms against DeepCMWrapper.
- Missing position, id or normal channel: persistent error and pass-through.

## Phase 692.1: Matte base

- [x] M692.P1.T1 — Add DeepMatteOpBase
  - files: Engine/Nodes/Deep/DeepMatteOpBase.{h,cpp}, Tests/DeepMattesAndNoise_Test.cpp, Tests/CMakeLists.txt
  - approach: Derive from DeepColorOpBase (M21); port /tmp/m51-deepc/deepc/src/DeepCMWrapper.cpp and .h: input data layer picker (declareLayerKnob as in DeepRecolor.cpp:95-120), unpremult position, output channels, operation with the 7 modes (default replace). Subclasses supply a per-sample matte value.
  - verify: gtest with a test subclass emitting a constant matte: each of the 7 operations against hand-computed samples on a <=64 px fixture (Tests/DeepRenderTestEffect.h). No GTEST_SKIP, no ASSERT_TRUE(ptr).
  - size: L

## Phase 692.2: Mattes

- [x] M692.P2.T1 — Add DeepPositionMatte
  - files: Engine/Nodes/Deep/DeepPositionMatte.{h,cpp,reg.inc}, Engine/Nodes/Deep/docs/DeepPositionMatte.md, Tests/DeepMattesAndNoise_Test.cpp
  - approach: Port DeepCPMatte.cpp: centre picker (standard colour-knob eyedropper), sample area closest/furthest, selection as a 3D transform group, sphere/cube, smooth/linear falloff, falloff=1, falloff gamma=1.
  - verify: gtest on a position fixture: inside, edge and outside samples for sphere and cube, both falloffs.
  - size: M
- [x] M692.P2.T2 — Add DeepIDMatte
  - files: Engine/Nodes/Deep/DeepIDMatte.{h,cpp,reg.inc}, Engine/Nodes/Deep/docs/DeepIDMatte.md, Tests/DeepMattesAndNoise_Test.cpp
  - approach: Port DeepCID.cpp: id channel, picker, id=0, tolerance=0.5.
  - verify: gtest on an id fixture: exact match, within tolerance, outside tolerance.
  - size: M
- [x] M692.P2.T3 — Add DeepNormalMatte on the matte base
  - files: Engine/Nodes/Deep/DeepNormalMatte.{h,cpp,reg.inc}, Engine/Nodes/Deep/docs/DeepNormalMatte.md, Tests/DeepMattesAndNoise_Test.cpp
  - approach: New design, no DeepC source: direction picker, angle, falloff, falloff gamma, plus the matte base's operation and output controls. Matte is 1 where the normal is within angle of the direction, falling off beyond it. Defaults chosen and recorded in Decisions.
  - verify: gtest on a normals fixture: aligned, at-angle, opposite normals; falloff and gamma.
  - size: M

## Phase 692.3: Noise

- [x] M692.P3.T1 — Vendor FastNoise at libs/FastNoise
  - files: libs/FastNoise/{LICENSE,VERSION,CMakeLists.txt,FastNoise.h}, libs/CMakeLists.txt
  - approach: Follow the libs/CDT convention (libs/<Name>/ with LICENSE, VERSION, CMakeLists). MIT licence; take the version DeepCPNoise.cpp uses.
  - verify: library target builds in a syntax check; LICENSE and VERSION present.
  - size: M
- [x] M692.P3.T2 — Add DeepNoise with all 12 noise controls and the grade block
  - files: Engine/Nodes/Deep/DeepNoise.{h,cpp,reg.inc}, Engine/Nodes/Deep/docs/DeepNoise.md, Tests/DeepMattesAndNoise_Test.cpp
  - approach: Port DeepCPNoise.cpp on DeepMatteOpBase (22 controls) linking libs/FastNoise; the grade block reuses DeepGrade's math header from M21.
  - verify: gtest: noise is deterministic per position and seed, zero amplitude is identity, grade block matches DeepGrade on the same values.
  - size: L

## Phase 692.4: Audit

- [x] M692.P4.T1 — Params-to-knob audit against DeepC for the four nodes and base
  - files: the node .cpp files, DeepMatteOpBase.cpp, /tmp/m51-deepc/deepc/src/DeepCMWrapper.cpp, DeepCPMatte.cpp, DeepCID.cpp, DeepCPNoise.cpp
  - approach: Table every DeepC knob (name, default, range) against the native knob, confirm default output channels (rgb), fix gaps, record the table in `## Decisions`.
  - verify: no open rows; gtests pass.
  - size: M

## Phase 692.5: Deep sample picker

- [x] M692.P5.T1 — Deep pixel picker with Sample Area
  - files: `Engine/Nodes/Deep/DeepPositionMatte.{h,cpp}`, `Engine/Nodes/Deep/DeepIDMatte.{h,cpp}`, the viewer picking code the colour eyedropper uses (Gui/), `Tests/DeepMattesAndNoise_Test.cpp`
  - approach: add DeepC's Sample Area control (Closest / Furthest) to DeepPositionMatte and DeepIDMatte, and a deep pixel picker next to the colour eyedropper: picking a viewer pixel reads that deep pixel's samples from the node's input and takes the closest or furthest sample's position (or ID) into Center (or ID). Reuse the colour eyedropper's viewer interaction; the deep read goes through the node's deep input at the picked pixel.
  - verify: gtest — picking a pixel with two samples at different depths sets Center/ID from the closest sample with Closest and the furthest with Furthest; the colour eyedropper still works.
  - size: L

**Verification gate:** gtests in Tests/DeepMattesAndNoise_Test.cpp pass, covering all 7 operations on position and id fixtures; the native plugin list includes the four nodes; the audit has no open rows; PR CI green against feature/f23-deep-nodes.

## Decisions

- 2026-12-01 — Full DeepC parity (user): every DeepC node ships with all its controls and defaults.
- 2026-12-01 — DeepNormalMatte (user): yes, a new design on the shared matte base: direction picker, angle, falloff, falloff gamma, plus the base's operation and output controls.
- 2026-12-01 — Pickers (user): colour pickers use the standard colour-knob eyedropper.
- 2026-12-01 — Implemented P1–P4 as one unit (0165e766a0; FastNoise 0.4.1 vendored at libs/FastNoise). DeepNormalMatte defaults (new design): Direction (0,1,0), Angle 30°, Falloff 15°, Falloff Gamma 1, Unpremult Normal Data on. Deliberate departures: output channels the Source lacks are not created; a missing data channel errors and passes through (DeepC reads zeros); Center and ID Pick are colour pickers driving Translate/ID; zero-alpha samples skip unpremult; DeepNoise keeps DeepC's fixed seed 1337 and reads 0.5 at overflow-range positions.
- 2026-12-01 — Sample Area (user): add a deep pixel picker so DeepC's Sample Area (Closest/Furthest) works alongside the colour eyedropper — M692.P5.T1.
- 2026-12-01 — Noise core (user): DeepNoise uses the project's FastNoise2-based NoiseCore (Engine/Nodes/Generator/NoiseCore.h, shared with the native Noise node), not a second vendored noise library; libs/FastNoise (0.4.1) is removed. DeepC controls map onto NoiseCore; values are not bit-identical to DeepC's FastNoise 0.4.
- 2026-12-01 — DeepNoise on NoiseCore (0023584354): DeepC types map to NoiseCore (Simplex→SuperSimplex, Perlin, Cubic, Value, Cellular; FBM/Billow/Ridged; Natural/Euclidean/Manhattan; cell value, F1, ranked Distance 2/Add/Sub/Mul/Div with index 0/1). Added to NoiseCore (CPU only): 4D cubic, ranked cellular with the Natural metric — the native Noise node and GeoDisplace can't reach them, so the GPU twin needs no change. Character differences from DeepC's FastNoise 0.4 (accepted): smoother simplex, normalised ridged, true (not squared) Euclidean distances, cellular distances scaled to 0..1, Hermite value blend.
- 2026-12-01 — Deep pixel picker (180259330e): Sample Area (Closest/Furthest) plus a Deep Pick position-picker knob (Ctrl+click in the viewer, like the colour eyedropper); the pick renders one pixel of the Source's deep input on the main thread and takes the closest/furthest sample (ZBack breaks ties). Values are alpha-divided when the node's Unpremult is on, matching how the matte reads them (DeepC writes raw values). Typing into Deep Pick also picks.
- 2026-12-03 — F23 UAT round 1 (user): matte nodes need a create-layer mode on their Output so they can write into a layer not yet in the stream. Defaults: matte Output = `deepMatte.alpha` (all matte-base nodes, DeepNoise included), position data = `P` (`P.x`, `P.y`, `P.z`), and DeepWorldPosition's Output Layer = `P`, each created when missing.
