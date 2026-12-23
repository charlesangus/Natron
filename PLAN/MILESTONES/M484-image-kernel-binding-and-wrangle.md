# M484 - Image Kernel Binding And Wrangle

A per-pixel context for M360 - Geometry Kernel Language and a text `ImageWrangle` node, on CPU and GPU. The image binding implements `KernelBinding`: layer channels as `@attr`s (`@rgba`, `@Cd`, or any layer by name), `@P`/`@ix`/`@iy`/`@res`, `@Frame`/`@Time`, sampling of the input and second inputs at any coordinate with Natron's filters, and writes to output layers. The GPU half lowers through M408 - Kernel Language GPU Backend's Slang codegen, so images stay resident. This milestone is the base for M485 - Image VOP Node.

Acceptance sketch:
- `@rgba *= ch("gain")` on a 4K plate matches a Grade node's gain within ulps, on CPU and GPU.
- Neighbour sampling (`sample(0, @P + offset)`) gives a correct box blur, and the RoI grows by the declared sample radius.
- A snippet with a builtin that has no GPU form falls back to the CPU with a warning, as M408 does.

## Scope

**In:**
- An image `KernelBinding`, the `ImageWrangle` node, and CPU and GPU runners on render tiles.
- Layer and channel binding by M39 - Layers Not Planes names.

**Out:**
- The graph front end: M485 - Image VOP Node.
- Deep and volume wrangles: none.

**Edge cases:**
- A sample radius that isn't declared: the RoI is the output rect, and out-of-RoI reads return the input's edge mode.

**Assumptions:**
- Unconfirmed: users declare the sample radius with a knob (default 0) instead of the binding inferring it from the code.

## Phase 484.1: Binding, code generation and sampling helpers

- [x] M484.P1.T1 — Add the image `KernelBinding` and its CPU runner
  - files: `Engine/Kernel/KernelBinding.h` (~57-105), `KernelParser.cpp` (~2424-2440); new `Engine/Image/ImageKernelBinding.{h,cpp}` (or beside the node; register in `Engine/CMakeLists.txt` if sources are listed); new `Tests/Native/ImageKernelBinding_Test.cpp`
  - approach: Unprefixed unknown names are float today (`knownAttributeType()`, KernelParser.cpp:269-296), so `@rgba` would be float. Add `virtual std::optional<KernelType> attributeType(name, input) const` (default empty) to `KernelBinding`, asked only when there is no prefix. Do not add `rgba` to the shared table, as that would change geometry. Follow `GeoVolumeKernelBinding.{h,cpp}` for builtins and function tables. `ImageKernelBinding` takes a layer layout per input. `@rgba` is vector4 and `@Cd` is its rgb. Any layer name takes float/vector2/vector/vector4 by channel count, matched exactly first, then with non-identifier characters read as `_`; an ambiguous match is an error. Missing layers read zero, and `@opinputN_name` is read-only. Reading or writing both `@rgba` and `@Cd` when either is written is a compile error, since they have separate registers. Builtins: `@P` (vector, full-resolution pixels, centre +0.5, z 0), `@ix @iy` (int, floor of `@P`), `@res` (vector2, full-resolution format size), `@Frame @Time`. Functions: `sample(input, P[, filter])` and `sample(input, "layer", P[, filter])` returning vector4, with input, layer and filter constant and checked in `checkLiteralArgument()`; also `ch chf chi chv chs chramp` through the public `geoKernelParameterError()`/`geoKernelReadParameter()`. The runner is a `KernelRunContext` whose item is one row, in 256-lane batches, with threads 0 (current budget). It samples with `Resampler::interpolate()` and applies the window rule in decision 4. If `Engine/Kernel/KernelCatalogue.json` exists by then, add entries for every new name.
  - verify: `ImageKernelBindingTest.RgbaIsVector4WithoutAPrefix`, `.LayerTypeFollowsItsChannelCount`, `.ANameWithDotsMatchesWithUnderscores`, `.MixingRgbaAndCdWritesIsAnError`, `.PixelCoordinatesAreFullResolutionCentres` (scales 1 and 0.5), `.SampleAtPReturnsThePixel`, `.ReadsPastTheRadiusFollowTheEdgeMode` (Black and Stretch), `.OneAndEightThreadsMatchBitForBit`; existing `GeoWrangleTest.*` stay green
  - size: L

