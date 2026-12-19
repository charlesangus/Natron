# M477 - Lens Cross-Section Panel

A live cross-section of the selected traced lens at the top of the tab that holds the lens knobs: the Bokeh tab on ZDefocus, the Lens tab on Defocus (user, 2026-11-16). It draws the elements, the iris, the sensor plane at the current focus, and ray fans for the centre and the corner of the frame, with blocked rays in red. It updates as focus, f-stop, film format, coverage and the creative knobs change (Higx Optics parity). It reuses M463 - Bundled Lens Database's browser diagram, moved into a shared widget, and is a custom knob type made through `KnobGuiFactory`, as `Gui/KnobGuiColorWheelGrid.{h,cpp}` is.

Deps: M292 - Traced Lens Bokeh, M473 - Lens Camera And Focus Controls (format, Filmback Offset, coverage), M474 - Traced Lens Creative Aberrations (perturbed ray landings), M476 - Traced Anamorphic Bokeh (the meridian toggle).

## Scope

**In:**
- `Gui/LensDiagramWidget.{h,cpp}`: the browser's QPainter diagram moved into a widget, plus the sensor plane, ray fans for given field heights, rays coloured by fate (passed or blocked, the blocked part in red), and an optional aperture and front-filter position.
- An engine-side `LensDiagramData` (prescription, stop semi-diameter from f-stop, image-plane position from the focus, corner field from the film format and coverage, `PupilTerms`) that the nodes provide, so the GUI never reads knobs itself.
- A knob type for the diagram (no value, not animatable, not saved) with a `KnobGui` through `KnobGuiFactory`. It is collapsible, shown only while a traced lens is selected, and sized to fit 1920x1080 with the panel open.
- Ray tracing for the drawing on a worker thread, cancelled and restarted when an input changes.

**Out:**
- The diagram in the lens browser stays as M463 built it, now using the shared widget.
- Drawing in the viewer: none.

**Edge cases:**
- Procedural lens, or a lens error: the knob is hidden.
- Rapid knob drags: only the latest request draws; stale results are dropped.
- Anamorphic lenses (M476 - Traced Anamorphic Bokeh): the y–z meridian is drawn, with a toggle for x–z.

**Assumptions:**
- Unconfirmed: 15 rays per fan at 3 field heights (centre, half, corner) read clearly at the panel's width.

## Phase 477.1: Diagram

- [x] M477.P1.T1 — Shared lens diagram widget (71fc806310, 0e6b2af109)
  - files: `Gui/LensDiagramWidget.{h,cpp}` (new), `Gui/LensBrowser.{h,cpp}`, `Gui/CMakeLists.txt`
  - approach: Move the browser's cross-section painting into `LensDiagramWidget`. Add the sensor plane, ray fans at given field heights traced with `Optics::traceSequential` (with optional `PupilTerms`), and rays drawn grey up to their last valid surface and red from where they are blocked. The browser uses the widget unchanged in look.
  - verify: `Tests/gui/m463_lens_browser.py` still passes and its screenshot is unchanged in layout; a new widget test draws Petzval with a corner fan and checks that some red pixels exist at f/1.4 and none on axis.
  - size: M

- [x] M477.P1.T2 — Lens diagram knob type (bcdd98e37a, 0e6b2af109)
  - files: `Engine/KnobTypes.{h,cpp}` (a `KnobLensDiagram` type), `Engine/Optics/LensDiagramData.h` (new), `Gui/KnobGuiLensDiagram.{h,cpp}` (new), `Gui/KnobGuiFactory.cpp`, `Gui/CMakeLists.txt`
  - approach: Follow `KnobGuiColorWheelGrid`'s pattern for a custom knob GUI. The knob holds a `std::function<LensDiagramData(TimeValue)>` the node sets, and signals a refresh. The GUI wraps `LensDiagramWidget`, has a collapse arrow, and recomputes on a worker thread on refresh, cancelling the previous run. The knob has no value, isn't animatable, and is never serialised.
  - verify: a native GUI test (under Xvfb) creates a test node with the knob, sets data, and checks the widget renders and a refresh replaces the drawing; a project save and load round-trips with no diagram data in the file.
  - size: L

