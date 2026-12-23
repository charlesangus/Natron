# M222 - User Control Of GPU Placement

Give the user a per-node **Execution** knob (Auto / CPU / GPU) on top of the automatic weight-based placement. Group nodes have it too, and Auto children inherit their Group's value. Placement honours a forced setting. A forced-GPU node that cannot run on the GPU renders on the CPU and shows a visible reason, never failing the render. The node graph shows where each node ran. The OFX-era node `enableGPURendering` and project `gpuRendering` knobs are deleted, so there is one control. Line refs below are against origin/main 182bf19d6d.

## Scope

**In:**
- The Execution (`execution`) choice knob, with Group inheritance (the nearest non-Auto enclosing Group wins, and a child's own CPU/GPU beats its Group's).
- Placement honours forced CPU and forced GPU (forced GPU skips the pixel floor and is never shrunk).
- Forced-GPU fallback reasons: an always-visible red "forced GPU, ran CPU: <reason>" badge on the node, plus one log line per node and reason.
- Per-node CPU/GPU tags and a forced marker in the GPU overlay (Shift+G).
- Deletion of `enableGPURendering` and `gpuRendering`.

**Out:**
- The GPU Region cut knob (Start Here / End Here) and GPU Begin/End nodes (user decision).
- Per-region VRAM caps.
- Cache invalidation when Execution changes (user decision).
- Importing old projects' `enableGPURendering`/`gpuRendering` values (no backward compatibility).
- A node-reference doc page. `docs/` has none for common knobs, so the tooltip is the documentation.

**Edge cases:**
- **Forced GPU on a node with no GPU path** (OFX, non-native, unsupported downscale): runs on the CPU with the badge "no GPU path: <detail>" or "no downscale".
- **Forced GPU on a cached task:** stays Cached with no badge. The change shows from the next cache miss.
- **Forced GPU on an identity task** (disabled node, Dot, pass-through): it only follows its dependency and never gets a badge, so a Group forced to GPU doesn't badge its Dots.
- **Forced CPU on an identity task:** it does not join its dependency's region. Its reason is UserCpu, and the exit label reads "forced CPU".
- **Forced CPU inside a raw run:** the whole run stays on the CPU. Forced-GPU siblings get "raw run on the CPU".
- **Forced-GPU candidate whose join would form a cycle:** it starts its own one-task region and still runs on the GPU, so it is not a fallback. The cycle fallback that can happen is a whole-graph cycle (InvalidGraph).
- **No usable GPU** (preference Off, `NATRON_GPU=off`, no device, GPU-off build): forced-GPU tasks get "no GPU device".
- **Runtime VRAM shortage or device loss:** recorded in a separate runtime slot on the node, cleared the next time the node's region runs on the GPU. A dry run never clears it.
- **Auto neighbours** join a forced-GPU region as they would a Heavy one. Forced-CPU neighbours never do. Forcing CPU can drop light neighbours below the threshold; the overlay shows that.
- **Viewer:** forcing the last node to CPU keeps the root on the CPU. No badge or display transform is ever drawn in the viewer.
- **Clones and expressions** follow the knob, since it is a regular choice knob.
- **A node with several tasks in one render:** the last note written wins.
- **Changing Execution with the overlay on** requests a placement dry run on every viewer, not a render.
- **Farm/background renders:** same rule. Each (node, reason) is logged once per process.

**Assumptions:**
- Project load skips values of knobs that no longer exist, without failing. The suite that loads `Tests/fixtures/read-time-offset.ntpz` stays green.
- `qInfo` reaches NatronRenderer's console and log, as `noteRootOffDevice` (`Engine/ViewerInstance.cpp:2215`) already relies on.
- The remote GUI runner has no usable GPU (per the `m116_gpu_overlay.py` header). The gate runs the no-GPU half of the GUI script, and the GPU half runs locally with `NATRON_GPU=force` on lavapipe.

## Phase 222.1: One control: delete the OFX-era knobs, add Execution

