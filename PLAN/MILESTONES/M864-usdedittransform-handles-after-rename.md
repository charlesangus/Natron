# M864 - USDEditTransform Handles After Rename

The viewer's node handle tool can draw no handles for a USDEditTransform in two ways, both from the inbox entry found by F33 - Graph Diff And Merge's gate (m602_viewer_toolbars) and updated 2026-12-08. On main, `Tests/gui/m602_viewer_toolbars.py` fails without any rename (gate run 48199031083, main 64e5cb41a2): "the node handle tool draws the USDEditTransform's handles on /geo/mesh_0" and "the node handle tool draws the handles to drag" both FAIL. The cause is already visible in the code: F42 - Geometry USD Bridge Controls (79c8ac7210) replaced GeoToUSD's Root Path (default `/geo`) with Path Prefix, whose default follows the node name (`getSceneNodeDefaultPrimPath`, so `/GeoToUSD1`). The mesh is now `/GeoToUSD1/mesh_0`, m602's `primPattern` of `/geo/mesh_0` matches nothing, and there is nothing to draw handles on. F42 pinned `pathPrefix` to `/geo` in `m361_geo_pick.py` but missed m602. The second problem is a real product bug. `USDEditTransform` names its op `xformOp:transform:<script name>` and hashes that name (`appendNodeContentHash`). Renaming it cooks under the new name. Renaming back restores the old hash, so the viewer reuses the stage it cached for the old name without cooking again. `getHandleTarget()` and `getMatchedPrims()` still read `latest()`, the result of the new-name cook, so the handles look for `xformOp:transform:<NewName>`, which the shown stage doesn't have. Phase 864.1 fixes the m602 regression. Phase 864.2 ties the handle target to the stage the viewer shows. Phase 864.3 adds the rename-and-back GUI check.

## Scope

**In:**
- `Tests/gui/m602_viewer_toolbars.py` green on main again. The fix pins GeoToUSD's Path Prefix so `/geo/mesh_0` exists, and the script fails early with a clear message when the edit matches nothing.
- `USDEditTransform`'s handle target and matched prims/op names agree with the stage the viewer shows, after any sequence of renames, including a rename back to an earlier name that brings back a cached stage.
- The viewport (`SceneViewport::refreshTransformHandles`) and the transform-target code (`Gui/SceneTransformTarget.cpp`) ask for the shown stage's target.
- A gtest of the engine API and a new GUI script that renames the node there and back, then checks that the handles draw and that a drag moves the prim.

**Out:**
- Changing GeoToUSD's Path Prefix default or its rename-following behaviour. F42 - Geometry USD Bridge Controls decided that and the user accepted it in F42's UAT.
- Changing the op name scheme (`xformOp:transform:<script name>`) or moving the op name out of the content hash. The hash is right. Only the handle bookkeeping is stale.
- Dropping or bypassing the viewer's stage cache on rename. A rename back legitimately reuses a valid cached stage.
- F33's own m602 edits (its label-to-rename step was dropped on `feature/f33-graph-diff-and-merge`). This milestone does not touch the feature branch.
- Other scene nodes whose authored names follow the script name. File them separately if the audit in M864.P2.T1 finds the same pattern.

**Edge cases:**
- Rename to B, then back to A, with the viewer showing the node the whole time. The handles target A's op on the cached A stage. This is the inbox case.
- Rename to B and back to A after B's result has pushed A's result out of the per-context results (`kContextResults = 4`, and today a same-context cook erases the previous one). The shown stage still has A's op, so the target has to come from somewhere other than an evicted result. See M864.P2.T1.
- A prim that already had an op named `xformOp:transform:A` before the node ran gets a numbered op from `getFreeOpName`. The target must name that numbered op, not the bare base name.
- The pattern matches nothing: no handles, as today. The m602 check reports the node's persistent warning instead of timing out silently.
- Undoing a rename is a rename too. It takes the same path and needs no special case.
- Two viewers showing the node in different contexts each get the target for their own shown stage.

