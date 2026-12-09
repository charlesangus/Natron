# M830 - CardProject25D Follow-ups

Three follow-ups deferred from M437 - CardProject25D's review (PR #570, inbox entry 2026-12-05T22:30:00Z), for F25 - Overlay Flow. M437's code is in `origin/feature/f25-overlay-flow`; this milestone branches off and merges back into that Feature branch.

1. The GPU single-map lens path falls back to the CPU. `CardProject25D::canRenderOpOnGpu` (`Engine/Nodes/Transform/CardProject25D.cpp` ~2615) returns false when exactly one of Undistort and Redistort is connected, because the missing side is the connected map's numerical inverse, which `CardProject25D::invertedMap` (~1303, cached four deep in `_inverses`, cancellable, solved on the CPU into a `CardProject25DMapField`) builds. The GPU should take that field as the missing map.
2. No test drives a held-frame edit through the live viewer. M437.P3.T2 made overlays reached through a hold draw and take events at the held frame (`HeldOverlayTimeScope`, `Gui/ViewerTab20.cpp`), checked by `OverlayPath_Test` but not by a viewer script. `Tests/gui/m437_cardproject25d.py` has a roto-hold case that only looks at the drawn overlay.
3. Mouse clicks on a held node's viewer-toolbar buttons (for example Roto's set-keyframe) still act at the timeline frame, while keyboard shortcuts act at the held frame (`ViewerTab::overlayTime`, `Gui/ViewerTab20.cpp` ~331, wraps the shortcut in `HeldOverlayTimeScope`). The toolbar paths in `Gui/NodeViewerContext.cpp` (`NodeViewerContextPrivate::onToolActionTriggeredInternal`, ~718, dispatching `effect->onKnobValueChanged_public(..., effect->getCurrentTime(), ...)`) do not go through the viewer's resolved placement.

## Scope

**In:**
- The CPU-solved inverse uploaded to the GPU through the existing map binding, and a CPU/GPU parity test for a single connected map, run in the published image.
- A viewer script step: a point drag at the pan frame lands a Bezier keyframe at the projection frame.
- The viewer-toolbar button actions of a held node taking the held time.
- The CardProject25D docs' GPU section, which names the single-map fallback.

**Out:**
- Solving the inverse on the GPU (it stays the CPU solve, cached and cancellable).
- A new hold rule: overlays show through holds at the held frame as M437 - CardProject25D decided; only the toolbar mouse path joins the rule.
- Other nodes' held-frame behaviour, and motion blur or Hold Source reads at frames the GPU was not given (the other fallback in the docs).

**Edge cases:**
- A map too large for the GPU scratch buffer (`gpu::GpuRecordContext::maxScratchBytes()`): the field is 8 bytes a pixel, so a 4K map is about 70 MB. If it does not fit, `canRenderOpOnGpu` still says no and the CPU renders, as it does for any scratch overflow today.
- The inverse is still solving or was cancelled: the GPU render ends as the CPU one does (the status `invertedMap` returns), never with a half-solved field. Unsolved pixels stay NaN as on the CPU and read as "no image".
- A toolbar button on a node whose overlay is hidden, or retimed rather than held: unchanged (no held scope). Only a held overlay's actions are redirected.
- Undo: a held toolbar action is one undo step and undoes at the held frame's keys.

**Assumptions:**
- `cardMapComponent`'s offsets mode reproduces the CPU's field exactly when fed the CPU field (raw = field value, offset 0, gain 1, full size 1), so no kernel change is needed beyond binding. Task 1 checks it and widens the kernel if it does not.

## Phase 830.1: GPU single-map lens path