- [x] M484.P1.T2 — Let a GPU target supply its own pixel access and per-element functions
  - files: `Engine/Kernel/KernelGpuCodegen.h` (target interface), `KernelGpuCodegen.cpp` (`addBindings` 656, `emitCall` 923-960, `assemble` 1257-1325); `Tests/KernelGpuCodegen_Test.cpp`
  - approach: `emitCall()` fails any context function that is not `eUniform` ("has no GPU form"), and `assemble()` hardwires a 1D dispatch over `data.w[c*stride+e]`. Add virtuals to `KernelGpuTarget`, defaulting to today's behaviour: extra declarations, a main head that defines the element and pixel, load and store expressions per column (binding and component), and a call-text hook for functions with `ePerElement` form, given result and argument register names plus literal arguments. Keep the `if (mask != 0)` guard, `precise` floats, uniforms at binding 1 and Status at 2. Geometry source must not change by a byte. Known lavapipe crashes: early returns inside inlined helpers, and push-constant-bounded loops that fill variable-index arrays. Emit neither.
  - verify: `KernelGpuCodegenTest.GeometrySourceIsUnchanged` (fixed expected strings for two reference snippets), `.ATargetSuppliesLoadsAndStores`, `.APerElementFunctionUsesTheTargetsCall`, `.AFunctionWithoutAFormNamesItself`; each generated source passes `compileGlsl`
  - size: L

- [x] M484.P1.T3 — Expose Natron's sampling filters as GLSL helper functions
  - files: `cmake/SlangGlslFunctions.cmake` (~20-60, 70-110); new `Engine/Gpu/Kernels/kernelimage.{slang,cmake}`; new `Tests/Native/KernelImageSampleGpu_Test.cpp`
  - approach: Wrap `resamplecore.slang` (`ResampleSource`, `kernelSample` 862, `cellPixel` 271) and `edgesample.slang` in one float4 function taking slot, view layout, position, filter, lobes, B, C and edge mode; do not copy filter maths. The CMake script accepts only a `float` result and rejects any leftover `layout(`. Add an optional `RESULT` type and a `SOURCE <buffer>` option that removes that buffer's declaration and rewrites its reads to `kImageWord(index)`. The generated shader defines `kImageWord()` as a switch over its bound inputs, selected by a global slot. Check slangc's real output before fixing the regex. `kernelnoise.cmake` must produce the same header as before.
  - verify: `KernelImageSampleGpuTest.EveryFilterMatchesInterpolate` (all `filterOptions()`, Black and Stretch, positions inside, across and outside bounds, within `ParityTolerance::resampling()` or a measured, documented bound), `.TwoSlotsReadTheirOwnBuffers`; `KernelGpuCodegenTest.FullNoiseLowersToGlsl` stays green
  - size: L

## Phase 484.2: Node on the CPU, and the GPU loop check

- [x] M484.P2.T1 — Add the `ImageWrangle` node with its CPU render
  - files: new `Engine/Nodes/Filter/ImageWrangle.{h,cpp,reg.inc}` (or the nearest 2D family directory), `ImageKernelCook.{h,cpp}`, `docs/ImageWrangle.md` (stub with `Tolerance:` line), `Gui/Resources/Images/NativeNodes/ImageWrangle.png`; new `Tests/Native/NativeImageWrangle_Test.cpp`
  - approach: `StagedImageEffect`, `OpKind::Custom`, stages MaskMix and EdgeMode, `LayerPolicy::none()`; `Engine/Nodes/Transform/STMap.{h,cpp}` is the pattern. Inputs: Source, optional Aux "Input 1" to "Input 3" (numbered as in the language), Mask. Knobs: `snippet` (multi-line, not animated), `createParameters`, `sampleRadius` "Sample Radius" (full-resolution pixels, minimum 0, default 0), and the `FilterKnobs.h` filter. If `setAsKernelCode()` has landed, call it on `snippet`. Reuse `geoWrangleCreateParameters`, `geoWrangleReadParameters` and `geoWrangleCheckParameterNames` from `GeoWrangle.h`. `ImageKernelCook` copies the shape of `GeoKernelCook` (one-entry cache, "line L, column C: message"), keyed also by layer layout. Declare written layers in `addProducedPlanes()` (EffectInstance.h:4442) and read layers in `getInputLayersRead()`. A written layer the input lacks is created with the type's channel count; unwritten channels copy the source. Run the kernel once for all of `args.outputLayers` into window-sized scratch, then `runStagesCpu()` per plane as STMap does. In `getRegionsOfInterest()`, radius 0 keeps the render window; otherwise grow every sampled input by the radius plus `filterRoIExpansion()` pixels at render scale, converted to canonical with the pixel aspect. Set `setIsFrameVarying(true)` when the program reads time. A blank snippet routes to Source. A compile error posts `eMessageTypeError` and fails the render.
  - verify: `NativeImageWrangleTest.Identity` (`expectNativeIdentity`), `.GainMatchesGradeOn4K` (synthetic 4096x2160, `@rgba *= ch("gain")` against Grade with all channels on, `arithmetic()`), `.SampleLoopIsABoxBlur` (against a direct sum), `.RoIGrowsByTheRadius` (mip 0 and 1), `.ZeroRadiusKeepsTheRoIAndUsesTheEdgeMode`, `.TilesMatchTheWholeFrame`, `.WritesANamedLayer`, `.ReadsASecondInput`, `.MaskAndMixBlend`, `.CompileErrorNamesLineAndColumn`, `.CreateParametersAddsGain`, `.NoUnplannedPulls`; `NativePluginList_Test` green
  - size: L

