# M898 - USDRead Metrics Warning Modes

Requested by the user on 2026-12-18. USDRead warns whenever a file's up axis or meters per unit differs from the project's (`USDRead::renderScene`, `Engine/Nodes/Scene/USDRead.cpp` ~:797-830), even for files where the metrics mean nothing, such as a material library or a render-settings layer. The only choices today are the two M241 toggles, **Match Project Up Axis** (`matchUpAxis`) and **Match Project Units** (`matchUnits`) (~:280-302). Off always warns and on always converts. This milestone turns each toggle into a three-way choice: warn, match the project, or ignore. USDRead also stops warning on its own when the file has nothing a correction could act on.

## Scope

**In:**
- Replace `matchUpAxis`/`matchUnits` (`KnobBool`) with two `KnobChoice`s:
  - `upAxisHandling`, "Up Axis Handling".
  - `unitsHandling`, "Units Handling".
  - Each offers `Keep And Warn` (default), `Match Project` and `Keep Silently`.
  - `Match Project` behaves exactly like today's toggle on, and the two keep modes like toggle off.
  - `Keep Silently` drops that aspect's line from the warning.
- Auto-quiet: no metrics warning when the composed file has no correction target, that is no topmost xformable prim under its defined, non-abstract roots. That is the set `SceneOps::authorMetricsCorrection` would act on.
- The warning text names the new choice ("set Up Axis Handling to Match Project or Keep Silently").
- Update `Engine/Nodes/Scene/docs/USDRead.md`, every test that sets the old toggles, and the M241 GUI script.

**Out:**
- Project-wide or Preferences-level silencing: none, the choice is per node.
- Any change to the correction itself (`SceneOps::authorMetricsCorrection`) apart from factoring out its target finder.
- Reading old projects' `matchUpAxis`/`matchUnits` values: none (no backward compatibility in the fork).
- Load errors (error-type messages): unchanged.
- The viewer banner's collapse belongs to M899 - Collapsible Viewer Warning Banner.

**Edge cases:**
- `Keep Silently` on one aspect while the other still differs and is set to `Keep And Warn`: the warning lists only the other aspect.
- Both aspects silenced or matched: the message is cleared (`clearPersistentMessage(false)`), as today when nothing differs.
- A file whose only xformables are under abstract prims or classes: those are not targets, so it auto-quiets, matching what `Match Project` would correct.
- A file with geometry under a `Scope` root: the target finder already descends to the first xformables, so it still warns.
- Auto-quiet must not compose the stage on every render. The answer is cached against the source digest (`_imp->source.getDigest()`), so Reload or a file change recomputes it.

**Assumptions:**
- The correction source used by `authorLayer` (`_imp->getCorrectionSource` + `SceneQueryPool` lease, chosen in M241.P1.T1) is cheap enough to open once per file digest when a mismatch exists.

## Phase 898.1: Engine

- [ ] M898.P1.T1 — Factor out the correction target finder
  - files: `Engine/Nodes/Scene/SceneOps.h`, `Engine/Nodes/Scene/SceneOps.cpp`, `Tests/Scene/SceneMetricsCorrection_Test.cpp`
  - approach: Move the walk that `authorMetricsCorrection` uses to find its target prims into a new public `SceneOps::collectMetricsCorrectionTargets(const UsdStageRefPtr& source)`, returning the topmost xformables under defined, non-abstract roots plus the reset-stack xformables below them, in the existing order. `authorMetricsCorrection` calls it, with behaviour unchanged. Document it in the header the way its neighbours are.
  - verify: the existing SceneMetricsCorrection tests pass unchanged. A new gtest shows the finder returns nothing for a stage holding only `Material`/`Shader` prims under a `Scope`, or only a `RenderSettings` prim. It returns the mesh for a mesh under a `Scope` root, and nothing for an xformable under a `class` prim.
  - size: M

