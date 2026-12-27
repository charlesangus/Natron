# M1077 - Node Shape System

Member of F53 - Anchors And Links (E31 - Anchors And Links). From the user's first F53 UAT (2026-12-26): the anchor tile still shows the grey square that holds plugin icons; "need a principled node shape system underlying this, not just an ad hoc thing". Runs after M1076 - Anchor UAT Round 1 Fixes.

Current state: Anchor, Link and LocalLink register `dot_icon.png` (`Engine/AppManager.cpp:2362-2364`), so `NodeGui::createGui` adds `_pluginIcon` and the grey `_pluginIconFrame` (`Gui/NodeGui.cpp:1410-1422`, `:6711-6720`), laid out as a left column in `resize` (`:1966-1973`) with the glyph disc drawn over it (`:2913-2916`). Shape is spread over ~15 virtuals (`Gui/NodeGui.h:879-947`, `:1194-1207`: `mustFrameName`, `mustAddResizeHandle`, `wantsLabelWrap`, `widensToUnwrappedLabel`, `tileFontScale`, `bodyCornerRadius`, `roundsBodyEnds`, `tileGlyph`, `dotsTileOutline`, `placesNameBesideBody`, `badgeCenter`, `packsShownBadges`, `drawsUserColorAsBody`, `selectionColorsEdges`), plus `getTileEndWidths`, `outlineCornerRadius`, `refreshTileShape` (`NodeGui.cpp:2880-2935`), `colorIsBody` (a dynamic_cast to BackdropGui, `:2803`), `DotGui::shape`/`boundingRect` (`Gui/DotGui.cpp:247-275`) and the rounded-rect edge exit (`Gui/Edge.cpp:1255`). Subclass choice: `Gui/NodeGraph.cpp:773-792`.

## Scope

**In**
- A `NodeShape` value type that NodeGui draws, lays out and hit-tests from; every existing tile kind (classic, Dot, Backdrop, Vertical/Port, Anchor, Link, Local Link) is an instance.
- The plugin icon column exists only for shapes that ask for one; no grey square on anchors and links.
- Edge exit points and the selection/state outline follow the shape's body path.

**Out**
- New visual designs beyond removing the icon column from anchor/link tiles; the classic node keeps its look pixel for pixel where possible.

**Edge cases**
- Resized Backdrops, Dots at every zoom, vertical node ports, badges on pill and circle bodies, hidden-input edges on links.

## Phase 1077.1: Shape system

- [x] M1077.P1.T1 — NodeShape description and anchor/link instances
  - size: L
  - files: `Gui/NodeShape.h`, `Gui/NodeShape.cpp` (new), `Gui/NodeGui.h`, `Gui/NodeGui.cpp`, `Gui/AnchorGui.*`, `Gui/LinkGui.*`, `Gui/CMakeLists.txt`
  - approach: body (rect, rounded(r), pill, circle) with `bodyPath(QRectF)`; icon area (none, plugin-icon column, glyph disc); label area (inside, beside, framed header; font scale; wrap/widen); outline (pen style, colour rule); flags (resizable, preview, colour-is-body). `virtual NodeShape NodeGui::nodeShape() const` replaces the scattered virtuals; the icon frame is created only for an icon-column shape.
  - verify: gtest on body path geometry (area, contains, exit point for pill, circle, rounded); GUI script: an Anchor and a Link have no plugin-icon child; tile screenshots.
- [x] M1077.P1.T2 — Classic, Dot, Backdrop and Vertical as instances
  - size: M
  - files: `Gui/DotGui.*`, `Gui/BackdropGui.*`, `Gui/VerticalNodeGui.*`, `Gui/NodeGui.cpp`
  - approach: Dot shape/boundingRect and colour-is-body come from the shape; Vertical uses a rounded body with the name beside; PortNodeGui keeps its port layout.
  - verify: existing Dot, Backdrop and Vertical GUI scripts green; before/after screenshots.
- [x] M1077.P1.T3 — Edges and outlines follow the body path
  - size: M
  - files: `Gui/Edge.cpp`, `Gui/NodeGui.cpp`
  - approach: edge exit from `bodyPath` instead of `roundedRectExit`; selection/state outline strokes `bodyPath`.
  - verify: gtest on exit points; GUI script checks edge endpoints on pill, circle and rect bodies.

- [x] M1077.P1.T4 — Path bodies and a diamond for switches
  - size: M
  - files: `Gui/NodeShape.h`, `Gui/NodeShape.cpp`, `Tests/NodeShape_Test.cpp`, the NodeGui subclass choice in `Gui/NodeGraph.cpp` (~773-792) or the classic shape factory, `Tests/gui/m1077_node_shapes.py`
  - approach: a fifth body kind, a path: any closed outline given in the unit square and scaled to the body rect. Drawing from the scaled path (inset by stroking/scaling), contains via the path (margin through a stroker), exit by intersecting the segment with the flattened outline and taking the first crossing from the inside point (works for concave outlines). A `diamond()` preset. Switch nodes (every node whose plugin is a switch: Switch and any scene/geo/USD switch variants) use the diamond body with the label inside; other settings as classic.
  - verify: gtest: contains and exit on a diamond and on a concave outline (an L or a star), exit lands on the outline within 0.5 units; GUI script: a Switch draws as a diamond, its pipes end on the diamond's edges, screenshot `m1077-switch.png`.

