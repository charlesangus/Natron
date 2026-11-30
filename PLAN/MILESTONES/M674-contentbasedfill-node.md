# M674 - ContentBasedFill Node

A native content-aware fill node, ContentBasedFill. It removes whatever a fill matte covers by synthesising texture copied from the rest of the frame, using multi-scale PatchMatch (Wexler-style coarse-to-fine nearest-neighbour fields with patch voting). An optional Sample matte restricts where patches may come from. It works one frame at a time, always solves at full resolution, and runs the same parallel algorithm on the CPU and in Slang on the GPU. It is built on the EdgeFillKit that M238 - EdgePush And Edge Fill Kit lands: the kit supplies matte selection, premultiplication handling, Threshold/Softness, Erode, and the push-pull fill that seeds the coarsest pyramid level.

Deps: M238 - EdgePush And Edge Fill Kit. M238 is a member of F39 - Edge Extend Family, so this milestone becomes claimable once F39 - Edge Extend Family has landed on `main`.

Scouted facts (2026-11-30, `main` at 99b75236a8; re-check at promotion):
- No native inpaint or PatchMatch code exists. Related code: Retouch's Poisson heal (`Engine/Nodes/Filter/RetouchAlgorithms.h:66-70`, `EdgeAware::poissonHealMultigrid()`), EdgeExtend (`Engine/Nodes/Filter/EdgeExtend.*`, `Engine/Gpu/Kernels/edgeextend.slang`), and the OFX `eu.cimg.Inpaint` (`Engine/OfxEffectInstance.cpp:1398`, fetched by `tools/ci/local/fetch-assets.sh:520-527`).
- Native node template: `Engine/Nodes/Filter/Sharpen.{h,cpp,reg.inc}` on `Engine/Nodes/Image/StagedImageEffect.{h,cpp}`. The `.reg.inc` is one line, `NATRON_NATIVE_NODE(Name, "Name.h")`, and CMake globs it (M120 - Native Node Port Kit). GPU kernels are `Engine/Gpu/Kernels/<name>.slang` plus `<name>.cmake` with `slang_add_kernel(...)` lines. Docs go in `Engine/Nodes/Filter/docs/<Name>.md`, the icon in `Gui/Resources/Images/NativeNodes/<Name>.png`. Tests are `Tests/Native/Native<Name>_Test.cpp` and `Native<Name>Gpu_Test.cpp` (globbed), with goldens in `Tests/fixtures/native-golden/<Name>/`.
- Whole-frame nodes follow M268 - Edge-Aware Region Independence's contract: read the whole source RoD (clamped to the format when infinite, as `Retouch::sourceRoD` at `Retouch.cpp:1292` does) and cache the whole-frame result per render hash so tile requests reuse it.
- The bundled gtest is old: use `INSTANTIATE_TEST_CASE_P`, never `GTEST_SKIP`, never `ASSERT_TRUE(ptr)`.

## Scope

**In:**
- Multi-scale PatchMatch fill with translated patches plus Colour Adaptation (per-patch gain and bias), Mirror, and Rotation and Scale ranges (generalized PatchMatch). Each adaptation is a knob, off or at its identity by default.
- Inputs Source, Matte and Sample. The fill matte uses the kit's matte choice (Source Alpha by default). The Sample matte has its own choice, and when it is unset every pixel outside the hole may be sampled.
- Matching on guide channels (default rgb) and copying the found patches into fill channels (default rgba, any layer may be picked). Channels not picked pass through.
- The kit's Source Premultiplied and Premultiply Output, Threshold and Softness, and Erode stages.
- One parallel algorithm on the CPU and in Slang on the GPU: jump-flood-style propagation and a hash-based per-pixel RNG driven by a Seed knob, so the output is the same at any thread count and CPU and GPU agree within a tolerance.
- Abort checks between PatchMatch iterations, so an invalidating change cancels the render promptly.
- A docs page, an icon, and tooltips.

**Out:**
- Temporal fill from neighbouring frames or motion vectors. It will never be added to this node (none).
- A neural mode (LaMa or another ONNX model) (none).
- A source-offset (correspondence) layer or any other utility layer, including the kit's edge-mask layer (none).
- Smooth fill plus detail cloning in the style of a classic Inpaint node (none; M595 - Native EdgeDetail covers detail restoration for the edge family).
- A progressive or coarse-first viewer preview (none).
- Retiring or hiding the OFX `eu.cimg.Inpaint` (none).

