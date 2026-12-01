# M694 - Deep World And Sample Tools

Part of the full DeepC parity split of M21 - Deep Tier-2 Nodes (user, 2026-12-01). Adds DeepWorldPosition, DeepDepthBlur and DeepThinner (sample reduction), each with every DeepC control and default. A member of F23 - Deep Nodes.

## Scope

**In:**
- DeepWorldPosition (3 controls), DeepDepthBlur (4), DeepThinner (16 including a read-only stats knob).

**Out:**
- DeepBlur and DeepCBlur2 — M51 - Deep Filtering OpenDCX.
- DeepDefocus — M295 - Native DeepDefocus.
- Per-pixel inspection — M32.
- Colour, matte, channel nodes — M21 - Deep Tier-2 Nodes, M692 - Deep Mattes And Noise, M693 - Deep Channel And Merge Utilities.

**Edge cases:**
- No camera connected to DeepWorldPosition: persistent error and pass-through.
- DeepThinner never merges samples across a hard alpha or depth discontinuity beyond its tolerances.

## Phase 694.1: World position

- [x] M694.P1.T1 — Add DeepWorldPosition
  - files: Engine/Nodes/Deep/DeepWorldPosition.{h,cpp,reg.inc}, Engine/Nodes/Deep/docs/DeepWorldPosition.md, Tests/DeepWorldSampleTools_Test.cpp, Tests/CMakeLists.txt
  - approach: Port /tmp/m51-deepc/deepc/src/DeepCWorld.cpp: camera input resolved per Engine/Nodes/Scene/SceneProjectionCameras.h; output layer, depth sample front/back/average, premultiplied output=on. Unproject each sample's depth through the camera to world position and write it into the output layer.
  - verify: gtest with a known camera on a <=64 px fixture (Tests/DeepRenderTestEffect.h): centre-pixel world position matches hand-computed; each depth mode; no camera gives error and pass-through. No GTEST_SKIP, no ASSERT_TRUE(ptr).
  - size: L

## Phase 694.2: Depth blur and thinner

- [x] M694.P2.T1 — Add DeepDepthBlur
  - files: Engine/Nodes/Deep/DeepDepthBlur.{h,cpp,reg.inc}, Engine/Nodes/Deep/docs/DeepDepthBlur.md, Tests/DeepWorldSampleTools_Test.cpp
  - approach: Port DeepCDepthBlur.cpp: spread=1, samples=5, 4 falloffs, volumetric/flat. Splits each sample along depth; uses DeepPixelOps splitting helpers (Engine/DeepPixelOps.h) where they fit.
  - verify: gtest: sample count equals samples, alpha is conserved, each falloff's weights sum correctly, volumetric vs flat.
  - size: M
- [x] M694.P2.T2 — Add DeepThinner with all controls
  - files: Engine/Nodes/Deep/DeepThinner.{h,cpp,reg.inc}, Engine/DeepSampleOptimizer.h, Engine/Nodes/Deep/docs/DeepThinner.md, Tests/DeepWorldSampleTools_Test.cpp
  - approach: Port /tmp/m51-deepc/deepc/src/DeepSampleOptimizer.h into Engine/DeepSampleOptimizer.h and DeepThinner.cpp as the node: all 15 controls plus the read-only stats knob, defaults from DeepThinner.cpp:115-130. Stats update from the render without a UI stall.
  - verify: gtest: sample count drops on a redundant fixture, flattened result stays within tolerance, each control changes behaviour, stats knob reports counts.
  - size: L

## Phase 694.3: Audit

- [x] M694.P3.T1 — Params-to-knob audit against DeepC for the three nodes
  - files: the three node .cpp files, /tmp/m51-deepc/deepc/src/DeepCWorld.cpp, DeepCDepthBlur.cpp, DeepThinner.cpp
  - approach: Table every DeepC knob (name, default, range) against the native knob, fix gaps, record the table in `## Decisions`.
  - verify: no open rows; gtests pass.
  - size: M

**Verification gate:** every gtest in Tests/DeepWorldSampleTools_Test.cpp passes; the native plugin list includes the three nodes; the audit has no open rows; PR CI green against feature/f23-deep-nodes.

## Decisions

- 2026-12-01 — Full DeepC parity (user): every DeepC node ships with all its controls and defaults.
- 2026-12-01 — Blur and defocus owners (user): DeepBlur and DeepCBlur2 are M51 - Deep Filtering OpenDCX's; defocus is M295 - Native DeepDefocus's; per-pixel inspection is M32's.
- 2026-12-01 — Implemented as one unit (c43ad8f9b1). DeepWorldPosition reads the camera via a new `cameraMatrices()` in `Engine/Nodes/Scene/GeoCameraProjection`; output layer defaults to None (as DeepC), so it is inert until a layer is chosen. DeepThinner ports all 16 DeepC controls (the milestone's 15 was a miscount) with `Engine/DeepSampleOptimizer.h`; deviations: stable sort, no-alpha sources pass through, statistics show the last render (not a running sum), DeepC's guide/credits text knobs not ported.
- 2026-12-01 — Audit (M694.P3.T1), no open rows: every DeepThinner, DeepDepthBlur and DeepWorldPosition control keeps DeepC's default; script names are DeepC's in camelCase (thinner snake_case → camelCase, stat_display/update_stats → statistics/updateStatistics, num_samples/sample_type → numSamples/sampleType, output_channelset/depth_sample/premultiplied_output → outputLayer/depthSample/premultipliedOutput) (volumeGroupSize gains a hard min of 2, maxSamples a hard min of 0); DeepWorldPosition and DeepDepthBlur match DeepC's controls and defaults.