- [ ] M898.P1.T2 — Three-way handling choices replace the match toggles
  - files: `Engine/Nodes/Scene/USDRead.h`, `Engine/Nodes/Scene/USDRead.cpp`, `Engine/Nodes/Scene/docs/USDRead.md`, `Tests/Scene/SceneUpAxis_Test.cpp`, `Tests/Scene/SceneLoadSetCoverage_Test.cpp`, `Tests/Scene/USDWrite_Test.cpp`
  - approach:
    - Replace the two `KnobBool`s and their `kUSDReadParamMatch*` defines with `kUSDReadParamUpAxisHandling "upAxisHandling"` and `kUSDReadParamUnitsHandling "unitsHandling"`. Each is a `KnobChoice` with `Keep And Warn`, `Match Project` and `Keep Silently`, default 0, not animatable, with the same layout (new line after the first).
    - Tooltips keep today's text for Match Project and explain the two keep modes.
    - `authorLayer` keeps its bool parameters, derived as `choice == Match Project`. Both still go in the layer key.
    - In `renderScene`, add a difference line only for an aspect whose choice is `Keep And Warn`, and reword it to name the knob ("…; the project's is Z. Set Up Axis Handling to Match Project to convert it, or Keep Silently to hide this.").
    - Update `USDRead.md` and every test that set the old toggles (use `KnobChoice::setValue(index)`).
  - verify: build the Scene tests. `SceneUpAxis_Test` gains cases on a Z-up cm file in a Y-up m project with a mesh:
    - Keep And Warn on both warns about both.
    - Keep Silently on the axis leaves a units-only warning, and no axis correction is authored.
    - Keep Silently on both clears the message.
    - Match Project on both behaves as the old toggles did, with existing assertions unchanged.
  - size: M

- [ ] M898.P1.T3 — Auto-quiet when the file has no correction target
  - files: `Engine/Nodes/Scene/USDRead.cpp`, `Engine/Nodes/Scene/USDRead.h` (private cache fields), `Tests/Scene/SceneUpAxis_Test.cpp`
  - approach: In `renderScene`, only when at least one `Keep And Warn` difference exists, ask whether the file has correction targets:
    - Borrow the correction source the same way `authorLayer` does and call `SceneOps::collectMetricsCorrectionTargets`.
    - Cache the bool in the node's private state keyed by `_imp->source.getDigest()`, under the mutex the node already uses for render-time state, so it composes once per file version.
    - No targets → clear the message instead of warning.
    - A lease failure → warn as today, so a broken file is not silenced.
  - verify: gtest with three files, each Z-up cm in a Y-up m project, all handling set to `Keep And Warn`:
    - A materials-only file has no warning.
    - A file with only a `RenderSettings` prim has no warning.
    - A file with a mesh still warns.
    - Rendering the mesh file twice opens the correction source once (count via a test hook or `SceneQueryPool` stats, whichever exists).
  - size: M

## Phase 898.2: GUI check

- [ ] M898.P2.T1 — Update the M241 GUI script to the handling choices
  - files: `Tests/gui/m241_up_axis_policy.py`
  - approach: Replace every use of the `matchUpAxis`/`matchUnits` params with `upAxisHandling`/`unitsHandling`, setting index 1 (Match Project) where it set True and 0 where it set False. Add one step that sets both to Keep Silently (index 2) and checks that the node's persistent message is empty and the viewer banner is gone, reusing the script's existing message probe.
  - verify: the script passes in the remote GUI gate (`build.sh --gui Tests/gui/m241_up_axis_policy.py`).
  - size: M

**Verification gate:** Scene ctest (`SceneMetricsCorrection_Test`, `SceneUpAxis_Test`, `SceneLoadSetCoverage_Test`, `USDWrite_Test`) green. The remote GUI gate passes with `Tests/gui/m241_up_axis_policy.py`. A UAT AppImage with a steps .md is ready: load a MaterialX/material-only USD in a mismatched project (no warning), then a mesh file, cycling both handling choices. Screenshots of USDRead's panel are shared with the user before sign-off.
