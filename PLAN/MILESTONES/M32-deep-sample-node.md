# M32 - Deep Sample Node

Full title: Deep sample inspector node (replaces the hover probe)

A native `DeepSample` node: a deep pass-through (an identity on its Source, so it costs nothing downstream) with a Position knob the user types, drags as a Viewer handle, or Ctrl+click-picks, and a settings-panel table of every raw, untidied sample at that pixel for the current frame. The table follows frame, position and upstream changes without re-rendering anything downstream. It replaces M18.P2.T3's viewer probe (the info-bar deep label and its pop-up tooltip), which is removed together with the deep image the viewer kept only for it. A member of F23 - Deep Nodes; see `PLAN/DECISIONS/2026-09-18-deepsample-node-replaces-hover-probe.md`.

## Scope

**In:**
- `DeepSample` (Deep group) with the controls Position, Accumulate, Channels and the Samples table, plus Copy / Copy All on the table.
- Position gets both viewer affordances already in the tree: the host overlay handle (`setHasHostOverlayHandle`) and M692's position-picker button (`setPositionPicker`).
- Samples are read through M692's `sampleNodeDeepInputAt()` on a worker thread. Each new request cancels the one it replaces.
- The viewer deep probe is removed in full, including the deep image retained per viewer texture and frame entry.

**Out:**
- A tidied view of the samples: tidying would show values the source file does not contain (decision 2026-09-18).
- Sampling an area or several pixels, and drawing samples in the viewer.
- Editing samples from the table.
- A Python API beyond reading the Samples knob's text.
- DeepInfo (unchanged).

**Edge cases:**
- No Source, a non-deep Source, or a position outside the data: the table is empty and the status line says why.
- A pixel with no samples: "0 samples".
- A Source that is still rendering when a new request comes in: the stale read is cancelled and only the latest request fills the table.
- Playback: requests coalesce, so the table shows the newest frame whose read finished, and the UI never waits on a read.
- Settings panel hidden: no sampling. Showing the panel triggers a read.
- Accumulate with no A channel: nothing is occluded and the values are running sums.
- Accumulate with overlapping volumes: plain front-to-back over with no splitting, so the last row can differ from DeepToImage. The docs say so.
- Pixel aspect ratio: `sampleNodeDeepInputAt()` places (x, y) in the Source's pixels.

**Assumptions:**
- M692 merges into `feature/f23-deep-nodes` with `sampleNodeDeepInputAt()` and `KnobDouble::setPositionPicker` as they are in the m692 worktree.
- `sampleNodeDeepInputAt()` is safe on a non-render worker thread, as its header comment states (so far only called on the main thread).

## Phase 32.1: Node

- [x] M32.P1.T1 — Add the DeepSample node with its knobs and synchronous table building
  - files: Engine/Nodes/Deep/DeepSample.{h,cpp,reg.inc}, Engine CMake source list, Tests/DeepSample_Test.cpp, Tests/CMakeLists.txt
  - approach: Native node modelled on DeepInfo (`Engine/Nodes/Deep/DeepInfo.h`), output kind deep; `isIdentity()` always returns input 0, as in DeepCrop.cpp. Knobs (labels = readable script names; every one evaluateOnChange false and hashExempt true): `position` "Position" 2D double, default (0, 0), unbounded, `setPositionPicker(true)` before the GUI is created and `setHasHostOverlayHandle(true)` after `page->addKnob()` as in Position.cpp, animatable and persistent; `accumulate` "Accumulate" bool, default off; `channels` "Channels" KnobChannelSet as in DeepToImage.cpp, default all channels; `samples` "Samples" placeholder KnobString, not persistent. `buildTable(time, view)` calls `sampleNodeDeepInputAt(getNode(), 0, …)` and formats a status line, then (when there are samples) a tab-separated header `Z ZBack A R G B` plus the remaining selected channels in stored order, then one row per sample in stored order with `%.9g` values. With Accumulate on, rows are sorted by (Z, ZBack) and colour plus A are a running front-to-back over. The text goes into `samples` under PassiveKnobUpdate as DeepInfo does. Main-thread synchronous path only; the worker comes in T2. Tooltips never name other applications.
  - verify: a ctest built from a DeepRenderTestEffect.h source with untidied, overlapping samples and an extra channel checks: the identity passes the Source through; the table text matches the raw stored order and values; Accumulate gives the over-composited rows; an empty pixel or a missing input gives the expected status; changing position, accumulate or channels leaves the node's render hash unchanged. Bundled gtest: no GTEST_SKIP, no ASSERT_TRUE(ptr).
  - size: M