- [x] M1077.P1.T5 — Icon placement for non-rectangular shapes
  - size: M
  - files: `Gui/NodeShape.h`, `Gui/NodeShape.cpp`, `Gui/NodeGui.cpp` (icon and label layout in `resize`), `Engine/Settings.{h,cpp}`, `Tests/NodeShape_Test.cpp`, `Tests/gui/m1077_node_shapes.py`
  - approach: two placements for shapes whose body cannot hold the icon column (path bodies such as the diamond, circles; not anchors/links, which keep their glyph): (a) Centred, the Vertical-mode layout: plug-in icon in the middle of the body, name/label to the right over the background; (b) Beside, a new icon area: icon to the left of the body over the background, mirroring label-beside, label inside. A Node Graph preference `shapedNodeIconPlacement` ("Shaped Node Icon Placement": Centred / Beside / None), default Centred. Bounding rect, hit area and selection include the beside items the way label-beside already does. Diamond body size shrinks back to fit the icon (Centred) or label (Beside) instead of 2x the label.
  - verify: gtest on the layout rects for both placements (icon inside/outside the body, label right/inside, no overlap with the body path except as designed); GUI script: Switch in each placement, icon and label rects as expected, pipes still end on the diamond; screenshots `m1077-switch-centred.png`, `m1077-switch-beside.png` for the user.

**Verification gate:** fast build with ctest; anchor GUI scripts, Dot/Backdrop/Vertical node scripts, `pipe_grab.py`, `node_icons_present.py` under Xvfb 1920x1080; tile screenshots shown to the user.

## Decisions
- 2026-12-26 (natron-executor-2): T1-T3 in 7c1cde6dd1 (milestone/m1077-node-shape-system, stacked on M1076), one opus unit, unbuilt until the gate; NodeShape_Test 7/7 built standalone in natron-dev. NodeShape::Body (Rect, Rounded, Pill, Circle) with path/contains/exit; icon area, label, outline, badge and flag fields; factories classic/dot/backdrop/vertical/ports/anchor/link. 17 shape virtuals plus refreshTileShape, getTileEndWidths and roundedRectExit removed. Expected visual shifts: pipes into Vertical nodes stop at the rounded corners, straight edges into Dots stop at the circle, Dot hit area is the circle plus 5.
- 2026-12-26 (user): add path (arbitrary outline) body support; switch nodes get a diamond.
- 2026-12-26 (natron-executor-2): T4 in 4f600c4373. Body::fromOutline (eBodyPath, unit-square outline, shared); exit walks the flattened outline (concave OK); round-join stroker for margins. diamond() preset with no icon column (the left tip would clip it); Switch and RFVSwitch use it, pinned to the classic item; tile at least 2x label width and height, never below 80x30. NodeShape_Test 14/14 standalone.
- 2026-12-26 (user): icon placement for non-standard shapes: offer the Vertical-style centred icon with the label to the right, and an optional icon beside the node on the left; T5 builds both behind a preference, screenshots for the pick.
- 2026-12-26 (natron-executor-2): T5 in d576c6c891. NodeShape::withIconPlacement applies to shaped bodies (path/circle, no glyph, label inside); resolved once in NodeGui::nodeShape(); restyle on settings save. Centred diamond 56x56 (2 x (20 icon + 2x4 margin)), label 6 px right; Beside diamond = 2x label box, icon 6 px left. Beside items follow the label-beside rules (not in boundingRect/halo; in sceneFootprintWithName). NodeShape_Test 20/20 standalone. graph_frame_util.py accepts the 5-field nodeItemState.
- 2026-12-26 (natron-executor-2): combined gate with M1076 (ff16932b1a): ctest 1717/1717, 22/26 GUI. The 4 failures were test-side and are fixed in cb82593421, passing locally against the gate AppImage: Dot outline read via getSize() (0x0 for Dots); m80_raw expected the "Develop RAW" label that F33 removed (already failing on main); new pref belongs in the Node Styles group; connector goldens re-recorded for diamond switches and Dot circle exits (Dot-as-source label moves under 1 px). Batched PR #842 (M1076 + M1077) into F53; Claude reviews (Codex exhausted). One gate after review fixes.
- 2026-12-26 (user): anchor shape approved. Switch: icon inside, name to the right (Centred stays the default). The output dot on shaped bodies must be drawn as a full circle underneath the node body, not clipped half-disc; goes in with the review fixes.
- 2026-12-27 (user): approved the full-circle output dot screenshots.
- 2026-12-27 (natron-executor-2): merged into feature/f53-anchors-and-links via batched PR #842 (merge commit 0c5d56bbd5) after the combined gate, reviews and green PR CI.
