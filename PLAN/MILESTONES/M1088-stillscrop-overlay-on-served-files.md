# M1088 - StillsCrop Overlay On Served Files

StillsCrop draws its overlay in the wrong place when a viewer below it shows a Write that serves its file. With Show Context on, `StillsCrop::overlaySpace` assumes every downstream viewer shows the whole uncropped frame. A read-back Write serving its file does not pass the viewer's request for context up the graph, so the viewer shows the cropped picture while the overlay is drawn for the uncropped one. Deferred from the review of F45 - Stills Library (PR #599).

## Scope

**In:**
- The overlay, its handles and its drags use the output's space at each frame where a node between StillsCrop and the viewer serves a file.

**Out:**
- Making a served file show context. The file holds only the crop.
- Other nodes' overlays, which do not depend on Show Context.

**Edge cases:**
- Read Back is on but the frame's file is missing or stale: the Write renders its input, so the overlay stays in frame space. Neighbouring frames can differ.
- Several routes lead to StillsCrop: the answer is for the route the overlay is placed through.
- The file starts or stops being served with no graph edit (a render finishes, a Reload): the overlay follows at the next redraw, so a cached path must not outlive the change.
- A drag in progress keeps the space it started in.

**Assumptions:**
- The Write's read-back state for a frame is already cached, so asking for it while painting opens no file. T1 confirms this and adds a cached query if not.

## Phase 1088.1: Fix

- [ ] M1088.P1.T1 — Report on the overlay path whether a node serves its file
  - files: `Engine/OverlayPath.{h,cpp}` (`OverlayPathResult`, `resolveOverlayPath`, `OverlayPathCache`), `Engine/EffectInstance.h` (a virtual query, false by default), `Engine/Nodes/IO/NativeWrite.{h,cpp}` (`readBackFrame` ~1630, `resolveReadBackStatus`), `Tests/Native/NativeStillsCrop_Test.cpp` or the existing overlay path tests
  - approach: add `servesOwnImage(time, view)`, answered by NativeWrite from its read-back state for that frame, and set a `served` flag on `OverlayPathResult` when a node on the downstream route answers true at its own mapped time. The path cache is keyed on hash marks, which a finished render need not move, so either re-ask the serving nodes on a cache hit or bump the mark when the read-back state changes; record which in Decisions.
  - verify: gtests: a viewer below StillsCrop and a read-back Write gets `served` true at a frame with a matching file and false at one without; the flag flips after the file is written, with no graph edit.
  - size: L

- [ ] M1088.P1.T2 — Use it in StillsCrop, with a GUI check
  - files: `Engine/Nodes/Transform/StillsCrop.cpp` (`overlaySpace` ~1082; its uses at ~1150 and ~1281), `Tests/gui/m862_stills_crop.py`
  - approach: return `eOverlaySpaceOutput` when the path is downstream and `served`. In the script, add a section: StillsCrop into a Write with Read Back on, render the frame, view the Write, and check that the drawn crop corners sit on the picture's corners and that dragging one changes the crop by the dragged amount.
  - verify: the new section passes in the gate and fails without the change; the rest of the script is unchanged.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests --gui Tests/gui/m862_stills_crop.py` green; PR CI green.