**Assumptions:**
- The m602 failure on main is entirely the stale `/geo/mesh_0` pattern. Evidence: the gate log shows every other m602 check passing. GeoToUSD's default prefix changed in 79c8ac7210 (`git grep pathPrefix->setDefaultValue 79c8ac7210^` vs `79c8ac7210`), and no other change between F40 - 3D Viewer Tools (f64651323f) and 64e5cb41a2 is known to touch the handle path. M864.P1.T1 confirms this on a gate before Phase 864.2 starts.
- The viewer knows the payload it shows (`SceneViewport::Implementation::requestedPayload`, ~13021) and can pass it, or its stack hash, to the node.
- A rename back really is served from the viewer's cache with no `renderScene()` call. The inbox entry reports this. M864.P2.T1 confirms it before designing.
- F33 - Graph Diff And Merge (shipping) also edits m602. Putting the rename check in a new script keeps this milestone's m602 change to a few lines, so the merge into F33's branch stays trivial.

## Phase 864.1: m602 fails on main with no rename

- [x] M864.P1.T1 — Pin GeoToUSD's Path Prefix in m602 and make a no-match fail loudly
  - files: `Tests/gui/m602_viewer_toolbars.py` (setup ~63-72: `to_usd = app.createNode("GeoToUSD")`, `edit.getParam("primPattern").setValue(MESH)`, `MESH = "/geo/mesh_0"` ~53; the "tool options" section ~490-530 and "panel closed mid-drag" ~562-565); reference `Tests/gui/m361_geo_pick.py` ~70-71 (`to_usd.getParam("pathPrefix").setValue("/geo")` with its comment)
  - approach: first confirm the cause from gate run 48199031083 (`gh api repos/:owner/:repo/actions/jobs/147961320215/logs`). Lines 173 and 187 of the log are the only FAILs, and both come after "renaming the node renames it in the top bar", which on main is `setLabel` (a label, not a script-name change, so no rename is involved). Then do as m361 does: after creating the GeoToUSD, pin `pathPrefix` to `/geo` with the same one-line comment, so `MESH` exists. After the "connect the Viewer to the USDEditTransform" step, add a check that the edit node has no persistent warning (use the same message read other GUI scripts use, for example the `getPersistentMessage`-style helper in `Tests/gui/guitest.py` if one exists, else the node's Python message accessor). That way a pattern that matches nothing fails with the node's message, not a 30 s timeout on `handles()`. Change nothing else in the script, since F33 also edits it.
  - verify: `tools/ci/remote/build.sh release --gui Tests/gui/m602_viewer_toolbars.py` on the branch. The GUI leg reports zero FAIL lines for m602, including "the node handle tool draws the USDEditTransform's handles on /geo/mesh_0" and "the node handle tool draws the handles to drag". Temporarily removing the `pathPrefix` line fails the new no-warning check with the node's no-match message (check once and note it in the commit message).
  - size: M

**Phase 864.1 gate:** the remote release gate with `--gui Tests/gui/m602_viewer_toolbars.py` passes with zero FAIL lines.

## Phase 864.2: Handle target follows the shown stage

- [x] M864.P2.T1 — Confirm the rename-back cache path and choose how the target is tied to the shown stage
  - files: `Engine/Nodes/Scene/USDEditTransform.cpp` (`Implementation::Result` ~148-166, `find`/`latest` ~177-192, `getBaseOpName` ~296, `onScriptNameChanged` ~302, `appendNodeContentHash` ~313, `getMatchedPrims` ~340, `getHandleTarget` ~410, `renderScene` result bookkeeping ~690-780 including the same-context erase and `kContextResults`), `Engine/Nodes/Scene/USDEditTransform.h` (~155-220), `Gui/SceneViewport.cpp` (`refreshTransformHandles` ~18891-18946, `computeTargetSpace` ~4157, `requestedPayload` ~13021/~14396), `Gui/SceneTransformTarget.cpp` (`getMatchedPrims` callers ~424, ~468, ~913, ~980), `Engine/ScenePayload.h` (`getStackHash` ~176, `isSameStack` ~191)
  - approach: first confirm the mechanism in a scratch gtest, which is not kept. Show node A, rename to B and evaluate, rename back to A and evaluate. Check whether `renderScene()` runs on the rename back (count calls, or `getStageReadCount()`), and compare the output stack hash with A's first output. Then settle the design and record it in Decisions. The recommended design: each `Result` records the output payload's stack hash. Results are no longer erased just because a same-context cook happened under another op name; key them by (context, output stack hash) under the existing cap. `getHandleTarget` and `getMatchedPrims` gain an overload that takes the shown payload and returns the result whose output is that stack. On a miss (for example the result was evicted), they derive the target from the shown stage itself: the first match's op is the entry in its `xformOpOrder` whose name is the current `getBaseOpName()` or its `getFreeOpName` numbered form. They return false only when the stage has no such op. Reject alternatives with reasons: the hash already includes the op name, so "add the op name to the hash" does not apply, and dropping the cache on rename wastes a valid stage (Scope Out). If the scratch test shows a different mechanism, stop and report it rather than fitting the design to the inbox text.
  - verify: a Decisions entry names the confirmed mechanism, with the call counts and stack hashes seen, and the chosen design. No product code changes in this task.
  - size: L

- [x] M864.P2.T2 — Give USDEditTransform a shown-stage handle target, with gtests
  - files: `Engine/Nodes/Scene/USDEditTransform.h`, `Engine/Nodes/Scene/USDEditTransform.cpp` (as T1 lists), `Tests/Scene/USDEditTransform_Test.cpp` (next to `TheOpFollowsARename` ~269 and the `getHandleTarget` use ~240)
  - approach: implement the design T1 recorded. Keep the existing no-argument `getHandleTarget`/`getMatchedPrims` only if a caller with no shown payload still needs them, and otherwise replace them. Thread safety stays under `_imp->lock`. Any stage read on a miss happens outside the lock through `SceneQueryPool`, as `transformsPrim` does. Add gtests (the bundled gtest is old: no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`). (1) Evaluate under A and keep the payload, rename to B and evaluate, rename back to A. Asking with A's payload gives `xformOp:transform:<A>` and asking with B's gives `xformOp:transform:B`. (2) The same after more than `kContextResults` other evaluations, so the miss path runs. (3) A prim that already holds `xformOp:transform:<A>` gets the numbered op, and the target names it. Name test identifiers plainly, never `slots`/`signals`/`emit`.
  - verify: `tools/ci/remote/build.sh release --tests --repeat-test USDEditTransformTest:5` shows zero FAILED lines. Test (1) fails when the shown-payload lookup is replaced by `latest()` (check once).
  - size: M

- [x] M864.P2.T3 — Point the viewport and the transform-target code at the shown stage's target
  - files: `Gui/SceneViewport.cpp` (`refreshTransformHandles` ~18891-18946: `getHandleTarget` ~18909, `getMatchedPrims` ~18938), `Gui/SceneTransformTarget.cpp` (`matchesExactly` ~416, `editExistingNode` ~455-470, and the callers ~913 and ~980), `Gui/SceneTransformTarget.h` if a signature gains the shown payload
  - approach: `refreshTransformHandles` passes the payload the view shows (`_imp->requestedPayload`, or the payload the renderer last synced if that differs while a sync is pending; pick whichever the drawn stage is, so the target matches what `computeTargetSpace` reads). The `SceneTransformTarget` functions take the shown payload from their caller in the viewport and use the shown-stage variants, so a drag's commit finds the op on the shown stage too. The viewer shows data exactly, so this adds no display-only fallback that draws handles at a guessed place: no op on the shown stage means no handles.
  - verify: `tools/ci/remote/build.sh release --tests --gui Tests/gui/m602_viewer_toolbars.py --gui Tests/gui/m603_combined_handle.py` shows zero FAIL lines in both scripts and zero FAILED lines in ctest's `USDEditTransform*` and `SceneGizmo*` suites.
  - size: M

**Phase 864.2 gate:** release `--tests` remote gate green, with m602 and m603 passing and zero FAILED lines in `USDEditTransformTest`.

## Phase 864.3: Rename-and-back GUI check

- [x] M864.P3.T1 — Add a GUI script that renames the edit there and back and drags its handles
  - files: creates `Tests/gui/m864_edit_transform_rename.py`. Model it on `Tests/gui/m602_viewer_toolbars.py` (setup ~63-80, `handles()`/`handle_points()` ~136-145, `mouse()` ~146, `open_edit_panel()` ~277, the node handle tool steps ~515-575) and use `Tests/gui/guitest.py` helpers
  - approach: build GeoPrimitive -> GeoToUSD (pin `pathPrefix` to `/geo`) -> USDEditTransform (`primPattern` `/geo/mesh_0`) -> Viewer. Show the edit, open its panel, pick the node handle tool, and wait for handles. Rename with `setScriptName` (this is a real rename on main and on F33's branch, unlike `setLabel` on main) to `RenamedEdit`, then check that handles are drawn again. Rename back to the original name and check that handles are drawn within the poll timeout. This is the case that fails today. Then drag the first handle point a few pixels (press, two moves, release, as m602's mid-drag section does) and check that the edit's `translate` knob changed and the drawn handles moved. Repeat the there-and-back once more, so the second rename back is served from a cache that holds both names. Take one screenshot after the final drag. Use `check`/`require` with messages that name the op the handles should target (`xformOp:transform:<name>`), and read the scene viewport's properties as m602 does. Keep the script within 1920x1080. No list in `tools/` registers GUI scripts (m602 is not named there), so passing it with `--gui` is enough.
  - verify: `tools/ci/remote/build.sh release --gui Tests/gui/m864_edit_transform_rename.py --gui Tests/gui/m602_viewer_toolbars.py` shows zero FAIL lines. Built on a commit without Phase 864.2 (or with T3's call reverted to `latest()`), the "handles draw after renaming back" check FAILs (check once and note the run id in the commit message).
  - size: M

**Phase 864.3 gate:** the GUI script passes on the remote release gate and fails without Phase 864.2.

**Verification gate:** `tools/ci/remote/build.sh release --tests --gui Tests/gui/m602_viewer_toolbars.py --gui Tests/gui/m603_combined_handle.py --gui Tests/gui/m864_edit_transform_rename.py` is green: zero FAIL lines in the three GUI scripts and zero FAILED lines across ctest, with `USDEditTransformTest` repeated 5 times clean.

## Evidence

- M785 - Viewer Surface Snapping gate 1, run 51354787610 (F50-based 5a30659731): `m602_viewer_toolbars.py` 134/2, "[tool options] the node handle tool draws the USDEditTransform's handles on /geo/mesh_0" and "[panel closed mid-drag] …handles to drag". The stale `/geo/mesh_0` pattern again (GeoToUSD now makes `/GeoToUSD1/mesh_0`); not caused by M785 (inbox 2026-12-23).

- M870 - Point Normals Icon gate 1 (run 51540092196, 4ca185abe7) and its m602-only re-run (51557245498): the same two `m602_viewer_toolbars.py` checks failed, on a branch that only redraws an icon (inbox 2026-12-24).

## Decisions

- 2026-12-09 — The m602 regression on main is a test fix, not a product change: F42 - Geometry USD Bridge Controls made GeoToUSD's Path Prefix follow the node name on purpose (accepted in F42's UAT), and m361 was already pinned to `/geo` in the same change. m602 gets the same pin.
- 2026-12-09 — The rename check goes in a new GUI script rather than m602: F33 - Graph Diff And Merge (shipping) edits m602 and dropped its rename step, so a separate script keeps the two branches from conflicting.
- 2026-12-29 (P2.T1): handles resolve by the shown scene: the node keeps one result per (evaluation context, op name), tagged with the output stack hash; the viewer looks up by the hash of the stage it shows. No match: use the latest result if its op name is current, else read the shown stage once per scene+name and take each matched prim's last op of that name (finds numbered `_2` ops). Missing op: draw no handles. Keying the cache by stack hash was rejected because every drag value makes a new stack and would evict other contexts from the 4-entry cap.
- 2026-12-29: code commit for all tasks is 0f901439d7 (the earlier plan commit named the base by mistake).