**Edge cases:**
- Empty fill matte → the source passes through unchanged and no solve runs.
- Fill matte covering the whole frame, or a Sample matte that selects no pixel outside the hole → persistent error; the render fails.
- Soft matte → the kit's Threshold/Softness weight `w` blends `w·src + (1 − w)·fill`.
- Premultiplied source → the kit's Source Premultiplied/Premultiply Output handling; both are off by default (straight in and out).
- Alpha in the fill channels (the default rgba) → alpha is copied like colour, so a hole cut by Source Alpha comes out solid.
- Hole touching the frame edge → candidate patches must lie entirely inside the valid sample region; the patch footprint at the frame edge is clamped.
- Proxy or render scale below 1 → the solve always runs at full resolution and the result is downsampled, so the viewer shows the final result at any zoom.
- Tile or window requests → the cached whole-frame result is served; the output never depends on the requested window (M268 - Edge-Aware Region Independence's contract).
- Infinite source RoD → clamped to the format, as the M268 helper does.

**Assumptions:**
- EdgeFillKit exposes its matte choice, premultiplication, Threshold/Softness, Erode and push-pull fill as stages a non-edge node can call (to be checked against M238 - EdgePush And Edge Fill Kit as landed).
- Unconfirmed: knob defaults are Patch Size 7, Iterations 5 per pyramid level, and automatic levels down to a coarsest level of about 32 px on its short side.
- Unconfirmed: there is no hard performance budget; the gate records 2K and 4K CPU and GPU timings in `## Decisions`, measured on the user's host.
- Unconfirmed: the gate proves quality with small synthetic goldens (stripes, checker, gradient-lit texture, a rotated texture) plus UAT on a real plate.

## Phase 674.1: PatchMatch library

- [ ] M674.P1.T1 — Multi-scale parallel PatchMatch core
  - files: `Engine/Nodes/Filter/ContentBasedFill/PatchMatch.{h,cpp}` (new), `Tests/Native/PatchMatch_Test.cpp` (new)
  - approach: a whole-buffer library function taking guide channels, a hole mask, a sample mask, an abort callback and parameters (patch size, iterations, levels, seed). It builds a Gaussian pyramid down to a coarsest level of about 32 px. At the coarsest level it initialises the hole from EdgeFillKit's push-pull fill (call into the kit; don't copy it). At each level it runs translation-only PatchMatch: a random init constrained to valid sample positions (the whole patch must lie in the sample region and outside the hole), then iterations of jump-flood propagation (step sizes halving, each pixel reading neighbours' offsets in parallel) and random search with an exponentially shrinking radius. The RNG is a stateless hash of (x, y, level, iteration, seed). It finishes each level with Wexler patch voting (weighted average of overlapping patches) and upsamples the NNF to the next level. The abort callback is checked between iterations. Guide distances use a perceptual encoding (log-like, so highlights don't dominate). Results must be independent of thread count
  - verify: unit tests fill a hole in stripes, a checker and a noise texture, and the mean error inside the hole against the known texture is below a threshold; the output is byte-identical at 1 and N threads; a sample mask confines every NNF offset to the masked area; an abort raised mid-solve returns promptly
  - size: L
- [ ] M674.P1.T2 — Patch adaptations: colour, mirror, rotation and scale
  - files: `Engine/Nodes/Filter/ContentBasedFill/PatchMatch.{h,cpp}`, `Tests/Native/PatchMatch_Test.cpp`
  - approach: extend the NNF entry from an offset to (offset, angle, scale, mirror flag), and the patch comparison to a bilinear sample of the transformed source patch (generalized PatchMatch). Random search also perturbs angle within ±Rotation Range and log-scale within the Scale Range; mirror is a candidate flip when enabled. Colour Adaptation solves a per-channel gain and bias per patch comparison (clamped gain range) and applies it in voting. All default to identity, which must reproduce T1's output exactly
  - verify: with every adaptation at identity the output is byte-identical to T1's; a gradient-lit texture fills with lower error with Colour Adaptation on; a mirrored pattern and a rotated texture each fill with lower error with their adaptation on
  - size: L

## Phase 674.2: The node

- [ ] M674.P2.T1 — ContentBasedFill node on the CPU
  - files: `Engine/Nodes/Filter/ContentBasedFill.{h,cpp,reg.inc}` (new), `Engine/Nodes/Filter/ContentBasedFill/`, `Gui/Resources/Images/NativeNodes/ContentBasedFill.png` (new; plus the qrc line if `Gui/GuiResources.qrc` still needs one)
  - approach: a `StagedImageEffect` modelled on Sharpen. Inputs Source, Matte (optional) and Sample (optional). Knobs, each labelled as its readable script name: the kit's fill matte choice and its Source Premultiplied, Premultiply Output, Threshold, Softness and Erode; `sampleMatte` (None, which means everything outside the hole, plus the kit's matte choices read from the Sample input); `guideChannels` (default rgb); `fillChannels` (default rgba, any layer may be picked; channels not picked pass through); `patchSize` (7); `iterations` (5); `seed` (0); `colourAdaptation` (off); `mirror` (off); `rotationRange` (0 degrees); `scaleRange` (1, meaning no scaling). Follow the M268 whole-frame contract: request the whole source RoD (clamped to the format when infinite) at render scale 1 whatever the requested scale, solve on the guide channels, apply the final NNF to every fill channel, downsample to the requested scale, and cache the whole-frame result per render hash. An empty fill matte passes the source through without solving. A hole covering everything, or a Sample matte with no valid pixel outside the hole, sets a persistent error and fails the render. The node is placed in the Filter toolbar group. No comments mentioning other applications
  - verify: the node registers and appears in the Filter toolbar under Xvfb; a scripted render of a synthetic plate with an alpha hole produces a filled image; P2.T2's tests are the full check
  - size: L
