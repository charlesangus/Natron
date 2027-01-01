# M937 - Texture Paint Sharpen Button

Add a Sharpen tool button to the viewer's brush toolbar, next to Blur, so Sharpen can be picked while painting textures in 3D, then cover Sharpen in the per-brush bench. Scouting found the stub's premise is off in one place: the 2D roto toolbar has no Sharpen button either. `RotoPaintBrushKnobs::createToolKnobs` (`Engine/RotoPaintInteract.cpp:443-520`) builds Blur and Smear in `EffectToolButton` but no Sharpen knob, and `RotoPaintInteract::getToolFromAction` (`:596-615`) has no `eRotoToolSharpen` mapping. The viewer toolbar is knob-driven and shared by the 2D RotoPaint node and the 3D texture-paint views, so one new knob serves both. Everything downstream of the tool already handles `eRotoToolSharpen`: `isPaintBrushTool` (`Gui/SceneViewport.cpp:26139`), `USDTexturePaintInteract.cpp:165`, `RotoPaintInteract` stroke setup (`:870`, `:911`), `TexelSplat.cpp:4228` (to `DevicePaint::Mode::sharpen`) and `GpuTexelPaint.cpp:2351,2674` with `paint_blur.slang`. So this milestone is the missing knob, the tests that list the toolbar, and the bench.

Found in the PR #671 review of M845 - GPU Clone And Smear Brushes (change-request, 2026-12-15, natron-executor-3); also on `ship/f11-texture-painting`.

## Scope

**In:**
- The toolbar action that sets `eRotoToolSharpen`, next to Blur.
- Sharpen in the bench's brush map and checks.

**Assumptions:**
- UI sign-off needs a screenshot of the toolbar shared with the user.

## Phase 1.1: The Sharpen tool button

- [x] M937.P1.T1 — Add the Sharpen tool knob and update the toolbar-listing tests
  - files: `Engine/RotoPaintInteract.h`, `Engine/RotoPaintInteract.cpp`, `Tests/RotoLayer_Test.cpp`, `Tests/Scene/RotoPaintHost_Test.cpp`
  - approach: In the header add `kRotoUIParamSharpenToolButtonAction "SharpenTool"`, `...Label "Sharpen Tool"`, `...Hint "Draw with the pen to sharpen the source image"` after the Blur block (`:75-77`) and `KnobButtonWPtr sharpenAction;` beside `blurAction` (`:250`). In `createToolKnobs` add a block mirroring Blur (`:471-483`) between Blur and Smear (so the menu reads Blur, Sharpen, Smear): checkable, `setDefaultValue(false)`, `setSecretByDefault(true)`, `setEvaluateOnChange(false)`, `setIsPersistent(false)`, icon `NATRON_ICONS_PATH "lucide/focus.svg"` (exists; no sharpen-specific icon ships), added to `effectToolButton`, stored in `sharpenAction`. In `getToolFromAction` (`:608`) add `else if (k == sharpenAction.lock()) *tool = eRotoToolSharpen;`. No per-tool shortcut: Blur and Smear have none, the `EffectToolButton` group owns `X` (`:540`). Update `RotoLayer_Test.cpp` (`paintNames` ~`:679`) and the name list in `RotoPaintHost_Test.cpp` (~`:93`) to include `EffectToolButton/SharpenTool` / `SharpenTool` between Blur and Smear. In `RotoPaintHost_Test.cpp`, using its `pickPaintTool` helper, add one test that picking `sharpenAction` makes `selectedTool == eRotoToolSharpen`. Old bundled gtest: no `GTEST_SKIP`, no `INSTANTIATE_TEST_SUITE_P`.
  - verify: `tools/ci/local/syntax-check.py --root <wt> Engine/RotoPaintInteract.cpp Tests/RotoLayer_Test.cpp Tests/Scene/RotoPaintHost_Test.cpp` is clean; the two edited test files list the knob in the same order as `createToolKnobs`; ctest in the gate runs `RotoLayerTest.RotoPaintToolbarKnobsKeepTheirNamesAndOrder` and the new pick test.
  - size: M

## Phase 1.2: Bench and toolbar screenshot

- [x] M937.P2.T1 — Add Sharpen to the m819 brush map and its documentation
  - files: `Tests/gui/m819_paint_perf.py`
  - approach: Add `"Sharpen": "SharpenTool"` to `BRUSH_TOOLS` (`:124-126`) and `"Sharpen"` to `PAINT_DEPENDENT` (`:127`; Sharpen reads the paint beneath, like Blur, so it needs the pre-paint strips). Add Sharpen to the brush lists in the module docstring (`:7-8`, `:81`, `:96`: "Blur, Sharpen, Smear, Dodge and Burn the strips' edges..."). `pick_brush` (`:500-517`) finds the action by `data[1] == tool_id` in the visible `ViewerToolButton`s, so it needs no change. The existing per-stroke visibility check (`:808-812`) and the stroke-area-changed check (`:828-830`) apply to every brush and so cover Sharpen; do not weaken them. Do not mark Sharpen info-only (`tools/bench/paint_perf_summary.py:368` does that for Smear alone, since a Smear press changes no pixels; a Sharpen press does).
  - verify: `python3 -I -m py_compile Tests/gui/m819_paint_perf.py`; `PAINT_PERF_BRUSH=Sharpen` passes the `BRUSH in BRUSH_TOOLS` require (`:266`); the full run is in the gate.
  - size: M