- [x] M222.P1.T1 — Delete the node `enableGPURendering` and project `gpuRendering` knobs and everything that reads only them
  - files:
    - `Engine/Node.cpp`: knob block ~4467-4478, `getCurrentOpenGLRenderSupport` 527-554, the `openglRenderingEnabledKnob` branch 9561-9562, `onOpenGLEnabledKnobChangedOnProject` 9615-9626
    - `Engine/Node.h:1205`, `Engine/NodePrivate.h:523`, `Engine/NodeMain.cpp:182`
    - `Engine/Project.cpp`: 2166-2179, `isGPURenderingEnabledInProject` 2855-2873, 3467-3470, `refreshOpenGLRenderingFlagOnNodes` 3524-3535
    - `Engine/Project.h:390,845`, `Engine/ProjectPrivate.h:125`
    - `Tests/GLScheduler_Test.cpp`: guard ~100-130, test ~504-530
    - `Tests/Native/GlHostWrap_Test.cpp`: guard ~92-120, `setGpuRendering` 276-281 and its callers
    - `docs/cache-invalidation/keys.md:115`
  - approach:
    - `getCurrentOpenGLRenderSupport()` decides in order:
      1. The plugin descriptor's support, if it is not Yes.
      2. None, if `!appPTR->getGPUContextPool()->isRenderingEnabled()`. This keeps the Preferences/GL-availability gate.
      3. None, if the node's effective Execution is CPU. Execution=CPU is the per-node OFX GL off switch that replaces `enableGPURendering`. The `getEffectiveExecution` accessor lands in P1.T2, so add this step there if T1 lands first.
      4. Otherwise, the instance's `currentSupportOpenGLRender`.
    - Callers (`ParallelRenderArgs.cpp:2690,2731`, the node info at `Node.cpp:9545`) stay unchanged.
    - Tests: the `OpenGLRenderingGuard` stops touching the project knob. CPU passes that set the node knob to "Disabled" now use `setRenderingEnabledForTests(false)`, and `true` for the GL pass.
    - No compatibility shim.
  - verify:
    - `rg 'enableGPURendering|gpuRendering|isGPURenderingEnabledInProject|refreshOpenGLRenderingFlagOnNodes|onOpenGLEnabledKnobChangedOnProject|openglRenderingEnabledKnob' -g '*.cpp' -g '*.h' Engine Gui Tests` finds nothing.
    - syntax-check passes on the touched TUs.
    - GLScheduler, GlHostWrap and the read-time-offset load suite pass in the gate.
  - size: M
  - deps: none

- [x] M222.P1.T2 — Add the Execution knob and its Group-inherited effective value
  - files: `Engine/Node.cpp` (`createNodePage`, after Force Caching ~4368-4380; `onEffectKnobValueChanged`; `getCurrentOpenGLRenderSupport`, the CPU step from T1), `Engine/Node.h`, `Engine/NodePrivate.h`, `Tests/ExecutionKnob_Test.cpp` (new), `Tests/CMakeLists.txt`
  - approach:
    - **Knob:** `KnobChoice`, label "Execution", name `execution`, option IDs `auto`/`cpu`/`gpu` labelled Auto/CPU/GPU, default Auto. Not animated, hash-exempt, `setEvaluateOnChange(false)`, persistent.
    - **Which nodes get it:** NodeGroup nodes, and nodes whose `getOutputDataKind()` is image or raw. Not Viewer, not Backdrop.
    - **Tooltip:** "Where this node renders. Auto lets placement decide from the node's cost and its neighbours. CPU keeps it on the CPU. GPU sends it to the GPU even when its region is small; when it cannot run there it renders on the CPU and the node graph shows why. Inside a Group, Auto takes the Group's setting." No other application named.
    - **API:** Node `ExecutionEnum {Auto, Cpu, Gpu}`, `getExecution()` (own value) and `getEffectiveExecution()` (Auto walks up the enclosing Groups to the first non-Auto value). Both must be safe on render threads.
    - **On change:** emit a new `Node::executionChanged()` and call `ViewerInstance::requestGpuPlacementDryRunForEveryViewer()`. No render is triggered.
  - verify: new suite `ExecutionKnob` (old bundled gtest: no `GTEST_SKIP`, no `ASSERT_TRUE` on a pointer). Cases:
    - Blur, Grade and Group have the knob with its label, option IDs, Auto default, and not animatable. Viewer and Backdrop lack it.
    - Changing it leaves the node hash unchanged.
    - Group=GPU makes an Auto child effectively GPU. A child set to CPU beats its Group's GPU. Values chain through nested Groups.
    - A saved and reloaded project keeps the value (pattern: `Tests/DataKindProjectLoad_Test.cpp`).
    - syntax-check passes.
  - size: M
  - deps: M222.P1.T1

