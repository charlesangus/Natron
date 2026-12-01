# M21 - Deep Tier-2 Nodes

Full title: Deep tier-2 nodes

"M-Deep-2" in the design doc: the DeepC colour nodes on the native deep transport M18 - Deep Compositing v1 built and M60 - Deep Layers And Channels gave layers. This milestone ships the shared colour base (DeepC's DeepCWrapper, 8 controls) and eight colour nodes on it: DeepAdd, DeepMultiply, DeepGamma, DeepInvert, DeepClamp, DeepGrade, DeepPosterize, DeepSaturation. Each carries every DeepC control and default, a gtest render on a small synthetic deep fixture and docs. The rest of full DeepC parity is split into M691 - Deep Hue Matrix Lookup through M695 - Deep Slice And Merge Holdout. A member of F23 - Deep Nodes.

## Scope

**In:**
- DeepColorOpBase (ColorBase): channels=rgb, unpremult=on, deep mask, invert deep mask=off, unpremult deep mask=on, side mask, invert mask=off, mix=1 (DeepCWrapper.cpp:280-313).
- DeepAdd, DeepMultiply, DeepGamma, DeepInvert, DeepClamp (all 8 controls), DeepGrade (10 controls), DeepPosterize, DeepSaturation (Rec 709 through Maximum modes).

**Out:**
- DeepBlur and DeepCBlur2 — M51 - Deep Filtering OpenDCX.
- DeepDefocus — M295 - Native DeepDefocus.
- Per-pixel deep inspection — M32.
- DeepHueShift, DeepColorMatrix, DeepColorLookup — M691 - Deep Hue Matrix Lookup.
- Position, ID and normal mattes, DeepNoise — M692 - Deep Mattes And Noise.
- Shuffle, KeyMix, Constant, bbox nodes — M693 - Deep Channel And Merge Utilities.
- World position, depth blur, thinner — M694 - Deep World And Sample Tools.
- DeepSlice and DeepMerge holdout outputs — M695 - Deep Slice And Merge Holdout.
- Deep from 3D renders — F24 - Deep Rendering (M286 - Utility Renderer Deep Output, M257 - Cycles Deep Output, M258 - MoonRay Deep Output).
- USDRender depth AOV into DeepFromImage, and DeepToPoints in the 3D viewer — dropped, no milestone.

**Edge cases:**
- Zero-alpha samples skip unpremult (no divide by zero) and pass through unchanged.
- An unconnected side mask is ignored (treated as full mask).
- mix=0 is a bit-exact pass-through of the input samples.

## Phase 21.1: Colour base

- [x] M21.P1.T1 — Add DeepColorOpBase with the eight ColorBase controls
  - files: Engine/Nodes/Deep/DeepColorOpBase.h, Engine/Nodes/Deep/DeepColorOpBase.cpp, Tests/DeepColorNodes_Test.cpp, Tests/CMakeLists.txt (add the test file)
  - approach: Port the control set and the per-sample, per-channel hook from /tmp/m51-deepc/deepc/src/DeepCWrapper.cpp (280-313) and DeepCWrapper.h, on the native deep API (`renderDeepRoI`) as DeepRecolor.cpp does. Layer-aware channels via declareLayerKnob as in DeepRecolor.cpp:95-120. Side mask via NativeEffectBase's mask input; deep mask via a second deep input. Subclasses override one per-sample hook. Knob labels are readable script names. Mix and masks follow the DeepC order (unpremult, op, premult, mask, mix).
  - verify: gtest with a test subclass (Tests/DeepRenderTestEffect.h fixture, 64 px or smaller): mask, invert mask, deep mask, unpremult on/off, mix=0 bit-exact and mix=0.5. Bundled gtest is old: no GTEST_SKIP, no ASSERT_TRUE(ptr).
  - size: L

## Phase 21.2: Colour nodes

- [x] M21.P2.T1 — Add DeepAdd, DeepMultiply and DeepGamma as one templated scalar op
  - files: Engine/Nodes/Deep/DeepScalarOps.h, Engine/Nodes/Deep/DeepAdd.{h,cpp,reg.inc}, DeepMultiply.{h,cpp,reg.inc}, DeepGamma.{h,cpp,reg.inc}, Engine/Nodes/Deep/docs/{DeepAdd,DeepMultiply,DeepGamma}.md, Tests/DeepColorNodes_Test.cpp
  - approach: Port DeepCAdd.cpp, DeepCMultiply.cpp and DeepCGamma.cpp. One control each (value 0/1/1) on DeepColorOpBase; the .reg.inc registration is picked up by NativeRegistryAll.inc, no NativePluginList_Test edit. Colour-valued controls use the standard colour-knob eyedropper. Docs never mention Nuke.
  - verify: gtest per node against hand-computed samples, including a zero-alpha sample.
  - size: M
- [x] M21.P2.T2 — Add DeepInvert and DeepClamp with all eight clamp controls
  - files: Engine/Nodes/Deep/DeepInvert.{h,cpp,reg.inc}, DeepClamp.{h,cpp,reg.inc}, Engine/Nodes/Deep/docs/{DeepInvert,DeepClamp}.md, Tests/DeepColorNodes_Test.cpp
  - approach: Port DeepCInvert.cpp (1 control) and DeepCClamp.cpp (8 controls, defaults from source) on DeepColorOpBase.
  - verify: gtest: invert of known samples, each clamp control exercised on its own, clamp to constant.
  - size: M
- [x] M21.P2.T3 — Add DeepGrade with all ten controls
  - files: Engine/Nodes/Deep/DeepGrade.{h,cpp,reg.inc}, Engine/Nodes/Deep/docs/DeepGrade.md, Tests/DeepColorNodes_Test.cpp
  - approach: Port DeepCGrade.cpp: blackpoint, whitepoint, lift, gain, multiply, offset, gamma, reverse, both clamps. Labels Lift, Gain, Offset read as script names. Expose the math as a header function so M692's DeepNoise grade block reuses it.
  - verify: gtest on known samples including reverse round-trip and both clamps.
  - size: M
- [x] M21.P2.T4 — Add DeepPosterize and DeepSaturation with the luminance modes
  - files: Engine/Nodes/Deep/DeepPosterize.{h,cpp,reg.inc}, DeepSaturation.{h,cpp,reg.inc}, Engine/Nodes/Deep/docs/{DeepPosterize,DeepSaturation}.md, Tests/DeepColorNodes_Test.cpp
  - approach: Port DeepCPosterize.cpp (levels, default 10) and DeepCSaturation.cpp (saturation plus luminance math from Rec 709 through Maximum) on DeepColorOpBase.
  - verify: gtest per luminance mode on known samples; posterize step edges.
  - size: M

## Phase 21.3: Audit

- [x] M21.P3.T1 — Params-to-knob audit against DeepC for the colour base and eight nodes
  - files: Engine/Nodes/Deep/DeepColorOpBase.cpp and the eight node .cpp files, /tmp/m51-deepc/deepc/src/DeepCWrapper.cpp and the matching DeepC*.cpp
  - approach: Table every DeepC knob (name, default, range, tooltip intent) against the native knob; fix gaps and record the table in `## Decisions`. Confirm labels match script names.
  - verify: no open rows in the Decisions table; all gtests still pass.
  - size: M

**Verification gate:** every gtest in Tests/DeepColorNodes_Test.cpp passes; the native plugin list includes all eight nodes; the audit has no open rows; PR CI green against feature/f23-deep-nodes.

## Decisions

- 2026-11-14 — Bridges dropped (user): true in-process deep from F24 - Deep Rendering makes
  depth-AOV deep redundant, so the USDRender depth AOV + DeepFromImage bridge and DeepToPoints
  are cut. DeepDefocus moved out to M295 - Native DeepDefocus, which already owns it. Renamed
  from "Deep Tier-2 And Bridges".
- 2026-12-01 — Node list (user): full DeepC parity — DeepGrade, position and normal mattes,
  DeepSlice, the DeepHoldout variants, and every other DeepC node, each with all its controls.
  Design doc amended. Answers the 2026-11-14 open question.
- 2026-12-01 — Split for size (user: full DeepC parity): M21 ships the colour base and 8 colour nodes; the rest is M691 - Deep Hue Matrix Lookup, M692 - Deep Mattes And Noise, M693 - Deep Channel And Merge Utilities, M694 - Deep World And Sample Tools, M695 - Deep Slice And Merge Holdout.
- 2026-12-01 — Implemented as one unit (7004013e93). Follows DeepC where the plan text differed: the deep mask is a channel of the main deep stream (inputs: Source deep + Mask flat), and mask/mix blend before re-premultiplying. Script names camelCase (Grade: lift/gain/offset; Posterize: levels). Deliberate departures: Gamma and Grade leave non-positive values unchanged (no NaN); Saturation's luma per selected layer, divided by alpha only with Unpremult on; Grade slope 0 when black point = white point (as the flat Grade).
- 2026-12-01 — Audit (M21.P3.T1), no open rows: every DeepCWrapper control and each node's controls keep DeepC's defaults and display ranges (DeepC snake_case → camelCase; invert_mask → maskInvert labelled "Invert Mask", matching image nodes; side mask = Mask input + host mask channel).
