# M653 - Pipe Label Placement

From F36 - UI Polish Batch II's UAT round 3 (user, 2026-11-29): pipe labels (input names such as "Source", "Mask") draw awkwardly over the pipes. This milestone pitches several better placements, shows the user screenshots of each, and settles on the one the user picks. It builds on M521 - Easier Pipe Grabbing, which made pipes fatter (default width 3, arrowheads 5.5 widths across), so a label that straddled a thin pipe now sits on a thick one.

Today (`Gui/Edge.cpp`): an `Edge` owns a `NodeGraphSimpleTextItem label` child (`EdgePrivate::initLabel` ~216) holding `Node::getInputLabel(inputNb)`. In the connected case `Edge::initLine` places it at the pipe's middle point plus (-5, -10) (~741), hiding it when the visible length is under twice the font height or under the text width (~748-755); for a dangling input it sits halfway along the arrow, shifted by an angle-dependent offset (~783-799); `dragSource` / `dragDest` re-place it at the midpoint (~1197, ~1220). The pipe's line runs from the input (destination) end `line().p1()` to the output (source) end `line().p2()`. The label already hides at the graph's low level of detail (`setHiddenAtLowDetail(true)`, `NodeGraphTextItem.cpp` ~138/172), so "hide at low zoom" is done.

## Scope