- [x] M32.P1.T2 — Refresh the table live off the main thread
  - files: Engine/Nodes/Deep/DeepSample.{h,cpp}, Tests/DeepSample_Test.cpp
  - approach: A worker copying `ColorWarp::DragSampler` (ColorWarp.cpp): one pending request, cancels the running read through its AbortableRenderInfo, posts the result back via QueuedConnection guarded by a weak token, shuts down in the destructor. Triggers: `knobChanged` on position, accumulate or channels; `refreshExtraStateAfterTimeChanged` and `onNodeHashChanged` (as DeepInfo); a public `requestRefresh()` for the GUI. Each trigger is skipped while `Node::isSettingsPanelVisible()` is false. The table text is written on the main thread only.
  - verify: ctest requests a refresh and pumps events until the text changes; changes the frame on an animated Source and sees the new values; two quick requests leave only the second's result; deleting the node mid-read neither hangs nor crashes.
  - size: L

## Phase 32.2: Panel and viewer

- [x] M32.P2.T1 — Show the Samples knob as a read-only table
  - files: Gui/DeepSampleTable.{h,cpp} (new), Gui/KnobGuiFactory.cpp, Gui CMake source list, Tests/gui/m32_deep_sample.py
  - approach: A KnobGui on the `samples` placeholder, routed by a name/holder check in `createGuiForKnob` next to LoopDriverTable, mirroring its overrides: the status line as a label and a non-editable QTableWidget with one column per header field; `updateGUI()` rebuilds from the knob's text; `_show()` calls `DeepSample::requestRefresh()`; context menu Copy (selected cells, tab-separated) and Copy All. Fits 1920x1080 at scale 1. GUI script (coordinate mapping as in m127_ramp_overlay.py): DeepConstant×2 → DeepMerge → DeepSample → Viewer with a Source keyed over frames; open the panel, set position with `.set(x, y)`, read the table via `findChildren`; step a frame and see Z change; drag the viewer handle and see the table follow; turn on the picker and Ctrl+click; screenshot the panel. Never call `parentItem()`.
  - verify: the remote gate with `--gui Tests/gui/m32_deep_sample.py` passes; the screenshot goes to the F23 UAT.
  - size: M

- [x] M32.P2.T2 — Remove the viewer deep-sample probe
  - files: Gui/ViewerGL.{h,cpp}, Gui/ViewerGLPrivate.h, Gui/InfoViewerWidget.{h,cpp}, Engine/OpenGLViewerI.h, Engine/ViewerInstance.cpp, Engine/FrameParams.h, Engine/FrameEntry.h, Tests/Native/ViewerDeviceRoot_Test.cpp, Tests/SchedulerAbortLatency_Test.cpp, Tests/gui/m32_deep_sample.py
  - approach: Delete the probe and everything that exists only for it: the `QEvent::ToolTip` pop-up, `updateDeepProbe` and its calls, `getDeepSamplesAt` and `isLastRenderedImageDeep`, `hideDeepInfo` calls, `setLastRenderedDeepImage` with its memory accounting and the `lastRenderedDeepTiles` / `memoryHeldByLastRenderedDeepImages` fields and the interface method with its test stubs, the deep image hand-off and retention in ViewerInstance/FrameParams/FrameEntry, and InfoViewerWidget's deep label (`setDeepSamples`, `setDeepSamplesUnavailable`, `hideDeepInfo`, `getDeepSamplesToolTip`). Keep `renderDeepRoIFlattened`'s signature. The GUI script checks the info bar shows no deep label over a deep image.
  - verify: `rg 'DeepProbe|getDeepSamplesAt|setLastRenderedDeepImage|lastRenderedDeepTiles|setDeepSamples|InternalDeepImage' Gui Engine Tests` returns nothing; the build, existing viewer ctests and the GUI script pass.
  - size: M