- [x] M830.P1.T1 — Upload the CPU-solved inverse as the missing map
  - files: `Engine/Nodes/Transform/CardProject25D.cpp` (`canRenderOpOnGpu` ~2615, the single-map exclusion at ~2623; `renderOpGpu` map loop ~2815-2860; `uploadGpuWords` ~2540 as the pattern for a scratch upload; `invertedMap` ~1303), `Engine/Gpu/Kernels/cardproject.slang` (`CardMap`, `cardMapRaw`, `cardMapField` ~118-150, only if the offsets mode needs it), `Engine/Nodes/Transform/docs/CardProject25D.md` (the GPU section, lines ~105-110)
  - approach: in `renderOpGpu`, when exactly one map is connected, call `invertedMap` as `renderOp` does (~2329) from the connected map's `MapField` (read it with `readMap` before anything is locked, as the CPU path does), then stage its `d` array (2 floats a pixel, `width` x `height`) in a scratch buffer with `ctx.scratch` plus `ctx.updateBuffer` in 64 KiB chunks. Build the missing side's `GpuImageView` over it (`buffer`, `byteOffset`, `rowStrideFloats = 2 * width`, `bounds = (0, 0, width, height)`, `nComps = 2`) in `views[1 + k]`, and fill its `CardProjectGpuMap`: `componentU = 0`, `componentV = 1`, `origin = (0, 0)`, `size = (width, height)`, offsets flag on (`kCardGpuRedistortOffsets` or `kCardGpuUndistortOffsets`), offset 0, gain 1, `fullSize = (1, 1)`, the same frame rects as a connected map (`frames.output` for Redistort, `frames.source` for Undistort), and the apply flag set. Which side gets the inverse follows the CPU: Undistort connected alone gives the Redistort side its inverse, and the other way round. Remove the single-map return in `canRenderOpOnGpu`, replace it with the scratch-size test from the Edge cases, and keep the "map layer resolves" test for the connected map. Update the docs: the GPU section no longer lists the single-map fallback.
  - verify: `CardProject25DGpuTest` gains `AOneMapRendersAlikeOnTheGpu`, built like `ACancellingMapPairAndOneMapWithItsInverseRenderAlike` but with a non-trivial map (an IDistort Ramp or LensDistortion-in-STMap fixture of the other tests, not a constant, so the inverse is not a translation), once with only Undistort connected and once with only Redistort, each through `expectGpuParity`, which already fails with "fell back to the CPU" if the node was not run on the GPU. It passes in the published image (`ghcr.io/charlesangus/natron-dev:<hash>`) with `ParityTolerance::resampling()`. The existing GPU cases and `CardProject25DTest` still pass.
  - size: L

## Phase 830.2: Held-frame viewer paths

