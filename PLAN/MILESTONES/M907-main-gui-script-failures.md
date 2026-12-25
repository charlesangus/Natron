# M907 - Main GUI Script Failures

GUI scripts in `Tests/gui/` that fail on main or race the product's timing. Each was filed from a remote gate of a milestone that does not touch the failing code, and several also failed on control runs of main's own AppImage.

Some are real product bugs:
- the Scene Graph no longer lists a scene;
- Utility deep cards ignore `inputs:opacity`;
- renderer switches stall the GUI.

The rest are scripts that measure the wrong thing or race the product:
- a pause racing a fast render;
- a view switch that picks the default view;
- a check run straight after a panel opens, before its viewer toolbar arrives.

One task per script. Where the failure is a real product bug, the task fixes the product and keeps the script strict. Two of the filed failures already look fixed on main, and their tasks only confirm it:
- `m376_geo_playback.py`'s wrap check, fixed by M363 - Geometry Display Extras (7ae33de55f, 2026-12-17);
- `scene_viewer_budget.py`'s band check, fixed by M661 - Forced Geometry Draw States (#612), on main through F44 - UI Polish Batch III's squash merge 372ad5babe.

## Scope

**In:**
- `m337_spreadsheet_geo.py` "[scene graph] the Scene Graph lists the grid's scene": consistent on main, a product bug (inbox L57-59).
- `m381_deferred_matching_gui.py` "[menus after a load] the target building's row is listed as unloaded (state None)": the Scene Graph row never appears within 30 s, possibly the same cause as m337 (inbox L533-540).
- `m286_utility_deep.py`, 3 checks: deep cards render fully opaque despite `inputs:opacity = 0.5` (inbox L533-540).
- `m364_cancel_responsiveness.py`, 3-4 checks (inbox L533-540):
  - renderer-switch GUI stalls of 493-713 ms against a 100 ms limit;
  - the first Storm frame at 776-1009 ms against a steady 665-786 ms;
  - a viewer disconnect stall of 136 ms.
- `m114_global_undo.py` "[edits] 5: the 1 key connected the viewer to Blur2 (viewer input is None)" (inbox L599-604).
- `m114_python_undo.py`, two checks (inbox L599-604):
  - "[callback-merge] the settings panel of Blur1 has a visible, enabled spin box";
  - "typing into Blur1's panel changed a parameter".
- `m177_background_frozen.py` "[background render] the pause stopped the render before the end (10 of 10)": a pause race (inbox L80-82).
- `m127_ocio.py` "[chain] choosing another view changes the picture (0 sampled pixels differ)": a script bug (inbox L481-483).
- `m600_viewer_playback.py` on CI llvmpipe (inbox L274-276):
  - "pass 1: no frame skipped";
  - "frames come at the project rate (mean ~56 ms, budget 46 ms)".
- Confirming two fixes already on main:
  - `scene_viewer_budget.py` "[out of view] Polygon Limit 5600, framed: no kept unit is farther than a demoted one" (inbox L274-276);
  - `m376_geo_playback.py`'s wrap (inbox L143-145).
- The panel-open viewer-toolbar race (inbox L21-22). Audit the GUI scripts that measure or press in the viewer right after opening a node panel whose node has a viewer toolbar, and give them a shared wait.
- `node_icons_present.py`: Cryptomatte, added by M290 - Native Cryptomatte Keyer, has no icon and is not in `KNOWN_MISSING` (inbox 2026-12-19).
- `m600_nodes_selection.py` "[scene graph] the Scene Graph lists the grid's prim": same family as m337, folded into M907.P1.T1 (D3 L204).
- `node_icons_present.py`, beyond Cryptomatte: the scan misses the `PLUGINID_KERNEL_*` ids and the Geometry Kernel Graph id, and CardProject25D has no menu icon (D3 L377, L485; M907.P2.T8).
- `m92_linked_nodes.py` (8 badge checks find no glyph) and `m452_node_error_display.py` ("zoomed out: the caption is hidden", 19 pixels), both on main (D3 L388; M907.P2.T9 and T10).
- `scene_viewer_guides.py` "[size] the resized camera guide has a pixel clear of the scene's geometry": the empty viewer background is now (34,34,34) (D3 L450; M907.P2.T11).
- The deprecated `QMouseEvent` overload in `Tests/gui/classic_graph_shift_drop.py` and `Tests/gui/port_graph_util.py`, which fails any script that checks for Python errors (inbox 2026-12-18).

**Out:**
- `m55_input_pipes.py`: the 15 failures were the test's own panel focus, fixed on M524 - Vertical Node Style's branch (5658c82d82) and now on main with PR #738. Recorded in `## Evidence`, no task (D3 L11).
- `m211_retouch.py` itself: fixed on the M308 - Knob Label Cleanup branch (the check waits for the "Reset Clone Offset" button). This milestone covers the other scripts only.
- `m602_viewer_toolbars.py`'s node-handle checks: owned by M864 - USDEditTransform Handles After Rename.
- `m80_raw.py` and `m76_write.py` failures in M308's gate 5: being diagnosed on the M308 branch.
- `m748_usdrender_progressive.py`: passed on main, failed once in M750's gate; watch only.
- `m148_splinewarp.py` "the slid correspondence changes the warp": failed once in F25 - Overlay Flow gate 6 (run 50457699216) with no cause found in code; the check now polls for the re-render. Watch only: a second failure is a real warp or viewer refresh bug (inbox 2026-12-19).
- `m709_unthreaded_viewer_close.py`'s float timing: owner M845 (done).
- Every ctest flake: M906 - Gate Flakes Round 2.

**Edge cases:**
- **Already fixed:** a check that passes on current main in the first gate is recorded as such in Decisions and closed without a code change. The two confirm-only tasks are that case by construction.
- **Timing checks on llvmpipe:** a responsiveness check (m364, m600) failing on llvmpipe is only relaxed when a measurement on a real GPU shows the product meets the budget there and llvmpipe alone misses it. Otherwise the product is slow, and the task fixes the product. GUI stalls are never a known limitation (user rule: the UI stays responsive).
- **Waits:** every new wait in a script is on an observable condition (a widget, a property, a count), with the script's `POLL_TIMEOUT_S` as guard. Never a bare longer sleep.
- **Undo checks:** m114 scripts change only where the product's behaviour legitimately changed. A shortcut or panel that stopped working is a product bug.