## Phase 32.3: Docs and audit

- [x] M32.P3.T1 — Document DeepSample
  - files: Engine/Nodes/Deep/docs/DeepSample.md, any doc that mentions the viewer deep probe
  - approach: DeepInfo.md's layout ("Tolerance: none recorded", Behaviour, When the values update). Cover the three ways to set Position, raw untidied order, Accumulate (including its difference from DeepToImage on overlapping volumes), Channels, Copy / Copy All, refresh only while the panel is open, not saved with the project. Remove any text describing the old viewer probe. Never name other applications.
  - verify: the doc matches T1–T2's behaviour; rg finds no remaining probe references and no mention of other applications.
  - size: M

- [x] M32.P3.T2 — Audit the params→knob map against the reference DeepSample
  - files: none committed (PR body / report only)
  - approach: Compare the reference DeepSample controls (pos, accumulate, channels, sample list with Copy / Copy All, and defaults) from the local reference docs with the node's knobs; record each as mapped, departed or missing in the PR body. Expected departure: Channels defaults to all channels, not rgba (see Decisions).
  - verify: every reference control has a row; any "missing" row becomes a fix or a user question before the gate.
  - size: S

**Verification gate:** PR CI green (debug asserts plus release). `DeepSample_Test` and the existing viewer and deep ctests pass. Tests/gui/m32_deep_sample.py passes in the remote gate with `--gui`. rg finds no viewer probe symbols. The params→knob audit is in the PR body. The panel screenshot is queued for F23 - Deep Nodes UAT.

## Decisions

- 2026-12-01 — Viewer handle and picker: Position uses the existing host overlay handle (`setHasHostOverlayHandle` → `Node::addPositionInteract` → `PositionInteract`), the same path native nodes and OFX XY params use, plus M692's `setPositionPicker` Ctrl+click. No new overlay mechanism.
- 2026-12-01 — Panel table: a KnobGui on a non-persistent placeholder string knob, routed in `KnobGuiFactory::createGuiForKnob` like LoopDriverTable. The knob's text is the table, so ctest and Python can read it without a new knob type.
- 2026-12-01 — Responsiveness: samples are read on a cancellable worker (ColorWarp::DragSampler pattern), never on the main thread, and only while the panel is visible. The node is an identity and all its knobs are hash-exempt, so nothing downstream re-renders.
- 2026-12-01 — Channels default (planner, confirm at F23 UAT): all channels instead of the reference's rgba, to match "every channel present". Z and ZBack always show.
- 2026-12-01 — Elaborated after claim (consultant); Deps gain M692 - Deep Mattes And Noise for `sampleNodeDeepInputAt()` and the position picker.
- 2026-12-01 — Implemented as one unit (15c3e87ae7). Class is `DeepSampleNode` (`DeepSample` is already a struct in DeepPixelOps.h); plugin ID/label stay "DeepSample". Accumulate composites every listed channel front-to-back, as DeepToImage does. The table refreshes on its own show event too (KnobGui `_show()` doesn't fire on panel open). The viewer probe removal also drops UpdateViewerParams::deepImage and a third test stub (ViewerScene_Test). Audit (M32.P3.T2): pos, accumulate, sample list with front/back, Copy/Copy All mapped; channels departs (all channels vs rgba — confirm at F23 UAT); nothing missing.
