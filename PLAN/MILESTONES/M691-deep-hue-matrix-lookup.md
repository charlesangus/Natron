# M691 - Deep Hue Matrix Lookup

Part of the full DeepC parity split of M21 - Deep Tier-2 Nodes (user, 2026-12-01). Adds three colour nodes on M21's DeepColorOpBase: DeepHueShift, DeepColorMatrix and DeepColorLookup, each with every DeepC control and default, a gtest render and docs. A member of F23 - Deep Nodes.

## Scope

**In:**
- DeepHueShift (hue -180..180, saturation=1, value=1), DeepColorMatrix (3x3 matrix default identity, invert), DeepColorLookup (master, r, g, b curves; source and target; Set RGB button).

**Out:**
- DeepColorOpBase and the other colour nodes — M21 - Deep Tier-2 Nodes.
- Mattes and noise — M692 - Deep Mattes And Noise.

**Edge cases:**
- Singular matrix with invert on: pass-through plus a persistent error message.
- Zero-alpha samples skip unpremult, as in the colour base.

## Phase 691.1: Hue and matrix

- [x] M691.P1.T1 — Add DeepHueShift
  - files: Engine/Nodes/Deep/DeepHueShift.{h,cpp,reg.inc}, Engine/Nodes/Deep/docs/DeepHueShift.md, Tests/DeepHueMatrixLookup_Test.cpp, Tests/CMakeLists.txt
  - approach: Port /tmp/m51-deepc/deepc/src/DeepCHueShift.cpp (hue -180..180, saturation=1, value=1) on DeepColorOpBase (Engine/Nodes/Deep/DeepColorOpBase.h, from M21). Layer-aware channels as in DeepRecolor.cpp:95-120. Labels are readable script names.
  - verify: gtest on a <=64 px synthetic deep fixture (Tests/DeepRenderTestEffect.h): hue 0 is identity, +120 rotates red to green, value and saturation scale. No GTEST_SKIP, no ASSERT_TRUE(ptr).
  - size: M
- [x] M691.P1.T2 — Add DeepColorMatrix with invert and singular handling
  - files: Engine/Nodes/Deep/DeepColorMatrix.{h,cpp,reg.inc}, Engine/Nodes/Deep/docs/DeepColorMatrix.md, Tests/DeepHueMatrixLookup_Test.cpp
  - approach: Port DeepCMatrix.cpp (3x3 default identity, invert). Invert solves once per render, not per sample. A singular matrix with invert on sets a persistent error and passes samples through.
  - verify: gtest: identity bit-exact, known matrix, invert round-trip, singular matrix gives pass-through and an error.
  - size: M

## Phase 691.2: Lookup

- [x] M691.P2.T1 — Add DeepColorLookup with curves, source/target and Set RGB
  - files: Engine/Nodes/Deep/DeepColorLookup.{h,cpp,reg.inc}, Engine/Nodes/Deep/docs/DeepColorLookup.md, Tests/DeepHueMatrixLookup_Test.cpp
  - approach: Port DeepCColorLookup.cpp (4 controls: master/r/g/b curves, source and target colours, Set RGB button). Curves use the host's native lookup-curve knob. Set RGB uses the standard colour-knob eyedropper, tooltip saying which part of the sampled colour matters.
  - verify: gtest: default curves are identity, a single-channel curve edit changes only that channel, Set RGB button callback writes the expected curve points.
  - size: L
- [x] M691.P2.T2 — Params-to-knob audit against DeepC for the three nodes
  - files: the three node .cpp files, /tmp/m51-deepc/deepc/src/DeepCHueShift.cpp, DeepCMatrix.cpp, DeepCColorLookup.cpp
  - approach: Table every DeepC knob (name, default, range) against the native knob, fix gaps, record the table in `## Decisions`.
  - verify: no open rows; gtests pass.
  - size: M

**Verification gate:** every gtest in Tests/DeepHueMatrixLookup_Test.cpp passes; the native plugin list includes the three nodes; the audit has no open rows; PR CI green against feature/f23-deep-nodes.

## Decisions

- 2026-12-01 — Full DeepC parity (user): every DeepC node ships with all its controls and defaults; no subset.
- 2026-12-01 — Pickers (user): colour pickers use the standard colour-knob eyedropper.
- 2026-12-01 — Implemented as one unit (8ce5ce19a7). Hue direction follows DeepC's formula (+120 takes red toward blue, -120 toward green), not the plan text's "+120 red to green" — parity wins. DeepColorOpBase gains optional whole-colour hooks (`mapsSampleColor`/`mapSampleColor`/`passesThrough`) so the matrix can mix channels; the M21 test fixture moved to `Tests/DeepColorNodesTestSupport.h`. Deliberate departures: all selected layers processed (DeepC: first only); neutral settings pass through bit-exact; NaN/inf skip the curves; a singular matrix passes through with a persistent error.
- 2026-12-01 — Audit (M691.P2.T2), no open rows: hue/saturation/value, matrix/invert, lut master/r/g/b, source/target (not animated or saved), setRGB all match DeepC's defaults; wrapper controls come from the colour base.