- [x] M484.P2.T2 — Let a region member reject its GPU result after the device finishes
  - files: `Engine/Nodes/Image/GpuRender.h` (`GpuRenderArgs`, 419-473), `Engine/GpuRegionTask.cpp` (`renderGpu` calls at 2641 and 3494; segment waits near 2751-2774; strip waits near 3848), `Engine/Nodes/README.md` (GPU section, 1497+); new `Tests/Native/GpuRegionVerdict_Test.cpp`
  - approach: Runaway loops are cut off by a jump budget and flagged in the Status buffer, but a region member has no way to read that back, so a cut-off image would be shown as good. Add a callback list to `GpuRenderArgs`: a member registers a small status buffer and a reason. Copy it to host memory in the same submission, and check it after the region's existing wait, before any output reaches the store or another region. A set flag uses the existing whole-region CPU fallback with that reason in `RenderStats`. Add no extra device wait, and no cost when nothing is registered. Cover whole and strip runs, aborts and device loss.
  - verify: `GpuRegionVerdictTest.ARejectedMemberRendersOnTheCpu` (test effect; pixels equal the CPU frame, reason in `cpuFallbackReasons`), `.AStripRunIsRejectedToo`, `.AnAcceptedMemberStaysOnTheGpu`, `.AnAbortedFrameReportsNoFallback`
  - size: L

## Phase 484.3: GPU render, fallback, docs and GUI

- [x] M484.P3.T1 — Render `ImageWrangle` on the GPU
  - files: `ImageWrangle.{h,cpp}`; new `ImageKernelGpu.{h,cpp}` beside it; new `Tests/Native/NativeImageWrangleGpu_Test.cpp`
  - approach: Uses the P1.T2 hooks, P1.T3 helpers and P2.T2 check. An image `KernelGpuTarget` loads and stores interleaved floats from the `GpuImageView`s (offset, bounds, `rowStrideFloats`). `canRenderOpOnGpu()` uses only the compiled plan, settings and query. Name layers through `getOpGpuInputLayer()` and `getGpuExtraInputLayers()`; `getOpGpuInputRoI()` must match the CPU growth. `renderOpGpu()` calls `context.runtimeKernel()`, dispatches row bands with `chargeWork()`, and sizes work and jump budget as `batching()` does (GeoKernelGpuRunner.cpp:120-143). Write to scratch, then `recordStagesGpuFinish()`; write straight to the output only when no stage applies. Each plane is its own member and stores only that plane. `gpuWeight` scales with instruction count (16 per Point weight, as geometry does), with loops Heavy. No timing-based placement.
  - verify: with `renderEndToEnd()` on lavapipe: `NativeImageWrangleGpuTest.GainMatchesGradeAndTheCpu`, `.SampleLoopMatchesTheCpu`, `.EveryFilterMatchesTheCpu`, `.NamedLayersAndSecondInputsMatch`, `.MaskAndMixMatch`, `.StripsMatchTheWholeFrame`, `.HalfScaleMatches`, `.ARunawayLoopIsRejected`; each asserts `ranInRegion` except the last; run under `GpuPoolPoisonScope`
  - size: L

- [x] M484.P3.T2 — Warn on the node when a snippet runs on the CPU
  - files: `ImageWrangle.cpp`, `ImageKernelCook.{h,cpp}`; `Tests/Native/NativeImageWrangleGpu_Test.cpp`
  - approach: Follow `GeoWrangle`: `eMessageTypeInfo`, "Ran on the CPU: " plus the reason, cleared on a clean run, and no message when no GPU is available. The reason comes from `KernelGpuPlan::cpuOnlyReason` (`chramp`, for example, has no GPU form) or from the driver's compiler. For the latter, try `runtimeKernel()` in `prepareOpGpu()` through `GpuPrepareArgs::newComputeContext`, cache a real rejection in the cook, and return failed so the region falls back; later frames then refuse in `canRenderOpOnGpu()`. Do not cache device loss or out-of-memory. The message depends on the snippet, not the tile, so parallel tiles cannot make it flicker.
  - verify: `NativeImageWrangleGpuTest.ChrampRunsOnTheCpuAndSaysWhy` (pixels equal the CPU, message names `chramp`), `.ACompilerRejectionIsReportedOnce`, `.FixingTheSnippetClearsTheMessage`, `.NoMessageWithoutAGpu`
  - size: M