**In:**
- A placement function with no Qt scene dependency (`Gui/EdgeLabelPlacement.h`, beside `Gui/EdgeLabelMetrics.h` and `Gui/EdgeGeometry.h`), taking the pipe segment, text size, pipe width, zoom and a style, and returning the label position, rotation and an optional plate rectangle; covered by a gtest.
- Exploration options behind temporary Node Graph preferences, so the user can compare them live: Placement (Middle as today / Beside Pipe, on the side of the pipe with more room, offset by half the pipe width plus a gap / Near Input, a fixed distance from the destination node's edge, on the pipe's side away from the node) crossed with Plate (the label gets a rounded background plate in the graph's background colour at about 75% opacity) and Along Pipe (the text rotates to follow the pipe, kept upright).
- A GUI script with one screenshot per option at zoom 1.0 and 0.5 for the user to choose from.
- After the user's pick: remove the preferences and the unchosen code, leaving one fixed style (or whichever preferences the user keeps).

**Out:**
- Pipe shape and the vertical node style: M524 - Vertical Node Style (the placement function takes the pipe segment, so it can be reused for other shapes).
- Hiding labels at low zoom: already done.
- Dot labels and node-name labels: unchanged.

**Edge cases:**
- Short pipes: the label hides when it does not fit along the pipe, as today (visible length under twice the font height or under the text width); Near Input uses the same test against the length left after its offset.
- Dangling inputs (arrow stubs at any angle, `disconnectedArrowLength`): the label goes on the side away from the arrow at every angle and never over the arrowhead.
- Two pipes close together (Merge's A and B inputs): labels must not overlap each other in the default layout at zoom 1.0; the screenshots show this case.
- Pipes dragged live (`dragSource`, `dragDest`): the label follows without re-measuring the text (`EdgeLabelMetrics` caching stays).
- A label over a node: acceptable only while the pipe is shorter than the label; otherwise it hides.
- Whole layout must fit 1920x1080 at scale 1: the screenshots are taken in that window.

**Assumptions:**
- Label text, font and colour (`EdgePrivate::initLabel`) do not change.
- The default Placement/Plate/Along-Pipe values chosen in P2 are the planner's pick; the user decides at the screenshot review.

## Phase 653.1: Placement function

- [x] M653.P1.T1 — Pure label placement function with tests
  - files: `Gui/EdgeLabelPlacement.h` (new, header-only like `Gui/EdgeLabelMetrics.h`), `Tests/EdgeLabelPlacement_Test.cpp` (new; same CMake registration as `Tests/EdgeGeometry_Test.cpp`)
  - approach: `enum PipeLabelPlacementStyle { Middle, BesidePipe, NearInput }` and a `struct PipeLabelLayout { QPointF topLeft; qreal rotationDegrees; QRectF plate; bool visible; }`. `PipeLabelLayout placePipeLabel(const QLineF& pipeInputToOutput, const QSizeF& textSize, qreal pipeWidth, PipeLabelPlacementStyle, bool plate, bool alongPipe)`. Middle reproduces today's position (midpoint + (-5, -10)) and today's hide rule. BesidePipe offsets the text box perpendicular to the pipe by `pipeWidth / 2 + gap` (gap about 4 px) towards the upper side of the screen, centred on the midpoint, so the box never intersects the pipe's stroked outline. NearInput centres the box on the point `textSize.width() + 12` px along the pipe from the input end, offset as BesidePipe. AlongPipe rotates by the pipe angle, flipped by 180 degrees when the text would read upside down, so the rotation is always within (-90, 90]. The plate is the text box inflated by 3 px. Visible is false when the pipe is shorter than the box needs.
  - verify: gtest cases: BesidePipe's box does not intersect the pipe's stroked line for horizontal, vertical, diagonal and reversed pipes at widths 1, 3 and 8; AlongPipe rotation stays within (-90, 90] for 16 evenly spaced angles; Middle at a horizontal pipe equals the legacy position; a pipe shorter than the box is not visible. Bundled gtest is old: no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - size: M

**Verification gate:** build; `ctest -R EdgeLabelPlacement` green.

## Phase 653.2: Options in the graph

- [x] M653.P2.T1 — Preferences and Edge integration
  - files: `Engine/Settings.{h,cpp}` (Node Graph page, beside `pipeWidth` and `disconnectedArrowLength`, ~1507), `Gui/Edge.cpp` (label placement in `Edge::initLine` ~741-799, `dragSource` ~1197, `dragDest` ~1220, `EdgePrivate::initLabel` ~216), `Gui/Edge.h`, `Gui/NodeGraphTextItem.{h,cpp}` (optional plate in `NodeGraphSimpleTextItem::paint`, ~170)
  - approach: add `pipeLabelPlacement` ("Pipe Label Placement": Middle, Beside Pipe, Near Input), `pipeLabelPlate` ("Pipe Label Plate", default off) and `pipeLabelAlongPipe` ("Pipe Label Along Pipe", default off), with getters. Defaults: Middle, off, off (today's look) until the user picks. Replace the three ad-hoc label placements in `Edge.cpp` with calls to `placePipeLabel`, setting position, `setRotation` about the item origin and the plate; the dangling-input case passes the arrow stub as the pipe segment. Keep `enoughSpaceToShowLabel` driven by the result's `visible`. Preference changes re-lay every edge in open graphs the way `pipeWidth` does (M521's restyle path). The plate colour comes from the graph background preference; do not hard-code a colour. Knob labels equal their readable script names.
  - verify: build; `ctest -R "EdgeLabelPlacement|EdgeGeometry"`; the GUI script in the next task covers behaviour.
  - size: L

- [x] M653.P2.T2 — GUI script with option screenshots and placement checks
  - files: `Tests/gui/m653_pipe_labels.py` (new; model on `Tests/gui/pipe_grab.py` and `Tests/gui/guitest.py` `shot()`), `Tests/gui/run-gui-test.sh` usage line in the docstring
  - approach: build a fixture: a Merge with two connected inputs at diagonal, vertical and horizontal pipes, a Blur with a dangling `Source`, and a node with a dangling `Mask` below-left. Window at 1920x1080 (the harness default). For each of six combinations (middle as today, middle with plate, beside pipe, beside pipe with plate, near input, beside pipe along the pipe) set the preferences through the Python Settings API and take one shot at zoom 1.0 and one at zoom 0.5, one file per screenshot (no contact sheets): `m653-<style>-zoom1.png`, `m653-<style>-zoom05.png`. Checks: in Beside Pipe mode, for every edge the label item's scene bounding rect does not intersect the pipe's line, and the labels of Merge's two inputs do not intersect each other; in Near Input mode the label's centre is within 2 px of the expected distance from the input end; a pipe shorter than its label hides the label; changing the preference moves the labels at once (no graph reload); the labels hide at low detail.
  - verify: the script passes under Xvfb 1920x1080 (`NATRON_GUI_TEST_OUT=build/m653/out Tests/gui/run-gui-test.sh Tests/gui/m653_pipe_labels.py build/fast/App/Natron`) and writes the twelve screenshots, which go to the user (via SendUserFile, one per shot) for the choice; the user's pick is recorded in `## Decisions` before Phase 3.
  - size: M

**Verification gate:** build; `ctest -R "EdgeLabelPlacement|EdgeGeometry|EdgeNearbyGrab"`; `Tests/gui/m653_pipe_labels.py` and `Tests/gui/pipe_grab.py` pass under Xvfb 1920x1080; GUI bench rule (`tools/bench/gui/run.sh --xvfb` against `baselines/xvfb.jsonl`) shows no regression, recorded in Decisions; screenshots shown to the user.

## Phase 653.3: Settle on the chosen style

User review of the six options (2026-12-26): the brief misread the problem. The real trouble is the labels on pipes that are not attached yet (dangling input arrows): hard to read, especially with the node selected, and often overlapping each other. Connected pipes keep the Middle placement, with a little something around the label for legibility.

- [ ] M653.P3.T1 — Connected pipes: Middle with a legibility treatment
  - size: M
  - files: `Gui/EdgeLabelPlacement.h`, `Gui/Edge.cpp`, `Gui/NodeGraphTextItem.{h,cpp}`, `Engine/Settings.{h,cpp}`
  - approach: Middle is the only placement for connected pipes. Add a subtle legibility treatment behind or around the text (a soft rounded plate in the graph background colour, or a dark text halo); show both in screenshots and keep the one the user picks. Remove the Beside Pipe / Near Input / Along Pipe code and the temporary preferences (no migration). Mid-pipe labels must draw for every node style: Classic, Ports and Vertical, on straight and bezier pipes (label at the curve's midpoint).
  - verify: gtest for the midpoint on straight and bezier segments; GUI script: labels visible and centred on connected pipes for Classic, Ports and Vertical nodes at zoom 1 and 0.5.
- [ ] M653.P3.T2 — Dangling input labels: legible and non-overlapping
  - size: L
  - files: `Gui/Edge.cpp` (dangling arrows, `dragSource`/`dragDest`), `Gui/EdgeLabelPlacement.h`, `Gui/NodeGraphTextItem.{h,cpp}`, `Gui/NodeGui.cpp` (selected-node drawing), connector layouts for Ports and Vertical nodes
  - approach: reproduce first with screenshots of a node with several dangling inputs (Merge with A, B, A2, Mask; Blur with Source and Mask), selected and unselected, on Classic, Ports and Vertical nodes. Place each dangling label at the arrow's outer end, on the arrow's far side from the node, so labels of neighbouring arrows never overlap (check pairwise and nudge along the arrow when they would). Apply the same legibility treatment as T1, and keep the text readable against the selected-node colours (contrast against what is drawn behind the label, not a fixed colour).
  - verify: GUI script: for each style and selection state, no two dangling labels intersect each other, no label intersects its own arrow or the node body, and labels stay visible; screenshots `m653-dangling-<style>-<selected|unselected>.png` and `m653-connected-<treatment>-<style>.png` shown to the user.

**Verification gate:** fast build; `ctest -R "EdgeLabelPlacement|EdgeGeometry|EdgeNearbyGrab"`; `m653_pipe_labels.py` and `pipe_grab.py` under Xvfb 1920x1080; GUI bench rule against `baselines/xvfb.jsonl`; PR CI green; the user's OK of the final screenshots.

## Decisions` before Phase 3.
  - size: M

**Verification gate:** build; `ctest -R "EdgeLabelPlacement|EdgeGeometry|EdgeNearbyGrab"`; `Tests/gui/m653_pipe_labels.py` and `Tests/gui/pipe_grab.py` pass under Xvfb 1920x1080; GUI bench rule (`tools/bench/gui/run.sh --xvfb` against `baselines/xvfb.jsonl`) shows no regression, recorded in Decisions; screenshots shown to the user.

## Phase 653.3: Settle on the chosen style

Starts only after the user has chosen from the screenshots; the choice is written into `## Decisions` (user) first.

- [ ] M653.P3.T1 — Fix the chosen style and remove the others
  - files: `Gui/EdgeLabelPlacement.h`, `Gui/Edge.cpp`, `Engine/Settings.{h,cpp}`, `Tests/EdgeLabelPlacement_Test.cpp`, `Tests/gui/m653_pipe_labels.py`
  - approach: delete the unchosen styles and the temporary preferences (or keep the ones the user asks to keep, labelled per script name), make the chosen combination the only code path, trim the gtest and the GUI script to it; no migration of the removed preferences (no backward compatibility). Update `Tests/gui/pipe_grab.py` if it reads any removed preference.
  - verify: `ctest -R "EdgeLabelPlacement|EdgeGeometry"`; `m653_pipe_labels.py` and `pipe_grab.py` pass under Xvfb; one final screenshot at zoom 1.0 and 0.5 for the user's sign-off (no UI task is checked off before the user OKs the shots).
  - size: M

**Verification gate:** release build; `ctest -R "EdgeLabelPlacement|EdgeGeometry|EdgeNearbyGrab"`; `m653_pipe_labels.py` and `pipe_grab.py` under Xvfb 1920x1080; PR CI green; the user's OK of the final screenshots.

## Decisions

- 2026-12-25 (natron-executor-2): P1.T1, P2.T1 and P2.T2 implemented as one opus unit in 5b201f6a43 (milestone/m653-pipe-label-placement); unbuilt until the gate. Implementer's calls on open points: Beside Pipe always goes on the upper side (right side for a vertical pipe) rather than the side with more room; Near Input on a dangling arrow behaves as Beside Pipe; dangling-arrow labels always show, clear of the arrowhead; Middle keeps today's dangling offsets; dragging now applies the short-pipe hide rule. Added a test hook `edgeLabelGeometry` (Gui/NodeGraph.h, NodeGraph35.cpp) so the GUI script can read label geometry.
- 2026-12-26 (natron-executor-2): gate1 green on 5b201f6a43 (ctest 1722/1722 with LiveTextureUdimTest passing on retry; m653_pipe_labels 240/240, pipe_grab 394/394). Six style screenshots sent to the user for the P3 pick; GUI bench comparison deferred to the P3 gate, since the temporary preferences go away there.
- 2026-12-26 (user): keep Middle for connected pipes with a small legibility treatment; the real problem is dangling input labels (unreadable with the node selected, overlapping each other); mid-pipe labels must draw in Vertical and Ports node styles too. P3 rewritten accordingly.