- [ ] M674.P2.T2 — Node tests and goldens
  - files: `Tests/Native/NativeContentBasedFill_Test.cpp` (new), `Tests/fixtures/native-golden/ContentBasedFill/` (new; ≤256 px half-float zip crops)
  - approach: mirror `Tests/Native/NativeSharpen_Test.cpp`'s harness. Cases: goldens for each adaptation on small synthetic plates; an empty matte passes through bit-exact; a full matte and an empty Sample region each raise the persistent error; a tiled render equals a whole-frame render; a render at scale 0.5 equals the full-resolution render downsampled; with the default rgba fill a second layer passes through unchanged, and with that layer added to the fill channels it receives the same copy; soft-matte blending matches `w·src + (1 − w)·fill`; Source Premultiplied round-trips a premultiplied source
  - verify: `ctest -R NativeContentBasedFill` passes
  - size: M

## Phase 674.3: GPU path

- [ ] M674.P3.T1 — Slang ContentBasedFill kernels
  - files: `Engine/Gpu/Kernels/contentbasedfill.slang` (new), `Engine/Gpu/Kernels/contentbasedfill.cmake` (new), `Engine/Nodes/Filter/ContentBasedFill.cpp` (GPU path), `Engine/Nodes/Filter/ContentBasedFill/` (GPU dispatch helper)
  - approach: port P1's algorithm stage by stage as kernels: pyramid downsample, constrained random init, jump-flood propagation with the transformed-patch cost, random search with the same stateless hash RNG, colour adaptation, voting, and NNF upsample. Seed the coarsest level from EdgeFillKit's GPU push-pull. Same parameters and the same order of operations as the CPU path, so the outputs agree within a float tolerance. Check for an abort between iterations on the host side. Register the kernels as `sharpen.cmake` does, and select the GPU path the way Sharpen does
  - verify: the kernels compile in the published natron-dev image (`tools/ci/local/syntax-check.py` for the C++ side); P3.T2's tests are the full check
  - size: L
- [ ] M674.P3.T2 — GPU parity tests
  - files: `Tests/Native/NativeContentBasedFillGpu_Test.cpp` (new)
  - approach: mirror `Tests/Native/NativeSharpenGpu_Test.cpp`, including its GL-under-Xvfb setup. Run P2.T2's synthetic plates through both paths with every adaptation on and off, and compare within a tolerance; check that an abort during a GPU solve returns promptly
  - verify: `ctest -R NativeContentBasedFillGpu` passes under the GL test runner
  - size: M

## Phase 674.4: Docs and acceptance

- [ ] M674.P4.T1 — ContentBasedFill docs page and tooltips
  - files: `Engine/Nodes/Filter/docs/ContentBasedFill.md` (new), the knob tooltips in `Engine/Nodes/Filter/ContentBasedFill.cpp`
  - approach: follow `Engine/Nodes/Filter/docs/Sharpen.md`'s layout. Explain the fill and Sample mattes, guide versus fill channels, each adaptation and what it costs, that the node always solves at full resolution, and the persistent error when there's nothing to sample. Never name other applications
  - verify: the docs page renders in the bundled docs build; every knob has a tooltip
  - size: M

**Verification gate:** `NativeContentBasedFill`, `NativeContentBasedFillGpu` and `PatchMatch` ctests pass on a remote gate with the GPU tests; 2K and 4K CPU and GPU solve timings are recorded in `## Decisions`; a UAT AppImage with its steps `.md` (fill a real plate, Sample matte, each adaptation, proxy scale, cancel by moving the matte mid-solve) is approved by the user.

## Decisions
- 2026-11-30 (user) — Multi-scale PatchMatch is the fill method: deterministic, real texture, no model download; neural fill was rejected.
- 2026-11-30 (user) — Per frame only, ever: no temporal mode, now or later.
- 2026-11-30 (user) — Fill matte plus an optional Sample matte that restricts where patches come from.
- 2026-11-30 (user) — Built on M238 - EdgePush And Edge Fill Kit's EdgeFillKit (Deps M238), not its own stages and not a member of F39 - Edge Extend Family.
- 2026-11-30 (user) — Always full resolution: the viewer shows the exact final result at any render scale, at the cost of speed.
- 2026-11-30 (user) — One parallel algorithm (jump-flood propagation, hash RNG with a Seed) on CPU and GPU, deterministic at any thread count.
- 2026-11-30 (user) — Ship Colour Adaptation, Mirror, and Rotation and Scale ranges in this milestone.
- 2026-11-30 (user) — The node is named ContentBasedFill.
- 2026-11-30 (user) — No correspondence or utility layers, including the kit's edge mask; matching runs on guide channels and the copy applies to arbitrary fill channels.
- 2026-11-30 (user) — Channel defaults: guide rgb, fill rgba.
- 2026-11-30 (user) — Nothing valid to sample is a persistent error that fails the render.
