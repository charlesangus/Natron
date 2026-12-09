# M862 - Stills Crop Node

A native crop for photographs: straighten by rotation (a knob, a rotate drag, or a line drawn along the horizon), an aspect choice with portrait/landscape swap, margins that frame the picture, composition guides and handles in the viewer, and an output format that is exactly the crop rectangle. It goes into the default take after the develop, and its crop sets the take's project format. The existing `Engine/Nodes/Transform/Crop` is a compositing crop (box, softness, reformat) with no rotation or aspect, and stays as it is. The model is darktable's crop module (`src/iop/crop.c`: margins and aspect) with the straighten and automatic cropping of its older clipping module (`src/iop/clipping.c`: angle, `crop_auto`, the right-drag line), and the guides of `src/gui/guides.c`. This comes from F45 - Photo Library's first UAT (`.plan/PLAN/DECISIONS/2026-12-08-f45-uat-round-1.md`, the "stills Crop node" bullet; `.local/UAT_Feedback.md` item 5). It is a member of F45 - Photo Library and merges into `feature/f45-photo-library`; the user accepts it in F45's UAT round 2, so the gate below is automated checks only.

Deps: M861 - Photo Default Raw Take.

References: darktable is GPL-compatible (Natron is GPLv3-or-later), so its code may be ported, with the source recorded in the file header. The darktable source is not in the checkout; read it online: `https://github.com/darktable-org/darktable/blob/master/src/iop/crop.c`, `.../src/iop/clipping.c` (angle, `crop_auto`, straightening in `mouse_moved`/`button_released`), `.../src/gui/guides.c`. The local docs (`.local/docs`) hold only compositing crops (`houdini/nodes/cop/crop.md`, `blender/manual-5.3/compositing/types/transform/crop.md`, `gaffer/.../GafferImage/Crop.html`, and the comp reference's `transform_nodes/crop.html`), none with rotation or aspect; Blender's composition-guide list (`blender/python-api-5.3/bpy.types.SequencerPreviewOverlay.md`, `show_composition_*`) agrees with darktable's guide set. The node's docs and tooltips name darktable only.

## The knobs (every control, with defaults)

Plug-in ID and label `StillsCrop`, grouping Transform, in `Engine/Nodes/Transform/`. Script name → label, default:

| Script name | Label | Type | Default | Notes (darktable source) |
|---|---|---|---|---|
| `rotation` | Rotation | double, degrees | 0 | -180..180, slider -45..45; positive turns the picture counter-clockwise about the source format's centre (clipping `angle`; darktable's displayed sign is the opposite, the doc says so) |
| `aspect` | Aspect | choice | Original | Free, Original, 1:1, 4:5, 3:2, 16:9, Custom (crop `ratio_n`/`ratio_d`; Free = darktable's freehand) |
| `customAspect` | Custom Aspect | 2 doubles (width, height) | 3, 2 | > 0; shown only with Custom |
| `orientation` | Orientation | choice | Auto | Auto (the source's orientation), Landscape, Portrait (darktable's sign of `ratio_d`) |
| `swapOrientation` | Swap Orientation | button | — | flips Landscape/Portrait (Auto resolves first); viewer shortcut X (darktable's aspect quad button) |
| `marginLeft` | Margin Left | double, percent | 0 | 0..100 of the straightened frame's width (crop `cx`) |
| `marginRight` | Margin Right | double, percent | 0 | (crop `cw`, shown as a margin as darktable does) |
| `marginTop` | Margin Top | double, percent | 0 | (crop `cy`) |
| `marginBottom` | Margin Bottom | double, percent | 0 | (crop `ch`) |
| `autoCrop` | Auto Crop | bool | on | scales the crop box about its centre so no corner leaves the rotated picture (clipping `crop_auto`, default TRUE) |
| `resetCrop` | Reset Crop | button | — | margins 0, rotation 0 (darktable's right-click reset) |
| `guides` | Guides | choice | Rule Of Thirds | None, Grid, Rule Of Thirds, Metering, Perspective, Diagonal Method, Harmonious Triangles, Golden Sections, Golden Spiral, Golden Spiral Sections, Golden Mean (`guides.c`, default rules of thirds) |
| `guidesFlip` | Guides Flip | choice | None | None, Horizontal, Vertical, Both; shown for the harmonious and golden guides |
| `gridHorizontal` | Grid Horizontal | int | 3 | 0..12; shown with Grid |
| `gridVertical` | Grid Vertical | int | 3 | 0..12; shown with Grid |
| `gridSubdivisions` | Grid Subdivisions | int | 3 | 0..10; shown with Grid |
| `setsProjectFormat` | Sets Project Format | bool | off | the take turns it on |
| shared filter knobs | as `Engine/Nodes/Image/FilterKnobs.h` | — | its defaults | the resampling filter list, lobes, bicubic B/C, as AutoStraighten and Transform share |

The aspect, orientation and margins knobs, and the rotation, animate like any knob; the guide knobs do not (overlay only, not render-hashed).

## Scope

**In:**
- The StillsCrop node with every knob above, a CPU and a GPU path (a Resample op in matrix form, as `AutoStraightenOp`, `Engine/Nodes/Transform/AutoStraighten.h` ~118), docs `Engine/Nodes/Transform/docs/StillsCrop.md` and an icon.
- Geometry: the straightened frame is the source format rotated about its centre; the margins cut a box from it; a non-Free aspect fits the largest box of that aspect (after orientation) centred in the margin box; Auto Crop then scales it about its centre until it lies inside the rotated picture (darktable's uniform scale, not a general inscribed-rectangle search). The output format is that box, rounded to whole pixels, at the source's pixel aspect ratio, with its bottom-left at (0,0); the RoD equals the format.
- The viewer interact: the crop frame, corner and edge handles (dragging a handle keeps the aspect when one is set; under Free, Shift keeps the current ratio for that drag, as in darktable), moving the box by dragging inside, rotating by dragging outside the frame, a Straighten tool (viewer toolbar, shortcut on the tool group) drawing a line whose angle, wrapped into ±45°, sets `rotation` so the line becomes level or plumb, the W x H (ratio) label while dragging, and the chosen guides drawn inside the frame. Every drag is one undo step.
- `setsProjectFormat`: with it on, the node sets the project format to its output format on the main thread whenever that format changes (knob edit, undo, input change, project load), never from a render thread.
- The default take (`buildDefaultGraph`, M861) gets a StillsCrop named `crop` with `setsProjectFormat` on: after `developBake` for a raw image, after the Read otherwise; RenderOutput then follows the crop. The take's initial project format is the crop's output format (equal to RawPrepare's at the defaults).

**Out:**
- Flip (darktable clipping's flip): the Mirror node does it.
- Keystone and lens shift: AutoStraighten (`Engine/Nodes/Transform/AutoStraighten.cpp`).
- darktable's other aspect presets (5:4 print, letter, A4, golden cut, 2:1, XPan, ...): Custom covers any ratio.
- Guide overlay colour and contrast: the interact uses Natron's overlay colours.
- Changes to the existing `Crop` node.
- The template dropdown and preference: M863 - Photo Starter Templates.

**Edge cases:**
- Rotation 0, margins 0, Original aspect: output is the input pixels exactly (bit-exact), no resampling (the op reports identity, as `AutoStraightenOp` reports bypass).
- Margins that meet or cross (left + right ≥ 100): clamped so the box keeps at least one pixel each way; the knobs show the clamped values only after an interactive drag, typed values are kept and clamped in the geometry.
- Auto Crop off with a rotation: the corners outside the picture are transparent black (edge mode black), and the output format still equals the box.
- Proxy and render scale: geometry is computed at full resolution and scaled; the format never changes with scale.
- Paste Develop onto an image of another size or orientation: margins are percentages, so the crop carries over proportionally; Auto orientation follows each image.
- Viewer shows data exactly: no display-only transform. Viewing the node or anything downstream, the frame and handles are drawn on the output's edges (the picture is already cropped); viewing a node upstream of it with its panel open, the rotated frame is drawn over the uncropped source, which is the place to see what is cut away.
- `setsProjectFormat` on two nodes: the last one to change wins; the doc says to use it on one.

**Assumptions:**
- The plug-in name `StillsCrop` follows the inbox's "Stills Crop"; the user may prefer another name (PhotoCrop).
- The editing view: frame on the output when viewing the node, rotated frame on the source when viewing upstream (Edge cases). darktable shows the uncropped picture while editing; doing that on the node's own output would be a display-only transform, which the project forbids, so this is the honest alternative. If the user wants an uncropped edit view, it needs a decision (for example a viewer toolbar toggle that points the viewer at the node's input while the crop tool is active).
- Default aspect Original (darktable starts freehand but enables "original image" for camera files).
- Auto Crop is darktable clipping's uniform scale; the true largest rectangle of a rotated box is not computed.

## Phase 862.1: Reference and geometry

- [ ] M862.P1.T1 — Read darktable's crop, clipping and guides and record the mapping
  - files: none in the tree; this file's `## Decisions` (append)
  - approach: read `src/iop/crop.c` (`dt_iop_crop_params_t`, `gui_init` aspect list, `_aspect_apply`, `_event_key_swap`, `gui_post_expose`), `src/iop/clipping.c` (`dt_iop_clipping_params_t`, `commit_params`, `modify_roi_out` auto crop, `mouse_moved`/`button_released` straightening) and `src/gui/guides.c` (guide drawing, flip, grid). Record in Decisions, one bullet per darktable parameter or control, which knob in the table above it maps to or which Out item owns it, plus the exact auto-crop and straighten formulas and the golden/harmonious guide constructions to port. If a darktable control is neither mapped nor Out, stop and report it; do not add knobs beyond the table without the user.
  - verify: the Decisions entry covers every field of both params structs, every crop and clipping GUI widget and every guide type.
  - size: M

- [ ] M862.P1.T2 — The crop geometry as pure functions
  - files: new `Engine/Nodes/Transform/StillsCropGeometry.h`, `Engine/Nodes/Transform/StillsCropGeometry.cpp`, new `Tests/Native/StillsCropGeometry_Test.cpp`
  - approach: from a source format (RectI, pixel aspect ratio) and the knob values, compute the resolved aspect (Original = source, with Auto orientation the source's), the margin box in the straightened frame, the aspect-fitted box, the Auto Crop scale (T1's formula), the output RectI, the source→output matrix (rotation about the source centre in PAR-corrected space, then the translation to (0,0)), and an `identity` flag. Also the straighten angle from a drawn line (wrapped into ±45°) and the guide line sets for each guide type (T1's constructions) as segments/curves in a unit box, for the interact. No knobs, no Qt.
  - verify: tests for each aspect and orientation on landscape and portrait sources, margins clamping, Auto Crop at 5°, 30° and -12° keeps all four corners inside the rotated source (and equals darktable's scale for one worked example from T1), 90° maps width to height, identity at defaults, the straighten angle for lines at 3°, 88° and -44°; zero `FAILED` lines with `--repeat-test StillsCropGeometry:3`.
  - size: M

**Phase 862.1 gate:** `build.sh release --tests --repeat-test StillsCropGeometry:3`, zero `FAILED` lines.

## Phase 862.2: The node

- [ ] M862.P2.T1 — StillsCrop node, knobs and render
  - files: new `Engine/Nodes/Transform/StillsCrop.h`, `StillsCrop.cpp`, `StillsCrop.reg.inc`, `Engine/Nodes/Transform/docs/StillsCrop.md`, new icon `Gui/Resources/Images/NativeNodes/StillsCrop.png` (and its resource-list entry, as `AutoStraighten.png`); patterns in `Engine/Nodes/Transform/AutoStraighten.h/.cpp` (`AutoStraightenOp` ~118, `computeGeometry` ~1007, the knob page ~600-700) and `Engine/Nodes/Image/FilterKnobs.h`
  - approach: a `StagedImageEffect` with a Resample op in matrix form (`kResamplesOnGpu = true`, `canConcatenate` false since the output is reformatted), pipeline stages as AutoStraighten's (EdgeMode, default black). Create every knob in the table with its exact script name, label, default, range and visibility rules; the geometry knobs are metadata slaves so the format refreshes; the guide knobs are not render-hashed. Output metadata: format and RoD from `StillsCropGeometry`. `resetCrop` and `swapOrientation` are one undo step each. Tooltips and the doc describe each knob in plain terms, name darktable as the source, and never name another application. Record the darktable source in the file header.
  - verify: the node appears in the Transform menu; a Python `app.createNode("StillsCrop")` lists every script name in the table with its default (checked in T2's test); the release build compiles.
  - size: L

- [ ] M862.P2.T2 — CPU and GPU render tests
  - files: new `Tests/Native/NativeStillsCrop_Test.cpp`, new `Tests/Native/NativeStillsCropGpu_Test.cpp` (follow `Tests/Native/NativeAutoStraighten_Test.cpp` / `NativeAutoStraightenGpu_Test.cpp`)
  - approach: on a small generated ramp (≤ 256 px): every knob's default by script name; defaults give bit-exact input; margins only give the exact sub-rectangle at (0,0) with the format equal to it; 90° rotation equals the transposed/flipped input; 3:2 on a square source gives a 3:2 format; Auto Crop on at 10° leaves no transparent pixel, off leaves the four corners transparent; render scale 0.5 halves the RoD but not the format; GPU matches CPU within the resampler tolerance AutoStraighten's GPU test uses. Old gtest: `INSTANTIATE_TEST_CASE_P`, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - verify: `--repeat-test NativeStillsCrop:3` and `NativeStillsCropGpu:3`, zero `FAILED` lines.
  - size: M

- [ ] M862.P2.T3 — `setsProjectFormat`
  - files: `Engine/Nodes/Transform/StillsCrop.cpp`, `Engine/Project.h` (`setOrAddProjectFormat` ~421), `Tests/Native/NativeStillsCrop_Test.cpp`
  - approach: with the knob on, after a knob change (any reason, so undo and Python count), an input change and project load, compare the output format with the last one set and, if different, call `setOrAddProjectFormat` on the main thread (defer with a queued call when not on it). Turning the knob on applies at once; off does nothing to the project.
  - verify: tests: margins change → project format follows; undoing restores it; knob off → project unchanged; a loaded project with the knob on keeps the project format equal to the crop; zero `FAILED` lines.
  - size: M

**Phase 862.2 gate:** `build.sh release --tests` with `--repeat-test NativeStillsCrop:3 --repeat-test NativeStillsCropGpu:3`, zero `FAILED` lines.

## Phase 862.3: The viewer interact

- [ ] M862.P3.T1 — Frame, handles, rotate, straighten and guides in the viewer
  - files: `Engine/Nodes/Transform/StillsCrop.h/.cpp` (overlay overrides `drawOverlay` / `onOverlayPenDown` / `onOverlayPenMotion` / `onOverlayPenUp` / `onOverlayKeyDown`, `Engine/EffectInstance.h` ~4175-4230), patterns in `Engine/Nodes/Color/ToneEqualizer.cpp` and `Engine/Nodes/Filter/Retouch.cpp` (native overlays) and AutoStraighten's tool group (`AutoStraighten.cpp` ~640-660, `setAsToolButton`, `setInViewerContextCanHaveShortcut`)
  - approach: draw per Scope: on the output's edges when the viewer shows this node or downstream, as the rotated frame over the source when it shows an upstream node (decide by walking the viewer's input graph); corner and edge handles, inside-drag moves (margins shift together), outside-drag rotates about the source centre, the aspect enforced on handle drags (Shift keeps the current ratio under Free), X swaps orientation, the W x H (ratio) label while dragging, guides from `StillsCropGeometry` inside the frame with `guidesFlip`. A Straighten tool in a viewer toolbar group draws a line and sets `rotation` on release. Each gesture is one undo step (begin/end changes). Handles keep a constant screen size; nothing is drawn into the image.
  - verify: T2's GUI script.
  - size: L

- [ ] M862.P3.T2 — GUI check of the interact
  - files: new `Tests/gui/m862_stills_crop.py` (follow `Tests/gui/test_auto_straighten.py`, `Tests/gui/m211_retouch.py`, and the overlay-primitive capture in `Tests/gui/m165_overlay_primitives.py`)
  - approach: on a generated landscape image: drag the right edge in → `marginRight` grows and the format shrinks; with 1:1 the dragged box stays square; inside drag moves the box with its size unchanged; outside drag changes `rotation`; the Straighten tool along a line at 4° sets `rotation` to -4 (or 4 per the documented sign); X swaps a 3:2 landscape to portrait; each gesture undoes in one step; the captured overlay primitives include the thirds lines inside the frame and none outside; the viewer's image equals the node's render (no display transform). 2D knobs use `.set(x, y)`. Fits at 1920x1080.
  - verify: `build.sh fast --gui Tests/gui/m862_stills_crop.py`, zero `FAIL` lines in `results.txt`.
  - size: M

**Phase 862.3 gate:** the GUI script above on a remote gate, zero `FAIL` lines.

## Phase 862.4: The take and the audit

- [ ] M862.P4.T1 — Put the crop into the default take
  - files: `Engine/Photo/PhotoTakes.cpp` (`buildDefaultGraph` ~286 as M861 left it, its project-settings step), `Tests/PhotoTakes_Test.cpp` (M861's raw take test, `CreateTakeWithoutTemplateBuildsReadRenderOutputViewer` ~300), `Tests/gui/photo_raw_take.py` (M861)
  - approach: insert a StillsCrop named `crop` with `setsProjectFormat` on between `developBake` and RenderOutput for a raw image, and between Read and RenderOutput otherwise; position it in the column. The project format step now reads the crop's output format (equal to RawPrepare's at defaults). Update the tests' expected wiring and add: changing `crop.marginLeft` in the take changes the project format; export and thumbnail of the take produce the cropped size.
  - verify: `--repeat-test PhotoTakes:3` and `PhotoExport:2` zero `FAILED` lines; `photo_raw_take.py` and the other photo GUI scripts green.
  - size: M

- [ ] M862.P4.T2 — Params→knob audit
  - files: read-only: `Engine/Nodes/Transform/StillsCrop.cpp`, `docs/StillsCrop.md`, this file's knob table and T1's Decisions entry
  - approach: check every row of the table against the code (script name, label equal to the readable script name, type, default, range, visibility) and every darktable parameter/control in T1's mapping against a knob or an Out item; check no tooltip, doc or comment names Nuke, Houdini or Higx. Report mismatches as a list; fix them in a follow-up commit (M) if any.
  - verify: an audit bullet in Decisions with "all rows match" or the fixes made, and a grep of the new files for the forbidden names returning nothing.
  - size: M

**Phase 862.4 gate:** `build.sh release --tests --gui "Tests/gui/m862_stills_crop.py Tests/gui/photo_raw_take.py Tests/gui/photo_library_export.py"`, zero `FAILED`/`FAIL` lines.

**Verification gate:** one final remote gate `build.sh release --tests --gui` over `Tests/gui/m862_stills_crop.py` and every `Tests/gui/photo_*.py`, with the StillsCrop, StillsCropGeometry and PhotoTakes suites repeated 3 times, zero `FAILED`/`FAIL` lines counted (not PASSED); PR CI into `feature/f45-photo-library` (debug and release) green. User acceptance is F45 - Photo Library's UAT round 2.

## Decisions

- 2026-12-09 — A stills Crop node with rotation/straighten, aspect presets and composition guides is part of the default take after the develop, and its crop sets the take's project format (user, 2026-12-08, `.plan/PLAN/DECISIONS/2026-12-08-f45-uat-round-1.md`).
- 2026-12-09 — The aspect presets are the inbox's (original, 1:1, 4:5, 3:2, 16:9, custom, plus free and the orientation swap); darktable's longer list is covered by Custom.
