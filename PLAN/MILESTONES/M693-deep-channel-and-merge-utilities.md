# M693 - Deep Channel And Merge Utilities

Part of the full DeepC parity split of M21 - Deep Tier-2 Nodes (user, 2026-12-01). Adds DeepShuffle (mirroring the native 2D Shuffle), DeepKeyMix, DeepConstant, DeepAdjustBBox and DeepCopyBBox, and audits the existing DeepAddLayers and DeepRemoveLayers against DeepC's AddChannels and RemoveChannels. A member of F23 - Deep Nodes.

## Scope

**In:**
- DeepShuffle with the native 2D Shuffle's UI and controls; the matrix covers every DeepCShuffle and DeepCShuffle2 routing.
- DeepKeyMix (A/B/mask inputs), DeepConstant, DeepAdjustBBox, DeepCopyBBox.
- Audit of DeepAddLayers and DeepRemoveLayers.

**Out:**
- DeepC's 4-fixed-pair shuffle layout — replaced by the native Shuffle UI (user decision).
- Colour and matte nodes — M21 - Deep Tier-2 Nodes, M691 - Deep Hue Matrix Lookup, M692 - Deep Mattes And Noise.
- Deep merge holdout — M695 - Deep Slice And Merge Holdout.

**Edge cases:**
- Shuffle routes to a channel absent from the input: created in the output layer set.
- KeyMix with the mask input unconnected: mask treated as 1.
- AdjustBBox with negative pixels clamps to an empty box, not an error.

## Phase 693.1: Shuffle

- [x] M693.P1.T1 — Add DeepShuffle matching the native 2D Shuffle
  - files: Engine/Nodes/Deep/DeepShuffle.{h,cpp,reg.inc}, Engine/Nodes/Deep/docs/DeepShuffle.md, Tests/DeepChannelMerge_Test.cpp, Tests/CMakeLists.txt
  - approach: Mirror Engine/Nodes/Channel/Shuffle.cpp and reuse ChannelRoute (Engine/Nodes/Channel/ChannelCopy.h:87) for the routing model and UI. Apply the routes per deep sample on the native deep API. The matrix covers every routing of /tmp/m51-deepc/deepc/src/DeepCShuffle.cpp and DeepCShuffle2.cpp (ShuffleMatrixKnob.* is reference only).
  - verify: gtest on a <=64 px deep fixture (Tests/DeepRenderTestEffect.h): swap, copy, constant 0/1 routes, new-layer output; samples and depths preserved. No GTEST_SKIP, no ASSERT_TRUE(ptr).
  - size: L

## Phase 693.2: Merge and generate

- [x] M693.P2.T1 — Add DeepKeyMix
  - files: Engine/Nodes/Deep/DeepKeyMix.{h,cpp,reg.inc}, Engine/Nodes/Deep/docs/DeepKeyMix.md, Tests/DeepChannelMerge_Test.cpp
  - approach: Port DeepCKeymix.cpp: A, B and mask inputs; channels=all, mask channel, invert, mix, bbox union/B/A; defaults from DeepCKeymix.cpp:38-46.
  - verify: gtest: mask 0 gives B, mask 1 gives A, invert, mix, each bbox mode.
  - size: M
- [x] M693.P2.T2 — Add DeepConstant
  - files: Engine/Nodes/Deep/DeepConstant.{h,cpp,reg.inc}, Engine/Nodes/Deep/docs/DeepConstant.md, Tests/DeepChannelMerge_Test.cpp
  - approach: Port DeepCConstant.cpp (8 controls): channels=rgba, colour front and back (standard colour-knob eyedropper), format, split alpha uniform/additive/multiplicative, front=0, back=10, samples=1.
  - verify: gtest: sample count, depth spread from front to back, alpha totals for each split mode.
  - size: M

## Phase 693.3: Bounding box

