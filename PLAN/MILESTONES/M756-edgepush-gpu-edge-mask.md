# M756 - EdgePush GPU Edge Mask

EdgePush renders its colour on the GPU, but its Edge Mask Layer still renders on the CPU: a GPU query
for the mask plane reads the source input in that same plane, which upstream never produces, so
`EdgeFillKit::recordEdgeMaskGpu` (written in M238 - EdgePush And Edge Fill Kit but never called) has no
source colour or alpha to read, and `EdgePushOp::passes()`' `gpuAccepts` refuses every non-colour plane.
A mask-enabled render therefore downloads the source and runs a whole-extent CPU fill for the mask. This
milestone lets a Passes op in `StagedImageEffect` read the source's colour layer for a non-colour output
plane, generally enough that the other F39 - Edge Extend Family nodes (EdgeClamp, EdgeSmear and later
ones built on `EdgeFillKit`) reuse it, then routes EdgePush's mask through the GPU. Requested by
natron-executor-6 during M238.P2.T2 (inbox 2026-12-03T09:30). Work happens on the Feature branch
`feature/f39-edge-extend-family` (epic E3, member of F39 - Edge Extend Family).

## Scope

**In:**
- A `StagedImageEffect` hook for Passes ops: the layer the source input is read in for a given output plane (default: the plane itself, as today), used by `getGpuInputLayer` for the source input, with the GPU pass executor accepting a source whose component count differs from the output plane's.
- The output plane carried to the op's GPU recorder (`PassGpuIO`) so one recorder can tell a colour render from a mask render.
- For such a plane, no MaskMix / PassThroughUnprocessed finish against the source (the source is in a different layer); the op writes the plane whole, as EdgePush's CPU `renderOp` does through `EdgeFillKit::writeEdgeMaskPlane`.
- EdgePush: `gpuAccepts` admits the edge-mask plane; its recorder computes the weights (`recordWeightsGpu`) and writes the mask with `recordEdgeMaskGpu`.
- CPU/GPU parity tests for the mask plane, and an update of the eligibility test that currently expects the mask plane to be refused.

