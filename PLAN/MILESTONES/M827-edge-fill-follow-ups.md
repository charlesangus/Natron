# M827 - Edge Fill Follow-ups

Three follow-ups that F39 - Edge Extend Family's PR reviews deferred, taken in one milestone after the Feature lands because they all edit the same six fill nodes (EdgePush, EdgeClamp, EdgeSmear, EdgePushVector, EdgeDistort and EdgeDetail) and their Slang kernels, and so would otherwise force three rebase rounds. Origin: inbox entries of 2026-12-07T01:30:00Z (review of M595 - Native EdgeDetail, PR #603, finding 6), 2026-12-07T08:30:00Z (F39 PR #606 review, finding 2) and 2026-12-07T08:31:00Z (finding 9). The phases run in that order: the shared kernel helpers first (a pure refactor that makes the later kernel edits land in one place), then the GPU edge mask for the four nodes M756 - EdgePush GPU Edge Mask did not cover, then pixel-aspect-correct sizes, which changes output on anamorphic plates.

This milestone starts after F39 - Edge Extend Family is merged to main. The scouting below was done on `feature/f39-edge-extend-family` (head f5d393bae1), where the nodes live; re-run the freshness check (PLAN-FORMAT 5a) against main once F39 has landed.

## Scope

**In:**
- One shared Slang module for `kAlphaEpsilon` and `straightColour`, imported by the six fill kernels (`Engine/Gpu/Kernels/edgeclamp.slang`, `edgedetail.slang`, `edgedistort.slang`, `edgepush.slang`, `edgepushvector.slang`, `edgesmear.slang`), each now carrying its own copy.
- An `edge.mask` plane rendered on the GPU by EdgeClamp, EdgeSmear, EdgePushVector and EdgeDistort, through `StagedImageEffect::opPassesSourceLayer` and `EdgeFillKit::recordEdgeMaskGpu`, as EdgePush does since M756 - EdgePush GPU Edge Mask, with CPU/GPU mask-plane parity tests for each.
- Every size knob of the six fill nodes scaled by the input's pixel aspect ratio on CPU and GPU, tested on a 2:1 plate.

**Out:**
- The nearest-seed distance metric the fill nodes search with. This milestone scales the sizes (erode, smoothing, push length, blurs, amount); it does not make the seed search anisotropic.
- EdgeBlur, EdgeDetect and EdgeSample, which already handle pixel aspect in their own paths.
- Backward compatibility: anamorphic projects render differently after Phase 827.3, and no legacy-value import or legacy fixture is added.

**Edge cases:**
- At a pixel aspect ratio of 1 every output is bit-identical to before Phase 827.3: the existing goldens and parity references stay unchanged, and a diff there is a defect.
- A non-finite or non-positive pixel aspect ratio falls back to 1, as `EdgeDistort` does today for its `aspect` (`Engine/Nodes/Filter/EdgeDistort.cpp` ~764).
- A fill node whose Edge Mask Layer points at a layer other than `edge.mask` keeps rendering that plane as the node's normal output; Phase 827.2 changes only which device renders the `edge.mask` plane.

**Assumptions:**
- F39 reaches main with the shape scouted here: `EdgeFillKit::recordEdgeMaskGpu` (`Engine/Nodes/Filter/EdgeFillKit.h` ~596), `EdgeFillKit::inputColourLayer`, `EdgeFillKnobs::isEdgeMaskPlane`, and `EdgePush::opPassesSourceLayer` (`Engine/Nodes/Filter/EdgePush.cpp` ~741).
- On the F39 branch the erode radius (`EdgeFillKit::erodeRadii`, `EdgeFillKit.cpp` ~610), EdgeDistort's amount and blur (`EdgeDistort.cpp` ~749-755) and EdgeDetail's size (`EdgeDetail.cpp` ~718-725) already divide the horizontal size by the pixel aspect ratio. The inbox entry says the sizes ignore it; the task in 827.3 audits which knobs actually still do. From the scouting, EdgeClamp's smoothing (`EdgeClamp::smoothingPixels`, ~678, x scale only) and EdgePushVector's length, matte blur and vector blur (`EdgePushVectorOp::settings`, ~706, x scale only) are the visible gaps.
- The GPU parity tests skip where no Vulkan device exists and run in the published CI image, so the GPU legs of the remote gate are what verifies them.

