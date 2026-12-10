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

- [x] M862.P1.T1 — Read darktable's crop, clipping and guides and record the mapping
  - files: none in the tree; this file's `## Decisions` (append)
  - approach: read `src/iop/crop.c` (`dt_iop_crop_params_t`, `gui_init` aspect list, `_aspect_apply`, `_event_key_swap`, `gui_post_expose`), `src/iop/clipping.c` (`dt_iop_clipping_params_t`, `commit_params`, `modify_roi_out` auto crop, `mouse_moved`/`button_released` straightening) and `src/gui/guides.c` (guide drawing, flip, grid). Record in Decisions, one bullet per darktable parameter or control, which knob in the table above it maps to or which Out item owns it, plus the exact auto-crop and straighten formulas and the golden/harmonious guide constructions to port. If a darktable control is neither mapped nor Out, stop and report it; do not add knobs beyond the table without the user.
  - verify: the Decisions entry covers every field of both params structs, every crop and clipping GUI widget and every guide type.
  - size: M

- [x] M862.P1.T2 — The crop geometry as pure functions
  - files: new `Engine/Nodes/Transform/StillsCropGeometry.h`, `Engine/Nodes/Transform/StillsCropGeometry.cpp`, new `Tests/Native/StillsCropGeometry_Test.cpp`
  - approach: from a source format (RectI, pixel aspect ratio) and the knob values, compute the resolved aspect (Original = source, with Auto orientation the source's), the margin box in the straightened frame, the aspect-fitted box, the Auto Crop scale (T1's formula), the output RectI, the source→output matrix (rotation about the source centre in PAR-corrected space, then the translation to (0,0)), and an `identity` flag. Also the straighten angle from a drawn line (wrapped into ±45°) and the guide line sets for each guide type (T1's constructions) as segments/curves in a unit box, for the interact. No knobs, no Qt.
  - verify: tests for each aspect and orientation on landscape and portrait sources, margins clamping, Auto Crop at 5°, 30° and -12° keeps all four corners inside the rotated source (and equals darktable's scale for one worked example from T1), 90° maps width to height, identity at defaults, the straighten angle for lines at 3°, 88° and -44°; zero `FAILED` lines with `--repeat-test StillsCropGeometry:3`.
  - size: M

**Phase 862.1 gate:** `build.sh release --tests --repeat-test StillsCropGeometry:3`, zero `FAILED` lines.

## Phase 862.2: The node

- [x] M862.P2.T1 — StillsCrop node, knobs and render
  - files: new `Engine/Nodes/Transform/StillsCrop.h`, `StillsCrop.cpp`, `StillsCrop.reg.inc`, `Engine/Nodes/Transform/docs/StillsCrop.md`, new icon `Gui/Resources/Images/NativeNodes/StillsCrop.png` (and its resource-list entry, as `AutoStraighten.png`); patterns in `Engine/Nodes/Transform/AutoStraighten.h/.cpp` (`AutoStraightenOp` ~118, `computeGeometry` ~1007, the knob page ~600-700) and `Engine/Nodes/Image/FilterKnobs.h`
  - approach: a `StagedImageEffect` with a Resample op in matrix form (`kResamplesOnGpu = true`, `canConcatenate` false since the output is reformatted), pipeline stages as AutoStraighten's (EdgeMode, default black). Create every knob in the table with its exact script name, label, default, range and visibility rules; the geometry knobs are metadata slaves so the format refreshes; the guide knobs are not render-hashed. Output metadata: format and RoD from `StillsCropGeometry`. `resetCrop` and `swapOrientation` are one undo step each. Tooltips and the doc describe each knob in plain terms, name darktable as the source, and never name another application. Record the darktable source in the file header.
  - verify: the node appears in the Transform menu; a Python `app.createNode("StillsCrop")` lists every script name in the table with its default (checked in T2's test); the release build compiles.
  - size: L

- [x] M862.P2.T2 — CPU and GPU render tests
  - files: new `Tests/Native/NativeStillsCrop_Test.cpp`, new `Tests/Native/NativeStillsCropGpu_Test.cpp` (follow `Tests/Native/NativeAutoStraighten_Test.cpp` / `NativeAutoStraightenGpu_Test.cpp`)
  - approach: on a small generated ramp (≤ 256 px): every knob's default by script name; defaults give bit-exact input; margins only give the exact sub-rectangle at (0,0) with the format equal to it; 90° rotation equals the transposed/flipped input; 3:2 on a square source gives a 3:2 format; Auto Crop on at 10° leaves no transparent pixel, off leaves the four corners transparent; render scale 0.5 halves the RoD but not the format; GPU matches CPU within the resampler tolerance AutoStraighten's GPU test uses. Old gtest: `INSTANTIATE_TEST_CASE_P`, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - verify: `--repeat-test NativeStillsCrop:3` and `NativeStillsCropGpu:3`, zero `FAILED` lines.
  - size: M

- [x] M862.P2.T3 — `setsProjectFormat`
  - files: `Engine/Nodes/Transform/StillsCrop.cpp`, `Engine/Project.h` (`setOrAddProjectFormat` ~421), `Tests/Native/NativeStillsCrop_Test.cpp`
  - approach: with the knob on, after a knob change (any reason, so undo and Python count), an input change and project load, compare the output format with the last one set and, if different, call `setOrAddProjectFormat` on the main thread (defer with a queued call when not on it). Turning the knob on applies at once; off does nothing to the project.
  - verify: tests: margins change → project format follows; undoing restores it; knob off → project unchanged; a loaded project with the knob on keeps the project format equal to the crop; zero `FAILED` lines.
  - size: M

**Phase 862.2 gate:** `build.sh release --tests` with `--repeat-test NativeStillsCrop:3 --repeat-test NativeStillsCropGpu:3`, zero `FAILED` lines.

## Phase 862.3: The viewer interact

- [x] M862.P3.T1 — Frame, handles, rotate, straighten and guides in the viewer
  - files: `Engine/Nodes/Transform/StillsCrop.h/.cpp` (overlay overrides `drawOverlay` / `onOverlayPenDown` / `onOverlayPenMotion` / `onOverlayPenUp` / `onOverlayKeyDown`, `Engine/EffectInstance.h` ~4175-4230), patterns in `Engine/Nodes/Color/ToneEqualizer.cpp` and `Engine/Nodes/Filter/Retouch.cpp` (native overlays) and AutoStraighten's tool group (`AutoStraighten.cpp` ~640-660, `setAsToolButton`, `setInViewerContextCanHaveShortcut`)
  - approach: draw per Scope: on the output's edges when the viewer shows this node or downstream, as the rotated frame over the source when it shows an upstream node (decide by walking the viewer's input graph); corner and edge handles, inside-drag moves (margins shift together), outside-drag rotates about the source centre, the aspect enforced on handle drags (Shift keeps the current ratio under Free), X swaps orientation, the W x H (ratio) label while dragging, guides from `StillsCropGeometry` inside the frame with `guidesFlip`. A Straighten tool in a viewer toolbar group draws a line and sets `rotation` on release. Each gesture is one undo step (begin/end changes). Handles keep a constant screen size; nothing is drawn into the image.
  - verify: T2's GUI script.
  - size: L

- [x] M862.P3.T2 — GUI check of the interact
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

- [x] M862.P4.T2 — Params→knob audit
  - files: read-only: `Engine/Nodes/Transform/StillsCrop.cpp`, `docs/StillsCrop.md`, this file's knob table and T1's Decisions entry
  - approach: check every row of the table against the code (script name, label equal to the readable script name, type, default, range, visibility) and every darktable parameter/control in T1's mapping against a knob or an Out item; check no tooltip, doc or comment names Nuke, Houdini or Higx. Report mismatches as a list; fix them in a follow-up commit (M) if any.
  - verify: an audit bullet in Decisions with "all rows match" or the fixes made, and a grep of the new files for the forbidden names returning nothing.
  - size: M

**Phase 862.4 gate:** `build.sh release --tests --gui "Tests/gui/m862_stills_crop.py Tests/gui/photo_raw_take.py Tests/gui/photo_library_export.py"`, zero `FAILED`/`FAIL` lines.

**Verification gate:** one final remote gate `build.sh release --tests --gui` over `Tests/gui/m862_stills_crop.py` and every `Tests/gui/photo_*.py`, with the StillsCrop, StillsCropGeometry and PhotoTakes suites repeated 3 times, zero `FAILED`/`FAIL` lines counted (not PASSED); PR CI into `feature/f45-photo-library` (debug and release) green. User acceptance is F45 - Photo Library's UAT round 2.

## Decisions

- 2026-12-09 — A stills Crop node with rotation/straighten, aspect presets and composition guides is part of the default take after the develop, and its crop sets the take's project format (user, 2026-12-08, `.plan/PLAN/DECISIONS/2026-12-08-f45-uat-round-1.md`).
- 2026-12-09 — The aspect presets are the inbox's (original, 1:1, 4:5, 3:2, 16:9, custom, plus free and the orientation swap); darktable's longer list is covered by Custom.
- 2026-12-09 — darktable mapping (PM, from P1.T1). Source: darktable `master` at commit f100cb1 (shallow clone at `.local/forks/darktable-ref`, read only): `src/iop/crop.c`, `src/iop/clipping.c`, `src/gui/guides.c`. Coordinates below: image space, x right, y DOWN, unit box = [0,1]², top-left origin (the viewer maps y_up = 1 - y). "W,H" = source format in PAR-corrected pixels.
  - **crop params `dt_iop_crop_params_t`** (v3):
    - `cx` (left edge, 0..1) → `marginLeft` = 100·cx.
    - `cy` (top edge) → `marginTop` = 100·cy.
    - `cw` (right EDGE position, not a margin) → `marginRight` = 100·(1 − cw).
    - `ch` (bottom EDGE position) → `marginBottom` = 100·(1 − ch).
    - `ratio_n`, `ratio_d` (ints, default -1 = "restore last used"): the pair (d, n) with d ≥ n is the ratio, sign of `ratio_d` is orientation (negative = toggled). (0,0) = freehand → `aspect` Free. (|d|=1, n=0) = original image → `aspect` Original. (1,1) → 1:1; (5,4) → 4:5; (3,2) → 3:2; (16,9) → 16:9; any other pair → Custom (`customAspect` = d, n). Sign of `ratio_d` → `orientation` (Auto/Landscape/Portrait; Auto = no toggle, see rule below) and `swapOrientation`. The -1/-1 "remember last" default is a conf lookup → Out (our defaults are fixed per the table).
    - Clamps in `commit_params` (`MIN_CROP_SIZE` 0.01): cx,cy ∈ [0, 0.99]; cw,ch ∈ [0.01, 1]. Our clamp is the scope's "at least one pixel each way"; same intent.
  - **crop internal data** (not params): `aspect` (float forced ratio; sign = toggled), `clip_x/y/w/h` and `prev_clip_*` (GUI box), `clip_max_*` (the valid area, = the rotated picture when upstream rotates) → interact state, not knobs. While the module has focus, `commit_params` shows the whole picture (cx=cy=0, cw=ch=1, aspect 0); the viewer-shows-data-exactly rule replaces that (see Assumptions, no change).
  - **clipping params `dt_iop_clipping_params_t`**:
    - `angle` (deg, -180..180) → `rotation`. SIGN: the slider has factor -1 (`dt_bauhaus_slider_set_factor(g->angle, -1.0)`), so darktable DISPLAYS −angle. The pipe applies the param with `d->inv_m = [c -s; s c]` forward in y-down coords, i.e. a positive param turns the picture CLOCKWISE. So darktable's displayed value is counter-clockwise-positive, the SAME sign as our `rotation`: `rotation = −angle_param`. The Knobs table says darktable's displayed sign is opposite; by this reading it is not, so the doc should say "positive = counter-clockwise" and not claim an opposite sign. T2's 90° test and the straighten test fix the convention numerically.
    - `cx, cy, cw, ch` → the four margins, as crop's. Clamps in clipping: cx,cy ≤ 0.9, |cw|,|ch| ≥ 0.1; a NEGATIVE `cw`/`ch` encodes flip horizontal/vertical (`FLAG_FLIP_*`) → Out (flip: Mirror node).
    - `k_h, k_v, kxa..kyd, k_type, k_sym, k_apply` (old and new keystone) → Out (keystone: AutoStraighten).
    - `crop_auto` (default TRUE) → `autoCrop`. `commit_params` forces it to 0 when a keystone is applied; N/A here.
    - `ratio_n`, `ratio_d` → as crop's.
  - **crop GUI controls**: aspect combobox (freehand, original image, square, 3:2 etc. list) → `aspect` (presets 1:1, 4:5 = "5:4, 4x5", 3:2, 16:9 in the table; Original; Free; typed "x:y" or decimal entry → Custom `customAspect`; the other presets: 10:8 print, 11x14, 45x35, letter, 4:3, 5x7, A4, 16:10, golden cut, widescreen, 1.91:1, 2:1, CinemaScope, 21:9, anamorphic, XPan, 3:1 and the user's `extra_aspect_ratios` conf entries → Out, "darktable's other aspect presets", Custom covers them); aspect quad button (flip crop orientation) → `swapOrientation` (`_event_aspect_flip` → `_event_key_swap`: negate `ratio_d`, re-apply the aspect with GRAB_HORIZONTAL or GRAB_VERTICAL); the X shortcut is ours (darktable binds no swap key; only `c` to focus the module); "margins" collapsible section → the four margin knobs' group; sliders left/right/top/bottom (4 digits, "%", right and bottom displayed as 100·(1−cw)) → `marginLeft/Right/Top/Bottom`; left-drag on a border/corner (`_gui_get_grab`, GRAB_* regions) → corner/edge handles; left-drag inside (GRAB_ALL) → move; Shift while moving locks x (vertical-only move), Ctrl locks y (horizontal-only) → keep as the move modifiers in the interact; Shift while resizing = scale about the box CENTRE with the box's current ratio (`g->shift_hold`, ratio = max of the per-axis scale factors, clamped to [MIN_CROP_SIZE, clip_max]) → Scope's "Shift keeps the current ratio for that drag", ported as centre-locked; right-click (`GDK_BUTTON_SECONDARY`) resets the box to the full frame and re-applies the aspect → `resetCrop` (margins only in darktable; ours also zeroes rotation per the table); the "W x H (ratio)" label while the primary button is down (`gui_post_expose`: floor(W·clip_w) x floor(H·clip_h), ratio text "(1 : r)" if <1, "(r : 1)" if >1, "(1 : 1)" if equal, 2 decimals; trimmed by the exact-ratio rule below) → the label; the dimmed overlay outside the box (even-odd fill, alpha 0.8) and the border lines at `border` = min(30 px, min(wd,ht)/3) → interact drawing; per-guide `autoshow`, global show toggle, guide type, flip, overlay colour, contrast → `guides`, `guidesFlip` (show/hide = `guides` None; colour and contrast → Out: "Guide overlay colour and contrast"); `_crop_handle_flip` (margins follow a flip or 90° turn of an upstream orientation module) → Out: our margins are percentages of the straightened frame and a Mirror/orient node upstream changes the source, not the knobs; the cursor shapes, hinter text and the 2-button-press guard → interact polish, no knob.
  - **clipping GUI controls**: `hvflip` combobox (none/horizontal/vertical/both) → Out (Mirror node); `angle` slider → `rotation`; right-drag straighten line (`g->straightening`) → the Straighten tool; `keystone_type` combobox and the on-image keystone handles (`k_show`, `k_drag`, `k_selected_segment`, sym) → Out (AutoStraighten); `crop_auto` combobox → `autoCrop`; the aspect combobox and its quad flip → as crop's; the "margins" page sliders → the four margins; double-click commits the box (crop: swallowed) → no knob, the interact commits on pen-up; the angle readout "%.2f°" drawn during a straighten drag → the straighten label; the dark `clip_max` mask → interact.
  - **guide types** (`_guide_names`, default "rules of thirds"; `support_flip` only for the last five) → `guides` choice: grid → Grid (with `gridHorizontal`, `gridVertical`, `gridSubdivisions`; darktable ranges 0..12, 0..12, 0..10 with hard max 36, 36, 30, defaults 3, 3, 3); rules of thirds → Rule Of Thirds; metering → Metering; perspective → Perspective; diagonal method → Diagonal Method; harmonious triangles → Harmonious Triangles; golden sections → Golden Sections; golden spiral → Golden Spiral; golden spiral sections → Golden Spiral Sections; golden mean (all guides) → Golden Mean. Flip choice none/horizontally/vertically/both → `guidesFlip` None/Horizontal/Vertical/Both (applies to the last five, hidden for the others). Overlay colour (gray/red/green/yellow/cyan/magenta) and contrast → Out. The Golden triangle branch in `dt_guides_draw_golden_mean` (`goldenTriangle`) is never enabled by any guide type (all four callers pass FALSE) → not ported.
  - **Auto Crop, exact (clipping `modify_roi_out`, `d->k_apply == 0 && d->crop_auto == 1`, keystone 0).** Let θ = |rotation| in radians, c = |cos θ|, s = |sin θ|, source W × H (PAR-corrected). For flip ∈ {0, 1}, with (Wf, Hf) = flip ? (H, W) : (W, H):
    ```
    scale_f = 1
    for each corner (±W/2, ±H/2), o = R(θ)·corner, |o_x| = |c·x ∓ s·y|, |o_y| = |s·x ± c·y|:
        for k in {x, y}: if |o_k| > 0.001: scale_f = min(scale_f, (k==x ? Wf : Hf)/2 / |o_k|)
    ```
    which over the four corners reduces to the closed form
    ```
    scale_0 = min(1, W / (W·c + H·s), H / (W·s + H·c))
    scale_1 = min(1, H / (W·c + H·s), W / (W·s + H·c))
    flip    = (scale_1 >= scale_0)   // darktable tests ">=", so ties (square source, 45°) pick flip = 1
    scale   = flip ? scale_1 : scale_0
    ```
    (darktable's `0.001` skip is a guard against division by ~0; the closed form is safe when s = 0 or c = 0 since the min with 1 caps it, keep the guard as `max(denominator, 1e-6)`.) The scale is about the SOURCE centre and applies to the whole straightened frame. With margins `cx, cy, cw, ch` (edge positions in 0..1 of that scaled frame) and no aspect:
    ```
    non-flip: out.x = W/2 − (0.5 − cx)·scale·W ; out.y = H/2 − (0.5 − cy)·scale·H
              out.w = (cw − cx)·scale·W        ; out.h = (ch − cy)·scale·H
    flip:     out.y = W/2 − (0.5 − cy)·scale·W ; out.x = H/2 − (0.5 − cx)·scale·H
              out.h = (ch − cy)·scale·W        ; out.w = (cw − cx)·scale·H
    ```
    (x, y are in the unrotated source frame; the flip branch is the 90° case, where the frame's width comes from the source height.) The sizes are truncated to int by darktable; the milestone rounds to whole pixels, keep that. Floors: width, height ≥ 4 in darktable (we use ≥ 1).
    **Worked example for the geometry test:** source 6000 × 4000, rotation 5°: c = 0.9961947, s = 0.0871557; W·c + H·s = 6325.791; W·s + H·c = 4507.713; scale_0 = min(1, 0.948501, 0.887368) = 0.8873679; scale_1 = min(1, 0.632332, 1.331) = 0.6323320; flip = 0; scale = 0.8873679 (tolerance 1e-6); frame 5324.2 × 3549.5, margins 0 → output 5324 × 3549 (truncated). More vectors (6000 × 4000): 30° → 0.6188022; -12° → 0.7751847; 90° → scale_0 = 0.6666667, scale_1 = 1.0, flip = 1, output 4000 × 6000. 4000 × 4000 at 45° → 0.7071068, flip = 1 (tie). 3000 × 2000 at 10° → 0.8030322.
    **Auto Crop off (`crop_auto == 0`, else branch):** the frame is the axis-aligned bounding box of the rotated source corners, not the source size: corners (0,0),(W,0),(W,H),(0,H) minus the centre, rotated by θ, plus the centre; new_x = min, new_sc_x = max, same for y; with guards (min x + W ≥ 0, max ≤ 2W; if the extent < W/8 re-centre it to W/8); then `x += cx·ext_w`, `ext_w *= (cw − cx)`, same for y, no flip. Pixels outside the picture are transparent. So with Auto Crop off the "straightened frame" the margins refer to is this bounding box, not the source format; the Scope line "the straightened frame is the source format rotated about its centre" should read "bounding box of the rotated source" for that case. Rotation 0 gives the source rect in both modes.
  - **Spec divergence to resolve (Auto Crop order).** darktable scales the whole frame about the source centre FIRST, then the margins are fractions of the scaled frame (formulas above); the Scope line (margin box, aspect fit, THEN scale the box about its own centre) is a different order. For asymmetric margins the Scope order does not guarantee the box stays inside the picture (scaling about the box's own centre by the frame's scale can leave the scaled frame), while darktable's order always does. T2 should port darktable's order (margins and the aspect fit in the already auto-cropped frame, aspect fit as below) unless the user says otherwise; the Scope text and the T2 "all four corners inside" test fit it. Flagged for the PM.
  - **Aspect fit (port).** Resolve the ratio r = long/short from the preset (Original: W/H of the source in PAR-corrected pixels; Custom: max(a,b)/min(a,b)). darktable `_aspect_apply`: "the long side of the crop box matches the long side of the image": if W < H then r := 1/r; a ratio-toggle (`ratio_d < 0`) inverts that again, so Auto = the source's orientation, Landscape/Portrait force the box's, and Swap negates. The frame values for Orientation: Auto → landscape iff W ≥ H. darktable adjusts the box edges from the grab: corner = move the two adjacent edges by half the error each, edge = the perpendicular size changes about the box centre; then the box is shrunk to fit inside the valid area keeping the ratio (the `clip_max` fix-ups). For the node (no drag): fit the largest box of ratio r centred in the margin box (Scope); during handle drags use darktable's rules: with target_h = w_px/(h_px·r) (w, h normalised), target_w = h·r·h_px/w_px: TOP_LEFT, TOP_RIGHT, BOTTOM_RIGHT, BOTTOM_LEFT: both moved edges take (target + current)/2 and the opposite corner stays; left/right edge: height := target_h, y −= (target_h − h)/2; top/bottom edge: width := target_w, x −= (target_w − w)/2; then each side that left the valid area scales the other dimension by the overshoot ratio.
  - **Exact-ratio trim (export pipes, `modify_roi_out`)**: with integer ratio (d, n) reduce by common factors 7..2 to (aw, ah) (landscape: aw = d, ah = n; portrait swapped); if both ≤ 16 and not both 1, trim the output by w mod aw, h mod ah and shift x, y by half of that. Port this in the rounding step so a 3:2 crop on any source gives an exact 3:2 pixel format (the T2 test of "3:2 on a square source gives a 3:2 format"); not for Custom decimals.
  - **Straighten angle (clipping `button_released`; formula as in the viewer, y down).** Points p0 = press, p1 = release, both in SOURCE-frame coordinates (darktable back-transforms them through the pipe to before this module; our interact maps the overlay points through the output→source matrix when viewing downstream; set the knob absolute). dx = p1.x − p0.x, dy = p1.y − p0.y; if dx < 0 flip both signs; `a = atan2(dy, dx)` ∈ [−90°, 90°] (if a falls outside, a := 0). Then
    ```
    close = a > 45 ? 90 − a : a < −45 ? −90 − a : −a       // degrees, = darktable's param
    param = wrap180(close)
    rotation = −param
    ```
    so in terms of `a` (y down) `rotation = a > 45 ? a − 90 : a < −45 ? a + 90 : a`, and in terms of φ = −a (the line's angle with y up: positive when the line rises to the right) `rotation = −wrap45(φ)` with `wrap45(φ) = φ > 45 ? φ − 90 : φ < −45 ? φ + 90 : φ`. Exactly ±45 stays ±45; a vertical line (|a| = 90) → 0. Check values (y up, φ → rotation): 3° → −3; 88° → +2; −44° → +44; 4° → −4. The label during the drag shows the same wrapped angle in degrees with 2 decimals, using screen deltas: `angle = deg(atan2(dy, |dx|-signed))`, wrapped into ±45 with the same two rules, drawn as "%.2f°" at the line. darktable's readout and the stored value differ by its slider's −1 factor; ours shows `rotation`.
  - **Guide constructions (port; unit box, y down, w = h = 1 for the numbers; general box = scale x by w and y by h, coordinates below are fractions; flip: horizontal x → 1 − x, vertical y → 1 − y, both = both; lines are clipped to the box; ψ = INVPHI = 0.6180339887).**
    - Rule Of Thirds: x = 1/3, 2/3 full height; y = 1/3, 2/3 full width.
    - Grid: nh = `gridHorizontal`, nv = `gridVertical`, sub = `gridSubdivisions`. Fine lines: horizontal lines at y = k/((1+nh)(1+sub)), k = 1..(1+nh)(1+sub)−1; vertical at x = k/((1+nv)(1+sub)); drawn fainter. Major lines: y = k/(1+nh), k = 1..nh; x = k/(1+nv), k = 1..nv; drawn on top. (nh = 0 draws no horizontal major lines.)
    - Diagonal Method (box of w × h, pixels): if w > h: (0,0)–(h,h); (0,h)–(h,0); (w−h,0)–(w,h); (w−h,h)–(w,0); else: (0,0)–(w,w); (0,w)–(w,0); (0,h−w)–(w,h); (0,h)–(w,h−w). I.e. the 45° diagonals from the two short-side corners, with the 45° measured in pixels (the pixel aspect of the box, not the unit box); the unit-box form is x/w, y/h of those.
    - Harmonious Triangles (from the centre, pixels): dst = floor(h²/w) (darktable computes `(int)(h·cos(atan(w/h))/cos(atan(h/w)))` = h²/w truncated to an int; in the unit box dst/w = (h/w)·(h/w)... keep it in pixels then divide). Lines: (−w/2, −h/2)–(w/2, h/2) (main diagonal); (−w/2 + dst, −h/2)–(−w/2, h/2); (w/2, −h/2)–(w/2 − dst, h/2). The two shorter lines are the perpendiculars dropped from the two other corners to the main diagonal (the foot of the perpendicular is at distance dst along the top/bottom edge).
    - Perspective: 16 rays from the box centre at angles k·22.5°, k = 0..15 (`rotation_step` = 2/16·π per `i`, rotated by −π·step·i), each long enough to reach the edge (darktable's length w²+h², clipped to the box).
    - Metering (pixels, box origin top-left): X_LINES = 49, Y_LINES = 33, CROSSES = 6; x_step = w/48, y_step = h/32; short = 0.02·min(w,h), middle = 1.5·short, long = 1.5·middle. Along the horizontal centre line y = h/2: for i in 0..48 a vertical tick at x = i·x_step: i % 4 ≠ 0 → ±short; else i % 12 ≠ 0 → ±middle; else i ≠ 24 → ±long; i = 24 → full height (the centre line). Along the vertical centre line x = w/2: for i in 0..32 a horizontal tick at y = i·y_step: (i − 4) % 4 ≠ 0 → ±short (x half-length); else i = 16 → full width; else (i − 4) % 12 ≠ 0 → ±middle; else ±long (the `(i − 4)` offset is darktable's, keep it). Crosses: for cx, cy in 1..5 with cx ≠ 3 and cy ≠ 3, at (cx·w/6, cy·h/6): a plus sign of half-length 0.5·short.
    - Golden constructions (centre-origin in darktable; below shifted to the box's top-left, `R.l/t/r/b` left/top/right/bottom, w, h the box). R1 = (l 0, t 0, width ψw, height h). R2 = (l ψw, t h − ψh, width w − ψw, height ψh). R3 = (width ψ·R2.w, l w − R3.w, t 0, height h − R2.h). R4 = (l R2.l, t 0, width R3.l − R2.l, height ψ·R3.h). R5 = (l R4.l, t R4.b, width ψ·R4.w, height R3.h − R4.h). R6 = (l R5.r, t R5.b − ψ·R5.h, width R3.l − R5.r, height ψ·R5.h). R7 = (l R6.r − ψ·R6.w, t R4.b, width ψ·R6.w, height R5.h − R6.h). (darktable adds a +1 pixel fix to R2.w for integer sizes; omit in the unit box.) Unit box (w = h = 1) values (l, t, r, b): R1 (0, 0, 0.61803, 1); R2 (0.61803, 0.38197, 1, 1); R3 (0.76393, 0, 1, 0.38197); R4 (0.61803, 0, 0.76393, 0.23607); R5 (0.61803, 0.23607, 0.70820, 0.38197); R6 (0.70820, 0.29180, 0.76393, 0.38197); R7 (0.72949, 0.23607, 0.76393, 0.29180).
      - Golden Sections: horizontal lines y = R2.t and y = R2.h (= R1.t + R2.height), x from 0 to 1; vertical lines x = R1.r and x = R2.w (= R1.l + R2.width), y from 0 to 1. Unit box: y = 0.38197 and 0.61803; x = 0.61803 and 0.38197.
      - Golden Spiral Sections: the seven lines x = R1.r (from R1.t to R1.b); y = R2.t (R2.l..R2.r); x = R3.l (R3.t..R3.b); y = R4.b (R4.l..R4.r); x = R5.r (R5.t..R5.b); y = R6.t (R6.l..R6.r); x = R7.l (R7.t..R7.b).
      - Golden Spiral: eight elliptical arcs; each is a quarter of an ellipse with the given centre C, semi-axes (rx, ry) = the rectangle's (width, height), `P(t) = C + (rx·cos t, ry·sin t)`, t in y-down radians: arc 1 centre (R1.r, R1.t), rect R1, t = π/2 → π; arc 2 centre (R2.l, R2.t), R2, t = 0 → π/2; arc 3 centre (R3.l, R3.b), R3, t = 3π/2 → 2π; arc 4 centre (R4.r, R4.b), R4, t = π → 3π/2; arc 5 centre (R5.r, R5.t), R5, t = π/2 → π; arc 6 centre (R6.l, R6.t), R6, t = 0 → π/2; arc 7 centre (R7.l, R7.b), R7, t = 3π/2 → 2π; arc 8 centre (R7.l, R7.b), rx = R6.w − R7.w, ry = R7.h, t = 210° → 270° (the partial last arc). Each arc runs from one corner of its rectangle to the adjacent corner, so the arcs join into one spiral.
      - Golden Mean (all guides): Golden Sections + Golden Spiral Sections + Golden Spiral, all drawn. Flip applies to all four golden guides and harmonious triangles.
    - Drawing: darktable strokes every guide twice (a thin solid line in the light tone and a dashed line in the dark tone) so it reads on any picture; the interact uses Natron's overlay colours (Out), one stroke style is enough.
  - **Natron-only controls (not darktable):** drag outside the frame to rotate, the Straighten tool shortcut, `setsProjectFormat`, the filter knobs: none has a darktable counterpart, they stay as in the table.
  - **Unmapped (needs the user):** none that blocks the knob table. Two things need a PM decision, neither adds a knob: (1) the sign claim in the `rotation` row (darktable's displayed value has the same sign as ours, see above); (2) the Auto Crop order (see "Spec divergence"). One small choice left to T2 and recorded here so it is not re-asked: darktable's right-click reset on the crop module only resets the box, ours resets margins and rotation per the table.
- 2026-12-09 — **The mapping's two spec points settled (PM):**
  - **Rotation sign:** darktable's slider shows the negated stored angle, so its displayed value is counter-clockwise-positive like our `rotation`. The port uses `rotation = -param`. The knob table's note that darktable's displayed sign is the opposite of ours was wrong; this corrects a fact and changes no behaviour.
  - **Auto Crop order:** follows darktable. Scale the whole frame about the source centre, then apply the margins as fractions of the scaled frame. Scope's margins-first order can leave the box outside the picture with uneven margins, so darktable's order keeps the result inside it.
- 2026-12-09 — **Geometry choices (PM, from P1.T2):**
  - Original and Auto follow the straightened frame, not the unrotated source, so a 90° turn of a landscape photo gives a portrait crop, as photo editors do. P2.T1 makes `resolveAspect`/`resolveLandscape` follow the frame and updates the 90° test to use the defaults.
  - With a locked aspect (Original or a preset), margins are refitted to the ratio, and the interact keeps the ratio while dragging edges, as darktable does. Checks that expect a free sub-rectangle from margins set Aspect to Free: the P2 render test and the P3 GUI check's edge drag.
  - Sizes are floored, and the exact-ratio trim cuts to a whole multiple of the reduced ratio, for square pixels only.
- 2026-12-10 — **Params→knob audit (PM, from P4.T2): all rows match.**
  - All 16 knob-table rows match the code on script name, label (the readable script name), type, default, range and visibility.
  - The guide knobs and `setsProjectFormat` are hash-exempt and not animatable.
  - Every darktable parameter and control in the mapping lands on a knob, on interact behaviour, or on an Out item.
  - A grep of the StillsCrop sources, docs and tests for Nuke, Houdini, Higx and Lightroom returned nothing.
  - No fixes were needed.
- 2026-12-10 — **Interact screenshots approved (user).** These cover guides, edge drag, 1:1 square, rotate with Auto Crop, straighten and orientation swap, from GUI run 48430347591 (script 7ecc7f228e). The darktable-style interaction, moving the frame over the image, is kept as is.