## Phase 477.2: Nodes

- [x] M477.P2.T1 — Wire the diagram into ZDefocus and Defocus (a98e10e889, b088271d25, 0e6b2af109, d92050f004)
  - files: `Engine/Nodes/Filter/ZDefocus.{h,cpp}`, `Engine/Nodes/Filter/Defocus.{h,cpp}`, `Tests/gui/m477_lens_diagram.py` (new)
  - approach: Add the knob at the top of the tab holding the lens knobs, visible only for a traced lens. Provide `LensDiagramData` from the knobs at the current time, and refresh it on changes to the lens, f-stop, focus, format, coverage or creative knobs.
  - verify: the GUI script under Xvfb selects Petzval on ZDefocus, screenshots the diagram at f/1.8 and f/8 and at two focus distances, and checks the panel fits 1920x1080; screenshots are collected for F13 - ZDefocus Rework's UAT.
  - size: M

**Verification gate:** the full build and `ctest` pass; the lens browser's GUI script still passes; the diagram GUI script passes, and its screenshots are collected at F13 - ZDefocus Rework's UAT.

## Decisions

- 2026-11-16 — **At the top of the lens tab in the panel (user, /cat-plan grill).**
- 2026-11-16 — **A knob type through KnobGuiFactory (planner, code finding):** `KnobGuiColorWheelGrid` is the precedent for a custom knob widget; native nodes have no other panel-widget hook.
- 2026-12-18 — **ZDefocus has no Bokeh tab (PM, code finding):** its lens knobs all sit on the single Controls page, so the diagram goes at the top of Controls; on Defocus it tops the Lens page, which holds the f-stop, focus and film knobs it reads.
- 2026-12-18 — **Diagram sensor plane is the render's (PM):** the image-plane z is computed by the same function `LensTable::build` uses, best-focus refinement included, and the diagram redraws on frame change so animated lens knobs stay in step.
- 2026-12-18 — **Widget test opens to the design stop, not f/1.4 (PM, gate finding):** the render clamps the stop to the lens's design stop (`LensTable.cpp`), and petzval100's is f/2.4; at f/1.4 its front group truly clips the axial beam. The on-axis "no red" check runs at the design stop, and fans are aimed at the real stop crossing rather than the paraxial pupil, which had pushed the marginal rays past the stop.
- 2026-12-18 — **Render focus stays the render's (PM, review of the diagram wiring):** an intermediate refactor had moved the best-focus search onto the bare trace system, which would have shifted every traced-lens render. It was reverted. The render keeps its original search on its green channel, exposed as `LensTable::focus()`, and the diagram reads its sensor plane from that; `LensDiagramFocus_Test` asserts equality.
- 2026-12-18: Gate accepted as ctest 1350/1350 green on 0e6b2af109 (run 50417892619) plus all three GUI scripts green on d92050f004 (run 50426875492: m463 24/24, m477 31/31, m292 137/137). Run 50426875492's ctest leg hit the 45-minute step cap twice at 1348/1352 with no failure on a ~25% slower runner; the only change between the SHAs is the 2-line lens browser filter fix in `Gui/LensBrowser.cpp`, which no ctest covers. Branch: milestone/m477-lens-cross-section-panel.
- 2026-12-19: Review round 1 on PR #721 (Claude opus; Codex out of quota): 11 findings, all fixed in a1a3b9db93. The provider runs on the worker thread, refreshes are coalesced, a diagram left stale while hidden refreshes on show, and the focus test checks against a closed-form focus. Its gate (run 50441692965) passed all three GUI scripts (m477 39/39). ctest reached 1348/1352 with no failure before the 45-minute step cap; the 4 tests it never reached are unrelated to this branch. Full PR CI is the final bar before merging into the F13 branch.
- 2026-12-19: Merged into feature/f13-zdefocus-rework as 321f950d6f (PR #721, PR CI run 50455324446 green). Screenshots go to F13 UAT.