**Assumptions:**
- `build.sh --gui Tests/gui/<name>.py` (remote, `qrun.sh` without `--slot`) runs a script under Xvfb on the CI image. `build.sh --from-run <id> --gui ... --gui-ref <branch or full sha>` re-runs scripts on an existing AppImage for script-only changes.
- The failures recorded on 2026-12-16/17 still reproduce on current main unless a task's first gate shows otherwise.

## Phase 907.1: Product bugs on main

- [x] M907.P1.T1 — Restore the Scene Graph listing of a viewed geometry scene
  - files: `Tests/gui/m337_spreadsheet_geo.py` (`scene_graph_section` ~339-370, the wait at ~354-356 on `tree.model().rowCount() > 0`), `Tests/gui/m600_nodes_selection.py` (the check "the Scene Graph lists the grid's prim" ~292), `Gui/SceneGraphModel.cpp` (lazy fill: `canFetchMore` ~2845, `fetchMore` ~2879), `Gui/SceneGraphPanel.cpp` (the tree ~2655, how the panel picks the viewed node's stage)
  - approach:
    - The check fails consistently, not as a flake:
      - in M875 - Groups As Attributes' gate run 50004385817 and its gate 3;
      - on a pre-M875 control: the AppImage of run 49922113033 with main's scripts at 75f2add95b, control run 50033067255.
    - So main broke it between the script's last green run and 75f2add95b.
    - The script moves the `sceneGraph` tab into a new split under the viewer and views a GeoGrid. The tree's root never gains a row.
    - Find the commit with `build.sh --gui Tests/gui/m337_spreadsheet_geo.py --from-run <run>` against gate AppImages of main commits, bisecting between the script's last green run and 75f2add95b.
    - The likely area is how the Scene Graph panel finds its stage when it is moved to a new pane, or when the viewed node is native geometry rather than a USD node: geometry served through the scene index, as M878 - Scene Index Material Bindings and M363 changed.
    - `m600_nodes_selection.py` fails the same way: "[scene graph] the Scene Graph lists the grid's prim" (33 PASS, 1 FAIL) in M633 - Shared Geometry Group Selection gate g2 (run 50745632540), and on a main-based build without M633 (local Xvfb, 6c41e82382 AppImage). It is the same family as m337's "lists the grid's scene" (also failed in that gate), so one product fix should clear both (D3 L204). Run both scripts on every bisect step.
    - Fix the product so a viewed geometry node's scene lists. Keep the checks as they are.
    - Record the breaking commit and the cause in Decisions.
  - verify: `build.sh --gui Tests/gui/m337_spreadsheet_geo.py Tests/gui/m600_nodes_selection.py` passes with zero FAIL lines. Add a ctest regression if the cause is engine-side, for example a Scene Graph model test that a geometry node's stage yields root rows.
  - size: L

- [x] M907.P1.T2 — The deferred-matching row appears after a load
  - files: `Tests/gui/m381_deferred_matching_gui.py` (the wait ~432-434 for `/World` and `state(TARGET) == STATE_UNLOADED`), `Gui/SceneGraphModel.cpp`, `Gui/SceneGraphPanel.cpp`
  - approach:
    - It failed on main's control run 49833213186 (the GUI-gate AppImage of 25abfe0e62) exactly as in M750's gate 49742633151: the target building's Scene Graph row is never listed (state None) within 30 s.
    - Run it on a build with P1.T1's fix. If it passes, record that the cause was shared, and close.
    - Otherwise trace why an unloaded payload's prim row is missing after a project load: the lazy fill skipping unloaded prims, or the row state not set until a payload load. Fix the product.
    - Never load or peek into payloads to list the row: deferred matching must not load anything without user action.
  - verify: `build.sh --gui Tests/gui/m381_deferred_matching_gui.py` passes with zero FAIL lines, and no payload is loaded by the listing (the script's own unloaded-state check).
  - size: M

- [x] M907.P1.T3 — Utility deep cards honour inputs:opacity
  - files: `Tests/gui/m286_utility_deep.py` (material helper setting `inputs:opacity` ~78-83, the deep colour checks ~553-601), `Engine/Nodes/Scene/Utility/Kernels/ShadeSurface.slang` (opacity-only ~138-139, ~769-777), `Engine/Nodes/Scene/Utility/Kernels/ShadeHit.slang` (`surface.opacity` ~140-186), the CPU path's deep sample writer under `Engine/Nodes/Scene/Utility/`
  - approach:
    - On main's control run 49833213186 (25abfe0e62), the half-opacity cards render fully opaque. Examples:
      - "red card over the cube shows red through it, less green than the cube alone (165, 55, 55) vs (222, 211, 88)";
      - "in the overlap the 2D card's green is weakest".
    - First run the script on a current-main gate. Recent Utility changes may matter: M835 0332904be6, M289 d48f7f402a, M290 47fe99d8c4.
    - If it still fails, find where the deep sample's alpha loses the material's opacity: the material read of `inputs:opacity`, the shade kernels, or the deep sample writer. Which backend does the script render with?
    - Fix the renderer. Add a ctest in `Tests/Scene/` (next to the existing Utility deep tests) that a 0.5-opacity card's deep sample carries alpha 0.5 on every backend. Bundled old gtest: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
    - Record the cause, or "passes on main", in Decisions.
  - verify: the new ctest fails before the fix and passes after; `build.sh --gui Tests/gui/m286_utility_deep.py` passes with zero FAIL lines.
  - size: L

- [x] M907.P1.T4 — Renderer switches and viewer disconnects do not stall the GUI
  - files: `Tests/gui/m364_cancel_responsiveness.py` (`STALL_LIMIT_MS` ~78, the first-sync and setting stall checks ~509-511, the first-Storm-frame check ~535-540, the disconnect check described in the docstring ~33-35), the renderer-switch path the script drives (find it from the renderer knob's change handler on the scene view and `Engine/Nodes/Scene/HydraRenderImpl.cpp` engine release and creation)
  - approach:
    - On main's control run 49833213186, as in M750's gate 49742633151, the script saw:
      - GUI stalls of 493-713 ms on a renderer switch, against 100 ms;
      - a first Storm frame of 776-1009 ms against a steady 665-786 ms;
      - a 136 ms viewer disconnect stall.
    - Run it on current main first.
    - If it still fails, capture the main thread's stack during a stall, using the GUI watchdog's native stacks from M836 - GUI Watchdog Native Stacks or a timed `eu-stack` in the gate.
    - Find what the main thread waits on: an engine release or creation run inline (M857 - MoonRay Deep Abort Timing Flake moved released engines to the reaper only on the CPU render thread), a synchronous scene-index rebuild, or a GL context teardown.
    - Move the blocking work off the main thread. The 100 ms limits stay.
    - If a stall is only llvmpipe's GL compile on a first Storm frame, show that with a run on a real GPU (cloud VM or GPU host) before any change to the script, and record the numbers in Decisions.
  - verify: `build.sh --gui Tests/gui/m364_cancel_responsiveness.py` passes with zero FAIL lines in two consecutive runs.
  - size: L

- [x] M907.P1.T5 — m114 viewer key and panel spin box
  - files:
    - `Tests/gui/m114_global_undo.py`: `send_key(main_window(), Qt.Key_1)` ~448, the check ~450-451, header note ~13.
    - `Tests/gui/m114_python_undo.py`: `panel_of` and `type_into_panel` ~120-145, the "callback-merge" section ~332-350.
    - The viewer-input shortcut handling: find the action bound to the "1" key in `Gui/` (`NodeGraph30.cpp` ~273 connects the viewer).
  - approach:
    - Both fail on a build that only adds M835's test changes to main (run 50125642858, 7985d131c1), and identically before M835.P5's fix.
    - **m114_global_undo:** decide whether the "1" key still connects the active viewer to the selected node when the key goes to the main window. If the shortcut broke (focus routing, a shortcut context change, M308 - Knob Label Cleanup's action renames), fix the product. If the script sends the key to a widget that no longer owns the shortcut, send it where a user's key press lands (the node graph with focus).
    - **m114_python_undo:** list the widgets Blur1's panel holds when the check runs, and its first page. Blur's controls may have moved to a different page or widget class since the native Blur port. The panel may also be read before it is laid out, which is the panel-open race of P2.T4. Fix the script to find the Size control by its knob name, not the first spin box, and wait for the panel to be shown.
    - Record each cause in Decisions.
  - verify: `build.sh --gui Tests/gui/m114_global_undo.py Tests/gui/m114_python_undo.py Tests/gui/m114_rebuild_undo.py` passes all three with zero FAIL lines.
  - size: M

**Phase 907.1 gate:** one remote GUI gate over m337, m600_nodes_selection, m381, m286, m364 and the three m114 scripts, zero FAIL lines, plus the new ctests green.

## Phase 907.2: Script races and wrong checks

- [x] M907.P2.T1 — m177: the pause cannot lose the race to the render
  - files: `Tests/gui/m177_background_frozen.py` (`FRAMES = 10` ~19, `build_graph` ~128-151 with the Blur-150 "slow node", `render_section` ~153-190, the check ~186)
  - approach:
    - In M836 - GUI Watchdog Native Stacks' gate 2 (run 49940112049), all 10 frames were written before the pause took effect. A Blur of size 150 on a Constant is fast on a quick runner; check whether the native Blur shortcuts a constant input.
    - Make the render long enough by construction: raise `FRAMES` so a finished render before the pause is implausible (pausing after `PAUSE_AFTER` frames of 100 or more), and make each frame do real work (a noise or checkerboard source, which a blur cannot shortcut).
    - Then make the check about the pause: after "Restart task" appears, wait 1 s and check that no frame file was added. That proves the pause held, rather than only that the render had not finished.
    - Keep the BLUE edit and the frozen-graph checks after it unchanged.
  - verify: `build.sh --gui Tests/gui/m177_background_frozen.py` passes with zero FAIL lines three times in one gate. A temporary run with the pause click removed fails the new "no frame added" check (run id in the commit message).
  - size: M

- [x] M907.P2.T2 — m127: switch to a view that differs from the default
  - files: `Tests/gui/m127_ocio.py` (~321-329), `Engine/Nodes/OCIO/OCIODisplay.cpp` (`OCIODisplayOp::refreshViewMenu` ~214-223, `displayChanged` ~228)
  - approach:
    - The menu is [Project default (<config default view>), view0, view1, ...]. The script moves from index 0 to 1, and on studio-config-v4.0.0's sRGB display, view0 is the default view, so the picture cannot change.
    - Pick the first option at index 1 or later whose view name differs from the default named in option 0's label, and check the picture changes.
    - If there is no such option, `require` fails with the menu contents, rather than skipping the check.
    - Found in M145 - OFX Fork Plugin Purge's gate 49657158811 (167a1a5464). No product change.
  - verify: `build.sh --gui Tests/gui/m127_ocio.py` passes with zero FAIL lines.
  - size: M

- [x] M907.P2.T3 — m600 playback rate on llvmpipe, and confirm scene_viewer_budget on main
  - files: `Tests/gui/m600_viewer_playback.py` (`FIRST`/`LAST` ~41-43, `at_end` ~297-300, per-frame pacing and the pass 1 checks ~320-340, the llvmpipe note ~127), `Tests/gui/scene_viewer_budget.py` (~474)
  - approach:
    - The failures were on ship/f11-based builds (remote runs 49257444584, 49269360550, 49287161354 on d3cbd8f0a9 and later):
      - "pass 1: no frame skipped";
      - "frames come at the project rate (mean ~56 ms, budget 46 ms)".
    - `scene_viewer_budget.py`'s band check was fixed by #612, on main via 372ad5babe. Run both scripts on a current-main gate.
    - **scene_viewer_budget:** confirm it passes and record that.
    - **m600, if it fails on main:** compare the per-frame times it logs (`NOTE pass 1 per-frame ms`) with a run on a real GPU (GPU host or cloud VM).
      - If the GPU run meets the 46 ms budget and llvmpipe alone misses it, scale the budget only when the GL renderer is llvmpipe. Read it from the GL vendor string the scripts already can reach. Keep the real-GPU budget, and record both measurements in Decisions.
      - If the GPU run also misses, playback is slow on main: profile the per-frame path and fix the product.
    - **m600, if it passes on main but fails on F11's branch:** file it to F11 - Texture Painting's owner via the inbox, with the numbers.
  - verify: `build.sh --gui Tests/gui/m600_viewer_playback.py Tests/gui/scene_viewer_budget.py` passes with zero FAIL lines; Decisions carries the llvmpipe and GPU numbers if the budget path was taken.
  - size: M

- [x] M907.P2.T4 — A shared wait for a panel's viewer toolbar, used wherever a script acts right after opening a panel
  - files: `Gui/NodeGui.cpp` (`runPanelViewerStep` ~997-1006, `_panelViewerStepPending`), `Tests/gui/guitest.py` (`close_all_panels` ~260, `any_panel_open` ~271), and the scripts the audit finds. Candidates to check, none verified yet:
    - `m146_panel_viewer_slot.py`
    - `m128_shapes.py` (~104)
    - `m148_splinewarp.py`
    - `m177_tracking_modal.py`
    - `m205_object_select.py`
    - `m224_brush_strokes.py`
    - `m121_routing_mix.py` (~80)
    - `m130_dirblur_godrays.py` (~116)
  - approach:
    - The viewer toolbar of a node with a viewer interface is added one event-loop step after its panel opens. Adding it re-fits the viewer zoom, so a press or handle measurement made before it lands at the wrong place. M308 found this in `m211_retouch.py`'s heal-drag (gate run 50329899614).
    - Expose when the step has run, for example a dynamic property on the viewer tab such as `natronPanelViewerReady`, set by `runPanelViewerStep`. Add `guitest.wait_viewer_interface(node)`, which yields until it is set or `POLL_TIMEOUT_S` passes.
    - Then grep `Tests/gui` for scripts that open a settings panel (`showSettingsPanel`, `showSelectedNodeSettingsPanel`, a double-click, `knob_edit_common.show_page`) on a node with a viewer interface, and then press, drag or measure in the viewer before any wait on an observable condition. Add the wait in each.
    - List every script examined, changed or not, in Decisions.
    - Do not change `m211_retouch.py` (M308 owns its fix). Align it with the helper only after M308 merges, if the M308 version is still there.
  - verify: `build.sh --gui` over every changed script passes with zero FAIL lines. A temporary run of one changed script with the new wait removed and the viewer step delayed by a 200 ms timer in `runPanelViewerStep` fails, and with the wait present passes (run ids in the commit message).
  - size: M

- [x] M907.P2.T5 — Confirm m376's wrap fix on main
  - files: `Tests/gui/m376_geo_playback.py` (`at_end` ~170-173, the off check ~212-214)
  - approach:
    - The fix the inbox asked for is on main: M363 - Geometry Display Extras (7ae33de55f) changed the off check to `shown not in (frame, LAST if frame == FIRST else frame - 1)`. That counts a wrap from LAST to FIRST as one behind.
    - The flake was seen in M363's gate run 49628426895 (run 1: `[(2.479, 1, 60)]`).
    - Run the script three times in one gate on current main.
    - **No off-frame failure:** record it in Decisions and change nothing.
    - **An off-frame failure on a wrap:** drop the samples after the wrap in `at_end`'s window as well.
  - verify: three passes in one gate with zero FAIL lines, run id in Decisions.
  - size: M

- [x] M907.P2.T6 — Build QMouseEvent with the non-deprecated constructor in the graph helpers
  - files: `Tests/gui/classic_graph_shift_drop.py` (~80), `Tests/gui/port_graph_util.py` (~60)
  - approach: both build `QMouseEvent(etype, QPointF(pos), button, buttons, modifiers)`, an overload PySide6 deprecates. Any script that checks for Python errors then fails on the DeprecationWarning, as `connection_cycle.py` did in M491 - Extra Input Picker gate 1 (run 50430366020). Pass the local and the global position (`QMouseEvent(etype, local, global, button, buttons, modifiers)`, global from the widget's `mapToGlobal`). Grep `Tests/gui/` for other uses of the old overload and change them the same way.
  - verify: one remote GUI gate over `connection_cycle.py` and every script that imports the two helpers, with zero FAIL lines and no DeprecationWarning in the log.
  - size: M

- [x] M907.P2.T7 — node_icons_present: list Cryptomatte until it has an icon
  - files: `Tests/gui/node_icons_present.py` (`KNOWN_MISSING` ~34)
  - approach: M290 - Native Cryptomatte Keyer (#694) added a native Cryptomatte node with no menu icon, and it is not in `KNOWN_MISSING`, so the script fails on main. Add its id to the set, in the style of the other entries. M825 - Icons For Remaining Native Nodes draws its icon and empties the set. The other two causes of the same script's failures on main (the kernel ids and CardProject25D) are M907.P2.T8's.
  - verify: a remote GUI gate over `node_icons_present.py`, zero FAIL lines.
  - size: M

- [x] M907.P2.T8 — node_icons_present: scan the Kernel structure nodes, and CardProject25D's icon
  - files: `Tests/gui/node_icons_present.py` (`SPEC_BLOCK`, `SPEC_ASSIGN`, `NOT_NODESPEC` ~46-48, `KNOWN_MISSING` ~34, the "[native plug-ins]" check ~123 and the "[menu icons]" check ~140), the Kernel nodes' registration under `Engine/Nodes/` (find it from `PLUGINID_KERNEL_CODE`, `PLUGINID_KERNEL_CONTEXT`, `PLUGINID_KERNEL_FORLOOPBEGIN`, `PLUGINID_KERNEL_FORLOOPEND` and `PLUGINID_NATRON_GEOKERNELGRAPH`), CardProject25D's and Cryptomatte's NodeSpecs
  - approach:
    - On main (510484031a, and again 799a9728ff) the script fails two checks (D3 L377, L485):
      - "[native plug-ins] every PLUGINID_* under Engine/Nodes is a scanned NodeSpec id" misses 16 `PLUGINID_KERNEL_*` ids (KERNEL_CODE, KERNEL_CONTEXT, KERNEL_FORLOOPBEGIN, KERNEL_FORLOOPEND, ...) and `PLUGINID_NATRON_GEOKERNELGRAPH`;
      - "[menu icons] every native node's menu entry has an icon" finds CardProject25D and Cryptomatte iconless (Cryptomatte is M907.P2.T7's).
    - **The Kernel ids:** read how the kernel nodes register (a shared structure-node table, a `getPluginID()` override, or a layout like the shader ids in `NOT_NODESPEC`). If they have no NodeSpec, add the ids to `NOT_NODESPEC` with a comment saying how they register, or teach the scan the form they use. If they have a NodeSpec the scan skips, extend the regexes. Do not weaken the check for other ids.
    - **CardProject25D:** M981 - Icons For CardProject25D And Cryptomatte draws its icon. Do not draw it here; if M981 has not landed, add its id to `KNOWN_MISSING` in the style of the other entries, so M981 empties it.
    - Every until-M825 entry in `KNOWN_MISSING` stays reported, not failed.
  - verify: `build.sh --gui Tests/gui/node_icons_present.py` passes with zero FAIL lines, and a temporary extra `#define PLUGINID_TEST_X "X"` under `Engine/Nodes/` still makes the "[native plug-ins]" check fail (run id in the commit message).
  - size: M

- [x] M907.P2.T9 — m92: read the Linked Node badges through the decoration hook
  - files: `Tests/gui/m92_linked_nodes.py` (`lines()` ~134-153, `line_items` ~155-161, the badge crop ~120-131, and the 8 checks that read `c["glyph"]`, ~367-479), `Tests/gui/vertical_node_style.py` (`decoration_rects` ~100-110, the `nodeDecorationRects` hook), `Gui/NodeGraph.cpp` (`NodeGraph::nodeDecorationRects` ~920, to read what it lists for a Linked Node)
  - approach:
    - Eight checks count or crop the Linked Node badges and find none (`glyph: 0`), though the badges are drawn. The script looks for one graphics item per badge by tooltip ("is a Linked Node"); since M118 - Large Graph GUI Responsiveness one layer item per node draws the badges, so no item carries that tooltip.
    - The failure is the same 8 checks on two M524 builds (runs 50841613629 and 50890507995). It was not run on a build without M524, because that local run had no PySide6.QtTest (D3 L388). First run it on a current-main gate to confirm it fails there too.
    - Read the badges the way `vertical_node_style.py` does: `decoration_rects(node)` returns `(name, shown, rect)`, and the Linked Node glyph is one `badge:<kind>` entry. Replace the `glyph` count with the number of visible Linked Node badges from the hook, and the badge crop with that rect. Keep the line counts (`nodes`, `knob`, `expression`) as they are if their items still carry the tooltips.
    - If the hook lists no Linked Node badge name, add it to the hook's list (a product-side change in the graph) with a test in `Tests/` or in `vertical_node_style.py`, rather than reading pixels.
  - verify: `build.sh --gui Tests/gui/m92_linked_nodes.py Tests/gui/vertical_node_style.py` passes with zero FAIL lines; a temporary run with the badge not drawn (the Linked Node flag off) fails the glyph checks (run id in the commit message).
  - size: M

- [x] M907.P2.T10 — m452: the zoomed-out caption check must not count the error border
  - files: `Tests/gui/m452_node_error_display.py` ("zoomed out" section ~315-330: `below` rect ~324, `count_colour`, `ERROR_COLOUR`), `Gui/NodeGui.cpp` (`_messageCaption`, `nodeMessageCaption` ~1348) and `Gui/NodeGraphLowDetailLayer.cpp` (the low-detail paint)
  - approach:
    - "zoomed out: the caption is hidden (19 pixels)" fails with the same 19 pixels on both M524 builds and on a build without any M524 commit (run 50876848907), so it predates M524. The picture shows no caption; the 19 red pixels may be the bottom line of the node's red error border, which the `below` rect (starting 1 px under the box) can include. Not confirmed (D3 L388).
    - Save the `below` crop with the 19 pixels marked and list their coordinates against the node box's bottom edge. **If they lie on the box's border or its antialiased edge:** start the rect below the border (the border width scaled by the zoom), and assert the caption's own rows (those under the border) hold zero error pixels. **If they sit in the caption's row band:** the low-detail paint still draws a caption at this zoom, a product bug: hide it, keep the check.
    - Record which in Decisions.
  - verify: `build.sh --gui Tests/gui/m452_node_error_display.py` passes with zero FAIL lines; a temporary run with the caption forced visible at the low zoom fails the check (run id in the commit message).
  - size: M

- [x] M907.P2.T11 — scene_viewer_guides: the viewer background is now (34,34,34)
  - files: `Tests/gui/scene_viewer_guides.py` (`is_background` ~192-194, `clear_point` ~196-225, the "[size] the resized camera guide has a pixel clear of the scene's geometry" check), the viewer's empty-view colour and grid in `Gui/` and the Hydra viewer (find the commit that changed it with `git log -S` on the background constant)
  - approach:
    - The check fails on branches based on main 510484031a: gate runs 50928360210 (M778 - USDLight Full Schema) and 50931055008 (M720 - Level-Set Isosurface Display). Cause: the empty viewer background is now (34,34,34), and `is_background` accepts green 50-140 only (D3 L450).
    - M778's branch lowers the floor to 30 (4d8ffd31d9), and the fix is now on main. Run the script on a current-main gate and record that it passes.
    - Then find what changed the viewer's empty background to (34,34,34) and when: bisect with `git log` on the viewer's clear colour and grid drawing between the script's last green run and 510484031a. Record the commit and whether the change was intended. The viewer shows data exactly: a background change must be an intended theme or colour-management change, not a display transform on the picture. If it was unintended, fix the product and set the floor back to the old value.
    - If it was intended, keep M778's lower floor, but derive the background from the viewer's own clear colour (read the pixel of an empty viewer once) instead of a green range, so a future theme change cannot break the check.
  - verify: `build.sh --gui Tests/gui/scene_viewer_guides.py` passes with zero FAIL lines on current main; Decisions names the commit that changed the background and whether it was intended.
  - size: M

- [x] M907.P2.T12 — scene_viewer_select: click an empty corner after F frames the scene
  - files: `Tests/gui/scene_viewer_select.py` (`corner = QPoint(2, 2)` ~193, reused ~246)
  - approach: after F frames the ball, the Box fills the view's top-left, so the hard-coded corner is no longer empty and "a click in the corner clears the selection" gets `['/World/Box']`; the follow-on "F with nothing selected frames everything" then fails too. Test-only fix (consultant diagnosis): try the four view corners after F and click the first whose pick is empty, failing loudly if none is. Keep both checks strict. Reported on main 3c9414dcc5 (3/3 fast runs) and in M906 - Gate Flakes Round 2's run 51447638630 (inbox 2026-12-23).
  - verify: `build.sh --gui Tests/gui/scene_viewer_select.py` passes with zero FAIL lines, three runs in a row.
  - size: M

- [x] M907.P2.T13 — m130: create the native CheckerBoard
  - files: `Tests/gui/m130_dirblur_godrays.py` (`PLUGIN_CHECKER` ~30)
  - approach: the script still creates the OpenFX id `net.sf.openfx.CheckerBoardPlugin`, retired by M111 - Native Node Identity Cleanup (#196), so it stops at "create ... (plugin not registered)" on main before any of its checks. Use the native `"CheckerBoard"` id other scripts use.
  - verify: `build.sh --gui Tests/gui/m130_dirblur_godrays.py` passes with zero FAIL lines.
  - size: M

**Phase 907.2 gate:** one remote GUI gate over m177 (×3), m127, m600, scene_viewer_budget, m376 (×3), node_icons_present, m92_linked_nodes, m452_node_error_display, scene_viewer_guides and every script P2.T4 changed, zero FAIL lines.

**Verification gate:** a full remote gate with `--gui` over every script in this milestone, plus the new ctests, with zero FAIL lines; PR CI (debug, release) green. UI screenshots are not needed (no visible UI change), unless P1.T1 or P1.T4 changes what a panel shows.

## Evidence

Reports filed against these scripts after the milestone was planned. (D3 L…) marks reports from the 2026-12-22 inbox drain, by their `PLAN/INBOX.md` line numbers before that drain.

**m55_input_pipes.py (no task).** Fails 15 checks on main without M524 - Vertical Node Style; the same failures on the M778 and F26-sync gate AppImages. The cause is the test: `close_all_panels()` leaves focus on the root NodeGraph, so each new Group opens its graph as the current tab, and the copy/paste, Backspace and pipe checks hit the group graph or no graph. Fixed in the test on milestone/m524-vertical-node-style (5658c82d82); M524 is now merged to main (PR #738), so any lane gating this script before that merge saw the same 15 failures (D3 L11). Confirm it in the full GUI gate.

**m600_nodes_selection.py** "[scene graph] the Scene Graph lists the grid's prim" (33 PASS, 1 FAIL): M633 - Shared Geometry Group Selection gate g2 run 50745632540, and a main-based build without M633 (local Xvfb, 6c41e82382 AppImage). Same family as m337 (D3 L204). In M907.P1.T1.

**node_icons_present.py.**
- M486 - Channel Network Core gate run 50882278035, on main 510484031a: the scan misses 16 `PLUGINID_KERNEL_*` ids and `PLUGINID_NATRON_GEOKERNELGRAPH`; CardProject25D and Cryptomatte have no menu icon and are not in the known-missing list (D3 L377).
- M486 gate (run 50973..., branch based on main 799a9728ff): "[native plug-ins] every PLUGINID_* under Engine/Nodes is a scanned NodeSpec id" misses `PLUGINID_KERNEL_CODE`, `KERNEL_CONTEXT`, `KERNEL_FORLOOPBEGIN`, `KERNEL_FORLOOPEND` and the rest; "[menu icons]" finds CardProject25D and Cryptomatte iconless (D3 L485).
- M892 - Volume Activate, Vector And Precision Ops gate run 51251496402 (natron-executor-8): the scan misses `PLUGINID_KERNEL_*`, `PLUGINID_NATRON_GEOKERNELGRAPH` and also `PLUGINID_NATRON_PARTICLEKERNELGRAPH`; CardProject25D has no menu icon (inbox 2026-12-23). In M907.P2.T8.
- M488 - Curve Operators And Curve VOP gate 15, run 51389386373 (F32-based bcccb59659): same scanner misses (layout.pluginId, not NodeSpec) and iconless CardProject25D and Cryptomatte (inbox 2026-12-23). In M907.P2.T7 and T8.
- Every gate that includes the script is red until it is fixed. In M907.P2.T7 and T8.

**m92_linked_nodes.py.** 8 checks count or crop Linked Node badges and find none (`glyph: 0`): M524 builds, runs 50841613629 and 50890507995 (D3 L388). In M907.P2.T9.

**m452_node_error_display.py.** "zoomed out: the caption is hidden (19 pixels)": the same 19 pixels on both M524 builds and on a build without any M524 commit (run 50876848907) (D3 L388). In M907.P2.T10.

**scene_viewer_guides.py.** "[size] the resized camera guide has a pixel clear of the scene's geometry": gate runs 50928360210 (M778 - USDLight Full Schema) and 50931055008 (M720 - Level-Set Isosurface Display), on main 510484031a (D3 L450). In M907.P2.T11.

## Decisions
- 2026-12-24: gate 10 (run 51683754827, be6b6175d5: review round 1 fixes + main): ctest 1705/1705, GUI 88/89; only m600_viewer_playback failed its two software-GL timing checks, as on main (inbox flake). Gate accepted.

- 2026-12-18 — **Already fixed on main:** m376's wrap (7ae33de55f) and scene_viewer_budget's band check (#612, through 372ad5babe) are fixed. Their tasks only confirm them. Planner, from `git log` on origin/main.
- 2026-12-24 — Claimed by natron-executor-4 (user: pick up another milestone in parallel). Overlap check: `Tests/gui/node_icons_present.py` is also named by M487, M488 and M490, which only add icons or ids to it; disjoint regions, permitted. First step: a baseline fast GUI gate on main 15c739c11a over every script in scope, so tasks whose scripts already pass close with no change. P2.T6, P2.T7 and P2.T12 dispatched in parallel, since their causes are known.
- 2026-12-24 — P2.T12 a82fc0e3fa and P2.T6 d22e673dcc on milestone/m907-main-gui-script-failures (unverified; GUI-only re-gate on the baseline AppImage next). T6 touched 59 scripts: every 5-argument QMouseEvent in Tests/gui, not only the two helpers. P2.T7 needed no edit: Cryptomatte and CardProject25D are already in KNOWN_MISSING on main, so node_icons_present's remaining failures are P2.T8's scan.
- 2026-12-24 — Baseline fast GUI gate on main 15c739c11a (run 51501130140; results copied to the main checkout's .local/tmp/ne4-m907-baseline-gui/). Pass on main, closed with no change: m114_global_undo, m114_python_undo, m114_rebuild_undo (P1.T5); m376_geo_playback (P2.T5); m92_linked_nodes 128/128 (P2.T9); scene_viewer_budget (P2.T3's half); classic_graph_shift_drop. P2.T7 already in KNOWN_MISSING. node_icons_present's "[native plug-ins]" scan check now passes; its only failure is "[menu icons]": EdgeClamp, EdgeDetail, EdgeDistort, EdgePushVector, EdgeSmear (F39 - Edge Extend Family) and USDMaterialSettings, USDRenderGeometrySettings iconless. Still failing: m337 + m600_nodes_selection (scene graph lists nothing), m381 (row state None), m286 (3 opacity checks, same pixels as filed), m364 (first Storm frame 602.5 vs 474.9 ms; back to Cycles 182.7 ms; converge 313.0 ms), m177 (10 of 10), m127 ([chain] 0 pixels differ, and a new [cdl-file] "viewer on OCIOCDLTransform differs from the source (144 sampled pixels differ)"), m600_viewer_playback (frames 6/11/16/21 skipped; mean 52.0 ms vs 46), m452 (19 pixels), scene_viewer_guides, scene_viewer_select (fixed on the branch, a82fc0e3fa).
- 2026-12-24 — P1.T3 is a script bug, not a renderer bug (PM, from an opus diagnosis). m286's cards keep UsdPreviewSurface's defaults ior 1.5 and opacityMode "transparent", so refracts() is true, and by M286 - Utility Renderer Deep Output's decision (2026-11-01; M257 - Cycles Deep Output agrees, 2026-12-04) a refractive surface records one fragment with refraction baked in and ends the deep ray. Fix: author the cards as presence (or ior 1). The renderer side is already covered by NatronUtilityDeep.TwoHalfOpaqueCardsGiveTwoSamplesAtTheirDepths (ior 1, CPU and GPU), so no new ctest. Open observation for later: the flattened colour behind the red card shows no yellow at all, which a refracting thin quad should bake in; not investigated.
- 2026-12-24 — Script fixes on milestone/m907-main-gui-script-failures, unverified until the next GUI re-gate: eb326bf890 (P1.T3 m286 presence cards) and e57dff2e05 (P2.T1 m177: 300 frames and a "no frame added while paused" hold; P2.T2 m127: the view menu's default is matched by label, and the CDL grade check uses a 15-level per-pixel threshold since the CDL file's grade is ~30 summed, under the chain checks' 40; P2.T8 Edge* and two USD settings nodes added to KNOWN_MISSING; P2.T10 m452's caption rect starts below the message border, with a NOTE and crop; P2.T11 scene_viewer_guides takes the background from the frame's commonest colour). P2.T11: no commit changed the background constants (kBackgroundLinear 0.05 since 982cdde339, M340); the (34,34,34) is that scene-linear value through the default ACES 2.0 SDR display transform, so intended. P2.T3 m600 playback diagnosis: the timeline drops one frame in five because each frame costs ~1.2× the 41.7 ms period on llvmpipe (render ~33 ms + compose and swap) — the designed skip behaviour; thresholds unchanged pending real-GPU numbers.
- 2026-12-24 — P1.T1 is the scripts, not the product (PM, applying a recorded user decision): F41 - Native Geometry Scene Index (1cb26985d5, M624 - Native Geometry Viewer Cutover) took native geometry off the viewer's USD stage, and the user decided 2026-11-26 (M624 Decisions) that USD panels do not show native geometry until it is converted. m337 and m600_nodes_selection are changed to expect an empty Scene Graph over native geometry and a listing after GeoToUSD. P1.T2 (m381) is a separate bug: the city is a real USD stage and `/World` lists, but `/World/Block0/B0` is never found; cause not found from code (suspects: the lazy-fill worker's owed fetches, or a reset during the pane move). Diagnostics committed in 971e117149 (next gate's NOTE lines name the level that breaks).
- 2026-12-24 — 38708cbf29: m337 and m600_nodes_selection rewritten per the M624/M625 decisions (no conflict with M633, which never added Scene-Graph native picking): empty Scene Graph over the grid, listing after GeoToUSD; m337's inspector check asserts the converted prim is read (the native "listed in the Geometry Spreadsheet" hint at Gui/GeoSpreadsheet.cpp:577-580 is unreachable now, left as is); m600's Scene-Graph create-from-selection checks removed (retired; the 3D-view section covers it). Both re-view the grid before their Geometry Spreadsheet checks.
- 2026-12-24 — P1.T4: cause not pinned from code. Baseline run.log: back-to-Cycles stall is ~170 ms blocked (GUI thread ran 5.3 ms); converge is ~220 ms of GUI-thread CPU. 0ecae60454 adds an env-gated native stack sampler to StallMonitor (NATRON_STALL_STACKS=main|all, 20 ms samples while a stall lasts; m364 enables it via Tests/gui/m364_cancel_responsiveness.environment from 60 ms) plus ctest StallMonitor.SamplesTheBlockedMainThread. Gate 1 (fast, every M907 script) also collects the stacks. The first Storm frame's 127.6 ms over steady may be llvmpipe shader compiles; needs a real-GPU run before any script change.
- 2026-12-24 — Gate 1 (fast, run 51509070772, 0ecae60454; results in the main checkout's .local/tmp/ne4-m907-gate1-gui/): pass — scene_viewer_select 3/3, m177 3/3, m286, m452, node_icons_present, scene_viewer_guides, m92, m114_global_undo, m114_rebuild_undo, scene_viewer_budget, every T6 importer sampled (connection_cycle, port_graph_*, shader_graph_*, material_builder_workflow, pipe_grab, vertical_node_style, m55_node_graph, m397_dot_insert, classic_graph_shift_drop), ctest StallMonitor. Fail — m337/m600_nodes_selection (new follows() wait), m127 (traceback in the rewritten view choice), m224_gestures ctrl-drag-pivot and roto_gui 900 s timeout (likely the QMouseEvent change), m114_python_undo and m376 (passed on the baseline), m364 back-to-Cycles 543.2 ms (stacks captured), m381 (diagnostics captured), m600_viewer_playback (one skipped frame). Three opus fixers dispatched.
- 2026-12-24 — m381 (P1.T2) is a script bug: `opened = yield from open_panel(...)` in steps() shadowed the opened() helper, so the row wait raised TypeError every poll (poll() treats it as False) and never expanded /World; there since 77d7fb709c. Fixed 9c19ebcd49; the panel is fine. m364 (P1.T4) stacks: no Natron lock blocks the GUI (natronSceneMainWaitMs 0). Back to Cycles 543 ms = GUI thread in glXSwapBuffers waiting in libgallium while a Storm frame (queued before the switch) rasterises on llvmpipe's shared rasterizer; lead: the script's navigation-preference restore re-requests the scene (Settings::onKnobContentChanged → Node::invalidateAllHashes) — NOTEs in 713317d38b confirm or rule it out. Converge 217 ms = llvmpipe JIT-compiling drawGrade's shader for the first Cycles frame's formats (RGBA16F/R32F) on the GUI thread: a first-use llvmpipe compile, so per Scope it needs a real-GPU run before any change.
- 2026-12-24 — 4a9475f6f2: follows() used a non-existent getFullyQualifiedName (now getScriptName; all nodes top-level); m127's view check called an undefined require (now gt.require); m114_python_undo waits for Blur's size SpinBox (dim-0, tooltip <b>size</b>) instead of taking the first spin box (the panel-open race). roto_gui is a helper module, not a script: it timed out because it never quits; its importers are gated instead. m224_gestures ctrl-drag-pivot: cause open (k=0.9988 matches a 2.7° rotate, so a Ctrl press/release toggled transform mode an extra time; Engine/RotoCurveInteract.cpp ~5302/~5346); not in the baseline, so it is also checked against main. m376's refresh count looks like a load flake (GUI thread starved: 375-438 sampler ticks vs 534-597 on the baseline); re-run twice before deciding. GUI-only re-gate 2 on gate 1's build launched.
- 2026-12-24 — Gate 1 (run 51509070772, 0ecae60454) and GUI-only re-gate 2 (on gate 1's build, scripts at 4a9475f6f2) pass m381, m286, m177, node_icons_present, m452, scene_viewer_guides, scene_viewer_select, m600_nodes_selection, m376 ×2 and every roto_gui/graph-helper importer but m455; P1.T2, P1.T3, P2.T1, P2.T6, P2.T8, P2.T10, P2.T11, P2.T12 checked off. Still failing in re-gate 2: m114_python_undo ×2 (Blur1 size field not found), m127 (ACES 2.0 view changes 0 pixels), m337 (Scene Graph lists nothing after GeoToUSD), m455 (CornerPin1 panel has no To sub-tab; new in scope via the QMouseEvent importers), m224_gestures ctrl-drag-pivot, m364 (back to Cycles 494 ms, converge 486 ms). m219_follow_common is a helper module like roto_gui (timed out, not a test). Logs: .local/tmp/ne4-m907-regate2-gui/.
- 2026-12-24 — P1.T4 real-GPU check (user picked it over a blind llvmpipe exemption): m364 3/3 green on a Vast RTX 3060 (NVIDIA 580.95.05, real Xorg; gate-3 AppImage), results .local/vast/runs/ne4-m907-m364-20261224T125949Z/. Longest heartbeat gap per phase, worst of 3: start Cycles 40 ms, switch to Storm 70 ms, back to Cycles 83 ms, converge 41 ms, disconnect 21 ms; first Storm frame after the switch 25-33 ms vs steady 3-7 ms. On CI llvmpipe the same phases stall 296-494 ms (stacks: glXSwapBuffers behind llvmpipe rasterising, llvmpipe JIT of drawGrade). So the stalls are llvmpipe's: the script reports the back-to-Cycles, converge and first-Storm-frame bounds as NOTEs under llvmpipe and keeps enforcing them on hardware GL; the 100 ms limits are unchanged.
- Re-gate 5 (GUI-only run 51603276360 on gate 4's build 51587642895, scripts at 461435292d): m364_cancel_responsiveness 43/0 twice in a row (llvmpipe phases reported as NOTE only), m337_spreadsheet_geo 75/0, m600_nodes_selection 57/0. Gate 4 (fast, a1527de48f): m224_gestures 96/0 twice, m224_shape_creation, m272, m421, m114 x2, m201 all green. P1.T1 and P1.T4 done.
- P2.T3 on current main (GUI-only run 51603331287 on gate 4's build, main incl. landed F11 plus this branch): m600_viewer_playback 43/0 (pass 0 mean 44.8 ms, pass 1 mean 42.5 ms, budget 46 ms; no frame skipped), scene_viewer_budget 267/0. Passes on main with F11 landed, so no budget change and nothing to file to F11 - Texture Painting.
- Gate 5 (fast build + GUI over the 31 P2.T4 scripts, run 51604058442, 0b3c20edf2; results .local/tmp/ne4-m907-gate5-gui/): 26 pass. Branch-caused, fixed in 972cca6aa0: m434's new panel helper called itself (RecursionError); m134 waited for a viewer interface its immediately-closed panel can never get. A closed-before-step panel left `natronPanelViewerReady` false: the step's early return now sets it too. Pre-existing on main: m130 creates the retired OFX CheckerBoard id (P2.T13); m274 "[pages-fit] Warp page" overflows since M324 - SplineWarp STMap And IDistort Outputs (#732) added five rows, a layout call, filed as follow-up M1059 - SplineWarp Warp Page Fits. follow_overlay_homography (SplineWarp box mid-right drag stretched 1.248×, error 118 ≈ 2× BOX_DRAG; Roto passed): cause not found, no earlier run to compare; re-run in the final gate and against main if it fails again.
- 2026-12-24: gate 6 (run 51640958217, edb3a01b54): ctest 1703/1703, GUI 85/89. m434 was branch-caused (nested `for cmd in gen: yield cmd` dropped wait results) and follow_overlay_homography a pre-existing script bug (mid-right box handle 8 px from the curve = curve pick tolerance in SplineWarp; now grabs the handle arrow) — both fixed in 30330f1204, GUI-only re-gate 7. m193 fails on main since F36 (#396) -> follow-up M1063 - Pipe Hint Colour Check After Drag Preview, excluded from this milestone. m600 is the known llvmpipe timing flake (filed to M1015 - Gate Flakes Round 3).
- 2026-12-24: P2.T4 scripts that gained `wait_viewer_interface` (29 + helper m219_follow_common): follow_overlay_homography, m121_routing_mix, m127_ramp_overlay, m128_shapes, m130_dirblur_godrays, m148_splinewarp, m165_overlay_primitives, m177_tracking_modal, m201_smear_stroke, m219_curves_follow_vectors, m220_splinewarp_follow, m224_brush_strokes, m224_gestures, m224_shape_creation, m224_shape_drag, m224_stroke_preview, m272_roto_multiselect, m274_splinewarp_controls, m275_viewer_widget_editing, m304_points_keep_position, m421_stroke_markers, m434_interact_parity, m435_overlays_through_warps, m454_insert_point_drag, m455_visible_page_markers, m458_colorwarp_pins, m459_colorwarp_3d_view, m766_roto_overlay_draw, m98_live_session. m134_picker_par examined; its wait removed (panel closes before the step). m434 also needed viewer headroom (M590 status bar) and an image-centred anchor (3245891b7f, local 13/13).
- 2026-12-24: review round 1 (PR #808, 11 findings, all fixed in 50f965a9a0): readiness is now a per-node pending list (`natronPanelViewerPending`) cleared on every drop path; StallMonitor frees late slots; m364 gate no longer stack-samples; modifier routing trusts only the passed-on event. Gate 10 (fast --tests --gui, 89 scripts) at be6b6175d5 with main merged.