## Phase 222.2: Placement honours Execution

- [x] M222.P2.T1 — Make `placeGraph` honour forced CPU and forced GPU, and add the new reasons
  - files: `Engine/RenderScheduler.h` (`PlacementReason` 71-95, `Task` ~179), `Engine/GpuPlacement.h`, `Engine/GpuPlacement.cpp` (`judgeByWeight` 276-304, `placeGraph` 369-667), `Engine/ViewerInstance.cpp` (`placementReasonText` 2228-2254), `Gui/GpuOverlay.cpp` (`exitLabel` 583-625), `Tests/gui/m116_gpu_overlay.py` (`REASONS`), `Tests/GpuPlacement_Test.cpp`
  - approach:
    - **New types:**
      - `FrameGraph::UserPlacement {Auto, Cpu, Gpu}` and `Task::userPlacement`.
      - `PlacementReason::UserCpu` ("forced CPU") and `NoGpuDevice` ("no GPU device").
      - `PlacementInputs::userPlacement`, a callback that defaults to Auto when unset.
    - **Recording:** `placeGraph` writes `userPlacement` onto every task.
    - **Forced CPU:**
      - After the Cached check, a forced-CPU task is not a candidate and gets reason UserCpu.
      - A forced-CPU identity task skips the dependency-follow step and also gets UserCpu.
      - Raw runs need no change.
    - **Forced GPU:** wrap the effective `regionGain`. A region with a non-identity forced-GPU member returns 1 before the pixel floor or any gain is checked, so it is never shrunk. Candidates must still pass `canRenderOnGpu`.
    - **Fallback list:** add `forcedGpuFallbacks(const FrameGraph&)`, returning `{task, reason, detail}` for each task that is forced GPU, non-identity, on the CPU, and not Cached.
    - **Reason text:** move `placementReasonText` into `GpuPlacement.{h,cpp}` so the badge and the log share it.
    - **Switches:** handle both new values there and in `GpuRegionOverlay::exitLabel`, the only two switches on `PlacementReason` (check with `rg 'PlacementReason::'`). Add "forced CPU" to the m116 `REASONS`.
    - Update the `placeGraph` doc comment.
  - verify: new `TEST(GpuUserPlacement, …)` cases on `makeGraph` synthetic graphs:
    - forced CPU splits a region, and each piece is judged by weight;
    - a forced-CPU identity task doesn't join;
    - forced CPU in a raw run sends the run to the CPU;
    - forced GPU below the pixel floor and under the weight is accepted;
    - forced GPU with a caller `regionGain` returning -1 is still accepted and never shrunk;
    - an Auto neighbour joins a forced-GPU region and a forced-CPU one doesn't;
    - forced GPU with no GPU path is listed by `forcedGpuFallbacks` with NoGpuPath and detail;
    - a forced-GPU raw-run sibling is listed with RawRunAllOrNothing;
    - a cyclic graph lists the forced task with InvalidGraph;
    - a forced-GPU candidate whose join would form a cycle lands in its own region and is not listed;
    - forced GPU on cached or identity tasks is not listed.

    The existing GpuPlacement and GpuWeightPlacement cases stay green. syntax-check passes.
  - size: L
  - deps: none