- [x] M693.P3.T1 — Add DeepAdjustBBox and DeepCopyBBox
  - files: Engine/Nodes/Deep/DeepAdjustBBox.{h,cpp,reg.inc}, DeepCopyBBox.{h,cpp,reg.inc}, Engine/Nodes/Deep/docs/{DeepAdjustBBox,DeepCopyBBox}.md, Tests/DeepChannelMerge_Test.cpp
  - approach: Port DeepCAdjustBBox.cpp (Add Pixels -1024..1024) and DeepCCopyBBox.cpp (no controls); both change the region of definition only, samples are untouched.
  - verify: gtest: RoD grows and shrinks by the pixel count; copy takes the second input's RoD; samples unchanged.
  - size: M

## Phase 693.4: Audit

- [x] M693.P4.T1 — Params-to-knob audit including DeepAddLayers and DeepRemoveLayers
  - files: the new node .cpp files, Engine/Nodes/Deep/DeepAddLayers.cpp, Engine/Nodes/Deep/DeepRemoveLayers.cpp, /tmp/m51-deepc/deepc/src/DeepCAddChannels.cpp, DeepCRemoveChannels.cpp
  - approach: Table every DeepC knob against the native knob for the new nodes; compare DeepAddLayers and DeepRemoveLayers to AddChannels and RemoveChannels and fix any missing control. Record in `## Decisions`.
  - verify: no open rows; gtests pass.
  - size: M

**Verification gate:** every gtest in Tests/DeepChannelMerge_Test.cpp passes; the native plugin list includes the five nodes; the audit has no open rows; PR CI green against feature/f23-deep-nodes.

## Decisions

- 2026-12-01 — Full DeepC parity (user): every DeepC node ships with all its controls and defaults.
- 2026-12-01 — Shuffle (user): "match our native 2D Shuffle, but deep" — DeepShuffle mirrors the native 2D Shuffle node's UI and controls, not DeepCShuffle's 4 fixed pairs; the matrix covers every DeepCShuffle and Shuffle2 routing.
- 2026-12-01 — Pickers (user): colour pickers use the standard colour-knob eyedropper.
- 2026-12-01 — Implemented as one unit (37d9e03598). DeepShuffle reuses the native Shuffle mapping knob through a new `ShuffleMapHolder` interface (touches `Engine/KnobShuffleMap`, `Nodes/Channel/Shuffle.h`, `Gui/KnobGuiShuffleMap.cpp`, `PyParameter.cpp`). DeepConstant departs from DeepC on purpose: the back sample takes exactly Color Back (as DeepC's tooltip says), no 1e-6 alpha floor, and Back in front of Front swaps each sample's depths. DeepKeyMix with no mask follows native KeyMix/DeepC (fix in flight).
- 2026-12-01 — Audit (M693.P4.T1), no open rows: Shuffle/Shuffle2 → In 1/In 2/Out 1/Out 2/Mapping; Keymix → channels, mask channel, Invert Mask, mix, Set BBox; Constant → same 8 controls and defaults; AdjustBBox numpixels → Add Pixels; CopyBBox → no controls, BBox input; AddChannels 1–4 → DeepAddLayers' multi-row layer list; RemoveChannels operation + channels 1–4 → DeepRemoveLayers' operation + multi-row list (keep always keeps A).
- 2026-12-01 — DeepKeyMix with an open mask (unconnected, disabled or no channel) passes B through, as native KeyMix and DeepC both do (65fc4864a8); DeepShuffle re-hashes when the project layer list changes.
- 2026-12-01 — Review round 1 (PR #453): DeepShuffle's In 1/In 2 gain a read-only `deep` layer (front = Z, back = ZBack) so DeepCShuffle's depth routing is covered (outputs never write depths); the Shuffle mapping logic moved into `KnobShuffleMap`, shared by native Shuffle and DeepShuffle; DeepKeyMix with an open mask routes to B with B's region.
- 2026-12-03 — F23 UAT round 1 (user): every deep node gets an icon, and the Deep menu is organised into subfolders that have icons: Color, Matte, Merge, Filter, Transform, Channel and Utility.