## Phase 827.1: Shared fill-kernel helpers

- [ ] M827.P1.T1 — Add the shared `kAlphaEpsilon` and `straightColour` to the kit's Slang module
  - files: `Engine/Gpu/Kernels/edgefillkit.slang`
  - approach: edgefillkit.slang is the kit's stage module, declares no shader parameters (so importing it takes on no bindings) and is already imported by `edgedetail.slang`. Add `public static const float kAlphaEpsilon = 1e-6;` and a `public float straightColour(float colour, float alpha, bool premultiplied)` that returns `(premultiplied && alpha > kAlphaEpsilon) ? (colour / alpha) : colour`, the expression every kernel uses today and `EdgeFillKit::straightColour` (`EdgeFillKit.h` ~498) mirrors on the CPU. Keep the division exactly as written: the kernels rely on it rounding as the CPU does. Check `exactdivide.slang`'s `public` convention for module exports and follow it. Point the header comment at `EdgeFillKit::kAlphaEpsilon`.
  - verify: `NativeEdgeDetailGpu` and `NativeEdgeFillKitGpu` parity tests (`Tests/Native/NativeEdgeDetailGpu_Test.cpp`, `NativeEdgeFillKitGpu_Test.cpp`) stay green in the remote gate's GPU legs; every kernel still compiles.
  - size: S

- [ ] M827.P1.T2 — Make the six fill kernels import the shared helpers and drop their copies
  - files: `Engine/Gpu/Kernels/edgeclamp.slang` (~73-100), `edgedetail.slang` (~69-94), `edgedistort.slang` (~90-103), `edgepush.slang` (~76-103), `edgepushvector.slang` (~65-94), `edgesmear.slang` (~66-93)
  - approach: add `import edgefillkit;` where missing (edgeclamp, edgedistort, edgepush, edgepushvector and edgesmear import other modules only) and delete each local `kAlphaEpsilon` and `straightColour`. The local versions differ in how they read the premultiplied flag (a params flag bit in edgeclamp, edgedistort, edgepush and edgesmear, a bool argument in edgedetail and edgepushvector), so each call site passes `(params.flags & kXxxFlagSourcePremultiplied) != 0u` as the third argument, or hoists it once per pixel. edgepushvector's version also folds in the weight multiply (`precise float straight = ...`, ~94); keep that multiply at the call site, in the same order, with `precise` kept. Check that no name collides with a symbol the six kernels already define, and that edgesample.slang and the other imports do not define a second `kAlphaEpsilon`.
  - verify: a grep of `Engine/Gpu/Kernels` finds `kAlphaEpsilon` and `straightColour` defined only in `edgefillkit.slang`; the six parity tests (`NativeEdgePushGpu`, `NativeEdgeClampGpu`, `NativeEdgeSmearGpu`, `NativeEdgePushVectorGpu`, `NativeEdgeDistortGpu`, `NativeEdgeDetailGpu`, all in `Tests/Native/`) pass with no golden re-recorded, in the remote gate's GPU legs.
  - size: M

**Phase 827.1 gate:** a remote gate with the six GPU parity suites and the CPU suites of the same nodes, zero FAILED lines; no golden or parity reference changed in the diff.

## Phase 827.2: Edge mask on the GPU for every fill node