- [x] M222.P2.T2 — Feed Execution into render placement and record forced-GPU fallbacks on the node, with a log line
  - files: `Engine/GpuPlacement.cpp` (`makeRenderPlacementInputs` ~1103, `placeRenderGraph` ~1157, `placeExtensionGraph` ~1177), `Engine/Node.h`, `Engine/Node.cpp`, `Tests/ExecutionKnob_Test.cpp`
  - approach:
    - **Input:** `inputs.userPlacement` maps `task.key.node->getEffectiveExecution()`, with Auto when there is no node.
    - **After placement:** on the real graph only, never the shadow copy. For each forced-GPU task, set the node's placement slot to "<reason text>[: detail]" from `forcedGpuFallbacks`, or clear it.
    - **No GPU:** when `!isGpuPlacementAvailable()` and the graph is non-empty with a context, still stamp `userPlacement`. Every forced-GPU task that is not identity, not `reusesStore`, and not served from cache gets "no GPU device". Leave `placementReason` untouched.
    - **Node state:**
      - `setForcedGpuPlacementFallback(std::string)`, `setForcedGpuRuntimeFallback(std::string)`, and `getForcedGpuFallbackText()`.
      - The text is "forced GPU, ran CPU: …", placement slot first.
      - Mutex-guarded. Emit a queued-safe `forcedGpuFallbackChanged()` only when the text changes.
      - Both slots clear when the effective Execution stops being GPU. For a Group, walk its descendants.
    - **Log:** once per (node full name, text) per process via `qInfo`, as `noteRootOffDevice` does.
  - verify: ExecutionKnob cases.
    - With `setGpuPlacementAvailableFunc(nullptr)`, a forced-GPU Blur gets "forced GPU, ran CPU: no GPU device" and exactly one log line, captured with `qInstallMessageHandler`. A second render logs nothing new.
    - Setting Auto clears the text and emits the signal.
    - With availability true, a forced-GPU non-native node gets "no GPU path".
    - Auto and CPU nodes never get text.
    - syntax-check passes.
  - size: M
  - deps: M222.P1.T2, M222.P2.T1

- [x] M222.P2.T3 — Record runtime VRAM and device-loss fallbacks of forced-GPU members
  - files: `Engine/RenderScheduler.cpp` (~2570-2608), `Tests/GpuRegionFallback_Test.cpp`
  - approach:
    - Where a `RegionFallback` is pushed, set the runtime slot of each non-identity forced-GPU member to `report.cpuFallback`, or "device lost".
    - On the success path, next to `noteExecution(eExecutionDeviceGpu)` (~2593), clear the runtime slot of each forced member that ran.
  - verify: new `GpuRegionFallbackTest` cases, with the grade task set to forced GPU after `placeOnGpu`:
    - "out of device memory" gives the grade node "forced GPU, ran CPU: out of device memory";
    - a lost device gives "…: device lost";
    - a following successful run clears the text;
    - an Auto member never gets text.

    If the gate log shows `[  SKIPPED ]` for these cases, run them locally with `NATRON_GPU=force`.
  - size: M
  - deps: M222.P2.T2

## Phase 222.3: The node graph shows where nodes run

- [x] M222.P3.T1 — Carry per-node device tallies in the GPU placement snapshot
  - files: `Engine/ViewerInstance.h` (`GpuPlacementSnapshot` 126-180), `Engine/ViewerInstance.cpp` (`build` ~2630-2800, `sameGpuPlacement` ~2885, `withEarlierRuns` ~2919, `composeGpuPlacement` ~2972), `Tests/Native/ViewerRootOnDevice_Test.cpp`
  - approach:
    - Add `struct NodeDevice {NodeWPtr node; bool cpu; bool gpu;}` and `std::vector<NodeDevice> devices`, filled from the existing `NodeTally` in `build()`. It follows the shadow plan, as regions do.
    - `addUnplacedGraph(const FrameGraph&)` contributes CPU entries. The no-argument overload adds none.
    - Compare `devices` in `sameGpuPlacement`, and take them from the placement snapshot in `composeGpuPlacement`.
  - verify: builder cases:
    - a placed graph with one region marks its members gpu and the rest cpu;
    - an unplaced graph marks every node cpu;
    - two graphs that disagree set both flags;
    - a change in devices alone counts as changed.

    syntax-check passes.
  - size: M
  - deps: M222.P2.T1

- [x] M222.P3.T2 — Draw per-node device badges and the forced marker in the GPU overlay
  - files: `Gui/GpuOverlay.h`, `Gui/GpuOverlay.cpp` (`remap` ~655, `drawRegion`, `publishCounts` ~970), `Tests/GpuOverlayMapping_Test.cpp`
  - approach:
    - **Mapping:** map `snapshot->devices` through `mapNodeToCollection`. A Group node merges its children.
    - **Tag:** draw a small "GPU" / "CPU" / "CPU+GPU" tag at each node's top-right, on the markers layer.
      - Filled when the node's effective Execution is Auto, read on the GUI thread.
      - Outlined when the node is forced, carrying the forced device.
      - Redraw on `Node::executionChanged`.
    - **Pure helpers:** static `deviceBadgeLabel(bool cpu, bool gpu)` and `mergeDevices`.
    - **Test hook:** publish a `deviceBadges` QStringList property, one "<scriptName>=<label>[,forced]" entry per node.
    - Show the tags only while the overlay is on, and keep them placed through `noteNodeChanged`.
    - No drawing in the viewer, and no GUI-thread work beyond the existing remap.
  - verify: GpuOverlayMappingTest cases for `deviceBadgeLabel` (each combination) and `mergeDevices` (a Group with GPU and CPU children gives CPU+GPU). syntax-check passes.
  - size: M
  - deps: M222.P3.T1, M222.P1.T2