- [x] M830.P2.T1 — Viewer script: a drag at the pan frame keys the Roto at the projection frame
  - files: `Tests/gui/m437_cardproject25d.py` (the `roto-hold` case, `roto_hold_case` ~373, with helpers `drag`, `to_widget`, `to_canonical`, `edge_crossing` already in the file)
  - approach: after the existing roto-hold checks, still at `PAN_FRAME` with Hold Source on and the Roto panel open, find the viewer-widget position of one square control point by mapping its canonical position through the held homography as the script already does for the right edge (`overlay_crossing`), drag it by a fixed number of widget pixels with `drag(...)` (press, several moves, release), then read the Roto shape's keyframes through Python (`bez.getKeyframes()` or the control point's `getKeyFrameTimes`). The drag at `PAN_FRAME` must create a key at frame 1 (the projection frame) and none at `PAN_FRAME`, the point's value at frame 1 must have moved in the direction dragged, and the overlay must have followed. One undo (`undo(...)` helper) takes the key back. A screenshot (`m437_roto_hold_edit.png`) goes to the user.
  - verify: the script passes on the AppImage of the gate; run against an AppImage with the held-frame edit scope removed (the control, from the M437 gate's pre-P3.T2 build if one still exists, otherwise by reasoning in the PR) it would fail on the key time. At minimum the new checks pass and `m435_overlays_through_warps.py` and `m434_overlay_cache.py` stay green.
  - size: M

- [x] M830.P2.T2 — Toolbar button clicks take the held time
  - files: `Gui/NodeViewerContext.cpp` (`NodeViewerContextPrivate::onToolActionTriggeredInternal` ~718-818 and the paths a button click reaches the node by: `onToolActionTriggered` ~567, `onToolActionValueChanged` ~640), `Gui/ViewerTab.h` and `Gui/ViewerTab20.cpp` (a public accessor over `overlayTime` ~331 that returns the node's held time or false), `Gui/ViewerTabPrivate.h` (`HeldOverlayTimeScope` ~80)
  - approach: read how a click on a node's viewer-toolbar button (the Roto set-keyframe and the other action buttons that are not tool selections) reaches the knob and the effect, and take the held time at the point where the dispatch to `onKnobValueChanged_public` happens: ask the viewer tab for the node's placement (`overlayTime(node, editable = true, &time, &held)`); when `held` is true, run the dispatch inside a `HeldOverlayTimeScope(effect.get(), true, time, view)`, as the pen and key paths do (`Gui/ViewerTab20.cpp` ~636, ~783). Replace the `effect->getCurrentTime()` reads in the same function with the scoped time. A non-held node keeps today's behaviour. Add a public `ViewerTab` method (named for what it does, for example `heldOverlayTimeOf(node, &time, &held)`) rather than reaching into `ViewerTabPrivate` from the context.
  - verify: `OverlayPath_Test` gains a case that a toolbar action on a node behind a FrameHold at viewer frame 20 runs its knob-changed handler at the held frame 10, using the test viewer the existing hold cases use; and the viewer script from M830.P2.T1 gains a step that clicks the toolbar's set-keyframe button at `PAN_FRAME` and reads a key at frame 1 and none at `PAN_FRAME` (a button click through `QTest`-style mouse events on the button, as `m128_shapes.py`-style scripts do). If the button's own path turns out to be the shared `ViewerTab` key handler already, the task records that in Decisions and adds only the test.
  - size: M

**Verification gate:** `CardProject25DGpuTest.AOneMapRendersAlikeOnTheGpu` and the rest of `CardProject25D_Test` pass in the published image; `OverlayPath_Test`, `m437_cardproject25d.py`, `m435_overlays_through_warps.py` and `m434_overlay_cache.py` pass on a remote release build with `--gui`; the full ctest suite is green. The held-edit screenshot goes to the user.

## Decisions

- 2026-12-09: toolbar buttons do not reach the node through `onToolActionTriggeredInternal`; a click goes `KnobGuiButton::emitValueChanged` → `KnobButton::trigger()`. The held time is applied through a `KnobGuiContainerI::runKnobEdit` hook that `NodeViewerContext` overrides with `HeldOverlayTimeScope`, so settings-panel buttons are unchanged. Code a6075c9107, script 42af83509c; gate run 48268274632 (ctest 1345/1345, m435, m434 green) and GUI re-run of m437 106/0.
- 2026-12-09: the edge case "a held toolbar action is one undo step" does not hold for Roto's Add/Remove Keyframe buttons, and never has: their handlers (`Engine/RotoCurveInteract.cpp` `onKnobChanged`) call `Bezier::setKeyframe`/`removeKeyframe` without pushing an undo command, on the settings-panel path as well. M830 changes only the time they act at, so the m437 toolbar step checks the keys but not undo. Making those buttons undoable is outside this milestone.
- 2026-12-09: the single-map inverse is solved in a render-continuation probe before the GPU region records, reading the map with `pullRenderContinuationRequest` (as LoopEnd does; `getImage` crashes there without render TLS). `renderOpGpu` only looks the inverse up by its pixel-free key and shares the upload within a record scope; strips still upload once each (an engine change to share across strip recorders). With one map connected, the card renders in a GPU region of its own.
- 2026-12-09 (user): the m437_roto_hold_edit.png screenshot is approved.