**Out:**
- EdgeClamp, EdgeSmear and other F39 nodes: they do not exist on the branch yet; their own milestones adopt the hook.
- Sharing one weights computation between the colour and mask planes of the same render (each plane's GPU task records its own); a possible later optimisation.
- Non-Passes op kinds (Point, Composite, Custom): unchanged.

**Edge cases:**
- Mask layer selected but colour channels not all processed: the mask still renders (CPU writes it regardless of `fourChannels`); the GPU path must match.
- Erode past `canErodeOnGpu`, or a fill extent past `kGpuMaxSide` / the scratch budget: the mask plane falls back to the CPU, same as colour.
- Region outside the fill extent or no source frame: the mask is 0 there (`writeEdgeMaskPlane` with an empty extent).
- Mask plane with 1 component and with 4 (a custom layer may have several channels): every channel gets the mask (`recordEdgeMaskGpu` writes every channel of dst).
- The node's own Mask input and Mix: the CPU path writes the edge mask without mixing; the GPU must not apply them either.

**Assumptions:**
- A GPU region task renders one plane at a time (`GpuQuery::plane`); the colour and mask planes of one request become two tasks.
- `recordPassesGpu`'s `isUsableGpuView(src, nComps)` check is the only place that ties the source's component count to the output's.

## Decisions

- 2026-12-04 — Hook on `StagedImageEffect`, not EdgePush-only (planner, per the request): the other F39 nodes share `EdgeFillKit` and hit the same limit; a per-node `getOpGpuInputLayer` would mean switching each of them to a Custom op.

## Phase 756.1: Source colour layer for a non-colour plane

- [x] M756.P1.T1 — Passes ops can read the source's colour layer for another output plane
  - files: `Engine/Nodes/Image/StagedImageEffect.h` (beside `opPassesInputLayer` ~484-502), `Engine/Nodes/Image/StagedImageEffect.cpp` (`getGpuInputLayer` ~247-272, `canRenderOnGpu` ~187, the record call ~356), `Engine/Nodes/Image/PassExecutor.h` (`PassGpuIO` ~435-463), `Engine/Nodes/Image/PassExecutor.cpp` (`canRecordPassesGpu` ~1393, `recordPassesGpu` ~1413-1595: the `isUsableGpuView(src, nComps)` check ~1426 and the finish ~1450-1510), `Tests/Native/` (a new or existing Passes-executor test file, e.g. beside `Tests/Native/NativeGpuCapability_Test.cpp`)
  - approach: add a virtual `opPassesSourceLayer(const ImageLayerDesc& plane, double time, ViewIdx view, ImageLayerDesc* layer) const` (default: `*layer = plane`, return true). In `getGpuInputLayer`, for a Passes op's source input, use it instead of `stageGpuInputLayer`'s plane (the mask input keeps its own rule). In `recordPassesGpu`, when the source layer differs from the output plane, check the source view against its own component count, set new `PassGpuIO` fields `plane` (the output plane) and `sourceNComps`, and skip the finish stages (no MaskMix, no passthrough of unprocessed channels: they would read a different layer); leave every other op and plane on today's path bit for bit. Set `io.plane` on every call so recorders can branch on it.
  - verify: a test Passes op whose hook maps a custom one-channel plane to RGBA and whose recorder writes the source alpha into the output: rendering that plane on the GPU gives the source alpha, `canRenderOnGpu` accepts it, and a colour-plane render of the same op is unchanged; existing `NativeEdgePushGpu*`, `NativeGpuCapability*` and other Passes-op GPU tests pass.
  - size: L

## Phase 756.2: EdgePush edge mask on the GPU

- [x] M756.P2.T1 — Route EdgePush's edge-mask plane through recordEdgeMaskGpu
  - files: `Engine/Nodes/Filter/EdgePush.h` (~247-301), `Engine/Nodes/Filter/EdgePush.cpp` (`EdgePushOp::passes` `gpuAccepts` ~676-688 and `list.gpu` ~694, `recordEdgePushGpu` ~429-556, `addProducedPlanes` ~743), `Engine/Nodes/Filter/EdgeFillKit.cpp` (`recordEdgeMaskGpu` ~1125, `resolveEdgeMaskLayer` ~193), `Tests/Native/NativeEdgePushGpu_Test.cpp`
  - approach: override `opPassesSourceLayer` on EdgePush: for the plane `resolveEdgeMaskLayer` returns, read the source in its colour layer (RGBA). `gpuAccepts` admits that plane under the same erosion / extent / scratch limits as colour. In the recorder, when `io.plane` is the mask plane: record `recordWeightsGpu` over the whole fill extent exactly as the colour path does (~495-503), then `recordEdgeMaskGpu(ctx, extent, *weights, io.source, kAlphaPlane, sourceFrame, io.filtered or the output view, io.output)`, matching the CPU's `writeEdgeMaskPlane(dst, args.roi, valid, extent, weights, maskSource)` (~958), including the all-zero case outside the extent or without a source frame (~850). Do not add a CPU fallback for the mask inside the GPU recorder.
  - verify: in `NativeEdgePushGpu_Test.cpp`, change `EligibilityFollowsTheErosionAndThePlane` (~205-243) so the mask plane is accepted when supported (and refused past the erosion limit); add `MaskPlaneMatchesTheCpu` (mask layer rendered via an end-to-end render that reads the mask plane, e.g. a Shuffle of the mask layer into RGBA downstream, every matte option and both fill extents, `gpuTasksPerNode` counts the mask task, CPU and GPU match within `kTolerance`) and `MaskPlaneWithFewerProcessedChannels`; `MatchesTheCpuWithAnEdgeMaskLayer` (~371) and all `NativeEdgePush*` tests keep passing.
  - size: M

- [x] M756.P2.T2 — Document the hook for the Edge Extend Family
  - files: `Engine/Nodes/Filter/EdgeFillKit.h` (the `recordEdgeMaskGpu` comment ~452-466), `Engine/Nodes/Filter/docs/EdgePush.md` (the parity table row ~69 says "the edge mask plane renders on the CPU")
  - approach: state in `EdgeFillKit.h` that a node producing the edge-mask plane maps it to the source's colour layer with `opPassesSourceLayer` and records it with `recordEdgeMaskGpu`, so the next F39 node follows EdgePush. Change the EdgePush doc's parity row (~69) to say the edge mask plane is held to the CPU at `kTolerance` too. No other application names.
  - verify: `git grep -n "renders on the CPU" Engine/Nodes/Filter/docs/EdgePush.md` is empty; the comment references the hook by its real name.
  - size: M

**Verification gate:** the branch builds; ctest `NativeEdgePush*`, `NativeEdgePushGpu*`, `NativeEdgeFillKit*`, `NativeGpuCapability*` and the new Passes-executor test pass; PR CI green against `feature/f39-edge-extend-family`; `Tests/gui/m238_edgepush.py` still passes in a remote `--gui` gate.
- 2026-12-07 — CPU and GPU share one colour-layer choice (`sourceColourLayer`; `inputColourLayer` wraps it). A "none" matte gives an all-zero edge mask on both paths. Review round 1 (Claude): 9 fixed. Gate3 run 47756659998 passed all six F39 GUI scripts. Gate4 run 47763803344 was green apart from the known WarpChainAbortLatency flake, which passed on retry. Merged into F39 - Edge Extend Family as 2820b7ac82 (PR #605).