- [x] M222.P3.T3 — Show the red "forced GPU, ran CPU" badge on nodes, whether the overlay is on or off
  - files: `Gui/NodeGui.h`, `Gui/NodeGui.cpp`, `Tests/NodeGuiForcedBadge_Test.cpp` (new, GuiTests), `Tests/CMakeLists.txt` (`GuiTests_SOURCES`)
  - approach:
    - A `QGraphicsTextItem` child with objectName `forcedGpuFallbackBadge`, red, below the node box and above pipes.
    - Visible whenever the text is non-empty, whatever the overlay state.
    - The text comes from a static `NodeGui::forcedFallbackBadgeText(const NodePtr&)`. For a NodeGroup it is the Group's own text, or else the first descendant's prefixed with that descendant's label. The tooltip lists every descendant's text.
    - Refresh on `Node::forcedGpuFallbackChanged` (queued). A Group's NodeGui also refreshes when a descendant's text changes.
    - Never a modal dialog.
  - verify: GuiTests suite `NodeGuiForcedBadge` testing `forcedFallbackBadgeText` with a plain node, an Auto node, a Group with a falling-back child, a nested Group, and a cleared state. syntax-check passes.
  - size: M
  - deps: M222.P2.T2

- [x] M222.P3.T4 — GUI script for the Execution knob, the badges and the overlay
  - files: `Tests/gui/m222_execution_knob.py` (new)
  - approach:
    - **Model and setup:** modelled on `Tests/gui/m116_gpu_overlay.py` (overlay item properties, `hold()` for wrappers) and `m302_device_dots.py` (`gpu_expected()` from `natron.log`). 1920x1080.
    - **Graph:** CheckerBoard → Blur → Grade → Viewer, plus a Group holding a Blur.
    - **No-GPU half** (the remote runner):
      1. The Execution knob is on Blur's Node page with Auto/CPU/GPU.
      2. With the overlay off, Blur=GPU gives a visible `forcedGpuFallbackBadge` reading "forced GPU, ran CPU: no GPU device".
      3. Group=GPU badges the Group node, naming its child.
      4. Setting Auto hides both badges.
      5. Shift+G: `deviceBadges` lists CPU for every rendered node, with ",forced" on the forced ones.
      6. The viewer's pixels are identical before and after each Execution change.
      7. Screenshots: `m222_badge_nogpu.png`, `m222_overlay_nogpu.png`.
    - **GPU half** (when `natron.log` says GPU compute is ready):
      - A lone Grade forced to GPU gets a GPU badge, under the weight threshold.
      - Blur forced to CPU gets a CPU badge and the exit label "forced CPU".
      - Screenshot `m222_overlay_gpu.png`. Otherwise print a SKIP line.
    - **Docstring:** usage lines for both modes, as m116 has.
  - verify: the no-GPU half passes in the gate. Both halves run locally under Xvfb (plain, and with `NATRON_GPU=force` on lavapipe) from the gate AppImage. Screenshots are shared with the user before sign-off.
  - size: M
  - deps: M222.P1.T2, M222.P3.T2, M222.P3.T3

- [x] M222.P3.T5 — Letter badges in the node graph
  - files: `Gui/NodeGui.{h,cpp}`, `Gui/GpuOverlay.{h,cpp}`, `Tests/gui/m222_execution_knob.py`, `Tests/NodeGuiForcedBadge_Test.cpp`, `Tests/GpuOverlayMapping_Test.cpp`, `docs/decisions/2026-12-19-user-control-of-gpu-placement.md`
  - approach: round G/C badges drawn like the passthrough P, on the bottom edge one badge left of it. The letter is the device used; the colour is the state: grey automatic, purple forced, amber fallback. The fallback badge shows with the overlay on or off; the others only with it on. Replaces the red triangle and the word tags.
  - verify: full ctest and both GUI scripts green; screenshots approved by the user
  - size: L

