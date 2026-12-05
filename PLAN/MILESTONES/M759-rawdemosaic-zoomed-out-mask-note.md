# M759 - RawDemosaic Zoomed-Out Mask Note

With the "Zoomed-Out Demosaic" preference on its default, Fast, RawDemosaic renders below 100% zoom
through the superpixel preview path (`Engine/Nodes/Raw/RawDemosaic.cpp` ~1107-1118), which returns
before the mask view is read (~1161) and built (~1294). The Dual, Sharpened Areas and Radius mask views
therefore draw nothing on a fitted viewer and say nothing about why. M303 recorded that Fast behaviour on
purpose, and the user chose to keep the Fast path: instead, RawDemosaic shows a note on the viewer
telling the user to zoom to 100% or set the preference to Full, and takes it back once the mask can be
drawn. Found by bosley-executor-2 while diagnosing M665 - Python Destroy Auto-Reconnect's m165 GUI run
(inbox 2026-12-03T04:00; refs M165, M303). Epic E17.

## Scope

**In:**
- A viewer note from RawDemosaic, posted when a mask view (Dual, Sharpened Areas, Radius) is on and its overlay-image render takes the superpixel preview path; text along the lines of "Mask View needs the full demosaic: zoom the viewer to 100%, or set the Zoomed-Out Demosaic preference to Full." (final wording: plain, names the preference by its label).
- Withdrawing the note when the mask view is turned off, when an overlay-image render takes the full path (zoom ≥ 100% or preference Full), when the preference changes to Full, and when the node's panel closes (overlay renders stop).
- Using the existing persistent-message strip (`Node::setPersistentMessage` through `RawNodeSupport::OwnedMessage`, drawn by `ViewerGL::drawPersistentMessage`), as the other raw nodes do for their notes.
- A GUI script check that the note appears when fitted and disappears at 100%.
- A doc line in `Engine/Nodes/Raw/docs/RawDemosaic.md` next to the existing Zoomed-Out Demosaic paragraph (~135).

**Out:**
- Computing the mask at full resolution in Fast mode: rejected by the user (see Decisions).
- A new viewer "info" strip style: info-type persistent messages are not drawn on the viewer today (`ViewerGL::updatePersistentMessageToWidth` skips type 0); this milestone uses the warning strip rather than changing what every node's info message does.
- Other raw nodes' views (RawHighlights, RawHotPixels, RawColorCalibration): they have no preview path.

**Edge cases:**
- Mask view on, but its prerequisite off (Dual with a non-dual method, Sharpened Areas / Radius with Capture Sharpen off): no mask would draw at 100% either; no zoom note.
- Preference Full: the path is never superpixel, so the note never appears.
- Two viewers, one fitted and one at 100%: the persistent message is per node; the last overlay render decides. Acceptable; do not add per-viewer state.
- Switching method resets the mask view to Off (`knobChanged` ~756): the note goes with it.
- The GPU placement (`canRenderOnGpu` ~1355 returns true for superpixel): overlay-image renders must post the note whichever device rendered the preview.
- Renders must not stall: posting is a cheap, de-duplicated call (`OwnedMessage::post` skips an unchanged text).

**Assumptions:**
- The mask view's overlay-image render is requested at the viewer's mipmap level, so `rendersSuperpixel(args.mappedScale)` in that render tells fitted from 100%. P1.T1 confirms this before relying on it.

## Decisions

- 2026-12-04 — Keep Fast's preview path, add a viewer note (user): when a mask view is on and the preview path is taken, the viewer shows a note asking to zoom to 100% or set "Zoomed-Out Demosaic" to Full. Computing the mask at full resolution in Fast mode was not chosen.
- 2026-12-04 — Warning-type persistent message (planner): the viewer's persistent-message strip is the only on-viewer note mechanism on main (`Gui/ViewerGL.cpp` ~1343, ~4032), and the raw nodes already post through `RawNodeSupport::OwnedMessage`; info-type messages are not drawn there, and making them drawn would change every geometry node's info notes.

## Phase 759.1: Viewer note