- [ ] M827.P2.T1 — Lift EdgePush's mask-plane hook and eligibility test into EdgeFillKit
  - files: `Engine/Nodes/Filter/EdgeFillKit.h`, `Engine/Nodes/Filter/EdgeFillKit.cpp`, `Engine/Nodes/Filter/EdgePush.cpp` (`opPassesSourceLayer` ~741, `gpuAccepts` ~630-640)
  - approach: EdgePush's `opPassesSourceLayer` resolves the source's colour layer when the plane asked for is the edge-mask plane and requires four components, and its `gpuAccepts` admits a non-colour plane only when `isEdgeMaskPlane` is true. Move both into two kit functions (for example `EdgeFillKit::maskPlaneSourceLayer(effect, sourceInput, knobs, plane, time, view, layer)` and `EdgeFillKit::gpuAcceptsPlane(...)`) that all five GPU-rendering nodes call, and have EdgePush call them. Behaviour of EdgePush does not change. The hook stays a thin override per node, since `opPassesSourceLayer` is a virtual on the node class (`StagedImageEffect.h` ~510).
  - verify: the EdgePush GPU suite (`Tests/Native/NativeEdgePushGpu_Test.cpp`, including `MaskPlaneMatchesTheCpu`, `MaskPlaneWithFewerProcessedChannels`, `MaskPlaneIsZeroOutsideTheExtent` and `EligibilityFollowsTheErosionAndThePlane`) passes unchanged.
  - size: M

- [ ] M827.P2.T2 — EdgeClamp: edge mask on the GPU
  - files: `Engine/Nodes/Filter/EdgeClamp.cpp` (`gpuAccepts` ~556-560, `list.gpu` ~571, `opPassesInputLayer` ~644, CPU mask path ~728 and ~811), `Engine/Nodes/Filter/EdgeClamp.h`, `Tests/Native/NativeEdgeClampGpu_Test.cpp`
  - approach: add the `opPassesSourceLayer` override through the T1 helper, relax `gpuAccepts` to admit the edge-mask plane, and add `recordEdgeClampMaskGpu` modelled on `recordEdgePushMaskGpu` (`EdgePush.cpp` ~399-439): when the extent or source is empty, record zeros through `recordEdgeMaskGpu` with a one-float scratch weights buffer; otherwise `recordWeightsGpu` over the fill extent with the node's erode radii and matte, a `computeBarrier`, then `recordEdgeMaskGpu` into the plane. Route `list.gpu` on `io.plane.isColorLayer()` as EdgePush does. The mask is neither mixed nor limited to the processed channels, matching the CPU's `writeEdgeMaskPlanes`. Add mask-plane tests mirroring EdgePush's: matches the CPU, fewer processed channels, zero outside the extent, window outside the extent records zero, the mask ignores the Mask input and mix, and a four-channel mask layer; update the eligibility test.
  - verify: the new `NativeEdgeClampGpu` mask-plane tests and the whole suite pass in the remote gate's GPU legs; the mask plane takes the GPU path (the eligibility test asserts it).
  - size: M

- [ ] M827.P2.T3 — EdgeSmear: edge mask on the GPU
  - files: `Engine/Nodes/Filter/EdgeSmear.cpp` (`gpuAccepts` ~557-561, `list.gpu` ~574, `opPassesInputLayer` ~670, CPU mask path ~747 and ~834), `Engine/Nodes/Filter/EdgeSmear.h`, `Tests/Native/NativeEdgeSmearGpu_Test.cpp`
  - approach: as M827.P2.T2 for EdgeSmear. The weights depend only on the matte, erode and softness, not on the smear filter or clamp option, so the recorder is the same shape.
  - verify: the new `NativeEdgeSmearGpu` mask-plane tests and the whole suite pass in the remote gate's GPU legs.
  - size: M

- [ ] M827.P2.T4 — EdgePushVector: edge mask on the GPU
  - files: `Engine/Nodes/Filter/EdgePushVector.cpp` (`gpuAccepts` ~760-764, `list.gpu` ~775, `opPassesInputLayer` ~850, CPU mask path ~925 and ~977), `Engine/Nodes/Filter/EdgePushVector.h`, `Tests/Native/NativeEdgePushVectorGpu_Test.cpp`
  - approach: as M827.P2.T2 for EdgePushVector. Its GPU eligibility also depends on the vector halo (`EdgePushVectorOp::halo`, ~718); the mask needs no halo, so check that the mask plane's region of interest and window are the plain output window and not widened by it.
  - verify: the new `NativeEdgePushVectorGpu` mask-plane tests and the whole suite pass in the remote gate's GPU legs.
  - size: M