- [x] M484.P3.T3 — Write the node documentation
  - files: `docs/ImageWrangle.md`; `Engine/CMakeLists.txt` (~236, beside `GeoWrangle.md`); `Tests/Native/NativeImageWrangle_Test.cpp`
  - approach: Follow `Engine/Nodes/Geometry/docs/GeoWrangle.md`. Cover inputs, knobs, `@` names and types, layer-name matching, pixel coordinates, `sample()` and filters, Sample Radius with its zero case, writing layers, what runs on the CPU, gain and box-blur examples, and the tolerance table with measured GPU bounds. Name no other application.
  - verify: `NativeImageWrangleTest.TheHelpPageCarriesTheBundledReference` (as in `GeoWrangle_Test.cpp:218`), `.DocumentedExamplesCompile`
  - size: M

- [x] M484.P3.T4 — Check the snippet editor in the GUI
  - files: new `Tests/gui/m484_image_wrangle.py`
  - approach: Use the `guitest` helpers as `Tests/gui/m627_geometry_cook_error.py` does, at 1920x1080. Build Constant -> ImageWrangle -> Viewer. Type a multi-line gain snippet into the panel's editor widget, press Create Parameters, change `gain`, break the snippet, fix it, then use `chramp`.
  - verify: the script exits 0 after checking that newlines survive, a "Gain" control appears, the viewer pixel follows it, the error shows line and column and then clears, and undo removes the parameter; if a GPU is present, the CPU warning shows. One screenshot per state for sign-off.
  - size: M


**Verification gate:** one build per phase; full ctest including `ImageKernelBindingTest`, `KernelGpuCodegenTest`, `KernelImageSampleGpuTest`, `GpuRegionVerdictTest`, `NativeImageWrangle*`, `GeoWrangle*` and `NativePluginList_Test`, with GPU tests on lavapipe; `Tests/gui/m484_image_wrangle.py` and `m627_geometry_cook_error.py` through a `--gui` gate; user sign-off on the screenshots.

## Decisions

- 2026-12-21 — Elaborated after the claim (M408 - Kernel Language GPU Backend done, F15 - Native Geometry landed). Design: 1. GLSL generation with build-time slangc helpers: follows M408, and keeps one source for the filter maths. 2. A type hook on the binding, not a table entry: layer types depend on the input, and geometry stays unchanged. 3. `@P`, `@ix`, `@iy`, `@res` and the radius are in full-resolution pixels: proxy and full renders then agree. 4. Reads are limited per pixel to the declared radius, and beyond it follow the edge mode (Black gives black, Stretch the nearest allowed position); at radius 0 an in-window read is the unfiltered pixel. This narrows the Scope's "out-of-RoI" from the tile to the pixel, because otherwise results would change at tile edges. 5. The code picks the layers, so there is no layer knob. 6. Loops run on the GPU behind a post-run check: box blurs need them, and refusing them, as the particle solver does (`geoKernelResidentProblem()`), would leave the main use on the CPU. 7. Three extra inputs: room for lookups at fixed, simple numbering.
- 2026-12-21 — Sample Radius is a knob, default 0, with the zero case in its tooltip. PM default on the consultant's recommendation, not confirmed by the user: inference only works for constant offsets.
- 2026-12-21 — Overlap recheck: P1.T2 and P1.T3 change code that M483 - Particle Kernel Graph Node's unmerged branch rewrites (`cmake/SlangGlslFunctions.cmake`, `KernelGpuCodegen.cpp` `assemble()`/`emitCoreCall`). No other doing row conflicts. The branch is therefore stacked on milestone/m483-particle-kernel-graph-node and cannot merge before it; line numbers in the briefs were taken on main.
- 2026-12-21 — Gate 5 green on 4d21acaf2b (run 50887951228): 1514 tests, GPU tests on llvmpipe, `m484_image_wrangle.py` 51 of 51. PR #751, based on M483 - Particle Kernel Graph Node's branch. No hardware GPU has run it.
- 2026-12-21 — Review round 1 (Codex, PR #751): 4 findings, all fixed in 436de3ca0b; gate 6 green (1514 tests, GUI 51 of 51).
- 2026-12-21 — (user) ImageWrangle screenshots approved. Merges once M483 - Particle Kernel Graph Node passes UAT and lands.
- 2026-12-23 — Merged into main as 93424c738d (PR #751; PR CI 51171120205 green after merging main).