## Phase 222.4: Record the decision

- [x] M222.P4.T1 — Write the decision record for user control of GPU placement
  - files: `docs/decisions/2026-12-19-user-control-of-gpu-placement.md` (new)
  - approach: summarise this milestone's Decisions and `.local/tmp/m222-control-models.md`. Cover:
    - Execution knob only;
    - forced GPU skips the floor and is never shrunk;
    - CPU fallback with a badge and a log line;
    - no cache invalidation;
    - Group inheritance;
    - deletion of `enableGPURendering`/`gpuRendering`, and the `getCurrentOpenGLRenderSupport` rule (descriptor, then Preferences GL enable, then Execution=CPU, then instance);
    - the rejected options (Region cut knob, Begin/End nodes).

    Name no other application.
  - verify: the file exists, and `rg -i 'nuke|houdini|katana|blender|gaffer|resolve|fusion'` on it finds nothing.
  - size: S
  - deps: M222.P2.T2

**Verification gate:** run `tools/ci/remote/build.sh release --tests --gui "Tests/gui/m222_execution_knob.py Tests/gui/m116_gpu_overlay.py"`.
- The full ctest must be green, including:
  - `Tests`: GpuPlacement, GpuUserPlacement, GpuWeightPlacement, ExecutionKnob, GpuRegionFallbackTest (the new cases must not SKIP, or must be run locally with `NATRON_GPU=force`), ViewerRootOnDevice, ViewerDeviceRoot, GLScheduler, GlHostWrap, WarpChainGpuPlacement, and the read-time-offset fixture suite.
  - `GuiTests`: GpuOverlayMappingTest and NodeGuiForcedBadge.
- Both GUI scripts must pass.
- `m222_execution_knob.py` must also pass locally under Xvfb with `NATRON_GPU=force` on lavapipe, with screenshots shared before sign-off.

## Decisions

- 2026-12-23 — Merged as PR #766 (squash 332805e060) after gate g16 (rebased onto main 93424c738d, with the badge layout from M524 - Vertical Node Style) and green PR CI run 51256166177. Four tests passed only on retry and were filed to the inbox (M906). No screenshot shows a G or C badge on a vertical-style node.

- 2026-12-22: letter-fit close-ups from g15 (8f8d46cb6b) approved by the user; P3.T5 checked.

