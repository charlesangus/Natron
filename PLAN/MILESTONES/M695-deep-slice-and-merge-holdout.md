# M695 - Deep Slice And Merge Holdout

Part of the full DeepC parity split of M21 - Deep Tier-2 Nodes (user, 2026-12-01). Adds DeepSlice and gives DeepMerge's holdout mode output options, in place of separate holdout nodes. A member of F23 - Deep Nodes.

## Scope

**In:**
- Holdout math in DeepMerge factored into Engine/DeepPixelOps.{h,cpp}.
- DeepSlice: near and far cut, fade widths, keep inside or outside.
- DeepMerge holdout mode output options: deep or flattened output, and matte-only (holdout alpha only).

**Out:**
- Separate DeepHoldout nodes — dropped (user): holdout lives in DeepMerge.
- Colour, matte, channel and world nodes — M21 - Deep Tier-2 Nodes through M694 - Deep World And Sample Tools.
- DeepCrop behaviour changes — DeepCrop does not split samples and stays as is.

**Edge cases:**
- A sample straddling the near or far cut is split, not dropped (unlike DeepCrop, DeepCrop.cpp:256).
- Near >= far gives an empty result and a warning, not an error.
- Existing DeepMerge goldens stay bit-exact after the refactor.

## Phase 695.1: Holdout refactor

- [x] M695.P1.T1 — Factor DeepMerge's holdout math into DeepPixelOps
  - files: Engine/DeepPixelOps.h, Engine/DeepPixelOps.cpp, Engine/Nodes/Deep/DeepMerge.cpp, Tests/DeepPixelOps_Test.cpp
  - approach: Move the holdout computation out of Engine/Nodes/Deep/DeepMerge.cpp into DeepPixelOps with no behaviour change; DeepMerge calls it.
  - verify: existing DeepMerge tests (Tests/DeepNodes_Test.cpp) and goldens unchanged and bit-exact; a new DeepPixelOps_Test case on the extracted function. No GTEST_SKIP, no ASSERT_TRUE(ptr).
  - size: M

## Phase 695.2: Holdout outputs

- [x] M695.P2.T1 — Add deep, flattened and matte-only output options to DeepMerge holdout mode
  - files: Engine/Nodes/Deep/DeepMerge.h, Engine/Nodes/Deep/DeepMerge.cpp, Engine/Nodes/Deep/docs/DeepMerge.md, Tests/DeepHoldoutOutputs_Test.cpp, Tests/CMakeLists.txt
  - approach: In holdout mode add an output choice: deep (default, current behaviour), flattened, matte-only (holdout alpha only). Flattened output is a flat image through the deep-to-flat path DeepToImage uses; knobs show only in holdout mode. No separate DeepHoldout node.
  - verify: gtest on a <=64 px fixture (Tests/DeepRenderTestEffect.h): deep output equals pre-change result; flattened equals deep flattened by DeepToImage; matte-only alpha equals the holdout alpha.
  - size: L

## Phase 695.3: Slice

- [x] M695.P3.T1 — Add DeepSlice
  - files: Engine/Nodes/Deep/DeepSlice.{h,cpp,reg.inc}, Engine/Nodes/Deep/docs/DeepSlice.md, Tests/DeepHoldoutOutputs_Test.cpp
  - approach: Near and far cut with fade widths and keep inside/outside, splitting samples with DeepPixelOps::splitVolumeSample (Engine/DeepPixelOps.h:252). Layer-aware channels as in DeepRecolor.cpp:95-120. Labels are readable script names. Docs never mention Nuke.
  - verify: gtest: a volume sample across the cut splits with alpha conserved; fades ramp; inside vs outside complement; near >= far is empty.
  - size: L
- [x] M695.P3.T2 — Params-to-knob audit for DeepSlice and the DeepMerge holdout controls
  - files: Engine/Nodes/Deep/DeepSlice.cpp, Engine/Nodes/Deep/DeepMerge.cpp, /tmp/m51-deepc/deepc/src (holdout-related sources)
  - approach: Table every control (name, default, range) against its source design, fix gaps, record the table in `## Decisions`.
  - verify: no open rows; gtests pass.
  - size: M

**Verification gate:** DeepMerge goldens bit-exact; every gtest in Tests/DeepHoldoutOutputs_Test.cpp passes; the native plugin list includes DeepSlice; the audit has no open rows; PR CI green against feature/f23-deep-nodes.

## Decisions

- 2026-12-01 — No separate holdout nodes (user): holdout folds into DeepMerge; its holdout mode gains the output options (deep or flattened output; matte-only).
- 2026-12-01 — Full DeepC parity (user): the node list is settled; DeepSlice is a new design.
- 2026-12-01 — Implemented as one unit (8b160203c0). DeepMerge gains `holdoutOutput` (Deep default / Flattened / Matte), shown only for Operation = Holdout; Flattened and Matte output a flat image through DeepToImage's flatten; Matte is the flattened alpha of A after holdout. DeepSlice (near, far, nearFade, farFade, keep Inside/Outside) splits volume samples, near inclusive / far exclusive; it has no Channels knob because a depth cut reshapes every channel. Fades weight a volume piece at its midpoint. DeepC has no slice/holdout code, so the audit (M695.P3.T2) checks the spec: no open rows.