- [ ] M827.P2.T5 — EdgeDistort: edge mask on the GPU
  - files: `Engine/Nodes/Filter/EdgeDistort.cpp` (`gpuAccepts` ~800-804, `list.gpu` ~827, `opPassesInputLayer` ~935, CPU mask path ~997 and ~1094), `Engine/Nodes/Filter/EdgeDistort.h`, `Tests/Native/NativeEdgeDistortGpu_Test.cpp`
  - approach: as M827.P2.T2 for EdgeDistort, which has two image inputs besides the matte (the optional vector input is read through `opPassesInputLayer(inputNb)`), so `opPassesSourceLayer` resolves only the Source. Read the CPU path at ~1094 first: it writes the mask from `solid` over the node's `domain` (not the render window), so the recorder's window and `valid` rect must be that domain, and the plate/vector inputs play no part in the mask.
  - verify: the new `NativeEdgeDistortGpu` mask-plane tests and the whole suite pass in the remote gate's GPU legs.
  - size: M

**Phase 827.2 gate:** a remote gate with the five node GPU parity suites plus `NativeEdgeFillKitGpu`, zero FAILED lines; a GUI or script render of each node with the default Edge Mask Layer (`edge.mask`) shows the mask plane on the GPU path in the render stats.

## Phase 827.3: Pixel-aspect-correct sizes

- [ ] M827.P3.T1 — Audit every size knob of the six fill nodes against the pixel aspect ratio
  - files: `Engine/Nodes/Filter/EdgeFillKit.cpp`, `EdgeClamp.cpp`, `EdgeSmear.cpp`, `EdgePush.cpp`, `EdgePushVector.cpp`, `EdgeDistort.cpp`, `EdgeDetail.cpp`, `Engine/Gpu/Kernels/edge*.slang`, and the milestone's `## Decisions`
  - approach: list each size knob (erode, smoothing, push length, matte blur, vector blur, distort amount and blur, detail size, the halo and region-of-interest growth derived from them) and mark for each of the CPU path and the GPU path whether it is scaled by `1 / par` horizontally. Known from the scouting: erode, EdgeDistort amount and blur, and EdgeDetail size are scaled; EdgeClamp smoothing and the three EdgePushVector sizes are not. Record the list and the rule in `## Decisions`: a size knob is in canonical pixel units of the image's height, and the horizontal count of pixels is `size / par`, as `erodeRadii` already does. Confirm the halo and region of interest use the same per-axis radii as the kernels, so a tile never reads short of what the kernel samples. No code changes in this task.
  - verify: the Decisions entry names each knob and its status; T3, T4 and T5 cover exactly the knobs it marks unscaled.
  - size: M

- [ ] M827.P3.T2 — Give the kit one per-axis size helper
  - files: `Engine/Nodes/Filter/EdgeFillKit.h` (~356), `Engine/Nodes/Filter/EdgeFillKit.cpp` (~610)
  - approach: generalise `erodeRadii` into `EdgeFillKit::axisSizes(double size, const RenderScale& scale, double par, double* sizeX, double* sizeY)`, treating a non-finite or non-positive `par` as 1, and implement `erodeRadii` through it. At a pixel aspect ratio of 1 the result is bit-identical to today's (`rs.x * (size / 1.)` equals `rs.x * size`). The nodes that compute their own `rs.x * (x / par)` (`EdgeDistort.cpp` ~752-755, `EdgeDetail.cpp` ~724-725) switch to the helper only where that is a pure refactor.
  - verify: a unit test in `Tests/Native/NativeEdgeFillKit_Test.cpp` checks the helper at par 1, 2, 0.5, 0, NaN and a render scale of 0.5; the EdgeFillKit, EdgeDistort and EdgeDetail CPU and GPU suites stay green with no golden changed.
  - size: M