- 2026-12-19 — Control-model comparison written (Opus consultant; report sent to the user, kept at .local/tmp/m222-control-models.md). Recommendation: per-node Execution knob (Auto/CPU/GPU, replacing the OFX-era enableGPURendering) plus a GPU Region knob (Auto/Start Here/End Here) as edge cuts in placeGraph; no Begin/End nodes. Awaiting the user's pick and answers to the open questions before elaboration.
- 2026-12-19 — Control model (user): **Execution knob only** — per-node Execution (`execution`) Auto/CPU/GPU. No GPU Region cut knob, no Begin/End nodes.
- 2026-12-19 — Defaults (user, all as recommended): forced GPU bypasses the pixel floor; changing Execution does not invalidate the cache; a forced-GPU node that can't run on the GPU falls back to the CPU with a visible reason (logged in farm/background renders), never fails the render; Group nodes get the Execution knob and Auto children inherit the Group's value; the OFX-era node `enableGPURendering` and project `gpuRendering` knobs are deleted so there is one control.
- 2026-12-19 — Elaborated by an Opus consultant against origin/main 182bf19d6d. Execution=CPU also turns OFX OpenGL rendering off for that node (PM call): it is the per-node off switch the deleted `enableGPURendering` provided, and "CPU" should mean CPU for every render path. A forced-GPU candidate whose region join would form a cycle starts its own one-task region and still runs on the GPU, so the only cycle fallback is a whole-graph cycle. Identity tasks never get a fallback badge, to keep Dots inside forced Groups quiet.
- 2026-12-19 — P1.T1 410b8068c4 (m222-user-control-of-gpu-placement): knobs deleted; OFX GL tests use GPUContextPool::setRenderingEnabledForTests. Build/test verify batched into the phase gate.
- 2026-12-19 — P1.T2 1860b35524: Execution knob (hash-exempt, not animated), getEffectiveExecution walks enclosing Groups, Execution=CPU also disables OFX GL. Phase 1 gate m222-g1 (run 50558408519).
- 2026-12-19 — P2.T1 7b02c14412: forced GPU wraps the region gain (accepted on first judgement, never shrunk); a forced-GPU candidate blocked by a cycle starts its own one-task region and stays on the GPU. Gate m222-g2 (run 50558803418) replaces the cancelled g1.
- 2026-12-19 — P2.T2 21be39827c, P2.T3 8c705b2393, P3.T1 4ea9365b62, P3.T2 387b33cfc2, P3.T3 5781ef439f, P3.T4+P4.T1 68fb4abbeb; g2 failed on a missing GPUContextPool include (611da411e7). Implemented without a local compiler (no Docker); gate m222-g3 (run 50559872892) is the first build of P2.T2 onward. The GUI script forces cache misses by nudging Grade multiply (1.0 ↔ 1.0000001), since Execution changes don't invalidate the cache.
- 2026-12-20 — Gate g4 (run 50565314764): ctest 1503/1503 and m116 green; m222 GUI script failed 14 checks. Product fixes: the overlay dry run now plans inputs without a usable GPU, and snapshot device tags also take nodes the real render placed that the dry-run plan left out (cached nodes) — a PM call slightly beyond P3.T1's 'follows the shadow plan', so the overlay shows every rendered node. Script fixes: option IDs vs labels, forced re-render via Clear All Caches (cached tasks get no badge by design), settled pixel references. Gate g5 (run ).
- 2026-12-20 — GUI gates g6–g9 (GUI-only on run 50577985105): the product drew both badges correctly, but PySide could not reliably reach the badge QGraphicsTextItem (casting every scene item segfaulted; type-filtered casts found nothing). Fix 248a1d2128: NodeGui publishes visible badges as a `forcedFallbackBadges` QStringList property on its NodeGraph (test hook, like the overlay's deviceBadges), and the badge now sits on a dark plate offset right of the output pipe for legibility. A deleted node's stale entry is left in the property (test-only, harmless). Full gate g10.
- 2026-12-20 — Gate g11 green on 2f0405338c (ctest 1510/1510, m222 GUI 75/75, m116 50/50); GPU half 39/39 locally on lavapipe from the gate AppImage (identity Grades follow their input, so the script uses non-identity Grades). Screenshots sent; user asked for design changes (details pending).
- 2026-12-20 — UI design (user): the forced-GPU fallback is a small red warning icon on the node's corner, with the reason in its tooltip and the node's tooltip — no text in the graph. Overlay CPU/GPU tags are drawn inside the node box's top-right corner, not above it.
- 2026-12-20 — Redesign 6c41e82382 (warning icon + in-node tags): gate g12 green (run 50661993145: ctest 1510/1510, m222 GUI 75/75, m116 50/50); GPU half 39/39 locally. Redesign screenshots sent for sign-off.
- 2026-12-20 — UI round 2 (user): the red warning icon reads as an error state, and word tags inside the node are unwanted. Replace the CPU/GPU word tags with small icons (GPU = simplified PCI card, CPU = IC chip) and find a fallback indicator that doesn't look like an error. Icon candidates go to the user as screenshots before implementation.
- 2026-12-21 — UI round 3 (user): no icon candidate reads at node size, so the icons are scrapped. Use a letter badge like the existing P badge for passthrough: G for GPU, C for CPU, with the badge colour showing the state (automatic, forced, fallback).
- 2026-12-21 — Badge colours and place (PM call, for the user to judge from screenshots): blue, green and red are taken by P, E/V and errors, so grey = automatic, purple = forced, amber = fallback. The passthrough P already sits on the bottom-right corner (not the top-right, as first assumed), so G/C goes on the bottom edge just left of it.
- 2026-12-21 — P3.T5 code pushed (0209155649), gate g13 running. A node on Auto inside a forced Group now shows as forced. An Auto node whose GPU region falls back at run time still shows a grey G, because the letter is the planned device; the region outline shows that fallback.
- 2026-12-22 (user) Letter badges approved, except the letter doesn't fit inside the disc. Fix the sizing, then re-shoot.
- 2026-12-22 PR #766 review round 1 (Claude opus; Codex out of quota): 1 major (Group badge missed child fallbacks; now a descendant-fallback signal plus a refresh at creation) and 9 minor/nit, all fixed in 8f8d46cb6b. Letter sized from the disc's inner diameter in 58d3d2d534. Gate g15.