- [ ] M759.P1.T1 — Post and withdraw the zoomed-out mask note
  - files: `Engine/Nodes/Raw/RawDemosaic.h`, `Engine/Nodes/Raw/RawDemosaic.cpp` (`rendersSuperpixel` ~244, `refreshZoomedOutDemosaic` ~276, `isOverlayImageViewOn` ~528, `knobChanged` ~734-760, `render` superpixel branch ~1089-1112 and mask read ~1161), `Engine/Nodes/Raw/RawNodeSupport.h` (`OwnedMessage` ~217), `Engine/Nodes/Raw/docs/RawDemosaic.md` (~135), `Tests/Native/NativeRawDemosaicMaskViews_Test.cpp` (already drives the mask views' overlay-image renders headlessly)
  - approach: add a `RawNodeSupport::OwnedMessage _zoomNote` to RawDemosaic. In `render()`, on an overlay-image render (`isOverlayImageRender()`), when the mask view is on with its prerequisite met (dual method for Dual; `captureSharpen` for the other two) and `superpixel` is true, `post(getNode(), eMessageTypeWarning, ...)`; on an overlay-image render that takes the full path, `withdraw`. Do the same in the GPU record path if the overlay render can be placed there (check `canRenderOnGpu` ~1348-1362 and the GPU render entry; if overlay renders never go to the GPU, say so in the code). Withdraw in `knobChanged` when the mask view becomes Off and in `refreshZoomedOutDemosaic` when the preference becomes Full; withdraw when the panel closes if overlay renders stop then (find the overlay-image teardown hook in `Engine/EffectInstance.h` ~3398-3520). Never post on a non-overlay render: the note is about the mask view only. Add one doc sentence. No other application names in the text or comments.
  - verify: a new test in `NativeRawDemosaicMaskViews_Test.cpp` drives an overlay-image render of RawDemosaic at mipmap 1 with Dual on (posts: `getPersistentMessage` contains "100%" and "Zoomed-Out Demosaic"), then at mipmap 0 (withdrawn), then mipmap 1 with the mask view Off (none), and with the preference Full at mipmap 1 (none).
  - size: M

- [ ] M759.P1.T2 — GUI check: the note appears fitted and disappears at 100%
  - files: `Tests/gui/m759_rawdemosaic_zoom_note.py` (new; or a new section of `Tests/gui/m165_raw_aids.py`, which today forces Full for RawDemosaic ~163-165, ~222-225)
  - approach: reuse m165's fixture, chain build and helpers (Read → RawPrepare → RawTemperature → RawHighlights → RawDemosaic with its panel open, Viewer, `fit_viewer`, `settle`), with `zoomedOutDemosaic` on Fast. Turn the mask view to Dual (method `rcdDual`): poll `gt.viewer_messages()` (`Tests/gui/guitest.py` ~163) until a message mentions "Zoomed-Out Demosaic". Set the viewer to 100% through the zoom combo box (copy `widget_with_tip` ~104 and `choose` ~119 from `Tests/gui/m107_viewer_handoff.py`, which are local to that script, and use them as it does ~418, ~526: `choose(widget_with_tip("ComboBox", "Zoom:"), "100%")`): poll until the note is gone and the mask's yellow overlay changes pixels (m165's `changed_pixels`). Fit again: the note returns. Turn the mask view Off: the note is gone. Repeat once with Sharpened Areas (Capture Sharpen on). Restore the saved preference. Save one screenshot of the fitted viewer with the note and one at 100% with the mask drawn. Wait on real conditions, never fixed sleeps.
  - verify: the script passes under Xvfb (`Tests/gui/run-gui-test.sh Tests/gui/m759_rawdemosaic_zoom_note.py <AppImage>`), and `Tests/gui/m165_raw_aids.py` still passes.
  - size: M

**Verification gate:** build + ctest `NativeRawDemosaic*` (including the new mask-view note test) pass; a remote gate with `--gui` runs `m759_rawdemosaic_zoom_note.py` and `m165_raw_aids.py` and both pass; the two screenshots (fitted with the note, 100% with the mask) are sent to the user one file each and approved.