- [ ] M827.P3.T3 — EdgeClamp: scale the smoothing per axis, CPU and GPU
  - files: `Engine/Nodes/Filter/EdgeClamp.cpp` (`smoothingPixels` ~676, uses at ~567 and ~752, the `EdgeClampGpuParams` block ~202-228), `Engine/Nodes/Filter/EdgeClampMath.h`, `Engine/Gpu/Kernels/edgeclamp.slang` (`smoothing` ~32, `smoothingRadius` ~160), `Tests/Native/NativeEdgeClamp_Test.cpp`, `Tests/Native/NativeEdgeClampGpu_Test.cpp`
  - approach: the smoothing is a Gaussian along the rows, then along the columns, with a radius `min(smoothing, distance) / sqrt(2)`. Scale it by `1 / par` for the row pass (x) and leave the column pass at the plain scale, giving the row and column passes their own value in the parameter block (the struct is `static_assert`ed to 96 bytes; keep its layout rule and update both the struct and the Slang mirror). Decide and record in Decisions how the distance cap applies per axis (the distance to the seed is a pixel count; the horizontal cap is the distance itself, as the seed search is out of scope). Keep the CPU and GPU arithmetic in the same order so parity stays exact. Update the node's doc (`Engine/Nodes/Filter/docs/EdgeClamp.md`) in one sentence.
  - verify: at par 1 every existing EdgeClamp golden and parity test is unchanged; at par 2 a test renders a plate with a known edge and checks the smoothing width in x is half that in y on the CPU and that the GPU matches the CPU.
  - size: M

- [ ] M827.P3.T4 — EdgePushVector: scale the push length and blurs per axis, CPU and GPU
  - files: `Engine/Nodes/Filter/EdgePushVector.cpp` (`settings` ~702-715, `halo` ~718, ~839-840), `Engine/Nodes/Filter/EdgePushVector.h` (`Settings`, ~122-125), `Engine/Gpu/Kernels/edgepushvector.slang` (`length` ~43, `withinLength` ~174, the segment at ~201-207), `Tests/Native/NativeEdgePushVector_Test.cpp`, `Tests/Native/NativeEdgePushVectorGpu_Test.cpp`
  - approach: `length`, `matteBlur` and `vectorBlur` currently take the x render scale only. Turn each into an x and a y value through `axisSizes`. The push walks along a direction in image space, so its segment becomes `(dx, dy) = (lengthX * gx / len, lengthY * gy / len)` and the within-length test becomes an ellipse test, `ox*ox/lx^2 + oy*oy/ly^2 <= 1`, in both the CPU walk and the kernel; the two blurs use per-axis sigmas as EdgeDistort does. Grow the halo (an integer) from the larger axis so a tile never reads short. Recompute whatever in the kernel assumes a circular length. Update the node doc in one sentence.
  - verify: at par 1 the existing goldens and parity tests are unchanged; at par 2 a vertical and a horizontal edge are pushed the same physical distance (in x half as many pixels) on the CPU, and the GPU matches the CPU.
  - size: L

- [ ] M827.P3.T5 — Pixel-aspect sweep over the six fill nodes on a 2:1 plate
  - files: `Tests/Native/NativeEdgeFillKit_Test.cpp` (or a new `Tests/Native/NativeEdgeFillPixelAspect_Test.cpp`), `Tests/Native/NativeEdge*Gpu_Test.cpp`, the node docs under `Engine/Nodes/Filter/docs/`
  - approach: one parameterised test (INSTANTIATE_TEST_CASE_P over the six nodes) renders a synthetic half-float plate of at most 256 px with a pixel aspect ratio of 2 and a symmetric feature, setting each node's size knobs to a value that makes the effect visible, and checks that the horizontal extent of the effect is `1 / par` of the vertical on the CPU, and that the GPU matches the CPU within the existing parity tolerance. Use the same render at par 1 as the control. Add a sentence to each node doc that sizes are in the image's height in pixels and follow the pixel aspect ratio horizontally.
  - verify: the sweep passes on the CPU and in the remote gate's GPU legs with zero FAILED lines.
  - size: M

**Verification gate:** a full remote gate (`build.sh --tests`, GPU legs included) that stays green with zero FAILED lines; the six CPU and six GPU edge-fill suites with no golden or parity reference changed (any diff at par 1 is a defect); the 2:1 sweep passes; PR CI (debug, release) green.

## Decisions

- 2026-12-07 — The nearest-seed distance search stays isotropic; only size knobs scale by the pixel aspect ratio (user OK, 2026-12-07).