- [x] M937.P2.T2 — Add Sharpen's zero-fallback and GPU-path checks to the m819 run
  - files: `Tests/gui/m819_paint_perf.py`
  - approach: The script records `natronGpuDabStrokes` and `natronGpuDabFallbacks` per stroke row (`:180`) but only `tools/bench/paint_perf_summary.py:361-364` reads them, and it only prints them. Read how the script collects PROPERTIES and how the summary tallies `last_counts`, then add, for `BRUSH == "Sharpen"`, a `check()` after the last stroke that the final `natronGpuDabStrokes` is at least the number of landed strokes and `natronGpuDabFallbacks` is zero or empty, with the fallback reasons in the message. If `natronGpuDabStrokes` does not rise for Sharpen, the likely cause is `TexelSplat.cpp:1452`/`:4228` routing, so report it and do not loosen the check. Builds without the properties skip the check, as other checks here do.
  - verify: `python3 -I -m py_compile Tests/gui/m819_paint_perf.py`; in the gate, the `PAINT_PERF_BRUSH=Sharpen` run logs the check as passed and the jsonl last row has zero fallbacks.
  - size: M

- [x] M937.P2.T3 — New GUI script that picks Sharpen from the 3D toolbar and saves a toolbar screenshot
  - files: `Tests/gui/m937_sharpen_toolbar.py` (new)
  - approach: Model on `Tests/gui/m819_paint_perf.py` set-up for the graph (USDRead of `texture-paint-quad.usda` into USDTexturePaint, panel open, Viewer 3D, Direct paint model) but without strokes. Find the visible `ViewerToolButton`s (`widgets_of`) and require that the action with `data[1] == "SharpenTool"` exists in the same button as `BlurTool`, with Sharpen listed immediately after Blur. Trigger it, process events, then require the node's `RotoPaintInteract` tool or the cursor ring reflects Sharpen (use the same property m819 reads for the picked brush, or the action's checked state). Then save a screenshot of the toolbar region, grabbed with `QGuiApplication.primaryScreen().grabWindow` as `stroke_area` does (`:538-547`) with the Effect tool menu opened so Blur, Sharpen and Smear show, to `$NATRON_GUI_TEST_OUT/m937_toolbar.png`, and `report("NOTE m937 toolbar screenshot saved to ...")`. One file only; the PM shares it with the user before sign-off. Visible at the 1920x1080 minimum screen.
  - verify: `python3 -I -m py_compile Tests/gui/m937_sharpen_toolbar.py`; in the gate the script passes and the PNG exists and is non-empty.
  - size: M

**Verification gate:** Remote gate with the usual ctest legs (`RotoLayerTest.RotoPaintToolbarKnobsKeepTheirNamesAndOrder`, the `RotoPaintHost` tests including the new Sharpen pick test) plus GUI scripts `--gui Tests/gui/m937_sharpen_toolbar.py` and `--gui Tests/gui/m819_paint_perf.py` run with `PAINT_PERF_BRUSH=Sharpen` (and `PAINT_PERF_STROKES` left at its default); `Tests/gui/m819_paint_perf.py` with the default Solid and with `Smear` stay green as a regression check on the shared brush map. Linux only. The user signs off on the `m937_toolbar.png` screenshot, shared one file via SendUserFile before sign-off.

## Decisions
- 2026-12-30 — The Sharpen knob goes in the shared `RotoPaintBrushKnobs`, so the 2D RotoPaint toolbar gains Sharpen too: the toolbar is shared and the stroke path already handles `eRotoToolSharpen`.
- 2026-12-30: m819 Sharpen pass run locally against the batch gate AppImage with PAINT_PERF_STROKES=20 (20/20 strokes, 0 failures; GPU-path check skipped, no paint device locally). At 40 strokes the local run hits the 300 s harness limit at about 1.3 s per stroke; latency stayed flat, so it is throughput, not a leak. Smear passed at 40.
- 2026-12-30 (user): the Sharpen icon (focus) is wrong; use an angled triangle or similar.
- 2026-12-30 (user): approved the hand-drawn angled-wedge icon `natron/sharpen.svg`, now used for both the tool menu and the roto panel item. Committed on the batch branch while gate2 ran on the previous commit; it is icon-only, so gate2 stands and the final PR CI builds it.

- 2027-01-01 (user): F59 UAT — toolbar screenshot (Sharpen Tool under Blur) approved.
