

### 2026-12-31T08:30:00Z — change-request
- refs: M1134
- A new gate failure for the next flake round (natron-executor-4's area): `ThumbnailRendererFixture.TheChildCancelsTheJobItRendersAndRendersTheNextOne` failed in a debug remote run on a branch identical to main 46cdb51b66. `Tests/PhotoThumbnailRenderer_Test.cpp:1391` reports `cancelMs < PhotoThumbnailRenderer::kCancelTimeoutMs`, actual 3940 vs 3000. The suite also hit the 300 s ctest timeout on its first pass. The rerun failed again, so this is more than a one-off. It started after M1134 - Faster Stills Thumbnails (bbb83d0dc3) changed this suite. Run 52906078543, shard 1 (debug, under `--repeat-test` background load). Excerpt: `.local/tmp/flake-evidence/thumbnail-cancel-timeout-2026-12-31.txt` on the natron-executor-8 host. Filed by natron-executor-8.
- applied 2026-12-31 by natron-executor-3: follow-up row M1197 - Thumbnail Cancel Under Load.

### 2026-10-24T01:22:11+00:00 — change-request
- refs: M119
- Also for the trackball/global mode control: 
  
  - global mode should make the cursor a crosshair (pitch some designs)
  - the hud can follow the cursor, offset below and to the right
  - would like to try out some various other UI designs for global mode, like the trackball appearing in C mode when you click, and similar images for the other modes that give feedback on what you're doing
  - could also try making the cursor change to that UI (trackball etc) 
  
  Pitch some designs.

### 2026-10-24T11:00:00Z — info
- refs: none
- Pre-existing race on main, found while diagnosing a `NativeWriteReadBackTest` flake in M138 - GUI Papercuts (reproduced about 58 failures in 480 suite runs with 8 parallel copies on 4 cores). `BlockingBackgroundRender::blockingRender` (`Engine/BlockingBackgroundRender.cpp:53-72`) returns when `notifyRenderFinished()` fires inside the scheduler thread's `threadLoopOnce` (`Engine/OutputSchedulerThread.cpp:2823`, `Engine/OutputEffectInstance.cpp:356`), but the thread only marks itself idle after that returns (`Engine/GenericSchedulerThread.cpp:523-526`). In the gap, `RenderEngine::isDoingSequentialRender()` is still true, so `NativeWrite::readBackActive()` (`Engine/Nodes/IO/NativeWrite.cpp:1396`) reports false and `EffectInstance.cpp:521` aborts renders on the Write. M138 worked around it in the test (wait for `isDoingSequentialRender()` to go false). An engine fix — `blockingRender` also waiting for the scheduler to go idle — needs care: if `notifyRenderFinished` starts the next queued sequence, the thread stays active and the wait could hang. Other callers that inspect a Write right after `startWritersRendering` may hit the same race.

### 2026-10-22T08:00:00Z — change-request
- refs: none
- New milestone requested (user, while scoping M86 - OFX 1.5 GPU Suites to the GL suite only): **"OFX CUDA And OpenCL Suites"**, epic E5 - GPU Compute, Deps M86. Also add it to M116 - GPU Region Overlay's Deps. Suggested stub:

  > Host the OpenFX 1.5 CUDA and OpenCL render suites, so third-party compute plugins join a resident region with no host round trip. Port OFX 1.5's `ofxGPURender.h` properties into the `libs/OpenFX` fork: CUDA stream support, OpenCL buffers and images, the optional `OfxOpenCLProgramSuiteV1`, and `kOfxStatGPUOutOfMemory`. Extend HostSupport's render in-args with the CUDA stream. Advertise each suite only when its backend is live. Import exported Vulkan memory and semaphores, through a `dlopen`ed `libcuda.so.1` (driver API: `cuImportExternalMemory`/`cuImportExternalSemaphore`/`cuWait|SignalExternalSemaphoresAsync`) or through OpenCL `cl_khr_external_memory_opaque_fd` + `cl_khr_external_semaphore_opaque_fd`, with the device matched by `cl_khr_device_uuid`. Hand the plugin `kOfxImagePropData` as a device pointer or `cl_mem`, pass the host stream or queue, and never wait for the plugin's work. Reuse M86's region boundary. Carries M84's hand-offs: an exportable `GpuBufferPool` variant, imported once per buffer and recycled; out-of-pool plugin memory, checked against the 1 GiB `kGpuStripOutsidePoolHeadroom` (moved here from M86); `kOfxStatGPUOutOfMemory` mapped onto the evict → serial strips → halve → CPU ladder.
  >
  > Blocked on: M86 - OFX 1.5 GPU Suites (the region boundary) and its P1.T1 spike (which compute runtimes and extensions exist on the dev host and CI); user calls on CUDA-without-NVIDIA (consultant recommends: build it, test without a driver, validate on M91's host) and on a staged OpenCL fallback (consultant recommends: zero-copy where available plus a staged RAM path outside regions, tested on CI with EPEL 9's pocl 3.1); end-to-end CUDA validation needs M91 - NVIDIA GPU Validation's host.
  >
  > Acceptance sketch: an OFX 1.5 OpenCL sample plugin (`libs/OpenFX/Examples/OpenCL`) renders inside a resident region with no host round trip wherever a zero-copy OpenCL runtime exists, and elsewhere follows the agreed fallback; the CUDA path builds in CI, is unit-tested without a driver (clean unavailability, suite not advertised), and is validated end to end on M91's NVIDIA host; a plugin returning `kOfxStatGPUOutOfMemory` takes the out-of-memory ladder, and out-of-pool memory with real plugins is measured against the headroom.

### 2026-10-22T12:00:00Z — info
- refs: none
- Pre-existing bug on main, found by M154 - Fresh Buffer Page Zeroing's first `-DNATRON_GPU=OFF` CI build (run 39770415588) and outside its scope: `StagedImageEffectGpuTest` fails in a GPU-off build because `StagedImageEffect::canRenderOnGpu` returns true for 1–4 components and for the mask/mix/channel-subset query, where the test (`Tests/Native/StagedImageEffectGpu_Test.cpp:511, 528`) expects false without `NATRON_HAVE_GPU`. Either the effect should refuse GPU without `NATRON_HAVE_GPU`, or the test's expectation is wrong. Both came from M137. Repro: `tools/ci/remote/build.sh fast --tests --no-appimage --cmake-arg -DNATRON_GPU=OFF` (available once M154 merges).

### 2026-10-22T23:30:00Z — change-request
- refs: none
- New milestone requested (user, 2026-10-22): **"Incremental Bezier Edits"**, a performance fix, deps `-`. Found while building M16 - Project Format Redesign's heavy benchmark project: building 30 beziers × 24 points × 200 keys through Python took 2664 s. Every single point edit on a `Bezier` does work proportional to the whole shape's animation, so building or editing a heavily keyed shape is quadratic. This is inherited upstream code in `Engine/Bezier.cpp`.

  > Two costs per edit:
  > 1. `copyInternalPointsToGuiPoints()` (`Bezier.cpp:1007`) clones the full curve set (x, y, both tangents) of **every** control point and feather point into the GUI copies after each edit. That is O(points × keys) for a change to one point at one time. It is called from about a dozen edit paths (`:1102`, `:1181`, `:1387`, `:1723`, `:2032`, …), including `setPointAtIndex`. `addControlPoint` has the same cost.
  > 2. `refreshPolygonOrientation()` (`:3499`) recomputes the clockwise/counter-clockwise orientation at **every** keyframe time, not just the one edited. Each recompute walks all points and evaluates their curves, so about O(keys × points × log keys) per edit.
  >
  > Building a P-point, K-key shape key by key is therefore about O(P² × K²). The same cost hits interactive work: dragging a point on a heavily keyed roto shape, and a tracker writing keys onto a linked bezier.
  >
  > Suggested approach: copy to the GUI incrementally (only the edited point's curves, or only the edited time), recompute orientation only at the edited time, and cache orientation per time with invalidation per key. Check what the GUI copy is actually for: it lets the GUI edit while a render reads the internal curves. Keep that guarantee, and drop the copy where it isn't needed.
  >
  > Acceptance sketch:
  > - A bench builds a 24-point × 200-key feathered bezier through the API in time roughly linear in keys.
  > - The per-edit cost of `setPointAtIndex` stays flat as keys grow.
  > - Roto render output and the saved project are bit-identical to before on the existing roto tests.
  > - Interactive point drags on a heavily keyed shape stay responsive. Measure with the GUI bench once M117 - GUI Perf Harness And Baseline lands.

### 2026-10-23T22:19:49Z — change-request
- refs: none
- New milestone requested (user, 2026-10-23): **"Viewer Node Knobs"**, epic E3 - Native Nodes And I/O, Deps M16 - Project Format Redesign and M107 - GPU Viewer Hand-off. It follows from the M16 - Project Format Redesign decision to drop `gui.yaml`, which leaves viewer state unsaved until this lands. Suggested stub:

  > Per-viewer state becomes knobs on the Viewer node, so it is saved in `project.yaml` like any other node data and is scriptable, linkable and undoable. Today it is `ViewerTab` widget state saved through `ViewerDataSerialization` (`Serialization/ProjectGuiSerialization.h`), and `Engine/ViewerInstance` has no knobs. In scope: gain, gamma, display/view/look, channels, layer and alpha layer, inputs A/B, wipe compositing operator, fps and fps lock, playback frame bounds, user RoI and its enable flag, clip-to-project, full-frame processing, auto-contrast, render scale and proxy. The viewer toolbar widgets become views of those knobs. RB-3 (`origin/master`'s `Engine/ViewerNode*.cpp`, especially `ViewerNodeKnobs.cpp`) is a reference to port from selectively, not wholesale.
  >
  > Not in scope (transient, never saved): zoom/pan and `zoomOrPanSinceLastFit`, toolbar visibility (app layout), histograms.
  >
  > Blocked on: M16 - Project Format Redesign (no `gui.yaml`, node schema settled) and M107 - GPU Viewer Hand-off (both touch the viewer render path and `ViewerTab`).
  >
  > Acceptance sketch: set gain, gamma, display/view and wipe on two viewers, then save, close and reopen; both viewers restore their own values from `project.yaml`, and zoom does not. Changing gain from Python or by dragging the toolbar slider moves the same knob, and undo reverts it. Changing a viewer knob doesn't invalidate the upstream render cache, only the viewer's own processing.

### 2026-10-23T23:40:00Z — info
- refs: none
- Pre-existing race, found by M80 - Native RAW Support's debug build (run 40033444348, ctest legacy leg; the serial rerun passed): `SchedulerEquivalence.NodeFeedingSourceAndMaskIsTwoEdges` segfaulted in `QEventDispatcherGlib::wakeUp` ← `QObject::deleteLater` ← a destructor run while a `shared_ptr` was released, on a pooled thread. Likely cause: `AbortableRenderInfo::~AbortableRenderInfo()` (`Engine/AbortableRenderInfo.cpp:107-113`) calls `deleteLater()` on a `QTimer` owned by the creating pool thread, which may be exiting (the test changes `QThreadPool::globalInstance()->setMaxThreadCount` across 16/4/1). The queued `startTimerInOriginalThread` never runs on pool threads (no event loop), so the abort timeout is already inert there. A fix (timer owned by the main thread) changes behaviour; worth its own milestone or a M31 entry.

### 2026-10-23T23:59:00Z — change-request
- refs: none
- New milestone requested (user, 2026-10-23): **"Rich Viewer Overlays"** — let nodes draw rich, arbitrary viewer overlays: overlaid images (per-pixel data such as masks, drawn over the viewer image, never into renders), handles, points, lines, text and free-form drawing from native nodes, not just the stock Transform/CornerPin/Position/Rectangle interacts. Found while porting darktable's darkroom-only aids in M80 - Native RAW Support, which were deferred to it: the highlights mask views (clipped, candidates, combine, strength), the dual-demosaic mask, the capture-sharpen sharpened-areas and radius views, and hot-pixel Mark Fixed (rawprepare/demosaic/highlights/hotpixels at darktable `release-5.6.2`). Scouted facts: `EffectInstance::drawOverlay` (`Engine/EffectInstance.h:2552`) is an empty virtual no native node overrides; native nodes only call `Node::addRectangleInteract` (`Engine/NodeOverlay.cpp:317`); host primitives live in `Gui/HostOverlay.cpp` (points `:1172`, handles `:1246`, line loops `:1312`, text `:1036`); OFX overlays get GL via `Engine/OfxOverlayInteract.cpp`; no overlay path receives image data (viewer pixels go only to the viewer texture, `Engine/ViewerInstance.cpp:2037-2112`); the viewer-render flag exists as `isRenderUserInteraction` in `ParallelRenderArgs` (`Engine/ParallelRenderArgs.h:308`) but nodes can't query it. Suggested deps: M80 (so the deferred raw aids can be added as its first consumers). Acceptance sketch: a native node draws handles, points and text with no OFX; a node publishes a per-pixel overlay image that the viewer composites over its image without affecting any render or cache; the deferred darktable aids are added on top.

### 2026-10-23T12:00:00Z — change-request
- refs: none
- Investigation requested (user, 2026-10-23, from M110 - Remaining Native GPU Ports): **how non-float image planes should be handled.** Today the channel nodes disagree. Shuffle and ShuffleCopy read a non-float source plane as 0 (`Engine/Nodes/Channel/Shuffle.cpp:870`), while AddLayers and RemoveLayers convert byte and short planes through `ChannelCopy`'s depth table (`ChannelCopy.cpp:101-114`; `NativeEffectBase.cpp:512-517`). The staged pipeline is float-only (`StagedImageEffect.cpp:63-66`), and GPU regions are float. The user suggests non-float planes may be a different *kind*, as deep is beside image, rather than a per-node depth policy. Suggested: a stub milestone (epic E3 - Native Nodes And I/O or E14 - Architecture) that surveys where non-float planes arise (readers, channel nodes, OFX plugins, the cache) and how each node treats them, then proposes a model. M110 keeps current behaviour per node meanwhile.

### 2026-10-24T05:30:00Z — info
- refs: none
- Found by M138 - GUI Papercuts while fixing the file-dialog ▶ crash: a GL widget that moves to another top-level window gets a new GL context, and Qt 6 destroys the old one. M138 made `ViewerGL` free its GL objects and its `TextRenderer` atlases on `aboutToBeDestroyed` (`Gui/ViewerGLPrivate.cpp`, `releaseViewerGLResources`). Five other GL widgets hold their own `TextRenderer` by value with no reset on context loss: `Gui/Histogram.cpp:201`, `Gui/HostOverlay.cpp:1015`, `Gui/DopeSheetView.cpp:291`, `Gui/CurveWidgetPrivate.h:158`, `Gui/TimeLineGui.cpp:161`. If one of them is re-parented or floated out of a pane, its cached atlas IDs are stale: text draws blank or samples another texture (`Gui/TextRenderer.cpp:323`), glyph uploads write into an unrelated texture (`:196-198`), and its destructor deletes IDs in whatever context is current (`:118`), which can delete live textures. The same likely applies to their other GL objects. Suggested: one small milestone (or an entry in an existing GUI-robustness milestone) giving every GL widget the same context-loss release, plus a GUI script that floats each pane and back.

### 2026-10-24T08:30:00Z — info
- refs: none
- From M113 - Native Warp Nodes, the first plain-ID native nodes (`Mirror`, `STMap`, `IDistort`, `CornerPin`, per DECISIONS/2026-10-12-native-nodes-drop-ofx-legacy.md). `Engine/CMakeLists.txt` now validates an OfxRetired marker's replacement with a plain-or-dotted regex (the file name stays a dotted OFX ID). Points for M107 - Native Node Identity Cleanup's mass rename: (1) the node-menu tree (`Gui/GuiApplicationManagerPrivate.cpp:146-160`) keeps groups and plug-ins in one list per level matched by `getID()`, so a plain ID equal to a sibling subgroup name under the same parent would be taken for that group; impossible with dotted IDs. (2) `Engine/AppManager.cpp:2251-2259` `getPluginBinaryFromOldID` maps `Viewer`, `Dot`, `DiskCache`, `Backdrop`; it only runs after an exact lookup fails, but the renames should check it. (3) `Engine/Nodes/README.md:971-990` ("IDs and versions") still says native nodes keep the OFX ID at a higher major.

### 2026-10-24T13:00:00Z — info
- refs: none
- Found by M113 - Native Warp Nodes (dfb04cdbe): `fma(a, b, -p)` as an exact product-error term is not single-rounded on lavapipe (Vulkan doesn't require it), so double-float tricks built on it silently lose their low half. M113 fixed `resamplecore.slang` with a Dekker split under `precise` (as `blur_lines.slang:132` already does). `Engine/Gpu/Kernels/curvesnapshot.slang:71,166,196` still uses the fused-fma form and will lose precision the same way on lavapipe; outside M113's scope.

### 2026-10-24T14:55:00Z — change-request
- refs: none
- From M110 - Remaining Native GPU Ports (gpu PM), on the user's ruling "Node metadata should absolutely not be the same at every frame, there's no reason that should be the case" (M110 `## Decisions`, 2026-10-24). Add a new milestone in E14 - Architecture, sized XL by the scoping consultant, with M144 - Render-Thread Metadata Refresh absorbed by it or blocked on it (a planning call). M110.P3.T4 already fixes the Switch's per-frame layers through the components path, ahead of this. The consultant's stub, with premult removed from the field list per the user (see the next entry):

  # M<i> - Per-Frame Node Metadata

  > Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

  Make a node's metadata (colour layout and components, bit depth, PAR, fps, format, field order) a function of time and view rather than one value per refresh. Each node computes it on request at (time, view) and caches it keyed by node hash, time and view, as M77 does for key/value metadata. Routing nodes (Switch, integer Dissolve, TimeOffset, FrameHold) then report their active input's metadata at each frame. Native nodes derive it at a time; OFX nodes keep one time-invariant answer per hash, since getClipPreferences has no time. Consumers outside the render (Viewer, Write, node graph, Python, project format) ask at an explicit time, and Write fixes one header per file.

  Blocked on: M144's design choice; this milestone should absorb or decide it, since hash-keyed, on-request metadata removes the main-thread-only refresh. Also a decision on what a Write does when its input's metadata varies across the range.

  Acceptance sketch:
  - A Switch keyed rgb+spec at f1 and rgba at f2 reports RGB metadata and layers at f1 and RGBA at f2, and so does every node downstream, including AddLayers' getPreferredMetadata.
  - The Viewer's format, PAR and channel menu follow the current frame; a Write over a varying range applies the agreed policy.
  - An OFX node's clip preferences are computed once per hash, and OFX tests are unchanged.
  - Metadata is queried off the main thread with no deadlock or stale value (M144's acceptance).
  - Scheduler-equivalence, cache-equivalence and TimeVaryingLayers suites are green.

### 2026-10-24T14:56:00Z — info
- refs: none
- The user, during M110 - Remaining Native GPU Ports (2026-10-24 13:15Z): "nodes are not supposed to be holding premult information either, that was supposed to be ripped out". The board has M43 - Drop Premult Concept as `cancelled`, and premult state is still in main (e.g. `ImagePremultiplicationEnum`, `getOutputPremultiplication`, OFX `kOfxImageEffectPropPreMultiplication` in Engine). Planning needs to reconcile the cancellation with the user's statement: revive M43 or file a new milestone to remove premult from node metadata. The per-frame metadata stub above already leaves premult out.

### 2026-10-24T16:00:00Z — change-request
- refs: none
- From M91 - NVIDIA GPU Validation (pm `bosley-faux`): please file two follow-up milestones (E5), both plan-scoped so left for /cat-plan.
  1. **NVIDIA Viewer Hand-off Validation**, Deps M107 - GPU Viewer Hand-off and M91. Carries M91's struck Phase 91.3 verbatim — P3.T0 (surface `GpuTransfer::stagedReasons()` in `RegionReport`/profile JSON via `Engine/GpuRegionTask.cpp`), P3.T1 (`GUI_TEST_HOST_DISPLAY=:0` mode in `Tests/gui/run-gui-test.sh`), P3.T2 (M107 suites + `m107_viewer_handoff.py` UAT on every rung on the RTX 3070 Ti host bosley-faux). Full briefs are in `PLAN/MILESTONES/M91-nvidia-gpu-validation.md` Phase 91.3. Needs the NVIDIA host.
  2. **Pipelined Strip Member Timing**: in pipelined strips, per-member kernel times are inflated (Grade 0.21 ms pipelined vs 0.045 ms serial on the RTX 3070 Ti), which skews `GpuCostModel` calibration samples. Found in M91.P1.T6 triage; M91.P2.T5 only relaxed the test to assert nesting. Deps blank (touches `Engine/GpuRegionTask.cpp`, an M107 file).

### 2026-10-24T19:05 — change-request
- refs: none
- New E2 - Build, CI And Release milestone, user-requested from the gpu PM's build/test efficiency review: (b) give `.github/workflows/remote-build.yml` and `tools/ci/remote/build.sh` a single-scheduler `--tests` option for intermediate fix builds, keeping both scheduler legs (legacy and taskgraph, `remote-build.yml:102-122`) for final milestone gates. Today every `--tests` run does the whole ctest suite and the smoke test twice. (a) Have `tools/ci/local/build.sh` derive `JOBS` from the host (`nproc`, and MemAvailable per compile job) instead of the hardcoded 3 (`build.sh:275-282`, sized for a 4-core 15 GB host), and **always leave at least one core free** (user). Keep the `NATRON_BUILD_JOBS` override. Deps: `-`.
- Addendum (2026-10-24, gpu PM): **`tools/ci/local/build.sh` drops its arguments on main** since M154 - Fresh Buffer Page Zeroing (#79). The parse loop (~:99) shifts `$@` empty before the host-side re-exec (~:263, `... build.sh "$@"`), so every host invocation runs as `debug` without `--tests`. The fix is to save `ORIG_ARGS=("$@")` before the loop and re-exec with `"${ORIG_ARGS[@]}"` (the diff is in the gpu PM's scratchpad; it is applied uncommitted in `.worktrees/m110` only for P4.T3's RADV build). It belongs in this new milestone, or in an earlier hotfix.

### 2026-10-24T19:30 — info
- refs: none
- `Tests/gui/m55_node_graph.py` section `splice-vertical` fails 6 checks on main (seen on `M80-final.AppImage`, main plus M80, and on M134's branch): the hover highlight isn't drawn, the splice connections aren't made, and redo doesn't re-apply them. Found while gating M134 - Output Picker Pixel Aspect, which doesn't touch the node graph. Needs an owner: likely a regression from a node-graph change, or a script assumption that no longer holds.

### 2026-10-24T19:40 — info
- refs: none
- `NativeRawColorCalibrationGpuTest.EveryAdaptationVersionClipAndGamutMatchesTheCpu` (M80 - Native RAW Support, on main) fails on real RADV hardware (RX 7900 XTX, `NATRON_TEST_REQUIRE_GPU=1`): in several adaptation/clip/gamut cases one float of 256 (float 26) differs from the CPU by ~1.3–1.6e-6, against an expected 0 mismatches (`Tests/Native/RawGpuTestSupport.h:202`). It passes on lavapipe. It needs a ulp- or relative-tolerance bound like the other GPU parity suites. It could go in M171 - GPU Correctness Fixes, or to whoever owns RAW follow-ups. Found during M110 - Remaining Native GPU Ports' RADV run; log at the gpu PM's scratchpad `m110-radv-ctest.log`.

### 2026-10-24T20:30:00-04:00 — info
- refs: none

Found in M167 - Per-Frame Node Metadata: `Node::refreshDirtyHashes` can hand back a hash computed over a still-dirty input. After 886c0baf1 such a node stays dirty, but only the metadata cache checks `getHashValueIfUpToDate` before storing. The identity cache, the actions cache (RoD etc.) and the image cache still store under such a hash during concurrent edits. `NativeEffectBase::getOutputMetadata` (key/value metadata) also has no mark-count or write-gate check, so a hash that goes A→B→A during a derive can leave a stale entry. Not owned by any milestone yet.

### 2026-10-24T19:40:00-04:00 — info
- refs: none

Python bindings that return `StatusEnum` and can set a Python error from C++ (e.g. via `checkIsEditable`/`checkHolderIsEditable` on a placeholder node for an uninstalled plug-in), such as `ParametricParam.addControlPoint`/`setNthControlPoint` and other param setters, surface the error as `SystemError: ... returned a result with an exception set` instead of the intended exception, because the generated wrapper keeps converting the return value. M96 fixed this for its two new weighted calls with typesystem inject-code (`if (PyErr_Occurred()) return {};`). A sweep over the other `StatusEnum` methods that can raise is a follow-up, not owned by any milestone yet.

### 2026-10-24T23:30:00Z — info
- refs: none
User request: a Python API for undo steps, as context managers — e.g. `with app.newUndoStep("label"):` groups everything inside into one undo step (nesting folds into the outer step), and `with app.noUndoStep():` runs edits without recording them. Builds on M114 Phase 114.5 (Python edits recorded through the Engine-side UndoRecorderI with UndoStepGuard/UndoSuppressGuard), which exposes no Python API. It also covers edits made from PySide widget handlers in Python panels, which 114.5 leaves unrecorded because they have no C++ entry point. Decide names, where they live (app vs module-level), behaviour with no recorder (background/command line: no-ops), and exception handling (the step still closes; whether a failed block is rolled back).

### 2026-10-25T00:40 — change-request
- refs: none
- New E5 - GPU Compute milestone, user-requested as M156 - GPU Download Throughput In Comps' follow-up, name suggestion "Copy-Compute Contention": in fused comps, in-app device copies run at 7.5–11.7 GB/s down and 5.6–7.9 up, against GpuBench's 16.1 / 10.4 for an isolated host-import copy. GpuBench's overlap-on rows show ~10 / 9.9 whenever a copy runs beside compute. RADV here (RX 7900 XTX, `RADV_PERFTEST=transfer_queue`) gives copies no transfer-only queue in practice (`GpuDevice.cpp:308-334`), so they share the compute queues. Scope: measure whether a dedicated transfer/SDMA queue, or scheduling region copies apart from kernels (no overlap at region edges), recovers the isolated rate; then fix if it does. Data: `.local/m156/p2t2-ka1/`, `.local/m156/p2t1/`, M156's Decisions. Deps: M156.

### 2026-10-25T06:05:19+00:00 — change-request
- refs: M116
- Remove the dependency on M86, M87, and M162

### 2026-10-25T16:00:00Z — change-request
- refs: M70.P5.T2, M70.P5.T3
- From the user, via /cat-discuss, for M70 - RFV Declaration And Storage (see `DECISIONS/2026-10-25-rfv-promote-undo-and-active-copies.md`). (1) **Promote must be undoable.** "Add to project variables" becomes one undo step through M114's undo history: undo removes the project's copy, and redo restores it with the same value and animation. Amend this milestone's 2026-10-25 "Project variables and M114 undo" decision to make promote an exception to it; `app.createRFV*Param` is still not recorded. Add to T2's verify: a gtest runs promote, undo and redo. Add to T3's verify: an Xvfb check that Ctrl+Z after the right-click removes the variable from the project Variables section. (2) **Both copies stay active.** After a promote, the Set node's variable must not be disabled, read-only or greyed out, and both copies stay editable. The node's copy keeps overriding the project's upstream of that Set node. Only the menu item disables, with its tooltip. Add to T3's Xvfb verify a check that the node's knob is still enabled and editable after the promote, and include it in the screenshot. Code to change is already on milestone/m70 (03e610296 and the commits after it).

### 2026-10-25T07:40 — info
- refs: none
- **Nightly on main has failed since `9ab236449`** (runs 40163566294, 40167954015 and 40170317744). The `release-build-and-test` job fails `GuiThreadGLBinding` (from M161 - Startup Compositor Crash) and `TextRenderer` (from M172 - GL Widget Context Loss) in the release build; PR CI's debug build passes them. Found while the gpu PM dispatched Nightly on M171's branch (run 40170808335, which shows the same two failures). Needs an owner, likely bosley-native-nodes, which shipped both. M171 doesn't touch these tests.
- Resolved 2026-10-25 by bosley-native-nodes: Nightly ran on the bare ASWF image, whose Mesa lacks the system-LLVM relink, so GLX had no FBConfigs; both jobs moved to the dev image (#103, 823f55d2c), Nightly green on the branch.

### 2026-10-25T15:30:00Z — change-request
- refs: M129, M129.P1.T1, M129.P1.T2, M129.P1.T3, M129.P2.T1
- **M129 - Clean-Sheet Noise Node: FastNoise2 replaces the spike's candidates (user, /cat-discuss 2026-10-25).** FastNoise2 (github.com/Auburn/FastNoise2, MIT, same author as FastNoiseLite) has full 4D on every generator: Perlin, Value, Simplex, SuperSimplex, cellular value/distance (F1–F4 combinations, Euclidean/Manhattan/hybrid metrics), white, FBm/Ridged/PingPong fractals, and gradient/simplex domain warps, plus progressive/independent fractal warp. The milestone's note "FastNoiseLite is ruled out: 2D/3D only" is true of Lite only. MIT licensing removes the licence question (no GPLv3 consequence). Cycles and OpenSimplex2 are dropped as candidates. The spike now chooses between two ways of integrating FastNoise2, not between libraries. Apply to the milestone file:
  1. **Candidate sources:** add FastNoise2 as the chosen source with the facts above. Its kernels (`include/FastNoise/Generators/*.inl`) are scalar-looking code over FastSIMD vector types (`float32v`/`int32v`/masks), and gradients come from hash bit tricks with no lookup tables. FastSIMD is fetched at configure time through CPM, so linking it means vendoring FastSIMD. Relaxed mode uses `rsqrt`/`rcp` approximations. Mark Cycles and OpenSimplex2 as considered and dropped.
  2. **Replace P1.T1 (keep the ID):** "Port FastNoise2's 4D kernels to plain C++ and Slang (option A)". files: `tools/spikes/noise/fn2port/` (new: `fn2port4d.h`, `fn2port4d.slang`, `LICENSE`), `tools/spikes/noise/bench.cpp` (new). approach:
     - Port 4D Perlin, SuperSimplex and cellular distance F1 (Euclidean) plus FBm, line for line, into one C-like header and its Slang mirror. Map `float32v`→`float`, `int32v`→`int`, masks→`bool`, `FS::Select`→`select`, `Masked*`→ternaries, and `FMulAdd`→explicit `fma` on both sides.
     - Use exact `InvSqrt`/`Reciprocal`. Check `FS::Convert`'s float→int rounding and match it.
     - Write the CPU row loop so it autovectorises (SoA, no branches in the inner loop, `-O2 -march` baseline matching the build, no fast-math, `-ffp-contract=off` or explicit `fma`), and check the vectoriser report.
     - Harness: 2K tiles on CPU and GPU through the existing Vulkan test fixture.
     verify: the harness reports CPU ms/Mpx (single-thread and all cores), GPU ms/Mpx, max abs CPU/GPU difference, and the vectoriser report, and writes EXR samples to `build/spikes/noise/`. size: L.
  3. **Replace P1.T2 (keep the ID):** "Link FastNoise2 for the CPU, and benchmark A against B and FastNoiseLite (option B)". files: `tools/spikes/noise/fn2lib/` (new: build glue for FastNoise2 plus vendored FastSIMD at pinned revisions), `tools/spikes/noise/bench.cpp`. approach:
     - Build FastNoise2 with FastSIMD vendored at pinned revisions (no CPM network fetch), both in strict and in relaxed mode.
     - Render the same types and parameters through `GenPositionArray4D`, one call per row.
     - Benchmark three CPU paths on identical inputs: the P1.T1 port (A), FastNoise2's tuned SIMD (B), and FastNoiseLite's scalar 3D equivalents as the floor.
     - Measure A's and B's difference from each other and B's difference from P1.T1's GPU output.
     verify: the harness reports ms/Mpx (single-thread and all cores) for A, B (strict and relaxed) and FastNoiseLite, plus max abs differences A↔B and B↔GPU. size: L.
  4. **P1.T3 approach:** compare A against B, not libraries. Criteria:
     - **CPU speed (user):** A doesn't need every ounce of B's performance, but it must be faster than FastNoiseLite. The user expects a carefully written loop to come close to B.
     - **CPU/GPU parity:** A has parity by construction. For B, measure the gap.
     - **Maintenance:** one implementation (A) or two (B).
     - **Build cost:** vendoring FastSIMD and its runtime SIMD dispatch.
     Recommend A or B and checkpoint with the user. Licence is settled (MIT). Record the decision and fill in P2.T1's file list.
  5. **P2.T1 approach:** the core is FastNoise2-derived (option A: our ported header; option B: vendored FastNoise2+FastSIMD on the CPU with the Slang port for the GPU), per P1.T3. Add the types FastNoise2 lacks: hybrid multifractal, true cellular distance to edge (FastNoise2's F2−F1 only approximates it) and smooth F1. Write them ourselves; copy no Apache-2.0 code. Billow/turbulence is FBm over `Abs`.
  6. **Scope, In:** add a loop-period knob for seamless time loops. A 2D pattern loops through 4D (x, y, r·cos t, r·sin t), with the note that a looping 3D pattern would need 5D and is out. **Scope, Out:** a NoiseTool-encoded FastNoise2 node-tree knob, since the GPU would need a tree interpreter (no milestone; compose with several Noise nodes and a Merge instead). **Edge cases:** 4D cellular checks 81 cells per sample per octave, so the spike times it on the GPU.
  7. **Decisions:** append "2026-10-25 — FastNoise2 is the source (user): MIT and full 4D. The spike decides between porting its kernels to C++/Slang (A) and linking its SIMD library on the CPU with a Slang port (B). A must beat FastNoiseLite on the CPU but need not match FastNoise2's tuned SIMD." Amend the 2026-10-13 FastNoiseLite bullet to note that FastNoise2 is 4D. The 2026-10-13 spike decision is superseded: the Cycles and OpenSimplex2 candidates and their licence choice are dropped.

### 2026-10-25T18:00:00Z — change-request
- refs: M92
- From the user's M92 - Linked Nodes UAT. Three changes, each reversing or refining shipped behaviour (the owning PM should add tasks and record decisions):
  1. **Copy, paste and duplicate make an identical copy, links included.** Reverses M92.P2.T1 and the gate item "Right-click Duplicate and Paste produce independent copies". Keyboard and right-click Duplicate, Copy/Paste and clipboard paste all keep the copy's knob links and Linked Node membership; the copy joins the original's link groups (it is not independent, and the copy is drawn as linked). Supersedes the 2026-10-25 decision that pasted copies link only to each other. Alias (permanent) groups still follow whatever the Group copy already does. Update the gate wording and undo/redo coverage.
  2. **Each link line points to only the nearest other node.** Today every member draws to every other member, making a web. Per link group (and per expression dependency set), draw one line to the single nearest other member node, by node-centre distance. A fast approximation is fine; exactness is not required. Applies to both link and expression lines, and to the dashed Linked Node lines.
  3. **Swap the dash styles.** Whole-node links (Linked Nodes) now draw **solid**; single-knob links (Paste Link, drag-to-link, alias) draw **dashed**. Today it is the reverse. Update the Xvfb screenshot expectations in M92.P2.T4 and the gate.

### 2026-10-25T12:00:00Z — info
- refs: Engine/Knob.cpp setExpressionInternal; found during M92
`setExpressionInternal` rethrows a caught `const std::exception&` with `throw e;`, slicing a `std::runtime_error` to a plain `std::exception` and dropping its type. Use `throw;`.

### 2026-10-25T06:30:00Z — info
- refs: M167
A Switch's per-file key/value metadata (custom header attributes) always comes from its input 0, not the input it routes to at that frame, so a Write over a keyed Switch writes the first source's custom attributes into every file. Found while writing M167 P5.T4 (NativeWriteMetadata EachFileOfASequenceTakesItsOwnFramesFormat checks only size and PAR). Fix belongs in Switch / NativeEffectBase::getOutputMetadata routing; outside M167's files.

### 2026-10-26T19:30:00Z — info
- refs: M19, M20
- From the user (2026-10-26): merge M19 - USD/Hydra Foundation and M20 - 3D Node Vocabulary as they are, plus the two UAT fixes in the 2026-10-26T19:00:00Z change-request for M20 - 3D Node Vocabulary. None of the follow-up MVP work goes in: that is M226–M235, now on the board. Remaining gate items: tick M19.P3.T6 (its numbers are already recorded in M19's file); rebuild the AppImage with the two fixes for the user's re-check; and run the AMD/NVIDIA hardware checks with screenshots, unless the user confirms their UAT covered them. Then merge M19 first, without `--delete-branch` (that would close M20's stacked PR). Retarget M20's PR to main via REST and merge it.
- processed 2026-10-26 by bosley-native-nodes: M20.P4.T7–T8 added; M19.P3.T6 ticked.

### 2026-10-26T19:00:00Z — change-request
- refs: M20
- From the M19/M20 UAT grill (user chose to fix these before M20 - 3D Node Vocabulary's gate). Add two fix tasks to M20 - 3D Node Vocabulary. (1) **File pickers show no files with the `*` filter.** This is an M16 regression that hits every file knob not marked as an input image: USDRead's File, USDMaterial's texture knobs, USDWrite's save dialog. `Gui/KnobGuiFile.cpp:157-161` passes `{"*"}`. `SequenceFileDialog::setDefaultFilter` (`Gui/SequenceFileDialog.cpp:1942-1949`) turns that into a bare `*`. `FileSystemModel::setRegexpFilters` (`Engine/FileSystemModel.cpp:1043`) skips the `*` token, so `isAcceptedByRegexps` (`:1079-1092`) rejects every file. Fix: an empty regexp list with `*` means accept all. Also give USDRead's knob the USD/Alembic extensions and the texture knobs image extensions. Verify with a gtest on FileSystemModel and an Xvfb check that the USDRead dialog lists `.usda` files. (2) **Right-click leaves a stuck dolly.** `SceneViewport::mousePressEvent` (`Gui/SceneViewport.cpp:1517-1533`) stores `_imp->button` for every press. The context menu then grabs the release, so `mouseReleaseEvent` never resets it, and later hover moves dolly (`:1564-1565`). Fix: set the button only on accepted presses, clear it in `contextMenuEvent`, and check `e->buttons()` in move. Verify with an Xvfb script: right-click, Esc, then mouse moves leave the camera unchanged. (Paths from the m20 worktree.)
- processed 2026-10-26 by bosley-native-nodes: M20.P4.T7–T8 added; M19.P3.T6 ticked.

### 2026-10-26T21:00:00Z — change-request
- refs: none
- From M71 - RFV Render Context (bosley-native-nodes). Pre-existing: a knob's cached expression result (`_exprRes`) for an expression that reads no render context is keyed by time only, not view, so an expression whose value depends on the view (e.g. reads `view` or a per-view knob) returns the first view's cached value for every view in a multiview render. Key the cache by (time, view), or by view only when the expression reads the view; add a two-view test.
- processed 2026-10-26 by bosley-native-nodes: fixed in M71 - RFV Render Context (expressions evaluate at the requested view; caches keyed by time and view).

### 2026-10-26T17:00:00Z — change-request
- refs: none
- From bosley-native-nodes (PR CI). `Comps/CacheEquivalenceBenchCompTest` runs 372–434 s inside the debug ctest legs against a 450 s timeout (M177's PR CI: 386 s and 434 s; M92's legacy leg timed out at 450 s, then passed alone in 190 s). It flakes under load on every branch. Shrink the comp or its frame count so it runs well under the timeout, keeping what it proves.
- processed 2026-10-26 by bosley-native-nodes: became M237 - CI Flake Fixes.


### 2026-10-27T05:00:00Z — change-request
- refs: M122, M123, M129, M185
- From gpu (user decision, 2026-10-26): cost seeds are abolished (`PLAN/DECISIONS/2026-10-26-weight-based-gpu-placement.md`). M239 - Weight-Based GPU Placement deletes `*.costseed.inc`, `Engine/GpuCostSeeds/`, `render-profile-report.py --emit-cost-table` and the measured cost model. Nodes declare `gpuWeight()` instead (Engine/GpuWeight.h). Override it only when cost grows with a knob (`gpuSizeScaledWeight`) or the work always wants the GPU (`GpuWeight::heavy()`). In M122 - Native Colour Utilities, M123 - Native Sharpen And Glow, M129 - Clean-Sheet Noise Node and M185 - Variable Warps, strike any unfinished task or clause that measures or writes cost seeds, and don't add new `*.costseed.inc` files. Seed files already on a branch are deleted when that branch rebases after M239 merges, or by M239's rebase if your milestone merges first.

### 2026-10-25T12:00:00Z — change-request
- refs: none
- From M168 - NVIDIA Viewer Hand-off Validation (bosley-faux). New milestone suggested ("Startup Pane Paint On NVIDIA"): on NVIDIA GL under KWin (RTX 3070 Ti, driver 580.178.04, :0), a newly started Natron window shows its panes unpainted (#202020) on screen for ~16–18 s after map; only the menu bar and left toolbar draw. Happens with NATRON_GPU=off too, never under Xvfb. Screenshot `.local/m168/diag/run1-live.png`. User-visible startup paint issue, not the GPU hand-off.

### 2026-10-25T12:00:01Z — change-request
- refs: none
- From M168 - NVIDIA Viewer Hand-off Validation. Small test fixes for M107 - GPU Viewer Hand-off's UAT: (1) "the viewer shows the comp" in `Tests/gui/m107_viewer_handoff.py` checks only non-black, so an unpainted #202020 viewer passes; use `looks_blank`. (2) The UAT docstring and `Tests/gui/run-gui-test.sh`'s header should say host-display runs (GUI_TEST_HOST_DISPLAY) need a CPU reference taken on the same display. (3) Cosmetic: `tools/gpu-spike/desktop-handoff-check.sh` warns "GL renderer is not radeonsi" on NVIDIA.

### 2026-10-25T15:00:00Z — change-request
- refs: none
- From M169 - Pipelined Strip Member Timing (bosley-faux). Two follow-ups: (1) Flake: `GpuResidencyTest.RegionMembersAreTimedOnTheDevice` failed `EXPECT_GT(blurNs, gradeNs)` in whole mode once in 10 NVIDIA runs (Grade 0.260 ms vs Blur 0.209 ms, first region of the process, no transfer overlap). (2) Spike-robust GPU calibration: 2–16× slow member intervals with no transfer overlap appear in every mode on a shared desktop GPU (22–50% utilisation from other programs) and swing `GpuCostModel`'s EMA; consider outlier rejection or a robust estimator. Data: `.local/m169/p1/` on bosley-faux.

### 2026-10-25T17:00:00Z — change-request
- refs: none
- From M169 - Pipelined Strip Member Timing (bosley-faux), NVIDIA RTX 3070 Ti gate: (1) `CurveSnapshotPrecisionTest.CurveMulKeepsTheProductError` (M171 - GPU Correctness Fixes' test) fails on NVIDIA in both schedulers and both push-descriptor variants: 25 BelowTiny pairs (`8e-31 × [0.5,1]`), e.g. `|hi+lo-exact| 5.06e-39 > 3.07e-44`. Residuals sit just above FLT_MIN but the Dekker partial products are subnormal and appear flushed to zero; the test's `representable` guard checks only the final residual. Passes on lavapipe. (2) `RenderSchedulerTest.CachedOutputsOfTwoFramesAtOnce` fails consistently on bosley-faux (leaf nodes render twice, with or without GPU) but passes on CI; undiagnosed. (3) The bosley-faux host env lacks git-lfs (raw fixtures are pointers) and has stale `build/assets/Plugins` (fetch-assets --check-pins fails); a host-setup note, not code. Logs: `.local/m169/p3/out/`.

### 2026-10-27T06:30:00Z — change-request
- refs: none
- From gpu, M239 - Weight-Based GPU Placement bench. New milestone suggested ("Write Path Variables"): on main (52d58e736 and later), the native Write no longer expands `[Project]` in its output path. `NatronRenderer -w Write 1-1 tools/bench/comps/keying_grade.ntpz` fails with `Could not open "[Project]/../../../build/bench/m82-profile/out/.keying_grade.0001.tmp-….exr" (No such file or directory)`, from any working directory, with GPU on or off. All three bench comps (keying_grade, cg_multipass, defocus_retime) are affected, so `tools/bench/comps/run_comps.sh` is broken. The literal `[Project]` reaches the file open. Workaround used for the bench: copies of the comps with absolute Write paths.

### 2026-10-26T16:00:00Z — change-request
- refs: none
- From M185 - Variable Warps UAT (bosley-native-nodes, user). New milestone suggested ("Cache Invalidation Audit"): the user saw STMap keep rendering as if its old Map were still connected after the Map input was disconnected; not reproducible later. Thoroughly audit cache invalidation for holes: input connect/disconnect (including optional inputs such as Map/Mask), node hash and render-hash composition, the ActionsCache, the image and viewer texture caches, GPU residency and region caches, the timeline cached-frames line, expression and link invalidation, and per-frame metadata retention. Related: M178 - Render Context Core's UAT found the timeline line ignoring invalidation and OFX binary stamps changing per AppImage mount. Deliver a written map of every cache and what invalidates it, stress tests (random edit/connect/disconnect sequences compared against a cache-off render), and fixes.

### 2026-10-27T05:18:45+00:00 — change-request
- refs: M207
- Use OCIO to do the compression; can use an srgb display-referred space that compresses to 0-1 to go from most colourspaces to srgb, and it's invertible.

### 2026-10-27T05:22:05+00:00 — change-request
- refs: M187
- Hold on this til my say-so.

### 2026-10-27T05:22:20+00:00 — change-request
- refs: M188
- Hold on this until my say-so.

### 2026-10-27T05:19:47+00:00 — change-request
- refs: M203
- Spike/investigate if we _need_ to end GPU regions for this to be practical.
- Withdrawn unapplied (user, 2026-10-27): superseded by the M246 - Vulkan Inference Provider stub and the 2026-10-27T18:00:00Z M203 change-request.

### 2026-10-26T23:00:00Z — change-request
- refs: M101
- From gpu (user decision, 2026-10-26): cost seeds are void (`PLAN/DECISIONS/2026-10-26-weight-based-gpu-placement.md`). Strike any unfinished M101 - Clean-Sheet Merge Node task or clause that measures or writes a `*.costseed.inc`, and don't add the README cost-seed checklist step. M239 - Weight-Based GPU Placement deletes the seed machinery; if M101 lands first, its already-committed seed file is removed in M239's rebase.
- Archived unapplied (user, 2026-10-28): M101, M123 and M185 are all done, so no unfinished task carries a cost seed.

### 2026-10-27T12:00:00Z — change-request
- refs: M123, M185
- From cat-plan, re-filed from the 2026-10-27T05:00:00Z entry (M122 - Native Colour Utilities and M129 - Clean-Sheet Noise Node are done, so only these two remain). Cost seeds are abolished (`PLAN/DECISIONS/2026-10-26-weight-based-gpu-placement.md`). M239 - Weight-Based GPU Placement deletes `*.costseed.inc`, `Engine/GpuCostSeeds/`, `render-profile-report.py --emit-cost-table` and the measured cost model, and nodes declare `gpuWeight()` instead (Engine/GpuWeight.h). Override it only when cost grows with a knob (`gpuSizeScaledWeight`) or the work always wants the GPU (`GpuWeight::heavy()`). In M123 - Native Sharpen And Glow and M185 - Variable Warps, strike any unfinished task or clause that measures or writes cost seeds, and don't add new `*.costseed.inc` files. Seed files already on a branch are deleted when that branch rebases after M239 merges, or by M239's rebase if your milestone merges first.
- Archived unapplied (user, 2026-10-28): M123 and M185 are done, so no unfinished task carries a cost seed.

### 2026-10-27T18:00:00Z — change-request
- refs: M203.P1.T2, M203.P1.T3, M203.P2.T1
- From cat-plan (user, 2026-10-27). M246 - Vulkan Inference Provider will later register onnx-vulkan-rs, an ONNX Runtime plugin execution provider, through `RegisterExecutionProviderLibrary`. Keep M203 - ONNX Inference Backend open to that without building it: (1) M203.P1.T2: the loader keeps a data-driven provider table (name, how it is detected, how it is appended to session options) rather than hard-coding the Auto order and probe list, so a plugin EP library registered after `OrtEnv` creation can add an entry. (2) M203.P1.T3: `aiDevice`'s choices come from that table, not a fixed enum. Persist the provider name, so an entry added later doesn't shift saved values. (3) M203.P2.T1: the `SessionCache` key has room for an EP-specific part; M246 needs the input shape there, because the Vulkan plugin needs concrete input dimensions. No plugin loading, no Vulkan entry and no new UI in M203.
- Archived unapplied (user, 2026-10-28): M203 is done, so its tasks are no longer editable; M246 - Vulkan Inference Provider owns the work.

### 2026-10-27T07:30:00Z — info
- refs: none
- From gpu: main at 622c03219, after M178 - Render Context Core merged, fails two tests 5 times out of 5 in a local debug build with ctest on RADV (`NATRON_DEV_GPU=1`): `PersistentMessageTest.RenderFailingAfterItsChannelCheckPassedKeepsTheError` (Tests/PersistentMessage_Test.cpp:437) and `ShuffleRenderTest.ExplicitRowVariesPerFrameOnShuffleDisableChain` (Tests/ShuffleRender_Test.cpp:361). Both fail on `hasPersistentMessage()` being unexpectedly true. They passed on a branch based just before M178. Unconfirmed suspect: M178's new `contextCountWarningMessage` source in Node.cpp. Neither test uses a node the gpu PM's branches touch. It hasn't been checked whether PR CI on lavapipe also fails them. Needs an owner: a fix milestone or the M178 author.
- Applied (user, 2026-10-28): filed as M271 - Persistent Message Test Failures.

### 2026-11-02T13:25:54+00:00 — change-request
- refs: M53
- I don't think the plan is correct for this. The idea is painting in the 3d viewport, mari-style, not some kind of 2d to 3d bridge where paint in 2d goes back to 3d.
- applied: 2026-11-03 by bosley-native-nodes, together with the redesign entry below

### 2026-11-03T01:33:08+00:00 — change-request
- refs: M53
- /cat-grill (hazel-raven) redesign of M53 - Projected Texture Painting with the user, answering the 13:25 change-request for M53 (archive that entry with this one). Replace `PLAN/MILESTONES/M53-projected-texture-painting.md` with the content below: new intro and `## Scope`, M53.P3.T1–T2 cancelled, new Phases 53.4–53.6 (13 tasks), new verification gate, ten 2026-11-02 Decisions. Phases 53.1–53.2 stay as built. The board's Deps change and the new stubs are a separate plan-scoped entry. Until the UDIM Live Textures stub exists and is done, M53.P4.T1–T3 can proceed; M53.P5.T3 ships the one-tile Output Tile fallback.

````markdown
# M53 - Projected Texture Painting

Full title: Mari-style texture painting in the Viewer's 3D view

Redesigned in the 2026-11-02 grill (user: "painting in the 3d viewport, mari-style, not some kind of 2d to 3d bridge"). M53 delivers a `TexturePaint` image node: you paint directly on meshes in the Viewer's 3D view with RotoPaint's brushes. Strokes land in a screen-space paint buffer, and navigating (or a Bake key) projects the buffer into the node's UDIM textures with occlusion. The UV bake (`SceneRaster`) and the projection logic (`ProjectTexture`, now internal) from Phases 53.1–53.2 are the bake engine. The common workflow: project plates onto geo with M234 - Camera Projection Nodes, then clean up in 3D. Live textures are M233 - Live Node Textures; the multi-tile URI is the new UDIM Live Textures stub, which M53 depends on. Read `StageCache` below as M19's `SceneQueryPool`.

## Scope

**In:**
- `TexturePaint` image node: Scene input (meshes via Prim Pattern; all matches share one UDIM texture set), output a multi-layer UDIM texture image that feeds M233's `USDMaterial` image inputs.
- Mari paint buffer in the Viewer's 3D view: strokes are stored in normalized view coordinates with the view camera they were painted through; the buffer has its own Buffer Resolution knob, independent of window size.
- Bake on orbit/pan/zoom/tool switch, plus a Bake key; the bake is async and never blocks navigation (unbaked strokes stay drawn until the textures update, progress shown, new strokes queue behind).
- All RotoPaint brush types (Solid, Eraser, Clone, Reveal, Blur, Sharpen, Smear, Dodge, Burn) via the Roto stroke engine.
- Natron's layer/channel system, as in RotoPaint: each stroke targets a layer and channels. The layer→material-purpose mapping travels as stream metadata (M74 - Native Metadata Core); TexturePaint writes it and downstream nodes may read it.
- Strokes are the truth, with a pixel cache. Internal bake engine: **Bake Inputs** freezes the upstream look (bound material channels, including USDProject3D projections) into one set of UDIM files as the paint base; **Bake Output** flattens strokes so far into a second set, a cache that freezes those strokes and a hand-off.
- Tile Resolution knob (1K/2K/4K/8K, default 4K).
- Static/Animated texture mode: in Animated mode strokes have RotoPaint lifetimes, caches are per frame and the output is a texture sequence. Animated cameras are supported.
- Undo per stroke and per bake.
- `ProjectTexture` folds into internals and is no longer a user node.

**Out:**
- UDIM token on live-texture URIs and `USDMaterial`: new stub "UDIM Live Textures" (M53 depends on it).
- Paint layered over an existing material (mix per channel; UsdPreviewSurface/glslfx now, MaterialX later): new stub "USDLayerMaterial".
- Standalone bake node that writes UDIM files, sharing M53's bake engine, plus M234 - Camera Projection Nodes' USDWrite bake for meshes that aren't card-like: new stub "USDBakeTextures".
- Paint-through 2D inputs, Screen or Camera mode per input, including plates through animated cameras: new stub "Paint-Through Inputs".
- Direct texel (raycast splat) painting: new stub "Direct Texel Painting".
- Baking render-delegate renders (e.g. Cycles) onto UVs: new stub "Delegate UV Baking"; the bake engine keeps a pluggable backend for it.
- Deforming geometry: none (geometry is static).
- The 2D-paint `PaintThroughCamera` preset: none (cancelled, wrong shape).

**Edge cases:**
- Matched meshes whose UVs overlap: a node warning naming the clashing prims; use one TexturePaint per object.
- A base texture of a different size than Tile Resolution: resampled, with a warning.
- A stroke started while a bake runs: queued behind it.
- Undoing a Bake Output: those strokes become live again, and the cache is discarded and rebuilt from strokes.
- Animated camera or plate in Animated mode: baked per frame.

**Assumptions:**
- Unconfirmed: bake file paths are knobs with a `<UDIM>` token (and a frame token in Animated mode), defaulting to project-relative paths.
- Unconfirmed: a matched mesh without the UV primvar gives a node error naming the prim (as ProjectTexture does).
- Unconfirmed: the paint tool is active in the 3D view while a TexturePaint node's panel is open, with RotoPaint's toolbars.
- Unconfirmed: pen pressure behaves as in RotoPaint.
- Unconfirmed: Clone/Reveal sample a CPU unlit textured view of the base plus baked textures through the session camera (deterministic, no GL in ctest), not a readback of Storm's lit frame.
- Unconfirmed: until UDIM Live Textures lands, the output shows one tile chosen by an Output Tile knob (default 1001).
- A native node can host a RotoContext and get Roto serialization and toolbars; M53.P5.T1 and M53.P6.T2 check this.

## Phase 53.1: CPU raster substrate

- [x] M53.P1.T1 — `SceneRaster`: camera-space z-buffer and UV-space bake over a composed stage
  - files: `Engine/Nodes/Scene/SceneRaster.h`/`.cpp`, `Tests/SceneRaster_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: pure-CPU triangle rasterizer, no GL. Input: composed `UsdStage` (via `StageCache`), `UsdTimeCode`, prim set. Triangulate `UsdGeomMesh` faces with Hydra's `HdMeshUtil` (ships in the USD lib; handles n-gons and primvar index remapping). Mode A, camera: given a `UsdGeomCamera` path and a resolution, write depth, prim id and world position per pixel with a z-test. Mode B, UV bake: given one prim, its `st` primvar name and a resolution, rasterize triangles in UV space and write world position and world normal per texel, plus a coverage mask. Parallel over scanline chunks (reuse `NativeEffectBase::makeDeepScanlineChunks`' partition shape). Subdivision surfaces rasterize their control cage (documented limitation).
  - verify: unit tests on hand-authored `.usda` — a unit quad facing the camera fills the expected pixel rect with monotonic depth; a UV-mapped quad bakes a full 0–1 coverage mask whose corner texels carry the quad's corner world positions.
  - size: L

- [x] M53.P1.T2 — Primvar interpolation and UDIM tile selection in the UV bake
  - files: `Engine/Nodes/Scene/SceneRaster.cpp`, `Tests/SceneRaster_Test.cpp`
  - approach: handle `faceVarying`, `vertex` and `varying` `st` (indexed or not) through `HdMeshUtil`'s primvar remap; add a UDIM tile parameter so the bake covers tile `1001 + u + 10*v` — UV values are offset by the tile origin before rasterization. Missing `st` sets a node error naming the prim.
  - verify: unit test — the same quad with `faceVarying` indexed `st` bakes identically to the `vertex` case; a quad whose UVs lie in tile 1002 bakes empty at 1001 and full at 1002.
  - size: M

## Phase 53.2: Nodes

- [x] M53.P2.T1 — `ProjectTexture` node: scene + image → UV-space image
  - files: `Engine/Nodes/Scene/ProjectTexture.h`/`.cpp`, `Engine/AppManager.cpp`, `Tests/ProjectTexture_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: inputs: Scene, Image (the thing to project; typically a `USDRender` + paint, or any image). Knobs: camera path, `PrimSelector` (first match is the bake target), `st` primvar name, UDIM tile, output resolution, occlusion on/off with a depth bias, edge dilation in texels. Render (output kind **image**, RoD = resolution): UV-bake the prim with `SceneRaster`; for each covered texel project its world position through the camera into the input image's pixel space and sample bilinearly; texels occluded per the camera z-buffer, off-screen, or back-facing get alpha 0; dilate the result by N texels so bilinear texture filtering doesn't bleed black. The input image is fetched for the camera's full frame at the project format. Result is a normal `Image` and caches normally.
  - verify: unit test — a constant red image projected onto a camera-facing UV quad yields an all-red, alpha-1 texture inside the coverage mask; a second quad in front of half of it leaves that half at alpha 0 with occlusion on and red with it off.
  - size: L

- [ ] ~~M53.P2.T2 — Live-texture registry and `Ar` resolver plugin~~ — cancelled 2026-10-26: moved to M233 - Live Node Textures.
  - files: `Engine/Nodes/Scene/LiveTextureRegistry.h`/`.cpp`, `Engine/Nodes/Scene/LiveTextureResolver.h`/`.cpp` (`ArResolver` + `ArAsset`), `Engine/Nodes/Scene/plugInfo.json` + CMake to install it where `PlugRegistry` finds it, `Tests/LiveTexture_Test.cpp`
  - approach: URI scheme `natron://<nodeScriptName>/<plane>?v=<imageHash>`. The registry maps node script name → weak `NodePtr` plus the time the image was registered for (set by `USDMaterial` at layer-authoring time). The resolver answers `Resolve()` with the URI itself when the node exists and `OpenAsset()` with an in-memory `ArAsset` wrapping the node's rendered RGBA float image for that time. A URI whose node is gone resolves to nothing, so Hydra shows the missing-texture fallback rather than crashing. Registered via `plugInfo.json`; USD's plugin path must include the Natron binary's plugin dir in the installed and AppImage layouts.
  - verify: unit test — register a `Constant` node, `ArGetResolver().OpenAsset()` on its URI returns pixel bytes of the expected size; unregistering makes the resolve fail cleanly. Packaging (M15) still builds with the plugin dir.
  - size: L

- [ ] ~~M53.P2.T3 — `Hio` image plugin for live-texture assets~~ — cancelled 2026-10-26: moved to M233 - Live Node Textures.
  - files: `Engine/Nodes/Scene/LiveTextureImage.h`/`.cpp` (`HioImage` subclass), `Engine/Nodes/Scene/plugInfo.json`, `Tests/LiveTexture_Test.cpp`
  - approach: an `HioImage` implementation for the `natron` scheme that reads the `ArAsset` from T2 as RGBA float with the correct size and orientation (Natron images are bottom-up; Hio expects top-down — flip once). Registered in the same `plugInfo.json`. This is what lets Storm's texture loader consume a node output without touching disk.
  - verify: unit test — `HioImage::OpenForReading()` on a registered `Constant` URI reads back matching dimensions and the constant's colour at the corners.
  - size: M

- [ ] ~~M53.P2.T4 — `USDMaterial` texture inputs bound as live textures~~ — cancelled 2026-10-26: moved to M233 - Live Node Textures.
  - files: `Engine/Nodes/Scene/USDMaterial.cpp`, `Engine/Nodes/Scene/USDWrite.cpp`, `Tests/` (USDMaterial and USDWrite tests)
  - approach: add optional **Image** inputs to `USDMaterial` for diffuseColor, roughness, metallic, normal and emissive alongside the existing file-path knobs (a connected input wins). For a connected input, author a `UsdUVTexture` shader whose `file` is the `natron://` URI with `?v=<input image hash>`, register the node with `LiveTextureRegistry`, and fold the input image hash into the node's layer hash so a changed texture yields a new layer, a new stage and a new texture path Storm reloads. `USDWrite` gains "export live textures": on export, each `natron://` reference is rendered to `<usd basename>_textures/<node>_<plane>.exr` next to the output and the exported layer's path is rewritten to it.
  - verify: unit test — a `Constant` → `USDMaterial` diffuse input composes a `UsdUVTexture` with a `natron://` asset path; `USDWrite` produces the `.exr` and a layer referencing the relative file path that `USDRead` composes cleanly.
  - size: M

- [ ] ~~M53.P2.T5 — The Viewer's 3D view refreshes when a live texture's source changes~~ — cancelled 2026-10-26: moved to M233 - Live Node Textures.
  - files: `Gui/SceneViewport.cpp`, `Engine/Nodes/Scene/USDMaterial.cpp`
  - approach: the viewport already re-composes when the viewed node's stack hash changes (M19.P1.T3); confirm the `?v=<hash>` path change propagates through Storm's texture registry as a reload, and add an explicit `HdChangeTracker` material-dirty mark if a stale texture persists. Keep it simple: whole-texture reload per change is acceptable for v1 (design doc, Risks).
  - verify: manual — paint a stroke upstream of a live-textured material and see it appear on the model in the Viewer's 3D view without touching the viewport.
  - size: S

## Phase 53.3: Paint workflow

- [ ] ~~M53.P3.T1 — `PaintThroughCamera` preset group~~ — cancelled 2026-11-02: 2D-to-3D bridge, replaced by painting in the 3D view (Phases 53.4–53.6).
  - files: a shipped PyPlug/preset under the existing built-in presets location, `Gui/` only if the preset loader needs a menu entry, brief usage notes in `Engine/Nodes/Scene/README.md` (create if absent)
  - approach: a group node wiring `USDRender`(camera) → `RotoPaint` → `ProjectTexture`(same camera, same prim) → 2D `Merge` over an optional existing-texture input → output image, with the camera path and prim selector promoted to the group. Its output feeds `USDMaterial`'s diffuse input. Multi-angle painting is several of these merged in 2D; say so in the notes.
  - verify: manual on real hardware — paint a stroke in the 2D viewer on the rendered view; the stroke shows on the model in the Viewer's 3D view from a different angle, correctly occluded where another prim was in front.
  - size: M

- [ ] ~~M53.P3.T2 — Paint pipeline integration test in CI~~ — cancelled 2026-11-02: superseded by the TexturePaint gtests and M53.P6.T3.
  - files: `Tests/ProjectTexture_Test.cpp` (extend), reference `.usda` with a UV-mapped quad and an occluder
  - approach: headless graph — `USDRead` + `USDCamera` + `Constant` → `ProjectTexture` → assert coverage and occlusion; `ProjectTexture` → `USDMaterial`(live) → `USDWrite`(export textures) → assert the exported `.exr` matches the `ProjectTexture` output. No GL involved (`SceneRaster` is CPU).
  - verify: test green in `build-and-test`.
  - size: M

## Phase 53.4: Paint substrate

Before M53.P5.T4, merge the current tips of M233 - Live Node Textures, M52 - USD Layer-Stack Completion and M234 - Camera Projection Nodes into this branch: `PrimSelector`, `LiveTextureStore` and `USDProject3D` are not on main.

- [ ] M53.P4.T1 — `SceneRaster`: render through an arbitrary view camera and output UV per pixel
  - files: `Engine/Nodes/Scene/SceneRaster.h`/`.cpp`, `Tests/Scene/SceneRaster_Test.cpp`
  - approach: `CameraArgs` only accepts `cameraPath` (SceneRaster.h:53). Add an optional explicit camera (camera-to-world as a Gf row-major matrix, view height, aspect, orthographic flag, clip range). It mirrors main's `SceneViewportRenderer::CameraPose` but lives in Engine, since Engine must not include Gui. Add an optional `st` + UDIM-tile buffer to `CameraBuffers` for the CPU unlit textured view.
  - verify: gtest — a camera given as a matrix gives the same depth/primIndex as the same `UsdGeomCamera` given by path; the UV buffer at a quad's corners matches its authored `st`.
  - size: M

- [ ] M53.P4.T2 — Fold ProjectTexture into an internal `TextureProjection` helper and unregister the node
  - files: `Engine/Nodes/Scene/TextureProjection.h`/`.cpp` (new), delete `Engine/Nodes/Scene/ProjectTexture.{h,cpp,reg.inc}`, `Tests/Scene/ProjectTexture_Test.cpp` → `Tests/Scene/TextureProjection_Test.cpp`
  - approach: move the private `ProjectTexture::renderTexture` logic into a free function. It takes a float buffer + the M53.P4.T1 camera + one mesh + `st` name + UDIM tile + resolution, and returns RGBA + coverage, keeping occlusion, depth bias, back faces and edge dilation. Deleting the `.reg.inc` unregisters it (Engine/CMakeLists.txt globs `Nodes/*.reg.inc`).
  - verify: the existing red-quad and half-occluder cases, ported to the helper, give identical results; `ProjectTexture` is missing from the plug-in list.
  - size: L

- [ ] M53.P4.T3 — Let the Roto stroke tree run on a node other than RotoPaint, with a host-supplied source
  - files: `Engine/RotoDrawableItem.cpp`, `Engine/RotoContext.h`/`.cpp`, `Engine/EffectInstance.h`/`.cpp`, `Tests/RotoLayer_Test.cpp`
  - approach: `refreshNodesConnections` hard-codes the host's input 0 as the bottom of the tree (RotoDrawableItem.cpp, `getContext()->getNode()->getInput(0)`). Add `virtual NodePtr EffectInstance::getPaintTreeSource()`, defaulting to input 0. Host nodes opt in through `getCurveContextKind()` returning `eCurveContextKindPaint` (EffectInstance.cpp checks the plug-in ID only), and `RotoContext`'s `isDefaultPaintNode` must accept them too.
  - verify: the Roto gtests pass unchanged; a new gtest has a test effect whose source is a `Constant`, and its Solid stroke merges over that constant, not over input 0.
  - size: M

## Phase 53.5: TexturePaint node

- [ ] M53.P5.T1 — `TexturePaint` node: knobs, a hosted RotoContext, paint sessions, save/load
  - files: `Engine/Nodes/Scene/TexturePaint.h`/`.cpp`/`.reg.inc`, `Engine/Nodes/Scene/docs/TexturePaint.md`, `Tests/Scene/TexturePaint_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: Scene input; `PrimSelector` Prim Pattern (all matched meshes share one UDIM set); UV Primvar; Tile Resolution 1K/2K/4K/8K (default 4K); Buffer Resolution; Static/Animated mode; Bake Inputs / Bake Output paths with a `<UDIM>` token. A *session* is the set of strokes painted through one view camera: a `RotoLayer` carrying the M53.P4.T1 camera plus a frozen flag, all serialized. Knob labels match script names. Check that hosting a RotoContext gets Roto serialization.
  - verify: gtest — create the node, add a session with two strokes, save the project and load it; strokes, camera matrices, frozen flags and knob values all round-trip.
  - size: L

- [ ] M53.P5.T2 — Render a session's strokes into the paint buffer, all nine stroke types
  - files: `Engine/Nodes/Scene/TexturePaint.cpp`, `Engine/Nodes/Scene/TexturePaintView.h`/`.cpp` (new), `Tests/Scene/TexturePaint_Test.cpp`
  - approach: `TexturePaintView` is an internal image source: the CPU unlit textured view through the session camera at Buffer Resolution, M53.P4.T1's UV buffer sampled from the current base plus the baked textures. It is returned from `getPaintTreeSource()` (M53.P4.T3), so Clone/Reveal/Blur/Sharpen/Smear/Dodge/Burn sample the 3D view. Strokes are stored in normalized view coordinates and rasterized at Buffer Resolution; each targets a layer and channels as RotoPaint's do.
  - verify: gtest — a Solid stroke fills the expected buffer pixels; Eraser removes them; Clone copies view pixels by the offset; a stroke on `rgba` leaves another layer untouched; the buffer size does not change with the viewer size.
  - size: L

- [ ] M53.P5.T3 — Bake sessions into UDIM tiles; multi-layer output with layer→material-purpose metadata; overlapping-UV warning
  - files: `Engine/Nodes/Scene/TexturePaint.cpp`, `Engine/Nodes/Scene/TexturePaintCache.h`/`.cpp` (new), `Tests/Scene/TexturePaint_Test.cpp`
  - approach: for each matched mesh and covered tile, `TextureProjection` (M53.P4.T2) projects each session buffer into a per-tile pixel cache, base under strokes. Lazy, per tile, half-float on disk (an 8K float RGBA tile is about 1 GB per layer). Until UDIM Live Textures lands, the output image is one tile chosen by an Output Tile knob (default 1001), as multiple planes via `getComponentsNeededAndProduced`. Override `deriveOutputMetadata` to write keys such as `natron/texturePaint/purpose/rgba = diffuseColor`. Meshes whose UVs overlap get a node warning naming both prims.
  - verify: gtest — stroke → buffer → tile 1001 shows paint only on the visible half (occluder case) and none on back faces; the metadata keys are present downstream of a `ViewMetadata`; two overlapping quads produce the warning text.
  - size: L

- [ ] M53.P5.T4 — Bake Inputs: freeze the bound material's look into UDIM base files
  - files: `Engine/Nodes/Scene/MaterialBake.h`/`.cpp` (new), `Engine/Nodes/Scene/TexturePaint.cpp`, `Tests/Scene/TexturePaint_Test.cpp`
  - approach: evaluate on the CPU at each texel from `SceneRaster::bakeUV`: UsdPreviewSurface constants, `UsdUVTexture` files (OiioReadSupport), `natron://` (M233 `LiveTextureStore`), and USDProject3D's projection, which reimplements M234's `natronProject3D.glslfx` with `TextureProjection`. Keep the evaluator behind an interface so USDBakeTextures, MaterialX and delegate backends can plug in later. Write one half-float EXR per tile per purpose (OiioWriteSupport); a base of a different size is resampled to Tile Resolution with a warning.
  - verify: gtest — a material with constant red diffuse bakes red into `<UDIM>`=1001; a 1K file texture at 2K resamples and warns; a USDProject3D card bakes its plate; a deleted base file reloads as missing with an error.
  - size: L

- [ ] M53.P5.T5 — Bake Output, freezing, and undo per stroke and per bake
  - files: `Engine/Nodes/Scene/TexturePaint.cpp`, `Engine/Nodes/Scene/TexturePaintUndo.h`/`.cpp` (new), `Engine/RotoUndoCommand.h` (reuse), `Tests/Scene/TexturePaint_Test.cpp`
  - approach: Bake Output writes base plus all sessions so far to the output files and marks those sessions frozen; frozen strokes are not re-rendered and come from the files. A stroke is undone through RotoPaint's own undo commands; a bake through a new command that unfreezes the sessions, discards the cache and rebuilds it from strokes. Strokes stay the truth.
  - verify: gtest — after Bake Output the files match the output; a new stroke leaves frozen sessions untouched; undoing the bake brings them back live with pixels identical to the pre-bake output; undoing a stroke restores the previous tile.
  - size: L

- [ ] M53.P5.T6 — Async bake scheduler with queued strokes and progress
  - files: `Engine/Nodes/Scene/TexturePaintBaker.h`/`.cpp` (new), `Engine/Nodes/Scene/TexturePaint.cpp`, `Tests/Scene/TexturePaint_Test.cpp`
  - approach: subclass `GenericSchedulerThread`, as `TrackScheduler` does (TrackerContext.h). Bake requests queue, and new strokes queue behind a bake in progress; a rate-limited progress/finished signal bumps the node hash. Never take the viewer lock. Abort when the node is deleted.
  - verify: gtest — three queued session bakes finish in order; enqueue never blocks the main thread more than 50 ms; deleting the node mid-bake exits cleanly.
  - size: M

- [ ] M53.P5.T7 — Animated mode: stroke lifetimes, per-frame caches, texture sequences
  - files: `Engine/Nodes/Scene/TexturePaint.cpp`, `Engine/Nodes/Scene/TexturePaintCache.cpp`, `Tests/Scene/TexturePaint_Test.cpp`
  - approach: use the RotoDrawableItem lifetime knobs; key the cache by frame; bake file paths take a frame token next to `<UDIM>`; the output reports itself as frame-varying, and an animated session camera bakes per frame. Geometry stays static.
  - verify: gtest — a stroke with lifetime 5–7 shows at frames 5–7 only; Bake Output writes one file per frame; Static mode ignores lifetimes.
  - size: M

## Phase 53.6: Viewer 3D paint

- [ ] M53.P6.T1 — 3D-view paint hook: pen events to TexturePaint; navigation and the Bake key trigger bakes
  - files: `Gui/SceneViewport.h`/`.cpp`, `Gui/ViewerTab.cpp`, `Engine/Nodes/Scene/TexturePaintInteract.h`/`.cpp` (new)
  - approach: add `setPaintNodeProvider`, modelled on `setTransformNodeProvider` (ViewerTab.cpp): a TexturePaint node with its panel open. `mousePressEvent`/`mouseMoveEvent` send normalized view coordinates plus the `CameraPose` to the interact, which drives `RotoPaintInteract`'s stroke building, with pen pressure. Orbit/pan/zoom/tool switch closes the session and queues a bake; a Bake key in `keyPressEvent` does the same.
  - verify: gtest — a test that drives the interact directly with synthetic poses gets one session per pose, with a camera change ending the session.
  - size: L

- [ ] M53.P6.T2 — Draw the unbaked buffer, brush cursor, progress and paint toolbar in the 3D view
  - files: `Gui/SceneViewport.cpp`, `Gui/ViewerTab.cpp`, `Gui/ViewerTab20.cpp`
  - approach: in `paintGL`, composite the live buffer as a screen-aligned textured quad until its bake finishes, then draw a brush ring and a progress line. Show the RotoPaint tool and brush toolbars when the 3D view is active; the layout fits 1920x1080.
  - verify: under Xvfb at 1920x1080, with a TexturePaint panel open and an injected unbaked session, a screenshot shows the buffer quad, brush ring and paint toolbar; after the bake finishes the quad is gone.
  - size: M

- [ ] M53.P6.T3 — Xvfb GUI script: paint in 3D, orbit, check the texture
  - files: `Tests/gui/m53_texture_paint.py`, a fixture `.usda` under `Tests/Scene/`
  - approach: run through `build.sh --gui`. Paint a Solid stroke on a UV quad, orbit, and wait for the `natronTexturePaintBaked` property. Check tile 1001's pixels and a screenshot from the new angle; undo a Bake Output and check the strokes are live again.
  - verify: the script passes remotely; screenshots shared for sign-off.
  - size: M

**Verification gate:** all M53 gtests (stroke → buffer → UDIM bake, occlusion, Bake Inputs/Output files and cache invalidation, Animated mode, save/load) and `Tests/gui/m53_texture_paint.py` pass remotely with screenshots shared before sign-off, alongside the pre-existing ctest suite; an AppImage UAT on real hardware cleans up a USDProject3D projection by painting in 3D.

## Decisions

- 2026-10-28: Phases 1–2 implemented (build pending). SceneRaster stores the nearest mesh's index into a returned list of mesh paths (exact, no hashed primId); depth is view-axis distance (+inf empty); bake normal = flat face normal; empty prim list = all meshes; invisible/guide meshes skipped; point instancers not drawn; "prim set" = meshes at or under the given paths. ProjectTexture maps onto the Image input's own format/PAR; adds Fit Mode (matches USDRender framing); bake target = first selected mesh; Depth Bias is a fraction of texel distance (0.01); Edge Dilation (4 texels) grows only outside the UV layout. M234's USDWrite bake to be wired to SceneRaster::bakeUV when the branches meet. Open (user): Camera input instead of a camera menu, like USDProject3D? Add Project On (front/back/both) and occlusion modes (self/world)?
- 2026-10-25 — **Long-lived USD scene (bosley-native-nodes, from the review in `PLAN/DESIGN/2026-10-25-usd-long-lived-scene-review.md`):** Drop "the viewport re-composes on stack hash": the viewer keeps one long-lived stage, and a `?v=` texture path change is a plain property/asset-path invalidation. Check that the `natron://` resolver never renders synchronously from inside Hydra on the GUI thread (deadlock risk).
- 2026-10-26 — **Live textures split out (user, M19/M20 UAT grill):** M53.P2.T2–T5 move to M233 - Live Node Textures, which ships first in the 3D MVP; `ProjectTexture` and the paint preset bind their output through M233's `USDMaterial` image inputs. Live camera projection is M234 - Camera Projection Nodes; this milestone's bake remains the occlusion-aware and export path.
- 2026-11-02 — Audit: P1.T1–T2 at 27eebf91f and P2.T1 at 030f17ce0 are committed and pushed; P3 is not started. The branch merged M233 before M233 was rewritten (it holds 4ad6edf36… where M233 now has 206267031…) and M52 before its last GUI-check commit, so it needs a re-merge of the current M233 and M52 tips. Worktree clean, no PR, 23 behind origin/main. The 2026-10-28 open questions to the user are unanswered (audit).
- 2026-11-02 — **Redesign: paint in the 3D view, Mari-style (user, /cat-grill; answers the 13:25 inbox change-request):** the 2D-paint-then-project shape (PaintThroughCamera preset, M53.P3.T1–T2) was wrong. M53 is a `TexturePaint` node painting directly in the Viewer's 3D view. Phases 53.1–53.2 stay as its bake engine.
- 2026-11-02 — Paint model: Mari paint buffer first; direct texel splat becomes its own later milestone (user: "both, buffer first").
- 2026-11-02 — Persistence: strokes are the truth plus a pixel cache (user). Bake trigger: auto on navigate/tool switch plus a Bake key (user). Brushes: all RotoPaint stroke types (user).
- 2026-11-02 — Layers: Natron's layer/channel system, as in RotoPaint (user). The layer→material-purpose mapping lives in stream metadata: a node that sets it writes it, and downstream nodes may read it (user; M74's native metadata carries arbitrary keys).
- 2026-11-02 — UDIM: extend live textures with a `<UDIM>` token in a new UDIM Live Textures milestone, which M53 depends on (user). Base and layering: paint overlays the existing material via a new USDLayerMaterial node, with Bake Down to UV textures as well (user: "both"). The common case is projecting plates with M234 and cleaning up in 3D; plan for MaterialX later (user).
- 2026-11-02 — Baking is internal to TexturePaint: Bake Inputs → one file set (frozen base), Bake Output → another (frozen-stroke cache that keeps painting fast, and a hand-off). This is a deliberate exception to one-node-one-job, because it is key to fluid painting (user). A standalone USDBakeTextures node, whose main job is writing files, shares the engine, which keeps a pluggable backend for future render-delegate UV bakes (user).
- 2026-11-02 — Paint-through 2D inputs, Screen or Camera mode per input, are a separate stub (user). One texture set per node; overlapping UVs warn (user). ProjectTexture folds into internals and is unregistered (user).
- 2026-11-02 — Split: M53 is TexturePaint core; new E9 stubs are UDIM Live Textures, USDLayerMaterial, USDBakeTextures (+ M234's non-card USDWrite bake), Paint-Through Inputs, Direct Texel Painting and Delegate UV Baking. UDIM Live Textures comes first, layering after (user).
- 2026-11-02 — Undo per stroke and per bake (user). Geometry is static. Textures can animate behind a Static/Animated switch with Roto-style lifetimes, in M53, and animated cameras are supported (user: "this is comp, animated image sequences are kind of the whole game"). Tile Resolution knob, default 4K; the buffer has its own resolution, independent of the screen (user). The bake is async and never blocks (user). Gate: ctest + Xvfb GUI script with screenshots + AppImage UAT (user).
- 2026-11-02 — The 2026-10-28 open items (Camera input vs menu, Project On, occlusion modes) are moot: TexturePaint paints through the view camera, and camera projection belongs to the Paint-Through Inputs stub.
````
- applied: 2026-11-03 by bosley-native-nodes (milestone file replaced; plan-scoped stubs/Deps entry left pending for /cat-plan)

### 2026-11-02T02:05:34-05:00 — change-request
- refs: M260
- New bug, found by the gpu PM's RADV gate for M240 - Float Trap And Denormal Audit: `CacheStressGpuTest.DeviceSwitchRetriesRejectedShader` fails 3/3 at `Tests/Gpu/CacheStressGpu_Test.cpp:800` on any host with two or more Vulkan devices (RADV R9700 + lavapipe). The test expects `gpu::glslCompileCountForTesting()` to rise by 1 when the broken shader is retried on the second device, but `compileGlsl` (`Engine/Gpu/GpuShaderCompiler.cpp:122-177`) memoises results, failures included, in a process-global map keyed by stage/entry/source with no device, so the retry is a cache hit and the counter stays flat. Per-device rejection is still recorded (`Engine/Nodes/Image/StagePlan.cpp:1667`). Test assumption, not production behaviour; PR CI's lavapipe-only runner skips the switch half (lines 792-796). Likely fix: assert on `gate.isRejected(second, shader)` and the device-B `pipelines().stats_.compiles` (`GpuPipelineCache.cpp:332`) instead of the global glslang counter. Please file as a small milestone (or fold into an open cache/CI-flake milestone).

### 2026-11-03T01:33:08+00:00 — change-request
- refs: none
- Plan-scoped, from the /cat-grill redesign of M53 - Projected Texture Painting (2026-11-02, user), for /cat-plan or a human. (1) Add six E9 stubs, each Blocked on M53 - Projected Texture Painting's TexturePaint core unless noted: **UDIM Live Textures** (a `<UDIM>` token in M233 - Live Node Textures' `natron://` URIs, `USDMaterial` image inputs and USDWrite export, so every tile shows live; not blocked on M53, and M53 depends on it); **USDLayerMaterial** (a scene node that wraps chosen channels of the bound material as mix(original, paint layer, alpha), reading the layer→purpose stream metadata by default; UsdPreviewSurface and USDProject3D glslfx now, MaterialX backend slot later); **USDBakeTextures** (a standalone Write-like node whose main job is baking a scene's bound look per channel into UDIM files, sharing M53's MaterialBake engine; also finishes M234 - Camera Projection Nodes' USDWrite bake for meshes that aren't card-like); **Paint-Through Inputs** (TexturePaint's extra 2D inputs, each Screen-aligned and movable in the 3D view or projected through a scene camera, animated cameras included; the Reveal/Paint Through brush reveals them); **Direct Texel Painting** (raycast splat painting into UV space, after the buffer model); **Delegate UV Baking** (bake render-delegate renders such as Cycles onto UVs through the bake engine's pluggable backend). (2) Set M53's Deps to `M52, M233, <UDIM Live Textures id>`. (3) Consider whether M54 - SOPs-Style Geometry still needs M53.

### 2026-11-01T12:00:00Z — change-request
- refs: M255
- Narrow M255 - Delegate Output Spikes' deep spike (Phase 255.2) per the new project decision `PLAN/DECISIONS/2026-11-01-natron-utility-renderer.md` (user, 2026-11-01): the deep transport is no longer an open fork. M286 - Utility Renderer Deep Output defines it — a delegate's `HdRenderBuffer::GetResource()` returns a host-defined `HydraDeepBuffer` handle (per-pixel counts, offsets, named float channels) that USDRender converts into `DeepImage`. M255.P2.T1 and M255.P2.T2 should only establish whether Cycles and MoonRay can fill that buffer in-process (and the patch each needs), and M255.P2.T3 should drop "recommended transport" from its comparison. Record this in M255's `## Decisions`. The AOV spike (Phase 255.1) is unchanged, though M256 - Delegate AOV Selection now also has Natron Utility as its first full client (M285 - Utility Renderer AOVs), whose AOVs carry per-AOV metadata (Cryptomatte manifests) — worth checking in each candidate mechanism.
- applied: 2026-11-03 by bosley-native-nodes

### 2026-11-03T18:00:00Z — bug
- refs: (new stub)
- Expression evaluation leaks into the Python globals: `Knob::setExpression` runs a setup script with `frame=0` and `view=0` (Engine/Knob.cpp:3240) in the same globals as user/Script Editor code, so any user script variable or helper named `frame` or `view` is silently overwritten when an expression is set. Found by M118's GUI check (helper `frame()` became the int 0). Expressions should evaluate in their own namespace. 21 GUI scripts define such helpers. Proposed stub: "Expression Globals Isolation".

### 2026-11-04T12:00:00Z — change-request
- refs: M231, M232
- Scene graph redesign (user, 2026-11-04; `PLAN/DESIGN/2026-11-04-scene-graph-design.md`, decision `DECISIONS/2026-11-04-scene-graph-draw-model.md`). Folding is removed from both milestones; they merge as a plain panel and selection tools, and M327 - Heavy Scene Spike onward build the new model on top. This answers the 2026-11-02 hold on M231 - Scene Graph Panel, so set its `Status` back to `doing` when you resume it. Merge M231 - Scene Graph Panel first, then M232 - Scene Selection To Nodes. Both need the user's UAT before merging: the "approved" and "Merged without UAT" text on PRs #165 and #166 is stale, so correct the PR bodies. Update the UAT steps (drop steps 9-13 and 15 from M231's) and rebuild the AppImages.

  **M231-scene-graph-panel.md**

  In `## Scope`: delete the In bullet starting "Deferred loading." and the Out bullet "Saving fold state in the project". Change the Out bullet "Layer-stack/composition inspector panes — none." to "Inspector tabs beyond attributes — M333 - Prim Inspector." Add Out bullets: "Deferred loading, draw states and boxes — M328 - Deferred Viewer Stage, M329 - Viewer Draw States." and "Graph-authored expansion — M330 - Graph Draw Policy." Delete the Edge cases "Folding a prim that is not a model kind" and "A selection in the viewer inside a folded branch", and the whole `**Assumptions:**` list.

  Append:

  ## Phase 231.5: Strip folding

  - [ ] M231.P5.T1 — Remove graph-side folding
    - files: `Engine/Nodes/Scene/USDRead.{h,cpp}`, `Engine/Nodes/Scene/docs/USDRead.md`, `Engine/Nodes/Scene/USDExpandHierarchy.*` and its docs (delete), `Engine/Nodes/Scene/USDWrite.cpp`, `Tests/Scene/USDRead_Test.cpp`, `Tests/Scene/USDWrite_Test.cpp`, `Tests/Scene/USDExpandHierarchy_Test.cpp` (delete)
    - approach: remove Open Mode, Open Levels and the `natron:viewerFold` and `natron:viewerOpenLevels` custom data, including USDWrite's strip. Delete USDExpandHierarchy and its registration. M330 - Graph Draw Policy rewrites it later and takes what it needs from history.
    - verify: grep finds no `viewerFold`, `viewerOpenLevels` or `USDExpandHierarchy` in the tree; USDRead and USDWrite gtests pass; a USDWrite export carries no Natron custom data.
    - size: M

  - [ ] M231.P5.T2 — Remove viewer folding
    - files: `Engine/Nodes/Scene/SceneStage.{h,cpp}`, `Gui/SceneViewport.{h,cpp}`, `Gui/SceneGraphPanel.cpp`, `Engine/Settings.{h,cpp}`, `Tests/Scene/SceneFold_Test.cpp` (delete), `Tests/gui/scene_graph_fold.py` (delete)
    - approach: remove `SceneStage`'s fold API, listener, session-layer draw-mode authoring and fold load rules, `computeViewerFolds`, the viewport's fold state, the panel's row mirroring and fold delegate, and the prim budget preference. Twirling becomes plain tree state that never reaches the stage. The viewer draws everything, exactly as main does.
    - verify: `SceneGraphModel` gtests and `scene_graph_panel.py`, `scene_graph_follow.py`, `scene_graph_drag.py` pass; a GUI check that twirling a row produces no stage notice.
    - size: L

  Replace the current `**Verification gate:**` line with: `**Verification gate:** release gate green; panel GUI scripts pass under Xvfb; the plain panel (tree, filter, selection sync, attribute view, drag, follow and pin) is accepted from the replacement AppImage.`

  Add to `## Decisions`: `- 2026-11-04 — All folding is removed from this milestone: it loaded every payload first, edited the scene on each twirl and stored display state in USD layers. Replaced by the design in PLAN/DESIGN/2026-11-04-scene-graph-design.md (user). Earlier fold tasks stay checked as history; Phase 231.5 removes their code.`

  **M232-scene-selection-to-nodes.md**

  Append:

  ## Phase 232.5: On the plain panel

  - [ ] M232.P5.T1 — Rebase onto the stripped panel
    - files: `Gui/SceneGraphPanel.cpp`, `Gui/ScenePrimPickerPopup.cpp`, `Gui/SceneNodeStageSource.cpp`, `Gui/SceneViewport.cpp`
    - approach: bring in the stripped M231 - Scene Graph Panel branch and current main, and remove any remaining fold calls and references to `USDExpandHierarchy`. The picker's fully loaded stage stays for now; M334 - Knob Prim Tools changes it.
    - verify: `scene_prim_picker.py`, `scene_set_on_node.py` and `scene_create_from_selection.py` pass; grep finds no fold API use.
    - size: M

  - [ ] M232.P5.T2 — One consistent prim for path knobs, and flag USDAssignMaterial
    - files: `Gui/SceneSelectionActions.cpp`, `Gui/KnobGuiString.cpp`, `Engine/Nodes/Scene/USDAssignMaterial.cpp`, `Tests/gui/scene_set_on_node.py`, `Tests/gui/scene_graph_drag.py`
    - approach: a path knob takes the first prim of a multi-selection in every route (today drag takes the first and Set Selection takes the last, `SceneSelectionActions.cpp:203-243`), by sharing one write helper. Give USDAssignMaterial's Prim Pattern knob the prim-pattern hint.
    - verify: GUI scripts — drag and Set Selection write the same prim to a path knob; dragging onto USDAssignMaterial's pattern sets it and Undo restores it.
    - size: M

  Replace the current `**Verification gate:**` line with: `**Verification gate:** all selection and Tab-menu tests pass; patterns, wrapping, and typed filtering are accepted in a replacement AppImage built on the plain panel (this milestone has never been UAT-tested).`

### 2026-11-05T12:50:00-05:00 — change-request
- refs: M249, M250, M251, M252
- **Lobby UAT report: `.local/Collected_World_Lobby/World_Lobby.usd` crashes Cycles and renders wrong in both delegates.** Please add tasks to these milestones, as they fit, for findings 1 to 5. The user wants these fixed. Sibling entry below covers the island scene and shares finding 1.

  **Tested:** `Natron-render-delegates-m249-m254.AppImage` (stack tip #188, M253 - Delegate Render Settings) in natron-dev under Xvfb and llvmpipe, through USDRead, USDRenderSettings, USDRender and Write, camera `/World/Cameras/CamLobbyWide`, under gdb. The bundle is stripped, so frames inside hdCycles have no names. The progressive viewer with Cycles or MoonRay was not exercised; it uses the same delegates.

  **Not the cause:** composition (2,786 prims, opens in under a second) and Storm (draws in 10 s at 4.4 GB; its only complaints are the 16-light truncation and the dome light with no texture).

  **1. hdCycles segfaults on any material with no universal surface output (crash, M249 - Bundle Cycles Delegate).**
  - Four Lobby materials have only `outputs:mdl:surface`: `Looks/Stucco`, `Looks/Steel_Carbon`, `Looks/Adobe_Octagon_Dots`, `Looks/Marble_Tile_12`. Log: `Could not get a material network for /World/assembly_BaseBuildingL0/Looks/Stucco`, then SIGSEGV under `Hd_PrimTypeIndex<HdSprim>::SyncPrims`.
  - Likely cause, from reading v5.2.0 source, not symbols: `HdCyclesMaterial::Sync` (`src/hydra/material.cpp:258`) logs the error but still calls `_shader->tag_update()`, which dereferences `graph->output()` (`src/scene/shader.cpp:357`) on a shader that never got a graph.
  - Repro in 30 lines: a sphere bound to a Material whose only output is `outputs:mdl:surface.connect` to a Shader with `info:implementationSource = "sourceAsset"` and `info:mdl:sourceAsset = @OmniPBR.mdl@`. Same crash offsets. MoonRay renders the same file. With the four materials deactivated, the Lobby renders through Cycles in 16 s.
  - Fix in the fork (`charlesangus/cycles`, `natron/deep-5.2`): give such a shader a default graph so the mesh renders with a fallback, keep the message, and bump `NATRON_CYCLES_COMMIT`. Add the small scene as a ctest fixture. It also ought to reach the node as a warning naming the material (M251 - Cycles Rendering).

  **2. Cycles' UsdPreviewSurface translation is wrong for normal maps and emission (wrong image, M251 - Cycles Rendering).**
  - `UsdUVTexture` `scale` and `bias` have no mapping (358 warnings each), so a normal map's 0..1 values are never remapped to -1..1, and `UsdPreviewSurface.normal` goes straight to the principled normal. Evidence: with the 92 `normal` connections cut and nothing else changed, the black vase, reception desk and wall sculpture light correctly (`out/lobby2-Cycles/x.02.png` against `out/lobby3-Cycles/x0.02.png`). Speckle on the walls drops but does not go away at 32 samples; not separated from plain noise.
  - `emissiveColor` warns `Could not find parameter` on all 151 surfaces: the mapping names `emission`, which the node does not have as a socket, so emission looks lost.
  - `opacityThreshold`, `useSpecularWorkflow`, `specularColor`, `occlusion`, `displacement`, `clearcoat` and `fallback` are also dropped. Together this is about 2,000 warnings per render, which is most of the "bunch of errors".
  - Fix in the fork: apply scale and bias, route `normal` through a normal-map node, fix the emission socket, then decide which of the rest to implement and silence the others.

  **3. MoonRay rejects every texture that is not mip-tiled (wrong image, M252 - MoonRay Rendering).**
  - All 1,256 Lobby images are plain jpg or png. 331 unique files fail with `Invalid image file ...: image was untiled`, then `FATAL: failed to open texture file` and `unknown oiio sample failure`. The interior renders black. The window view blows out from the dome light. 60,659 pixels are NaN.
  - Repro: one textured quad averages 0.012 with the `.jpg` and 0.12 with the same image through `maketx`. `libtexturing_sampler.so` carries `accept_untiled`, `autotile` and `automip` strings; the exact setting was not read from source.
  - Fix: allow untiled reads through a `build-moonray.sh` patch, or convert to a cache on demand. Plain jpg and png are normal USD assets, so asking users to run `maketx` is not a fix.
  - The node warning `MoonRay could not render these prims as authored` names 115 meshes when the fault is their textures. It should name the texture files.
  - **Open:** with every image mip-tiled the texture errors reach zero, but a 4-sample 1080p frame did not finish in 560 s, against 41 s when the textures failed. The cause was not separated (slow, hung, or a side effect of my test copy, which stored mip-tiled TIFFs under `.jpg` and `.png` names). Expect another step here.

  **4. MoonRay aborts the whole process on a frame range of this scene (crash, M250 - Bundle MoonRay Delegate, not root-caused).**
  - USDRender frames 1 to 6 wrote only frames 1 and 3, then `terminate called without an active exception` under `arras4::client::Client::createLocal`, from `hdMoonray::ArrasRenderer::connect`, from `endUpdate`. A single frame works. Eight frames of the small `scene-cycles.usda` fixture work.
  - That message usually means a joinable `std::thread` was destroyed or assigned over. `LocalSession::start` and its members are the place to look. Parallel frame renders are one suspect, since 1 and 3 were written without 2. Needs a symbol build. The delegate runs in Natron's process, so this loses the user's session.

  **5. hdMoonray posts Coding Errors per textured material (M252 - MoonRay Rendering).** Two `Attempted to get value of type 'TfToken' from empty VtValue` and one `MarkAllRprimsDirty ... requires emulation` for each. Also seen on a one-material scene. Not traced. If the dirty call really does nothing without emulation, material edits may not re-sync geometry.

  **6. For the user to decide, not a bug: camera exposure.** All cameras checked author `exposure = -10`. No renderer path in Natron reads it, and the Cycles frame averages about 8,000 (8,000 / 1024 is about 8). Worth raising at UAT whether USDRender and the viewer should apply it, since this will read as "everything is blown out".

  Logs, layers and scripts are in `.local/usd-triage/` on the host with pm-id `gpu` (`README` not written; `render_scene.py`, `run_in_container.sh`, `mini/`, `out/`).

### 2026-11-05T12:50:30-05:00 — change-request
- refs: M249, M254
- **Island UAT report: viewing `.local/island/usd/island.usda` in a USDRead kills Natron.** Please add tasks for items 1 and 2. M249 - Bundle Cycles Delegate owns the image and M254 - Progressive Viewer Render touches the viewport; move them elsewhere if they fit better, since the bug itself predates both. Same setup as the Lobby entry above.

  **Crash:** `terminate called after throwing an instance of 'std::bad_alloc'` about 30 s after connecting the viewer. Reproduced three times, once with no memory cap.

  **Root cause: a 32-bit overflow in OpenUSD 26.08, not running out of memory.**
  - `HdStPtexMipmapTextureLoader::generateBuffers` (`pxr/imaging/hdSt/ptexMipmapTextureLoader.cpp:1051-1053`) does `int pageStride = ...; new unsigned char[pageStride * numPages]`. A Ptex that packs past 2 GiB goes negative.
  - An `operator new` shim caught the request: `size=18446744071637779632`, last Ptex opened on that thread `textures/isDunesB/Color/dune0001_geo.ptx`, which works out to about 2.07 GiB packed.
  - At the throw, RSS was 18.5 GB on a 62 GB host, and about 30 GB was still free in the uncapped run.
  - Larger files exist (`isBeach/Color/beach_geo.ptx` 2.4 GB, `isDunesB/Color/dune0002_geo.ptx` 1.7 GB on disk), so expect several to overflow.

  **Why it kills the process:** the exception crosses TBB in `HdSt_TextureObjectRegistry::Commit`, rethrows on the GUI thread and goes up through `UsdImagingGLEngine::Render` from the paint event. `Gui/SceneViewport.cpp:2394` has no handler, so it terminates. Any exception inside Hydra would do the same.

  **1. Stop the overflow.** Two routes, and neither was tried:
  - Set a Ptex budget with `HdStResourceRegistry::SetMemoryRequestForTextureType`. `optimizePacking` honours `targetMemory`, which should keep each file under the overflow and also bound RAM. No USD rebuild, if Natron can reach the registry through the engine. Preferred, because of item 3.
  - Patch USD to `size_t`. USD comes from the base image, so this means rebuilding it.

  **2. Catch exceptions around `engine->Render` in the viewport** and report through `natronSceneError` instead of terminating, discarding the engine since Hydra's state is then unknown. Check the `HydraRenderImpl.cpp` render calls (lines 1218, 1235, 2891) as well; USDRender runs them on a pool thread.

  **3. Open: the scene is very heavy once it stops crashing.**
  - With `isBeach` and `isDunesB` deactivated there is no crash, but RSS plateaus at 41 GB and it had not drawn after more than 10 minutes, with the main thread pegged in llvmpipe's JIT code and the GUI blocked. Software GL exaggerates this, and llvmpipe keeps textures in process memory.
  - Real-GPU behaviour is **not tested**, because this host had no display. The scene has 13,313 Catmull-Clark meshes, 2.9 M PointInstancer instances and 26,659 Ptex references (3,644 files). Needs a run on RADV before calling it fixed.

  **Delegates on this scene:**
  - Cycles hits finding 1 of the Lobby entry: no material has a universal surface output, only `outputs:glslfx:surface`, `outputs:ri:surface` and `outputs:ri:displacement`. Once that crash is fixed, all 13,471 materials will fall back unless Cycles is pointed at a usable network, and Ptex would still need support. Treat proper island looks in Cycles or MoonRay as new scope for the user to decide.
  - MoonRay produced no frame in 270 s; not investigated.

### 2026-11-07T14:00:00-05:00 — change-request
- refs: none
- User asked for a new milestone under F9 - Delegate Projection: cancel and stop responsiveness for Cycles and MoonRay. Viewers: an old render can run on until the next sync; changing renderer or settings joins the session under the stage lock and can freeze the UI, and the engine may only be destroyed under that lock. Offline: cancel is only checked between renders, and with no abort callback a stop can take up to 600 s. Goal: every renderer cancels quickly, and the UI never waits on a stop.
### 2026-11-07T16:30:00-05:00 — info
- refs: none
- Adds to the delegate cancel responsiveness milestone requested earlier today under F9 - Delegate Projection (user): it also covers Natron Utility. The progressive viewer worker holds the shared stage lock across `engine->Render()` (`HydraRenderImpl.cpp` ~3137), so a large first or dirty-geometry sync freezes the UI. The chosen fix is a worker-owned stage composed from the same node layers, used by every delegate. F7 - Natron Utility Core must not ship before it lands.

### 2026-11-07T14:00:00-05:00 — change-request
- refs: none
- User asked for a new standalone milestone: Cycles, MoonRay and Natron Utility viewers use the viewer's display transform (OCIO view, gain, gamma, lighting mode) as Storm does. Progressive frames are 8-bit sRGB from `srgbTable()` today, so frames must carry float, and it needs a design pass. This also answers the display transform question logged under M254 - Progressive Viewer Render on the board.

### 2026-11-07T14:20:00-05:00 — change-request
- refs: none
- User asked for one follow-up milestone: a direct material binding on native instance roots, so projection reaches native instanced prims. It covers rigid fallback under M341 - Per-Placement Geometry Projection and M342 - Sticky Projections On Deforming Geometry, which show no projection and warn today. Belongs with F9 - Delegate Projection unless the planner has a reason otherwise.

### 2026-11-07T14:40:00-05:00 — change-request
- refs: none
- User wants the mixed pixel aspect tile bug fixed as its own milestone. A tile with source pixel aspect 1 and output pixel aspect 2 reads black outside its requested area unless a larger cache entry exists, so its result varies with cache contents. Reported under M300 - Unified Tiered Cache, predates it. User's framing: pixel aspect is display metadata, a pixel is still a pixel, so question why RoI or cache keys convert by it at all before patching. The fix may change the documented GPU contract.

### 2026-11-07T15:30:00-05:00 — change-request
- refs: none
- User asked for a new milestone: apply USD camera exposure (`exposure`, and the related fStop, shutter and ISO terms as USD specifies) in every renderer delegate, USDRender and the viewer. Lobby's cameras author `exposure = -10`, nothing reads it, and Cycles frames average about 8,000. Answers the M251 - Cycles Rendering camera exposure question on the board.

### 2026-11-08T10:30:00Z — change-request
- refs: M304
- New milestone (user decision, 2026-11-08): "Curve Slopes Independent Of Edit Order". With Smooth keys, a curve's in-between values depend on the order its keys were edited: `Curve::evaluateCurveChanged` (Engine/Curve.cpp ~1927-1985) and `removeKeyFrame` (~648-717) recompute only the edited key and its two neighbours, but the end keys' slopes read the next key's derivative (Engine/Interpolation.cpp ~1342; Curve.cpp ~1849, ~1883), which depends on keys two away, so they go stale. Projects don't store Smooth slopes (Serialization/Yaml/CurveYaml.cpp ~68) and `Curve::fromSerialization` (~421-424) recomputes them in time order, so a saved and reloaded curve can differ between keys (about 0.1 px seen in M304's RotoKeyDuringRenderTest.SaveDuringARenderKeepsAnInsertedPoint at frame 3.5, after `Bezier::addControlPointAfterIndex` replaced keys 1, 11, 21, 31 in turn). Fix: refresh two keys either side on every key edit and removal, widen `Curve::copyKeyFrameFrom` (~480-519) to copy the same span so Bezier's GUI and internal copies stay equal; add a Curve regression test that the same keys give the same curve whatever the edit order, and restore M304's save test to compare between keys. Expect the first and last segments of most Smooth curves with 3+ keys to change: re-record expected values in Curve_Test, knob tests, BezierIncrementalCopy_Test and any animated render goldens. Rejected alternatives: storing every slope in the file (reverses the M16 format choice and leaves the order dependence), comparing only at keys (hides the bug).

### 2026-11-08T21:00:00Z — change-request
- refs: M304
- New milestone (user, 2026-11-08): "Roto Point List Render Isolation". M304 - Roto Points Snapping To Origin keeps a GUI side for point positions, keys, interpolation and track links while a render holds a Bezier's internal curves, but the point list itself is still shared: deleting points (or otherwise changing which points are in the list, around `Engine/Bezier.cpp` ~1745 point removal) during a render changes the list the render iterates. Also still shared: each point's `broken` flag, and `Bezier::clone` picks its side without the render-start hold because it can run off the main thread. Design a GUI-side point list (or copy-on-write list snapshot) that renders never see change mid-render, written back with the other GUI edits; keep render starts responsive (no main-thread waits on workers). Tests: a concurrent reader test like M304's `RenderThreadReadsNoEditMadeDuringItsRender`, extended to deletions and structural changes; the m224/m261/m304 GUI scripts.

### 2026-11-08T21:30:00Z — change-request
- refs: Tests/Scene/USDRenderCycles_Test.cpp:571
USDRenderCyclesTest.AbortStopsTheRenderPromptly is flaky: its thread-count check (second run ≤ first run) failed 19 vs 18 on M360's release gate (run 42513356809), on a branch that doesn't touch USD or Cycles. Process thread count picks up unrelated pool threads; the check should count Cycles/Hydra-owned threads, or allow a settle/retry, rather than all process threads.

### 2026-11-08T23:10:00Z — change-request
- refs: Engine/Gpu/GpuDevice.cpp:239-266, Engine/Gpu/GpuDevice.cpp:448-462
Auto GPU device selection must never pick a CPU Vulkan device (llvmpipe/lavapipe) (user, 2026-11-08). On AVX-512 CPUs llvmpipe hangs the dirblur.slang kernel and zeroes LensCorrect's sinc path; a GPU-less machine would get it automatically. GPU-less machines use Natron's native CPU path; NATRON_GPU_DEVICE can still name llvmpipe explicitly. CI must keep testing Vulkan on lavapipe (user): the tests select it explicitly (env or test fixture) rather than through auto, and CI keeps GALLIUM_OVERRIDE_CPU_CAPS=avx (PR #231). Also file the lavapipe AVX-512 miscompile upstream with Mesa once a standalone reproducer is confirmed on an AVX-512 machine (harness in .worktrees/m130/build/m130hang).

### 2026-11-08T23:40:00Z — change-request
- refs: Tests/SceneViewport_Test.cpp (SceneViewportStorm.ARefinementFailureClearsAtTheNextSceneEdit), Gui/SceneViewport.cpp, Engine/Nodes/Scene/HydraRenderImpl.cpp
SceneViewportStorm.ARefinementFailureClearsAtTheNextSceneEdit hung for ~290 s under full `ctest -j` load on PR #228's debug CI (both runners), past both of its 120 s deadlines, so one render()/syncScene() call blocks — likely dropping the failed Cycles engine/session or waiting on the low-priority refinement worker. Passes alone and on other branches. Pin it with eu-stack under load; add a per-case watchdog so a stall fails fast. Possibly related to M273 - RenderIsolation Exit Hang. A blocking viewport call is also a "UI stays responsive" violation if it can happen in the product.

### 2026-11-09T01:00:00Z — change-request
- refs: Tests/Scene/ProgressiveRender_Test.cpp:654
ProgressiveRenderTest.ThePrimsSettingsAreTheEnginesAndTheCapAppliesOverThem is flaky under debug CI load: frames.back()->samples was 1, expected 12 (PR #228 taskgraph job, run 42533824384 first attempt, AMD EPYC 7763; passed on rerun; branch didn't touch scene rendering). Same family as the SceneViewportStorm refinement-failure hang: Cycles progressive refinement timing under `ctest -j`. Make the test wait on the refinement's own completion signal rather than wall time.

### 2026-11-09T19:00Z — change-request
- refs: Engine/GenericSchedulerThread.cpp (`waitForAbortToComplete_internal`), M219 - Curves Follow Vectors
- `GenericSchedulerThreadPrivate::waitForAbortToComplete_internal` tests `(state == eThreadStateAborted) || GenericSchedulerThread::eThreadStateIdle`. The second operand is a non-zero enum constant, so the condition is always true and every "blocking" abort returns at once. It has done this since the upstream code. Callers that rely on the wait free state the worker still uses: the render engine, the tracker (`abortTracking_blocking`), previews, the backup thread and `Node::abortAnyProcessing_blocking`. M219 hit it as a segfault in its follow task and works around it with its own mutex. A fix makes those callers actually block the main thread, so it needs a deadlock review of each caller and a check that each worker notices an abort quickly (UI-responsiveness rule).

### 2026-11-09T20:30Z — change-request
- refs: charlesangus/cycles fork (src/hydra: HdCyclesRenderBuffer, HdCyclesOutputDriver), Tests/Scene/ProgressiveRender_Test.cpp
- `ProgressiveRenderTest.CoalescesEditsIntoOneRestart` occasionally aborts with `free(): corrupted unsorted chunks` (release gate job 129322983075). The progressive-render fix branch ruled out our holder lifetime, settings locking, stage-edit races and the first buffer resize. Suspect: `HdCyclesRenderBuffer` Map/WritePixels/Allocate take no locks, and `HdCyclesOutputDriver` walks `_aovBindings` while our worker reads buffers. Run the test under ASan/TSan to confirm, then lock in the fork or serialise reads on our side.

### 2026-11-10T02:00Z — change-request
- refs: Tests/Gpu (GpuContextTest), M331 - Deferred Pattern Matching release gate run 42709980437
- `GpuContextTest` segfaulted once (5.15 s) on one scheduler in the M331 gate and passed on the retry and on the other scheduler. M331 doesn't touch the GPU context. Probably a lavapipe or teardown race. Needs a look with the core dump or a repeat run under load.

### 2026-11-10T02:00Z — change-request
- refs: M331 - Deferred Pattern Matching (follow-up), M332 - Scene Graph Points
- Pattern nodes not yet on load sets still match on fully loaded stages: USDSetAttribute, USDEditPrim, USDVariant, USDProjectUV. Several query-stage borrowers also still load everything: USDEditTransform's transformsPrim and centrePivot (Replace mode with stale matches), the SceneOps merge/graft readInput and rootHoldsGprim, USDRender, USDProject3D, USDRenderSettings, and USDRead's metrics correction (only when Match Up Axis or Units is on). Converting them means deciding whose load set applies, the viewer's or a panel's.

- 2026-11-13 [bosley-native-nodes] → M345 - VDB Rendering Fixes, M347 - Volume Material Node, M354 (owner on claim): MoonRay is now built from the charlesangus forks pinned by commit (`NATRON_MOONRAY_COMMIT` in tools/ci/local/Dockerfile), with no build-time patches (M325 - MoonRay Fork). Any MoonRay source change these milestones need goes into the fork branch `natron/v2026.29.1`: push the submodule fork, bump its gitlink in charlesangus/openmoonray, then bump the pin. Don't add a sed/patch step to build-moonray.sh. Update their notes on "the override" to match.

### 2026-11-13T00:00:00Z — info
- refs: M345, M354
- From M325 - MoonRay Fork's review (PR #272), deferred because any `tools/ci/local/build-moonray.sh` edit forces a dev-image rebuild: whichever of M345 - VDB Rendering Fixes or M354 - MoonRay Native Shaders next edits that script should also drop the dead `-DBUILD_MATERIALX_SHADERS=OFF` (the fork removed the option), fix the header's stale reason for not fetching materialx_shaders (~:12), reword the SOURCE text so the six unpatched upstream submodules don't read as Natron forks (~:196), and delete or justify the `check_origin` comment (~:58).

### 2026-11-13T00:00:00Z — change-request
- refs: M136
- M136 - Edge Policy Investigation: the user approved the design note `Engine/Nodes/docs/edge-policy.md` (4db8e9062) with these answers to its §3 (user, 2026-11-13, via /cat-discuss). Tick M136.P1.T1, record the answers in the milestone's `## Decisions`, clear the row's `Needs: response`, return the row to `doing`, and continue with Phase 136.2.
  - Q1: **Nuke-style everywhere.** The answer reverses the note's proposal. Every input that reads outside its RoD follows that input's bit, including same-position reads: Merge's A and B, Dissolve, Copy, Keymix, every mask input (the MaskMix stage) and the Map inputs of IBlur, IErodeDilate, IDistort and STMap. A Stretch input repeats its edge, and users add a Black-forcing node (for example Crop or Transform with Edge = Black) before a Merge to avoid the smear. Update the note's §3 and §4, the milestone's `## Scope` (In, plus the multi-input edge case) and P4.T7's "Map inputs follow the answer to Q1". Then add trailing tasks to Phase 136.4 for Merge, Dissolve, Copy, Keymix and the mask path, CPU and GPU. Add their rows to the P5.T1 matrix.
  - Q2: confirmed. Raw nodes forward the bit and keep their darktable borders.
  - Q3: **a forced mode also governs the gap.** With the Edge knob on Black or Stretch, the pixels between the source RoD and a larger crop rectangle follow the forced mode. With Input selected, they follow the input's bit. Update the note's §2.5 and §3, and P3.T4's approach and verify: Crop larger than its source under each of the three choices against both input modes. The acceptance case ("stretched for a stretch-edge input, black for a black-outside input") is the Input case.
  - Q4: already answered on 2026-11-02 (filters default to Input; goldens re-recorded once).

### 2026-11-14T18:30:00+00:00 — change-request
- refs: M53
- Rename the `TexturePaint` node to `USDTexturePaint` within M53 - Projected Texture Painting, before F11 - Texture Painting's UAT (user, 2026-11-14, /cat-discuss grill of M427 - Native Geometry Texture Painting). Texture painting splits SOP/LOP-style into `USDTexturePaint` (this node) and a later `GeoTexturePaint` for native geometry (M427 - Native Geometry Texture Painting), so the scene-side node takes the `USD*` prefix like `USDMaterial` and `USDProject3D`. Rename the class and files (`Engine/Nodes/Scene/TexturePaint*` → `USDTexturePaint*`, `TexturePaintView`, `TexturePaintBaker`, `TexturePaintCache`, `TexturePaintUndo`, `TexturePaintInteract` as fits), the plug-in ID and label, the node doc, the gtests, `Tests/gui/m53_texture_paint.py`, shortcut and property names that carry the node name (e.g. `natronTexturePaintBaked`), and the default bake paths. There's no backward compatibility to keep. Mechanical; add it as one task before the gate re-runs and record it under `## Decisions`. Design: `PLAN/DECISIONS/2026-11-14-native-geometry-texture-painting.md`.

### 2026-11-14T19:00:00+00:00 — change-request
- refs: F11, M427, M428, M429, M430
- Tag M427 - Native Geometry Texture Painting, M428 - Native UV Operators, M429 - GeoAttribPaint Node and M430 - Viewer 2D/3D Switch with F11 - Texture Painting (user, 2026-11-14, /cat-discuss). Dependents outside F11: none (only M427 depends on M428, and both join). Consequence the user should confirm at drain: M427, M428, M429 and M430 depend on F15 - Native Geometry members (M358, M359, M376), and a done F15 member satisfies those deps only once F15 lands. So these four can't start, and F11 can't ship, until F15 - Native Geometry lands. Also update each stub's "Blocked on: F11 - Texture Painting landing" wording, since they now merge into F11's branch instead, and widen F11's Goal to cover native geometry, UV operators, attribute painting and the Viewer 2D/3D switch.

### 2026-11-15T23:30:00-05:00 — change-request
- refs: none
- New milestone (E10, no Feature; Deps: F6 - Unified Tiered Cache landed), suggested name "Viewer Stale Cue Experiments". User, 2026-11-15, from F6 UAT: the viewer's amber "stale image/rendering" outline (M302 - Viewer Render State Cues) is flickery and too distracting, so it was extracted from F6 before landing; the engine stale state (`ViewerInstance::staleChanged`, `Tests/ViewerStaleState_Test.cpp`) remains on main. Experiment with several approaches and let the user pick from screenshots/an AppImage: a stronger debounce (longer delay before showing, and a minimum on-time so it doesn't flicker between quick renders), a less obvious treatment, a small dot in a viewer corner instead of an outline, or a line on one side only instead of all four. Likely shape: implement two or three variants behind a temporary preference, UAT them, keep the chosen one and delete the rest. The removed implementation is in M302's merge (65889b6cd on feature/f6-unified-tiered-cache) for reference.

### 2026-11-16T03:30:00-05:00 — change-request
- refs: none
- New milestone requested (user, 2026-11-16, node graph UAT of M397 - Label Resize Keeps Node Top-Centre / M374 - Remove Node Magnify On Ctrl-Scroll): node error and warning text is drawn over the node in a very ugly way and should be redesigned. Suggested name "Node Error And Warning Display", E10. Not part of the M397/M374 fixes.

### 2026-11-16T03:31:00-05:00 — change-request
- refs: none
- Follow-up milestone requested (user, 2026-11-16, F8 - Motion Vectors UAT): put follow results in a separate animation layer, so the user keeps the benefit of the follow and can still keyframe the shape on top; the keyframe-reduction pass could then run on the follow layer. Suggested name "Follow Animation Layer", E10. The rest of that UAT round is being fixed on the F8 branch.

### 2026-11-16T03:32:00-05:00 — change-request
- refs: none
- Fold the project-wide decision `DECISIONS/2026-11-16-deep-opacity-output.md` (deep opacity, alpha-only deep output) into the scope of M286 - Utility Renderer Deep Output, M257 - Cycles Deep Output and M258 - MoonRay Deep Output. Also fold `DECISIONS/2026-11-16-moonray-deep-over-arras.md` (MoonRay deep over banded Arras DeepFrame messages) into M258, and the M255 - Delegate Output Spikes findings (Cycles kernel 2 KB/px slab, merge threshold, flatten mismatch, empty flattened AOV, no ids) into M257.

### 2026-11-16T11:00:00-05:00 — change-request
- refs: none
- Elaborate M256 - Delegate AOV Selection, M257 - Cycles Deep Output and M258 - MoonRay Deep Output from M255 - Delegate Output Spikes' drafts: `spike/m255/REPORT-P2T3-drafts.md` on branch `spike/m255-delegate-output` (a1e0d29fd). Apply the user decisions recorded in M255's Decisions (2026-11-16, P2.T3), including colour plus alpha deep volume segments on both delegates. Also apply the true-deep MoonRay patch (`spike/m255/moonray/moonray-true-deep.patch`) to M258's phase 258.1, and the deep opacity decision. Consider splitting M258's phases 258.1 and 258.2 into their own milestones.

### 2026-11-17T06:30:00Z — change-request
- refs: none
- New milestone (user, F8 - Motion Vectors UAT): easier access to a node's "extra" or hidden inputs. Today the user has to move the other inputs to reach an extra input such as RotoPaint's Vectors. For /cat-plan to plan; it is not part of F8.

### 2026-11-17T08:00:00Z — change-request
- refs: M153, M179
- New milestone (user): image-driven warp providers for distortion concatenation. IDistort, STMap and IWarp feeding a downstream warp provide their inverse map to the chain M153 - Distortion Concatenation builds. Their UV image renders over the pulled-back window as a probe (M179 - Render Graph Continuation's probe → extend → continue), then the frame is extended to request only the source footprint those UVs point at, then the continuation samples it. Deps: M153, M179.

### 2026-11-22T00:00:00Z — info
- refs: M438
- The lens follow-ups for M438 - Lens Distortion In The USD Scene are filed, as F34 - Scene Lens Distortion: M497 - Lens Schema And Camera Authoring, M498 - LensDistortion From Scene, M499 - Scene Lens In Projection Nodes, M500 - USDProject3D Lens Maps, M501 - Lens Maps In The Scene. The user dropped the sketch's D (USDRender Lens Redistort) and G (Natron Utility Distorted Rays) for now, during grilling on 2026-11-22. M438 can close.
- applied 2026-11-23 by bosley-executor: M438 closed.

### 2026-11-23T16:10:00Z — change-request
- refs: M345
- New milestone, **Scene Camera For Delegate Renders**: Natron never gives a Hydra delegate the scene camera. `HydraRender::Request` carries only a frustum and `HydraRenderImpl.cpp` (~:1546) calls `engine->SetCameraState(view, projection)`, so Cycles and MoonRay render through a free camera with no shutter (and likely no depth-of-field values). Motion blur from a camera's `shutter:open/close` therefore can't work in any Natron render. Fix: add a camera path to the request and call `UsdImagingGLEngine::SetCameraPath` plus `SetFraming`/`SetOverrideWindowPolicy` for camera renders, keeping `SetCameraState` for free-camera viewer navigation; touches framing/conform, engine cache keys and the viewer. Re-enable `VolumeRender{Cycles,MoonRay}.VelocityBlursTheVolume` (disabled in M345 - VDB Rendering Fixes for this reason), with `cycles:integrator:motion_blur` on for Cycles. Found by the M345 gate (run 45155927523: blurred and still renders bit-identical on both renderers). **Also (user, 2026-11-23):** velocity motion blur on volumes (the VDB `velocity` grid) is a standard way to blur volumes and must be supported in addition to the scene-camera shutter fix: check hdCycles and hdMoonray turn a volume's velocity grid into motion, and make both re-enabled tests pass through it.

### 2026-11-23T16:10:00Z — change-request
- refs: M553
- New milestone or task, **Dissolve GPU Smaller-Input Mismatch**: `NativeEdgeInputsGpuTest.DissolveSmallerInput` failed once on the task-graph leg of run 45179223309 (`Tests/Native/NativeEdgeInputsGpu_Test.cpp:270`, 688 mismatches, "Dissolve black: first at float 3920, worst 0.5709780") and passed on the in-job rerun. A 0.57 difference is not rounding; it looks like a read outside the smaller input or uninitialised memory in black edge mode on the GPU path. Possibly the same class as M495 - KeyMix GPU Edge Read Fix; check there first.

### 2026-11-24T17:20:48Z — change-request
- refs: M238
- The user answered M238 - EdgeExtend Options' Q1–Q3 (2026-11-24) and the milestone was grilled: replace the whole milestone file with the content below (the board name cell is already "EdgePush And Edge Fill Kit"), clear the row's Needs: response, and decide whether the row goes back to todo/doing per your claim. Project decision: PLAN/DECISIONS/2026-11-24-edge-extend-node-family.md. M591–M595 depend on it.

````markdown
# M238 - EdgePush And Edge Fill Kit

Revised 2026-11-24 after the user's prior-art discussion: instead of one node with many options, edge extension becomes a family of single-method nodes (EdgePush, EdgeClamp, EdgeSmear, EdgePushVector, EdgeDistort) plus a separate EdgeDetail node, all built on a shared CPU+GPU kit (`PLAN/DECISIONS/2026-11-24-edge-extend-node-family.md`). This milestone builds the kit and **EdgePush**, the push-pull pyramid fill. EdgePush replaces and renames the native EdgeExtend, with no compatibility. M591–M595 build the other nodes on the kit.

Reference: Nuke 17's EdgeExtend (`.local/docs/nuke/html/content/reference_guide/filter_nodes/edgeextend.html`) for the shared stages; push-pull is Gortler et al. 1996 (weighted pyramid: down, then up and merge finer over coarser).

## Scope

**In:**
- `EdgeFillKit` (CPU and GPU), shared by every fill node:
  - **Matte selection:** an optional Aux **Matte** input and a `matte` choice. IDs: none, sourceAlpha (default), sourceInvertedAlpha, matteLuminance, matteInvertedLuminance, matteAlpha, matteInvertedAlpha.
  - **Premultiply knobs:** `sourcePremultiplied` (default **off**) and `premultiplyOutput` (default **off**). Input and output are straight by default.
  - **Threshold and softness:** `threshold` and `softness` (default 0). They give a solid weight `w` that ramps from 0 to 1 across [threshold − softness/2, threshold + softness/2].
  - **Erode:** `erode`, fractional, render-scaled, negative values dilate. Applied to the matte before the threshold.
  - **Edge mask:** an `edgeMaskLayer` output (default none). When set, the node writes `alpha × (1 − w)` to that named layer alongside RGBA.
  - **Fill extent:** `fillExtent`, either Source RoD (default) or Source RoD And Format, the union of the source RoD and the project format.
- EdgePush itself: the kit, plus a push-pull fill with no reach limit. The output is `w·src + (1 − w)·fill` and the output alpha is the source's. Panel order: Matte, Source Premultiplied, Threshold, Softness, Erode, Fill Extent, Edge Mask Layer, Premultiply Output.

**Out:**
- **Detail restoration:** M595 - Native EdgeDetail.
- **Other fill methods:** M591 - Native EdgeClamp, M592 - Native EdgeSmear, M593 - Native EdgePushVector, M594 - Native EdgeDistort.
- **Size and Slices:** removed, no compatibility.
- **Reach-limit knob:** none. Reach is the fill extent.
- **(Un)premult-by knob:** none; this is a filter.
- **Rejected methods:** Poisson, Telea / Navier-Stokes, PatchMatch, Farbman kernels.

**Edge cases:**
- **`matte` = None:** every pixel is solid. Colour passes through apart from the premultiply round trip.
- **Matte option chosen, Matte input disconnected:** an empty matte, so a black fill, no error (EdgeBlur's rule).
- **Nothing solid** (erode past the whole matte, or a threshold above every pixel): replaced pixels are black (0, not NaN), and the render never fails (user decision).
- **Pixels outside the source RoD** under Source RoD And Format: source colour and alpha are 0. They get fill colour and an edge mask of 0.
- **Tiling:** push-pull needs the whole extent, so the RoI is the fill extent. A tiled render must match a whole-frame render bit-exact.
- **Luminance:** uses the working-space luma coefficients of the native colour nodes.
- **Edge mask layer:** the edge mask layer goes through the same output-layer mechanism as native Shuffle (`Shuffle::getOutputLayer` and `resolveOutputLayerDesc`, ChannelCopy's `args.outputLayers`).

**Assumptions:**
- Unconfirmed: `threshold` defaults to 1.0, the opaque core only. The user wanted it adjustable and did not pick a default.

## Phase 238.1: Kit and EdgePush on the CPU

- [ ] M238.P1.T1 — Rename the native EdgeExtend to EdgePush
  - files: `Engine/Nodes/Filter/EdgeExtend.{h,cpp,reg.inc}` → `EdgePush.*`, `Engine/Nodes/Filter/docs/EdgeExtend.md` → `EdgePush.md`, `Engine/Gpu/Kernels/edgeextend.{slang,cmake}` → `edgepush.*`, `Tests/Native/NativeEdgeExtend*_Test.cpp` → `NativeEdgePush*_Test.cpp`, `Tests/fixtures/native-golden/EdgeExtend/` → `EdgePush/`, CMake and test lists, `Engine/OfxRetired/README.md` (the retired `eu.cimg.EdgeExtend` now points at EdgePush)
  - approach: `git mv` the files, then rename the class, plug-in ID, label, kernel and test names. Add no alias for the old native ID. Make no behaviour change in this task. Add an "extend" search tag to the description.
  - verify: `tools/ci/local/syntax-check.py` on the touched TUs; at the phase build, `ctest -R NativeEdgePush` and `NativeGolden` pass unchanged.
  - size: M
- [ ] M238.P1.T2 — EdgeFillKit: matte selection, premultiply knobs, threshold and softness (CPU)
  - files: `Engine/Nodes/Filter/EdgeFillKit.{h,cpp}` (new), `Engine/Nodes/Filter/EdgePush.{h,cpp}`, `Tests/Native/NativeEdgeFillKit_Test.cpp` (new), CMake
  - approach: the kit defines the shared knobs and the optional Aux "Matte" input, read the way EdgeBlur reads its input (`EdgeBlur.h:52`, `MapInput.h`). It computes the solid weight `w` per the Scope, with `sourcePremultiplied` and `premultiplyOutput` both defaulting off. EdgePush calls the kit in place of its own threshold code, and its current slice fill stays until T4. Keep the API usable by M591–M595: a params struct, a CPU function that computes the weight image, and knob definition and readback helpers.
  - verify: gtests for each `matte` option on a synthetic matte, softness 0 vs a ramp, disconnected Matte giving an empty matte, `matte` None as identity, and the defaults.
  - size: M
- [ ] M238.P1.T3 — EdgeFillKit: erode (CPU)
  - files: `Engine/Nodes/Filter/EdgeFillKit.{h,cpp}`, `Tests/Native/NativeEdgeFillKit_Test.cpp`
  - approach: apply IErodeDilate's fractional kernel to the chosen matte before the threshold, render-scaled. The RoI grows by |erode|.
  - verify: erode shrinks the solid region, a negative value grows it, eroding past the matte leaves nothing solid, and 0 is the identity.
  - size: M
- [ ] M238.P1.T4 — Push-pull fill and fill extent replace the slices (CPU)
  - files: `Engine/Nodes/Filter/EdgePush.{h,cpp}`, `Engine/Nodes/Filter/EdgeFillKit.{h,cpp}` (fill extent), `Engine/Nodes/Filter/BloomKernels.h`, `Tests/Native/NativeEdgePush_Test.cpp`
  - approach: remove `size`, `slices`, `sliceSigmas` and `kMaxSlices`. Build a weighted pyramid of (straight colour·w, w) with [1 3 3 1] decimation, reusing Bloom's helpers, down until no level has a zero-weight pixel or it reaches 1 px. Come back up with bicubic upsampling, merge each finer level over the coarser one (`a + b(1 − αa)`), and normalise. The output is `w·src + (1 − w)·fill`; if nothing is solid, the fill is 0. The kit's `fillExtent` sets the output RoD and the RoI, which is the whole extent.
  - verify: solid pixels are unchanged; a pixel 500 px from the matte gets the nearest edge colour; nothing solid gives black with no NaN; RoD And Format fills outside the source RoD; a tiled render equals a whole-frame render bit-exact.
  - size: L
- [ ] M238.P1.T5 — Edge mask layer output (CPU)
  - files: `Engine/Nodes/Filter/EdgeFillKit.{h,cpp}`, `Engine/Nodes/Filter/EdgePush.{h,cpp}`, `Tests/Native/NativeEdgePush_Test.cpp`
  - approach: add an `edgeMaskLayer` layer choice: none (default), an existing layer, or a new one, the way Shuffle's output layer works (`Shuffle::getOutputLayer` and `resolveOutputLayerDesc`). When set, the node also produces that layer, filled with `alpha × (1 − w)`. RGBA is unchanged.
  - verify: the mask of a known disc matches analytically in a named layer; with none, no extra layer and RGBA bit-identical to the run with the layer set.
  - size: M

## Phase 238.2: GPU

- [ ] M238.P2.T1 — EdgeFillKit GPU stages
  - files: `Engine/Gpu/Kernels/edgefillkit.{slang,cmake}` (new), `Engine/Nodes/Filter/EdgeFillKit.cpp`, `Tests/Native/NativeEdgeFillKitGpu_Test.cpp` (new)
  - approach: entries for matte selection, the solid weight and the edge mask; erode goes through `ierodedilate.slang`. It is a module the other fill nodes' kernels import.
  - verify: `ctest -R NativeEdgeFillKitGpu` within 1e-4 relative on RADV for every `matte` option, erode in both directions and softness.
  - size: L
- [ ] M238.P2.T2 — EdgePush push-pull on the GPU
  - files: `Engine/Gpu/Kernels/edgepush.{slang,cmake}`, `Engine/Nodes/Filter/EdgePush.cpp`, `Tests/Native/NativeEdgePushGpu_Test.cpp`
  - approach: pyramid-down and pyramid-up/merge entries. The pyramid stays resident, with no CPU fallback. Update gpuWeight.
  - verify: `ctest -R NativeEdgePushGpu` within 1e-4 relative on RADV, including both fill extents and the edge mask layer.
  - size: L

## Phase 238.3: Goldens, docs and sign-off

- [ ] M238.P3.T1 — Goldens, description and docs
  - files: `Tests/Native/NativeGolden_Test.cpp`, `Tests/fixtures/native-golden/EdgePush/`, `EdgePush.h` description, `Engine/Nodes/Filter/docs/EdgePush.md`, `Engine/Nodes/docs/edge-policy.md` if it names EdgeExtend
  - approach: replace the oneslice and wide cases with matte, erode, softness, fill extent and edge mask cases, then re-record them (≤256 px crops). Rewrite the doc and description, naming every knob and the kit stages.
  - verify: `ctest -R NativeGolden`; every knob is named in the doc.
  - size: M
- [ ] M238.P3.T2 — Xvfb GUI check
  - files: `Tests/gui/m238_edgepush.py`
  - approach: at 1920x1080, create EdgePush, connect a Matte, cycle the `matte` options, erode in both directions, softness 0 and 0.2, both fill extents, and the edge mask layer set to `edge.mask`. The panel must fit without scrolling. Take screenshots.
  - verify: passes on the remote GUI runner.
  - size: M

**Verification gate:** remote `release --tests` green, including `NativeEdgeFillKit*`, `NativeEdgePush*` and `NativeGolden`; GPU parity on RADV; the GUI check passes remotely; screenshots approved; an AppImage for UAT.

## Decisions

- 2026-10-28: elaborated (consultant); blocked on Q1–Q3 before implementation.
- 2026-11-24 — Split into a node family on a shared kit (user): single-method nodes avoid an opaque uber node. This milestone is the kit plus EdgePush; M591–M595 are the rest. Resolves Q1.
- 2026-11-24 — Push-pull replaces Size and Slices, no compatibility (user). EdgeExtend is renamed EdgePush. Resolves Q2.
- 2026-11-24 — Edge mask goes to a named output layer, `alpha × (1 − w)` (user): native Shuffle and ChannelCopy already produce named layers, so the E14 stub is unnecessary. Resolves Q3.
- 2026-11-24 — Input and output are straight by default (user): `sourcePremultiplied` and `premultiplyOutput` both default off.
- 2026-11-24 — Softness blends `w·src + (1 − w)·fill` (user), so there is no hard line at the threshold and noisy keys stay steadier.
- 2026-11-24 — Nothing solid gives a black fill and never an error (user).
- 2026-11-24 — Fill extent is the source RoD by default, with an option for the union of the source RoD and the format (user). There is no separate reach limit.
- 2026-11-24 — Detail restoration is the separate M595 - Native EdgeDetail node (user), not knobs here.
````

### 2026-11-25T04:17:08Z — change-request
- refs: M247
- New milestone after M247 - Project User Knobs And Root (E10, F16 - User Knob Editor or standalone): **Remove The Old User Knob Dialogs** — the former M373.P3.T3. Delete Gui/ManageUserParamsDialog.{h,cpp}, Gui/AddKnobDialog.{h,cpp}, Gui/PickKnobDialog.{h,cpp} and every reference (includes, actions, Gui/CMakeLists.txt, DockablePanel.cpp, ProjectGui::editVariables). Anything still used — validation, the path-variable rename, PickKnobDialog's node listing — must already live in M372's API, the in-panel editor (M373) or M247's project editor; move leftovers rather than keeping a dialog. Verify: build; `git grep -n "ManageUserParamsDialog\|AddKnobDialog\|PickKnobDialog"` finds nothing; all m373_*.py GUI scripts pass. Blocked on M247 because the dialog still edits project path variables until M247 gives the project an in-panel editor.

### 2026-11-25T04:23:46Z — change-request
- refs: none
- New small fix milestone (E10): **Curve Editor Expanded Knob Rows** — Tests/gui/m69_cleanup.py section [expanded-curve] fails on main (checked on a 2026-11-20 main AppImage and on M521): after expanding Blur size and bringing the Curve Editor tab to the front, the size row is found with 8 component rows (expected 2) and the curve widget is not found visible. Suspects since the script last passed (3b71764db, 11-12): 5031f097c (M421 - Stroke Keyframe Indicators, tree blockSignals around context removal in Gui/CurveEditor.cpp) and 125e085eb (M399 - Node Creation Keys And Speed, KnobGuiContainerHelper rewrite). Decide whether the curve editor duplicates component rows (a product bug) or the check reads the tree wrongly, fix it, and add m69_cleanup to a gate.

### 2026-11-25T04:24:00Z — change-request
- refs: M247
- From M373 - In-Panel Knob Editor review (#376, finding 8): when M247 - Project User Knobs And Root enables the in-panel editor on Project Settings, fold RenamePathVariableCommand into the applySpec undo entry (Gui/KnobEditProperties.cpp ~793) so a path-variable rename is one Ctrl+Z, and add a GUI check that renames a path variable through the editor.

### 2026-11-25T13:43:28Z — change-request
- refs: none
- Flaky test from M504 - GIL Lock Order Fix (#341): ProgressiveRenderTest.RegisteringAParticipantDuringAWriteReleasesTheGilWhileWaiting (Tests/Scene/ProgressiveRender_Test.cpp:1836) gave up after its 10 s deadline ("the threads deadlocked waiting for the registrant to wait for the writer lock") on the legacy leg of M256 gate2 (run 45529586619), passing on the task-graph leg of the same commit. It polls /proc until the registrant thread is asleep, which can miss the deadline on a loaded ctest runner, or never see the sleep if the registrant finishes and its tid vanishes. File as an E14 flake fix (or fold into M496 - MoonRay Test Stability's flake list): make the wait condition robust without loosening what it proves.

### 2026-11-25T14:14:54Z — change-request
- refs: none
- New milestone (E14 or the CI epic), user-approved 2026-11-25: **Runner Efficiency** — cut GitHub runner slot use (20-concurrent-job cap is the bottleneck; analysis in the PM session 2026-11-25). Tasks: (1) ci.yml runs only for non-draft PRs (types: opened, synchronize, reopened, ready_for_review; job if: !github.event.pull_request.draft); lane PRs open as drafts and the PM marks them ready after a green gate. (2) Shard remote-build.yml's per-script GUI matrix into at most 4 jobs per gate (gui-matrix emits groups; run-gui-test.sh loops with a per-script timeout), so F15's 21 scripts take 4 slots, not 21. (3) build.sh --ctest-regex <re> (and the workflow input) to run only matching ctest cases on intermediate gates; the final gate runs the full suite. (4) Stop duplicate dev-image builds of identical inputs (concurrency group keyed on the image inputs, or dispatch dev-image.yml once after a Dockerfile change); after a main merge restore main's ccache entry first; find why remote ccache hits are near zero on fast builds (19/1313, 0/23) while debug hits 55/60. (5) With M199 - Remove Legacy Scheduler: drop the legacy ctest leg from remote-build.yml and ci.yml. Verify each with run timings before/after.

### 2026-11-25T15:48:34Z — change-request
- refs: M199
- New milestone (E14), user-requested 2026-11-25 follow-up to M199 - Remove Legacy Scheduler: **Every Render A Scheduler Task** (design 6 of the frame-args comparison). Make direct pulls (knobChanged/analysis getImage on the main thread, OFX host-thread pulls, GPU placement's ContextFrameArgsScope paths, the deep and task-graph-ineligible fallbacks that still use the recursive renderRoI) run as scheduler tasks, so the task graph is the only render path and each task carries its own context. After M199's overlay chain lands, the chain then shrinks to "task context base + rare overrides". Relates to M198 - RenderEngine On Node. Needs elaboration: which pulls can't become tasks (re-entrancy from inside a task, main-thread synchronous callers), and how to keep abort and latency budgets.

- F7 - Natron Utility Core UAT approved (user 2026-11-25): "approved for now, we can revisit the performance on very large scenes later if it comes up in practice".

### 2026-11-26T00:00:00Z — info
- refs: M600
- Research on the native geometry viewer flash, for M600 - Native Geometry UAT Round 2's grey-flash item (code reading on 11e3a1b115, nothing measured): `PLAN/DESIGN/2026-11-26-m617-research/flash-root-cause.md`. The user sees grey while dragging GeoScatter pscale on Storm. §6 finds no pipeline path for that: only `widths` changes and there is no resync. The likely cause is overlapping large grey points (pscale used as the full diameter, slider up to 1). The user filed the confirmed small bugs (stale older cooks replacing newer ones, a failed cook clearing the view, packed instancers refilling, extent ignoring widths, the pscale range) as M627 - Native Geometry Viewer Cook Fixes, after F15 lands, and the long-term fix as F41 - Native Geometry Scene Index. No change to M600's scope is requested.

- **M597 - Curve Editor Expanded Knob Rows may already be covered** (PM, 2026-11-27, from F36 - UI Polish Batch II): m69_cleanup's [expanded-curve] failure was the script counting the curve editor's hidden loop-driver rows (`Gui/CurveEditor.cpp` adds 6 hidden Start/End rows under each int/double knob), not a tree bug. F36 fixes the script to count only shown rows (feature/f36-ui-polish-batch-ii). When F36 lands, check M597's remaining scope and cancel it or narrow it.

- **MoonRay super-repo branches diverged** (PM, 2026-11-26, from M496 - MoonRay Test Stability): `charlesangus/openmoonray` `natron/v2026.29.1` has c4edab6 (moonray deep-output bump, not yet pinned anywhere), while M496 pins f57c136d3e on `natron/v2026.29.1-m496` (arras orphaned-process fix, hdMoonray "Waiting for engine"). Whoever pins c4edab6's line next must first merge `natron/v2026.29.1-m496` into it (no force-push), or the arras crash fix is lost.

- **The automatic GPU texture budget loads no file textures with under ~1 GB free VRAM** (PM, 2026-11-27, from M312 - USDLayerMaterial Node): software GL (llvmpipe) reports ~32 MB free, below the automatic budget's 1 GB headroom, so the limit is 0 and every file texture is refused (seen in gdb on an 85 KB layer.exr); USDRender and the viewer then draw untextured on any software renderer or small GPU. Make the automatic budget scale with what the device reports (treat software GL as unknown free memory with a sane default) so small devices still load textures up to their means.

- **Caching by a USDRead's hash before its scene is evaluated misses once** (PM, 2026-11-27, from F11 - Texture Painting): since F4 - Heavy Scene Viewer, a USDRead's file digest is a random per-session value until its first scene walk (`SceneFileSource.cpp:76,246,341`), and `USDRead::appendNodeContentHash` puts it in the node hash. Any cache keyed on a downstream hash taken before the input scene is evaluated stores under a key never looked up again (texture-paint tiles did; fixed on F11 by evaluating the input first). Audit other persistent caches keyed on scene-node hashes (disk tier entries, baked textures, geometry file caches), or make the placeholder digest stable.

- **Turning the per-pass headlight off leaves path-traced renders unlit** (PM, 2026-11-27, from M365 - Delegate Display Transform's gate): main's per-pass headlight toggles `enableSceneLights` on the live engine; switching the headlight on works, but switching it back off leaves Cycles rendering the stage with no light (cube red 0). Main's tests never switch scene lights back on. M365 avoids it by remaking the engine on any headlight change (its lighting table already asks for that). Trace whether the cause is UsdImaging's light pruning, Hydra's built-in lights or Natron's draw filter, and fix or adopt the remake on main.

- **GUI check m52_layer_stack fails, possibly flaky** (user + PM, 2026-11-26, from M599 - Runner Efficiency's gate4, run on 60af66f86f): 4 of 136 checks failed: "selecting the right variant changes the viewer", "the cube is green ({'r': (21, 603.7)})", "the displayColor primvar changes the viewer", "the right variant shows the blue cube, not the red one". M599 changes only CI, so the cause is main-side (suspects: F7 - Natron Utility Core's viewer/render changes, or flakiness in when the viewer refreshes after a variant switch). Reproduce on main, decide flaky test vs real regression, fix.

- **GUI check m600_nodes_selection fails, possibly flaky** (user + PM, 2026-11-26, from M599 - Runner Efficiency's gate4): 2 of 51 checks failed: "[spreadsheet] Tab on the Geometry Spreadsheet opens the tab menu" and "[spreadsheet] Tab and GeoTransform from the Geometry Spreadsheet create a GeoTransform". Main-side cause (focus or shortcut routing on the Geometry Spreadsheet panel; check recent shortcut and panel changes on main). Reproduce on main, decide flaky test vs real regression, fix.

- **GUI scripts failing on main** (PM, 2026-11-25): an A/B run on main's own workflow (mainref-gui-ab, main 83241b652, AppImage from run 45653134112) fails the same checks as M599's runs. M599 - Runner Efficiency is not the cause. Needs a fix milestone:
  - `m146_panel_viewer_slot`: Roto/RotoPaint viewer interface and viewer slot hand-off (4 checks). Likely M511 - Viewer Toolbar Fits 1920x1080's combo eliding, unconfirmed.
  - `m275_viewer_widget_editing`: translate/scale snap back after release, a real value change, not timing.
  - `m121_routing_mix`: `[adjustbbox]` Num Pixels 0 leaves the centre empty.
  - `m224_shape_drag`: the script locks onto viewer text. Its fix (e9347fd229) is on M299 - Roto Render Performance's branch and lands with it.

- **Input-data refresh scales badly on long chains** (PM, 2026-11-26, from M299 - Roto Render Performance): `AppManager::clearAllCaches` → `forceComputeInputDependentDataOnAllTrees` recurses about 80 frames of `refreshInputRelatedDataInternal` down a 70-item Merge chain, so `Operators/RotoPaintDirectCompositeTest` takes 9–38 s per case under -j4 (it calls `CacheStress::clearEverything` before every render). M299 runs that entry serially as a stopgap. Profile and make the refresh linear in the graph size; related to the O(N²) upstream walks in the 2026-09-25 render-scaling findings.

- **Shared geometry group selection** (user, 2026-11-25, raised during M600 - Native Geometry UAT Round 2): extract the Group / Group Type logic into one shared component used by every native geometry node, so no node reinvents it or differs from the others in how it presents or applies the rule. GeoUVProject only got a Group Type knob in M600. The component covers:
  - the knobs, labels, tooltips and Guess-from-Group resolution;
  - the rule that blank means every element of the class;
  - mapping a point or primitive selection onto points, vertices or primitives;
  - leaving unselected elements untouched.

  Audit every Geo* node that takes a Group (GeoTransform, GeoUVProject, GeoDisplace, GeoWrangle, …) and move each onto it, with one shared test. When in doubt, match Houdini. Feature: F15 follow-up, or a standalone milestone after F15 lands.

- **VDB grids in the geometry file cache** (PM, 2026-11-25, from the M417 - VDB Volume Primitive review): M403 - Geometry File Cache (in F18) does not serialize `GeoDetail::sharedGrids()`, but M417 (in F22) makes VDB primitives valid. When F18 and F22 meet, whichever lands second must add grid stream I/O to the GeoFileFormat writer and reader. Until then, a cached detail with VDB prims reloads with a dangling `vdbGrid` index and throws "VDB primitive has no grid". Add a round-trip test.

- **Layered document flatten: clipping and group isolation** (PM, 2026-11-25, from the M79 - Layered Document Readers review): when a PSD or KRA has no stored composite, the flattened composite ignores clipping masks and group isolation; only Normal-over is documented. PSD and Krita clip differently, so this is a design task.

- **For-Each loop thread scaling** (PM, 2026-11-25, from the M402 - Geometry Loops bench): 10,000 connectivity pieces cook in 1684 ms on 1 thread and 1404 ms on 4 (1.20x). Profile where the per-piece work serialises (piece extraction, merge, per-iteration setup or a lock), and re-bench on a many-core host.

- **User knob properties still not saved** (PM, 2026-11-25, from the F16 - User Knob Editor review): increments and decimals, Double matrix display, primPathHint, customHTMLText, and per-dimension min/max for Int/Double/Color (one range is saved for all dimensions). They are lost on save/load, copy/paste and Ctrl-drop copy. Parametric min/max is dropped by the copy too.

- **An expression reading another dimension of its own knob never updates** (PM, 2026-11-25, from F16 - User Knob Editor's gate): `size.h = thisNode.size.getValue(0)` keeps its first result when `size.w` changes, because self-reads register no listener (`Engine/PyParameter.cpp:1026` `_addAsDependencyOf`, `Engine/Knob.cpp:3310` `registerExpressionReads`). Pre-existing on main. A fix would register cross-dimension self-reads and keep refusing a dimension reading itself; check cycle handling in `refreshListenersAfterValueChange`.

### 2026-11-27 — change-request — Delegate render tests flake under ctest load
- from: bosley-executor (cat-pm)
- refs: M602
- body: On M602 - 3D Viewer Toolbars gate10 (run 46043776540, fast preset), `USDRenderCyclesMaterialTest` segfaulted on the first attempt and `USDRenderMoonRaySubdivisionTest` timed out on the rerun; neither touches M602's code, and the F36/M609 runs earlier saw `ProgressiveRenderTest` segfault the same way. Also on PR #404 CI (run 46044117803): NatronUtilitySamplingDelegate segfault, ProgressiveRenderTest failure and USDRenderMoonRayLiveTextureTest timeout in one run, all passing on ctest retry. These now cost a ~90 min rerun on most PRs. Proposed milestone "Delegate Test Flakes": reproduce under parallel ctest (shuffle seeds), find the shared cause (delegate teardown, GPU/engine reuse across tests, or timeouts sized for an idle runner) and make them deterministic.

- **SplitOnGapsTest stalls at startup** (PM, 2026-11-26): timed out at 300 s on f18-gate1 (passed on the serial rerun), and the watchdog dumped it "still running 225 s after the process started, phase 'start'" in m496-rep8's ctest leg. The stall is before the test body, so look at the watchdog stacks from rep8's log for what process start waits on (likely shared with other startup-phase stalls under -j4).

- **CyclesDelegate.DrawFilterHidesPrimsAndLights flaked once** (PM, 2026-11-26, m199-gate14): saw `/World/a` still visible after the draw filter hid it; passed on rerun. Watch whether it repeats on main or only on M199's branch (scheduler timing).

### 2026-11-27 — change-request — USDToGeo detail-attribute promotion
- from: bosley-executor (cat-pm)
- refs: M611
- body: M611 - USDToGeo Source Controls keeps constant primvars as detail attributes (the audit's "Detail Attributes promotion — Out for now"). Review of PR #406 found constant instancer primvars then don't reach instance points. Proposed follow-up: the reference set's Promote to Primitive if Different / Primitive / Point / Vertex control on USDToGeo, applied to unpacked prims and point instances alike so they agree.

### 2026-11-27 — change-request — USDToGeo info message opens a dialog
- from: bosley-executor (cat-pm)
- refs: M418
- body: `USDToGeo.cpp` (~:426) posts its info through an info-type persistent message, which is never stored on the node: on a render thread it only reaches the error log, on the main thread it opens a modal dialog that can block a re-render. M418 - VDB Conversion Ops fixed the same problem in VDBFromPolygons/VDBFromParticles by using the node's quiet info message. Small fix: do the same in USDToGeo (and audit other nodes for info-type persistent messages).

- **Pausing at a playback loop wrap leaves the view a frame behind** (PM, 2026-11-26, from M600 - Native Geometry UAT Round 2): when playback is paused just after the scheduler moves the timeline from the last frame back to the first, the first frame's evaluation is aborted, so the timeline shows frame 1 while the 3D view still shows the last frame; seeking to 1 is then a no-op (`TimeLineGui::seek` returns early when the time is unchanged). A pause should leave the view on the timeline's frame (re-render the current frame after an abort).

### 2026-11-27 — change-request — AdjustBBox Num Pixels 0 regression on main
- from: bosley-executor (cat-pm)
- refs: M351
- body: `Tests/gui/m121_routing_mix.py` fails one check on main 6befcdadb7 (release, run against main's AppImage): "[adjustbbox] Num Pixels 0 leaves the region as it was, so the centre is empty again ((255, 0, 0))" — setting AdjustBBox back to 0 pixels no longer restores the region. Seen on M351 - Shader Graph Presentation gates 18-20 too. Proposed small fix milestone: bisect main for the change (likely RoD caching or a recent Merge/blur-family change), fix, and run m121 in PR CI's GUI set so it can't regress unseen.

### 2026-11-27 — change-request — MoonRay subdivision surfaces ignore holes
- from: bosley-executor (cat-pm)
- refs: M554
- body: hdMoonray now drops hole faces from polygon meshes (M554 - Scene Camera For Delegate Renders), but MoonRay's core ignores holes on subdivision surfaces: `OpenSubdivMesh.cc` (~:428) hard-codes `ignoreHoles = true` and `RdlMeshGeometry` has no hole attribute. Fix needs a MoonRay core change in the fork (an RDL hole attribute fed from hdMoonray, honoured by OpenSubdivMesh). Small fork milestone, or fold into the next MoonRay fork bump.

### 2026-11-27 — change-request — F33 template update workflow redesign (user UAT)
- from: bosley-executor (cat-pm), user UAT of F33 - Graph Diff And Merge round 1
- refs: F33, M103, M104, M512
- body: User UAT found design issues to discuss in a side session before testing continues (do not implement yet). Full notes: `.local/UAT_Feedback.md` "F33 - Graph Diff And Merge (UAT round 1, 2026-11-27)".
  1. **Update from template** only re-reads the originally imported file. Intended: supe publishes template vN, artist imports it, both work, supe publishes vN+1, artist updates from vN+1 with a three-way merge (base = vN as imported, theirs = vN+1, mine = artist's graph). Needs a way to pick the new version (and remember the base that was imported).
  2. Picking v002 through the file picker (after moving the template away) added every node again instead of three-way merging — the template identity / base tracking doesn't survive a different file.
  3. **Compare with base:** ghosts are drawn at their absolute base-file positions instead of relative to the surrounding nodes.
  4. **Node moves count as changes:** moving the whole template shouldn't count; moving a node within the template possibly should — needs a rule.
  5. **Probable bug:** importing a second template, changing knobs, then Update from template appears to do nothing.

### 2026-11-27 — change-request — Cycles VDB field changes may not refresh a live volume
- from: bosley-executor (cat-pm)
- refs: M554
- body: In the Cycles fork, `src/hydra/field.cpp` (~:140) marks a single rprim dirty during a scene-index sync, which Hydra rejects ("requires emulation"). A VDB field that changes on a live engine probably won't refresh its volume. M554 - Scene Camera For Delegate Renders fixed the same pattern in mesh.cpp by calling `MarkAllRprimsDirty(DirtyTopology)`. Apply the same fix to field.cpp and add a live-edit volume refresh test (F1 - VDB Volumes area).

### 2026-11-28T02:29:57Z — info (applied 2026-11-27 by bosley-executor: F33 open, Owner and Needs cleared)
- refs: F33
- from: /cat-plan. F33 - Graph Diff And Merge gained two new todo members from the UAT round 1 grill: M646 - Template Node And Versioning and M647 - Template Compare Layout. Per §9b, a shipping Feature with an unfinished member goes back to `open` with `Owner` cleared, and the `response` flag can be cleared because the redesign question is answered (decisions are in both milestone files). UAT round 2 follows the landing of both members.

### 2026-11-27 — change-request — Keep Both Keys is impossible for same-frame keys (user decision)
- from: bosley-executor (cat-pm), user answer to the M104 open question
- refs: M104, F33
- body: **User decision:** when both sides keyed the same knob at the same frame, "Keep Both Keys" makes no sense — two keys can't share a frame — so the option must not be offered there (only Mine / Theirs). M104 - Merge Resolution UI currently moves theirs one frame after mine (or halfway to the next key). Remove that offset rule and the Keep Both choice for same-frame key conflicts; Keep Both stays only where keys are at different frames. Fold into an F33 - Graph Diff And Merge member (M646 or M647) or a small new member, since M104 is done.

### 2026-11-27 — change-request — Roto render: still-frame and edit speedups (M299 follow-up)
- from: bosley-executor (cat-pm)
- refs: M299
- body: M299 - Roto Render Performance shipped below two of its targets (user accepted): 100-shape still UHD later frames 2.2-2.4x vs the 3x target, and knob edits (edit-colour, edit-grade) 1.2-1.4x vs 1.5x. Proposed milestone "Roto Still Frame And Edit Speed": profile the 100-shape still UHD later frame and the edit cases on M299's build (Merge compositing and RGBA conversion were the biggest costs in the M299 profile), cut the next largest cost, re-bench with tools/bench/roto_render_bench.sh on a cloud VM. Also: the roto GUI stroke bench (`tools/bench/gui/run.sh --host --driver roto --ops stroke_5px,stroke_50px,stroke_300px,pen_up`) ran 40+ min with no records on an RTX 3060 VM for both main and M299 — make it finish within the bench budget (likely the 300-node upstream comp build) so stroke latency can be gated.

### 2026-11-27 — change-request — Delegate light-level mismatches outside Cycles (from M365)
- from: bosley-executor (cat-pm)
- refs: M365
- body: Found while matching Cycles light levels to Storm/MoonRay in M365 - Delegate Display Transform (UsdLux used as the reference): (1) MoonRay's *normalized* distant light renders π brighter than UsdLux and Storm (unnormalized all agree) — hdMoonray fork translation; (2) Storm treats a normalized sphere light as a point light, 4× UsdLux; (3) hdCycles doesn't scale the sphere light radius by metersPerUnit, so unnormalized sphere lights are the wrong size in cm stages. Proposed small milestone "Delegate Light Unit Parity": fix each in its fork / Storm path with a per-light-type level test like Tests/Scene/CyclesLightLevels_Test.cpp.

### 2026-11-27 — change-request — Quiet Info Messages: fix Node::postPersistentMessage itself (from M514)
- from: bosley-executor (cat-pm)
- refs: M641, M514
- body: For M641 - Quiet Info Messages: M514 - Utility Raster Mode found the general form of the bug. In the GUI, `Node::postPersistentMessage` does not store info messages (it hands them to `message()`, which pops up on the main thread or logs off it), so any node that clears an earlier warning by posting an info message leaves the stale warning on the node (batch mode stores them, so ctest can't see it). M514 switched USDRender's clean-render path to `setQuietInfoMessage`. Consider fixing `Node::postPersistentMessage` so every caller stores info messages quietly, and verify with a GUI check (warning then clean render clears the warning).

- 2026-11-28 (bosley-executor, found during M649 - On-Graph Merge Resolution): `Node::destroyNode(autoReconnect=true, ...)` ignores `autoReconnect` when the node can be torn down at once (`Engine/NodeMain.cpp:879` calls `doDestroyNodeInternalEnd(false)`), so Python `Effect.destroy()` (autoReconnect defaults True) never bridges the node's input to its outputs unless an undo recording is active. The graph's Delete and the recorded Python delete reconnect correctly via `deactivate(..., reconnect=true)`. Fixing it changes behaviour for GUI scripts that call `destroy()` without a recording — needs a small milestone with a script audit.

- 2026-11-28 (bosley-executor, found in M514's gate18): SchedulerAbortLatency (added by M199 - Remove Legacy Scheduler) segfaults now and then in TearDown. `TearDown()` calls `_viewer->invalidateUiContext()` before `Project::reset()` quits the engine, and the playback scheduler is still preparing a frame: `preparePlaybackFrame` checks `_imp->uiContext` once (Engine/ViewerInstance.cpp ~5184) and `getViewerRoIAndTexture` dereferences it later without a check or lock (~3683, ~3725). Same race in the GUI when a viewer is closed during playback. Fix: read uiContext once under its mutex into a local passed down the prepare path (bail on null), and quit the viewer's engine before invalidating the UI context in the test. Also worth checking why the scheduler still admits frames after stopPlayback() returns.

- 2026-11-28 (bosley-executor, found during M652 - Cycles Shutter Dirtying Without Emulation): node and viewer renders set `request.threads = appPTR->getNCPUsAvailableForEffect()` (Engine/Nodes/Scene/USDRender.cpp ~1338), the pool's *currently free* thread count, and any change makes `followCyclesThreads` drop the live Cycles engine (`dropCyclesEnginesUnlessMadeFor`, HydraRenderImpl.cpp ~1255-1281). So an unchanged scene can rebuild its Cycles session (full re-sync and re-render) just because the pool was busier, which hurts viewer interactivity. Proposal: derive the Cycles thread count from the preference/hardware, not momentary pool load (or follow only upward / in coarse steps).

- 2026-11-28 (bosley-executor, seen in M652's gate4): VolumeRenderCycles.ALiveFieldEditMovesTheVolume once rendered a whole live session with no volume at all (both renders converged; card unoccluded; ~150 ms of volume-sized work per render, no VDB load error), then passed on rerun. Code reading rules out M652's resync index, the thread-count drop and field/volume sync order; likely a load-dependent race older than M652 (octree build / voxel attributes / zero-bounds volume mesh). Next: repeat the test under load with --gtest_repeat and CYCLES_LOGGING_LEVEL=debug to tell an empty octree from missing voxel attributes. A volume must never render without its density.
  - Same family, 2026-11-28 (PR #415 debug CI): CyclesDelegate.DrawFilterHidesPrimsAndLights rendered its *lit* frame black (red 9.9e-06), then passed on rerun — a Cycles frame converging before the light (or the scene) synced. Investigate together with the empty-volume race.

### 2026-11-29 — change-request — Layered read breakout script (from M79)
- refs: M79
- from: bosley-executor (user request at M79 UAT)

New milestone, **Layered Read Breakout**: a script (menu action / Python) that takes a Read of a layered document (PSD and the other formats M79 - Layered Document Readers added) and "breaks it out" into one node per layer — each layer read on its own, with its blend mode, opacity, visibility, mask and offset carried onto merge/grade nodes — and re-assembles them in layer order so the rebuilt tree matches the Read's composite. Acceptance: on the M79 fixtures the re-assembled result matches the composite within tolerance; groups/folders become nested assemblies or backdrops; unsupported blend modes or effects are flagged rather than silently dropped. Like Nuke's PSD breakout, but no Nuke references in code or docs.

### 2026-11-29 — change-request — Tangent-space normal maps decode in the MikkTSpace frame (from M313)
- refs: M313
- from: bosley-executor

New milestone, **MikkTSpace Normal Map Decoding**: Natron's renderer decodes tangent-space normal maps with a per-triangle frame (`Engine/Nodes/Scene/Utility/Kernels/PreviewSurface.slang:249-281`, called at `ShadeSurface.slang:533`), not vertex tangents in the MikkTSpace convention that M313 - USDBakeTextures Node bakes in (and that other tools use). A baked or imported tangent-space map can seam on smooth meshes with skewed UVs in Natron's own renders. Switch the decoder (CPU and GPU kernels, and the Storm/delegate paths if they differ) to per-vertex MikkTSpace tangents (M313 vendors mikktspace into `libs/mikktspace`). Acceptance: a MikkTSpace map baked from a smooth sphere renders seam-free and matches a reference render in another delegate.

### 2026-11-30 — change-request — Knob::setValueAtTime must not crash on a null newKey (from M603)
- refs: M603
- from: bosley-executor

`Knob<T>::setValueAtTime(time, value, view, dimension, reason, KeyFrame* newKey)` only `assert(newKey)`s and then writes through it; debug builds define NDEBUG here, so a caller passing nullptr crashes in `makeKeyFrame`. M603 - Combined Transform Handle hit it twice (scene knob and camera knob setters, fixed locally). Make the parameter optional (write through a local KeyFrame when null), audit the other callers of the six-argument overload, and add a ctest. Small, engine-wide robustness fix.

### 2026-11-30 — change-request — Connected IOR in the Cycles and MoonRay preview-surface paths
- refs: M650
- from: bosley-executor (Codex review r1 on PR #417, deferred)

A UsdPreviewSurface whose `ior` input is connected (e.g. primvar-driven) is still handled wrongly by both pinned delegates: the Cycles fork decides whether to build its refracting graph from the parameter's fallback value rather than the connected value, and hdMoonray skips IOR relationships entirely, so a connected ior of 1 can keep the refractive path or default IOR instead of becoming plain transparency. Needs fork changes in Cycles and openmoonray/hdMoonray plus a refraction test with a connected ior. New small milestone under E9, after M650 - Delegate Preview Surface Refraction.

### 2026-11-30 — change-request — M263 Phase 263.2: keep referenced-names-only, strike the shim tasks
- refs: M263, M266
- from: bosley-executor

M266 - Expression Namespace Spike chose **referenced-names-only** by its rule (uncached shim 1655 ns vs 375 ns per evaluation at N=5000; all six semantics checks pass for every form; table in M266's Decisions). Apply to M263 - Expression Interpreter Overhead: keep M263.P2.T3 (emit the sibling line only for identifiers the expression uses); strike M263.P2.T1 and M263.P2.T2 (native resolver as namespace) with the reason "M266: uncached shim 4.4× slower than referenced-names at N=5000; the native resolver waits for M265 - Native Expression Evaluator". Note the cached shim was within ~130 ns at N=5000, in case the user wants the rule revisited.

### 2026-11-30 — change-request — Connector goldens for geometry kinds and the rendering-colour edge
- refs: M351
- from: bosley-executor (Codex review r1 on PR #421, deferred)

Tests/gui/graph_connector_goldens.py now has a `kind_geometry` case (GeoPrimitive → GeoSubdivide) but no recorded golden yet (record it in the published image with --record-goldens and commit it). The rendering-colour edge state is still uncovered: holding it still for a comparison needs a small C++ test hook on Edge/NodeGui. Small follow-up under F2 - Native Shader Networks or E9.

### 2026-11-30 — change-request — USDBakeTextures follow-ups from review
- refs: M313
- from: bosley-executor (review r1 on PR #422, deferred)

1. A mesh whose material comes from an ancestor's strongerThanDescendants binding keeps that material after a per-mesh bake: our direct binding can't beat it. Fix needs rewriting/excluding that ancestor binding (as already done for collection bindings) or composing a check.
2. Refactor: share the bake abort adapter and threadCount() across MaterialBake / USDBakeTextures / USDTexturePaint via a common header.
Small follow-up milestone under F11 - Texture Painting.

### 2026-11-30 — change-request — Natron Utility CPU path-tracing is very slow in debug builds
- refs: M650
- from: bosley-executor

USDRenderUtilityPreviewRefractionTest renders 32×32 at 64 samples (ray depth 4, refraction depth 4) on the CPU Utility delegate and takes ~60-75 s per render in the debug PR CI build (watchdog shows the time in the wavefront workers' utilityShadeSurface). That's ~1 ms per sample path — worth profiling (debug asserts in hot loops? per-sample allocations?) and, if justified, making the CPU shade path cheaper; the M650 tests were split into one suite each as a stopgap.

### 2026-11-30 — change-request — MoonRay render hangs intermittently in USDRenderMoonRaySubdivisionTest
- refs: M460 (seen in its PR CI), none
- from: bosley-executor

PR #423's debug ctest timed out `USDRenderMoonRaySubdivisionTest.ForcePolygonGatesTheScheme` at 300 s (passed in 13.5 s on ctest's retry). Watchdog stack (run 46433068192, job 141904327349): the test thread waits forever in `RenderThread::runAndWait` ← `HydraRender::render` ← `USDRender::render`, i.e. the hdMoonray/Arras render never signals completion. Likely the same class as the arras orphaned-process / "Waiting for engine" issues fixed earlier (openmoonray d169038). Needs: a bounded wait with a clear error instead of hanging, and finding why the engine sometimes never completes (capture the mcrt/arras logs on timeout). Not caused by M460's deep changes as far as the stack shows (no deep output in that test).

### 2026-11-30 — change-request — SceneWorker::post spawns a thread per call; segfault creating one (same MoonRay subdivision suite)
- refs: F28 (seen in PR #395 CI), none
- from: bosley-executor

Same suite as the MoonRay hang entry above, different symptom: PR #395 (F28 - Colour Warp, unrelated) debug ctest crashed `USDRenderMoonRaySubdivisionTest.MeshResolutionPrimvarOverridesOneMesh` with SIGSEGV in `memset` ← `_dl_allocate_tls_init` ← `std::thread::thread` ← `Natron::SceneWorker::post` ← `USDRender::postSettingsRead` ← `USDRender::getSettingsSummary` ← `outputFormat` ← `getPreferredMetadataAt` ← `refreshAllInputRelatedData` (run 46433071321, job 141954464768; passed on retry). A crash allocating a new thread's TLS points at thread exhaustion: SceneWorker::post appears to start a std::thread per call, and metadata refreshes call it often (and the MoonRay render hang may leave threads parked). **Correction 2026-11-30:** SceneWorker keeps one thread per worker and already coalesces posts (SceneNodeAuthoring.cpp:599); the unguarded std::thread creation (~:640) can throw, and exhaustion would come from many live scene nodes each holding a worker. Fix together with the hang entry: guard thread creation, consider a shared bounded pool instead of a thread per worker, coalesce repeated settings reads, and check for leaked threads after the subdivision suite.

### 2026-11-30 — change-request — Viewer polygon budget: orbit frame rate and Island stall/apply time
- refs: M481
- from: bosley-executor (user: merge M481, follow up)

budget_orbit on a cloud RTX 3090 with the default 20M budget (results .local/vast/runs/cloud-gpu-20261130T153146Z): the city scene (5.6M polys, nothing demoted) orbits at 18 fps; Island (13.8 billion polys counted, 19.9M drawn) stalls 110-127 ms per camera stop, orbits at 10.7 fps, and the budget takes ~9.5 s to apply after a stop. M481's gate wanted ≥30 fps orbit and ≤100 ms stall. New milestone: profile the Storm draw of budgeted scenes (instancing, budget boxes draw cost, whether 20M is a sane default for 30 fps on this class of GPU and on modest GPUs), cut the per-stop main-thread stall below 100 ms, and bring the apply time down (the remaining O(scene) paths noted in M481's Decisions: held-box rebuild, applyBudget at a stop, SceneGraphModel::refresh per chunk). Re-run budget_orbit (build/vast-logs/m481-orbit.sh) as its gate.

### 2026-12-01T12:30:00Z — answer — M21 - Deep Tier-2 Nodes node list
- refs: M21
- from: natron-executor-4 (user answer, 2026-12-01)

Answers the `# Open questions` item on M21 - Deep Tier-2 Nodes. The user chose all four candidates — DeepGrade (DeepCGrade-alike), position and normal mattes, DeepSlice, and the DeepHoldout variants — and added "full DeepC parity": the node list is the whole DeepC set, not a subset. Amend `PLAN/DESIGN/2026-09-05-deep-and-3d-native-extensions.md` with that list, then elaborate M21 (full DeepC parity is likely more than one milestone; split into further F23 - Deep Nodes members as needed, with a params→knob audit per ported node).

### 2026-11-30 — change-request — USDRender spec-AOV self-deadlock (USDRenderNodeTest "flake")
- refs: M650 (found in its PR CI), none
- from: bosley-executor

Not a flake: a real re-entrant deadlock in main's USDRender. PR #417's debug ctest timed out in `USDRenderNodeTest.MetadataNamesInstancerPrototypesAndSkipsGuides` (passed on retry). The watchdog stack (run 46375451191, job 141706420696) shows the main thread blocked forever in `std::mutex::lock` inside `USDRender::clearSpecAovs()`, reached as: `USDRender::specAovs()` (holds the spec-AOV mutex) → `EffectInstance::getHash()` → `Node::getContentHash()` → `refreshDirtyHashes()` → `recomputeHashIfDirty()` → `USDRender::onNodeHashChanged()` → `clearSpecAovs()` → lock the same non-recursive mutex. Path: `Node::connectInput` → `refreshAllInputRelatedData` → `registerProducedLayers` → `getComponentsNeededAndProduced`. It only fires when the node hash is dirty at the moment specAovs reads it, hence intermittent; the GUI can hit it the same way (connecting an input to a USDRender) and hang. Fix: read the hash before taking the lock (or invalidate without locking from the hash callback, e.g. a generation counter), and add a regression test that connects an input while the hash is dirty. **Update 2026-11-30: fixed on M650's branch (91a80c5e5b, user decision) — drop this entry once M650 merges.** Small bug-fix milestone under the render/USD epic; also the "USDRenderNodeTest segfault in the legacy leg" noted in M423's Decisions (2026-11-20) may be related.
- Dropped 2026-12-01: fixed by M650, now merged.

### 2026-12-01T03:45:00Z — change-request — Cycles engine construction segfaults intermittently in debug ctest
- refs: none
- from: bosley-executor-2 (seen on PR CI for M362 - Geometry Operators II and M413 - Geometry Modeling Ops; neither touches Hydra)

`ProgressiveRenderTest.ThePrimsSettingsAreTheEnginesAndTheCapAppliesOverThem` and `CyclesLightLevels.MatchedLevelsAgreeWithStormAndMoonRay` segfault inside `UsdImagingGLEngine::_CreateSceneIndexChainAndRenderer` (libusd_usdImagingGL +0x2d198) when a Cycles engine is built (`Engine/Nodes/Scene/HydraRenderImpl.cpp` `newEngine` ~841–879, inside `CyclesAovs::withSubdivision`/`withThreadBudget`'s task arena). Intermittent: passes on some runs of the same tree. Appeared after main's M650 - Delegate Preview Surface Refraction moved `NATRON_CYCLES_COMMIT` (e3ee3dca → f8b0523f, new dev image). Candidate race: Natron's scene-index registrations (`std::call_once` in CyclesAovs.cpp:609, MoonRayAovs.cpp:149, LiveTextureSceneIndex.cpp:472, SceneDrawFilter.cpp:359, StormTextureBudget.cpp:808, StormPtexBindingFilter.cpp:356, StormAddedPrimDedupe.cpp:133, and `SceneDrawFilter::registerForAllRenderers()` at HydraRenderImpl.cpp:852) can run while another thread builds an engine reading the unlocked `HdSceneIndexPluginRegistry`. Suggested milestone: symbolise +0x2d198 against the image's usdImagingGL (addr2line), hoist every scene-index registration into one process-start init, and repeat-test the two cases on the new image.
- Applied 2026-12-01 → M696 / M697 (bosley-executor-2).

### 2026-12-01T06:00:00Z — change-request — Viewer renders after the UI context is gone; scheduler start window
- refs: M514
- from: bosley-executor (found fixing SchedulerAbortLatency on M514)

1. `ViewerInstance.cpp` has about 25 unguarded `_imp->uiContext->` uses that assume the UI context outlives renders. A render still preparing a frame when the context is cleared, for example at teardown, dereferences null and segfaults. Guard these, or stop renders before the context goes.
2. `GenericSchedulerThread::run()` has a small window between taking a queued task and marking itself active. A stop arriving in that window sees "not working" and is missed. Mark the thread active under `enqueuedTasksMutex`. M514 fixed the larger race, where a restart queued during an abort survived a stop.
- Applied (item 2 only) → M697.P1.T4, 2026-12-01.

### 2026-12-01T15:10:00Z — change-request — Flaky NatronUtilityRaster.PassesBatchedIntoOneSubmissionDrawWhatPassesWaitedForDraw
- refs: M514
- from: bosley-executor-2 (seen in M414 - Geometry Advanced Modeling's PR CI, run 46647441837; unrelated to the diff)

`Tests/Scene/NatronUtilityRaster_Test.cpp:2080` (from M514 - Utility Raster Mode): `executor.batchesJoined()` stayed at 5 when it should have increased, under the `interactive` trace. The test depends on timing: passes only join a batch if they arrive while one is open, and a loaded llvmpipe runner (the same job's watchdog showed a 225 s pipeline compile) can miss that window. Make the join deterministic, for example by holding the batch open with a test hook until the waiting passes are queued. Don't just retry it.
- Applied 2026-12-01 → M696 / M697 (bosley-executor-2).

### 2026-12-01T15:10:00Z — change-request — Flaky USDRenderNodeTest.ACameraOnlyEditFindsTheSettingsSummaryWithoutEvaluatingTheScene
- refs: M650, M365
- from: bosley-executor-2 (seen in M416 - Geometry Deformers And Time's PR CI, run 46656182588; failed again on ctest's rerun in the same job; passed in M414's run; M416 touches nothing under USD)

`Tests/Scene/USDRender_Test.cpp:1037-1038`: `settingsSummaryEvaluationCount()` was 28 against an expected 27, and `settingsSummaryReadCount()` was 19 against 18. A stray evaluation counts toward the totals, probably a background or secondary-thread evaluation (or a previous test's late work) landing between the baseline and the check. Find where the extra evaluation comes from. Then either make the test wait for the node to be idle before taking the baseline, or count only the evaluations that the edit caused.
- Applied 2026-12-01 → M696 / M697 (bosley-executor-2).

### 2026-12-01T15:15:00Z — change-request — Intermittent USDRenderStormTest and NatronUtilityCancelLatency failures
- refs: F21 member gates (M362, M413, M414, M416)
- from: bosley-executor-2

Two more tests failed now and then in F21 member gates' debug ctest, unrelated to the diffs, and passed on rerun. They are not in the Cycles engine-construction entry above:
- `USDRenderStormTest` crashed during a Hydra render. It may share the root cause with the engine-construction segfault; check that entry's fix against it first.
- `NatronUtilityCancelLatency` missed its cancel-latency bound on a loaded runner, the same pattern as `SchedulerAbortLatency`. Make the bound deterministic, for example by measuring the time from cancel to the next check rather than wall time, or by giving debug CI a calibrated margin.
- Applied 2026-12-01 → M696 / M697 (bosley-executor-2).

### 2026-12-01T18:30:00Z — change-request — Viewer never blocks paint on an engine build
- refs: M696
- from: bosley-executor-2 (user decision 2026-12-01 on M696 - Cycles Engine Construction Race, review round 1)

M696 serialises every `UsdImagingGLEngine` construction and destruction under one process-wide lock (`EngineLifecycle`), because USD's per-engine tracker and HfPluginRegistry's reference counts are unlocked. A Cycles or MoonRay delegate's destructor, which ends its session, runs under that lock. So the 3D viewer's engine build (`SceneViewport` `ensureEngine` on its render thread) can wait behind another thread's Cycles teardown, and the GUI paint waits on that render thread.

New milestone, E14: build the viewport engine without blocking paint. Do the build asynchronously, keep showing the last frame (or an empty viewport) until the engine is ready, and have paint never wait on a thread that may hold or wait for the lifecycle lock. Add a test that holds the lifecycle lock from another thread and checks that the viewer still paints within a frame budget. Depends on M696.
- applied: 2026-12-01 by bosley-executor-2 as M699

### 2026-12-01T19:00:00Z — change-request — Non-viewer abort can miss a task being taken
- refs: M697
- from: bosley-executor-2 (M697 - Render Test Determinism review round 1; the fix was declined as out of scope)

`RenderEngine::abortRenderingInternal` (`Engine/OutputSchedulerThread.cpp` ~3091) calls `scheduler->isWorking()` and then `abortThreadedTask()`. If the scheduler thread takes a queued task between those two calls, the abort sees Idle and that task renders unaborted. Closing the gap with `dropPendingTasks(&working)` would also drop the renders queued behind a failed or aborted render on the same writer. Decide which behaviour is intended for writers (render queue, failure path), then fix it atomically with a test. `GenericSchedulerThread::dropPendingTasks(bool* working)` and the stop-window test hooks from M697 make this testable. Small, E14.
- applied: 2026-12-01 by bosley-executor-2 as M698

### 2026-12-02T06:30:00Z — change-request — NatronUtilityRaster suite times out on llvmpipe shader compiles
- refs: M514, M697
- from: bosley-executor-2 (M672 - Null-Safe Knob Keyframe Setter, PR CI run 46801361309)

ctest 828 `NatronUtilityRaster` hit its 300 s timeout in PR CI's debug Test leg. The watchdog stack shows the main thread inside `lvp_CreateComputePipelines` → `nir_opt_loop_unroll` (called from `gpu::GpuKernel::createPipeline` via `WavefrontGpu` in `expectUntracedMatchesTraced`). The test was still progressing, not deadlocked: `AnUnlitCardAndCubeDrawUntracedAsTraced` passed after 42 s, and the next test after 21 s. With 26 tests in one ctest entry, a slow runner pushes the whole suite past 300 s. Fix options: split the suite into several ctest entries (as Passes/Support/Fallback already are), raise its TIMEOUT, or share a pipeline cache across the suite's WavefrontGpu instances so each kernel compiles once. Unrelated to M672's change.
- applied: 2026-12-02 by bosley-executor-2 → M700 - CI Test Determinism II

### 2026-12-01T21:40:00Z — change-request — Flaky USDRender camera-only-edit test
- refs: none
- from: natron-executor-4 (seen on M21 - Deep Tier-2 Nodes and M624 - Native Geometry Viewer Cutover gates, 2026-12-01)

`USDRenderNodeTest.ACameraOnlyEditFindsTheSettingsSummaryWithoutEvaluatingTheScene` (Tests/Scene/USDRender_Test.cpp:1037-1038) failed on two unrelated lanes' remote gates today and passed on ctest's rerun each time; the failing run also logged "The file's meters per unit is 0.01; the project's is 1. Match Project Units converts it." (Persistent variant). Small bug-fix milestone under the render/USD epic: find the ordering/state dependency and make it deterministic.


Update (bosley-executor-2, 2026-12-02): M697 - Render Test Determinism added a scene-worker settle (`SceneWorker::waitAllIdle`) to the camera-only test, and that test hasn't failed since. A sibling still flakes the same way: `USDRenderNodeTest.ASettingsScopeWithAFileIsEvaluatedOncePerFrame` (`USDRender_Test.cpp:1102`) gave 34 evaluations against 33 expected on the M698 gate (run 46797345929), again with the meters-per-unit message, and passed on rerun. Give every settings-summary counting test in that file the same settle before its baseline and before its check.
- applied: 2026-12-02 by bosley-executor-2 → M700 - CI Test Determinism II

### 2026-12-02T03:00:00Z — change-request — A dimension reading two dimensions of one knob refreshes on only one
- refs: M638
- from: bosley-executor-2 (M638 - Self-Dimension Expression Listeners, review round 1 fixer)

`ListenerDim` holds one `targetDim`/`targetView` per listening dimension, so when an expression reads two dimensions of the same knob, for example `color.b = color.r + color.g` or `x = other.size.getValue(0) * other.size.getValue(1)`, the last registration replaces the first. A change to the other dimension then doesn't refresh the expression. This predates M638 for cross-knob reads, and M638 makes it reachable for self-reads too. Store a set of (dimension, view) targets per listener and refresh on any of them, with a test for both cases. Small, E14.
- applied: 2026-12-02 by bosley-executor-2 → M701 - Multi-Dimension Expression Listeners

### 2026-12-02T01:30:00Z — change-request — Utility renderer stop latency over 500 ms under load
- refs: M697
- from: bosley-executor-2 (seen in the M672 - Null-Safe Knob Keyframe Setter gate, run 46781067111; passed on ctest's rerun)

`Backends/NatronUtilityCancelLatency` (`Tests/Scene/NatronUtilityCancel_Test.cpp:547`) failed with the renderer's own measured stop latency (`kUtilityStatStopLatencyMs`, added by M697 - Render Test Determinism) at 509 ms against the 500 ms bound. That number already excludes scheduling delay, so on a loaded runner the Utility renderer really took over 500 ms between the stop request and the stopped frame returning. Find which stage doesn't check for a stop often enough (a long pass, a BVH build, a GPU wait), and make it check. Don't raise the bound. Small, E19 or E2.
- applied: 2026-12-02 by bosley-executor-2 → M702 - Utility Renderer Stop Latency

### 2026-12-02T00:30:00Z — change-request — Cancel before the writer takes its render
- refs: M698
- from: bosley-executor-2 (M698 - Writer Abort Atomicity)

A writer cancel (progress panel, node abort) that lands after `GenericSchedulerThread::startTask` queues a render but before the scheduler thread takes it doesn't abort that render: `abortThreadedTaskIfWorking` sees the thread idle, and the render then runs in full. Abort the head task not yet taken, so it never starts. Renders queued behind it by the writer's own queue must still run, because they advance through `notifyRenderFinished`. The M697/M698 stop-window hooks make it testable. Small, E14.
- applied: 2026-12-02 by bosley-executor-2 → M703 - Writer Cancel Before Start

### 2026-12-01T03:30:00Z — change-request — Python Effect methods crash on a deleted node
- refs: M516
- from: bosley-executor (found in M516 - Port Groups And Folding's GUI tests)

`Effect::getScriptName()` (`Engine/PyNode.cpp`) dereferences `getInternalNode()` without a null check. The handle keeps only a weak pointer (`NodeWPtr _node`), so calling it on a node deleted by `app.resetProject()` or a project load segfaults Natron (null read at 0x28) instead of raising a Python error. Other `Effect` and `Param` methods likely share the pattern. Every Python binding that resolves the internal node should raise a clear Python exception when the node is gone (see the Shiboken ownership note: return through typesystem inject-code so the error isn't swallowed). Add a test that resets the project and calls methods on a stale handle. Small; any E1 or Python-API milestone, or its own.
- applied: 2026-12-02 by bosley-executor-2 → M704

### 2026-12-01T05:00:00Z — change-request — Geometry file reader doesn't validate packed-detail references
- refs: M634
- from: bosley-executor (M634 - VDB Grids In Geometry Cache review)

The GeoFileFormat reader now validates `vdbGrid` references (M634), but packed-detail references (`kGeoPackedDetailAttr`) are still unchecked. They predate M634. A corrupt file with an out-of-range or wrong-typed packed-detail index can load into a detail that later fails or misbehaves. Validate them on read the way `checkGridRefs` does: missing, wrong type, or out of range raises GeoFileError naming the record. Add corruption tests. Small; any geometry-format milestone.
- applied: 2026-12-02 by bosley-executor-2 → M705

### 2026-12-01T10:30:00Z — change-request — Flaky VolumeRenderCycles.TheStageRateScalesTheVelocity
- refs: M652, F1
- from: bosley-executor (seen in M348 - Volume Viewer Support's release gate, run 46615902695; passed on ctest's rerun)

`Tests/Scene/VolumeRender_Test.cpp:685` (from M652 - Cycles Shutter Dirtying Without Emulation, on F1): `darkened48Same` came out 4.7e-05 against an expected ~0.081, so the "same seconds at 48 fps blur" render didn't blur at all once. Probably a stale or undirtied Cycles render, or a race in velocity or shutter dirtying. Make it deterministic before F1 ships: find out why one render occasionally comes back unblurred. Don't just loosen the check.
- applied: 2026-12-02 by bosley-executor-2 → M706

### 2026-12-02T04:30:00Z — change-request — m172 GUI script: a floated 2D viewer's host overlay captures blank
- refs: M172
- from: bosley-executor-2 (seen on M699 - Non-Blocking Viewport Engine Build's gates, then reproduced without M699 on the F21 build, run 46806367451)

`Tests/gui/m172_gl_context_loss.py` fails twice, deterministically: `[host-overlay] floated` and `floated-twice` measure 0 text pixels (docked 1496, need 448), and results.txt notes "could not save .../m172-host-overlay-floated.png". Both `widget.grab()` and the screen-grab fallback returned null for the floated 2D `ViewerGL`, so either the floated viewer is zero-size or uninitialised when captured, or it really stops drawing. It reproduces on main's code, with no M699. Find whether the viewer or the script is wrong; viewer and float changes since M172 (M514, F28, M481, F29) are suspects. Small, E10 or E2.
- applied: 2026-12-02 by bosley-executor-2 → M707

### 2026-12-01T06:00:00Z — change-request — Viewer renders after the UI context is gone
- refs: M514
- from: bosley-executor (found fixing SchedulerAbortLatency on M514)

1. `ViewerInstance.cpp` has about 25 unguarded `_imp->uiContext->` uses that assume the UI context outlives renders. A render still preparing a frame when the context is cleared, for example at teardown, dereferences null and segfaults. Guard these, or stop renders before the context goes.
(Item 2, the scheduler start window, moved to M697.P1.T4.)
- applied: 2026-12-02 by bosley-executor-2 → M708

### 2026-12-02T14:00:00Z — change-request — Non-blocking viewer close in unthreaded render mode
- refs: M699
- from: bosley-executor-2 (user decision 2026-12-02 on M699 - Non-Blocking Viewport Engine Build)

In unthreaded render mode, closing a 3D viewer or losing its GL context still waits on the GUI thread while the Storm engine is torn down (`EngineLifecycle` section taken on the GUI thread in SceneViewport's close/context-loss paths). Threaded mode never blocks since M699. Make close and context loss non-blocking in unthreaded mode too: retire the engine and destroy it later (the next idle tick or a worker that can bind the shared context), with a GUI script that closes a viewer mid-build and checks the event loop stays responsive. Small/medium, E14.
- applied: 2026-12-02 by bosley-executor-2 → M709

### 2026-12-01T16:05:29Z — change-request
- refs: M430
- Follow-up found in M430 - Viewer 2D/3D Switch: in a narrow 3D viewer pane (~200 px), the top-right "Updating scene" stale cue (SceneStaleCueOverlay, placed by SceneViewport::placeStaleCue) draws over the left-aligned HUD mode line. This predates M430; the cue came from M481 - Viewer Polygon Budgets. Fix: move the cue below the HUD block, or clip it to the free width. Small; no Feature.
- applied: 2026-12-02 by bosley-executor-2 → M710

### 2026-12-02T19:00:00Z — change-request — Flaky ProgressiveRenderTest.AMoonRayRenderShowsItsImagesBetweenSampleCounts
- refs: M678
- from: bosley-executor-2 (seen on M708 - Viewer Renders Without UI Context's gate 2, run 46926635545; passed on ctest's rerun)

`Tests/Scene/ProgressiveRender_Test.cpp:2462`: `waitUntil(sameCount() >= kFrames, "three frames of one sample count")` timed out after 120 s (also a failure at :618). The MoonRay progressive render never published three frames at one sample count. Possibly the same MoonRay stall as M678 - MoonRay Hang And SceneWorker Threads; fold it in there or fix on its own. Don't loosen the wait. Diagnosis (2026-12-02, also seen in M708 PR CI run 46951160064): not a stall — the render ends `converged 1, samples 2 of 2, restarts 1, frames 3, error ''`. MoonRay publishes at most 12 frames/s (`MoonRaySettings.cpp:222`) and the 32x32, 2-thread render can converge before a third frame at one sample count (`moonRaySamplesOf` reads 1 until done). Fix in the test: make the render reliably outlast three frame intervals (larger image or a higher `maxFps` in the test settings), not a longer wait.
- applied: 2026-12-02 by bosley-executor-2 → M711

### 2026-12-02T18:00:00Z — change-request — Scheduler task stranded when an abort lands as the thread goes idle
- refs: M703
- from: bosley-executor-2 (found fixing M703 - Writer Cancel Before Start review round 1)

In `GenericSchedulerThread::run()`, an abort can land after the thread has decided to go idle but before it writes the idle state. A task queued in that window goes into `queuedTaskWhileProcessingAbort`, and the next reset only moves that queue back when the state is Aborted, so the task is stranded until a later abort moves it (a writer render that never starts). Pre-existing; make the idle transition and the abort-queue hand-back atomic, with a stop-window test. Small, E14.
- applied: 2026-12-02 by /cat-plan → M712

### 2026-11-30T00:00:00Z — change-request — Kernel language dict attributes
- refs: none
- from: bosley-executor-2 (M362 - Geometry Operators II, user decision 2026-11-30: `d@` stays out of M362)

New milestone, E9 - USD And 3D: "Kernel Dict Attributes". Give the kernel language a dict type: `d@name` reads/writes of dict attributes (`eGeoStorageDict`, added by M362 - Geometry Operators II), plus core dict functions (keys, has, get/set by key, typed getters). Today kernels refuse to read a dict, naming the attribute, and untouched dicts pass through. Dict programs are CPU-only under M408 - Kernel Language GPU Backend. Depends on M362.
- applied: 2026-12-02 by /cat-plan → M713

### 2026-11-30T23:30:00Z — change-request — Packed geometry drops Bezier curves on USD export
- refs: none
- from: bosley-executor-2 (found while merging F21 - Geometry Operators into M362 - Geometry Operators II)

On `feature/f21-geometry-operators` (from M420 - Spline Curve Primitive), when `Engine/Nodes/Geometry/GeoUsdConvert.cpp` unpacks packed geometry for export, Bezier primitives inside the packed detail are dropped with the "Packed USD primitives ... dropped" warning, which names the wrong primitive type. Bezier curves inside packed geometry should export as bezier `BasisCurves` like top-level ones (or convert with an accurate message). Small fix; best landed before F21 ships, e.g. as a task in a remaining F21 member such as M413 - Geometry Modeling Ops, or a small new member.
- applied: 2026-12-02 by /cat-plan → M714

### 2026-11-30T23:59:00Z — change-request — Cheaper motion blur for Utility raster mode
- refs: M514
- from: bosley-executor (M514 - Utility Raster Mode UAT, user 2026-11-30: approved as-is, motion blur as a follow-up; approach chosen by the user 2026-11-30)

New milestone, E19: "Utility Raster Motion Blur". Utility raster mode's motion blur renders one full pass per time sample, so cost is linear in samples. It is fine at 1 sample and slow at the 32 that fast-moving objects need. The blur must be done in the shader so overlapping edges are correct, not as a post effect.

- **Lead option (user): stochastic rasterization.** Draw each moving triangle once as its swept hull over the shutter. Give each pixel sub-sample its own time, using sample-rate shading at 8× or 16× MSAA, so 32 samples take 2–4 passes over moving prims only. The fragment shader tests coverage and computes depth and attributes at that sample's time, so the depth test resolves overlaps per sample. Static prims draw once as usual. Add per-object sample counts by screen-space velocity.
  - References: Akenine-Möller et al. 2007, "Stochastic Rasterization using Time-Continuous Triangles"; McGuire et al. 2010, "Real-Time Stochastic Rasterization on Conventional GPU Architectures".
- **Worth exploring (user): analytic time coverage.** Compute the exact time interval each triangle covers each pixel, keep the intervals in per-pixel lists in the style of order-independent transparency, and resolve visibility by depth over time. This could be exact and free of noise, but per-pixel memory is unbounded and the resolve is complex.
  - Reference: Gribel et al. 2011, "Analytical Motion Blur Rasterization with Compression".
- Out of scope: post-process velocity blur, which cannot get overlaps right. Ray-traced time belongs to the GPU path tracer, not this mode.

Measure quality against 32-sample ground truth, and cost, before committing to an approach. Depends on M514.
- applied: 2026-12-02 by /cat-plan → M715

### 2026-11-30T23:59:30Z — change-request — Shader Parameter Node
- refs: M621, M352
- from: bosley-executor (M621 - Shader Constant Nodes Decision, user 2026-11-30)

New milestone in F2 - Native Shader Networks, E9: "Shader Parameter Node". A typed Parameter node (float, int, bool, vector, colour, string) for shader networks, authored as a `UsdShadeMaterial` interface input (`inputs:<name>`). Each wired shader input, in any renderer's network, connects to that input. The value is animatable as time samples. A "Show on builder panel" toggle exposes it on the USDMaterialBuilder, sharing M352.P2.T2's promotion path. It declares every shader target and authors nothing renderer-specific. It stays a separate registration from M482 - Geometry VOP Node's kernel Parameter. Start with a Hydra spike confirming that Storm, hdCycles and hdMoonRay resolve interface-input connections. Depends on M352.
- applied: 2026-12-02 by /cat-plan → M716

### 2026-12-01T11:54:32Z — change-request
- refs: M561
- Deferred from M561 - Live Session Personal Viewers review (PR #439, round 1): two personal viewers can be placed on the same spot when two users join within one round trip, because each client computes placement from its own view of the graph. Finding: Engine/LiveSession/SessionPersonalViewer.cpp:170 — Personal-viewer placement is computed independently from each client's snapshot. Two clients joining before either creation reaches the other both place their viewers beside the same right-most viewer; the host accepts both recorded positions, leaving overlapping personal viewers.. Fix options: the host rewrites accepted CreateNode positions for personal viewers, or the host creates clients' viewers (contradicts the M561 decision that clients find or create their own). Small follow-up under F5 - Live Sessions V1.
- applied: 2026-12-02 by /cat-plan → M717

### 2026-12-01T13:41:35Z — change-request
- refs: M314
- Follow-up from M314 - Paint-Through Inputs gate: Tests/gui/m314_paint_through.py waits for a Camera-mode sweep to land by watching bakeGeneration stay unchanged for 5 s (a heuristic; queued strokes replay over many bakes). Expose a deterministic paint-idle signal from USDTexturePaint (e.g. a viewport/Python property "no strokes pending, no bake in flight") and switch the GUI scripts (m314, m53, m315) to wait on it. Small, under F11 - Texture Painting.
- applied: 2026-12-02 by /cat-plan → M718

### 2026-12-01T14:06:19Z — change-request
- refs: M314
- Follow-up from M314 - Paint-Through Inputs: in USDTexturePaint::enqueueDirectPaint a failed or cancelled Direct paint (ok == false) does not reschedule the catch-up, so strokes replayed during it wait for the next significant evaluate. Reschedule the catch-up on failure/cancel, with a test. Small, under F11 - Texture Painting.
- applied: 2026-12-02 by /cat-plan → M718

### 2026-12-01T23:40:00Z — change-request — USDGeoModify GUI script drives the GeoTransform handle
- refs: none
- from: natron-executor-4 (deferred from M612 - USDGeoModify Node review round 1, PR #463)

Once F40 - 3D Viewer Tools (with M604 - GeoTransform Viewer Handles) and F42 - Geometry USD Bridge Controls are both on main, change `Tests/gui/m612_usdgeomodify.py` to move the inner GeoTransform by dragging its viewer handle (model on `m604_geo_handles.py`) instead of setting translate through the knob, keeping the knob check. Small follow-up task; depends on F40 and F42 landing.
- applied: 2026-12-02 by /cat-plan → M719

### 2026-12-01T23:30:00Z — change-request — USDVolume Level-Set Isosurface Display

New milestone in F22 - Native VDB (after F1 lands on main): level-set fields read by USDVolume (and any UsdVolVolume whose OpenVDBAsset `fieldClass` is `levelSet`) display in the viewer as an isosurface mesh, the same mesher, cache and async path F22 adds for native VDB prims. Needs a viewer-side loader for the field's grid (from `filePath` + `fieldName`, honouring time-sampled paths for sequences). Viewer-only; renders unchanged. User decision 2026-12-01 ("Isosurface mesh").
- applied: 2026-12-02 by /cat-plan → M720

### 2026-12-02T17:10:00Z — bug — Remote Build Dispatch Lookup Gives Up Too Early

`tools/ci/remote/build.sh` waits a hard-coded 300 s (`FIND_TIMEOUT_SECS`, line 109) for the dispatched remote-build.yml run to appear. On 2026-12-02 under load, three dispatches (F22 #518cffd6, #ec320bd1; M354 #edf17761) appeared 5–6 min later and ran, but build.sh had already exited "no run with token … appeared", so the gate reported failure with stale local results and a relaunch started a duplicate run. Fix: make the wait longer (e.g. 900 s) and overridable by env, and on timeout print the token so the run can be adopted; ideally a `--attach <run-id>` mode that collects an existing run's ctest/GUI/goldens results.
- applied: 2026-12-02 by /cat-plan → M721


### 2026-12-03T13:30:00Z — change-request
- refs: M440
- M440 - MaterialX Translation Core's P1 approach says the translator is "an `HdMaterialFilteringSceneIndexBase` subclass". M439 - MaterialX Translation Spike's review showed that can't work in USD 26.08: that base returns null without calling the filter when the input lacks the requested context, passes `GetNames()` through, and its prim/notice methods are `final`, so it can never create the `cycles`/`moonray` context. The spike's working remap came from an `HdSingleInputFilteringSceneIndexBase` that wraps the material container. Update M440.P1 to the corrected class in the design note (`Engine/Nodes/Scene/docs/materialx-translation.md`, branch `milestone/m439-materialx-translation-spike` at 8e3571cd70, merging into `feature/f26-materialx-rendering`): `MtlxSceneIndex`, an `HdSingleInputFilteringSceneIndexBase`. It adds the backend context when `mtlx` is present, returns the input's own backend context if one exists (native wins) and otherwise translates `mtlx`, dirties `material/<backend>` when `material/mtlx` is dirtied, and caches per prim path and backend. Add its `MtlxSceneIndex_Test` line.

### 2026-12-03T20:00:00Z — change-request — Flaky USDRenderRendererTest renderer selection
- refs: M724
- from: bosley-executor-2 (seen twice on 2026-12-03, both passing on rerun)

`USDRenderRendererTest` picks the wrong renderer intermittently: M725's PR CI run 47087314999 failed `TheRendererKnobBeatsThePrimWhichBeatsStorm` (got `HdStormRendererPlugin`, expected the test stub) and M705's gate failed `SceneDefaultFallsBackToNatronUtilityThenStorm` (`Tests/Scene/USDRender_Test.cpp:1502`, got `HdNatronUtilityRendererPlugin`, expected Storm). Neither milestone touched renderer selection; both appeared after M724 - USDRender Settings Summary Race landed on main. Likely a race between the settings-summary/renderer resolution and the test's read (a stale or not-yet-refreshed active renderer). Find and fix the cause; don't loosen the checks. Small, E9.
- applied: 2026-12-04 by bosley-executor-2 → M746

### 2026-12-03T23:30:00Z — change-request
- refs: none
- Flaky test on main (priority, affects every gate): `USDRenderRendererTest.SceneDefaultFallsBackToNatronUtilityThenStorm` (Tests/Scene/USDRender_Test.cpp ~:1502, added by M285 - Utility Renderer AOVs, PR #513) fails under parallel ctest load — with Natron Utility forced unavailable it still reads `HdNatronUtilityRendererPlugin` — and passes on the serial rerun (seen in M286's gate run 47212644685). Likely the forced-unavailable flag (`RenderDelegates::setUtilityUnavailableForFallback`) races the node's cached settings summary or a settings-worker read, so the resolved renderer is read before/after the toggle lands. Fix the test to settle the settings worker after toggling (or read the fallback directly), and check the production path re-resolves when availability changes. Found by natron-executor-5.

### 2026-12-03T21:30:00Z — change-request — Rotate traced shift and rim between anamorphic grid points
- refs: M476
- from: natron-executor-6 (M476 - Traced Anamorphic Bokeh, PR #521 review round 1)

When the 2D anamorphic field table blends between grid points, `toFrame` rotates the kernel but not the decentre shift or the rim centre, which are scalar today. Carry a vector shift and a 2D rim centre through `LensTable`, `BokehKernel` and `TracedLens`, rotate them with the kernel, and add an off-axis test comparing a blended lookup with a directly traced point. Small to medium, E24, F13 - ZDefocus Rework.

### 2026-12-03T17:30:00Z — change-request
- refs: none
- `Engine/Nodes/Time/docs/FrameHold.md` (on main) carries a "Port audit (every OFX and Nuke control)" table naming Nuke and its knob defaults, which node docs must never do (parity audits belong in reports). Move the audit out of the shipped docs and keep only the user-facing knob descriptions. Spotted while M435 - Overlays Deform Through Warps added an overlay section to that page (natron-executor-5).

### 2026-12-03T14:00:00Z — change-request — TimeWarp and Retime on geometry
- refs: M726
- from: bosley-executor-2 (F21 - Geometry Operators UAT, user decision 2026-12-03: hybrid time nodes)

New Feature, E9: TimeWarp and Retime (and the other `TimeSampledEffect` nodes where it makes sense) accept geometry and VDB. Nearest/single-sample results route like M726; Blend/Box need a geometry frame blend — interpolate P and other attributes between two frames when topology matches, fall back to Nearest when it changes; rescale velocity by speed; watch sub-frame cook cost. `TimeSampledEffect` (`Engine/Nodes/Time/TimeSampledEffect.h` ~84–140) is image-only and FINAL today. Size M.

### 2026-12-03T14:00:01Z — change-request — USD time remapping for the time nodes
- refs: M726
- from: bosley-executor-2 (F21 - Geometry Operators UAT, user decision 2026-12-03)

New Feature, E9: FrameHold, TimeOffset, TimeWarp and Retime on scenes. Author the time change into the scene so the viewer, Hydra and USDWrite all see it: TimeOffset / linear Retime as an `SdfLayerOffset` (offset, scale) on the upstream layers; FrameHold (scale 0) and TimeWarp curves via value clips or baked samples. Needs per-layer offsets in `ScenePayload` (flat stack today, `SceneOps.cpp` ~785), SceneStage and the query pool, and USDWrite. Until then M726 refuses scene inputs. Size L.

### 2026-12-03T14:00:00Z — change-request
- refs: none
- New milestone candidate, "Render Settings Without A Camera": a render settings prim (or RenderProduct) that names no camera makes `UsdRenderComputeSpec` drop the product and all its RenderVars, so USDRender (e.g. on Scene Default with no USDRenderSettings node) silently produces no AOVs; the only sign is USD's "Could not find camera <> for the render product" runtime error. Decide the behaviour (warn on the node, and/or fall back to the scene's primary or viewer camera the way the reference 3D DCC does) and add a test. Found while fixing a test in M285 - Utility Renderer AOVs (natron-executor-5).

### 2026-12-03T12:00:00Z — change-request — Traced lenses focused past infinity by Filmback Offset
- refs: M473
- from: natron-executor-6 (M473 - Lens Camera And Focus Controls, PR #505 review round 1)

With a traced lens, a negative Filmback Offset (past infinity) or one focusing nearer than the focal length is clamped before the lens table is built, so the Scope edge cases hold only for the thin lens. Fix: pass the offset into `LensTableParams` and the cache key and place the sensor at the infinity focus plus the offset; let `Optics::focusTo()` accept a virtual focus; extend the table's u axis beyond 1 for a virtual focus; and handle a negative rInf in `tracedRadiiAtInfinity`, the kernel caps and the GPU stages. Medium, E24, F13 - ZDefocus Rework.

### 2026-12-03T10:00:00Z — change-request — hdMoonray image counter in render stats
- refs: M725
- from: bosley-executor-2 (M725 - MoonRay Progressive Frame Count review round 1)

Natron publishes a MoonRay pass when hdMoonray's `totalClockTime` moves and then compares colour in place to drop statistics-only messages. Our hdMoonray fork (`build/forks/hdMoonray`) can expose a real image counter instead: store `mFbReceiver->getFbActivityCounter()` (bumped only for image-carrying messages, `ClientReceiverFb.cc:641`) in `ArrasRenderer::messageHandler` next to `mProgress`, add `Renderer::getImageCount()` (0 in NullRenderer), and report `stats["imageCount"]` in `RenderDelegate::GetRenderStats`. Then trigger on it in `HydraRenderImpl.cpp` and remove the colour compare. Note the stats are only filled while the frame is incomplete. Small, E9; needs a fork pin.

### 2026-12-03T09:30:00Z — change-request
- refs: none
- New milestone candidate, "USDRender Provisional Settings Refresh": `USDRender::storeSettingsSummary()` drops a provisional settings summary when the node's hash moves during the settings read (a USDRead's hash is a placeholder until its file is walked), with no refresh, so the output format or other summary-derived state shown before the first read can stay stale until something else invalidates the node. M285 - Utility Renderer AOVs fixed the same pattern for the layer list only (provisional answers recorded per frame, corrected once a spec is cached, at most one refresh). Apply the same record-and-correct approach to the settings summary, with a regression test that queries the summary before the worker read completes. Found by the M285 menu-staleness fix (natron-executor-5).

### 2026-12-03T09:30:00Z — change-request — EdgePush edge mask on the GPU
- refs: M238
- from: natron-executor-6 (M238 - EdgePush And Edge Fill Kit, task M238.P2.T2)

EdgePush renders colour on the GPU but its edge-mask layer on the CPU: a GPU query for the mask plane reads the source in that plane, which upstream does not produce, so `recordEdgeMaskGpu` cannot get source colour and alpha. Let a Passes op in `StagedImageEffect` read the source's colour layer for a non-colour output plane, then route EdgePush's mask through the GPU so a mask-enabled render needs no CPU fill. The EdgeClamp, EdgeSmear and other F39 - Edge Extend Family nodes will hit the same limit. Small, E3.

### 2026-12-03T08:40:00Z — change-request — ONNX Runtime 1.31.1 download returns 404 on a cold asset build
- refs: none
- from: natron-executor-6 (found in M238 - EdgePush And Edge Fill Kit's phase gate)

`tools/ci/local/fetch-assets.sh` downloads `https://github.com/microsoft/onnxruntime/releases/download/v1.31.1/onnxruntime-linux-x64-1.31.1.tgz`, which returned HTTP 404 on remote run 47065215504 (job "Build · release"). Gates only pass today because the remote assets cache is warm; any change to fetch-assets.sh, or a cache eviction, makes every remote build fail before compiling. Check the release name or pin a version whose asset exists, and consider mirroring it. Small, E2.

### 2026-12-03T05:00:00Z — change-request — Abort-everything leaves a skip-to-most-recent queued render running
- refs: M703, M712
- from: bosley-executor-2 (found fixing M712 - Scheduler Idle Abort Hand-Back review round 1)

On a skip-to-most-recent `GenericSchedulerThread`, an abort-everything cancel (`abortQueuedTask && !keepOldestRender`) sent while a task is running only adds to the abort count. A task B queued before the cancel survives the Aborted reset, and if nothing is queued after it, B runs in full although the caller got true. Apply M712's marking (`_abortedBeforeTaken` on the task taken next when an abort-everything was counted) in the Aborted reset for skip-to-most-recent schedulers too, with a stop-window test. Small, E14.

### 2026-12-03T04:00:00Z — change-request — RawDemosaic mask views show nothing when zoomed out
- refs: M165, M303
- from: bosley-executor-2 (found diagnosing M665 - Python Destroy Auto-Reconnect's m165 GUI run)

With the "Zoomed-Out Demosaic" preference on its default, Fast, RawDemosaic below 100% zoom takes the preview path (`Engine/Nodes/Raw/RawDemosaic.cpp` ~1107–1118), which returns before the mask is built (~1294), so the Dual, Sharpened Areas and Radius mask views change nothing on screen and give no message. This matches M303's recorded Fast behaviour, but a user turning on a mask view while fitted sees nothing. Decide the behaviour: e.g. compute the mask at full resolution when a mask view is on (even in Fast), or show a viewer note asking to zoom to 100% or switch to Full. `Tests/gui/m165_raw_aids.py` now forces Full to test the views. Small, E17.

### 2026-12-03T05:00:00Z — new-milestone — Volumes in the Natron Utility renderer
- refs: F22, F7
- from: bosley-executor (user request during F22 - Native VDB UAT)

The user asked for volume support in the Natron Utility renderer as a follow-up: nothing is planned for it today. Scope to elaborate: render `UsdVolVolume` prims with OpenVDB fields (density, and emission/temperature through the volume material) on the Utility CPU and GPU paths, honouring USDVolumeMaterial's density, colour, emission and ramp knobs, with the same defaults as Storm's default volume material. User request, after F22 ships.

### 2026-12-03T08:00:00Z — change-request — VolumeRenderCycles.TheStageRateScalesTheVelocity is intermittent
- refs: M648, F22, F2
- from: bosley-executor

`VolumeRender_Test.cpp:699` fails now and then on the remote gates: "the 24 a second shutter does not blur" (darkened24 4.7e-05 against 0.05 × stillTrail; engine "fresh, converged"). Seen on m355-gate3 (run 47036126484, F2 base) and f22-r4c (run 47039177116), while m716-gate2 (47036585896, F2 base, same hour) passed it. Neither change touches volume velocity or Cycles motion blur. Find why the 24 fps shutter render sometimes has no motion blur (velocity field or shutter not applied on a fresh engine, a race with the stage rate edit, or a converged render taken before the edit lands), and make the test deterministic.

### 2026-12-03T09:00:00Z — change-request — USDWrite leaves string-typed natron:// texture paths unexported
- refs: M355, M343, F2
- from: bosley-executor

USDWrite rewrites `natron://` texture URIs to exported files through `UsdUtilsModifyAssetPaths`, which only sees `asset`-typed values. Native Cycles `image_texture` `filename` is a string input (the builder authors it that way, and M355's USDShaderTweak now swaps images into it), so a written stage keeps the `natron://` string, which nothing outside Natron can read. Make USDWrite also export and rewrite string inputs that the shader manifest marks as image files (same `ShaderAuthoring::findImageSettings` lookup M355 uses), and add a round-trip test. Check whether builder-authored Cycles image textures with live sources have the same gap today.

### 2026-12-03T08:20:00Z — change-request
- refs: none
- The ONNX Runtime pin in `tools/ci/local/fetch-assets.sh` (v1.31.1 from github.com/microsoft/onnxruntime releases) is dead: the repo returns 404 from the web and the API, both from the sandbox and from Actions (run 47060707678, M681 - Photo Metadata Via Exiv2). CI only kept working because the asset cache held a copy; any fetch-assets.sh edit missed the cache and failed. M681 adds `restore-keys: assets-linux-` to the asset caches so pinned assets come from the previous cache, which hides the outage until the ONNX pin changes or the cache is evicted. Needed: a small milestone to move ONNX Runtime to a live official source (e.g. the Microsoft.ML.OnnxRuntime NuGet package, which carries the linux-x64 .so and headers; or the PyPI wheel plus headers) with a new SHA256.

### 2026-12-03T12:00:00Z — new-milestone — Storm volume stripes on one Intel laptop (blocked: needs data)
- refs: F22
- from: bosley-executor (user, F22 - Native VDB UAT)

On the user's laptop (Intel UHD 620, Mesa 25.2.8, Ubuntu 24.04) Storm draws volumes with green/magenta stripes, with both the Intel driver and llvmpipe there; an AMD workstation and the container's llvmpipe (Mesa 25.2.7) render the same scenes clean. Ruled out: texture budget (Natron never downsamples fields), our volume shader's colours, the Mesa minor version; the grade shader's non-finite guard (22b43e36c4) did not fix it. User: let it go for now; **blocked on gathering more data and deciding whether to proceed**. Data to gather when picked up: which view shows it (3D viewer vs USDRender), a fresh-HOME run, display transform None/Raw, `MESA_SHADER_CACHE_DISABLE=1`, `LIBGL_ALWAYS_SOFTWARE=1 LP_NUM_THREADS=1`, `$XDG_SESSION_TYPE` and scaling, and a Storm EXR checked for NaN/Inf. Repro scripts: build/f22-stripes/ on the dev host.

### 2026-12-03T17:45:00Z — change-request
- refs: M442, M443
- From M440 - MaterialX Translation Core's review (PR #516, finding 5, deferred): hdMtlx may deep-copy the whole MaterialX standard library into a new document for every material terminal it converts (`HdMtlxCreateMtlxDocumentFromHdMaterialNetworkInterface`). With a real backend registered, measure translation cost on a scene with thousands of materials (cold sync and single-parameter edit) and, if the copy dominates, build the per-material document against a shared library via `setDataLibrary` instead. Add this as a task to whichever of M442 - MoonRay MaterialX Backend / M443 - Cycles MaterialX Backend lands first.

### 2026-12-03T21:10:00Z — new-milestone — MoonRay render-time shading errors reach the warning
- refs: M729, F2
- from: bosley-executor (split out of M729 - MoonRay Render Hang Fails Fast)

M729 forwards MoonRay render-process error lines to the render node's warning, but only errors logged during render prep arrive in time. Shading errors counted while rendering (e.g. `UsdUVTexture(...): (3056 times) unknown oiio sample failure` for a file that exists but isn't an image) are logged by MoonRay only in `RenderContext::stopFrame()` → `reportShadingLogs()`, which mcrt_computation calls after sending the FINISHED frame (`RenderContextDriver_onIdle.cc` ~160-167); the forwarder ships the line with the next heartbeat, after Natron has stopped reading (`HydraRenderImpl.cpp` ~2780 converged, ~2969 warning built). Options: (A) mcrt_computation logs the frame's shading errors before the final frame is sent (MoonRay's own stopFrame then prints them again on stderr; avoiding that needs a moonray fork change, a third pin); (B) hdMoonray reports when the post-finish message arrived and Natron waits for it after convergence. No Natron-only fix without timing. Also decide whether such an error on a texture shader is reported under "could not read these texture files" with the file path, or in the materials form with the shader path.

### 2026-12-04T09:00:00Z — change-request — VolumeRenderCycles.VelocityBlursTheVolume is intermittent too
- refs: M648, F22, F12
- from: natron-executor-5

`Tests/Scene/VolumeRender_Test.cpp:677` failed on the F12 - Expression Speed ship gate (run 47295795278, job 144924398625): "blurredTrail < 0.95 × stillTrail", actual 1.007 vs 0.957, after "Error loading OpenVDB file: Unknown error". F12 touches only knob expressions. Same family as the TheStageRateScalesTheVelocity entry above; fix both together (likely a VDB load or engine-freshness race), and make the velocity-blur tests deterministic.

### 2026-12-04T23:55:00Z — observation — bokeh kernel quantisation drops asymmetric tails
`BokehKernel::quantised` (kTextureLevels = 32) rounds traced and textured kernel weights to multiples of peak/32 and drops tails below about peak/64, to keep run counts 3–17× lower. On asymmetric kernels (Pupil Phase, coma, cat-eye) this keeps only part of the true centroid shift, so fine optical character is lost. Found while testing M475 - Aperture Maps And Front Filter. Worth measuring against the "traced bokeh keeps its accurate character" rule: e.g. error-diffused quantisation, more levels for traced kernels, or a separate low-weight tail pass. For F13 - ZDefocus Rework / M294 - ZDefocus Engine Revisit. (natron-executor-6)

### 2026-12-05T02:20:00Z — observation — ZDefocus renders do not conserve light for asymmetric kernels
In M475 - Aperture Maps And Front Filter's diagnostics, a lone highlight on black totals 1.973 without and 1.865 with a Pupil Phase ramp (−5.5%), while the centre-cell kernel weight is exactly 1 in both. On a constant-alpha background the same phase reads +2.5%. ZDefocus's depth/coverage-normalised gather is not energy-preserving when kernels are lopsided (phase, coma, cat-eye); even the plain lone highlight loses ~1.3%. Worth deciding for M294 - ZDefocus Engine Revisit whether the gather should conserve energy (scatter-equivalent normalisation). (natron-executor-6)

- **Flaky test (natron-executor-5, 2026-12-04):** `ProgressiveRenderTest.AMoonRaySessionThatStopsAnsweringIsMadeAgainOnceThenFails` timed out in M257's gate (run 47404683003: "the first session's remaking did not happen in 120 s", restarts 1, stallRemakes 0) on a change that doesn't touch MoonRay; it passed in M461's gate on the same day. Needs a look at the stall-remake timing.

- **Slow CPU render abort through a warp chain (natron-executor-5, 2026-12-04, from M435 - Overlays Deform Through Warps' GUI bench):** with Roto → LensDistortion → SplineWarp → STMap → Viewer at 30 shapes, a lens k1 edit made while a viewer render ran waited ~6 s for that CPU render to abort before the edit took effect (`.local/vast/runs/cloud-gpu-20261204T203640Z`, all-30 section: knob change at probe pass 617, first remap job at pass 846). Violates "renders cancel fast"; needs its own milestone (find which of the three warps doesn't check abort).

- **Flaky timing test (natron-executor-5, 2026-12-04):** `GeoSpreadsheetOrderTest.CancellingMidSortReturnsPromptly` failed in M257's gate (run 47456705386): cancel returned in 103,998 µs vs the 100,000 µs bound (Tests/GeoSpreadsheet_Test.cpp:500) on a change that doesn't touch the spreadsheet. Shared runners; the bound has no margin.

### 2026-12-04T22:00:00Z — change-request — Tablet pen Ctrl+press sets the 3D clone source
- refs: F11
- from: natron-executor-3 (F11 - Texture Painting UAT round 3)

Ctrl+click now sets the clone/reveal source for USDTexturePaint and GeoTexturePaint in the 3D viewer, but only on the mouse path (`SceneViewport::mousePressEvent` offers an exact Ctrl+left press to `USDTexturePaintInteract::setCloneSource` before tumble). The `TabletPress` path is unchanged, so with a pen Ctrl+press still tumbles and there is no way to set the clone source from a tablet. Route Ctrl+pen-press through the same clone-source arbitration (Clone or Reveal tool selected, no stroke open; otherwise navigation as now), and cover it in a GUI check using the `natronScenePaintCloneSource` property. Small, E9.

### 2026-12-05T05:30:00Z — change-request — debug Tests link runs out of memory in PR CI
The PR CI debug leg's `Tests/Tests` link is killed by the OOM killer (`ld terminated with signal 9`) even with `NATRON_LINK_JOBS: 1` (ci.yml:275): seen on PR #540 (M238 follow-up) and PR #539 (M468) on 2026-12-05; a rerun usually passes, so it sits right at the 16 GB runner's limit. Options: link with `-Wl,--no-keep-memory` / `--reduce-memory-overheads`, use lld or mold, `-gsplit-dwarf` (debug info out of the link), or split the Tests executable by area. Small, E2. (natron-executor-6)

- 2026-12-05 (natron-executor-5, from M258 - MoonRay Deep Output): MoonRay fork volume deep segments convert the union of the samples' ray distances to depth with the mean ray direction (`DeepBuffer.cc` ~708–762, 1362), so slanted pixels' fog segments overreach the volume by up to ~3% of depth. Fix: convert each sample's t-range to z before merging. Candidate small follow-up milestone in F24 or later.

### 2026-12-05T17:20:00Z — change-request
- refs: M769, M258
- Widen M769 - MoonRay Volume Deep Depth Fix's flat-alpha item to colour: MoonRay's flat path drops the fog-in-front transmittance on fog behind a part-present surface for RGB as well as alpha. Measured in M258 - MoonRay Deep Output's card-in-fog test (gate run 47536021217, probe pixel 4,16): flat R 2.7333 = front 2.1427 + T_f·card + 0.5·behind 0.9026 (no T_f on the behind term), while the analytic and deep-held-out answer is 2.49. The fix is the flat counterpart of fork commit ce38599 in `PathIntegrator::computeRadiancePresence`. M258's test now compares against the deep render of the cut scene plus an analytic colour check, so once M769 fixes the flat path a test should check flat RGB against the same analytic value.

### 2026-12-05T21:30:00Z — change-request
- refs: M769, M258
- Add to M769 - MoonRay Volume Deep Depth Fix: MoonRay deep output gets the volume extinction wrong in the bin holding a part-present surface, on both sides of it. In M258 - MoonRay Deep Output's card-in-fog scene at pixel 15,12 (fog σ 0.25, slant 1.0022, analytic 0.2505/unit) the whole-scene render gives 0.1156 and 0.1155/unit for 11.664–12.021 and 12.021–14.339 (the card, presence 0.5, sits at 12.021), but 0.2452 and 0.2871/unit for the neighbouring bins. The same scene with the fog cut at z = 13 gives 12.021–13.0105 at A 0.15939, R 0.60545 (0.1755/unit, R/A 3.80 where emission/extinction is 4). Neither matches the analytic fog; it looks like the bin's extinction is averaged with rays stopped at the card. A test should check MoonRay's deep fog segments around a part-present card against the analytic density.

### 2026-12-05T20:30:00Z — change-request
- refs: M766
- New milestone, "Dope Sheet Adds Roto Shapes Incrementally" (E23 or the GUI-responsiveness epic). Found while M766 - Roto Overlay Draw Speed's GUI test built 500 shapes: with a Roto's settings panel open, every new shape makes `DopeSheet::onCurveContextItemsChanged` (`Gui/DopeSheet.cpp` ~1350) call `DSNode::rebuildItemRows` (~2310–2409), which deletes and recreates a row for every animatable control of every shape and reconnects their signals, with a cleanup loop that searches the full row list per entry. Creating shapes is therefore at least quadratic: about 381 squares in 10 minutes under Xvfb. Goal: insert and remove rows for the changed items only; verify with a GUI or headless test that adding the 500th shape to a 499-shape Roto with its panel open costs about the same as adding the first.

### 2026-12-05T16:30:00Z — change-request
- refs: F2
- New milestone, "Shader Network File Knobs" (E9; user UAT feedback on F2 - Native Shader Networks, 2026-12-05, deferred out of F2). Goal: file-path shader parameters are proper file knobs with a file picker and Reload, not free-text strings. Context (from code review of feature/f2-native-shader-networks): MoonRay `asset` params, preview `asset` params and USDShaderTweak rows on `asset` inputs already become `KnobFile` (ShaderManifest.cpp ~493/569, Network/NetworkNode.cpp ~204); the gap is Cycles, whose `string` params map to `KnobString` (ShaderManifest.cpp ~396), so `image_texture`/`environment_texture` `filename` (and tweak rows on them, a USD `string`) are text fields. Needs: a File-knob-authored-as-String path (Cycles wants a string, while `inputValueType` maps File→Asset, ShaderAuthoring.cpp ~1245); manifest attributes with `image=true` → File; picker filters (`setFileExtensions`, `setOpensSequences`) and a Reload button per file knob following USDRead/USDVolume (`createReloadButton` + `reloadFile`); Reload must make Hydra re-read a changed file despite its path-keyed texture cache (the risky part — live `natron://` textures avoid it with a hash in the URI); optionally an Asset type on ShaderParameter. Tests: ShaderNode_Test, USDRenderCyclesShaders_Test, USDShaderTweak tests, a new reload test. Size S-M; changes the Cycles texture UI, so needs UAT.

### 2026-12-05T20:45:00Z — change-request
- refs: F2
- Two small follow-ups from the F2 - Native Shader Networks Feature review (PR #568), deferred out of F2. They could be folded into "Shader Network File Knobs" (filed 2026-12-05T16:30). (1) USDMaterialBuilder has no icon of its own: it is registered with NativeNodes/USDPreviewSurface.png (Engine/AppManager.cpp ~2284), though M352's scope asked for a dedicated one. Add an icon in the project's icon style. Docs no longer depend on the icon name, since the Help lookup now goes by plugin id. (2) MoonRay DwaMaterial glitter textures (`glitter_texture_A/B`, `fallback_glitter_texture_A/B` on about 10 Dwa*Material shaders) are image file paths but are not marked `image_inputs` in moonray_layout.json, so they can't take a live Natron image. Confirm MoonRay's glitter loader resolves `natron://` URIs through the live texture resolver before marking them, and add a render test. Marking them adds new ports to those materials.

### 2026-12-05T16:31:00Z — change-request
- refs: F2
- New milestone, "Shader Network OCIO Colour Space Knobs" (E9; user UAT feedback on F2 - Native Shader Networks, 2026-12-05, deferred out of F2). Goal: colour-space shader parameters are real OCIO colour-space knobs (the `OcioSpaceKnobs` menu used by NativeRead/NativeWrite/OCIOColorSpace, Engine/Nodes/IO/OcioSpaceKnobs.h, via `OcioNodeKnobs::addSpace`), not free-text strings. Context: only Cycles is affected — its image/environment texture `colorspace` is `type: string` (manifest/cycles.json ~1650, ~3354) → `KnobString`; MoonRay ImageMap has only a `gamma` enum and UsdUVTexture `sourceColorSpace` is a raw/sRGB/auto token Choice. Needs: flag colour-space params in the layout JSON (not by name); a NetworkKnobKind or NetworkNode hook building an OcioSpaceKnobs menu; mapping project OCIO names to what Cycles' colour manager accepts — open question for elaboration: which OCIO config the bundled hdCycles loads, and whether project names resolve there ("raw"/"sRGB" are Cycles builtins); keep the `image_inputs` forced-`raw` path for live textures working. Tests for the mapping plus a Cycles render. Size M; needs UAT.

### 2026-12-05T19:30:00Z — change-request
- refs: M625
- New milestone in F41 - Native Geometry Scene Index (E9), "Native Geometry Viewer Volumes". User decision 2026-12-05: volumes are served natively, not staged. Since the M624 cutover, while GeoSceneIndex serves under Storm, VDB fog volumes are drawn nowhere: `GeoDisplay::stagedPayload` closes the geometry layer, so no `UsdVolVolume` is staged, and GeoSceneIndex has no volume case in `servedKind` (`Engine/.../GeoSceneIndex.cpp` ~116). Volume guides (`SceneGuides`) and picking (`pickVolume`) read only staged `UsdVolVolume` prims, so they break too. `Tests/gui/f22_sdf_display.py` "fog volume stays a volume" fails on F41. Goal: GeoSceneIndex serves Hydra Volume prims plus OpenVDBAsset field prims that point at the VDB files GeoUsdConvert already writes, with transforms and field names matching the staged path; volume guides and volume picking come from the scene index (the M625 guide overlay plus an `HdPrimOriginSchema` with the volume path, as d20db17fa9 does for isosurfaces). Research Storm's volume field data sources (pxr hdSt/usdImaging volume adapters, Houdini/Solaris) before designing. Verify: `f22_sdf_display` passes in full under Storm, and `m417_vdb_primitive`/`m418_vdb_conversion`/`m419_vdb_sdf_ops` pass. Deps: M625. Size: L.

### 2026-12-05T17:20:00Z — change-request
- refs: M624
- Follow-up for F41 - Native Geometry Scene Index: hovering over a native-geometry prim in the scene viewer draws no bounds box, because the hover code (`Gui/SceneViewport.cpp` ~4715) measures only the `UsdStage`, and since the M624 cutover native geometry is served by `GeoSceneIndex` instead of the stage. ec25b4289d added `servedGeometryRange(const GeoSceneIndex&, const SdfPath&)` for framing; the hover box should use it the same way. Verify with a GUI script that hovers a native sphere and checks the drawn bounds match `geoDetailBounds`.

### 2026-12-05T19:00:00Z — change-request
- refs: M770
- New milestones (E16, F49 - ncnn Inference Switch, before M774 - Remove ONNX Runtime; user decision 2026-12-05 "plan re-exports now"): re-export the models ncnn can't run so they reach ncnn Vulkan. Findings from M770 - Inference Engine Spike (report build/ai-spike/M770-report.md, VM run cloud-gpu-20261205T172815Z; tools/ai/convert-ncnn-models.py + bench-inference.py): (a) SAM 2.1 tiny/small/base+ and SegNext encoders: 5D/6D `reshape` in Hiera window partition (24/36/60/20 ops) + SegNext `unbind` on 5D qkv — rewrite windowing at rank ≤4 in the export; (b) SAM 2.1 and SegNext decoders: `eq/where/logical_not/arange/to` from point-label masking and dynamic point count — move prompt encoding to the host, fixed point count; (c) RealPLKSR x2/x4: one 5D `tile` (1,1,4|16,1,1) before DepthToSpace — 4D channel tile via ONNX graph surgery or re-export; (d) BSRGAN x2: pnnx OOM-killed at 49 GB in shape_inference — convert on a larger-RAM VM or split; (e) SEA-RAFT: pnnx segfault on the ONNX `Loop` — export with the refinement loop unrolled at a fixed iteration count (tools/ai/export-flow-model.py); (f) NAFNet: converts but ncnn output is wrong (CPU ~100% off, Vulkan NaN) — find the miscompiled op with a per-blob comparison, then fix the export or report upstream. Each re-export must keep ORT/OpenVINO parity with today's model and pass bench-inference.py's parity filter; conversion and benches run on a cloud VM only. Converted packages go to natron-models as a later `ncnn-models-N` tag. Suggest grouping (a)+(b) as one milestone (segmentation), (c)+(d)+(f) as one (upscale/denoise), (e) alone (flow).

### 2026-12-05T18:00:00Z — change-request
- refs: M748
- New milestone, "Cycles Cancel Without Blocking Teardown" (E14). Found in M748 - USDRender Progressive Viewer: cancelling the first pass of a fresh Cycles engine at a large frame (2048²) takes about 1.2 s to return, for refine and non-refine renders alike. The cancel itself is prompt: the refine loop polls every 10 ms and Hydra `Render()` returns at once. The time is `discardEngine` destroying the engine on the render thread. `~HdCyclesRenderPass` calls `session->cancel(true)`, then `~Session` joins a session thread that is still in setup steps that don't check for cancel, and frees 2048² buffers (HydraRenderImpl.cpp ~2919-2944). Existing cancel tests only use 64² frames, so they miss it. Goal: an aborted render returns within the established bound whatever the frame size and engine age. Likely approach: hand cancelled path-tracer engines to a reaper thread that destroys them off the render thread, with a cap on how many reaped engines can pile up. A new engine for the same request must not wait on the reaper, and VRAM/RAM pressure must be accounted for. Test: cancel 300 ms into the first pass of a fresh 2048² Cycles engine and require a return within 1 s, on Cycles and on MoonRay where available. Fits the "renders cancel fast" rule.

### 2026-12-05T16:40:00Z — change-request
- refs: M507
- New E14 milestone, "Deleted Driver Leaves Reader Expression Valid". Found in M507 - Lock-Free Knob Holder Lifetime: after `destroyNode` on a driver node that a reader's expression reads (e.g. reader `white` = driver `white`), `reader->isExpressionValid(0, &error)` stays true. Suspected cause (opus code reading, unconfirmed): `Node::deactivate` calls `markMissing` on the reader's expression but keeps the compiled function; while the driver is still activated and its Python variable still exists, the reader's `endChanges(true)` or the reader-from-driver disconnect reads the reader's value, the successful run marks the expression valid again (`Engine/KnobImpl.h` ~654-666), and nothing invalidates it later. Existing tests only check validity after deleting nodes with no connected readers (`GraphScalingGuiEdits`). Goal: deleting a node invalidates every expression that reads it, and the reader falls back to its own value. Verify with a gtest that destroys a driver set to 0.25 with a connected reader and asserts the expression is invalid and the reader no longer returns 0.25 (the M507 test keeps the driver at its 1.0 default, so it cannot tell fallback from a stale value).

### 2026-12-05T22:40:00Z — change-request
- refs: M469
- New milestone, "Produced Planes Keep Their Channels Under A Layer Knob" (E3 or the engine-correctness epic). A node with a target-layer knob that also adds its own planes gives those planes the selected layer's channel mask, because the engine's per-plane channel map holds only the knob's planes and everything else falls back to the node-wide mask. M469 - LensFlare Layers And Diagram fixed LensFlare by calling `addProducedPlanesChannels` for every node and overriding it in LensFlare. SplineWarp (target layer knob plus an `outputMask` plane) likely has the same bug, and the CPU path (node-wide mask) and GPU path (`getProcessChannelsForPlane`, all channels) disagree for unlisted planes. Goal: decide the engine default for produced planes (all channels), make CPU and GPU agree, audit every node with a layer knob that produces extra planes, and test SplineWarp's `outputMask` with a single-channel target layer.

### 2026-12-05T18:40:00Z — change-request
- refs: M771
- Flaky test: `USDRenderMoonRaySubdivisionTest` (ctest 1006) hit the ctest timeout in PR CI's debug Test job (run 47539258279, job 145742005160, PR #557 - M771 - Inference Backend Interface, which touches only AI code), while its in-job retry passed all 6 cases in 11.4 s. The log shows repeated MoonRay `{dispatcherExit} ... socket was disconnected` lines, so the hang is likely in MoonRay engine teardown or the progmcrt dispatcher rather than the render. Investigate with `--repeat-test USDRenderMoonRaySubdivisionTest:50` on the debug preset, capture a stack of the hang (eu-stack), and fix the teardown so it can't block; fits the "renders cancel fast" rule.
- Update (same day): it recurred on the rerun as `USDRenderMoonRayProjectionTest` (job 145773725137). Diagnosis (opus consultant): both hangs are a MoonRay session that started but never delivered a first frame — render thread polling at `Engine/Nodes/Scene/HydraRenderImpl.cpp:2787`, arras client blocked in `SocketPeer::receive`, execComp alive in S — not teardown and not M771. `kDelegateStartupStall(300)` (`HydraRenderImpl.cpp:194`, applied until `moonRayProgressed` at :261/:287, from M496 - MoonRay Test Stability) equals the 300 s ctest timeout, so the stall detector/engine remake (:2715-2729) never fires before ctest kills the test. Both hangs happened while heavy GPU-filter/Backends tests ran in parallel. Fix direction: a much shorter startup-stall bound (or `NATRON_DELEGATE_STARTUP_STALL_S`≈60 in tests) so a stuck startup remakes the engine or fails fast, plus finding why execComp stops answering under load.

### 2026-12-05T20:40:00Z — change-request
- refs: M771
- Flaky test: `VolumeRenderCycles.TheStageRateScalesTheVelocity` failed in PR CI's debug Test job (run 47539258279, job 145796690528, PR #557, AI-only change) and passed on ctest's in-job retry. `Tests/Scene/VolumeRender_Test.cpp:699`: `darkened24 > 0.05*stillTrail` got 4.7e-05 vs 0.050 — the plugin log says "the 24 a second shutter does not blur, still 1.007 (fresh engine, watched, 18 passes, 0 remakes, 16 samples, resets requested 2 written 2 converged 2)", i.e. the motion-blurred frame rendered as if the stage-rate/shutter change had not reached the engine (a reset race between the rate edit and convergence?). Reproduce with `--repeat-test VolumeRenderCycles:30` on the debug preset and fix the race or the test's wait condition.

### 2026-12-05T15:40:00Z — change-request
- refs: M508
- New E6 stub, "Roto Shape Insert Engine Cost". Found in M508 - Incremental Roto Dope Sheet Rows: with the Dope Sheet rows made incremental, adding the Nth Roto Bezier still costs O(N) or worse in the engine, and deleting 50 of 200 shapes took 7001 ms (~140 ms each) with no paint between. Candidates (read from code, not profiled): `generateUniqueName` (`Engine/RotoCurveContext.cpp` ~444-464) tries Bezier1, Bezier2, ... with a full `getItemByName` scan each (~2778-2789), O(N^2) per add; per-item internal nodes from `RotoContext::onItemCreated` (`Engine/RotoContext.cpp` ~154); `refreshRotoPaintTree` calling `refreshNodesConnections` on all N items (~3641-3643); each `evaluateChange` (`Engine/Bezier.cpp` ~3160, ~4037, ~4134) rebuilding `getContentHash` over every item (`RotoCurveContext.cpp` ~2846, `RotoLayer.cpp` ~149). The viewer's `RotoCurveInteract::drawOverlay` (~3321-3349) also draws every Bezier per redraw (overlap with M766 - Roto Overlay Draw Speed). Goal: per-shape insert and delete cost flat in N; profile first, then fix. Reuse `Tests/gui/m508_roto_dope_sheet_rows.py`'s 200-shape add/delete loop (Node Graph tab in front) as the measurement.

### 2026-12-05T22:10:00Z — change-request
- refs: M469
- New milestone, "LensFlare Multi-Planar Render" (F31 - Lens Flares). LensFlare is not multi-planar, so a render that requests several layers (comp plus flare, starburst, ghost, ghostAperture, starburstAperture) re-runs the whole flare drawing once per plane — six times for an all-layers request — though its render code can already fill every layer in one pass. Goal: declare LensFlare multi-planar and route all requested planes through one render call, with CPU/GPU parity and unchanged goldens; measure the all-layers render before and after. Found while cutting M469 - LensFlare Layers And Diagram's debug-CI golden time (LensFlare goldens were ~95% of NativeGoldenTest).

### 2026-12-05T17:20:00Z — change-request
- refs: F25, M765
- New F25 - Overlay Flow member milestone, "Overlay Jobs Ahead Of Interactive Renders" (E23; user decision 2026-12-05 via natron-executor-1, out of M765 - Warp Chain Abort Latency). Goal: after a knob edit, overlay remap/prepare jobs start at once instead of waiting out the new viewer render. In the cloud GUI bench (`.local/vast/runs/cloud-gpu-20261204T203640Z`, all-30 record: `overlay_warp_remap_land_ms` 6984, `remap_probe_passes` 237), a LensDistortion k1 edit on Roto(30)→LensDistortion→SplineWarp→STMap waited ~6-7 s for the remap. Cause, from an opus diagnosis: M435's overlay jobs go to `QThreadPool::globalInstance()->start()` at priority 0 (OverlayPointMap.cpp ~1142, ~1251; OverlayDrawListMap.cpp ~522, ~536, ~573; a `parallelForOnGlobalPool` ~801), while viewer NodeTasks run at `kInteractiveRunnablePriority` 2 (RenderScheduler.cpp ~537, ~3268-3280), parallel-for helpers at caller+1 = 3 (PoolParallelFor.h ~112-120), and ViewerHandoff fill/precompile at 8 (ViewerHandoff.cpp ~64-67). QThreadPool always starts the highest queued priority, so the remap waits out the whole new chain render, whose length matches one unaborted chain render. Per-node abort is already fast (40-90 ms median, measured in M765), so abort latency is not the cause. Approach: a priority chosen against 0/2/3/8, or a small dedicated overlay pool or reserved thread. It must neither starve renders nor be starved, on many-core and modest machines alike, and must not pull in a full viewer render. Pick it after logging enqueue→start times. Headless test: an interactive RenderScheduler chain render with an overlay job enqueued through the real path, asserting it starts within ~250 ms; it must fail with the change reverted. Gate: the test under a 20× parallel repeat, plus the cloud GPU bench's all-30 knob→first-remap gap under 1 s on two runs. Size L. Coordinate with M766 - Roto Overlay Draw Speed (same files).

### 2026-12-05T14:50:00Z — change-request
- refs: M766
- New milestone, "Roto Selection Redraw Keeps Unchanged Runs" (E23, F25 candidate). Found in M766 - Roto Overlay Draw Speed's profile: on the no-warp path, the redraw where the roto selection changes rebuilds and re-uploads every draw-list run after the first changed shape. Selection is part of each shape's signature (`Engine/RotoCurveInteract.cpp` ~3305, ~3335–3377), each selected shape gets its own run (~3844), and run caches are matched by position (`Engine/OverlayDrawListPen.h` ~242–252), so selecting one shape shifts every later run's hash. Goal: key run caches by content (e.g. first/last shape identity plus signature) so a selection change rebuilds only the runs whose shapes changed. Verify with a `RotoCurvesOverlayCache_Test` case: with 500 shapes, selecting one rebuilds at most the runs touching it (upload counter), and the overlay stays pixel-identical.

### 2026-12-05T19:00:00Z — change-request
- refs: M436, M435
- New milestone, "Overlay Press Waits For The Pen Map" (E23, F25 candidate). `ViewerTabPrivate::mapPenThroughChain` (`Gui/ViewerTab20.cpp` ~382–405) refuses a press when the prepared map for the chain's current state (e.g. SplineWarp) isn't ready yet, so the press falls through to the viewer's rectangle selection, clears the Roto selection and the drag does nothing. Seen once in `m435_overlays_through_warps.py`'s roto-splinewarp case (run 47540314362), passing on re-run. Users hit it too when they press quickly after a change. Goal: a press on a mapped overlay while the pen map is pending is held (or the map prepared synchronously for the press) rather than refused; the GUI test waits for the pen map as well as the drawing.

### 2026-12-05T17:10:00Z — change-request
- refs: M412, M407
- Follow-up for F19 - Particles (before the Feature ships, or as a task in M409 - Particle GPU Path): nothing tests PopCollide with the solver in 2D mode. `PopCollide_Test.cpp` always steps without the planar flag. `GeoParticles::step`'s `flatten()` zeroes P.z/v.z after integration, so z from a collision response is cleared within the substep, but a 3D SDF collider whose normals have a z component could still skew the in-plane response before that. Add a test: a 2D-mode particle stream hitting a collider whose surface is oblique in z, asserting in-plane bounce/slide matches the projected normal and that P.z/v.z stay 0; fix the response (project the normal into the plane in 2D mode) if it fails. Found while merging M407 - Particle Collisions into M412 - 2D Image Particles.

### 2026-12-06T10:30:00Z — change-request
- refs: M689
- Flaky perf budget: `PhotoFilterPerf.Query100kUnder200ms` (`Tests/PhotoFilter_Test.cpp` ~596, unfiltered 100k query < 500 ms) fails in PR CI's debug build on shared runners — 507 ms on PR #565 (M688), 569.5 ms on PR #572 (M689) — while the same unchanged query runs ~270 ms on other debug runs and the path was confirmed byte-identical. Wall-clock budgets on shared debug runners are noise. Fix in the test: skip the absolute budget in debug builds (or scale it), keep it in release, or compare against a same-run baseline query instead of a fixed ms. Belongs with M764 - Gate Timing Flakes if still open, else a small F45 follow-up.
- applied 2026-12-06 by natron-executor-7: fixed on feature/f45-photo-library (029364c150), budgets x4 under DEBUG


### 2026-12-07T18:30:00Z — change-request
- refs: none
- New milestone, priority, a viewer bug: "Viewer Renders After USD Reload". Found while gating M715 - Utility Raster Motion Blur on a real RTX 3060 (profiles in `.local/vast/runs/cloud-gpu-20261207T173351Z/out/{m715-fused,m715-unfused}/profile.jsonl`, `viewer_request` seq 289 and 219-273). After a USD file change, the first viewer request can render nothing, and no further request follows, so the viewer keeps the previous stage's frame indefinitely. It happened four times across fused and unfused runs, so it is not tied to the renderer path.
  - **Signature:** the profile shows `viewer_frame_args`, `rod_lookup`, `viewer_prepare` and `viewer_frame_produced`, with no `request_pass` or `viewer_frame` record and no later request.
  - **Timing:** it drops whenever USDRead's `layer_author` finishes on a worker thread after the main thread's `viewer_args`. It renders when `layer_author` finishes inside `viewer_args`.
  - **Likely mechanism (unconfirmed):** the input hash is taken in `viewer_args` from `getMetadata` (`Engine/ViewerInstance.cpp:3880-3881`) before the new layer is authored. The stale-hash check (`ViewerInstance.cpp:4936-4939`) then returns Redraw via `renderEndedWithoutImage`, and nothing re-requests a render once the hash settles.
  - **Fix direction:** re-request when the stale-hash path drops a frame, or take the hash after authoring.
  - **Regression test:** load stage A, then load stage B while authoring is slow, and require the viewer to show B. Probably on main since M748 - USDRender Progressive Viewer or earlier; check a main AppImage first.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-07T17:30:00Z — change-request
- refs: M626
- New viewer milestone (user approved 2026-12-07, M626 T4 option A; it changes F4 - Heavy Scene Viewer's present scheduling): "Viewer Presents Once Per Frame". It inherits M626's fps targets: trivial_cube_orbit well above 30 fps and million_copy_orbit ≥30 fps on a cloud RTX 3090 with vsync on, before/after in one sitting. M626's RTX 3090 orbit bench shows a trivial cube orbiting at 30 fps on both main and F41 (one segment on main hit 57.7). Consultant diagnosis: `paintGL` only shows the last finished frame; the owed frame starts on `frameSwapped` (or a 50 ms fallback, `Gui/SceneViewport.cpp` ~13946-13952, `kFrameStartFallbackMs`), and the fence's `pollPresent()` `update()` makes a second paint that presents it, so every new frame costs two vsync-paced swaps → 30 fps on a 60 Hz display. Fix direction: a camera move starts the owed frame immediately with no "reuse" paint; only `pollPresent` paints and swaps, keeping the frameSwapped wait for the first frame and resizes. Verify on a cloud GPU with vsync on: trivial orbit ≈ refresh rate, paints ≈ presented frames.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-07T10:30:00Z — change-request
- refs: M655
- New milestone in E10: "Icons For The Remaining Native Nodes". M655 - Geometry Submenus And Node Icons gave every geometry node an icon and added `Tests/gui/node_icons_present.py`. 37 other native nodes still have no icon (Metadata*, OCIO*, VDB*, Shuffle, Read, Loop and others) and are listed in the script's `KNOWN_MISSING` set. Draw centred icons for each with `tools/icons/render_node_icons.py` from SVG sources in `tools/icons/src/` (Lucide-based, ISC, credited in SOURCES.txt), empty `KNOWN_MISSING`, and make the script fail on any missing icon.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-07T09:00:00Z — change-request
- refs: M467
- New engine milestone, blocking M467.P3.T1 (user decision 2026-12-07: option B): "Raster In The Region Recorder". Give the GPU region recorder raster capability, so a node can record hardware-raster draws (M472 - GPU Raster Pipelines: RGBA32F additive attachment, drawIndexedIndirect) inside the region's own submission, ordered after upstream GPU work such as a GPU-resident aperture image input. It revisits the M472 compute/raster queue split (raster was opt-in through a separate context). The design must also let a node do a mid-region submit-and-readback (LensFlare reads per-ghost preprocess statistics back once per light), or show how such a node can avoid it. The node hook: an opt-in custom GPU render for Point/generator ops in StagedImageEffect, whose canRenderOnGpu/renderGpu are FINAL today and Custom ops are refused for ImageNode/GeneratorNode. Consumers: LensFlare (F31 - Lens Flares) first. Research the engine scheduler and M472 code before designing; put the queue-split trade-offs to the user.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-07T08:30:00Z — change-request
- refs: F39
- New milestone in E3, after F39 - Edge Extend Family lands: "Edge Mask On The GPU For Every Fill Node". M756 - EdgePush GPU Edge Mask added `StagedImageEffect::opPassesSourceLayer` and a GPU edge-mask path for EdgePush only. EdgeClamp, EdgeSmear, EdgePushVector and EdgeDistort still render their `edge.mask` plane on the CPU, which now matters because the Edge Mask Layer defaults to edge.mask (user, 2026-12-07). Give each the same hook override, a recorder using `recordEdgeMaskGpu`, and mask-plane CPU/GPU parity tests (F39 PR #606 review finding 2).
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-07T08:31:00Z — change-request
- refs: F39
- New small milestone in E3: "Edge Fill Sizes Respect Pixel Aspect". F39 PR #606 review finding 9: the edge-extend nodes' pixel sizes (erode, blur, push length) ignore the input's pixel aspect ratio, so anamorphic plates extend unevenly. Scale horizontal sizes by the PAR on CPU and GPU in every fill node and EdgeDetail, with tests on a 2:1 PAR plate. This changes output on anamorphic plates.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-07T01:30:00Z — change-request
- refs: M766
- New milestone (E23), "Roto Shape Creation Scaling": building 500 Roto shapes through the API takes ~20 s in release and ~100 s in debug (measured as per-test setup in `Tests/RotoHoverHitTest_Test.cpp` / `RotoOverlayDrawSpeed_Test`, M766 - Roto Overlay Draw Speed). Per shape: two internal nodes (OFX Roto effect + native Merge, `Engine/RotoDrawableItem.cpp:243,288`); `RotoLayer::addItem` → `refreshRotoPaintTree` reconnects every item on each insert (`Engine/RotoLayer.cpp:256`, `Engine/RotoContext.cpp:3585`), each via `findPreviousOfItemInLayer` copying the whole item list (`RotoDrawableItem.cpp:433`) — ~4e7 list-node copies over 500 inserts; `retargetRotoPaintTree` walks the tree per insert; `generateUniqueName` (`Engine/RotoCurveContext.cpp:453`) tries Name1, Name2… each searching all items (~2e7 locked compares); `selectInternal` refreshes proxy knobs/transform ties over the whole selection per select (`RotoCurveContext.cpp:1302`), quadratic for select-all. Goal: linear-time creation/selection (batch the tree refresh, O(1) neighbour lookup, counter-based unique names, one refresh per selection change), with a scaling test. Then shrink the M766 RotoHoverSpeed* timing targets' setup (each ~100 s in debug PR CI today).
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-07T01:30:00Z — change-request
- refs: M595
- New small cleanup milestone in E3, after F39 - Edge Extend Family lands: "Shared Fill Kernel Helpers". Review of M595 - Native EdgeDetail (PR #603, finding 6, deferred) found `kAlphaEpsilon` and `straightColour` duplicated across six Slang fill kernels in the edge-extend family, most of which don't import `edgefillkit`. Move them into one shared Slang module that every edge kernel imports, and keep the CPU/GPU parity tests green for EdgePush, EdgeClamp, EdgeSmear, EdgePushVector, EdgeDistort and EdgeDetail.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-06T21:30:00Z — change-request
- refs: M766
- New milestone outside F25 - Overlay Flow (user, 2026-12-06: "merge, file followup, outside of this feature as possible flake"), E23: "Lone Roto Bench Stalls". After M766 - Roto Overlay Draw Speed, the cloud roto bench (`.local/vast/runs/cloud-gpu-20261206T205358Z/out/m766`, EPYC 7K62, `tools/bench/gui/run.sh --host --preset overlay-warp` and `--preset overlay`) shows 2 stalls across all presets (was 33): all/100 one 63.7 ms with hover pen 0.4 ms (not hover), and overlay/100 one 53.4 ms overlapping a single 15 ms roto hover (preset p95 0.45 ms). The previous sitting (20261206T135436Z) had one ~53 ms stall in overlay/30 instead, so they move between presets and may be VM/bench noise. Goal: attribute each from `stalls.jsonl`/`overlay-draw.jsonl`/`natron.log` (GC, Python, cache eviction, X server, the bench's own work), fix any product cause, or show they are bench/VM artifacts and make the bench say so. Follow the user rule that viewer stalls are not a known limitation.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-06T20:55:00Z — change-request
- refs: F24
- Flaky test from main, seen gating F24 - Deep Rendering (run 47686442809, release, a17671f468; passed in the previous gate on the same code): `WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort` failed at `Tests/Native/WarpChainAbortLatency_Test.cpp:641` with "Roto never reached RotoFeatherRows" (`probe->units == 0`). The abort landed before Roto's feather loop (`Engine/RotoFeatherRaster.cpp:288`, `AbortPollHook::reached`) was entered, so the own-loop probe saw no unit; M818 - Warp Chain Abort Test Flake did not cover this case. Fix in the test: when the probe saw no unit, treat the attempt like a render that finished first (retry with a later abort, or abort from the hook at the first unit as the in-loop tests do) rather than failing. Small E14 follow-up.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-06T17:30:00Z — change-request
- refs: M722, M748
- New milestone, priority, a main regression: "Selection Halo Follows Placed Nodes" (E23). The user saw it in M748 - USDRender Progressive Viewer's UAT on 2026-12-06: node selection highlights draw in the wrong place, often around the Viewer node, and the wrong size even there. Cause, from a code diagnosis (not reproduced yet): M722 - Edges Draw Over Selection Halo (e407ff1d1f, #508) made the halo (`NodeGui::_stateIndicator`) a sibling item that the node moves by hand in `itemChange(ItemPositionHasChanged)` (Gui/NodeGui.cpp ~664-667). But `initialize()` places the node (`applyNodeGeometryAndOverlayColor` → `refreshPosition` → `setPos`, ~572, and `resize` → `refreshPosition` ~559/1675) before it sets `ItemSendsGeometryChanges` (~573). So any node placed that way (loaded projects, pasted nodes, scripted creates with a position) never syncs its halo, which stays at the pre-placement spot near the group origin. Fix: right after `setFlag(QGraphicsItem::ItemSendsGeometryChanges)`, add `if (isStateIndicatorSibling()) { syncStateIndicatorTransform(); }`, and/or sync in `refreshPositionEnd` (~1683). Don't move `setFlag` earlier: `itemChange` writes the position back to the internal node. Regression test: load a saved project, or create a node with a stored position, select it, and check that the halo rect matches the node's scene rect (GUI script, Xvfb). Also check group children and multi-instance children (~575+). Every main AppImage since 2026-12-03 has the bug.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-06T09:00:00Z — change-request
- refs: M766
- Follow-ups from M766 - Roto Overlay Draw Speed. (1) Adaptive overlay curve density ignores zoom from a downstream linear transform drawn through the GL modelview: under a 2× downstream scale-up, Roto overlay curves get about one point per 8 screen pixels instead of 4. Fold the modelview scale into the pixel size `drawCurvesOverlay` passes to `Bezier::getOverlayPolygons` (needs a viewport accessor in Gui). (2) Two more flaky remote tests: `VolumeRenderCycles.TheStageRateScalesTheVelocity` failed once (run 47614746474) and passed on rerun, then failed again in run 47669062630 with `VelocityBlursTheVolume` failing its in-job rerun (blurred darkening ~5e-5 vs 0.081, i.e. no blur at all); the same tests also failed on the f22ship and m264 lanes, so it is not lane code; `VolumeRenderMoonRay.AnRgbEmissionFieldGlows` hung in MoonRay start-up (`mcrt_computation::Watcher::boot`, phase 'start', 300 s timeout, run 47615702338), the same family as the MoonRay engine hang filed on 2026-12-06T01:20. A third instance: `USDRenderMoonRayDeepTest.DeepMaxSamplesCapsEveryPixel` in M769's debug PR CI (run 47661688877) stalled 150 s in 'render deep' with the execComp process idle (state S, render threads sleeping, no DeepBuffer frames); its in-job rerun passed. (3) PR #596 review (deferred nit): `OverlaySupport::beginDrawListBatch` opens a GL pass (glPushAttrib/glPushClientAttrib + state setup) even while `ViewerGL` is collecting scene overlays (`beginOverlayCollection`), where `drawOverlayDrawList` returns early, so each scene-overlay refresh pushes and pops the attribute stacks with no draws. Skip beginPass/endPass while collecting, keeping the depth counter balanced (`Gui/ViewerGL.cpp` ~4726).
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-06T09:00:00Z — change-request
- refs: M637
- Pre-existing GUI failure found while gating M637 - User Knob Property Persistence: `Tests/gui/m114_rebuild_undo.py` fails 9 of 40 (state tuple's first entry, the plugin-params compare, is False after the rebuild and throughout undo/redo), and fails identically on an AppImage without M637 (from-run 47564976232, script at main 4a5962d6ab). Last green 2026-10-24/25. Edit 1 (Blur Size = 7) does land; likely cause (unconfirmed): deleting the current User tab moves Qt to the Info page, whose refresh rewrites the non-persistent, non-undoable `nodeInfos` (`Gui/KnobGuiContainerHelper.cpp` ~1218-1235, `Engine/Node.cpp` ~9274), which `plugin_values` doesn't exclude. Fits M631 - Main GUI Check Failures, or a small new milestone: print the differing keys, then fix test-side (exclude `nodeInfos`/Info knobs) or product-side (don't refresh Info when the deleted tab was current).
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-06T02:40:00Z — change-request
- refs: M765, M764
- New milestone, "Per-Node Abort Latency Isolation" (E14; user OK 2026-12-06). `WarpChainAbortLatencyTest`'s per-node tests (Tests/Native/WarpChainAbortLatency_Test.cpp, `measure()`) render with the cache bypassed for the whole chain, because the bypass flag is passed upstream (ParallelRenderArgs.cpp ~503). So the timed and aborted renders recompute every node above the target, and the abort can land in any of them. For STMap, last in the chain, it probably rarely lands in STMap itself. The tests therefore bound "chain up to the node" latency, not the node's own. Goal: each per-node test times and aborts only the target node's own work. Render with the cache on and evict only the target's cached image (or give upstream a pre-rendered cached input), so the abort lands in the target's loops. Keep the 500 ms bound, the mid-render guarantee (retry shorter delays; fail if the render finished first) and the post-abort correctness check, and keep the suite fast in debug under parallel ctest. The in-loop tests that M765 added, which abort at the first unit through AbortPollHook, already isolate their loops, so this is about the timer-based tests only.
- applied 2026-12-07 by /cat-plan: no milestone — M818 - Warp Chain Abort Test Flake already isolates per-node renders (cache + removeAllImagesFromCache, own-loop probes).

### 2026-12-06T02:30:00Z — change-request
- refs: F2
- New milestone, "Stale Hash Gaps In Scene Layer Keys" (E14). Found while fixing an intermittent render race in F2 - Native Shader Networks. A displacement-method edit sometimes rendered the old bump frame. Two causes were fixed on the F2 branch: authoring read the knob's lagging `hasModifications()` flag, now replaced by `KnobI::differsFromDefault()`; and `SceneLayerEmitter::getKey` folded in stale stored hashes of extra hash sources, now refreshed in `getKey`, with `keyStillValid` refusing reuse while any source is stale. Two gaps remain. (1) A window of a few microseconds between a knob's value store and its hash invalidation; checking `KnobContentWrite::isSettled()` in `keyStillValid` would close it, but the check is global and could defeat layer reuse. (2) `NetworkBuilder.cpp` (`appendNodeContentHash`) and `NodeGroup.cpp` ~1776 also fold in stored hashes, so their callers may have the same stale-hash gap. Goal: an edit can never render as if it hadn't happened, without losing memo reuse. Test: repeat the scene-edit golden tests under parallel load, plus deterministic hash-mark hooks like `Node::setHashMarkTraceForTesting`.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-06T01:20:00Z — change-request
- refs: none
- Two flaky tests seen on remote gates on 2026-12-05, neither from the milestone gated. (1) `Backends/NatronUtilityCancelLatency.AStopCutsAHugeMeshsFrameShortWithinTheBound/0` (Cpu): a stop 100 ms into the frame took 505.8 ms against the 500 ms bound (run 47568656749, M258 - MoonRay Deep Output's gate); the other stop points took under 4 ms, so it looks like one slow cancel check on a busy runner. (2) `USDRenderMoonRaySubdivisionTest.ADicingCameraThatMissesTheMeshCoarsensIt`: MoonRay's render thread never finished, watchdog dump after 150 s in phase 'render', abort (run 47572316574, iteration 4 of 10; an earlier gate hit a 300 s ctest timeout on the same test). Both need a milestone: find the cancel check that misses the bound, and why MoonRay's render with a dicing camera that misses the mesh can hang.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-06T00:30:00Z — change-request
- refs: M689
- Pre-existing defect found while building M689 - Photo Batch Export Presets: `ProcessHandler` starts a background render with the writer's script name (`-w <name>`), so a Write node inside a group can't be rendered as a background process. Affects every background-render caller, not only photo export. Needs a small new milestone, or a task in whichever milestone owns render scheduling (M601 - Every Render A Scheduler Task area): pass the writer's fully qualified name and resolve it in the render process; check: a project whose only Write sits inside a Group renders in the background.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-05T23:40:00Z — change-request
- refs: M542
- Follow-up deferred from M542 - PyroSolver Node And Sourcing's review (PR #571), for F35 - Pyro (fits M548 - Pyro Quick Setups And Checkpoints or a small new member): the timeline cache line and the viewer's solved-frame display only look at `GeoSolverEnd` (`Gui/TimeLineGui.cpp`, `Gui/ViewerTab.cpp`), so `PyroSolver`'s cached frames don't show on the timeline. Generalise them over the shared `GeoSolverWalk` helper (Engine/Nodes/Loop/GeoSolverWalk.h, extracted in M542) or a solver-cache interface both nodes implement; check: play a PyroSolver 1–24 and the timeline shows frames 1–24 cached, an edit clears them.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-05T23:00:00Z — info
- refs: M508
- Re-filed by /cat-plan from a 20:30 change-request ("Dope Sheet Adds Roto Shapes Incrementally"), which duplicates M508 - Incremental Roto Dope Sheet Rows. An extra repro for its gate: M766 - Roto Overlay Draw Speed's GUI test, building 500 shapes with the Roto's settings panel open, saw `DopeSheet::onCurveContextItemsChanged` (`Gui/DopeSheet.cpp` ~1350) call `DSNode::rebuildItemRows` (~2310–2409) per new shape, deleting and recreating every row and reconnecting signals, with a cleanup loop searching the full row list per entry: at least quadratic, about 381 squares in 10 minutes under Xvfb. Useful check: adding the 500th shape to a 499-shape Roto with its panel open costs about the same as adding the first.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-05T22:30:00Z — change-request
- refs: M437
- Follow-ups deferred from M437 - CardProject25D's review (PR #570), for a new F25 milestone "CardProject25D Follow-ups": (1) the GPU single-map lens path still falls back to CPU: solve the inverse on the CPU from the existing cache, upload it as a 2-component offsets field to the existing map binding, and add a GPU parity test recorded in the published image; (2) no test drives a held-frame edit through the live viewer: add an `m437_cardproject25d.py` roto-hold step that drags a control point at the pan frame and asserts the Bezier keyframe lands at the projection frame; (3) mouse clicks on a held node's viewer-toolbar buttons (e.g. set-keyframe) still act at the timeline frame while keyboard shortcuts act at the held frame: route the toolbar button actions through the viewer's resolved placement for that node.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-06T00:30:00Z — change-request
- refs: none
- Follow-up (from M409 - Particle GPU Path): pipeline warm-up in the GPU framework. lavapipe (CI) and possibly real drivers compile a compute pipeline at its first submit, inside `GpuRecordContext::submitAndWait`'s 30 s device timeout. A large kernel (PopCollide's before it was slimmed) timed out on first use and silently fell back to the CPU. Proposal: create/compile pipelines ahead of the first timed submit (or exclude pipeline creation from the timeout, or give the first submit of a pipeline a longer limit), so a big kernel never fails or falls back on its first frame. Engine-wide `Engine/Gpu` change; affects every kernel.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-06T02:19:38Z — change-request
- from: natron-executor-networked-1
- refs: M478
- body: New milestone "Lens Focus Groups And Breathing" (E24, after M478 - Cinema And Vintage Lens Prescriptions). Traced lenses currently focus by shifting the image plane only, so focus breathing and close-focus behaviour of real lenses (moving inner/floating groups, front-anamorphic focusing cylinders that keep X and Y focus together) are not modelled; M478's anamorphic reconstructions show an X/Y focus split at close focus as a result. Goal: support multi-position focus in prescriptions (the patent tables' variable gaps per focus distance, as in the Leitz Prime and Master Prime examples, and Zemax multi-configuration focus) in Engine/Optics, the bundled lens format/converter, the lens tables and ZDefocus's focus control, so breathing and close-focus aberrations follow the real design. User asked for this follow-up on 2026-12-05.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-05T23:59:00-05:00 — change-request
- refs: none
- New E2 milestone, suggested name "GUI Watchdog Native Stacks": when the GUI-test watchdog (Tests/gui/guitest.py / run-gui-test.sh) times out, it records only Python faulthandler stacks, so a hang inside a C++ call (a modal dialog, a blocking quit) can't be told apart from a deadlock. Also record the active modal widget (QApplication.activeModalWidget() title/text) and, where available, native stacks (eu-stack or gdb batch) of the Natron process. Found in M631 - Main GUI Check Failures, where m275's hang at app.resetProject() had to be diagnosed by inference.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-06T19:30:00Z — change-request
- refs: none
- Pre-existing test weakness (found during M586 - USD Component Builder): `NatronUtilityLights.RaysThatMissShowTheDomeBesideGeometry` in `Tests/Scene/NatronUtilityLights_Test.cpp` checks that "the dome lights the ball" at a pixel the unit ball does not cover (rays through the centre pixels pass ~1.1 units from the axis), so it passes off the dome colour of a miss. Fix the scene (a larger ball, as M586 did for its new tests with `kCentreBallRadius = 3`) so the check samples a real hit.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-06T16:30:00-05:00 — change-request
- refs: none
- New E9 milestone, suggested name "Live Texture Alpha In The 3D View": `LiveTextureStore` un-premultiplies and colour-fills every live texture unless the consumer sets `live.premultiplied`, because Storm re-multiplies via opacity. `SceneDisplayBinding` (the 3D viewer showing a node's image directly) authors no opacity, so any premultiplied source with partial alpha other than Paint Only (e.g. Over Base paint, Reads of premultiplied EXRs, Roto/Merge outputs) shows straight colour there. M819 - Texture Painting UAT Round 1 flagged only Paint Only sources (`isPremultipliedPaintSource`, SceneNodeAuthoring). Decide per consumer from the source's real premultiplication state and add a viewer readback check.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-06T21:30:00Z — change-request
- refs: none
- Follow-up from merging main (F42 - Geometry USD Bridge Controls) into F41 - Native Geometry Scene Index: `GeoSceneIndex::sameOptions()` (`Engine/Nodes/Geometry/GeoSceneIndex.cpp` ~516) compares only `rootPath`, `packedMode`, `defaultPointWidth` and `inputScene`, ignoring the ~40 `GeoUsdConvertOptions` fields F42 added. Harmless today (the viewer passes only default-option converters), but a non-default converter would be treated as unchanged and serve stale data. Small milestone: compare every option (or an options hash) and add a unit test that a changed option re-serves. Suggested name: "Scene Index Option Compare", epic E9, after F41 lands.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-06T16:30:00Z — change-request
- refs: M586
- Follow-up from M586 - USD Component Builder's PR #597 review (finding 6, deferred): the USDComponentGeometryVariants / USDComponentMaterial working-variant selection layer is a view-only edit, but a plain USDWrite still writes it unless Strip Layers Above Breaks is on (USDComponentOutput always drops it). Proposed small milestone "View-Only Layer Entries": a view-only flag on SceneLayerEntry that every writer drops, carried through hashing, USDMerge and the export plan, with USDWrite tests.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-07T01:30:00Z — change-request
- refs: none
- New Feature "GPU Dab Rendering" (user decision 2026-12-07, recorded in M819 - Texture Painting UAT Round 1's Decisions): make 3D texture painting interactive on every machine from N100 laptops to workstations by rendering dabs on the GPU instead of CPU texel splatting. Targets (user, p95, drag paced at 60 Hz, 4K UDIM tile): pen-down → first dab drawn ≤ 33 ms; move → displayed frame ≤ 16 ms; pen-up → final frame drawn and paint idle ≤ 50 ms. No provisional screen-space overlay (user chose exact GPU paint). Consultant sketch, about 3-4 milestones: (a) texel-space GPU dab rasteriser with depth-map visibility plus a parity test against TexelSplat (L); (b) paint written straight into Storm's UDIM texture, removing patchFrozen and the sub-upload/mip readback (StormPtexBudget.cpp glGetTextureSubImage per mip) (M-L); (c) undo tiles read back on first touch, pages/EXR synced asynchronously at pen-up (L); (d) clone, smear and the other brushes (L). Baseline numbers and bench: M819's Decisions (GPU-VM runs cloud-gpu-20261206T215750Z and cloud-gpu-20261207T004419Z), bench Tests/gui/m819_paint_perf.py with phase timers, run via the cloud-gpu skill. GPU dab rendering was Out of scope for M819, which ships with interim numbers. Builds on F11 - Texture Painting (land after it, or join it, at /cat-plan's call).
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-07T02:30:00Z — change-request
- refs: M774, M806
- From M773 - OpenVINO CPU Backend's elaboration (natron-executor-3; see M773's Decisions 2026-12-07): OpenVINO becomes the CPU engine reading `.onnx` directly, and the manifest moves to schema 3 with per-format packages (`packages.onnx` required, `packages.ncnn` optional). Please amend: (1) M774 - Remove ONNX Runtime must keep the `.onnx` test fixtures and `tools/ai/make-test-models.py`'s ONNX output (OpenVINO tests use them), must not try to delete `eAiDeviceOpenvino` (M773 removes it), reduces AI devices to Auto/CPU/Vulkan, and only removes the ORT interim branch in `forModel` (OpenVINO has no ORT dependency). (2) M806 - ncnn Flow Model Re-export's publish step (P3.T2) writes both `packages.onnx` (the re-exported ONNX) and `packages.ncnn` for each re-exported model in schema 3, not ncnn-only entries. Also (3) M805/M806 Deps: they currently follow M804 only; if they edit the manifest schema they should also follow M773.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-07T18:30:00Z — change-request
- refs: M806
- From M804 - ncnn Segmentation Re-exports (natron-executor-3): the re-exported SAM 2.1 packages carry a host prompt-encoder weights file `prompt_encoder.bin` (named by the config.json attribute `prompt_encoder`, with `prompt_points: 32`), and SegNext's config gains `click_radius: 5`. M806's publish step must list `prompt_encoder.bin` in each SAM package's manifest `files` and keep those config attributes. Until M806 publishes, Object Select is broken on the F49 Feature branch (Segmenter refuses the old-signature decoders), so M806 should follow M804 promptly; main is unaffected.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-07T19:40:00Z — change-request
- refs: none
- Main bug (found on F11 - Texture Painting's ship gate, natron-executor-3): `Tests/gui/m362_geometry_operators_ii.py`'s `problem(node)` treats any persistent message as an error (`node.getPersistentMessage()`), but F42 - Geometry USD Bridge Controls (79c8ac7210) made GeoToUSD post an info-level "Prims written:" report via `setQuietInfoMessage`, so the check "[GeoToUSD] the GeoToUSD cooks without an error" fails on main too. Fix: expose the persistent message type to Python (or add an error/warning-only accessor) and have scripts ignore info messages. Small milestone or fold into a main-fix batch.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-07T21:10:00Z — change-request
- refs: M806
- From M773 - OpenVINO CPU Backend (natron-executor-3): OpenVINO (and ncnn) can only cancel a run between graph nodes; an ONNX `Loop` runs its whole body as one node. `optical-flow-searaft-m` takes an `iterations` input and may contain a `Loop`, in which case a render abort waits for every iteration on the current tile (possibly seconds on large tiles), against the "renders cancel fast" rule. M806's SEA-RAFT re-export should check for a Loop and unroll it (or split iterations into separately-run steps the host drives) so abort latency stays one node.
- applied 2026-12-07 by /cat-plan inbox drain (new rows M822–M845, folds into M678/M774/M805/M806/M810/M812).

### 2026-12-07T22:30:00Z — change-request
- refs: M806
- From M773 - OpenVINO CPU Backend's review (finding 5, natron-executor-3): `Segmentation.cpp` opens the decoder with plain CPU options and no ONNX counterpart path. Once M806 publishes ncnn packages for the mask models, the encoder can fall back to ONNX/OpenVINO while the decoder runs on ncnn CPU, a mixed pair the routing table doesn't describe. When M806 adds those packages, route the Segmentation decoder through the same formatFor/forModel path as its encoder (same engine for both halves).

### 2026-12-07T23:10:00Z — change-request
- refs: M627
- Flaky test on main, seen in M627 - Native Geometry Viewer Cook Fixes' PR CI (run 47927876975, debug Test job, head af5f0eb28d): `USDRenderRefineTest` failed once and passed on the automatic repeat. M627 doesn't touch USDRender; M748 - USDRender Progressive Viewer recently changed the area. A small E14 follow-up: find the race (log in that run's Test job) and make the test deterministic.

### 2026-12-08T17:30:00Z — change-request
- refs: none
- Flake (likely for M835 - Gate Flakes And Weak Checks): `WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort` failed in M445 - USDOpenPBR Node's remote gate run 48112128879 (`WarpChainAbortLatency_Test.cpp:641`, "Roto never reached RotoFeatherRows": probe->units == 0). M445 touches no Roto code, and the test passed in the F26 sync gate on the same base. It is the M818 - Warp Chain Abort Test Flake test again: the probe can miss the feather stage, so the abort-latency check has nothing to measure.

### 2026-12-08T15:00:00Z — change-request
- refs: M294
- Flake (likely for M835 - Gate Flakes And Weak Checks): `RotoPaintDirectCompositeTest` hung in M294 - ZDefocus Engine Revisit's remote gate run 48071037856 (release Test job). ctest's 45-minute step timeout killed the whole suite before it finished, so the logs were lost. M294 doesn't touch roto. Give the suite a per-test timeout so a hang fails only that test, and find the hang.

### 2026-12-08T13:00:00Z — change-request
- refs: M470
- Small cleanup from M470 - LensFlare From USD Lights' review (PR #626, finding 9, deferred): the scene camera-menu refresh code is copied in LensFlare, USDProjectUV and USDProject3D. Factor it into one shared helper (SceneCameraPathKnobs / SceneMenuRefresh) and switch all three, with no behaviour change.

### 2026-12-08T03:00:00Z — change-request
- refs: none
- New milestone, "MaterialX Translation Cost" (E9, ideally in F26 - MaterialX Rendering before its UAT). M442 - MoonRay MaterialX Backend's `MtlxTranslationScale.ColdSyncAndOneParameterEdit` measured, on a release CI runner with 100 standard_surface materials: 187 ms cold translation per material (18.7 s for 100; a 2000-material scene would take about 6 minutes) and 180 ms for a single-parameter edit. hdMtlx's `HdMtlxCreateMtlxDocumentFromHdMaterialNetworkInterface` deep-copies the 2807-element standard library per material terminal (`hdMtlx.cpp:786-787` → `Document::importLibrary`), 55 ms per material, 29% of the cost; the rest is unexplained (the watchdog stack once pointed at `Session::~Session` tearing the copy down). Goal: profile translation (Engine/Nodes/Scene/Mtlx/MtlxTranslator.cpp `translateTerminal`, MtlxSceneIndex), then either build per-material documents against one shared library (replacing hdMtlx's document builder with a Natron one that calls `setDataLibrary`) or cache per-network results, so cold sync scales to thousands of materials and an edit re-translates in a few ms. Check: the same test at 2000 materials, cold under a budget the user sets, and parity/golden suites for Cycles and MoonRay unchanged.

### 2026-12-08T06:30:00Z — change-request
- refs: none
- New milestone "Geometry Drag Transform Preview" (E9; deps: F41 - Native Geometry Scene Index landed). While a GeoTransform handle (or another transform-only geo handle) is dragged, the Storm viewer moves the served native prims with a scene-index xform override at draw rate, until the cook for the written knob value syncs, mirroring the existing USD transform drag preview (`previewTransformDrag` / `clearTransformPreviewAfter` in Gui/SceneViewport.cpp). Exact only when the viewed node is that GeoTransform with an empty group; otherwise falls back to the normal cook path. The user accepted that the drag briefly shows a preview rather than the node's exact output (decision 2026-12-08-f41-uat-round-1-fixes). Motivation: F41 UAT round 1 — at 1M points every drag step re-cooks and re-uploads every point, so the handle can't follow the pointer. Acceptance: a 1M-point GeoTransform handle drag follows the pointer at draw rate on the N100; on release the viewer shows the cooked result with no jump; a non-eligible chain behaves as today. Also worth a separate node milestone: GeoScatter re-scatters on a Pscale-only change (cache sample positions keyed on the non-pscale knobs), and narrowing the scene sync's exclusive stage lock so `GeoSceneIndex::update` builds its snapshot outside it.

### 2026-12-08T05:00:00Z — change-request
- refs: F45
- Three new members for F45 - Photo Library (E29), from the user's UAT round 1 and decisions in DECISIONS/2026-12-08-f45-uat-round-1.md. Owner: natron-executor-7 holds F45 and will run them before F45's UAT round 2.
  1. **"Photo Default Raw Take"** (Deps: F45 branch as is). A new take of a raw file opens a complete develop: the default RawDevelop chain (reuse the GUI-less chain builder the loupe got in the UAT fixes), denoise nodes behind Switches (default "none"; profiled DenoiseProfiled and neural RawNeuralDenoise as branches), then a NativeWrite with Read Back (`kNatronWriteParamReadBack`) baking to `<image>.<take>.v001.develop.exr` beside the image — manual bake only; Read Back passes the live develop until the file exists; export (RenderOutputAttach/startWritersRendering) and thumbnails must never render the bake Write. Project range 1-1, project format = RawPrepare's cropped output format. Code: Engine/Photo/PhotoTakes.cpp `buildDefaultGraph` (~286) / `createTake` (~393). Check: a new raw take's graph and project settings; export/thumbnails/Paste Develop still work with the bake Write present.
  2. **"Stills Crop Node"** (Deps: member 1). A native crop for photos: rotation/straighten, aspect presets (original, 1:1, 4:5, 3:2, 16:9, custom, portrait/landscape swap), composition guides and handles in the viewer, output format = the crop rectangle. It sits in the default take after the develop, and its crop sets the take's project format. The existing Engine/Nodes/Transform/Crop has no rotation/aspect. Grep .local/docs crop references (and darktable's crop module, GPL-compatible) before designing; knob labels match script names; viewer shows data exactly.
  3. **"Photo Starter Templates"** (Deps: member 1). `.ntp` templates in a `PhotoTemplates` folder inside the user's Natron folder are listed in a New Take dropdown (replacing the plain QInputDialog at Gui/PhotoLibraryPanel.cpp ~2228) alongside the always-available built-in raw take; a default-template preference (replacing `_photoDefaultTemplate`, Engine/Settings.h ~753) picks the one Paste Develop and export of images without a take use (`buildTakeGraph`, PhotoTakes.cpp ~342).

## 2026-12-08T14:00:00Z — natron-executor-3: main's GPU-off nightly does not compile
`Build and test · release, GPU off` in nightly.yml fails on main (latest three runs): `Engine/Nodes/Scene/HydraRenderImpl.cpp:932/3191/3316/3317: incomplete type 'Natron::UtilityRenderBuffer'` — HydraRenderImpl calls `UtilityRenderBuffer` statics that `Utility/UtilityRenderBuffer.h` defines only under `NATRON_HAVE_GPU`. M843 - Paint Into Storm UDIM Texture carries a fix on its branch (needed to gate its GPU-off paint route); it reaches main when F11 ships. Whoever owns main may want the same fix sooner, or to take M843's commit.

### 2026-12-08T16:00:00Z — change-request
- refs: F40
- New milestone "USDEditTransform Handles After Rename" (E9). Renaming a USDEditTransform node and then renaming it back leaves the viewer's node handle tool drawing no handles. The op name is the script name. The rename cooks under the new name, and renaming back restores the old hash, so the viewer reuses its cached stage, while the node's latest result points the handles at `xformOp:transform:<NewName>`, which that stage doesn't have. Found by F33's gate (m602_viewer_toolbars, after the display label was removed and the script's label step became a rename); the step was dropped from m602 in F33. Update 2026-12-08: m602 also fails on main 64e5cb41a2 without any rename (the node handle tool draws no handles on /geo/mesh_0; gate run 48199031083). It probably comes from F42 - Geometry USD Bridge Controls (79c8ac7210), since m602 last passed before it on 2026-12-05. Fix the main regression too. Fix so the handle target always matches the shown stage after any rename; add a GUI check that renames there and back and still drags the handles.

## 2026-12-08T22:30:00Z — natron-executor-3: follow-up milestone for GPU (ncnn) optical flow
User decision in M806 - ncnn Flow Model Re-export: ship SEA-RAFT as ONNX only (OpenVINO on CPU) now, and do GPU flow on ncnn later. Please add a milestone under F49/E16 (or a later feature): run the unrolled SEA-RAFT on ncnn Vulkan. State at hand-off: tools/ai/export-flow-model.py `--unroll` writes an alternate-correlation ncnn source (batch 1, rank ≤ 4, no Tile/Range/ConstantOfShape/computed sizes); pnnx converts it cleanly (2/4/8 iterations; ncnn package ~403 MB) but ncnn executes it wrongly — Vulkan outputs inf at every size and CPU corrupts its heap (cloud-gpu-20261208T214151Z, gdb in out/flowdiag/gdb). Next step: per-blob ncnn-vs-ORT on Vulkan (tools/ai/ncnn-blob-compare.py) to find the layer (likely GridSample fed by the 81-way Slice/Concat grid, or the ones-MatMul size trick), then rewrite or report upstream. Alternatives named in M806: a host-driven refinement loop (encoder/step/upsampler as three models).

### 2026-12-09T03:00:00Z — change-request
- refs: M247
- New milestone "Project User Pages In Graph Ops" (E14, Deps: M247). Project user knobs (M247 - Project User Knobs And Root) on pages other than the Variables page are invisible to the edit recorder and diff/replay ops: SnapshotDiff/ApplyOps only carry project variables, formats and layers, and `SetUserKnobsOp` is per node. A recorded edit that adds, removes, reorders or changes a project user page or its knobs does not replay. Add the op (or `SetUserKnobsOp` with an empty node id) across Serialization/Ops, its YAML, Engine/GraphEditRecorder and GraphOpApply, with a GraphEditReplay test that adds a project user page and knob.

### 2026-12-09T14:45:00Z — change-request
- refs: none
- Flake (likely for M835 - Gate Flakes And Weak Checks): `USDRenderViewerRefineTest` stops a refine pass short. In M446 - MaterialX Builder Nodes' PR CI (run 48292561898, debug), `AViewerRequestThroughAMergeRefinesAndCachesOnlyTheFinalPass` failed at `Tests/Scene/USDRender_Test.cpp:4277` (`refinementProgress().samples` 61 vs `kRefineSamples` 64). Earlier, M446's gate 48238947548 failed `AViewerRequestTakesPartialPassesUntilTheFinalSamples`. Both passed when ctest reran them, and M446 doesn't touch progressive rendering. The final pass seems to be read before its last samples land.

### 2026-12-09T16:30:00Z — change-request
- refs: none
- `Tests/gui/m76_write.py` is broken on main. It fails at its first step, "[create-time save dialog] the Tab menu opens", against F26's gate AppImage (run 48168001386, main as of 2026-12-08; GUI run 48340572932) and against M861 - Photo Default Raw Take's build (48320354000; GUI runs 48339623254 and earlier). The script stops there, so none of its Write checks run. That includes the Render-button-under-Read-Back check, which M861 inverted to "enabled". Likely a Tab-menu or focus change in the harness or graph; fix the script so the Write checks run again.

### 2026-12-09T23:30:00Z — change-request
- refs: F45
- Intermittent hang: `Tests/gui/photo_library_culling.py` blocked for about 230 s in `app.resetProject()` (line 285, after New Take and Version Up) until its 240 s watchdog, in M863's gate 48411170647. It passed 53/53 against the same build on re-run (48426876788).
- The take's `.ntpz.lock` was never removed, so `Gui::abortProject` stalled before `Project::doResetEnd`. The main thread was in C++ (a nested event loop or a blocking wait), not in the script's prompt timer.
- Suspects: a modal other than a "Save changes" box, or a blocking wait in project teardown (`aboutToDestroyProjectNodes`, the loupe release, `quitAnyProcessing_blocking`).
- Next step: make the script run the reset from a `QTimer.singleShot` and report any active modal on timeout, so the next occurrence names the blocker.
- applied 2026-12-14 by natron-executor-7: the reset diagnostics it asked for exist (modal/popup report) and native-stack dumping was added (ab2acadc13 on feature/f45-photo-library); the hang itself is tracked by the 2026-12-14T06:20:00Z entry.

### 2026-12-14T09:40:00Z — info
- refs: M775
- Test failure (M775 - Build Download Mirror, mirror-only gate run 49243419297 on 6071c211d4): `LensfunLink.VersionNamesThePinnedCommit` failed (expected and actual both print "f"); 1 of 1402, still failing on rerun. Branch regression from fetch-assets.sh moving to snapshot fetches; being fixed on the milestone branch.
- applied 2026-12-14 by natron-executor-4: fixed on the milestone branch in edabb1787d (Tests/CMakeLists.txt reads the lensfun pin from pins-assets.json); re-gates green.

- change-request (natron-executor-4 → owner of M664 - Delegate Light Unit Parity), refs: M664: M777 - Scalar Primvars And MoonRay Unwrap merged to main (95d3b04afa) with a new `openmoonray` pin in `tools/ci/local/deps/pins-image.json` (hdMoonray 81e0333027c9 on branch natron/m777-primvar-unwrap: scalar/size-1 array unwrap in ValueConverter.cc, `restoreVisibility` in GeometryMixin.cc; openmoonray a0327b80ce35, version `a0327b80ce35-1`) and `Engine/Nodes/Scene/Shaders/manifest/moonray.json` updated. M664 also re-pins openmoonray: rebase its hdMoonray commit onto 81e0333027c9, re-mirror, and re-pin before merging, or it silently drops M777's fixes.
  - applied 2026-12-18 by natron-executor-2: M664 hdMoonray branch natron/m664-light-parity is based on 81e0333 (see M664 Decisions).

### 2026-12-14T06:20:00Z — change-request
- refs: F45
- Must fix before F45 - Photo Library merges (user, 2026-12-14: UAT round 2 now, fix in parallel). `Tests/gui/photo_library_culling.py` hangs in `app.resetProject()` after New Take → Version Up: seen in M863's gate 48411170647 and the F45 ship gate 49199029942 (b575faf00a); re-runs passed (48426876788, 49221598866). The main thread is hard-blocked in C++ with no event loop (the script's 60 s Qt-timer reset timeout never fires; only the 240 s faulthandler watchdog does), no modal or popup, `.ntpz.lock` left behind, so the block is before `Project::doResetEnd`. Unproven hypothesis (opus read): `GuiAppInstance::aboutToDestroyProjectNodes` → `PhotoLibraryPanel::closeLoupe` → `PhotoLoupe::release` (`Gui/PhotoLoupe.cpp` ~502-515, ~714) restarts a viewer render, which races `Project::closeProject_blocking` → `quitAnyProcessing_blocking` → `waitForEngineToQuit_enforce_blocking` (`Engine/Node.cpp` ~4013). Since ab2acadc13 the script dumps `gdb thread apply all bt` to `native-stacks.txt` on a hang (GUI job has SYS_PTRACE); the gate AppImage is stripped, so disassemble Natron.bin frames or use --debug-symbols. Next: re-run the culling script until it hangs, read the stacks, fix.

### 2026-12-17T00:40:00Z — change-request
- refs: M836
- Test failure: `Tests/gui/m114_rebuild_undo.py` fails 9 of 40 checks on the AppImage of run 49922113033 (M749 branch, base 965fcb2ffc), with both main's harness (control run 49938478749) and M836's. After the rebuild the first of four edits is missing (state `(False, True, True, True)`), and the undo/redo checks after it fail in turn. It is not on the list of known main failures (m286, m364, m381); find which change broke it and plan a fix.
  - applied 2026-12-18 by cat-plan drain: context or a branch's own failure being fixed there; no plan change needed

### 2026-12-16T01:20:00Z — info
- refs: M363
- Test failures in M363 - Geometry Display Extras full gate runs:
  - Run 49665198656: compile error, `TO_DPIX` undeclared in `Gui/GeoVisualiserPanel.cpp`.
  - Run 49669794811: compile error, `<QImage>` missing in `Tests/Scene/USDPreviewSurfaceStorm_Test.cpp`.
  - Run 49675738920: compile error, unqualified `GarchGLApiLoad`.
  - Run 49678721001: runner OOM at the `Tests` link (`ld` signal 9). A retry built.
  - Run 49681938388 ctest:
    - `GeoDetailTest.GeometryHeadersIncludeNoPxr`: `GeoAttribRamp.h` used `GfVec3f`.
    - `USDPreviewSurfaceStormTest` multiply-on: G and B 0.16, a specular highlight.
  - Run 49681938388 GUI:
    - `m363_visualisers` "Grey Colour visualiser repaints the grid": 0 surface-colour prims.
    - `m363_visualisers` "sizes change widths...": vectors re-authored on a colour change.
    - Million-point main-thread gaps over 100 ms: 194 ms in the template test, 153 ms in the visualiser test.
    - `m376_geo_playback` run 1: 2 refreshes two frames behind, ([(0.804, 21, 19), (1.047, 27, 25)]). This is a new shape, unlike the earlier wrap flake.
  - applied 2026-12-18 by cat-plan drain: context or a branch's own failure being fixed there; no plan change needed

### 2026-12-14T12:00:00Z — info
- refs: M845
- Test failures in remote run 49257444584 (fast, lavapipe, milestone/m845-gpu-clone-and-smear-brushes 9dd570bbb7), all regressions from that branch's own changes and being fixed in M845 - GPU Clone And Smear Brushes: USDTexturePaintTest.DirectPenStrokeLaidBetweenPointsNeverRestarts (node stays baking while the pen is held; ctest timeout), USDTexturePaintTest.AMoveAfterTheLastPaintFinishedIsPaintedWithoutTheMainThread and .AnAbortEndsAnInStrokePaintWaitingForThePen (new tests of the in-stroke baker wait, c3e389136a); GUI m710_stale_cue_hud (3D view 132 px in a 200 px pane, cue not shown), m709_unthreaded_viewer_close (context loss sets no engines aside), scene_viewer_budget ("[out of view] Polygon Limit 5600, framed": a demoted unit nearer than a kept one; cause under investigation, may predate the branch).
  - applied 2026-12-18 by cat-plan drain: context or a branch's own failure being fixed there; no plan change needed

### 2026-12-14T21:00:00Z — change-request
- refs: M845
- Test failure: `USDTexturePaintTest.PenStrokesTheGpuLaidCountAsFallbacksWhenTheStrokeFallsBack` failed twice in a row (once on its retry) in remote run 49360837743 on milestone/m845-gpu-clone-and-smear-brushes 86c5e202ff, at `Tests/Scene/USDTexturePaint_Test.cpp:2632`: gpuDabStrokes was 26, expected 25. One pen stroke was counted twice. M845 - GPU Clone And Smear Brushes is fixing it in-lane.
  - applied 2026-12-18 by cat-plan drain: context or a branch's own failure being fixed there; no plan change needed

### test-failure — 2026-12-15 — natron-executor-3
refs: M878
Gate run 49544606585 (milestone/m878-scene-index-material-bindings at 646e044847: F11 + main merged + M878):
- `USDRenderMoonRayDeepTest` passed only on retry (flake).
- `USDComponentThumbnailTest` failed twice.
- `scene_live_texture_udim.py`: 2 checks failed (tile 1001 never green).
- `m361_geo_pick.py`: 1 check failed (hover highlight).
- `m878_scene_index_binding.py`: 2 checks failed (tilt, unbaked stroke).
- `node_icons_present.py`: 1 check failed (missing Modify icons; fixed in 357e8a2b02).

All except the flake are being fixed in M878 - Scene Index Material Bindings.
  - applied 2026-12-18 by cat-plan drain: context or a branch's own failure being fixed there; no plan change needed

### test-failure — 2026-12-18 — natron-executor-3
- refs: M323
PR CI run 50372836037 (PR #686, M323 - SplineWarp Map Input): debug "Test" job failed at checkout cloning submodules (`Connection refused` from github.com). Same GitHub outage as the M317/M550 checkout failures; failed jobs re-run.
  - applied 2026-12-18 by cat-plan drain: context or a branch's own failure being fixed there; no plan change needed

- **Info for M550 - Classic Graph Shift-Drop Creation's owner (user, 2026-12-18, from M491 - Extra Input Picker UAT):** once M550 merges, M491 turns its `ConnectorCycle` into a general post-connect cycle: after any pipe connect, shift-scroll (and Up/Down) cycles the connection through the inputs (or a port node's outputs, by the end connected), and the created-node case moves from plain scroll to shift-scroll. Nothing changes in M550 itself; M491 is blocked until it lands.
  - refs: M550, M491 · type: info · from: natron-executor-5 · 2026-12-18
  - applied 2026-12-18 by cat-plan drain: context or a branch's own failure being fixed there; no plan change needed

- **Test failure in M201 - Trimap Removal gate 5 (run 50360887784), green on retry:** `RenderSchedulerConcurrentTest.AnAbortedRenderPublishesNothing` waited 120 s at `RenderSchedulerConcurrent_Test.cpp:887` with render() never entered and the scheduler idle. This is M201's own new test, failing again after gate 4's fix, and is being fixed on the branch.
  - refs: M201 · type: change-request · from: natron-executor-5 · 2026-12-18
  - applied 2026-12-18 by cat-plan drain: context or a branch's own failure being fixed there; no plan change needed

### 2026-12-15T23:10:00Z — info
- refs: M363, F25
- Test failures: (1) M363 - Geometry Display Extras Phase 1 gate run 49628426895: `Tests/gui/m363_template_display.py` "the template draws as a wireframe" 2 fails (label kinds empty); `Tests/gui/m376_geo_playback.py` run 1 one refresh off the timeline frame ([(2.479, 1, 60)]) — being checked against the template per-frame hold. (2) F25 - Overlay Flow m435 GUI re-gate run 49657982490: `roto-splinewarp-panels` "found the rendered corner" fails with the redesigned test geometry (test-only).
  - applied 2026-12-18 by cat-plan drain: context or a branch's own failure being fixed there; no plan change needed

### 2026-12-15T22:30:00Z — info
- refs: F25
- Test failures (F25 - Overlay Flow, GUI re-gate run 49654269618 against build run 49625592939): `Tests/gui/m435_overlays_through_warps.py` `roto-splinewarp-panels` 4 fails — clicks and rubber bands on Roto's drawn (warped) corner select nothing, both via fall-through and with Roto owning the slot; `roto-splinewarp` "drawn top edge within 1 px" missed by 1.6 px (passed 28/28 on the previous run of the same code, so possibly a flake). Being diagnosed on the Feature branch.
  - applied 2026-12-18 by cat-plan drain: context or a branch's own failure being fixed there; no plan change needed

### 2026-12-15T21:45:00Z — info
- refs: F25
- Test failure (F25 - Overlay Flow, UAT round 1 gate run 49625592939, GUI group 4): `Tests/gui/m435_overlays_through_warps.py` section `roto-splinewarp-panels` failed "the rubber band start (751, -40) is in the viewer". It is a test-geometry bug in the newly added section: the band starts ~80 px above a corner sitting 42 px below the viewer's top edge. Every other section passed. A test-only fix is in progress on the Feature branch; no product code is implicated.
  - applied 2026-12-18 by cat-plan drain: context or a branch's own failure being fixed there; no plan change needed

### 2026-12-14T23:30:00Z — change-request
- refs: M482
- from: natron-executor-2
- body: Test failures in the M482 - Geometry VOP Node gate on 86ae4a08e4 (fixed on the branch): KernelContextNodesTest and KernelGroupTest (test expectations), GUI geo_kernel_graph_workflow.py, kernel_group_ports.py, geometry_toolbar_menu.py. Recorded per the file-every-failure rule; no main-side action.
  - applied 2026-12-18 by cat-plan drain: context or a branch's own failure being fixed there; no plan change needed

### 2026-12-17 — natron-executor-3 — test-failure — refs: M550
`Tests/gui/graph_connector_goldens.py` fails 7 cases on main: merge_a_b_mask, switch_inspector, output_edge, edge_selected, kind_deep, kind_scene and kind_geometry. The goldens date from F2 (10d600deee), and the node icons changed after that in F44 (M654 Centred Node Icons) and F43 (USD icons). No commit re-recorded them. Found on the M550 gate (run 50091019021). A consultant confirmed that M550's edge changes don't affect drawing when no cycle is live.
- M550 re-records all 7 on its branch (2c09145f80), so main is fixed when M550 merges.
- edge_selected's 45 px difference (the selected node's arrow tips are about 0.5 px whiter) has no identified cause. Watch it if it moves again.
  - applied 2026-12-18 by cat-plan drain: context or a branch's own failure being fixed there; no plan change needed

### 2026-12-18T15:00:00Z — change-request
- refs: M664
- from: natron-executor-2
- body: Test failures in the M664 - Delegate Light Unit Parity gate run 50361439961 (4cca640bef, release, shard 2), both still failing on rerun: `USDRenderCyclesTest.KnobsAreLaidOutInGroups` and `USDRenderMoonRayTest.TableKeepsEveryScriptName` (+ MoonRay `KnobsAreLaidOutInGroups`). Stale test expectations for the new Light Unit Parity knob; being fixed in the lane. No main-side action.
  - applied 2026-12-18 by cat-plan drain: context or a branch's own failure being fixed there; no plan change needed

### test-failure — 2026-12-18 — natron-executor-3
- refs: M317
Remote GUI-only run 50375537087 (`--from-run 50354755000`, M317 - Traditional Keyer) failed in "Setup · pick GUI scripts" before any test ran: checkout fetch got `curl 56 GnuTLS recv error`, then `Failed to connect to github.com port 443` on both retries. Runner network flake; relaunched unchanged.
  - applied 2026-12-18 by cat-plan drain: context or a branch's own failure being fixed there; no plan change needed

### test-failure — 2026-12-18 — natron-executor-3
- refs: M550
Gate run 50358568942 (M550 - Classic Graph Shift-Drop Creation, release --appimage --gui at cd2f5a29c7): build passed, "Package · release AppImage" failed at checkout with `Connection refused` then HTTP 503 from github.com. GitHub-side outage, same hour as the M317 checkout flake; failed jobs re-run.
  - applied 2026-12-18 by cat-plan drain: context or a branch's own failure being fixed there; no plan change needed

### 2026-12-18 — infra: runner git checkout connection refused (natron-executor-6)
- refs: M717
- M717 gate run 50369896305, job "Test · 1 of 2": actions/checkout failed with "Failed to connect to github.com port 443: Connection refused" three times, then every step failed on a missing build dir. Local pushes failed the same way at the same time; a GitHub-side outage, not code. Rerun with --failed.
  - applied 2026-12-18 by cat-plan drain: context or a branch's own failure being fixed there; no plan change needed

### 2026-12-18T22:10:00Z — info
- refs: F26
- from: natron-executor-7
- The user added the ASWF Standard Shader Ball to the main checkout's `.local/StandardShaderBall/` (2026-12-18). Bind a material to `/standard_shader_ball_scene/shader_ball/material_surface` and render through `/standard_shader_ball_scene/camera`. Use it for the F26 - MaterialX Rendering renderer-material-settings member's screenshots and previews, and for MaterialX-vs-native shader comparisons. It is local only: never commit it or its EXRs. Details are in the agent memory `aswf-standard-shader-ball`.
  - applied 2026-12-18 by cat-plan drain: context or a branch's own failure being fixed there; no plan change needed

### 2026-12-18 — test-failure: MoonRay abort tests under MoonRay-only load (natron-executor-6)
- refs: M678
- M678 repeat run 50379153183 (release, ctest -R USDRenderMoonRay, then 50x repeat of USDRenderMoonRayDeepTest, 4 parallel): USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly and USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore failed and failed again on rerun; the repeat stopped at iteration 1 on USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond. Being diagnosed as M678.P1.T2.
  - applied 2026-12-18 by cat-plan drain: context or a branch's own failure being fixed there; no plan change needed

### 2026-12-18T21:40:00Z — info
- refs: M563
- Test failure (natron-executor-1): gate run 50382428148 on milestone/m563-usdsetattribute-tweak-modes (9ad895c7f1), release, shard 2: `SetAttribute3DTest.RemoveBlocksTheAttribute` failed twice (initial and rerun), `getRadius(stage, "/World/Large")` returned -1, expected the fallback 1. New test from M563 - USDSetAttribute Tweak Modes; being fixed on that branch. Every other test and both GUI scripts passed.
  - applied 2026-12-18 by cat-plan drain: context or a branch's own failure being fixed there; no plan change needed

- **Retry-only failures in M201 - Trimap Removal gate 6 (run 50373192833, 3484ac2880), all green on retry:** `WarpChainAbortLatencyTest` (known flake), `NatronUtilityRasterPart3` and `NatronUtilityRasterPart4` (known raster stall). For M835 - Gate Flakes And Weak Checks.
  - refs: M201, M835 · type: change-request · from: natron-executor-5 · 2026-12-18
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- **Test failures in M308 - Knob Label Cleanup gate 5 (run 50366898993, 3e8828033e):** `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed both attempts (the known MoonRay deep flake, for M835 - Gate Flakes And Weak Checks). `Tests/gui/m80_raw.py` timed out at 900 s with the main thread blocked in a modal `QDialog::exec()`, and `Tests/gui/m76_write.py` failed "the Tab menu opens". The two GUI failures are being diagnosed on the M308 branch.
  - refs: M308 · type: change-request · from: natron-executor-5 · 2026-12-18
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- **Test failures in M201 - Trimap Removal gate 4 (run 50320804814), all green on retry:**
  - `RenderSchedulerConcurrentTest.AnAbortedRenderPublishesNothing` (`started` false at :841). This is M201's own new test and is being fixed on the branch.
  - `WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort`, a known flake.
  - `USDRenderViewerRefineTest.AViewerRequestTakesPartialPassesUntilTheFinalSamples`, a refine-timing flake.
  - refs: M201 · type: change-request · from: natron-executor-5 · 2026-12-18
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- **GUI flake: `Tests/gui/m211_retouch.py` heal-drag** (seen in M308 - Knob Label Cleanup gate run 50329899614). Two checks failed: "the source offset follows the pen during the drag" and "the healed pixels change while the pen is down". The cause is a timing race. The check measured the source outline before the second Retouch's viewer toolbar was added, which happens one frame after the panel opens (`Gui/NodeGui.cpp:990-1002`). Adding it re-fits the viewer zoom, so the press missed the handle. Fixed on the M308 branch: the check now waits for the "Reset Clone Offset" button. Any other GUI script that measures right after opening a node panel with a viewer toolbar can hit the same race.
  - refs: M308 · type: change-request · from: natron-executor-5 · 2026-12-18
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- **Unpublished on-the-fly planes** (from M201 - Trimap Removal review, finding 8): planes a multi-plane effect allocates on the fly (`EffectInstance::allocateImageLayerAndSetInThreadLocalStorage` → `allocateImageLayer`, `Engine/EffectInstance.cpp` ~4410) still go through `getImageOrCreate` and are written straight into a published cache entry. Two renders of one key write the same buffer, and an aborted render leaves partial pixels cached. This predates M201, since the trimap never covered these planes. Route them through the private render + publish on success path that M201 added for the main output plane.
  - refs: M201 · type: change-request · from: natron-executor-5 · 2026-12-18
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- Flake in the M491 - Extra Input Picker gate 3 (run 50186214249): `WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort` failed at `WarpChainAbortLatency_Test.cpp:641` (`probe->units > 0`, actual 0), then passed on retry. The branch does not touch rendering. This is the known WarpChainAbortLatency flake, for M835 - Gate Flakes And Weak Checks.
  - refs: M491, M835 · type: change-request · from: natron-executor-5 · 2026-12-17
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- Dicing Camera motion samples for Natron Utility. Follow-up from M289 - Utility Adaptive Subdivision, review finding #10.
  - A named Dicing Camera dices from its current-frame transform only, because Hydra's `HdCamera` keeps no transform samples. The render camera already takes the maximum rate over the shutter.
  - Give the Utility delegate its own camera sprim that records transform samples (as `UtilityMesh` does for points), so a moving dicing camera also dices at the maximum over the shutter.
  - refs: M289 · type: change-request · from: natron-executor-5 · 2026-12-17
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- Flake in the M289 - Utility Adaptive Subdivision gate 4 (run 50136106357): `USDRenderMoonRayDeepTest.FogBehindAPresenceCardFlattensToTheColourOfTheSameRender` failed again, then passed on retry. It also failed in gate 3, so this subtest is now a repeat offender, for M835 - Gate Flakes And Weak Checks.
  - refs: M289, M835 · type: change-request · from: natron-executor-5 · 2026-12-17
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- Flake in the M289 - Utility Adaptive Subdivision gate 3 (run 50117267996): `USDRenderMoonRayDeepTest.FogBehindAPresenceCardFlattensToTheColourOfTheSameRender` failed, then passed on retry. This is the known MoonRay deep fog flake, for M835 - Gate Flakes And Weak Checks.
  - refs: M289, M835 · type: change-request · from: natron-executor-5 · 2026-12-17
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- Test failures in the M289 - Utility Adaptive Subdivision gate 1 (run 50085967287), not from that branch:
  - `USDRenderMoonRayDeepTest` failed `OpacityOnlyGivesFogTheCoverageOfFull` and `VolumeCompressionResMergesFogSamples`, then passed on retry.
  - `NatronUtilityRasterPart4` failed, then passed on retry.
  - These are the known MoonRay deep tolerance flakes and raster stall, for M835 - Gate Flakes And Weak Checks.
  - refs: M289, M835 · type: change-request · from: natron-executor-5 · 2026-12-17
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-17T16:30:00Z — change-request
- refs: M875
- Flakes in PR CI of M875 - Groups As Attributes (run 50059964060, debug), which touches no render code: `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore`, `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull`, `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (45.8 s; the branch predates M857 - MoonRay Deep Abort Timing Flake) and `USDRenderViewerRefineTest.AnEngineLostTwiceRendersTheFinalSamplesWithAWarning`. Add to the MoonRay deep tolerance work filed for M835 and the viewer refine flake already filed.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- Test failures in two release gates on 2026-12-17. None come from those branches' code: neither branch touches the MoonRay deep path.
  - M363 - Geometry Display Extras gate 15 (run 50038311954): `USDRenderMoonRayDeepTest` failed `FogBehindAPresenceCardHeldOutByACardMatchesTheFlatRenderOfTheCutFog` (3.3 s). Its ctest retry then failed a different subtest, `FogBehindAPresenceCardFlattensToTheColourOfTheSameRender`.
  - M491 - Extra Input Picker gate 1 (run 50039434306): the same test failed and passed on retry.
  - These belong with the MoonRay deep tolerance flakes in M835 - Gate Flakes And Weak Checks.
  - refs: M363, M491, M835 · type: change-request · from: natron-executor-5 · 2026-12-17
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-17T12:10:00Z — change-request
- refs: M875
- Flakes in the gate of M875 - Groups As Attributes (run 50035071323), unrelated to its change: `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` and `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples` failed and passed on the ctest retry. Gate 3 (run 50022853394) had `NatronUtilityRasterPart3` pass only on retry. Add them to the MoonRay deep tolerance flake work already filed for M835.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- New milestone (E9): UDIM Files In Cycles. A Read-based `<UDIM>` texture file on disk never reaches hdCycles' `ImageTextureNode::tiles`: the pinned fork has no UDIM handling under `src/hydra`, and `tiles` is only filled when a parameter of that name is authored. So Cycles renders UDIM files wrongly, and only live textures get the scene-index fix from M426 - UDIM Textures In Delegates. Fix it in the Cycles fork or a scene-index filter that sets `tiles` from the tiles found on disk.
  - refs: M426 · type: change-request · from: natron-executor-5 · 2026-12-17
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-17T09:40:00Z — change-request
- refs: M875
- Flake: `Tests/gui/m337_spreadsheet_geo.py` failed one check, "[scene graph] the Scene Graph lists the grid's scene", in the gate of M875 - Groups As Attributes (run 50004385817). M875 changes no Gui files and nothing on that path; the step waits for the lazily filled Scene Graph tree to list rows, It also fails on a pre-M875 build (AppImage of run 49922113033 with main's scripts at 75f2add95b, control run 50033067255) and in M875's gate 3, so it is a consistent pre-existing failure, not a flake: find what stopped the Scene Graph listing the grid's scene and fix it.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- Test failures in the release gate of M290 - Native Cryptomatte Keyer (run 49972854380), none from that branch's code:
  - `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed, and failed again on its ctest retry.
    - The abort took 1.051 s against 1 s, the known uncancellable first pass.
    - A new form appeared: the next render took 40.8 s with "3451 passes" although `pixelSamples(2)` was set. It came right after "oldRenderContextCleanup thread shutdown", so the reaped 4096-sample session was still tearing down (`ctest-shard1.log` ~2103-2117). Either the new engine kept the old sample setting, or `trace.passes` counts progress polls.
    - A consultant traced the branch's changes off this test's path: it calls `HydraRender::render` directly and never enters `USDRender`. Belongs with the MoonRay first-pass follow-up of M857 - MoonRay Deep Abort Timing Flake.
  - `NatronUtilityRasterPart4.FusedPassesShadedSeveralToABatchDrawWhatOneToABatchDraws` took 72 s with a watchdog stall dump and passed on retry. In the same shard `FusedShadingDrawsWhatTheUnfusedStagesDraw` took 49.7 s, which points to runner load. For M835 - Gate Flakes And Weak Checks.
  - refs: M290, M857, M835 · type: change-request · from: natron-executor-5 · 2026-12-17
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-17T04:20:00Z — change-request
- refs: M857
- New milestone: MoonRay First Pass Blocks Cancel. A MoonRay render aborted during its first render pass returns only when the pass ends: the pass took 0.65-2.23 s on CI (gate run 49961979438, timings from `HydraRender::getStartupTiming()`), while the reaper wait was 0 s and `newEngine` at most 0.011 s. MoonRay has no stop for a pass in progress. `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` fail on it under load (PR CI of M834 and M836, the M857 gates). Options already put to the user in M857 - MoonRay Deep Abort Timing Flake (they chose to defer): (1) abandon the pass on cancel: `render()` returns at once, the pass runs to its end on the render thread and its result is dropped, which needs heap-held job state in `runAndWait` (`Engine/Nodes/Scene/HydraRenderImpl.cpp` ~1782-1805); the next render on that thread waits for it, cancellably; (2) a much shorter first pass (one sample, small buckets), which depends on hdMoonray honouring the settings; (3) both. Ask the user which before planning. Also in that gate: `USDRenderMoonRayDeepTest.FogBehindAPresenceCardHeldOutByACardMatchesTheFlatRenderOfTheCutFog` failed 2 of 12 repeat iterations, with `VolumeCompressionResMergesFogSamples` at 0.125 against 0.01; those belong with the MoonRay deep tolerance flakes for M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-17T03:30:00Z — change-request
- refs: M857
- Test failures in PR CI (debug) of M836 - GUI Watchdog Native Stacks (run 49943820036), a branch that changes only GUI test scripts: `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` took 1.97 s against 1 s (`Tests/Scene/USDRenderMoonRay_Test.cpp` ~639) and failed its ctest retry too; `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples` worst 0.125 against 0.01 (~3532), passed on retry. The abort one is the uncancellable MoonRay startup M857 - MoonRay Deep Abort Timing Flake is measuring; the volume one belongs with the OpacityOnly flake in M835 - Gate Flakes And Weak Checks. The abort test also failed in PR CI of M834 - Background Render Of Grouped Writes (run 49951675597, 1.52 s then 1.74 s on retry), another branch that does not touch the renderer; main passed CI at the same base f0f9b544e1, so it is load-dependent (four runs sharing runners). Again in M834's PR CI after merging main (run 49967211393: 1.79 s, failed its retry too), alongside a one-off `Backends/NatronUtilityCancelLatency` timeout that passed on retry.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-17T03:10:00Z — change-request
- refs: M835
- Flake, seen again in the gate of M857 - MoonRay Deep Abort Timing Flake (run 49952618548, repeat iteration): `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` worst 0.117872 against 0.01 (`Tests/Scene/USDRenderMoonRay_Test.cpp` ~3540). Earlier inbox entries record 0.046 to 0.117 at changing pixels on branches that don't touch the engine; it is not in M835 - Gate Flakes And Weak Checks yet. Add it there: check the sample count and tolerance against the noise of two renders on one owner.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-17T01:20:00Z — change-request
- refs: M836
- Flake: `Tests/gui/m177_background_frozen.py` failed one check in M836 - GUI Watchdog Native Stacks' gate 2 (run 49940112049): "[background render] the pause stopped the render before the end (10 of 10)". The background render finished all 10 frames before the pause took effect. A re-run alone passed. The check races the render speed; make the render long enough, or the pause wait-for-start explicit, so a fast runner cannot finish first.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-16T21:10:00Z — change-request
- refs: M749
- Test failure, found in the gate of M749 - USDRender Settings Freshness (run 49922113033, branch without M807's teardown rework). `USDRenderNodeTest.FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory` failed in all 4 repeat iterations that ran: the progressive Natron Utility render on lavapipe never converged in 60 s (`Tests/Scene/USDRender_Test.cpp` ~5923), one detached worker was still ending after 60 s (~5832), then a SIGSEGV inside `libvulkan_lvp.so` killed the run in that test or in `AConvergedProgressiveNatronUtilityRenderLetsALostGpuRecover`. Plain ctest passed the same test once. A consultant found no M749 code on this path. Confirmed pre-existing: main f0f9b544e1 fails the same way (control run on a throwaway branch, 2 of 4 iterations, repeat stopped by the crash); M749 with main merged too (run 49934366451). Plan a fix (lavapipe GPU progressive convergence and worker teardown). Also seen in that M749 gate: `USDRenderViewerRefineTest` passed only on retry.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-16T17:40:00Z — change-request
- refs: M363
- Three findings from the review of M363 - Geometry Display Extras on PR #688 were deferred. Each is valid but too big for that PR.
  1. **Template prims block picking:** a click on a template wireframe can't pick through to the displayed geometry behind it. The renderer's pick pass should skip template prims. Today a click on the template picks nothing, which meets the spec.
  2. **Element order recomputed per sync:** `Gui/GeoDisplay.cpp` recomputes the per-partition element order on every sync. It could be cached per partition. This runs on the sync thread, so it costs time but doesn't stall the UI.
  3. **Missing renderers pass the gate silently:** GUI tests that need a renderer the build lacks report SKIP, so the gate passes. Add a gate-wide switch, set in `remote-build.yml`, that turns those SKIPs into failures when the renderer should be present.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-16T15:50:00Z — info
- refs: M363
- Flake: `USDRenderMoonRayDeepTest` failed once and passed on retry in M363 - Geometry Display Extras gate run 49855347701, ctest shard 2. M363 does not touch MoonRay.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-16T13:30:00Z — info
- refs: M363
- M363 - Geometry Display Extras gate 11, run 49832957050:
  - `Tests/gui/m376_geo_playback.py` run 1: "about one refresh per played frame" failed with 51 refreshes over 58 frames. Refresh gaps were p90 89 ms, max 90 ms.
    - It passed in gate 10 on nearly the same code. The dev image had just been rebuilt.
    - Likely a timing flake.
  - Root cause of the M363 heap-corruption crash: a stride bug in the Cycles fork's `ApplyPrimvars` (`src/hydra/util.cpp`).
    - Since the fork's "Use packed_float3 for arrays" change, `Attribute::data_sizeof()` for float3 is 12 bytes. Hydra still converted to 16-byte `float3` and copied `n*16` bytes.
    - So every non-normal float3 primvar that a Cycles material reads overran the heap in release builds; the size check was only an `assert`.
    - This also affects main whenever a material reads a float3 primvar.
    - Fixed on fork branch `natron/m363-primvar-size-check` (624bebc410). The image pin is bumped in M363 - Geometry Display Extras.
    - Other open Cycles fork branches (F24/F26) need this commit when they next bump the pin.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-16T10:40:00Z — change-request
- refs: M363
- New milestone: **Asynchronous Viewer Hover Picks**. The user decided on 2026-12-16 to make this a separate milestone, not part of M363 - Geometry Display Extras.
  - The problem: `SceneViewport::pickHover` → `pickPrimAt` → `runWithEngineContext` → `callOnRenderThread` blocks the GUI thread while `UsdImagingGLEngine::TestIntersection` renders the whole scene. On million-element scenes the M363 gate measured 150–300 ms main-thread gaps, with about 176 ms blocked on the render thread. `SceneHoverThrottle` in `Gui/SceneHover.h` accepts long picks by design, which conflicts with the rule that the UI never stalls.
  - Goal: post hover picks to the render thread (`postToRenderThread`) and deliver results through `postToView`, so the GUI never waits.
  - What it needs:
    - Snapshot the GUI-owned state `SceneViewportRenderer::pick` reads: frustum and camera, guides, volume and box picks, look-through.
    - Define how a click that arrives while a hover pick is in flight is ordered against it.
    - Drop stale results when the pointer has moved.
  - Gate: the M363 million-element windows, run *with* hovering, stay within 100 ms.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-15T23:30:00Z — change-request
- refs: none
- Fix a wrap flake in `Tests/gui/m376_geo_playback.py` (seen in M363 - Geometry Display Extras gate run 49628426895, run 1: `[(2.479, 1, 60)]`). When the sampler misses the timeline sitting on the last frame, the window ends on the loop wrap. `at_end` keeps the sample after the wrap, and the off check (`shown < frame - 1`) doesn't treat the last frame as the one before the first. The refresh was correct. Fix: count `frame == FIRST and shown == LAST` as one behind, or drop samples after the wrap. No product change.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-15T22:40:00Z — info
- refs: none
- Flaky test: `ParticleSolverGpuGraphTest` failed in ctest shard 1 of F25 - Overlay Flow gate run 49625592939 (release) and passed on rerun. F25 does not touch the particle solver.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-15 — change-request — Backends/NatronUtilityCancelLatency passed only on retry
- **refs:** M835
- **from:** natron-executor-7

M783 - Scene Ray Cast's final PR CI (run 49462813286, 6b64c7eba6) passed `Backends/NatronUtilityCancelLatency` only on ctest retry. M783 touches no backend cancel code. Add to M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-09T17:30:00Z — change-request
- refs: none
- Flake (likely for M835 - Gate Flakes And Weak Checks): `PhotoFilterPerf.Query100kUnder200ms` (`Tests/PhotoFilter_Test.cpp:603`) fails in parallel ctest runs on CI runners and passes on the serial rerun. It failed in M861 - Photo Default Raw Take's gates 48320354000 and 48343612350: the unfiltered 100k query took 554 ms against a 200 ms budget, while the filtered query took 184 ms. A wall-clock budget on shared runners is a timing gate. Measure it in a bench instead, or check the query plan or complexity rather than milliseconds.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-10T00:30:00Z — change-request
- refs: none
- Flake (likely for M835 - Gate Flakes And Weak Checks): the NatronUtility suites fail under parallel load and pass on rerun. Four gates or PR CI runs have hit this on 2026-12-08/09:
  - `NatronUtilityAovFilm` and `NatronUtilityCancelLatency` timed out at 300 s in F26 gate 48168001386.
  - `NatronUtilityRasterPart4` and `NatronUtilityAovFilm` timed out at 300 s in M545 gate 48319779093.
  - `NatronUtilityRasterPart4` timed out at 300 s in the F26 sync gate 48342902955.
  - `NatronUtilityCancelLatency.AStopCutsTheFrameOfManyMeshesShortWithinTheBound/4` (RasterFilm, 68 s) failed in F26 PR CI 48392043841.
- Raise these suites' timeouts, run them serially (`RUN_SERIAL`), or make the latency bound load-independent.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- 2026-12-10 — **Flake (natron-executor-7):** `ParticleSolverGpuGraphTest` timed out (300 s) in PR #635 CI run 48392043841 attempt 2 after passing in attempt 1, same SHA (c4a5ed45b8). Load-dependent; alongside the known NatronUtilityCancelLatency timeout.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- 2026-12-10 — **Flake (natron-executor-7):** `Backends/NatronUtilityCancelLatency` in PR #635 CI run 48392043841 (c4a5ed45b8): failed in attempt 1 (279 s) and timed out in attempt 2 (300 s); both passed the job's serial re-run (131 s, 140 s). Already in M835 - Gate Flakes And Weak Checks. `ParticleSolverGpuGraphTest`'s attempt 2 timeout, filed above, also passed the serial re-run (87 s).
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- 2026-12-10 — **Flake (natron-executor-7):** `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` failed (`Tests/Scene/USDRenderMoonRay_Test.cpp:3391`: worst pixel difference 0.0579 against 0.01, at pixel 9,5 — an image difference, not timing) in PR #652 CI run 48456722640 attempt 1 (a8a3c5f848, a CI-script-only change), then passed the job's serial retry. A different case from M857 - MoonRay Deep Abort Timing Flake, same suite.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- 2026-12-10 — **Flakes (natron-executor-7), M862 - Stills Crop Node's remote gate 48458643631 (release, ee710292d0):** all three passed the job's serial retry.
  - `PhotoFilterPerf.Query100kUnder200ms`: the unfiltered query took 678.3 ms against 500 (`Tests/PhotoFilter_Test.cpp:603`). Recurrence.
  - `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull`: worst pixel difference 0.0457 against 0.01, at pixel 20,19. Second time today at a different pixel (also PR #652's CI, 0.0579 at 9,5), so the render is not repeatable; likely a real nondeterminism in MoonRay deep fog coverage.
  - `NatronUtilityRasterPart4`: timed out at 300 s in the parallel run, 106 s alone.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-13T18:15:00Z — change-request
- refs: none
- Flake (for M835 - Gate Flakes And Weak Checks, which already lists this test): `WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort` failed again, in M862 - Stills Crop Node's remote gate run 48478350326 (release "Test · 2 of 2", c0023a3f27), on the first run and on ctest's retry. Same symptom: `Tests/Native/WarpChainAbortLatency_Test.cpp:641`, "Roto never reached RotoFeatherRows" (`probe->units == 0`). M862 touches no Roto or abort code; every other test and all four GUI groups passed. Third recorded occurrence (after F24 and M445 - USDOpenPBR Node), and the retry did not save it, so it now fails gates outright.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-13T19:10:00Z — change-request
- refs: none
- Follow-up from M545 - Pyro Collisions' review (PR #655, e1f5af1cbe), for a later F35 - Pyro / E22 - Simulation And Solvers task:
  - Closed ground planes snap to the nearest velocity face (`pyroGroundPlaneWalls`, `Engine/Geo/Pyro/PyroCollision.cpp`), so a plane at index 3.2 makes cell 3 (70% fluid) fully solid and overrides the SDF's partial face. Closing only cells wholly past the plane (`lo = floor(index + 0.5)`, mirrored for Closed Above) would let the rasterised SDF handle the cut cell; it leaks at most one cell where no scalar tile exists.
  - In velocity face tiles with no scalar tile, velocity faces past a plane are never reset, so advection near the floor can sample tangential velocity from below the plane (pre-existing, not a pressure leak).
  - No test covers rejecting a scalar VDB under the collider velocity name (`vectorGridOf`, `PyroCollision.cpp:293`).
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-13T19:55:00Z — change-request
- refs: none
- Follow-up from M545 - Pyro Collisions (gate 49178666363), possibly a design question for the user: after undo (or reconnecting an input) back to an earlier PyroSolver state, the viewer shows the smoke from the engine geometry cache but the Field/Collision guide is empty ("No guide: the frame is not solved, or no longer held in memory") until Reset Simulation. Cause: `PyroSolver::onNodeHashChanged` → `GeoSimCache::retainHash` drops other hashes' series, while the engine cache still answers for the old hash, so `renderGeometry` never runs. Options: let the guide read the field back from the engine cache, or keep a small number of recent hashes in the sim cache. Not blocking M545; the GUI check now resets explicitly.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-13T12:00:00Z — change-request
- refs: none
- Flakes (natron-executor-2, likely for M835 - Gate Flakes And Weak Checks), seen in M852 - Utility Renderer Points' remote gate 48484036067 (74dc20013a, 2026-12-10):
  - `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples` failed in ctest shard 1 (another MoonRay deep case; `OpacityOnlyGivesFogTheCoverageOfFull` is already filed).
  - `Backends/NatronUtilityCancelLatency` timed out in ctest shard 2 (same pattern as the F26 / PR #635 entries).
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-13T12:30:00Z — change-request
- refs: none
- Test failure (natron-executor-2): `USDRenderViewerRefineTest.AViewerRequestThroughAMergeRefinesAndCachesOnlyTheFinalPass` failed at `Tests/Scene/USDRender_Test.cpp:4863` (57 samples instead of 64, same on ctest's retry) in M852 - Utility Renderer Points' gate 48484036067 (74dc20013a). The test renders only with Cycles and M852 touches no Cycles path, so it is likely on main too; check main before attributing it.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T03:10:00Z — change-request
- refs: none
- Follow-up from M841 - Pyro Timeline Cache Display's review (PR #656): `GeoSolverEnd` has the same commit race PyroSolver had. Its `_simCache` insert, `retainOnly` and `recordOutput` (`Engine/Nodes/Loop/GeoSolverEnd.cpp` ~890-894) are not synchronised with `resetSimulation` or `onNodeHashChanged`, so a reset or edit landing while a frame finishes can put the old series' frames back in the cache and on the timeline. PyroSolver's fix (778b5ca392 on milestone/m841-pyro-timeline-cache-display: `commitOutput` under a commit mutex, refusing stale generation/hash) carries over directly. Small E22 / E14 task with a native test via the triangle hook, as `PyroSolverTest.AResetDuringAFrameKeepsNoFrameOfTheOldSeries` does.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-13T23:10:00Z — change-request
- refs: M845
- Test failure (flake): `USDTexturePaintSyncTest.PenUpLandsIdleBeforeItsPagesSync` failed in remote run 49202647171 (fast, lavapipe, on milestone/m845-gpu-clone-and-smear-brushes 4f5e7d955c): `Tests/Scene/USDTexturePaint_Test.cpp:7941` expected millisSince(penUp) < 3000, actual 3410 ("the pen-up lands without waiting for its pages"). Wall-clock bound on a shared CI runner; the change under test (delivery counters) does not touch that path. Owner M845 - GPU Clone And Smear Brushes; consider a non-timing assertion.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T04:10:00Z — change-request
- refs: none
- New milestone for F35 - Pyro / E22 - Simulation And Solvers, from M547 - Pyro Look And Post-Process: "Pyro Volume Material Shadows And Create Material". (1) Add Shadow Color, Shadow Density and Ambient Shadow Scale controls to `USDVolumeMaterial` (`Engine/Nodes/Scene/USDVolumeMaterial.cpp`) with a mapping per renderer: Cycles (a light-path "is shadow ray" mix on density and colour), Storm (`natronVolume.glslfx`), MoonRay (check whether BaseVolume has a shadow-only input; unverified). (2) A Create Material button on PyroBakeVolume and PyroSolver's Look tab that creates a `USDVolumeMaterial`, fills Material Path (added in M547.P1.T3) and links the pyro shadow knobs to the material's by expression. Until this lands, the pyro shadow knobs are inert. Verify with Cycles/Storm renders of a shadowed smoke column.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T04:40:00Z — change-request
- refs: none
- New small milestone (user decision 2026-12-14, from M547 - Pyro Look And Post-Process): "Viewer Purpose Defaults". Change the scene viewer's purpose defaults to the M229 - 3D Viewer Guides And Display design: proxy on, render off, guide off (`Gui/SceneViewport.cpp` ~1545-1547 `showProxy`/`showRender`/`showGuidePurpose`; the menu ~21240-21256, `Gui/SceneDisplayBar.cpp` ~161). Today render and guide default on, against M229's "proxy on, render off, guide off" (`M229-3d-viewer-guides-and-display.md:47`). Motivation: M547's Max Vis Resolution now authors a render-purpose full volume plus a proxy-purpose preview; with render on by default the viewer draws both. It changes every scene's default display, so it lands and gets tested on its own. Check default-plus-proxy bounding-box caches (`SceneViewport.cpp` ~4860, `SceneDrawBoxes.cpp` ~1734) and any GUI test that relies on render-only prims showing by default.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T05:00:00Z — change-request
- refs: none
- New milestone (natron-executor-2, from M852 - Utility Renderer Points): **Cycles Coloured Points Heap Corruption**. The prebuilt hdCycles (Cycles fork, `.local/forks/cycles`, built into the dev image) corrupts the heap when it renders a UsdGeomPoints prim with vertex `primvars:displayColor` and a bound material: M852's gate 49208827588 (b9cf882e50) aborted with `malloc(): invalid size (unsorted)` inside hdCycles' rprim sync (`HdPrimvarsSchema::GetPrimvarNames` → `UsdGeomPrimvarsAPI::GetAuthoredPrimvars`), right after a plain-spheres case (no displayColor, no material) rendered and released cleanly; the earlier abort was `free(): invalid next size (fast)` in ~UsdStage at release. Suspects: vertex displayColor → `ATTR_STD_VERTEX_COLOR` in `src/hydra/pointcloud.cpp:148-150` / `src/hydra/util.cpp:283-284` (size checked only by assert), point-cloud attribute packing in `src/scene/geometry_attributes.cpp`. Users rendering coloured particles in Cycles hit this. Goal: find and fix it in the fork, rebuild the image, and restore colour parity in `Tests/Scene/NatronUtilityPointsParity_Test.cpp` (M852 narrowed it to uncoloured spheres, user decision 2026-12-13). Epic E19 or the Cycles epic.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T06:00:00Z — change-request
- refs: none
- Deferred review finding from M852 - Utility Renderer Points (PR #654, comment 4868025326, low): the GPU tracer's `entry.points` (host copy of each point's centre and radius, duplicating the shade table's rows) is not counted in the GPU memory budget checked in `GpuTracer::updateScene`. Count it, or read the shade table instead of keeping a copy. (`entry.boxes` staging is already released after the build.)
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T07:00:00Z — change-request
- refs: none
- Flake (natron-executor-2, likely for M835 - Gate Flakes And Weak Checks): `USDRenderMoonRayDeepTest` failed and passed on retry in M852 - Utility Renderer Points' remote gate 49216251270 (f08761c2f9, ctest shard 1).
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T09:10:00Z — change-request
- refs: M835
- Flakes in M547 - Pyro Look And Post-Process's gate 49221137005 (release, both passed on ctest's retry): `NatronUtilityRasterPart4` timed out at 300 s once; `WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort` failed once (the known Roto abort flake, also in M862's gate 48478350326). M547 touches neither.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T11:40:00Z — change-request
- refs: M835
- Flake in M547 - Pyro Look And Post-Process's gate 49229751942 (release): `USDRenderMoonRayDeepTest` failed once and passed on ctest's retry. M547 does not touch MoonRay deep rendering.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T12:30:00Z — change-request
- refs: M835
- New flake: `USDRenderMoonRayLooksTest.GoldenProcedurals` failed once in M859 - MaterialX Translation Cost's release gate 49236266224 (shard 2) because MoonRay's render process crashed ("Arras session stopped, compExited: mcrt exited due to signal 11", after a clientSocketError), so `renderRoI` returned no plane; ctest's retry passed with the same golden. M859 changes only the in-process MaterialX document builder and its translation output is byte-identical (no fixture changed), so the crash is in mcrt. Worth a stack from mcrt if it recurs.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T13:20:00Z — change-request
- refs: M835
- `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` failed both attempts in M859 - MaterialX Translation Cost's debug gate 49236407784 (worst alpha difference 0.0587 at (10,19), then 0.0580 at (11,26), limit 0.01; ctest-shard1.log 2376 and 330391), and failed once (passed on retry) in M547 - Pyro Look And Post-Process's release gate 49229751942. The scene (`deepScene`, Tests/Scene/USDRenderMoonRay_Test.cpp ~2833-2875) uses `dwaLook` surfaces and a native MoonRay `BaseVolume` fog, nothing through the MaterialX translator, so neither branch causes it. Looks like a stochastic bias in the opacity-only deep render, worse in debug; check its sample count or tolerance against main. `NatronUtilityRasterPart4` also timed out at 300 s again in the same debug gate (passed on retry).
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T09:40 — change-request — refs: M835
WarpChainAbortLatencyTest failed once and passed on ctest retry in M547 - Pyro Look And Post-Process gate g10 (release, shard 2, branch milestone/m547-pyro-look-and-post-process at 3b7915cd75). Same Roto abort-latency flake already filed from M862 - Stills Crop Node; add this occurrence to M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T12:30:00Z — change-request
- refs: none
- Test failure (flake, passed on ctest's rerun): `WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort` in remote run 49269360550 (fast, lavapipe, milestone/m845-gpu-clone-and-smear-brushes 64556ea9fa): `Tests/Native/WarpChainAbortLatency_Test.cpp:641` expected probe->units > 0, actual 0 — "Roto never reached RotoFeatherRows". The probe depends on the render reaching a stage before the abort; looks timing-dependent. Worth a milestone to make the probe deterministic.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T14:30:00Z — change-request
- refs: none
- Test failures predating M845 - GPU Clone And Smear Brushes' present work, seen on ship/f11-based builds (remote runs 49257444584, 49269360550, 49287161354 on d3cbd8f0a9 and later): `Tests/gui/m600_viewer_playback.py` "pass 1: no frame skipped" and "frames come at the project rate (mean ~56 ms, budget 46 ms)" on CI llvmpipe; `Tests/gui/scene_viewer_budget.py` "[out of view] Polygon Limit 5600, framed: no kept unit is farther than a demoted one" (fixed on main by #612; F11's branch needs main merged). The m600 rate miss needs a look at whether the budget suits llvmpipe or playback is slow on F11's branch.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T13:30 — change-request — refs: M835
USDRenderMoonRayDeepTest failed once and passed on ctest retry in M548 - Pyro Quick Setups And Checkpoints gate g2 (release, shard 1, run 49291897870, branch milestone/m548-pyro-quick-setups-and-checkpoints at ed424e6d83). Same MoonRay deep test already filed from M859 - MaterialX Translation Cost (debug, failed both attempts there); add this occurrence to M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T19:30:00Z — info
- refs: none
- Flake: `RenderIsolation` failed once and passed on ctest retry in M776 - Asset Cache Resilience gate run B (remote fast, shard 2, run 49316535667, milestone/m776-asset-cache-resilience at f8ca556563). The change under test only touches asset caching, so it is unrelated.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T17:10 — change-request — refs: M835
RenderIsolation failed once and passed on ctest retry in M548 - Pyro Quick Setups And Checkpoints gate g5 (release, shard 2, branch milestone/m548-pyro-quick-setups-and-checkpoints at 77cf52baa0). Add to M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T16:30:00Z — info
- refs: none
- Flake (likely for M835 - Gate Flakes And Weak Checks): `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed both attempts in M776 - Asset Cache Resilience gate run C (remote fast, shard 2, run 49323580741, f26fb320b5): worstDeep 0.0807 vs bound 1.5*repeatDeep+2e-3 = 0.0231. The run only moved the lensfun pin; MoonRay is from the unchanged dev image.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T19:40 — change-request — refs: M835
USDRenderMoonRayDeepTest failed both attempts in M548 - Pyro Quick Setups And Checkpoints gate g6 (release, shard 1, run 49331553520, branch milestone/m548-pyro-quick-setups-and-checkpoints at de8002ed05; the branch touches no MoonRay code). Same test filed earlier from M859 - MaterialX Translation Cost (debug, both attempts) and M548 g2 (passed on retry); it is now failing outright in release too. Add to M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T17:40:00Z — info
- refs: none
- Flake, now frequent (likely for M835 - Gate Flakes And Weak Checks): `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed both attempts again in M776 - Asset Cache Resilience's re-gate (run 49335287459, 7721deb93f, remote fast shard 2). The result is the same worstDeep 0.0807453 as in run 49323580741, against a bound of about 0.0231. M548 - Pyro Quick Setups And Checkpoints' run 49331553520 failed it as well. Gate runs A and B on the same M776 base passed it, so it varies by runner rather than by branch. `USDRenderViewerRefineTest` also failed once in this run and passed on retry.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T19:30:00Z — change-request
- refs: none
- Test failure (flake, again): `WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort`, "Roto never reached RotoFeatherRows" (`Tests/Native/WarpChainAbortLatency_Test.cpp:641`), remote run 49343117948 on milestone/m845-gpu-clone-and-smear-brushes 0756ae356b. The code under test hasn't changed there. Second sighting today after run 49269360550; see the earlier entry.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- 2026-12-14 — **Flake (natron-executor-7):** `GeoWrangleGpuTest` failed and then passed on retry in M548 - Pyro Quick Setups And Checkpoints' release gate 49343956030 (0f1437d142, shard 1). M548 touches no GeoWrangle code. For M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T10:00:00Z — change-request
- refs: M483, M485, M488
- Naming decision (user, 2026-12-14, recorded in M482 - Geometry VOP Node's Decisions): kernel graph containers are `<Context>KernelGraph` — `ParticleKernelGraph` (not PopVOP), `ImageKernelGraph`, `ChannelKernelGraph` — and inner nodes use plain names (Read Attribute, Write Attribute, Read From Input, Context, Code, Select, Group, If, For Loop, While Loop). Update M483 - Particle VOP Node, M485 - Image VOP Node and M488 - Channel Operators And Channel VOP (and consider renaming those milestones away from "VOP").
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T00:00:00Z — change-request
- refs: M548
- Follow-up from M548 - Pyro Quick Setups And Checkpoints' review (PR #661, finding 5, deferred): the scope edge case "a Quick Setup run with no PyroSolver selected creates one" works only in the engine. `PyroQuickSetupCommand` accepts a null anchor, but the only way to run a setup is the menu on an existing PyroSolver, so nothing in the GUI reaches that path. Add a node-graph entry point, for example a Pyro Quick Setups submenu in the graph's right-click or Tab menu, that runs a setup with no solver selected. It needs UI screenshots for sign-off. Until then, `Engine/Nodes/Pyro/docs/PyroSolver.md` describes a path the GUI can't reach: fix the sentence or land the entry point. Belongs to F35 - Pyro, or a small follow-up after it.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T20:00:00Z — change-request
- refs: M482
- from: natron-executor-2
- body: New milestone "NodeGroup Input Order Survives Load". A Group's input order comes from the order its Input nodes are activated, and projects save a group's nodes sorted by script name (Serialization/Yaml/NodeYaml.cpp `sortedByScriptName`/`readNodeMap`), so any Group whose Input nodes' names sort out of input order (e.g. "Source" then "Second") has its inputs swapped after save and load. Fix: serialise an explicit input index on Input nodes (or the group's input order) and restore it on load; regression test with a two-input group named out of alphabetical order. M482 - Geometry VOP Node works around it by naming its Input nodes Input1/Input2.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T20:30:00Z — change-request
- refs: none
- Node docs still name another application: `Engine/Nodes/Time/docs/TimeWarp.md` (~57-70) and `Engine/Nodes/Time/docs/Retime.md` (~94-113) carry "Port audit (every OFX and Nuke control)" tables and "Differences" paragraphs comparing with Nuke. Node docs must not mention it; port audits belong in reports. Found while M753 - Time Nodes On Geometry edited those pages. Remove the tables and comparison paragraphs (keep any default or behaviour fact as a plain statement), and grep `Engine/Nodes/**/docs/*.md` and tooltips for other such mentions in the same sweep.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- 2026-12-14 — **Flake (natron-executor-7):** `USDRenderMoonRayDeepTest` failed and then passed on retry in M548 - Pyro Quick Setups And Checkpoints' gate 49359201667 (bf25803577). It also failed both attempts in that milestone's g6 earlier today. M548 touches no MoonRay code. For M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T23:30:00Z — change-request
- refs: M734
- from: natron-executor-2
- body: Flake: `USDComponentThumbnailTest` failed once and passed on retry in the M734 - Viewer Camera Controls gate (run for 2eca939661, ctest shard 2). Unrelated to M734 (viewer top bar only). Investigate if it recurs.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T20:55:00Z — info
- refs: none
- `USDRenderMoonRayDeepTest` failed again in M777 - Scalar Primvars And MoonRay Unwrap gate g3 (release shard 2, run 49367538927) and passed on retry. Same cross-branch flake as the two earlier entries today; this run used the new openmoonray pin 0e88b18.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-15T00:30:00Z — change-request
- refs: M734
- from: natron-executor-2
- body: Failure (not M734's — the branch changes no Engine code): `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` and `.VolumeCompressionResMergesFogSamples` failed twice (incl. retry) in the M734 - Viewer Camera Controls gate on 15d8928edf (main dd30622e55 merged in): Tests/Scene/USDRenderMoonRay_Test.cpp:3391 worst 0.1166 vs 0.01. Earlier MoonRay deep failures passed on retry (flake); this one did not. Check main for a regression.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T21:50:00Z — info
- refs: none
- Flakes (natron-executor-6), both passed on ctest's serial retry, in M826 - Raster In The Region Recorder's remote gate 49362386837 (34e62deeb1, ctest shard 1). Neither suite is touched by M826 (GPU region recorder and StagedImageEffect only). (1) `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull`: worst pixel difference 0.117 against 0.01 at pixel 9,20 (`Tests/Scene/USDRenderMoonRay_Test.cpp:3391`), a third different pixel after the two already filed, so still a non-repeatable fog-coverage render. (2) `USDRenderViewerRefineTest.AViewerRequestThroughAMergeRefinesAndCachesOnlyTheFinalPass`: 57 refinement samples instead of 64 (`Tests/Scene/USDRender_Test.cpp:4829`), the same 57 as natron-executor-2's entry for M852's gate, but here it passed on retry. Likely for M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-15T01:30:00Z — change-request
- refs: M664
- from: natron-executor-2
- body: Flake: `USDRenderMoonRayDeepTest` failed once and passed on retry in the M664 - Delegate Light Unit Parity gate on e589f9ce44 (same suite as the main-side failure filed from the M734 gate).
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T22:00:00Z — change-request
- refs: M845
- Test failures in remote run 49392396971 (milestone/m845-gpu-clone-and-smear-brushes adec3cfeb0):
  - `USDRenderRefineTest.MoonRayRefinesUpToTheSettingsSamples` failed on the first run and again on its retry at `Tests/Scene/USDRenderRefine_Test.cpp:229`, with `result.engineLost` true. This branch didn't change MoonRay or that test.
  - `Tests/gui/m709_unthreaded_viewer_close.py` failed "[float] floatPane returns within 100 ms (113.0 ms)". It passed in earlier M845 gates; M845 - GPU Clone And Smear Brushes is checking whether its native-window change slowed the float.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T23:30:00Z — change-request
- refs: M482
- from: natron-executor-2
- body: Nodes built from a network of other nodes (NetworkBuilder, e.g. USDMaterialBuilder) open their properties panel on the Node tab, because their own knobs are created after the Node page. M482 - Geometry VOP Node fixed it for GeoKernelGraph only by moving its Controls page to index 0; apply the same to USDMaterialBuilder (or fix it once in Node::initializeKnobs).
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T22:30:00Z — change-request
- refs: M845
- New milestone: **Live Paint Latency Targets** (Epic E9, Feature F11 or after it).
- **Goal:** every texture-paint brush meets the p95 targets on the per-brush GPU-VM bench (`Tests/gui/m819_paint_perf.py`, RTX 3060 at 60 Hz): pen-down ≤ 33 ms, move ≤ 33 ms, pen-up ≤ 50 ms. Smear's pen-down is exempt. The user's 2026-12-07 move target was 16 ms. M845 measured against 33 ms.
- **Where M845 left it** (bench 16, cloud-gpu-20261214T214526Z, see M845's Decisions):
  - Move p95 is 36-55 ms.
  - Pen-down is 34-41 ms on Eraser, Clone and Blur, and 68 ms on RevealBase.
  - Pen-up on ClonePaint is 51 ms.
- **Known causes:**
  - A one-sample stroke lag. The user decided to keep it: the curve's last segment needs the next sample.
  - A vsync wait of up to one period between a finished live frame and its swap.
  - Fresh-row strokes cost more.
  - RevealBase reads its base pages at pen-down. A hover-time warm-up needs the cursor's mesh position.
  - Smear still uses two submits per lay.
- **Candidates:**
  - Compose live frames just before vsync, letting a newer frame replace the waiting one.
  - Warm RevealBase's base pages on hover.
  - A single submit for Smear.
- **Constraints:** no swap-interval or vsync changes; no extra VRAM copies of the painted state; the viewer shows data exactly.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-15T00:40:00Z — info
- refs: none
- Flake (natron-executor-6), passed on ctest's serial retry in 49.75 s, in M826 - Raster In The Region Recorder's final gate 49401410152 (1b406a1f87, ctest shard 2): `NatronUtilityRasterPart3` hit the 300 s suite timeout. Its first four cases took 111 s, 30 s, 27 s and 39 s under 4-way ctest load, and the watchdog caught `AFirstRasterFrameWithShadowsOrBouncesTracesAsRayMode` inside lavapipe compiling the Wavefront kernel (`lvp_CreateComputePipelines` → `nir_opt_loop_unroll`, from `WavefrontGpu::WavefrontGpu`). A suite this close to its timeout under load should be split further or the Wavefront pipeline shared across cases. Likely for M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- 2026-12-14 — **Flake (natron-executor-7):** `USDRenderRefineTest.MoonRayRefinesUpToTheSettingsSamples` failed and then passed on retry in F35 - Pyro's ship gate 49420331993 (91ce824768). F35 touches no MoonRay code. For M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-15T00:45:00Z — change-request
- refs: M482
- from: natron-executor-2
- body: Flake/regression: `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples` failed in the M482 - Geometry VOP Node gate on c7ad88725d (M482 touches no MoonRay code); same suite as the main-side failure filed from the M734 and M664 gates.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- 2026-12-14 — **Flake (natron-executor-7):** `USDRenderMoonRayDeepTest` failed and then passed on retry in F35 - Pyro's ship gate 49430526466 (756dd1efc2). It is the third Pyro gate today to hit it. For M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-15T02:30:00Z — change-request
- refs: M482
- from: natron-executor-2
- body: Flakes in the M482 - Geometry VOP Node gate on 96c668cd03 (passed on retry): `WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort` and `NatronUtilityRasterPart4`. Same gate also failed `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` on retry (main-side MoonRay deep failure already filed).
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-15T01:30:00Z — change-request
- refs: none
- New milestone (natron-executor-6, from M467 - LensFlare GPU Ghosts, user decision 2026-12-15): **LensFlare GPU Depth Visibility.** Goal: when LensFlare's Depth input is connected (USD-light occlusion from M470 - LensFlare From USD Lights, read on the host in `LensFlare.cpp` ~1754-1785), keep the node on the GPU by reading the depth image in the same region and computing each light's visibility in a kernel, instead of refusing GPU placement. Context: M467 refuses the GPU when Depth is in use (`canRenderOpOnGpu`, `NoGpuPath`); the prepare hook from M826 - Raster In The Region Recorder (`prepareOpGpu`) runs before recording, and the aperture inputs already read on the GPU through `getOpGpuInputRoI`/`Layer` (M467.P3.T4). Deps: M467. Feature: F31 - Lens Flares or after it lands.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-14T23:30:00Z — change-request
- refs: M783
- Follow-up from M783 - Scene Ray Cast: its gate asked for a timing line on the full Island scene (build a caster plus 10k rays, cold and warm). The 15 GB dev host can't produce it: `Usd.Stage.Open` with every payload loaded was OOM-killed after about 2 minutes, before any ray-cast code ran. Run `tools/bench/scene_ray_caster_island.py` (set `BENCH_STAGE` to `island.usda`) under NatronRenderer on the GPU host, or on a high-RAM cloud VM, and add the line to PR #670 or the milestone's Decisions. That also tests the Assumption that per-prototype BVH sharing keeps memory proportional to unique prototypes. Partial results on the dev host, warm times 0.08-0.12 s: Lobby 5.17 s cold (270 BVHs), isDunesB 9.36 s cold (1392 BVHs), isCoastline 4.13 s cold (7 BVHs).
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### change-request — 2026-12-15 — natron-executor-3
refs: M845
**3D View Shows Only Current-Camera Frames** — while a render for a new camera or viewport size is pending, the 3D view keeps the previous frame, stretches it to the current viewport (`presentRenderTarget`) and draws current-camera overlays on top. That is a display-only transform of stale data, against "the viewer shows data exactly". It predates M845 - GPU Clone And Smear Brushes (same on `ship/f11-texture-painting`); found in PR #671 review. Goal: never show a frame placed for another camera or size as the scene. Candidates: show the old frame only at its own camera with a stale cue (overlays drawn at that camera), or show the background until the new frame lands, without flashing on every tumble/resize frame. Needs a design decision.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### change-request — 2026-12-15 — natron-executor-3
refs: M845
**Sharpen Tool Button For Texture Paint** — no viewer toolbar action sets `eRotoToolSharpen` in 3D texture painting (also on `ship/f11-texture-painting`), so the user can't pick Sharpen there and the per-brush bench (`Tests/gui/m819_paint_perf.py`) can't cover it. Sharpen's GPU path landed in M845 - GPU Clone And Smear Brushes. Add the tool button (next to Blur, as the 2D roto toolbar does), then add Sharpen to the bench's brush map and its visibility and zero-fallback checks.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-15T09:00:00Z — info
- refs: none
- Flake (natron-executor-6), passed on ctest's serial retry, in M467 - LensFlare GPU Ghosts' remote gate 49486800093 (c7d8f277d7, ctest shard 1): `USDComponentThumbnailTest.AKnobChangeCancelsTheWriteThumbnailInFlight` saw 2 renders instead of 1 (`Tests/Scene/USDComponentThumbnail_Test.cpp:1267`), a cancellation race in the thumbnail write. M467 touches no USD code. Likely for M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-15T16:00:00Z — change-request
- refs: M664
- from: natron-executor-2
- body: USDAssignMaterial with a blank Prim Pattern binds nothing and says nothing (`Engine/Nodes/Scene/USDAssignMaterial.cpp:780`, warnings at :953/:958 are inside the non-blank branch). Add a warning ("Prim Pattern is empty: the material is bound to nothing") and a test; consider a match-everything default. Found in M664 - Delegate Light Unit Parity UAT, where it made renderers look 1.5x/0.37x apart.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-15T16:00:00Z — change-request
- refs: M664
- from: natron-executor-2
- body: New milestone candidate "Consistent No-Material Fallback": geometry with no bound material renders at different levels per renderer — Storm (≈0.5 grey, 2.7x a default PreviewSurface), Cycles (≈4x, hdCycles default surface from object colour) and Natron Utility (0.18 grey diffuse/π, matches a default USDPreviewSurface). Make Storm and Cycles fall back to the same 0.18 diffuse/π surface (Storm scene-index filter beside StormLightUnitsFilter; Cycles fork default or a Natron-side filter), plus a DelegateLightLevels unbound-card case.
- Flake (natron-executor-4, likely for M835 - Gate Flakes And Weak Checks): `USDRenderMoonRayDeepTest.FogBehindAPresenceCardFlattensToTheColourOfTheSameRender` failed both attempts in M777 - Scalar Primvars And MoonRay Unwrap's PR CI (PR #664, run 49538740955, fda19b05fd, Test job): rmse 0.00142882 against 6e-4 (`Tests/Scene/USDRenderMoonRay_Test.cpp:3750`). Another case in the same nondeterministic MoonRay deep suite; M777's remote gate on the same pin passed this suite. Re-ran the failed job.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-15T19:30:00Z — info
- refs: none
- Failure (natron-executor-6), failed both the run and ctest's serial rerun, in M410 - 2D Fluid Solver Core's remote gate 49599830089 (facaa80e55, shard 2): `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` worst 0.059 vs 0.01 at pixel 15,15 (`Tests/Scene/USDRenderMoonRay_Test.cpp:3391`). M410 touches no USD or MoonRay code; the same suite flaked in M826 - Raster In The Region Recorder's gate 49362386837. Likely for M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### test-failure — 2026-12-15 — natron-executor-3
refs: M878
Release gate run 49587736884 (15135d91bf): the `Tests/Tests` link was killed by ld signal 9 (runner out of memory) at step 3057 of 3120. Infrastructure, not code; the release half was relaunched.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-15T21:10:00Z — info
- refs: none
- Failures and a flake (natron-executor-6) in M410 - 2D Fluid Solver Core's remote gate 49612931227 (19ae0803fc, shard 2). `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed the run and ctest's serial rerun; this is the second MoonRay deep case to fail in two consecutive gates on a branch that touches no USD or MoonRay code (see the 19:30 entry). `GeoWrangleGpuTest` passed only on retry. Likely for M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### test-failure — 2026-12-15 — natron-executor-3
refs: M878
Release gate run 49617397065 (15135d91bf): `NatronUtilityRasterPart4` and `USDRenderNodeTest` passed only on retry (flakes).
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### change-request — 2026-12-15 — natron-executor-3
refs: M878
**Paint Preview Follows Upstream Rewiring.** With a geometry paint node's panel open, the viewer re-checks whether the preview binding applies only when the viewer's inputs or the paint node's own inputs change, since M878 - Scene Index Material Bindings (18e6e38c78). Rewiring further upstream, so that the paint node's input newly reaches the viewed node (or stops reaching it), still leaves the preview stale until the panel is re-raised. Goal: re-check on any graph change that can alter whether the viewed node feeds the paint node, without walking the graph on every edit.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-16T01:30:00Z — info
- refs: none
- Flake (natron-executor-6), passed only on retry, in M410 - 2D Fluid Solver Core's remote gate 49631375167 (e68c7b3a0f, shard 2): `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples`. This is the third MoonRay deep case to misbehave in three gates on a branch that touches no USD or MoonRay code (see the 2026-12-15 entries). Likely for M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-16T03:00:00Z — change-request
- refs: M369
- New milestone, "Cubic Curve Slopes Independent Of Edit Order". M369 - Curve Slopes Independent Of Edit Order makes Smooth, CatmullRom and mixed curves order-independent by refreshing two keys either side of an edit. Cubic keys can't be fixed that way: each Cubic key's slope reads its neighbour's derivative down the whole run of cubic keys, so a local refresh still leaves edit-order dependence, and parametric-curve results with 3+ cubic points can differ between keys after a save and reload. Goal: Cubic slopes equal a full recompute after any edit sequence. That means either refreshing the whole contiguous run of Cubic keys around an edit, or solving the run as one system. Extend `CurveTest.SameKeysSameCurveWhateverEditOrder` to Cubic. Code: `Engine/Curve.cpp` (`refreshAutomaticDerivatives`, `appendAutomaticKeyTimesNear`) and `Engine/Interpolation.cpp`.
- change-request (natron-executor-4), refs: M247: deferred review finding from M247 - Project User Knobs And Root (PR #628, Codex round 2, `Engine/ParallelRenderArgs.cpp`): file stamps of paths read under a ReverseFlowVariableSet override only key the reading node; nodes downstream of the Set do not carry them in their own cache keys. Interim (merged): a Set that declares a project path variable with path-variable files upstream adds a per-launch stamp to its hash, so nothing below it is reused from an earlier launch's disk cache (correct but loses cross-launch disk caching there; animated/binding-driven paths likewise key per launch). Follow-up milestone: propagate the overridden files' stamps into downstream context keys so cross-launch disk caching works under Set overrides.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-16T05:00:00Z — info
- refs: none
- Flake (natron-executor-6), passed only on retry, in M145 - OFX Fork Plugin Purge's remote gate 49657158811 (167a1a5464, shard 2): `Seeds/LiveSessionConvergenceTest.ConcurrentRandomEditsConverge/17` (GetParam() = 18). Likely for M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-16T05:40:00Z — change-request
- refs: none
- Test failure (natron-executor-6), in M145 - OFX Fork Plugin Purge's remote gate 49657158811 (167a1a5464). It predates that milestone, which changes no OCIO code. `Tests/gui/m127_ocio.py` fails "[chain] choosing another view changes the picture (0 sampled pixels differ)". `OCIODisplayOp::refreshViewMenu` (`Engine/Nodes/OCIO/OCIODisplay.cpp` ~214) builds the menu as [Project default (<config default view>), view0, view1, ...]. The script moves from index 0 to index 1 (~323), and on studio-config-v4.0.0's sRGB display view0 is the default view, so the picture can't change. Fix the test: pick the first view whose name differs from the default.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-16T07:00:00Z — info
- refs: none
- Failure (natron-executor-6), failed the run and ctest's serial rerun, in M369 - Curve Slopes Independent Of Edit Order's remote gate 49656740682 (98e2147bee): `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples`. M369 touches no USD or MoonRay code. This is the fourth MoonRay deep failure across today's gates (see the M410 entries). Likely for M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### test-failure — 2026-12-16 — natron-executor-3
refs: M878
Release gate run 49654802733 (78953d27cc): `GeoWrangleGpuTest` passed only on retry (flake).
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-16T03:20:00Z — info
- refs: none
- Flakes (natron-executor-6), passed only on retry, in M369 - Curve Slopes Independent Of Edit Order's remote gate 49691748164 (d352cd6c8f, shard 2): `NatronUtilityRasterPart3` (a known flake) and `USDRenderRefineTest`. The second is the stale-owner flake that M846 - USDRender Refine Stale Owner Fix is fixing. Likely for M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### test-failure — 2026-12-16 — natron-executor-3
refs: M878
Debug gate run 49684829971 (78953d27cc): `USDTexturePaintTest` passed only on retry (flake).
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-16T04:50:00Z — info
- refs: none
- Failure (natron-executor-6): `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` failed, and still failed on rerun, in M867 - GeoScatter Pscale Cache's remote gate 49714906260 (a0b6ba398e, shard 2). That branch does not touch MoonRay. This is the same MoonRay deep failure seen in the earlier M410 and M369 gates. Likely for M857 - MoonRay Deep Abort Timing Flake or M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-16T06:10:00Z — info
- refs: none
- Failure (natron-executor-6): `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` failed, and still failed on rerun, in M822 - Viewer Renders After USD Reload's remote gate 49725043957 (25abfe0e62, shard 1). The branch does not touch MoonRay. This is the fourth gate today with this failure, after M410, M369 and M867, so it now looks persistent on main rather than a flake.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### test-failure — 2026-12-16 — natron-executor-3
refs: F11
Release ship gate run 49711548520 (57755c7d32): `WarpChainAbortLatencyTest` passed only on retry (known flake).
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-16T07:20:00Z — change-request
- refs: M868
- New milestone request (natron-executor-6), "Geometry Labels Only When Shown". M868 - Scene Sync Lock Narrowing moved the scene index's snapshot and diff out of the viewer's exclusive stage lock. On a 1M-point move, though, `GeoDisplay::editStage` still holds the lock for about 428 ms. Almost all of that is `collectLabels` (Gui/GeoDisplay.cpp, body ~1348-1409, called ~3461):
  - `labelOwed[k] = detailsChanged || …` (~3340) is true on every new detail, whether or not any label marker is shown. Every marker defaults to hidden (Engine/ViewerMarkers.h:86).
  - So every cook walks all points, every quad's `primitiveCentre`, and every vertex, about 9M `pointPosition` reads, only to throw the anchors away.

  Goal: collect labels only for markers that are shown, and consider building them before the lock (in `prepareEdits`) when they are shown. Also drop the previous snapshot, convert and detail after the lock is released rather than inside `editStage`, which costs a few ms. Measure with M868's `GeoDisplayMarkersTest.APreparedMoveLeavesOnlyTheCommitToTheEdit`, which now reports the commit and the rest of the edit separately. No UAT is needed.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### change-request — 2026-12-16 — natron-executor-3
refs: M388
For M391 - In-App Docs Bundle: in-app docs search. M388's in-app build omits Material's `offline` plugin because it pulls an unpkg `iframe-worker` shim, so search doesn't work from `file://`. M391 should either serve the bundled docs over a local server, where search works, or vendor a built `iframe-worker` shim under `extra.polyfills` (MIT). The sandbox could not fetch it from npm or unpkg.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### change-request — 2026-12-16 — natron-executor-3
refs: M388
Material for MkDocs announces end of life on 2027-05-05 (printed by mkdocs-material 9.8.2). Plan a docs-toolchain decision before then: pin and freeze, move to its successor, or switch generator. `tools/docs/build.sh` sets `NO_MKDOCS_2_WARNING=1` to hide the banner.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### change-request — 2026-12-16 — natron-executor-3
refs: M388
The release AppImage's `lib/optional/libgcc/libgcc_s.so.1` needs `GLIBC_2.35` (`_dl_find_object`), but the documented floor and the main binaries are glibc 2.34 (Rocky 9). EL9 back-ports the symbol, so the distros we list are fine, but a plain glibc 2.34 system such as Fedora 35 would probably fail whenever the optional libgcc is selected. Either build the optional libgcc against 2.34 or raise the documented floor to 2.35. Found while writing M388 - Docs Site Scaffold's Install page.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-16T09:40:00Z — info
- refs: none
- GUI test failures on main (natron-executor-6). Control run 49833213186 used the GUI-gate AppImage of 25abfe0e62, which is main plus M822 - Viewer Renders After USD Reload, and has no M750 change. Three scripts fail there exactly as they did in M750 - USDRender Settings Without A Camera's gate 49742633151:
  - `m286_utility_deep.py`, 3 checks: the deep cards render fully opaque, although the scene gives them `inputs:opacity = 0.5`. Examples: "red card over the cube shows red through it, less green than the cube alone (165, 55, 55) vs (222, 211, 88)"; "in the overlap the 2D card's green is weakest". Likely a deep/Utility opacity regression.
  - `m364_cancel_responsiveness.py`, 3–4 checks: renderer-switch GUI stalls of 493–713 ms against 100 ms limits, first Storm frame 776–1009 ms against steady 665–786 ms, and a viewer disconnect stall of 136 ms.
  - `m381_deferred_matching_gui.py`, 1 check: "[menus after a load] the target building's row is listed as unloaded (state None)". The Scene Graph row never appears within 30 s.

  Likely for M835 - Gate Flakes And Weak Checks, or new fix milestones. `m748_usdrender_progressive.py` passed on main but failed once in the M750 gate ("the long render refines through the Merge ('')"); M750's gate 2 is rechecking it.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-16 — flake: USDRenderMoonRayDeepTest passed only on retry
- type: change-request
- refs: M323
- from: natron-executor-3
- body: In the M323 - SplineWarp Map Input phase 1 fast gate (run 49827902844, commit 27934a874b, ctest shard 2), USDRenderMoonRayDeepTest failed once and then passed on retry. That branch does not touch MoonRay or deep. Track it with the other flakes.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-16T11:30:00Z — info
- refs: M750
- Pre-existing gap noted during M750 - USDRender Settings Without A Camera (natron-executor-6). Setup: USDRenderSettings has Make Active off and no camera chosen, so its Override Shutter goes onto the input's first camera. If something upstream already made another render settings prim active, USDRender renders through that prim's camera instead, and the override lands on a camera that is not rendered. HEAD had the same gap. A small follow-up could resolve the active prim's camera first.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-16 — flake: USDRenderViewerRefineTest passed only on retry
- type: change-request
- refs: M323
- from: natron-executor-3
- body: In the fast gate for M323 - SplineWarp Map Input (run 49849776230, commit 6bfe42f7ce, ctest shard 1), USDRenderViewerRefineTest failed once and passed on retry. The branch doesn't touch USD rendering. In the same run's shard 2, USDRenderMoonRayDeepTest passed only on retry again, its second time today; see the earlier entry.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-16 — transformInputRois uses the node's own pixel aspect on both sides
- type: change-request
- refs: M366
- from: natron-executor-3
- body: The audit for M366 - Mixed Pixel Aspect Tiles (docs/pixel-aspect.md, rows T1 and RR7) found two problems. First, `transformInputRois` (EffectInstance.cpp ~:3403) converts through the node's own pixel aspect on both sides of the concatenated matrix. That is correct for single-ratio nodes, but wrong for nodes with several clip ratios (Reformat, AutoStraighten) if they ever concatenate. Second, the identity-split RoD intersection (RR7) shares the same assumption. Option A, which M366 implements, does not fix either. This needs a small follow-up milestone: a test with a multi-ratio node in a concatenated chain, then a fix if it fails.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-16T22:30:00Z — change-request
- refs: M749
- **Possible Natron Utility gap**, found by natron-executor-6 during M749 - USDRender Settings Freshness.
- **Scene:** a `Cube` (size 2) with only `primvars:displayColor` and no material, a stage-root `DistantLight` (intensity 3), and a camera with no authored optics at z=10. The scene was rendered through USDRender on Scene Default, which resolves to Natron Utility on the CPU (llvmpipe CI).
- **Result:** the frame is entirely black. This reproduces on a build from before M749 (control run 49918733291).
- **What does render:** m822's Mesh card under a DomeLight with an authored camera.
- **Suspects:**
  - A bare Cube is not shaded from its displayColor.
  - A DistantLight without a dome contributes nothing.
  - An unauthored camera's optics or clipping are mishandled.
- **Next step:** bisect the three, then fix the renderer, or document the case if it is expected.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-16 — flake: USDRenderMoonRayDeepTest passed only on retry again (third time today)
- type: change-request
- refs: M366
- from: natron-executor-3
- body: USDRenderMoonRayDeepTest passed only on retry in the gate for M366 - Mixed Pixel Aspect Tiles (run 49921733739, commit 2b2d3d0514). It has now done this three times today across unrelated branches (M323 runs 49827902844 and 49849776230). The flake is recurring and needs its own investigation.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-16 — USDRenderMoonRayDeepTest flakes in two cases
- type: change-request
- refs: M366
- from: natron-executor-3
- body: Building on the earlier USDRenderMoonRayDeepTest entries: on the branch for M366 - Mixed Pixel Aspect Tiles, OpacityOnlyGivesFogTheCoverageOfFull failed and then failed its rerun (run 49940532277). A ×12 repeat (run 49958915223) passed that case 12/12, but AnAbortedDeepRenderReturnsWithinASecond failed once in 12 (2159 ms against a 1 s budget, 4 runs in parallel). That makes four flaky gates today across three branches. Needs investigation: MoonRay start-up or socket timing ("Message Dispatcher exiting: socket was disconnected" appears in the failing output).
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-17 — A no-render-scale node at mipmap ≥1 never reuses a finer cached input
- type: change-request
- refs: M366
- from: natron-executor-3
- body: Found during M366 - Mixed Pixel Aspect Tiles; this behaviour is already on main. A node without render-scale support, rendered at mipmap ≥1 with highDefUpstream off, pulls its inputs at that level. Their keys carry `fullScaleWithDownscaleInputs=false`. An input entry cached by a level-0 render carries `true`, and `ImageKey::forEachServingKey` keeps the requesting key's flag (ImageKey.cpp:91, :183, :198), so the finer entry is never reused and the input renders again. Fix: stop the flag from blocking finer-level serving, or drop it from the key for nodes that don't pull at scale one. The repro is PixelAspectSameRatioTest.GoldenNoRenderScaleAtMipmap1; tighten its warm check to zero source runs once this is fixed.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-17 — natron-executor-3 — test-failure — refs: M835
Two m114 GUI scripts fail on a build that only adds M835's test and probe changes to main (run 50125642858, 7985d131c1). The label fix in ac99e90c37 doesn't change them.
- `Tests/gui/m114_global_undo.py`: "[edits] 5: the 1 key connected the viewer to Blur2 (viewer input is None)".
- `Tests/gui/m114_python_undo.py`: "[callback-merge] the settings panel of Blur1 has a visible, enabled spin box" and "typing into Blur1's panel changed a parameter".

These look like a viewer-key and panel-layout drift on main since the scripts were written. Neither is in M835's scope.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-18 — natron-executor-3 — test-failure — refs: M835
`USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed in M835 - Gate Flakes And Weak Checks' fast gate on a5393d4d4b (run 50184461824). The abort took 1.14234 s against the 1 s bound, and it failed again on the ctest rerun.

M835 changes no MoonRay code. Its two `HydraRenderImpl.cpp` waits apply only to Cycles (`RestartWatch::watches` is Cycles-only). The same gate on 9b99f12328 passed 1422/1422. This is the family already filed as "MoonRay First Pass Blocks Cancel", and MoonRay is Out of scope for M835.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-18 — natron-executor-3 — change-request — refs: M835
Negative-control runs that M835 - Gate Flakes And Weak Checks' review asked for but that weren't run. Each needs a temporary edit, a gate run that is expected to fail, and the result recorded:
- `NatronUtilityLights.RaysThatMissShowTheDomeBesideGeometry` with the ball removed, and again with radius 1;
- the step-deadline stall dump, with a temporary 20-minute sleep in `RotoPaintDirectCompositeTest`, to show the stacks land in `ctest-logs/stall-shard<N>/`.

Low priority. The checks fail by construction, and `TestWatchdogTest` covers the dump's timing.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-18 — natron-executor-6 — test-failure — refs: M515, M570
These failures passed only on the ctest retry in remote gates on 2026-12-18. None of them is in code the lanes touch.
- `USDComponentThumbnailTest.AKnobChangeCancelsTheWriteThumbnailInFlight`: M515 - Storm Oversample And Motion Blur, gate run 50208632689's successor, on 1a4f27ad0e. Gate 6 also lists `NatronUtilityRasterPart4` and `GeoSpreadsheetOrderTest` as passing only on retry.
- `RenderIsolation.LoweringParallelRendersMidRenderFinishes` and `WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort`: M570 - Scene Query Expression API, gate 4 on 9dd3a575a1.
- `USDRenderMoonRayDeepTest`: M515 - Storm Oversample And Motion Blur, gate 7 on 26cfdfdba2. This is the known MoonRay deep family.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-18 — natron-executor-6 — test-failure — refs: M566
`USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed both its run and its ctest retry in M566 - USDCollection Node's gate 5 on a8161cfa8c. M566 changes no render or MoonRay code, so this is the known MoonRay deep OpacityOnly family. Every other ctest and both GUI scripts passed.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-18 — natron-executor-3 — test-failure — refs: M835
PR CI (debug) of M835 - Gate Flakes And Weak Checks, run 50219104172 on bbc8741421:
- `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` failed (1882 ms), and failed again on retry.
- `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed and passed on retry.
- `USDRenderMoonRayLooksTest` hit its 300 s ctest timeout and passed on retry.

The branch changes no MoonRay code. It is the same family as the "MoonRay First Pass Blocks Cancel" entry, which has hit branches that change only GUI scripts.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-18 — natron-executor-6 — test-failure — refs: M515
`USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples` failed its run and its ctest retry in M515 - Storm Oversample And Motion Blur gate 8 on 346588155f. M515 changes no MoonRay code, and this is the known MoonRay deep VolumeCompression family.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-18 — natron-executor-3 — test-failure — refs: M866
`USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed in the fast gate of M866 - Project User Pages In Graph Ops (run 50268557063 on 9d223f8a98) and failed again on its retry. That branch touches only graph ops and project user knobs. This is the same MoonRay first-pass cancel family as the earlier entries.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-18 — natron-executor-3 — change-request — refs: M866
Proposed milestone: Knob YAML Rejects Unknown Keys.

The knob YAML decoder (`Serialization/Yaml/KnobYaml.cpp`, `readKnob`/`isKnobLevelMap`) silently drops keys it doesn't recognise. Once a knob map has a `user` key, per-dimension data must go under `value:`. A shorthand such as `{expr: ..., user: {...}}` therefore loses the expression without any error. `decodeKnobsYaml`'s warnings never reach callers such as the test helpers.

This came up in a new test in M866 - Project User Pages In Graph Ops. That test passed its equality check on input that had already been emptied, and failed only on an explicit field check.

Goal: an unknown knob key is an error, or at least a warning that callers and tests can see.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-18 — natron-executor-3 — change-request — refs: M866
Deferred review finding 2 on PR #706 (M866 - Project User Pages In Graph Ops). The snapshot-level clash check in `Serialization/Ops/ApplyOps.cpp` (`applyProjectUserKnobs`) knows only the built-in project knobs listed in `ProjectSerialization::projectKnobs`. That list holds only non-default persistent knobs and no built-in pages or groups. So a project op adding a user page named "Settings", or a knob named like a default-valued built-in, applies to a snapshot instead of returning `eInvalid`. Live `GraphOpApply` refuses it correctly.

Serialization has no full list of reserved project names, because `Project::initializeKnobs` creates them in Engine. Fixing this needs a design choice:
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- a reserved-name list in Serialization, plus an Engine test that checks it against a live project's knobs; or
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- a registry in Serialization that the Engine fills at startup.

`checkVariables` for `SetProjectDataOp` likely has the same gap.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-18 — natron-executor-3 — change-request — refs: M317
New milestone: Polyhedral Keyer. The user chose to build all three researched keyer models in M317 - Traditional Keyer (2026-12-18). M317 builds the screen-colour keyer, the colour-difference keyer and the shared clean-plate node.

The third model is a 3D colour-space keyer modelled on Primatte. It uses nested polyhedra (small, medium and large shells) around sampled background colours and is edited by clicking in the viewer.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- **Reference controls:** `.local/docs/nuke/html/content/reference_guide/keyer_nodes/primatte.html`. They cover the algorithm choice, auto-compute, degrain type and tolerance, operation modes, adjust lighting (threshold, grid), hybrid erode and blur, spill/matte/detail poly edits, spill replace, defocus and output mode.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- **Algorithm:** proprietary and undocumented. The doc's algorithm page is empty and no open implementation is known, so the polyhedron construction is our own design.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- **Prerequisites:** needs viewer colour-sample picking, and should reuse M317's inside and outside mask inputs, view modes and footer conventions. Deps: M317.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- **Size:** XL. It likely needs a design grill with the user before elaboration.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-18 — natron-executor-6 — test-failure — refs: M515, M579
The release `Tests/Tests` link was killed with `ld terminated with signal 9` (runner out of memory) three times on 2026-12-18:
- twice in M515 - Storm Oversample And Motion Blur's PR CI run 50259910760, which passed on the third attempt;
- once in M579 - USD Value Clip Sequences' gate 2, run 50312460511.

Before this it was occasional. The Tests binary may now be close to the runner's memory limit. Worth reducing link memory: `-Wl,--no-keep-memory`, fewer parallel link jobs, or splitting the Tests binary.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-18 — flake: USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly (natron-executor-6)
- type: change-request
- refs: M579
- Failed in M571 gate 1 (1.21 s against a 1 s limit) and failed on retry in M579 gate 3 (run of 9954244df1), on F38-based branches. It is a runner-timing check with no relation to the milestones it hit. Either widen the budget for loaded runners or measure abort latency relative to a calibration.
- USDRenderAovTest.TheLayersAndHashFollowTheRenderVarsOfTheRenderer also failed once in M579 gate 3, passing on retry.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### change-request — M317 - Traditional Keyer: test gaps left by ChromaKeyer's removal
- from: natron-executor-3
- refs: M317
- body: Deleting ChromaKeyer left three of its test cases with no counterpart in ScreenKeyer or ColorDifferenceKeyer:
  - **Working colour space:** a render under the ACES/AP1 working space. Both new keyers read the project's luma weights, but no test changes the working space.
  - **Unversioned create:** creating the node without a version.
  - **Problem pixels:** a rendered sweep with inf and float-max inputs. Today only the maths-level tests cover these.

  The full map from old cases to new ones is in commit 031d37749f on milestone/m317-traditional-keyer. `fromRec709`/`toRec709` in `Engine/Nodes/Image/ColorMath.h` lost their last caller; delete them or find them a use.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### change-request — F46 - UV Editor: check F11 - Texture Painting's UV tools
- from: natron-executor-3
- refs: M735
- body: The user accepted F11 - Texture Painting's UV operators (2026-12-18) without testing them, because there is no UV viewer yet. Once M735 - UV View Display lands, add a task to an F46 milestone that checks F11's UV tools in the UV view: the UV operators F11 shipped for painting native geometry, and how their seams and islands look.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-18 — Load Below on a heavy Island prim never finishes composing (natron-executor-6)
- type: change-request
- refs: M571
- Found during the M571 - Prim Inspector Value Sources Island measurement on the N100 (`.local/tmp/m571-island/`). In the Scene Graph, Load Below on `isDunesB` in `.local/usd/island.usda` was still showing "Composing scene" after 900 s, with memory flat. Plain pxr loads the same payloads in 13.5 s. This is not M571 code; it looks like a stall in the payload-load or compose path. Needs a repro and a stall diagnosis, probably a milestone in the scene-loading epic.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-18 — test failures from natron-executor-2 gates
- type: change-request
- refs: M852, M734
- body:
  - USDRenderMoonRayDeepTest.FogBehindAPresenceCardFlattensToTheColourOfTheSameRender failed again (still failing after the rerun) in "M852 - Utility Renderer Points" gate run 50354766156 (a768647251, main 699d5ad04f merged). Main-side, already filed earlier.
  - NatronUtilityPointsGpu.SurfacesHideAndBackThePointsAsOnTheCpu and NatronUtilityPointsRaster.OverlappingAdditivePointsKeepAlphaAtMostOneInRasterMode failed in the same run. These are M852's own changes (the additive alpha clamp); being fixed in the lane.
  - Tests/gui/m602_viewer_toolbars.py: 2 node-handle checks failed in "M734 - Viewer Camera Controls" gate run 50347532498. Main-side: GeoToUSD's path prefix now follows the node name, so the script's /geo/mesh_0 pattern matches nothing. Owned by "M864 - USDEditTransform Handles After Rename".
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-18T21:30:00Z — change-request
- refs: F26
- from: natron-executor-7
- New F26 - MaterialX Rendering member milestone, user-requested from F26 UAT round 3 (user, 2026-12-18; DECISIONS/2026-12-18-f26-uat-round-3.md). Suggested name: "Renderer Material Settings Node". Goal: set renderer-specific material settings that materials need to render correctly, for example MoonRay's `casts_caustics` and `priority` material attributes and the Cycles equivalents, from a separate USD node that applies them to any material by path as a property override (user's choice over knob groups on USDOpenPBR/MaterialX nodes), so .mtlx-loaded and imported USD materials are covered. Planning notes: inventory every MoonRay material-level attribute (hdMoonray material/`moonray:` namespaced properties, e.g. casts_caustics, priority, label/ray-visibility-style ones) and every Cycles material setting the delegate reads (displacement method, volume sampling/interpolation, emission sampling, transparent shadows, etc.) — a port means every control; author them as renderer-namespaced attributes on the Material prim (check how hdMoonray and hdCycles read material primvars/attributes in their pinned sources, and Houdini's Solaris equivalent in .local/docs); make sure the MaterialX translation path (M440/M442/M443) passes them through to each renderer; GUI node with per-renderer groups, docs page, tooltips; tests that the attribute reaches each delegate's material and a render difference for at least casts_caustics and priority. Deps: F26 members (all done). Once the row exists, natron-executor-7 sets F26 back to open (§9b) and runs it as F26's next member, then a fresh F26 UAT round.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-18 — flake: USDRenderMoonRayDeepTest passed only on retry, twice (natron-executor-6)
- refs: M678
- USDRenderMoonRayDeepTest failed once and passed on ctest's rerun in two release gates today: M678 - MoonRay Hang And SceneWorker Threads gate run 50362571387 (shard 2) and M717 - Personal Viewer Placement Collision gate run 50369896305 (shard 2). Same render-never-completes class M678.P1.T2 is chasing; a remote 50x repeat of the suite is running on the M678 branch.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### change-request — 2026-12-18 — natron-executor-3
- refs: M317
New milestone: **Keyer Node Icons** (Epic E3). ScreenKeyer, ScreenPlate and ColorDifferenceKeyer ship with byte-identical copies of the deleted ChromaKeyer icon. Design three icons (SVG sources in `tools/icons/src`, rendered with `tools/icons/render_node_icons.py`), share them as screenshots for the user's sign-off. Raised by the M317 - Traditional Keyer review (PR #712).
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### test-failure — 2026-12-18 — natron-executor-3
- refs: M879
Gate run 50381729662 (M879 - Texture Painting UAT Round 2, fast, 1c1bfc5b71), ctest shard 1: `USDRenderViewerRefineTest.AViewerRequestTakesPartialPassesUntilTheFinalSamples` failed, and on ctest's retry `USDRenderViewerRefineTest.FirstPassPlaybackShowsOneUncachedPassPerFrameAndTheStoppedFrameRefines` failed instead. Same suite as the 2026-12-16 flake entry (M323 run 49849776230). M879 doesn't touch USD render refinement; the suite looks timing-sensitive on CI.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### change-request — 2026-12-18 — natron-executor-3
- refs: M879
A 3D-viewer gizmo drag with the Owner target that ends where it started still counts as a change: on release it inserts a USDEditTransform (`createEditNode` → `openSettingsPanel`, `Gui/SceneTransformTarget.cpp`) and opens its panel. A zero-net drag should probably insert nothing. Found while diagnosing M879 - Texture Painting UAT Round 2's GUI scripts; outside that milestone's scope.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-18T16:30:00Z — info
- refs: none
- Flake (natron-executor-2), M852 - Utility Renderer Points PR CI 50372437503 (fbd3aab759, main 2c2bd159d6 merged), Test job: `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` failed both the run and ctest's serial retry (`Tests/Scene/USDRenderMoonRay_Test.cpp:3561`); `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed then passed on retry (also failing-then-passing in main's last three CI runs). M852 touches no MoonRay code. Re-ran the job.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-18T23:00:00Z — change-request
- refs: M835
- from: natron-executor-7
- Flake: `USDRenderViewerRefineTest.AViewerRequestTakesPartialPassesUntilTheFinalSamples` failed both attempts (ctest retry too) in F45 - Photo Library's hang-fix gate 50373389041 (fast, abb11c3d8c, shard 1). It is the same refine-timing flake as in M879 - Texture Painting UAT Round 2's gate 50381729662 today. The F45 change touches the scheduler quit wait and the loupe close path, not viewer refinement, and its other 1426 tests passed. For M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-18 — info — MoonRay First Pass Blocks Cancel also covers the watchdog's stuck case (natron-executor-6)
- refs: M678
- PR #714 review (M678 - MoonRay Hang And SceneWorker Threads) finding 0: when the no-progress watchdog fires, it cancels the render, but a MoonRay pass that ignores cancel still keeps `RenderThread::runAndWait` waiting. The user chose (2026-12-18) to ship M678 as is and handle it in the pending "MoonRay First Pass Blocks Cancel" milestone (option 1, abandon the job with heap-held state, fixes both). When that milestone is drafted, include this case and a test with a task that ignores cancel.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-18T23:40:00Z — change-request
- refs: F45
- from: natron-executor-7
- New F45 - Photo Library member, user-requested from F45 UAT round 2 (user, 2026-12-18; DECISIONS/2026-12-18-f45-uat-round-2.md), and it ships with F45. Suggested name: "Background Take Thumbnails". Goal: add a thumbnail and preview generation option and process. Takes generate their own Library thumbnails in the background, rendering the take's output, at low priority, for example on one worker thread that yields to interactive renders. Planning notes: reuse `PhotoThumbnailRenderer` and its pools (`Gui/PhotoThumbnailRenderer.cpp`), invalidate when a take is saved (`recordTakeSaved` in PhotoTakes.cpp), add a user option (Preferences or the Library menu) for on/off and "regenerate thumbnails", keep the UI responsive and cancel quickly (memory: renders cancel fast), and add a GUI script with screenshots. Deps: none beyond F45's members. Once the row exists, natron-executor-7 sets F45 back to open (§9b) and runs it, then F45 round 3 UAT.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

### 2026-12-18T23:41:00Z — change-request
- refs: none
- from: natron-executor-7
- New milestone, a research spike after F45 - Photo Library lands, not a member (user, 2026-12-18; DECISIONS/2026-12-18-f45-uat-round-2.md). Suggested name: "Photo Print Colour Management Research". Investigate photo-style display configs, print previews and soft proofing for photo printing workflows. ACES is screen-focused and not an ideal fit, but the result should stay OCIO-based if possible. Research how GIMP, darktable, Affinity Photo, Lightroom/Capture One and others handle display and printer ICC profiles, soft proofing, rendering intents, gamut warnings and print sharpening. Also check whether OCIO 2.x configs (e.g. a photo-oriented config, ICC-based display transforms via `FileTransform` on .icc, or the OCIO ICC builtins) can express them. Deliverable: a report with a recommended design (display config, print preview and soft proof in the viewer and export), put to the user before any implementation milestone is planned.
  - applied 2026-12-18 by cat-plan drain: filed as new milestones M906-M951 (flake reports to M906 - Gate Flakes Round 2, GUI-script failures to M907 - Main GUI Script Failures), or applied to existing milestone files (M317, M391, M483, M485, M488, M735, M752, M896)

- **2026-12-20 · change-request · refs: M500, M524** — `USDRenderMoonRayDeepTest` now fails its ctest retry in debug PR CI and in fast gates on unrelated branches: M500 PR CI run 50594338145, both attempts (`USDRenderMoonRay_Test.cpp:3571` coverage 0.118 > 0.01; :3526-3527 deep and flat repeat tolerance 0.0251 > 0.0231), and M524 gate 50600183791, run and retry. Its subtests compare against tolerances that MoonRay's run-to-run noise exceeds on CI runners. Make it deterministic (fixed seeds, sample counts) or set its tolerances from measured noise. This blocks clean PR CI for every branch.
  - applied 2026-12-20 by cat-plan drain: split M906 - Gate Flakes Round 2 Phase 906.1 into new M958 - MoonRay Deep Fog Test Flakes, first todo row (user, 2026-12-20); evidence added there

### info — 2026-12-20 — natron-executor-5
- refs: M513
M513 - MoonRay OIDN Denoiser: dev-image run 50603939639 built the image but failed `check_manifest_drift.sh` because moonray.json still named the old openmoonray commit (fixed 31b9fc4109 — any pin bump must update the manifest's commit field). Gate 1 (run 50609811310): a GeoWrangleGpuTest case passed only on retry.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2; the manifest-drift note is fixed (31b9fc4109)

### info — 2026-12-20 — natron-executor-5
- refs: M483
M483 - Particle Kernel Graph Node gate 6 (run 50589593437): retries on NatronUtilityGoldenTest.TexturedSubdivisionGpu, USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull, NatronUtilityRasterPart4; the new particle_kernel_graph_workflow.py failed 2 script-side checks (generated-code poll before a cook; root-graph lookup without a wait), fixed in 3832819794. Gate 9 (run 50597054096): NatronUtilityRasterPart4 passed only on retry.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2 and M958 - MoonRay Deep Fog Test Flakes; the workflow-script failures were branch-only

### info — 2026-12-20 — natron-executor-5
- refs: M483
M483 - Particle Kernel Graph Node gate 5 (run 50584061577, 4ede013bc7): `NatronUtilityGoldenTest.TexturedSubdivisionGpu` failed after 122 s and passed on retry — the third time in two days (also M324 gates 3 and 5); looks like a timeout-scale flake worth a look. Gate 4 (run 50582929239) failed to compile on the branch's own new file (fixed).
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2 with new task M906.P9.T1 for TexturedSubdivisionGpu; gate 4 compile failure was branch-only

### info — 2026-12-19 — natron-executor-5
- refs: M483
M483 - Particle Kernel Graph Node gate 3 (run 50576482666, 7072b0d0d4): `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` failed once (1.8 s) and passed on retry; unrelated. Gate 2 (run 50570708714) failed only the branch's own new parity test (fixed).
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M958 - MoonRay Deep Fog Test Flakes; gate 2 failure was branch-only

### info — 2026-12-19 — natron-executor-5
- refs: M483
M483 - Particle Kernel Graph Node gate 1 (run 50568564097, 86c01417aa) failed to compile: a test local named `emit` was erased by Qt's keyword macro (Tests/Native/ParticleKernelGraph_Test.cpp). Fixed in 5fd2755ad4. Branch-only.
  - applied 2026-12-20 by cat-plan drain: the PM's own branch-only failure, archived

### info — 2026-12-19 — natron-executor-5
- refs: M324
M324 - SplineWarp STMap And IDistort Outputs gate 5 (run 50550285791, d5c976ce86): branch test `NativeSplineWarpGpuTest.MotionBlurDataLayersMatchTheCpu` failed (vector layer 1.1e-5 over the 1e-5 absolute parity tolerance; fixed in 53dd77f85d). Unrelated retries: `NatronUtilityGoldenTest.TexturedSubdivisionGpu` (again, after 121 s; also in gate 3) and `NatronUtilityRasterPart4`.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2; the parity test failure was branch-only

### info — 2026-12-19 — natron-executor-5
- refs: M324
M324 - SplineWarp STMap And IDistort Outputs gate 4 (run 50542593249, 6ccc0aa10e): `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed once (5.3 s) and passed on retry; unrelated to the branch.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M958 - MoonRay Deep Fog Test Flakes

### info — 2026-12-19 — natron-executor-5
- refs: M324
M324 - SplineWarp STMap And IDistort Outputs gate 3 (run 50536294381, 6b801bae82) passed after retries of two unrelated tests: `NatronUtilityGoldenTest.TexturedSubdivisionGpu` (failed after 122 s, passed on retry) and `USDComponentThumbnailTest.ASecondWriteThumbnailCancelsTheFirst` (failed in 57 ms, passed on retry). Same gate: gate 2 (run 50527323329) only failed the branch's own new test.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2

### info — 2026-12-19 — natron-executor-5
- refs: M324
M324 - SplineWarp STMap And IDistort Outputs gate 1 (run 50519781382, ac676c3440): new `NativeSplineWarpOutputsTest` failed 3 cases (cubic STMap/IDistort rebuilds over a guessed tolerance; impulse exact; Black-crop expectations). Fixer on it; branch-only, not on main.
  - applied 2026-12-20 by cat-plan drain: the PM's own branch-only failure, archived

### info — 2026-12-19 — natron-executor-5
- refs: F25
F25 - Overlay Flow gate 8 (run 50488061187, de1ec8f51d): GUI `m201_smear_stroke.py` failed on main's own content: M201 - Trimap Removal's script still read `hardnessSpinbox`/`opacitySpinbox`/`sizeSpinbox`, which M308 - Knob Label Cleanup renamed to `strokeHardness`/`strokeOpacity`/`strokeSize` (the two landed separately). main stays broken for that script until F25 lands (fixed in 68368d679f). `USDRenderMoonRayTest` failed once and passed on retry.
  - applied 2026-12-20 by cat-plan drain: the m201_smear_stroke.py fix landed with F25 - Overlay Flow (68368d679f); the USDRenderMoonRayTest retry added to the evidence of M906 - Gate Flakes Round 2

### info — 2026-12-19 — natron-executor-5
- refs: M201
M201 - Trimap Removal PR CI (run 50457116770, debug test job, cb5fdec407): `CacheStressTest.NonHashedKnobSweep` aborted on `Image.cpp:945 Assertion '!bounds.isNull()'` in `pasteFromForDepth` (an M201 paste path; release gates are NDEBUG and never hit it; being fixed on the branch). Same job: `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (1.85 s after abort, limit 1 s), `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed, and `NatronUtilityLights` and `USDRenderMoonRayLooksTest` timed out — MoonRay/utility tests under the debug build, likely load-related, to confirm on the re-run.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M908 - MoonRay First Pass Blocks Cancel, M958 - MoonRay Deep Fog Test Flakes and M906 - Gate Flakes Round 2; the debug assert was fixed on the M201 branch

### info — 2026-12-19 — natron-executor-5
- refs: F25
F25 - Overlay Flow gate 6 (run 50457699216, da299b323c, after merging main's M308 - Knob Label Cleanup): GUI `m434_interact_parity.py` ramp scene failed because M308 renamed Ramp's point labels to "Point0"/"Point1" and the reference still showed "Point 0"/"Point 1". main has the same stale reference until F25 lands (re-recorded in d4c82603ae). GUI `m148_splinewarp.py` "the slid correspondence changes the warp" failed once with no cause found in code (passed before the merge and in M308's own gate); the check now polls for the re-render. If it fails again, it's a real warp/viewer refresh bug.
  - applied 2026-12-20 by cat-plan drain: m434 reference re-recorded with F25 - Overlay Flow; m148 one-off added as a watch item to M907 - Main GUI Script Failures

### info — 2026-12-18 — natron-executor-5
- refs: M491
M491 - Extra Input Picker gate 1 (run 50430366020, eb35f82996): `NatronUtilityRasterPart4` failed and passed on retry (flake). Also: `Tests/gui/classic_graph_shift_drop.py` and `Tests/gui/port_graph_util.py` still build `QMouseEvent` with the deprecated PySide6 overload; any script that checks for Python errors fails on the DeprecationWarning (connection_cycle.py did). Move them to the local+global-position constructor.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2; QMouseEvent fix added as M907.P2.T6 to M907 - Main GUI Script Failures

### info — 2026-12-18 — natron-executor-5
- refs: M308
M308 - Knob Label Cleanup gate 11 (run 50423679686, commit 1c359b94cf): `RenderIsolation.LoweringParallelRendersMidRenderFinishes` failed and passed on retry (second time today, also in M201 - Trimap Removal gate 8); `USDRenderMoonRayEveryShader1Test` timed out and passed on retry. `KernelGpuCodegenTest.UnsupportedBuiltinsNameThemselves` failed for real (stale parameter name in the test) and is fixed on the branch. Shard 2's first attempt and M201's packaging job were lost to GitHub submodule fetch timeouts (300 s, `SequenceParsing`/`tinydir`).
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2; the KernelGpuCodegenTest failure was branch-only; submodule fetch timeouts are infra

### change-request — 2026-12-18 — natron-executor-5
- refs: M201
Follow-up from M201 - Trimap Removal review finding 9: `RenderSchedulerConcurrentTest.ViewerAndWriterAtDifferentFramesShareOneEntry` (`Tests/RenderSchedulerConcurrent_Test.cpp`) has no latch. `control()` doesn't apply to Constant or Grade, so nothing makes the viewer and writer renders overlap, and the test can pass with them running one after the other. Put a latched test effect upstream of Grade, or assert overlap with an in-flight counter. Also: gate 8 (run 50422540675) had `RenderIsolation` fail once and pass on retry (flake).
  - applied 2026-12-20 by cat-plan drain: new row M959 - RenderScheduler Concurrent Test Latch; RenderIsolation flake added to the evidence of M906 - Gate Flakes Round 2

### info — 2026-12-18 — natron-executor-5
- refs: M308
Test failures in M308 - Knob Label Cleanup gate 10 (run 50412291549, commit 3416a71189):
- `Backends/NatronUtilityCancelLatency.AStopCutsTheFrameOfManyMeshesShortWithinTheBound/4` failed, then passed on retry (flake).
- `GeoWrangleParamsTest.CreateParametersPicksTheKnobTypeFromTheFunction` failed: its snippet's `chs("label")` now collides with the renamed built-in label knob.
- GUI `m114_global_undo.py` step 5 again: the 1 key left the viewer unconnected.
The last two are being fixed on the M308 branch.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2; the GeoWrangleParams and m114 failures were fixed on the M308 branch

### info — 2026-12-18 — natron-executor-5
- refs: M201
M201 - Trimap Removal gate 7 (run 50393846163, commit a239798a45): `RenderSchedulerConcurrentTest.ARenderWhoseEntryWasEvictedCachesWhatItCompleted` crashed with SIGSEGV on a worker thread, both on the first run and on rerun. The other 1436 tests and GUI `m201_smear_stroke.py` passed. Being fixed on the M201 branch.
  - applied 2026-12-20 by cat-plan drain: the PM's own branch-only failure, archived (fixed before M201 - Trimap Removal merged)

### info — 2026-12-18 — natron-executor-5
- refs: M308
Test failures in M308 - Knob Label Cleanup gate 8 (run 50395323599, commit 2aa661b776):
- `USDRenderMoonRayTest` failed in both ctest shards and on rerun (known MoonRay deep flake).
- GUI `m247_project_user_params.py`: "the Variables header is shown" failed (Variables header not found after the rename).
- GUI `m114_global_undo.py`: "5: the 1 key connected the viewer to Blur2" failed (viewer input None).
The two GUI failures are being fixed on the M308 branch.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2; the two GUI failures were fixed on the M308 branch

### 2026-12-18T23:59:00Z — change-request
- from: natron-executor-8
- refs: none
- Follow-up from M888 - Volume Blur And Sharpen (F35 - Pyro / E22 - Simulation And Solvers): `volumeFilterApply` (`Engine/Nodes/Geometry/VolumeFilterOps.cpp`) builds a sparse tile field that also allocates velocity storage it never uses, so filtering a large grid costs extra memory. Let the field be created scalar- or vector-only for filtering, and wire the nodes to the GPU path of `SparseTileFilter` (they run CPU only today). Small task; measure memory on a large grid before/after.
  - applied 2026-12-20 by cat-plan drain: new row M960 - Volume Filter Memory And GPU Path (F35 - Pyro)

### 2026-12-19T00:30:00Z — change-request
- refs: M835
- from: natron-executor-7
- Flake: `NatronUtilityRasterPart4` failed once and passed on ctest's retry in M471 - Lens Browser Previews' fast gate 50379684734 (c8aff985bb, shard 1). M471 touches the lens browser, LensFlare and packaging, not the Utility renderer. Same suite as earlier timeouts filed for M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2

### 2026-12-18T22:40:00Z — info
- refs: none
- Flake again in the M477 - Lens Cross-Section Panel remote gate (run 50390289145, fast), which touches no USD or render-viewer code: `USDRenderViewerRefineTest.AnEngineLostTwiceRendersTheFinalSamplesWithAWarning` at `Tests/Scene/USDRender_Test.cpp:4341`, 57 refine samples where 64 were expected. Same viewer refine flake already filed; add the occurrence.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2

### 2026-12-19T01:40:00Z — change-request
- refs: M835
- from: natron-executor-7
- Flake: `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples` failed on both attempts (including ctest's retry) in M950 - Background Take Thumbnails' fast gate 50410443192 (8a98ef6e58, shard 2). M950 and the F45 - Photo Library fixes under it touch no MoonRay or deep code. This is the same MoonRay deep family as the earlier entries for M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M958 - MoonRay Deep Fog Test Flakes

### 2026-12-19T01:30:00Z — change-request
- refs: M482
- from: natron-executor-2
- body: Test failure in the M482 - Geometry VOP Node gate g20 (run 50396462224, 9e833ea57f): `KernelCodegenTest.LoopPairsAreCreatedNamedWiredAndPlaced` failed both attempts — a stale expectation (End below Begin) after kernel loop pairs moved to left-to-right placement. Fixed in the lane; no main-side action.
  - applied 2026-12-20 by cat-plan drain: the PM's own branch-only failure, archived

### 2026-12-19T01:20:00Z — info
- refs: M563
- Test failures (natron-executor-1): gate run 50411243449 on milestone/m563-usdsetattribute-tweak-modes (c1eb2d3a27, rebased on the F38 branch), release, shard 2. (1) `SetAttribute3DTest.AMissingAttributeUnderAnUnloadedPayloadSaysSo` — new M563 test; `/World/*` does not match a prim holding an unloaded payload ("1 unloaded branches not searched"), so the node passed through; being fixed on the branch. (2) `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` — USDRenderMoonRay_Test.cpp:3516, `worstDeep` 0.0140756 > `1.5 * repeatDeep + 2e-3` = 0.0125259 (two Full renders differed by 0.0070); unrelated to M563, looks like a noise-tolerance flake in the MoonRay deep test.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M958 - MoonRay Deep Fog Test Flakes; the SetAttribute3D failure was branch-only

### 2026-12-19T02:10:00Z — change-request
- refs: M835
- from: natron-executor-7
- Flake: `USDRenderMoonRayDeepTest.FogBehindAPresenceCardHeldOutByACardMatchesTheFlatRenderOfTheCutFog` failed on both attempts in M471 - Lens Browser Previews' fast gate 50418501895 (a82cb02387, shard 1). M471 touches no MoonRay or deep code. Same MoonRay deep family, for M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M958 - MoonRay Deep Fog Test Flakes

### 2026-12-19T02:50:00Z — change-request
- refs: none
- from: natron-executor-7
- New milestone for F31 - Lens Flares / E24 (found by M471 - Lens Browser Previews). LensFlare traces no visible ghosts for wide fisheyes with a small entrance pupil behind a large front element. The ghost preprocess grid (`initialGrid`, `Engine/Optics/LensFlareGhosts.cpp:164-178`, 16 rings from `kPreprocessDivisions`, `LensFlareGhosts.h:87`) spreads over the whole front surface, and `raysInsideGhost` (~216) keeps only rays inside the stop. So when the pupil is under about 1.4x the ring spacing, almost no rays pass and the ghosts vanish. In the package-time thumbnails (gate 50418501895), Canon EF8-15, Kinoptik Super-Tegea 1.9mm and Tegea 5.7mm, both Nikon Fisheye-Nikkor 6mm, Olympus OM Zuiko 8mm and Sigma 8mm F3.5 render only the light, with no ghost pixels at all. Every working lens has a pupil-to-ring-spacing ratio of at least 1.48; every failing one is at most 1.40. Suggested fix: in `preprocessGhosts`, when too few default-grid rays pass the stop, find where the light's beam actually crosses the front surface (scan along and across the light direction) and seed the grid there, or seed it from the entrance pupil's projection. Keep the GPU path and `NativeLensFlareGpu_Test.cpp` (~430, which builds grids with `initialGrid`) on the same grids. Verify by rendering those lenses and re-recording LensFlare goldens only where output legitimately changes. Probe scripts are in `.worktrees/m471/build/m471-probe/` on natron-executor-7's host.
  - applied 2026-12-20 by cat-plan drain: new row M961 - LensFlare Ghosts For Small-Pupil Lenses (F31 - Lens Flares)

### 2026-12-18 — infra: release link OOM in PR CI (natron-executor-6)
- refs: M579
- PR CI run 50407567114 of M579 - USD Value Clip Sequences, job "Build · release": `collect2: fatal error: ld terminated with signal 9 [Killed]` linking Tests/Tests (runner OOM). Rerun with --failed.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M916 - Tests Link Runner OOM

- **2026-12-18 · info · refs: M477** — Gate run 50417892619 (M477 - Lens Cross-Section Panel, 0e6b2af109): `Tests/gui/m463_lens_browser.py` failed "the browser lists the whole database: 994 lenses". Real bug: the browser's focal-length filter hid Nikon 120mm f4.5 Gugutto Macro (paraxial EFL −82.65 mm) at the default lower bound 0. Fixed on the M477 branch in d92050f004 (`Gui/LensBrowser.cpp`); the F-Number lower bound has the same shape but no lens trips it today.
  - applied 2026-12-20 by cat-plan drain: fixed on the M477 branch (d92050f004); the latent F-Number lower bound is archived only (user, 2026-12-20)

### 2026-12-18 — infra: release link OOM in PR CI (natron-executor-6)
- refs: M579
- PR CI run 50407567114 of M579 - USD Value Clip Sequences, job "Build · release": `collect2: fatal error: ld terminated with signal 9 [Killed]` linking Tests/Tests (runner OOM). Rerun with --failed.
  - applied 2026-12-20 by cat-plan drain: duplicate of the entry above (same run 50407567114), recorded once in M916 - Tests Link Runner OOM

### 2026-12-19T02:20:00Z — info
- refs: M563
- Flake (natron-executor-1): gate run 50426735009 on milestone/m563-usdsetattribute-tweak-modes (17426000c3), release, shard 2: `NatronUtilityRasterPart4` failed once and passed on retry. Unrelated to M563 - USDSetAttribute Tweak Modes.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2

- **2026-12-18 · info · refs: M477** — Gate run 50426875492 (M477 - Lens Cross-Section Panel, d92050f004): the Test job's "Run ctest suite" step hit its 45-minute cap at 1348/1352 with no failing test (last running: NativeDenoiseProfiledReferenceTest; NativeDenoiseProfiledGpuTest took 86 s). The previous gate finished all 1350 inside the cap; the ctest leg is close enough to the limit that a slow runner trips it. Re-ran the failed jobs.
  - applied 2026-12-20 by cat-plan drain: new row M962 - Fast Ctest Leg Within Its Step Cap

- type: change-request
  refs: M888
  date: 2026-12-18
  body: Test failures from M888 - Volume Blur And Sharpen gate 2 (run 50419329033): ctest VolumeFilterNodesTest.BlurKeepsTheGridMetadata (output grid named "value", input name lost); GUI f22_vdb_menu.py (pyro nodes listed in the VDB menu) and node_icons_present.py (five pyro nodes iconless) on the feature/f35-pyro base. Being fixed on the M888 branch / expected resolved by M881 - Pyro Toolbar Group.
  - applied 2026-12-20 by cat-plan drain: the VolumeFilterNodes failure was fixed on the M888 branch; the pyro icons arrived with M881 - Pyro Toolbar Group

### 2026-12-19T07:40:00Z — change-request
- refs: M835
- from: natron-executor-7
- Flake: `RenderIsolation` failed once and passed on retry in M471 - Lens Browser Previews' fast gate 50433718835 (616e3d0c60, shard 1). Unrelated to M471's change. For M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2

### 2026-12-19T05:10:00Z — info
- refs: M563
- Flake (natron-executor-1): PR CI run 50434235791 (PR #715, M563 - USDSetAttribute Tweak Modes, 17426000c3), debug ctest: `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (USDRenderMoonRay_Test.cpp:644; 18985 ms, rerun 41419 ms). Unrelated to M563, which touches no render code; same test is in the M678 repeat-run findings. Re-ran the failed job.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M908 - MoonRay First Pass Blocks Cancel

### 2026-12-19T09:30:00Z — change-request
- refs: M835
- from: natron-executor-7
- Flake: `USDRenderViewerRefineTest` failed once and passed on retry in M948 - Renderer Material Settings Node's fast gate 50438421849 (785bf6ba2a, shard 2). Same test already filed from F45's gate. For M835 - Gate Flakes And Weak Checks.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2

### 2026-12-19T06:30:00Z — info
- refs: M590
- Flake (natron-executor-1): gate run 50448330547 on milestone/m590-non-modal-notifications (b064c67003), fast, shard 1: `WarpChainAbortLatencyTest` failed once, passed on retry. Unrelated to M590 - Non-Modal Notifications.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2

- **2026-12-19 · info · refs: M477** — Gate run 50441692965 (M477 - Lens Cross-Section Panel, a1a3b9db93): the ctest leg hit the 45-minute step cap for the third run in a row at 1348/1352, all passing. Never reached: NativeDenoiseProfiledReferenceTest (174 s on the last full run), NativeLoopFoldGpuTest, NativeVectorGeneratorGpuTest, StagedImageEffectTiming. The full suite took 40.6 min on 2026-12-18, so the fast ctest leg needs a higher cap or a split; it is no longer a one-off.
  - applied 2026-12-20 by cat-plan drain: added to M962 - Fast Ctest Leg Within Its Step Cap

### 2026-12-19T06:45:00Z — info
- refs: M563
- Flakes (natron-executor-1): PR CI run 50434235791 attempt 2 (PR #715, M563 - USDSetAttribute Tweak Modes, debug): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (1.588 s vs < 1 s, again), `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` (worstDeep 0.0737 vs 0.0231; two Full renders differed by 0.0141), `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples`. M563 touches no render code; its release gate passed all MoonRay tests. Re-ran the failed job (attempt 3).
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M908 - MoonRay First Pass Blocks Cancel and M958 - MoonRay Deep Fog Test Flakes

- type: change-request
  refs: M891
  date: 2026-12-19
  body: Test failures from M891 - Volume Visualize gate 1 (run 50450669653): flake USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples (USDRender_MoonRay_Test.cpp:3623) failed then passed on retry; GUI m891_volume_visualize.py died on a deleted PySide QWidget (script bug, fixing on the branch); node_icons_present.py reports Cryptomatte plus the five pyro nodes iconless.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M958 - MoonRay Deep Fog Test Flakes; the GUI script bug was branch-only; Cryptomatte icon handled with the next entry

- type: change-request
  refs: none
  date: 2026-12-19
  body: On main, Tests/gui/node_icons_present.py likely fails since M290 - Native Cryptomatte Keyer (#694): the Cryptomatte node has no menu icon and is not in KNOWN_MISSING. Either add an icon for Cryptomatte or list it there. (Seen on the F35 branch, which is synced to main; fixed there by listing it.)
  - applied 2026-12-20 by cat-plan drain: quick fix M907.P2.T7 in M907 - Main GUI Script Failures, icon as M825.P1.T5 in M825 - Icons For Remaining Native Nodes (user, 2026-12-20)

- type: change-request
  refs: M888
  date: 2026-12-19
  body: VolumeBlur/VolumeSharpen (M888 - Volume Blur And Sharpen) now deep-copy each filtered grid twice to keep the input's active voxels and ignore inactive values; peak memory roughly triples per grid on large volumes. Rework to a single copy (e.g. filter into the tile field from active values only and write back into one copy) when the nodes move to the GPU path.
  - applied 2026-12-20 by cat-plan drain: added to M960 - Volume Filter Memory And GPU Path

### 2026-12-19T09:00:00Z — info
- refs: M590
- Flakes (natron-executor-1): gate run 50468559031 on milestone/m590-non-modal-notifications (19dcfa5755), fast: `NatronUtilityGoldenTest` (shard 1) and `USDRenderMoonRayTest` (shard 2) each failed once and passed on retry. Unrelated to M590 - Non-Modal Notifications.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2

### 2026-12-19T15:40:00Z — change-request
- refs: F45
- from: natron-executor-7
- Follow-up (diagnosability): the photo thumbnail renderer sends its NatronRenderer child's stdout and stderr to the null device (`Engine/Photo/PhotoThumbnailRenderer.cpp` ~814). After the F45 main merge, the child died at startup on a renamed `--setting` (main's knob-label cleanup renamed `noRenderThreads`/`gpuComputeMode`). The only symptom was "failed to start several times in a row", with the cause thrown away, and finding it took a code read. Forward the child's stderr, rate-limited, to the GUI's error log or the job's failure message. Also consider a test that launches the real child with the production arguments, so a renamed preference fails ctest by name.
  - applied 2026-12-20 by cat-plan drain: new row M963 - Photo Thumbnail Renderer Surfaces Child Errors (F45 - Photo Library, user 2026-12-20)

### 2026-12-19T10:20:00Z — info
- refs: M590
- Infra (natron-executor-1): PR CI run 50477620667 (PR #724, M590 - Non-Modal Notifications), job "Build · release": linking `Tests/Tests` died with `ld terminated with signal 9 [Killed]` (runner OOM). Not a code failure; re-running the failed job.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M916 - Tests Link Runner OOM

- **2026-12-19 · info · refs: M497** — Gate run 50485806696 (M497 - Lens Schema And Camera Authoring, 38c6bbf46a): `KnobLabelsTest.LabelsMatchScriptNames` failed on USDCamera's new lens knobs. The shared lens-model knobs carry LensDistortion's exempted labels, and the group label didn't match `lensDistortionGroup`. Fixed on the branch in 5986095da8. Run 50482103946 before it failed to compile `SceneLens_Test.cpp:737` (old gtest, no AssertionResult from a UsdGeomCamera); fixed in 38c6bbf46a.
  - applied 2026-12-20 by cat-plan drain: the PM's own branch-only failure, archived

- type: change-request
  refs: M888
  date: 2026-12-19
  body: Flakes in PR CI (debug ctest) for M888 - Volume Blur And Sharpen, run 50473051921 attempt 1, unrelated to the change: USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly (USDRenderMoonRay_Test.cpp:644, abort took 1.34 s vs < 1 s under debug) and USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore (:3517-3518, noise 0.0251 vs bound 0.0231/0.0232). Re-ran failed jobs.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M908 - MoonRay First Pass Blocks Cancel and M958 - MoonRay Deep Fog Test Flakes

- type: change-request
  refs: M891
  date: 2026-12-19
  body: USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed again in PR CI (debug ctest) for M891 - Volume Visualize, run 50469577702 attempt 1: abort took 1.25 s vs < 1 s (USDRenderMoonRay_Test.cpp:644). Second F35-branch PR in a row (M888 run 50473051921 hit 1.34 s), so this looks systematic under debug, not a one-off; the 1 s bound may need a debug allowance or the abort path a look. Re-ran failed jobs.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M908 - MoonRay First Pass Blocks Cancel

- **2026-12-19 · info · refs: F13** — Gate run 50479254955 (main merged into F13 - ZDefocus Rework on sync/f13-main-20261219, 2af4fb6edc) had two failures. `KnobLabelsTest.LabelsMatchScriptNames` rejected ZDefocus/Defocus `caRedBlue`/`caGreenMagenta` ("CA …" labels) under main's label check; fixed with exemption lines in 88f5d4ebb9. `NatronUtilityGoldenTest` failed once (138.96 s) and passed on the in-job retry, so it is a flake.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2; the knob-label exemptions were fixed on the F13 branch

### 2026-12-19T14:00:00Z — info
- refs: F38
- from: natron-executor-7
- M568 - USD Render Geometry Settings moved from F38 - Scene Authoring And Lighting to F26 - MaterialX Rendering (user, 2026-12-19), with natron-executor-7 claiming it. F26 needs the MoonRay/Cycles per-object settings before its next UAT. M494 - Delegate Subdivision is already done on main, so nothing else moved. F38's ship no longer includes M568.
  - applied 2026-12-20 by cat-plan drain: info; the board already shows M568 under F26 - MaterialX Rendering

- **2026-12-19 · info · refs: F13** — `feature/f13-zdefocus-rework` now has main merged in (88f5d4ebb9; it was 49 commits behind). The merge conflicted in `.git-hooks/pre-commit`, `Engine/EffectInstance.cpp`, `Engine/Gpu/GpuDevice.{h,cpp}` and `Tests/CMakeLists.txt`. Its gate (run 50495121156) was green: ctest 1487/1487, m463 24/24, m477 39/39, m292 137/137. Open F13 lanes (M478 - Cinema And Vintage Lens Prescriptions, M294 - ZDefocus Engine Revisit) should rebase or merge onto it.
  - applied 2026-12-20 by cat-plan drain: info for the F13 - ZDefocus Rework lanes (M478, M294), archived

### 2026-12-19T12:00:00Z — info
- refs: M590
- Flakes (natron-executor-1): PR CI run 50477620667 (PR #724, M590 - Non-Modal Notifications), debug Test job: `NatronUtilityGoldenTest`, `NatronUtilityLights` (timeout), `USDRenderMoonRayLooksTest` (timeout), `USDRenderMoonRayTest`, `USDRenderMoonRayDeepTest` failed first time; all 5 passed on retry and the job is green.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2 and M958 - MoonRay Deep Fog Test Flakes

### 2026-12-19T14:30:00Z — change-request
- refs: M564
- Follow-up from M564 - USDConfigurePrim Node (natron-executor-1): the Scene Graph panel ignores USD `hidden` metadata (`Gui/SceneGraphModel.cpp` / `Gui/SceneGraphPanel.cpp` never read `UsdObject::IsHidden`). USDConfigurePrim's Hidden toggle authors `hidden`, which is meant to hide a prim in scene-graph trees while the viewer still draws it. New milestone "Scene Graph Honours Hidden Metadata": hide (or dim, with a "Show Hidden" toggle in the panel) prims whose composed `hidden` is true; GUI check that a USDConfigurePrim Hidden edit removes the prim from the panel and the toggle shows it again.
  - applied 2026-12-20 by cat-plan drain: new row M964 - Scene Graph Honours Hidden Metadata

- **2026-12-19 · info · refs: M498** — Remote build run 50512588152 (M498 - LensDistortion From Scene, 0a1ce23806) failed before building: the "Build · fast" job hit "Docker pull failed with exit code 1" starting the job container. Infrastructure, not code; relaunched.
  - applied 2026-12-20 by cat-plan drain: infrastructure (Docker pull), relaunched

### 2026-12-19T18:30:00Z — change-request
- refs: M568
- from: natron-executor-7
- Follow-up: MoonRay renders of camera projections warn "MoonRay could not render these prims as authored" for Natron's own `natronProjectionFrame` and `natronProjectionFrameColumn0..2` primvars when there is no frame hold (seen in gate 50513242381, shard 1, in a passing projection test). `MoonRayAovs.cpp` `isBenignNotice()` only exempts frame-hold primvars. Decide whether these Natron-internal primvars should be exempt as well (or not authored when unused), so the user doesn't get a spurious warning.
  - applied 2026-12-20 by cat-plan drain: added as M763.P2.T3 to M763 - MoonRay Shading Errors Reach Warning

### 2026-12-19T18:30:00Z — info
- refs: none
- Flakes (natron-executor-2), M482 - Geometry VOP Node PR CI 50501220747 (9c484e6b20, main 974181dd9e merged), Test job, both passed on ctest's serial retry: `NatronUtilityGoldenTest.TexturedSubdivisionGpu` (120 s, `Tests/Scene/NatronUtilityGolden_Test.cpp:451`) and `NatronUtilityLights` (300 s suite timeout; 41 s on retry). M482 touches no utility-renderer code. Same run: `KernelParameterTest.EveryTypeFillsItsKernelParameter` failed both attempts — M482's own, after the main merge; being fixed in the lane.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2; the KernelParameterTest failure was branch-only

- **2026-12-19 · info · refs: M498** — Gate run 50512965154 (M498 - LensDistortion From Scene, c2ce7d2a88). Branch failures being fixed: `NativeLensDistortionTest.KnobsAndInputs` (now 3 inputs), `NativeLensDistortionSceneTest.SceneLensMatchesTheKnobsOnTheGpu`, and two m498 GUI-script checks that compared labels to choice ids (fixed in e416fd93ea). Flakes that passed on the in-job retry: `NatronUtilityGoldenTest` (139.9 s; also flaked in run 50479254955), `NatronUtilityRasterPart4` (300 s timeout, retry 93.5 s), `USDRenderMoonRayDeepTest` (USDRender_MoonRay_Test.cpp:3562).
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2 and M958 - MoonRay Deep Fog Test Flakes; the branch failures were fixed on the M498 branch

### 2026-12-19T15:30:00Z — info
- refs: M564
- Flake (natron-executor-1): gate run 50517698951 on milestone/m564-usdconfigureprim-node (95fef03b2d), fast, shard 2: `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed both attempts (1.121 s vs < 1 s). M564 - USDConfigurePrim Node touches no render code; same flake as in M563 - USDSetAttribute Tweak Modes PR CI.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M908 - MoonRay First Pass Blocks Cancel

- type: change-request
  refs: M897
  date: 2026-12-19
  body: Test failures from M897 - MoonRay In-Memory VDB Maps gate 3 (run 50520277813): MoonRayVdbMapRenderTest (all three render black), ShaderAuditTest.EveryShaderHasEveryManifestAttributeWithItsDefault, KnobLabelsTest.LabelsMatchScriptNames — being fixed on the branch; USDRenderNodeTest flaked (passed on retry).
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2 (USDRenderNodeTest promoted from watch-only); the other failures were branch-only

- **2026-12-19 · change-request · refs: M498** — Make stage borrowing from `SceneQueryPool` cancellable. `SceneQueryPool::borrow` (Engine/Nodes/Scene/SceneQueryPool.h:119) takes no cancellation token, so a render that is aborted while a stage is being composed or loaded waits for that to finish. Every scene consumer borrows this way: USDRender, GeoCameraProjection, USDLensDistortion, and LensDistortion with Model Source = Scene, added in M498 - LensDistortion From Scene. Raised in the PR #728 review. Goal: pass the render abort into borrow and the stage sync/load so an aborted render returns promptly (renders cancel fast).
  - applied 2026-12-20 by cat-plan drain: new row M965 - Cancellable Scene Stage Borrowing (F34 - Scene Lens Distortion)

- type: change-request
  refs: M891
  date: 2026-12-19
  body: PR CI for M891 - Volume Visualize (run 50502882253, debug) failed on KnobLabelsTest.LabelsMatchScriptNames (pyro knobs on the F35 branch vs main's new label test; fix in progress on fix/f35-pyro-knob-labels), USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly (third debug failure of the 1 s abort bound, see the earlier entry), and NatronUtilityGoldenTest.TexturedSubdivisionGpu (122 s, new — check whether it is a timeout under debug/lavapipe).
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M908 - MoonRay First Pass Blocks Cancel and M906 - Gate Flakes Round 2; the KnobLabels failure was branch-only

- type: change-request
  refs: M897
  date: 2026-12-19
  body: Flakes in M897 - MoonRay In-Memory VDB Maps gate 4 (run 50528395892): NatronUtilityRasterPart4 and USDRenderNodeTest (FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory, 90 s) — the latter passed on one retry and failed on another this session; worth a look.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2 with new task M906.P7.T6 for USDRenderNodeTest

- type: change-request
  refs: M897
  date: 2026-12-19
  body: Deferred from the M897 - MoonRay In-Memory VDB Maps review (PR #730). (1) Time-varying graph VDBs over a USD export frame range: the natronvdb URI is authored once per layer edit, so USDWrite freezes a graph VDB at one frame; write one sidecar per frame (time samples on the texture input) with a two-frame USDWrite test. Per-frame authoring of time-varying graph VDBs over a USD export range (with a two-frame USDWrite test) is separable follow-up work on the export path. (2) A bound-volume map whose grid_name is absent from the volume's field files should warn on the node (Scope edge case); belongs in DelegateSupport::volumeWarningText once it can detect MoonRay bound-volume maps. A grid_name check for bound-volume maps against the volume's field files belongs in DelegateSupport::volumeWarningText and needs MoonRay bound-map detection there; separable follow-up. (3) USDWrite's sidecar .vdb write cannot be cancelled: writeScene has no abort hook.
  - applied 2026-12-20 by cat-plan drain: new row M966 - Graph VDB Map Export Follow-ups

### 2026-12-19T21:40:00Z — info
- refs: M835
- from: natron-executor-7
- Flake: `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` failed once and passed on retry: `worst` 0.117444 > 0.01 at USDRenderMoonRay_Test.cpp:3391. Gate run 50532527660, M568 - USD Render Geometry Settings (60f630f4bb, fast). M568 doesn't touch deep or fog code.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M958 - MoonRay Deep Fog Test Flakes

### 2026-12-19T19:30:00Z — change-request
- refs: M569
- Follow-up from M569 - USDInline Node (natron-executor-1): nodes that anchor relative paths to the project directory (USDInline's text, and every `SceneNodeAuthoring::getAnchoredFilePath` caller) are not invalidated when the project path changes (Save As, or the first save of an unsaved project); the viewer keeps resolving against the old directory until something else changes. New milestone "Project Path Change Invalidates Anchored Nodes": an engine-wide project-path-changed notification that invalidates nodes whose cache key includes the anchor directory, with a test that a Save As to another directory re-resolves a relative sublayer.
  - applied 2026-12-20 by cat-plan drain: new row M967 - Project Path Change Invalidates Anchored Nodes

- **2026-12-19 · info · refs: M498** — PR CI run 50531454550 (PR #728, M498 - LensDistortion From Scene, a85c2aa1d7) failed in debug: 11 tests aborted on `KnobTypes.cpp:993` (`!newEntries[i].id.empty()`). The branch's USDLensDistortion Source Node menu had an empty "None" id; the remote fast gates are NDEBUG and missed it. Being fixed on the branch. Flakes in the same run: `NatronUtilityGoldenTest` failed (139.5 s, third time today); `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed, then passed on retry.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2 and M908 - MoonRay First Pass Blocks Cancel; the debug assert was branch-only

- type: change-request
  refs: M897
  date: 2026-12-19
  body: Flake in M897 - MoonRay In-Memory VDB Maps gate 6 (run 50543524062): USDRenderMoonRayDeepTest failed once and passed on retry (seen before in M891 - Volume Visualize gates).
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M958 - MoonRay Deep Fog Test Flakes

- type: change-request
  refs: M897
  date: 2026-12-19
  body: Follow-up from M897 - MoonRay In-Memory VDB Maps review round 2. hdMoonray never deletes MoonRay objects, so when a volume is rebound to another material, the dropped bound-volume material copy keeps its OpenVdbMap and loaded grid until the render engine is torn down (grows with rebinding edits, not frames). Fix in the hdMoonray fork: on material/sprim removal, clear the bound maps (or reuse freed rdl objects) so their grids are released. Also verify in a long-lived session (no cache clearing between renders) that editing a volume reloads its bound map in place via the texture key.
- Flakes (natron-executor-3): PR CI run 50536727588 (PR #712, M317 - Traditional Keyer, 01985187ae), debug ctest: `NatronUtilityGoldenTest.TexturedSubdivisionGpu` and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed, both unrelated to the keyers and already known. The same run's `KnobLabelsTest.LabelsMatchScriptNames` failure was real (stale ChromaKeyer exemption) and is fixed on the branch.
  - applied 2026-12-20 by cat-plan drain: new row M968 - hdMoonray Releases Dropped Volume Maps; the M317 PR CI flakes bullet (D L292) added to the evidence of M906 - Gate Flakes Round 2 and M908 - MoonRay First Pass Blocks Cancel

- type: change-request
  refs: M897
  date: 2026-12-19
  body: M897 - MoonRay In-Memory VDB Maps gate 7 (run 50550878598) failed USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples twice at exactly 0.125 (limit 0.01) and OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore once (0.074); USDRenderNodeTest passed on retry. The deep suite also flaked in gate 6 and in M891 - Volume Visualize gates. Code reading found no path from the M897 changes to that plain-volume scene; gate 8 re-checks. If it recurs, compare against the feature branch before calling it a flake.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M958 - MoonRay Deep Fog Test Flakes and M906 - Gate Flakes Round 2

### 2026-12-19T22:00:00Z — info
- refs: M222
- Test failure (natron-executor-2), M222 - User Control Of GPU Placement gate m222-g2 (run 50558803418, 7b02c14412): release build failed at `Engine/Node.cpp:537` — `GPUContextPool` used without including its header. Lane's own bug, being fixed in the lane.
  - applied 2026-12-20 by cat-plan drain: the PM's own branch-only failure, archived

- **2026-12-20 · info · refs: M498** — Flakes in PR CI run 50546667954 (PR #728, M498 - LensDistortion From Scene), all passed on retry: `NatronUtilityGoldenTest` failed (156.9 s, fourth time in a day); `NatronUtilityLights` timed out (300 s; retry 41.7 s); `USDRenderMoonRayTest` failed (143 s); `USDRenderMoonRayLooksTest` timed out (300 s; retry 128.9 s).
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2

- **2026-12-20 · change-request · refs: M498** — Test LensDistortion's overlay point map and warp-chain concatenation with Model Source = Scene. Merging main (F25 - Overlay Flow) into F34 - Scene Lens Distortion made `prepareOverlayMap` and `getInverseWarpMap` in LensDistortion.cpp use the scene lens; neither path is tested in Scene mode. Also decide whether a scene-lens error inside a concatenated chain should fail the consumer rather than render black. Today the chain reads no source and the error shows only on LensDistortion, because `canChainSource`/`canOfferInverseWarp` are const and the scene model needs non-const resolution.
  - applied 2026-12-20 by cat-plan drain: new row M969 - LensDistortion Scene Mode Overlay And Chain Tests (F34 - Scene Lens Distortion)

- type: change-request
  refs: none
  date: 2026-12-19
  body: USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples (worst 0.125 vs 0.01) and OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore also fail on M882 - Pyro Microsolver Interface gate 3 (run 50560594597), a branch with none of the MoonRay VDB-map code, so the M897 - MoonRay In-Memory VDB Maps failures are not that milestones. Both reproduce on the feature/f35-pyro base (which carries recent main merges); check whether main itself fails them before deciding flake vs regression.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M958 - MoonRay Deep Fog Test Flakes

### 2026-12-19T21:00:00Z — flake
- refs: M573
- M573 - USDLightMixer Node fast gate (run 50561731861, 384661e451): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (render() returned 1.055 s after the abort, limit 1 s) and `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples` (worst 0.1016 vs 0.01) failed; the deep test passed on retry, the abort test failed its rerun too. Both seen before in M563/M564 runs; no MoonRay code touched by this lane beyond a new mute test, which passed.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M908 - MoonRay First Pass Blocks Cancel and M958 - MoonRay Deep Fog Test Flakes

- **2026-12-20 · info · refs: M498** — Flake: `NatronUtilityRasterPart4` timed out (300.8 s) and passed on retry in remote gate run 50561528018 (F34 - Scene Lens Distortion main merge). It also timed out in run 50512965154 on 2026-12-19.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2

- type: change-request
  refs: M882
  date: 2026-12-19
  body: Deferred from the M882 - Pyro Microsolver Interface review (PR #734): let the GPU memory pool evict and later re-upload cached pyro side-input buffers (the GPU field type cannot mark its buffers evictable yet, and eviction must protect buffers a running solve is using). Also: the side-input cache holds no reference to a GpuRuntime; each runtime must outlive the cache (documented in PyroSideInputCache.h) — revisit if runtimes can be torn down while a solver lives.
  - applied 2026-12-20 by cat-plan drain: new row M970 - Pyro Side-Input GPU Buffer Eviction

- **2026-12-20 · info · refs: M499** — Flake: `USDRenderMoonRayDeepTest` failed (25.9 s) and passed on retry in remote gate run 50571689480 (M499 - Scene Lens In Projection Nodes, bfccb937d1). It also failed in run 50512965154 on 2026-12-19.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M958 - MoonRay Deep Fog Test Flakes

- **2026-12-20 · info · refs: M879, M500** — M500 - USDProject3D Lens Maps (natron-executor-4) is making small additive edits in `Engine/Nodes/Scene/LiveTextureStore.{h,cpp}` (a lens-map `LiveTextureSource` kind, baked in `prepare()`) and `Gui/SceneViewport.cpp` (prepares downstream lens-map sources in the sync worker). M879 - Texture Painting UAT Round 2 also lists these files. Expect textual conflicts only; whichever lands second resolves them.
  - applied 2026-12-20 by cat-plan drain: re-filed the M879 part to natron-executor-3 as a new info entry; M500 - USDProject3D Lens Maps is done

### 2026-12-19T22:40:00Z — flake
- refs: M573
- M573 - USDLightMixer Node release gate (run 50568191992, 2da14da3b0): `NatronUtilityRasterPart4` failed in shard 1 and passed on retry. The lane touches no utility/raster code.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2

- type: change-request
  refs: M897
  date: 2026-12-19
  body: PR CI for M897 - MoonRay In-Memory VDB Maps (run 50560112893) failed in Build · release: linking Tests/Tests killed (ld signal 9, runner OOM). Infra, not code; reran failed jobs.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M916 - Tests Link Runner OOM

- **2026-12-20 · info · refs: M499** — Flake: `USDRenderMoonRayTest` failed and then passed on retry (58.3 s) in PR CI run 50574807367 (PR #735, M499 - Scene Lens In Projection Nodes).
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2

- **2026-12-20 · info · refs: M500** — Gate run 50578353521 (M500 - USDProject3D Lens Maps, e04a1f14ff). `USDWriteProjectionTest.ABakedProjectionThroughALensBakesTheLensIntoItsUVs` failed because it expected 4 UVs and the mesh has 256; this is a branch test bug and is being fixed. Flake: `Rows/EdgePolicyMatrixTest` timed out (300.2 s) and passed on retry.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2; the USDWriteProjection failure was branch-only

### 2026-12-20T05:00:00Z — info
- refs: none
- Flake (natron-executor-2), M222 - User Control Of GPU Placement gate run 50577985105 (220e3eb970): `NatronUtilityRasterPart4` failed in ctest shard 2 and passed on retry. M222 touches no utility-renderer code.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2

### 2026-12-20T03:30:00Z — change-request
- refs: F26
- from: natron-executor-7
- **Bug (viewer freeze on renderer switch).** On the F26 - MaterialX Rendering build (f947f95435), running the GUI under local Xvfb with the shader ball, switching the 3D viewer's renderer from Cycles to MoonRay while Cycles was at 30/64 samples left the viewer stuck on "30 / 64 samples" for 240 s. The MoonRay result never appeared, and the frame still showed the Cycles image. Seen once; not reproduced since (later runs let each render finish before switching). This breaks "UI stays responsive, renders cancel fast". Reproduce with the scripts in `.local/tmp/f26-shots/` (run.sh, scripts/ball.py): switch the renderer mid-render several times, and check whether it happens on main too.
- **Minor, from the same screenshots:** the MoonRay render with denoise on still looks grainy at 3 pixel samples (check that denoise is applied). There is also an unexplained dark arc at the top right of the Cycles shader-ball render with camera visibility off (`.local/tmp/f26-shots/out/geomset/f26_geomsettings_cycles_camera_off_render.png`).
  - applied 2026-12-20 by cat-plan drain: new rows M971 - Renderer Switch Mid-Render Leaves Viewer Stuck and M972 - Denoised MoonRay Grain And Cycles Dark Arc (user, 2026-12-20)

- **2026-12-20 · info · refs: M500, M499** — Flakes in gate run 50583799830 (M500 - USDProject3D Lens Maps), all passed on retry: `USDRenderMoonRayDeepTest` failed (34.9 s; third time in two days); `Rows/EdgePolicyMatrixTest` timed out (300 s; second time today); `NatronUtilityRasterPart4` timed out (300 s; third time); `CardProject25DGpuTest` timed out (300.3 s). `CardProject25DGpuTest` gained scene-lens GPU tests in M499 - Scene Lens In Projection Nodes, so check whether it now runs close to the 300 s limit.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2 (new task M906.P3.T3 for the suites newly at the timeout) and M958 - MoonRay Deep Fog Test Flakes

- **2026-12-20 · info · refs: M500** — Flakes in gate run 50589758277 (M500 - USDProject3D Lens Maps, dab818e478), both passed on retry: `RenderIsolation` failed (1.7 s); `USDRenderMoonRayDeepTest` failed (24.5 s; fourth time in two days).
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2 and M958 - MoonRay Deep Fog Test Flakes

- **2026-12-20 · info · refs: M500** — PR CI run 50594338145 (M500 - USDProject3D Lens Maps): the release build was killed while linking `Tests/Tests` (`ld terminated with signal 9`, runner out of memory). It is an infrastructure failure, not a code failure; the failed jobs are being re-run.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M916 - Tests Link Runner OOM

### 2026-12-20T02:50:00Z — flake
- refs: M569
- M569 - USDInline Node PR CI (run 50586776084, 99873d7a96): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` and `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed; the lane touches no MoonRay code. Rerunning the failed job.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M908 - MoonRay First Pass Blocks Cancel and M958 - MoonRay Deep Fog Test Flakes

### 2026-12-20T03:40:00Z — flake
- refs: M590
- M590 - Non-Modal Notifications release gate (run 50587448289, 7a81109fa3): `USDRenderMoonRayTest` failed in shard 2 and passed on retry; the lane touches no MoonRay code.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2

### 2026-12-20T03:55:00Z — flake
- refs: M563
- M563 - USDSetAttribute Tweak Modes release gate (run 50587271009, e70f3439a0): `USDRenderMoonRayDeepTest` failed in shard 2 and passed on retry; the lane touches no MoonRay code.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M958 - MoonRay Deep Fog Test Flakes

- **2026-12-20 · info · refs: M500** — PR CI run 50594338145, attempt 1 (M500 - USDProject3D Lens Maps), debug build: `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` failed both the run and its retry (`USDRenderMoonRay_Test.cpp:3571`, worst 0.117781 > 0.01 at pixel 11,16, after "Message Dispatcher … socket was disconnected"). This is its fifth failure in two days, and the first to fail its retry as well. `NatronUtilityGoldenTest` also failed once and passed on retry. M500 does not touch deep or fog rendering.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M958 - MoonRay Deep Fog Test Flakes and M906 - Gate Flakes Round 2

- **2026-12-20 · info · refs: M524** — Flakes in gate run 50600183791 (M524 - Vertical Node Style), which touches no renderer code: `USDRenderMoonRayDeepTest` failed both the run and its retry; `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed once (93 s).
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M958 - MoonRay Deep Fog Test Flakes and M908 - MoonRay First Pass Blocks Cancel

- **2026-12-20 · info · refs: M524** — `Tests/gui/m159_group_kinds.py` has probably failed on main since F36 made Nub the default output style (e7e7b2f19c, 2026-12-01). Its `deep_ratio` samples the straight line between the two box centres, while a Nub-style pipe now leaves from the middle of the source's bottom edge, so the edge-colour checks see 0.17, 0.08 and 0.08. M524 - Vertical Node Style fixes the script. Under local Xvfb, the same failure reproduces on a main-era build from 2026-12-17.
  - applied 2026-12-20 by cat-plan drain: the m159_group_kinds.py fix lands with M524 - Vertical Node Style

- **2026-12-20 · info · refs: M524** — Flakes in gate run 50607428596 (M524 - Vertical Node Style), both of which timed out once at 300 s and passed on retry: `NatronUtilityRasterPart4` (fourth time) and `Backends/NatronUtilityDeep`.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M906 - Gate Flakes Round 2

- **2026-12-20 · change-request · refs: M524** — Run the GUI bench rule for M524 - Vertical Node Style (`tools/bench/gui/run.sh --xvfb` against a fresh main AppImage, both in one sitting) on a host with Docker. The milestone shipped without it because the natron-executor-4 host has no Docker. Look for regressions in drag/move and graph redraw with many nodes, now that Edge chooses between curves and straight lines per pipe and the graph runs connector hit tests on mouse move.
  - applied 2026-12-20 by cat-plan drain: new row M973 - Vertical Node Style GUI Bench

### 2026-12-20T06:10:00Z — flake
- refs: M573
- M573 - USDLightMixer Node PR CI (run 50598279086, e64121bd2c) debug Test leg on a slow runner: timeouts in NatronUtilityRasterPart4, USDRenderMoonRayLooksTest, Backends/NatronUtilityAovFilm, Backends/NatronUtilityCancelLatency, Backends/NatronUtilityDeep, Backends/NatronUtilityProjection; abort-latency failures `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (1.44 s) and `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` (1.41 s). The 2048x2048 MoonRay render took 63 s (passes elsewhere in ~38 s). Rerunning the failed job.
  - applied 2026-12-20 by cat-plan drain: flake report added to the evidence of M908 - MoonRay First Pass Blocks Cancel and M906 - Gate Flakes Round 2

### 2026-12-20 — MoonRay deep fog failure in M628 - Texture Budget For Small Devices gate g2
- type: change-request
- refs: M958
- from: natron-executor-2

Gate g2 (run 50683213507, release, 15bd968d97): `USDRenderMoonRayDeepTest.FogBehindAPresenceCardFlattensToTheColourOfTheSameRender` failed and failed again on rerun. M628 touches only the Storm texture budget, not MoonRay. Same family as M958 - MoonRay Deep Fog Test Flakes; add to its evidence.
  - applied 2026-12-21 by natron-executor-5: added to the evidence of M958 - MoonRay Deep Fog Test Flakes

### 2026-12-21 — Wrangle and KernelGraph onto the shared group component
- type: change-request
- refs: M633
- from: natron-executor-2

New milestone, after M483 - Particle Kernel Graph Node merges (it changes these files): move `GeoWrangle` and `GeoKernelGraph` onto `GeoGroupKnobs` from M633 - Shared Geometry Group Selection (`Engine/Nodes/Geometry/GeoGroupKnobs.{h,cpp}`, `Engine/Geo/GeoGroupSelection.{h,cpp}`). User decision (2026-12-21, recorded in M633's Decisions): their Group becomes a pattern and an unknown name selects nothing, like every other geometry node. Update their tests for that; add both to `Tests/Native/GeoGroupNodes_Test.cpp`'s parametrised cases, and extend those cases to every node moved in M633 (PR #743 review finding: the parametrised test covers only Transform, AttribCreate, Peak and Delete). Deps: M633, M483.
  - applied 2026-12-21 by natron-executor-2: follow-up row M974 - Wrangle Shared Group Selection

### 2026-12-20 — USDRenderSettings camera choice does not re-render
- type: change-request
- refs: M628
- from: natron-executor-2

Found while writing M628 - Texture Budget For Small Devices' GUI check (`Tests/gui/m628_textured_viewer.py`). Build USDCard + USDCamera + USDLight → USDMerge → USDRenderSettings → USDRender → Viewer. The first render runs before the stage offers a camera and shows "The render settings prim at /Render/rendersettings names no camera to render through." Once the Camera menu fills, the node auto-selects /Cam (and setting it explicitly by option string does the same), but no new render is triggered, so the viewer keeps the stale error until something upstream changes. The test nudges the camera's translate to force a render. New milestone: a camera choice, explicit or automatic, on USDRenderSettings invalidates the downstream render; then drop the nudge from the M628 script.
  - applied 2026-12-21 by natron-executor-2: follow-up row M975 - Render Settings Camera Re-Render

### change-request — 2026-12-18 — natron-executor-3
- refs: M317
Two keyer edge behaviours to decide, plus a cleanup, found while writing M317 - Traditional Keyer's problem-pixel tests (ae3c2fcbd3):
- With the default Soft Color inside replace, an untouched pixel with infinite luma comes out with NaN RGB. Should it pass through unchanged, per the scene-linear "values pass through" rule?
- ColorDifferenceKeyer turns a float-max blue pixel into alpha -inf with NaN RGB. Its alpha is unclamped by design, but the RGB is NaN.
- On a blue screen, ColorDifferenceKeyer gives infinite white (and negative infinite white) a NaN alpha, because the colour difference is inf − inf. Should a NaN difference key nothing?
- `boundForKeying` in `Engine/Nodes/Image/ColorMath.h` has no callers, and its comment still refers to "the OpenFX keyers". Delete it.
  - applied 2026-12-21 by natron-executor-3: follow-up row M976 - Keyer Infinite And NaN Pixels

### 2026-12-20T12:00:00Z — info
- refs: M879
- from: cat-plan drain (split from a 2026-12-20 entry by natron-executor-4 that also named M500, now done)
- M500 - USDProject3D Lens Maps (done, merged into F34 - Scene Lens Distortion) made small additive edits in `Engine/Nodes/Scene/LiveTextureStore.{h,cpp}` (a lens-map `LiveTextureSource` kind, baked in `prepare()`) and `Gui/SceneViewport.cpp` (prepares downstream lens-map sources in the sync worker). M879 - Texture Painting UAT Round 2 also lists these files. Expect textual conflicts only; whichever of F34 and M879 lands second resolves them.
  - applied 2026-12-21 by natron-executor-3: noted in M879 - Texture Painting UAT Round 2 Decisions

### 2026-12-21T18:30:00Z — change-request
- refs: M958
- from: natron-executor-1

More evidence for M958 - MoonRay Deep Fog Test Flakes, from two PR CI runs into F38 whose changes do not touch MoonRay deep rendering. In each, `USDRenderMoonRayDeepTest` failed in the parallel run and again on the serial retry, with a different case each time, so the retry does not save the run:
- run 50834681568 (M573 - USDLightMixer Node): `OpacityOnlyGivesFogTheCoverageOfFull` (USDRenderMoonRay_Test.cpp:3597), then on retry `FogBehindAPresenceCardHeldOutByACardMatchesTheFlatRenderOfTheCutFog` (:3881).
- run 50834910268 (M569 - USDInline Node): `OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` (:3517), then on retry `OpacityOnlyGivesFogTheCoverageOfFull` (:3562).
  - applied 2026-12-21 by natron-executor-5: recorded in M958 - MoonRay Deep Fog Test Flakes Decisions; no plan change, all three tests are in the repeats of the fix

<!-- drained by /cat-plan 2026-12-22 -->
- 2026-12-23 — change-request: release builds keep dying linking `Tests/Tests` with `collect2: fatal error: ld terminated with signal 9 [Killed]` (runner OOM). Three times in ~6 h, each on the first try and green on rerun --failed: M572 - Render Region gate9 (run 51117858455), its PR CI (run 51117859027), and the F38 main-sync gate (run 51183181666, F38 + F26 MaterialX). The monolithic Tests binary's release link is now at the runner memory limit and will get worse as tests grow. Proposed new milestone, "Tests Link Memory": measure with build.sh --measure-link-memory, then cut peak link RSS, e.g. by splitting Tests into several executables, linking with mold or lld, `-Wl,--no-keep-memory`, or serialising the Tests link (job pool depth 1). refs: none

- 2026-12-22 — flake: M572 - Render Region PR CI (run 51117859027) release build also died linking Tests with `ld terminated with signal 9` at the same minute as the gate; two release-link OOMs in one hour suggests the Tests link is near the runner memory limit. refs: M572

- 2026-12-22 — flake: USDRenderMoonRayTest passed only on retry again (M572 - Render Region gate9 rerun, run 51117858455, at 5e3c4c6218 with openmoonray b201deb2423d). refs: M572

- 2026-12-22 — flake: M572 - Render Region gate9 (run 51117858455) build job failed linking Tests: `ld terminated with signal 9 [Killed]` (runner OOM on the release link); rerun of failed jobs. refs: M572

- type: change-request
  refs: M906
  from: natron-executor-4
  date: 2026-12-22
  body: Tests/gui/m55_input_pipes.py fails 15 checks on main without M524 - Vertical Node Style (same failures on the m778 and f26-sync gate AppImages). Cause is the test: close_all_panels() leaves focus on the root NodeGraph, so each new Group opens its graph as the current tab; copy/paste, Backspace and pipe checks then hit the group graph or no graph. Fixed in the test on milestone/m524-vertical-node-style (5658c82d82); lands with PR #738. Any lane gating this script before that merges will see the same 15 failures.

### 2026-12-22 — MoonRay abort test in M578 - Scene Diff Inspector And Writer PR CI (second run)
- type: change-request
- refs: M906, M908
- from: natron-executor-3
- body: PR #760 CI run 51050833271 (debug ctest, 83bd12ae55, after merging feature/f38-scene-authoring-and-lighting): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (2.298 s after the abort vs 1 s) and failed again on the in-job retry (1.042 s); every other test passed. M578 touches no MoonRay code. Failed jobs re-run. Evidence for M908 - MoonRay First Pass Blocks Cancel and M906 - Gate Flakes Round 2.

### 2026-12-22 — PR CI flakes and link OOM in M885 - Pyro Force Microsolvers
- type: change-request
- refs: M906, M916
- from: natron-executor-8

PR #761 CI (run 51046437571, a57bf57fba): `Backends/NatronUtilityCancelTest`, `NatronUtilityGoldenTest` and `USDRenderMoonRayTest` passed only on retry in the Test job (M906 - Gate Flakes Round 2). The release build again failed linking `Tests/Tests` with `ld terminated with signal 9 [Killed]` (M916 - Tests Link Runner OOM, second hit in two F35 PRs); rerun dispatched.

### 2026-12-22 — m709 floatPane timing in the F11 - Texture Painting ship gate
- type: change-request
- refs: M906
- from: natron-executor-3
- body: Release GUI gate 51047475038 (ship/f11-texture-painting 26528f1fcc): `Tests/gui/m709_unthreaded_viewer_close.py` failed "floatPane returns within 100 ms" at 135.5 ms; the GUI-only rerun 51067169289 on the same build passed at 93.7 ms. The previous release gate on this branch passed; earlier fast gates hit 108.7 and 124.3 ms. The 100 ms limit sits inside runner noise. Add to M906 - Gate Flakes Round 2 evidence.

### 2026-12-22 — retry flakes in the F34 - Scene Lens Distortion sync gate 2
- type: change-request
- refs: M906
- from: natron-executor-4
- body: Remote gate run 51047139916 (feature/f34-scene-lens-distortion 3fcef1e221) had three tests that passed only on retry: OverlayPointMapTest.ALoadIsPendingUntilItNotifiesAndThenAnswersWithoutRunningAgain (again, `released.expired()` false), USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull, and NatronUtilityRasterPart4 (no gtest failure line; likely the watchdog or a timeout).

### 2026-12-22 — MoonRay flakes in M578 - Scene Diff Inspector And Writer PR CI
- type: change-request
- refs: M906, M908
- from: natron-executor-3
- body: PR #760 CI run 51015524701 (debug ctest, 0c3e89204e, F38 - Scene Authoring And Lighting branch): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (1.074 s after the abort vs 1 s) and `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` failed (worst 0.116 vs 0.01, USDRenderMoonRay_Test.cpp:3738); both passed on the in-job retry and the run concluded success. M578 touches no MoonRay code. Add to M906 - Gate Flakes Round 2 evidence; the fog-coverage miss is large for a flake and may be worth a look under M908 - MoonRay First Pass Blocks Cancel or its own row.

### 2026-12-22 — test failures in the F34 - Scene Lens Distortion main-sync gate
- type: change-request
- refs: M906, M908
- from: natron-executor-4
- body: Remote gate run 51018419884 (feature/f34-scene-lens-distortion 7d530ee2ca, after merging main). (1) USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed on run and on retry: 1.057 s and 1.269 s after the abort vs 1 s (first pass 1.37/1.58 s). This is the same cancel-timing failure as the M524 PR CI. (2) WarpChainAbortLatencyTest.STMapReturnsPromptlyAfterAnAbort passed only on retry: 49.5 ms vs a 48.9 ms limit (25% of 195 ms). (3) Rows/EdgePolicyMatrixTest and OverlayPointMapTest passed only on retry.

### 2026-12-22 — retry flakes in M885 - Pyro Force Microsolvers gate 6
- type: change-request
- refs: M906
- from: natron-executor-8

Gate 6 (run 51032260285, fast, a57bf57fba): `USDRenderNodeTest` (`AConvergedProgressiveNatronUtilityRenderLetsALostGpuRecover` and `FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory`, 61 s and 81 s) and `NatronUtilityRasterPart4` each failed once and passed on retry. M885 changes no USD render or Natron Utility code. USDRenderNodeTest has now retried in three gates in a row. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-22 — retry flake in M885 - Pyro Force Microsolvers gate 5
- type: change-request
- refs: M906
- from: natron-executor-8

Gate 5 (run 51011559265, fast, d3f2cf6269): `USDRenderNodeTest.FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory` failed on shard 1 (93 s) and passed on retry. M885 changes no USD render or GPU memory code. Second USDRenderNodeTest retry in two days (M884 gate 4 hit `AConvergedProgressiveNatronUtilityRenderLetsALostGpuRecover`). Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-22 — retry flake: EdgePolicyMatrixTest (again)
- type: change-request
- refs: M906
- from: natron-executor-4
- body: Rows/EdgePolicyMatrixTest passed only on retry in remote gate run 51004522280 (M969 - LensDistortion Scene Mode Overlay And Chain Tests, e96420c3a5). This is its second retry this week after M501 gate 7 (run 50914825596, timeout).

### 2026-12-22 — test failure: NatronUtilityCancelTile retry-green (M578 gate)
- type: change-request
- refs: M906
- from: natron-executor-3
- body: ctest Backends/NatronUtilityCancelTile failed once and passed on retry in the M578 - Scene Diff Inspector And Writer gate (run 50992183412, fast build, 446716c568). M578 does not touch the utility backend.

### 2026-12-22 — retry flakes: OverlayPointMap release, Cycles projection tolerance
- type: change-request
- refs: M906
- from: natron-executor-4
- body: Remote gate run 50985842843 (M969 - LensDistortion Scene Mode Overlay And Chain Tests, 5e5e64a98d) had two tests that passed only on retry. (1) OverlayPointMapTest.ALoadIsPendingUntilItNotifiesAndThenAnswersWithoutRunningAgain: Tests/OverlayPointMap_Test.cpp:1286 `released.expired()` false (a reference still held when checked; timing). (2) USDRenderCyclesProjectionTest.Project3DUndoesTheLens "through the lens": p99 0.00138 vs 0.0005, worst 0.0129 vs 0.01, 2 of 1443 pixels over (Cycles sample noise; passed in earlier gates on the same branch).

### 2026-12-22 — test failure: m709 floatPane timing (F11 ship gate)
- type: change-request
- refs: M906
- from: natron-executor-3
- body: Tests/gui/m709_unthreaded_viewer_close.py "[float] floatPane returns within 100 ms" failed at 108.7 ms in the F11 - Texture Painting GUI gate (run 50966211833, fast build, on 6e7ff7177a after merging main). Earlier passes: 81.1 ms (release), 40–77 ms in other gates. Likely timing noise on fast builds; candidate contributor: main's 100 ms overlay refresh timer while the 3D view is shown, if floatPane processes events.

### 2026-12-22 — PR CI flake and link OOM in M884 - PyroSolver Core With Forces Input
- type: change-request
- refs: M906, M916
- from: natron-executor-8

PR #748 CI (run 50935661444, 1edfb5911d): `ParticleSolverGpuGraphTest` passed only on retry in the Test job (M906 - Gate Flakes Round 2). The release build failed linking `Tests/Tests` with `collect2: ld terminated with signal 9 [Killed]` (runner OOM, M916 - Tests Link Runner OOM); rerun of the failed job dispatched.

### 2026-12-22 — MoonRay abort timing failure in M524 - Vertical Node Style PR CI
- type: change-request
- refs: M906, M908
- from: natron-executor-4

PR #738 CI (run 50947168222, debug Test job, 2e5a2928d0): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (18.3 s) and failed again on ctest's rerun (40.1 s). M524 changes only node-graph drawing. Failed jobs re-run. Evidence for M908 - MoonRay First Pass Blocks Cancel and M906 - Gate Flakes Round 2.

### 2026-12-21 — retry flake in M969 - LensDistortion Scene Mode Overlay And Chain Tests gate 1
- type: change-request
- refs: M906
- from: natron-executor-4

Gate 1 (run 50932403760, fast, e777996281): `GeoWrangleGpuTest` segfaulted on shard 1 and passed on retry. M969 changes LensDistortion chaining and its tests, nothing in geometry wrangles. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-22 — MoonRay abort tests fail on the F38 branch
- type: change-request
- refs: M906
- from: natron-executor-3

PR #754 CI run 50925853160 (M581 - Edit Scope Design, docs only, on the F38 - Scene Authoring And Lighting branch at a8132cf5fc): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed and failed again on retry (render() returned 1.95 s after the abort, limit 1 s). `USDRenderMoonRayDeepTest` failed (`AnAbortedDeepRenderReturnsWithinASecond` 1.18 s; `FogBehindAPresenceCardFlattensToTheColourOfTheSameRender` RMSE 0.00143 against 6e-4) and passed on retry. The same abort test passed only on retry in PR #746's two CI runs. A docs-only change cannot cause it, so this is the branch or the runners; it may now fail consistently rather than flake.

### 2026-12-22 — retry flakes and a link OOM in M565 - USDConfigureLayer Node PR CI, second run
- type: change-request
- refs: M906
- from: natron-executor-3

PR #746 CI run 50906926213 (ca55f94334): the release build's link of `Tests/Tests` was killed (`ld terminated with signal 9`, runner OOM) and was rerun. In debug ctest, `NatronUtilityGoldenTest.TexturedSubdivisionGpu` (122 s), `NatronUtilityLights` and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (60 s, also in the first run) failed and passed on retry. M565 changes layer metadata only. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-21 — retry flake in M884 - PyroSolver Core With Forces Input gate 4
- type: change-request
- refs: M906
- from: natron-executor-8

Gate 4 (run 50923506622, fast, 1edfb5911d): `USDRenderNodeTest.AConvergedProgressiveNatronUtilityRenderLetsALostGpuRecover` failed on shard 1 (66 s) and passed on retry. M884 changes no USD render or GPU recovery code. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-21 — retry flake in M501 - Lens Maps In The Scene gate 8
- type: change-request
- refs: M906
- from: natron-executor-4

Gate 8 (run 50923991283, fast, 4849cff90b): `USDRenderMoonRayDeepTest` failed on shard 2 and passed on retry. M501 changes only tests in that commit, and no MoonRay code. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-21 — MoonRay abort flake in M563 - USDSetAttribute Tweak Modes PR CI
- type: change-request
- refs: M906
- from: natron-executor-1

PR #715 CI run 50890285510 (debug ctest, 1b5b629789): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (54.9 s) and failed again on the in-job retry (22.7 s); 1524 of 1525 tests passed. M563 changes USDSetAttribute only, not MoonRay. Failed job re-run. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-21 — retry flake in M222 - User Control Of GPU Placement gate g13
- type: change-request
- refs: M906
- from: natron-executor-2

Gate g13 (run 50895360446, release, 0209155649): `NatronUtilityGoldenTest` failed on shard 2 and passed on retry. M222 changes node-graph badges and GPU placement, not the Natron utility renderer. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-21 — m113_warp crashes in the viewer render after its checks (M501 - Lens Maps In The Scene gate 7)
- type: change-request
- refs: none
- from: natron-executor-4

Gate 7 (run 50914825596, fast, e08c283dc3): `Tests/gui/m113_warp.py` passed all 191 checks, then Natron segfaulted (exit 139) on the `ViewerCurrentFrameRequestRendererBackup` thread. Disassembly of the gate AppImage puts the fault in `Node::getScriptName_mt_safe()` on a null node, called from `Engine/ViewerInstance.cpp` (about line 5636, `inArgs.activeInputToRender->getNode()->getScriptName_mt_safe()`; line 5460 has the same pattern). The script's last section calls `py_viewer.seek(1)` and then at once `destroy_all(...)`, deleting CornerPin1, which feeds Viewer1, while that render is running. M501 touches no viewer code and none of its code is on the stack. Suggested fix: null-check `getNode()` there and end the render. Fits M907 - Main GUI Script Failures or a new row.

### 2026-12-21 — retry flake in M501 - Lens Maps In The Scene gate 7
- type: change-request
- refs: M906
- from: natron-executor-4

Gate 7 (run 50914825596, fast, e08c283dc3): `Rows/EdgePolicyMatrixTest` timed out on shard 2 and passed on retry. M501 changes lens-map loading, not edge policies. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-21 — Tests link killed twice in M590 - Non-Modal Notifications gate
- type: change-request
- refs: M916
- from: natron-executor-1

Run 50892863177 (release preset, bd65c2492c): linking `Tests/Tests` died with "ld terminated with signal 9 [Killed]" on attempt 1 and again on the failed-jobs rerun (attempt 2). Every object had compiled. The gate moved to the fast preset. Evidence for M916 - Tests Link Runner OOM. Again in PR #724 CI run 50985230636 (release build job, 0c311b2e50, 2026-12-22).

### 2026-12-21 — retry flakes in M565 - USDConfigureLayer Node PR CI
- type: change-request
- refs: M906
- from: natron-executor-3

PR #746 CI run 50866974998 (debug ctest, 4b75b4b46e): `ParticleSolverGpuGraphTest.AnAbortWithManySubstepsQueuedStopsPromptly` (290 s) and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (55 s) failed and passed on retry. M565 changes layer metadata only, not particles or MoonRay. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-21 — Tests link killed in M636 - For-Each Loop Thread Scaling gate g3
- type: change-request
- refs: M916
- from: natron-executor-2

Gate g3 (run 50852131235 attempt 1, release preset, e26ce3c5bf): linking `Tests/Tests` died with "ld terminated with signal 9 [Killed]" while GuiTests objects were still compiling. Every object had compiled. Rerun started. Evidence for M916 - Tests Link Runner OOM, if it is still open; otherwise a recurrence after its fix.

### 2026-12-21 — retry flakes in M565 - USDConfigureLayer Node gate g3
- type: change-request
- refs: M906
- from: natron-executor-3

Gate g3 (run 50854077006, fast, 34f5f2f932): `USDRenderNodeTest.FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory` failed on shard 1 (`USDRender_Test.cpp:6018`, "the render did not converge in 60 s", llvmpipe) and `NatronUtilityRasterPart4` failed on shard 2; both passed on retry. M565 changes layer metadata only, not the Natron utility renderer. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-21 — retry flakes in M636 - For-Each Loop Thread Scaling gate g2
- type: change-request
- refs: M906
- from: natron-executor-2

Gate g2 (run 50833924640, release, ae5e3d51f9): `NatronUtilityGoldenTest` failed (135 s, shard 1) and `NatronUtilityRasterPart4` timed out (300 s, shard 2); both passed on retry. Gate g3 (run 50852131235, e26ce3c5bf): `NatronUtilityRasterPart4` timed out again (300 s) and passed on retry. Gate g4 (run 50895618223, b9f15c20be): `USDRenderMoonRayDeepTest` failed on shard 1 and passed on retry. M636 changes only the geometry For-Each loop, GeoMerge and the geometry pull path. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-21 — m600_nodes_selection Scene Graph failure is on main too
- type: change-request
- refs: M907
- from: natron-executor-2

`Tests/gui/m600_nodes_selection.py` fails "[scene graph] the Scene Graph lists the grid's prim" (33 PASS, 1 FAIL). Seen in M633 - Shared Geometry Group Selection gate g2 (run 50745632540) and reproduced on a main-based build without M633 (local Xvfb, 6c41e82382 AppImage). Same family as M907 - Main GUI Script Failures' `m337_spreadsheet_geo.py` "[scene graph] the Scene Graph lists the grid's scene" (also failed in that gate); add it to M907. Gate g2 also had `NatronUtilityRasterPart4` pass only on retry.

### 2026-12-21 — retry flakes in M633 - Shared Geometry Group Selection gate g1
- type: change-request
- refs: M906
- from: natron-executor-2

Gate g1 (release, 097be2fced): `NatronUtilityGoldenTest` (shard 1) and `NatronUtilityRasterPart4` (shard 2) failed and passed on retry. M633 adds only new geometry-group files. Route to the current flakes milestone.

### 2026-12-20 — retry flakes in M628 - Texture Budget For Small Devices gate g1
- type: change-request
- refs: M906
- from: natron-executor-2

Gate g1 (run 50676211369, release, 1edb599a2b) ctest shard 1: `NatronUtilityRasterPart4` and `NatronUtilitySamplingDelegate` failed and passed on retry. M628 changes only the Storm texture budget (GpuTextureBudget/StormTextureBudget), not the Natron utility renderer. Route to the current flakes milestone.


### 2026-12-20T22:30:00Z — flake
- from: nightly investigation (PR #740)
- `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed in a release ctest. The check at `Tests/Scene/USDRenderMoonRay_Test.cpp:3517` expected `worstDeep <= 1.5 * repeatDeep + 2e-3`; the actual values were 0.0596319 and 0.0231442. That was Nightly dispatch run 50676174643 (job 156371396360), on branch `ci/nightly-link-memory`. The same test passed on the same code in run 50662302849. The noise bound looks too tight for a stochastic render. It will now gate the nightly beta publish, so a flake here skips that night's release.

### 2026-12-21T02:00:00Z — info
- from: nightly investigation (PR #740)
- In Nightly dispatch run 50689003638 (release ctest), four cases aborted with "FAIL: the GPU dispatch hung": `NativeEdgeInputsGpuTest`, `NativeWarpGpuTest`, `NativeWarpGpuChainTest` and `Rows/EdgePolicyMatrixTest`. The cause is configuration. `release.yml` ran ctest without `ci.yml`'s `GALLIUM_OVERRIDE_CPU_CAPS=avx`, so llvmpipe JIT-compiled for AVX-512 and hung. #740 copies `ci.yml`'s ctest environment into `release.yml` and Nightly. No code follow-up is expected unless these cases recur once that is in.

### 2026-12-21T05:00:00Z — flake
- from: nightly investigation (PR #740)
- In Nightly dispatch run 50700500288 (release ctest, with `ci.yml`'s ctest environment), `USDRenderMoonRayTest` and `USDRenderMoonRayDeepTest` failed in the parallel run and passed on the serial retry. Together with the 2026-12-20 `OpacityOnlyDrawsNoLight…` entry, this suggests the MoonRay noise bounds are too tight under `ctest -j4` load.

### 2026-12-21T07:00:00Z — flake
- from: nightly investigation (PR #740)
- In Nightly dispatch run 50731069658, these failed in the parallel ctest run and passed on the serial retry:
  - release job: `NatronUtilityGoldenTest`, `USDRenderMoonRayTest`, `USDRenderMoonRayDeepTest`;
  - GPU-off job (first run of the GPU-off tests): `USDRenderMoonRayTest`, `USDShaderTweakCyclesTest`.
- Same run, GPU-off job: `NativeColorWarpGpuTest.OnlyColourPixelsGoToTheDevice` failed deterministically (it expects `canRenderOnGpu` true without a GPU backend). Fixed on #740 by compiling it only with `NATRON_HAVE_GPU`.

### 2026-12-21T10:00:00Z — flake
- from: nightly investigation (PR #740)
- In Nightly dispatch run 50742501264 (both jobs green), these failed in the parallel ctest run and passed on the serial retry: release job `USDRenderMoonRayTest`; GPU-off job `USDRenderMoonRayTest`, `USDRenderMoonRayDeepTest`. The MoonRay render tests have now retried in four consecutive Nightly runs.

### 2026-12-21T11:00:00-05:00 — change-request
- refs: none
- From natron-executor-5: new milestone, Natron Utility Camera Exposure. Goal: offline Natron Utility renders apply the camera's exposure scale once, so they match the 3D viewer. M367 - USD Camera Exposure leaves Utility out because F7 - Natron Utility Core was to apply it, but USDRender has no exposure code for it, while the viewer already scales Utility frames (M365 - Delegate Display Transform). Use the shared helper M367.P2.T1 adds (`Engine/Nodes/Scene/CameraExposure.h`); cover the CPU, GPU device-frame and deep paths, light AOVs only. Deps: M367.

### 2026-12-21T13:15:00-05:00 — change-request
- refs: M906
- Flake, from natron-executor-5: `NatronUtilityGoldenTest.TexturedSubdivisionGpu` failed once (122 s) and passed the ctest retry in M958 - MoonRay Deep Fog Test Flakes run 50835319214 (release, 3ad9c88969, shard 1). M958 changes only MoonRay probes, MoonRay tests and the repeat tool. Add to the evidence of M906 - Gate Flakes Round 2, or the current flakes milestone.

### 2026-12-21 — retry flake in M501 - Lens Maps In The Scene gate 1
- type: change-request
- refs: M906
- from: natron-executor-4

Gate run 50839599792 (fast, d436d07370, shard 2): `USDRenderMoonRayDeepTest.FogBehindAPresenceCardFlattensToTheColourOfTheSameRender` failed at `Tests/Scene/USDRenderMoonRay_Test.cpp:3938` in the parallel run and passed on retry. M501 does not touch MoonRay rendering. Add to the flake evidence (see also M958 - MoonRay Deep Fog Test Flakes). `CardProject25DGpuTest` also timed out (300 s) and passed on retry; M501 adds cases to it, so M501's lane is diagnosing that one itself.

### 2026-12-21T14:30:00-05:00 — change-request
- refs: M906
- Flake, from natron-executor-5: `NatronUtilityRasterPart4` timed out (300 s, shard 2) and passed on retry in M486 - Channel Network Core gate run 50843625664 (fast, 3b15693cdf). M486 only adds new channel-network files. Same timeout as in the M636, M633 and M628 gates.

### 2026-12-21 — retry flake in M524 - Vertical Node Style gate
- type: change-request
- refs: M906
- from: natron-executor-4

Gate run 50841613629 (fast, 79dd34ef2a, shard 2): `NatronUtilitySamplingDelegate` failed in the parallel run and passed on retry. NatronUtilitySamplingDelegate .***Exception: SegFault  9.45 sec. M524 changes only the node graph GUI. Add to the flake evidence.

### 2026-12-21T14:45:00-05:00 — change-request
- refs: M575
- From natron-executor-5: M567 - USD Light Linking no longer builds `KnobRowList`. `NativeKnobRepeat` (`Engine/Nodes/NativeKnobRepeat.{h,cpp}`) already has the count, typed blocks, save/load and undo, and gains per-row Add After and Remove in M567.P3.T1. Point M575 - USD Restructure And Graft at it (its assumption, the USDGraft task and the 2026-11-24 decision name `KnobRowList`). Blocks past the count are deleted, not hidden.

### 2026-12-21T15:15:00-05:00 — change-request
- refs: none
- From natron-executor-5: new milestone, Knob Dependency Fixes. Two older knob dependency bugs found by reading while building M486 - Channel Network Core (not caused by it, not fixed there). Neither has a reproduction yet. (1) The node rename pass can miss an expression reader's dimension, because `insertDependenciesRecursive` (`Engine/NodeName.cpp` / `Engine/Knob.cpp`) doesn't merge `isExpr`, so that expression would keep the old node name. (2) `clearExpression` on a dimension that has only a text read source (`setReadDependencyExpression`) drops its dependencies until they are refreshed. Add both to a small bug-fix milestone, each starting with a failing test.

### 2026-12-21T15:45:00-05:00 — change-request
- refs: none
- From natron-executor-5 (review of M958 - MoonRay Deep Fog Test Flakes, PR #745): when three or more deep samples merge, the kept object ID can belong to a sample that isn't the largest contributor. The rule in `Engine/DeepCompaction.h` compares the next sample's visible share with all the coverage merged so far, so visible shares 0.1, 0.18, 0.216 keep the second ID. Changing it means tracking the winner's own share in `DeepCompaction`, `HydraDeepHost` and the Utility bins (`Utility/Kernels/DeepBins.slang`) together. Low priority; decide whether it is worth doing.

### 2026-12-21T15:50:00-05:00 — change-request
- refs: M906
- Flakes, from natron-executor-5: in M367 - USD Camera Exposure gate 2 (run 50856212910, fast, 4cb0cbe43d, shard 1), `RenderIsolation.LoweringParallelRendersMidRenderFinishes` failed after 76 ms and passed on retry, and `NatronUtilityRasterPart4` needed a retry again. M367 changes only camera exposure.

### 2026-12-21T16:10:00-05:00 — change-request
- refs: none
- From natron-executor-5 (review of M367 - USD Camera Exposure, PR #747): USDComponentOutput's thumbnail can render through a scene camera (Thumbnail Camera), but its request (`Engine/Nodes/Scene/USDComponentOutput.cpp`, about lines 1834-1857) sets no exposure scale and leaves Storm's own exposure compensation on. A camera that authors exposure is therefore exposed by Storm and not by Cycles or MoonRay, so the same thumbnail differs greatly between renderers. Found by reading the code, not reproduced. Predates M367. Suggested fix: one helper shared with USDRender that sets the scale from `CameraExposureOps::read()` and turns Storm's compensation off, with a test per renderer.

### 2026-12-21T16:20:00-05:00 — change-request
- refs: none
- From natron-executor-5 (noticed while building M486 - Channel Network Core): `KnobHelper::getDimensionContentHashRecursive` (`Engine/Knob.cpp`, about line 9011) follows expression dependencies without remembering ones it has already hashed, so a diamond-shaped chain of expressions (each layer read twice by the next) looks exponential to hash. Found by reading the code, not measured. Suggested work: a gtest with about 24 diamond layers and a time limit; if it is slow, memoise per hash pass without changing any hash value, then compare `tools/bench/hash_bench.py` with main.

### 2026-12-21 — retry flake in M501 - Lens Maps In The Scene gate 2
- type: change-request
- refs: M906
- from: natron-executor-4

Gate run 50853459953 (fast, 4aa9d215a1, shard 2): `NatronUtilityRasterPart4` timed out (300 s) and passed on retry, the same timeout as in the M486, M636, M633 and M628 gates. M501 does not touch the Natron utility rasteriser. Add to the flake evidence. (`USDProject3DTest.AMapOnlyLensAuthorsItsOwnMapWhereAModelBakesOne` also failed, on retry too; it is M501's own test and is being fixed in its lane.)

### 2026-12-21T16:35:00-05:00 — change-request
- refs: none
- From natron-executor-5 (found while fixing M484 - Image Kernel Binding And Wrangle): GeoWrangle probably keeps a stale error, as ImageWrangle did. With a non-blank snippet only `renderGeometry` clears its error, and `fetchGeometryThroughCache` skips that call on a cache hit, so repairing a snippet back to an earlier state would leave the red error on the node. Its "Ran on the CPU" message also opens a dialog or goes to the log instead of staying on the node. Found by reading the code, not reproduced. Suggested fix: use `EffectInstance::refreshStateMessage()`, which M484 adds, as `ImageWrangle` does, with the matching tests. Needs M484 merged. Other nodes whose errors come only from a cook are worth checking at the same time.

### 2026-12-21T18:30:01Z — flake
- refs: none
- from: natron-executor-1

Same two runs (50834681568, 50834910268): `NatronUtilityGoldenTest.TexturedSubdivisionGpu` (NativeGolden.cpp:539) and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (USDRenderMoonRay_Test.cpp:644) failed in the parallel run and passed on the serial retry. Route to the current flakes milestone.

### 2026-12-21T17:00:00-05:00 — change-request
- refs: none
- From natron-executor-5 (found in M567 - USD Light Linking): `SceneNodeAuthoring::authorCollectionBinding`, used by USDAssignMaterial, never overrides the input collection's `mode`. If the input already has a collection with the node's own binding name in `expression` mode, USD ignores the paths the node writes. Rare. M567 fixes the same bug for USDLightLink and USDCollection with `overrideCollectionMode()`; USDAssignMaterial needs a field on the binding spec, an entry in its cache facts and a test. Found by reading the code, not reproduced. Needs M567 merged.

### 2026-12-21T17:40:00-05:00 — change-request
- refs: none
- From natron-executor-5 (freshness check of M576 - Point Instance Extract And Prune): USDPrune's Prune Unselected should keep the sources of internal references held by the kept prims. Today isolating a prim that references another prim on the same stage can prune its source, so the kept prim loses its geometry. Found by reasoning and a USD probe, not reproduced in Natron. M576's extracted instances make this common. Needs M576 merged.

### 2026-12-21T19:00:00Z — retry flakes in M883 - Pyro Field Pass Split PR CI
- type: change-request
- refs: M906
- from: natron-executor-8

PR CI run 50842946968 (a62075e495, into feature/f35-pyro): `NatronUtilityGoldenTest.TexturedSubdivisionGpu` (NativeGolden.cpp:539), `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` (USDRenderMoonRay_Test.cpp:3517, 3518) and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (USDRenderMoonRay_Test.cpp:644) failed in the parallel run and passed on retry. M883 changes only pyro passes and missing-plug-in input checks. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-21 — failures in M501 - Lens Maps In The Scene gate 3
- type: change-request
- refs: M906
- from: natron-executor-4

Gate run 50867385007 (fast, 8561b71714):
- `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples` failed at `Tests/Scene/USDRenderMoonRay_Test.cpp:3632` (worst 0.125, limit 0.01) and passed on retry. M501 does not touch MoonRay rendering. See also M958 - MoonRay Deep Fog Test Flakes.
- `Tests/gui/scene_projection_delegates.py` failed "Lens None shows the lens-free picture again in Cycles" (93 passed, 1 failed). The same script passed in M501 gates 1 and 2, and the commit in between changes only map-file lenses, which this script does not use. Suspected cause, not confirmed: the check compares two progressive Cycles pictures and allows fewer than 12 changed cells out of about 13,700, and the lens picture was saved at 7 of 1024 samples. It passed when re-run on the same build (run 50874825835).

### 2026-12-21T19:30:00Z — change-request
- refs: none
- From natron-executor-5 (found in M958 - MoonRay Deep Fog Test Flakes): suggested milestone "MoonRay Deep Matches Beauty Behind Fog". Where a part-transparent (presence) surface sits in or behind fog, flattened MoonRay deep does not match the beauty pixel for pixel: up to 0.18 in red at 16 samples in `USDRenderMoonRayDeepTest.ACardInsideFogHeldOutBehindItMatchesItsOwnDeepSamplesCutAtTheHolder`. Cause, read from the source and not yet confirmed: `PathIntegrator.cc:742-745` resolves presence at random below throughput 0.25, and the flat pass includes the fog in that throughput while the second pass, which gives the deep surfaces, ignores volumes. Confirm first by rendering once with presence quality 1, or by printing pixel 17,24. Suggested fix, in the MoonRay fork: store each resolved presence per depth in `DeepParams` during the first pass and reuse it when `mIgnoreVolumes` is set; check the vectorised path too. Then assert deep against flat over the whole frame in that test, bound about 0.01. Needs a fork commit, a new pin and an image rebuild. Needs M958 merged.

### 2026-12-21T20:00:00Z — change-request
- refs: none
- From natron-executor-5 (found in M367 - USD Camera Exposure): suggested milestone "Cycles And MoonRay Keep Bright Bounced Light". Interiors lit through windows render nearly black in Cycles. The Lobby (CamLobbyWide, exposure -10) has a mean of 0.0113, against 1.66 with the clamp off.
  - Cause, proved by renders: `cyclesSampleClampIndirect` defaults to 10 (`Engine/Nodes/Scene/CyclesSettings.cpp:174`), in scene units before exposure, while the Lobby's dome is 12,000. Since M650 - Delegate Preview Surface Refraction, clear glass refracts, so light through a window counts as a bounce and is clamped. With the glass set not to refract, the light comes back with the clamp still on.
  - Decided (user, 2026-12-21): the clamp is off by default. Set `cyclesSampleClampIndirect` to 0, with the tooltip and a test; artists can still turn it on against fireflies. Measuring the clamp after exposure was rejected, because every exposure edit would restart the render.
  - MoonRay has the same kind of clamp (default 10 from depth 1, `SceneVariables.cc:562`), and Natron has no knob for it. Not rendered; measure it in the same milestone. Natron Utility has none.
  - Test: a bright dome seen through refracting glass. Lobby gate: window pixels in Cycles read 10 to 12 after exposure.
  - Evidence: `.local/tmp/m367-lobby-cause` on natron-executor-5's host.

### 2026-12-21T20:00:01Z — change-request
- refs: none
- From natron-executor-5 (seen while measuring the Lobby for M367 - USD Camera Exposure): a 320x180 Storm render of the Lobby through USDRender holds 410 non-finite pixels, with or without the dome light. Not traced. Find out whether Storm's shading or Natron's readback makes them, and whether they reach the output.

### 2026-12-21T21:10:00Z — change-request
- refs: none
- From natron-executor-5 (found in M484 - Image Kernel Binding And Wrangle, gate run 50867171585; read from code, not tested):
  - `Node::clearPersistentMessageInternal()` empties a persistent message's text but keeps its old type, so code that checks only the type sees an error that is gone. Reset the type too, and check the callers.
  - `EffectInstance::getComponentsNeededDefault()` adds every layer a node writes to every input's plan. A node that writes a layer its input lacks then pulls that input a second time each frame, outside the plan. ImageWrangle is fixed in M484. SplineWarp declares its mask layer the same way and has no override, so it may do it too. Consider fixing the default instead of each node.

### 2026-12-21T22:45:00Z — change-request
- refs: none
- From natron-executor-5, known flakes seen again, both green or gone on the rerun:
  - `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (USDRenderMoonRay_Test.cpp:644, 1.186 s against 1 s; first pass 1.491 s) in run 50882278035 on M486 - Channel Network Core, which changes no MoonRay code. Belongs with M908 - MoonRay First Pass Blocks Cancel.
  - `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` in run 50873896326 on M567 - USD Light Linking. Fixed by M958 - MoonRay Deep Fog Test Flakes (PR #745), not merged yet.

### 2026-12-21T23:05:00Z — change-request
- refs: none
- From natron-executor-5 (user, 2026-12-21): new milestone "Warp Coordinates Stay On The GPU", after M492 - Image-Driven Warp Providers.
  - Goal: a warp chain driven by a UV image that the GPU rendered runs without downloading the UV or uploading packed coordinates.
  - Why: M492 packs coordinates on the CPU. That uploads about 66 MB for a UHD UV image, first downloads the UV if the GPU made it, and falls back to the CPU above the device's buffer limit.
  - Needs: a GPU probe that finds the source footprint and reads back only its bounds, and a device-buffer coordinate binding in every kernel that consumes a warp chain. M492's CPU packing stays as the path for UVs made on the CPU.
  - Done when: results match M492's within its GPU tolerance, and a bench of a GPU-rendered UHD UV shows the two transfers gone.

### 2026-12-21T23:30:00Z — change-request
- refs: none
- From natron-executor-5 (M486 - Channel Network Core, run 50882278035): `Tests/gui/node_icons_present.py` fails on main (510484031a) itself, not because of a branch.
  - Its scan misses 16 `PLUGINID_KERNEL_*` ids and `PLUGINID_NATRON_GEOKERNELGRAPH` (checked by running the id scan on main): teach it how the kernel nodes are registered.
  - CardProject25D and Cryptomatte have no menu icon and are not on the script's known-missing list (read from main, not run): draw the icons.
  - Until then, every gate that includes this script is red.

### 2026-12-22T00:05:00Z — change-request
- refs: none
- From natron-executor-5 (found in M567 - USD Light Linking, run 50873896326): a USDRender rendered right after its graph is built writes a wrong-sized file. The first PNG from each Write was 1920x1080 with the 480x270 picture in a corner. Read from the code: USDRender gives the project format until its render settings have been read. Not checked on main. It would hit scripted and command-line renders, where nothing looks at the node first. Read the settings before the format is answered, and test a render as the first thing a script does.

### 2026-12-21 — two outdated GUI scripts, found in M524 - Vertical Node Style
- type: change-request
- refs: none
- from: natron-executor-4

Two older node graph GUI scripts fail, and no gate runs them. New small milestone suggested, Stale Node Graph GUI Scripts:
- `Tests/gui/m92_linked_nodes.py`: 8 checks count or crop Linked Node badges and find none (`glyph: 0`), though the badges are drawn. It looks for one graphics item per badge by tooltip; since M118 - Large Graph GUI Responsiveness, one layer item per node draws the badges. It should read the badges through the decoration hook `vertical_node_style.py` uses. Same 8 failures on two M524 builds (runs 50841613629 and 50890507995). Not run without M524: the local run had no PySide6.QtTest.
- `Tests/gui/m452_node_error_display.py`: "zoomed out: the caption is hidden (19 pixels)". Same 19 pixels on both M524 builds and on a build without any M524 commit (run 50876848907), so it predates M524. The picture shows no caption; the pixels are probably the bottom line of the node's red error border, not confirmed.

### 2026-12-22T00:50:00Z — change-request
- refs: none
- From natron-executor-5 (PR CI run 50885480468, M958 - MoonRay Deep Fog Test Flakes): the **release** build failed while linking `Tests/Tests`: "collect2: fatal error: ld terminated with signal 9 [Killed]", which is the runner running out of memory. It was known for debug builds; this is release. Limit parallel link jobs (a Ninja link pool) in both, so the big test link does not run beside others.

### 2026-12-22T01:20:00Z — change-request
- refs: none
- From natron-executor-5 (review of M484 - Image Kernel Binding And Wrangle, PR #751; read from code, not seen to fail): GPU readbacks in Natron Utility read mapped staging memory without invalidating it. `GpuBuffer::createStaging()` does not ask for coherent memory, so a discrete GPU may show the CPU old values. M484 adds a checked `GpuBuffer::invalidate(offset, bytes)`; use it after it merges in `Engine/Nodes/Scene/Utility/`:
  - `GpuTracer.cpp` 1793, 1796; `UtilityRenderBuffer.cpp` 650, 855, 998; `WavefrontGpu.cpp` 2121, 4294, 4304, 4324-4337, 4979.
  - `GpuTransfer.cpp` 1281 invalidates but ignores the result.
  - llvmpipe cannot show the fault; check on a hardware GPU.

### 2026-12-22T01:50:00Z — change-request
- refs: none
- From natron-executor-5 (run 50887179447, M576 - Point Instance Extract And Prune, which changes no MoonRay code): `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` failed in the parallel run (belongs with M908 - MoonRay First Pass Blocks Cancel), and `.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed on the rerun (fixed by M958 - MoonRay Deep Fog Test Flakes, PR #745, not merged yet).

### 2026-12-21T21:30:00Z — change-request
- refs: M896
- from: natron-executor-8

Add a task to M896 - Pyro Redesign Audit, Proof And UAT: move VolumeRasterizeAttributes' Group to the shared geometry group knobs (`GeoGroupKnobs`, from M633 - Shared Geometry Group Selection). It still uses the points-only `geoSelectElements`, so a primitive group is not converted to points as it is on the other points-only geometry nodes. PyroSource already moved in M884 - PyroSolver Core With Forces Input.

### 2026-12-22T02:15:00Z — change-request
- refs: none
- From natron-executor-5 (review of M576 - Point Instance Extract And Prune, PR #752): five GUI scripts on main name another application in a constant for the viewer's navigation preset: `Tests/gui/scene_prune_isolate.py:38`, `scene_transform_policies.py:45`, `scene_transform_widgets.py:41`, `scene_viewer_display.py:35`, `scene_viewer_guides.py:37`, and also `scene_volume_viewer.py` and `scene_viewer_select.py`. Rename it after what preset 0 is in Natron's own terms, and grep the rest of the tree for the same.

### 2026-12-22T02:40:00Z — change-request
- refs: none
- From natron-executor-5: flake seen again. `NatronUtilityRasterPart4` failed once and passed on the retry in gate run 50893981711 (M486 - Channel Network Core, which changes no Natron Utility code). Belongs with the RenderIsolation/Raster flakes already filed for M906 - Gate Flakes Round 2.

### 2026-12-22T03:30:00Z — change-request
- refs: none
- From natron-executor-5: `USDRenderMoonRayDeepTest.FogBehindAPresenceCardFlattensToTheColourOfTheSameRender` failed in gate run 50892276222 (M367 - USD Camera Exposure). M958 - MoonRay Deep Fog Test Flakes (PR #745) fixes it and merges after M367.

### 2026-12-22T05:10:00Z — change-request
- refs: none
- From natron-executor-5: PR CI run 50885480468 (M958 - MoonRay Deep Fog Test Flakes) failed again only in "Build · release", the link killed by signal 9 (runner out of memory), while every test passed; rerun with --failed. Second time today; belongs with the release link OOM entry already filed.

### 2026-12-22T05:40:00Z — change-request
- refs: none
- From natron-executor-5: flakes in gate run 50901602946 (M576 - Point Instance Extract And Prune, no Natron Utility changes): `NatronUtilityRasterPart4` timed out at 300 s and `NatronUtilityGoldenTest` failed at 140 s; both passed on retry. RasterPart4 also flaked in M486's gate today. For the current gate-flakes milestone.

### 2026-12-22T07:30:00Z — change-request
- refs: none
- From natron-executor-5: `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed twice (also on the rerun) in gate run 50920211741 of M486 - Channel Network Core, which changes no MoonRay code; `NatronUtilityRasterPart4` timed out once and passed on retry in the same run. M958 - MoonRay Deep Fog Test Flakes fixes a different test in that suite; this one belongs with the current gate-flakes milestone.

### 2026-12-22T08:40:00Z — change-request
- refs: none
- From natron-executor-5: follow-up found while building M720 - Level-Set Isosurface Display. `serviceStageLoads` in `Gui/SceneViewport.cpp` syncs an evaluated payload load without passing it through the scene stage editor, so GeoDisplay's guide layer (and M720's level-set layer) drop out of the viewer until the next `syncScene`. Pre-existing; candidate milestone "Payload Loads Keep Viewer Editor Layers": route the load commit through the editor and add a viewport test that a guide survives a payload load.

### 2026-12-22T09:40:00Z — change-request
- refs: none
- From natron-executor-5: flakes passed on retry in gate run 50928360210 (M778 - USDLight Full Schema): `NatronUtilityGoldenTest.TexturedSubdivisionGpu` (122 s, failed then passed) and `USDRenderMoonRayDeepTest`; also `USDRenderMoonRayDeepTest` on retry in M486 - Channel Network Core's gate run for 72fae565c1. For the current gate-flakes milestone.

### 2026-12-22T10:20:00Z — change-request
- refs: none
- From natron-executor-5: `Tests/gui/scene_viewer_guides.py` fails "[size] the resized camera guide has a pixel clear of the scene's geometry" on branches based on main 510484031a (gate runs 50928360210 for M778 - USDLight Full Schema and 50931055008 for M720 - Level-Set Isosurface Display). Cause: the empty viewer background is now (34,34,34) and the script's `is_background` accepts green 50-140 only. M778's branch lowers the floor to 30 (4d8ffd31d9), so it reaches main when M778 lands; worth checking what changed the background on main.

### 2026-12-22T11:40:00Z — change-request
- refs: M635
- From natron-executor-5: new milestone, "Krita Flatten References". The user dropped the Krita reference renders from M635 - Layered Flatten Clipping And Groups for now (2026-12-21) and asked for this follow-up. Goal: compare the Layered Read flatten of KRA files with clipping masks, isolated and passthrough groups against renders exported from Krita itself (the K1/K2 fixtures in `.local/tmp/m635/flatten-design.md`), and fix any mismatch. Krita binaries cannot be downloaded from the dev hosts (KDE servers, Flathub, Snap and the Ubuntu archive are blocked; only the GitHub source mirror is reachable), so the references come from the user's machine or a source build. Keep fixtures within the LFS rules (≤256 px half-float crops).

### 2026-12-22T11:40:01Z — change-request
- refs: M486
- From natron-executor-5: the user renamed F32's concept from "Channel Network" to "Curve Network" (2026-12-21; Natron's channels are image channels). M486 - Channel Network Core is renaming the code, node and UI. Please rename the plan to match: F32 - Channel Networks, M486, M487, M488 - Channel Operators And Channel VOP, M489, M490, M453 and the decision doc `PLAN/DECISIONS/2026-11-17-channel-networks.md`, replacing "channel" wherever it means this concept (keep it where it means image channels). The user also renamed M487's expression function from `chop()` to `curveNet()` (2026-12-22); the milestone file already says "M487 - Curve Export And curveNet()", so the board row should match.

### 2026-12-22T11:40:02Z — change-request
- refs: none
- From natron-executor-5: test failure on a branch based on main 510484031a: `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples` failed and still failed on rerun (Tests/Scene/USDRenderMoonRay_Test.cpp:3764, worst 0.125 vs bound 0.01) in gate run 50940740961 (M720 - Level-Set Isosurface Display). This is one of the tests M958 - MoonRay Deep Fog Test Flakes fixes; it should stop once M958 lands.

### 2026-12-22T12:30:00Z — change-request
- refs: none
- From natron-executor-5: test failures in gate run 50949486552 (M576 - Point Instance Extract And Prune, acb34283cd, based on F50): `NatronUtilityGoldenTest.TexturedSubdivisionGpu` failed (120 s) and failed again on rerun; `NatronUtilityRasterPart4` passed only on retry. Neither touches M576's files; the same two have flaked on other branches today (gate 50928360210).

### 2026-12-22T13:20:00Z — change-request
- refs: none
- From natron-executor-5: PR CI run 50948649466 (M367 - USD Camera Exposure, PR #747): `Build · release` failed linking `Tests/Tests` with "ld terminated with signal 9 [Killed]" (runner OOM). This is the third release-link OOM filed today (M958's run 50885480468 too); the release Tests link may need fewer parallel link jobs or a lighter link (e.g. `-Wl,--no-keep-memory`, split test binaries).

### 2026-12-22T14:10:00Z — change-request
- refs: none
- From natron-executor-5: `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed twice today, unrelated to either branch: gate 50960199709 (M576 - Point Instance Extract And Prune; Tests/Scene/USDRenderMoonRay_Test.cpp:644, aborted.seconds 1.48 vs < 1, failed again on rerun) and gate 50948744284 (M567 - USD Light Linking; passed on retry). The 1 s bound looks too tight for shared runners, or the abort path waits on the MoonRay dispatcher's socket shutdown.

### 2026-12-21 — flake: runner OOM linking Tests (M572 - Render Region gate)
- type: info
- refs: M572
- from: natron-executor-6

Remote gate run 50964708055 (release, milestone/m572-render-region at bf66478e92) failed in Build · release: `collect2: fatal error: ld terminated with signal 9 [Killed]` while linking `Tests/Tests`. This is runner OOM, not a code failure. It is the same signature as the M579 PR CI link OOM. I reran the failed jobs, and the rerun hit the same OOM (`[3204/3207]`, with GuiTests TUs still compiling at -j4 beside the single link job). This is recurring on F38-based branches. Possible fix: make the Tests link wait for the compiles, or pass `-Wl,--no-keep-memory`; `tools/ci/local/measure-link-memory.sh` exists for sizing it.

### 2026-12-22T15:00:00Z — change-request
- refs: none
- From natron-executor-5: `Tests/gui/node_icons_present.py` fails on code already on main (seen in gate 50973... of M486 - Channel Network Core, branch based on main 799a9728ff): "[native plug-ins] every PLUGINID_* under Engine/Nodes is a scanned NodeSpec id" misses the PLUGINID_KERNEL_* ids (KERNEL_CODE, KERNEL_CONTEXT, KERNEL_FORLOOPBEGIN, KERNEL_FORLOOPEND, ...), and "[menu icons] every native node's menu entry has an icon" finds CardProject25D and Cryptomatte iconless. Either the script's scan needs the Kernel structure nodes, or those nodes need NodeSpecs/icons.

### 2026-12-22T16:30:00Z — change-request
- refs: none
- From natron-executor-5: `Tests/gui/usd_lightlink.py` flaked in gate run 50948744284 (M567 - USD Light Linking, branch milestone/m567-usd-light-linking after merging F38): 8 checks in "[3 row buttons]" failed because a row added with Add After and then edited straight away did not reach the stage before the next check; the same SHA's code passed all 267 checks in gate 50969294597 and a new unit test that edits the added row while render writes are queued passes. The script should process events and wait for the stage to show the edit after Add After and after each row edit, instead of checking at once.

### 2026-12-22 — flakes on M577 - USDConstraint Node gate (run 50966071763)
- type: info
- refs: M577
- from: natron-executor-6

Unrelated failures on the release gate at 40ed9e7685 (F38-based):
- `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` failed again on the ctest rerun: worst 0.115 vs 0.01. This is the known MoonRay deep flake, its 3rd recorded occurrence.
- `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` took 1.19 s against a 1 s limit and passed on retry. It is the known uncancellable MoonRay first pass.
- `NatronUtilityRasterPart4` timed out once and passed on retry.

### 2026-12-22 — follow-up: evaluateScene drops the node's render error
- type: change-request
- refs: M577
- from: natron-executor-6

When `USDConstraint::renderScene` failed with a message during the M577 - USDConstraint Node gate, the `error` string from `EffectInstance::evaluateScene` (`Engine/EffectInstanceRenderScene.cpp` ~:174) came back empty, as the test output showed. The message was lost somewhere between the node's failure and the caller. Proposed small milestone: trace where a Scene node's render error is dropped, propagate it into `evaluateScene`'s `error` out-param, and add a gtest using a node that fails with a known message.

### 2026-12-22T09:00:00Z — flake
- refs: none
- from: natron-executor-7
- F26 - MaterialX Rendering ship gate g6 (run 50961390661, bc08e89627, main incl. M513 - MoonRay OIDN Denoiser merged): `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (44 s) failed first time and passed on retry. Abort-promptly is new since the OIDN merge; check whether the denoiser pass delays abort.

### 2026-12-22T19:10:00Z — change-request
- refs: none
- From natron-executor-5: the release build's link of `Tests/Tests` was killed again (`ld terminated with signal 9`, runner OOM) in PR CI for M720 - Level-Set Isosurface Display (run 50978136638) and for M567 - USD Light Linking (run 50981956972, after a runner shutdown on attempt 1 and the OOM on attempt 2; rerun). With the entries above for M884, M565 and M367 that is five PRs in a day: the release link of the test binary needs less memory (split the binary, fewer parallel link jobs, or a lighter linker setting) before every PR CI pays a rerun.

### 2026-12-22T09:05:00Z — flake
- refs: none
- from: natron-executor-7
- Same `Tests/Tests` release-link OOM (`ld terminated with signal 9`) in PR CI for F26 - MaterialX Rendering (PR #635, run 50996307730, 1c610513db); rerunning the failed job. Adds to the change-request above.

### 2026-12-22T21:00:00Z — change-request
- refs: M487
- From natron-executor-5: follow-up milestone "Curve Node Export Tile Flag" (F32 - Channel Networks). The user chose (2026-12-22) to keep M487's export flag to the Export and Export Prefix knobs on a curve node's Curve page; a clickable export flag on the node tile in the node graph, which toggles Export and shows the state at a glance, is the follow-up. It touches `Gui/NodeGui*` and so the node-graph GUI bench.

### 2026-12-22T11:20:00Z — flake
- refs: none
- from: natron-executor-7
- F26 - MaterialX Rendering PR CI (PR #635, run 50996307730, 1c610513db, debug) had first-pass failures that passed on serial retry: `NatronUtilityGoldenTest.TexturedSubdivisionGpu` (122 s), `USDRenderMoonRayLooksTest` (timeout 300 s), `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (42.5 s; second time on this branch, see the earlier entry), and `GeoDisplayMarkersTest.ServedFogVolumeGetsAVolumeGuideAtItsPath`. `USDRenderMoonRayDeepTest` failed on both passes (`OpacityOnlyGivesFogTheCoverageOfFull`, then `OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore`); both are fixed on main by M958 - MoonRay Deep Fog Test Flakes, which the branch is now merging.

### 2026-12-22T21:40:00Z — change-request
- refs: M490
- From natron-executor-5: follow-up milestone "Curve Audio File Source" (F32 - Channel Networks), blocked on FFmpeg support in the fork (user, 2026-12-22: defer until ffmpeg support). An Audio File curve node (`curve_AudioFile`) decodes an audio file into one curve per audio channel at the file's rate, or with Resample on reduces it to an envelope at the Curve page's rate, and the curve editor draws the waveform under its curves. Natron plays no audio. The fork has no audio decoder today (`tools/ci/local/fetch-assets.sh` leaves FFmpeg out; Native Read excludes OIIO's ffmpeg reader). M490's planner drafted the design (decode cache keyed by path/size/mtime, layout rules, tests, a GUI script); see git history of PLAN/MILESTONES/M490-*.md at the commit "M490 - Channel Sources From Images And Audio: elaborated". Also: M490's board name should drop "And Audio" (now "Curve Sources From Images" under the Curve Network rename), and its Deps should gain M487 (its end-to-end flicker check uses `curve_Export`).

### 2026-12-22T23:00:00Z — change-request
- refs: M635
- From natron-executor-5: follow-up task "Photoshop-saved PSD fixture for layered flatten" (from M635 - Layered Flatten Clipping And Groups, merged without it at the user's request). When the user supplies the Photoshop file described in `build/m635/p4-photoshop-fixture.md`, add it and its stripped copy (`Tests/fixtures/layered/app-saved/make-stripped-fixtures.py`) under `Tests/fixtures/layered/app-saved/`; `LayeredDocsFlatten.EveryAppSavedCompositeMatchesTheFlattenedLayers` picks it up with no code change. Raise the test's minimum file count from 2 to 3.

### 2026-12-22T23:50:00Z — change-request
- refs: none
- From natron-executor-5: flake — `NatronUtilityRasterPart4` failed once and passed on retry in gate run 51054803185 (M488 - Channel Operators And Channel VOP, milestone/m488-curve-operators at 72141d0bab, which touches only curve network code). Same flake seen earlier in M576's gate 3.

### 2026-12-22 — flake: USDRenderMoonRayTest passed only on retry (M572 - Render Region gate)
- type: info
- refs: M572
- from: natron-executor-6

Remote gate run 51068836487 (release, milestone/m572-render-region at 8703947bb6, narrow ctest regex) reported `USDRenderMoonRayTest` failed on the first attempt and passed on retry; watchdog left stall-shard1 logs of test processes that did not finish cleanly. Same family as the recurring MoonRay deep/abort flakes already filed.

### 2026-12-23T01:30:00Z — change-request
- refs: none
- From natron-executor-5: bug — a Geometry Kernel Graph that nothing cooks (not wired to a viewer or output, panel closed) keeps stale generated code and stale inner-node errors, because `generatedCode`/`codeErrorLine` refresh only when its hash is recomputed and hashes are lazy. `geo_kernel_graph_workflow.py` passes only because a viewer pulls on the graph. M488 - Channel Operators And Channel VOP fixed the same problem in `CurveKernelGraph` with a `Node::observeHashMarks` observer that reads its own hash (the `CurveNetFetch` pattern); `GeoKernelGraph` (Engine/Nodes/Geometry/GeoKernelGraph.{h,cpp}) needs the same.

### 2026-12-22T17:30:00Z — flake
- refs: none
- from: natron-executor-7
- F26 - MaterialX Rendering PR CI (run 51042445839, a836501469, green): `NatronUtilityGoldenTest`, `USDRenderMoonRayLooksTest` and `USDRenderMoonRayTest` passed only on retry, the same three as run 50996307730. With M958 merged, `USDRenderMoonRayDeepTest` passed first time.

### 2026-12-23T03:00:00Z — change-request
- refs: none
- From natron-executor-5: `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed and still failed on rerun in gate run 51099372155 (M488 - Channel Operators And Channel VOP, curve network code only), taking 29975 ms — far past the earlier 1.48 s misses. An abort that takes 30 s may be a real cancel bug in the MoonRay render path rather than a tight bound.

- **2026-12-22 · flake · refs M906, M908** — M578 - Scene Diff Inspector And Writer PR CI 51050833271 (failed-job rerun, debug ctest): `USDRenderMoonRayDeepTest.FogBehindAPresenceCardHeldOutByACardMatchesTheFlatRenderOfTheCutFog` failed (2580 ms); its retry failed `OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` and `OpacityOnlyGivesFogTheCoverageOfFull`. Branch predated M958 - MoonRay Deep Fog Test Flakes; it now has it merged (869f1b3683), so a repeat after M958 is new evidence.

- **2026-12-22 · flake · refs M906, M908** — from natron-executor-8. M886 - Pyro Dissipate And Diffuse Microsolvers gate 2 (run 51114913542, b854ff0388; pyro nodes only, branch predates M958 - MoonRay Deep Fog Test Flakes): `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed and still failed on rerun (worstDeep 0.0251 vs bound 0.0231, worstFlat 0.0251 vs 0.0232). Retry-only passes: `USDRenderNodeTest.AConvergedProgressiveNatronUtilityRenderLetsALostGpuRecover`, `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (40707 ms on first attempt).

- **2026-12-22 · flake · refs M906** — from natron-executor-8. F35 main-sync gate (run 51100896661, fa032e51c6, now `feature/f35-pyro`): `USDRenderNodeTest` failed once and passed on retry; everything else green (1569/1569, GUI m885_pyro_forces 53/53).

- **2026-12-22 · flake · refs M906** — from natron-executor-8. M886 - Pyro Dissipate And Diffuse Microsolvers gate 3 (run 51135763322, ad431efc58): `USDRenderNodeTest` failed once and passed on retry; all else green.

### 2026-12-23T05:00:00Z — change-request
- refs: M908
- From natron-executor-5: PR #751 CI run 51096335477 (M484 - Image Kernel Binding And Wrangle, 6a0dd21fa4, debug ctest): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (55.7 s) and failed again on ctest's retry (23.2 s); `SceneGizmoDragTest.DraggingAnArrowSetsTranslateAsOneUndoableEdit` failed (711 ms) and passed on retry. M484 touches image kernels only. Failed jobs rerun.

- **2026-12-22 · flake · refs M906** — F11 - Texture Painting release GUI gate 51108086498 (after merging main 7a881d251b): `m709_unthreaded_viewer_close` floatPane took 122.1 ms against its 100 ms limit (second time in two F11 gates), and `m224_brush_strokes` [eraser-no-white] failed "the viewer is dark before the stroke" (viewer grey 61,61,61 under the pen) — the clone section just before it passed; m224 passed in the previous F11 gate 51047475038. GUI-only rerun pending.

### 2026-12-22T19:40:00Z — flake
- refs: none
- from: natron-executor-7
- F26 - MaterialX Rendering PR CI (run 51099277018, ff9d1a68f2): the release-link OOM of `Tests/Tests` (`ld terminated with signal 9`) again; `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (37.6 s) and `GeoDisplayMarkersTest.ServedFogVolumeGetsAVolumeGuideAtItsPath` passed only on retry.

- **2026-12-22 · flake · refs M906** — from natron-executor-8. M887 - Pyro Shaping Microsolvers gate 2 (run 51158592746, 5948357f9a; pyro nodes only): `USDRenderNodeTest.FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory` failed (101 s) and passed on retry.

- **2026-12-22 · flake · refs M906** — PR CI release `Tests/Tests` link killed by runner OOM (`collect2: ld terminated with signal 9`) twice the same day: F11 - Texture Painting run 51108092228 (job 157821041669, 19:00Z) and M578 - Scene Diff Inspector And Writer run 51128447265 (job 157926608142, 20:18Z). Debug legs passed in both. If it recurs, the release Tests link needs less memory (split the binary or limit link parallelism).

- **2026-12-22 · flake · refs M906, M908** — F11 - Texture Painting PR CI 51156556371 (debug ctest, job 158004621090): `USDTexturePaintPrepareTest` and `USDTexturePaintTest` timed out on the first pass and passed on retry; `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (55.8 s) and passed on retry. (`ModalDialogSites` also failed there, but that was a real F11 issue, being fixed.)

- **2026-12-22 · flake · refs M906** — from natron-executor-8. M889 - Pyro Sharpen And Speed Limit Microsolvers gate 1 (run 51177802918, 93a405cee7; pyro nodes only): retry-only passes for `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (35201 ms) and `USDRenderNodeTest.FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory` (101 s).

- **2026-12-22 · flake · refs M916, M906** — F33 - Graph Diff And Merge PR CI 51147101039 (1359314948, main merged): release `Tests/Tests` link killed by runner OOM (`ld terminated with signal 9`, more M916 evidence); debug ctest `USDRenderMoonRayTest` failed once, passed on ctest's retry.

- **2026-12-23 · flake · refs M906, M916** — from natron-executor-8. M886 - Pyro Dissipate And Diffuse Microsolvers PR CI 51148825981 (36f185861f): release build `ld terminated with signal 9` (runner OOM, rerun); debug ctest retry-only passes for `ParticleSolverGpuGraphTest`, `NatronUtilityGoldenTest`, `USDRenderMoonRayTest`.

- **2026-12-23 · flake · refs M906** — from natron-executor-8. M889 - Pyro Sharpen And Speed Limit Microsolvers gate 2 (run 51195590373, 430bf6d21d): `USDRenderNodeTest` failed once and passed on retry.

- **2026-12-23 · flake · refs M906** — from natron-executor-8. M889 - Pyro Sharpen And Speed Limit Microsolvers gate 3 (run 51210241226, 809b69eded): `NatronUtilityRasterPart4` timed out (300 s) once and passed on retry.

- 2026-12-23 — flake: USDRenderMoonRayTest passed only on retry in the F38 main-sync gate (run 51183181666, sync/f38-main-2026-12-22 at 7bc3c68d93, openmoonray 0dd733a1). Third retry-only pass today. refs: none

### 2026-12-22T12:00:00Z — flake
- from: nightly investigation (first scheduled Nightly after #740)
- Scheduled Nightly run 51029321573 (main a7513106c6, before M958 landed) failed both jobs on MoonRay tests that also failed their serial retry:
  - release: `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` (USDRenderMoonRay_Test.cpp:3658/3659, worstDeep 0.0667 vs bound 0.0231 on retry); `USDShaderTweakMoonRayTest` passed on retry.
  - GPU-off: `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples` (:3764) and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly`; `USDRenderMoonRayDeepTest` passed on retry.
- PR CI on main, run 51204130608 (debug ctest, after M958): `USDRenderMoonRayTest` failed on retry too — USDRenderMoonRay_Test.cpp:680, abort took 1.66 s against a 1 s bound (AbortOfALargeFrameReturnsPromptly). M857 covered the deep variant of this timing flake; this is the flat one.

- 2026-12-22 — change-request: `Tests/gui/node_icons_present.py` fails on main: F26 - MaterialX Rendering (#635) added USDMaterialSettings and USDRenderGeometrySettings with no menu icon (`iconless ['USDMaterialSettings', 'USDRenderGeometrySettings']`). Seen in the F11 - Texture Painting release gate (run 51192006584) after merging main; F11 adds neither node. Fold into M981 - Icons For CardProject25D And Cryptomatte or a new icon row. refs: M981

### 2026-12-22T23:30:00Z — change-request
- refs: M1010, F34
- From natron-executor-4 (M906 - Gate Flakes Round 2): tag the new follow-up row M1010 - Scene Projection Lens Check Samples with `Feature` F34 and `Epic` E9, `Deps` `-`. The check it fixes exists only on feature/f34-scene-lens-distortion, so it must ship there; then drop its `Blocked on:` line.

### 2026-12-22T23:45:00Z — info
- refs: M908
- Flake report (natron-executor-4, M906 - Gate Flakes Round 2): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed once (53664 ms) and passed on ctest retry in release run 51227265996 (main 93424c738d, shard 2, under a WarpChain repeat load). Evidence for M908 - MoonRay First Pass Blocks Cancel.

### 2026-12-22T23:59:00Z — change-request
- refs: M488, M490
- From the /cat-plan inbox drain of 2026-12-22 (natron-executor-5's entries of 2026-12-22T11:40:01Z and 21:40:00Z): apply the Curve Network rename (user, 2026-12-21) to your two claimed milestone files. M488: heading `# M488 - Curve Operators And Curve VOP`, and "channel" becomes "curve" wherever it means the concept (keep it for image channels). M490: heading `# M490 - Curve Sources From Images`, the same rename, and remove the Audio File source work, which is now M1005 - Curve Audio File Source (a stub blocked on FFmpeg support, outside F32 - Curve Networks). The board name cells, M490's Deps (now M486, M487), F32 - Curve Networks, E26 - Curve Networks, M486, M489, M453 and the decision file are already updated.

- **2026-12-23 · test failure · refs M907 · from natron-executor-4**
  `Tests/gui/scene_viewer_select.py` fails on main 3c9414dcc5 (fast run in ne4/m906-main-repeats, 3/3) and on M906 - Gate Flakes Round 2 (run 51447638630): "a click in the corner clears the selection (got ['/World/Box'])" and the follow-on "F with nothing selected frames everything". Diagnosis (consultant): after F frames the ball, the Box fills the view's top-left, so the hard-coded `corner = QPoint(2, 2)` (script :193, reused :246) is no longer empty; fix is test-only — pick an empty corner after F (e.g. `QPoint(v.width() - 3, 2)`, or try the four corners and use the first that clicks to `[]`).

- [ ] 2026-12-23 change-request (natron-executor-4) refs: M1015
  Tag the follow-up row M1015 - Gate Flakes Round 3 with Epic E14 (same as M906 - Gate Flakes Round 2).

- [ ] 2026-12-23 change-request (natron-executor-3) refs: M981
  F11 - Texture Painting release gate 51416240994 (51f9bd172a): node_icons_present failed again — USDMaterialSettings and USDRenderGeometrySettings (from F26 - MaterialX Rendering) have no menu icons. Other 35 GUI scripts passed (m709 floatPane passed this run).

- 2026-12-23 — flake: F11 - Texture Painting release gate rerun (run 51363616289, at bbc58f4d8b): `m709_unthreaded_viewer_close` floatPane 123.7 ms against 100 ms (M983 - Viewer Float Slowdown) and `node_icons_present` on main's iconless USDMaterialSettings and USDRenderGeometrySettings (M981). Also `f11_texture_painting_example` failed for real: F33 - Graph Diff And Merge removed `Effect.setLabel`; fixed on the F11 branch. refs: M983, M981

- 2026-12-23 — flake: F11 - Texture Painting release gate (run 51318715457, at e1ff48da06) failed `m709_unthreaded_viewer_close` floatPane at 126.4 ms against 100 ms (M983 - Viewer Float Slowdown) and `node_icons_present` on main's iconless USDMaterialSettings and USDRenderGeometrySettings (M981). refs: M983, M981

- 2026-12-22 — flake: F11 - Texture Painting release gate (run 51224338280, at 04d6f34e14) failed `m709_unthreaded_viewer_close` floatPane at 137.5 ms against 100 ms (evidence for M983 - Viewer Float Slowdown), and `node_icons_present` again on main's iconless USDMaterialSettings and USDRenderGeometrySettings. refs: M983, M981

- **2026-12-23 · flake · refs M812** — from natron-executor-4. `RotoHoverSpeed24PointsEmptySpace.EmptySpaceHoverIsCheap` failed once and passed on retry in M906 - Gate Flakes Round 2's debug run 51335514194 (76615dc540, shard 2, 8-way repeat load alongside): `RotoHoverHitTest_Test.cpp:917`, median 6.18 ms against the 5 ms limit, test took 103 s. Timing check on a loaded debug runner.

- **2026-12-23 · change-request · refs M1012, F38** — from natron-executor-4. Tag follow-up row M1012 - USD Light Link Script Row Waits with Feature F38 (its script, `Tests/gui/usd_lightlink.py`, lives only on the F38 branch) and set its Epic to match M567 - USD Light Linking (E27); Deps `-`.

- **2026-12-23 · test failure · refs M575 · from natron-executor-6**
  M575 - USD Restructure And Graft gate3 (run 51299782029, 10a4a6ee02): `USDGraftTest` (USDGraft_Test.cpp:763/765/767 frame values, :946 Keep Position world match) and `USDRestructureTest` (:836) failed, including the rerun; GUI `usd_restructure_graft.py` 101/102 ("the node graph is on screen"). Lane regressions from the review fixes; a fixer is on it in the lane.

- **2026-12-23 · test failure · refs M1011 · from natron-executor-2**
  Same gate: `GeoVDBDisplayMesh` hit the 300 s ctest timeout in the lane's new `LargeLevelSetMeshesAtTheAdaptivityAsked` (stack in geoMeshVDBForDisplay memmove). A fixer is on it in the lane.

### 2026-12-23T09:30 — flake: USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly
- from: natron-executor-2 (M1011 - SDF Viewer Display Fixes gate g6, run on 562b46e4e2, release)
- body: Failed on both attempts in shard 2 (USDRenderMoonRay_Test.cpp:680: aborted.seconds 1.51 and 1.99 against < 1). The lane doesn't touch the MoonRay or USDRender code. Same test as the M889 report and M906's known MoonRay first-pass abort item.

### 2026-12-23T00:10:00Z — change-request
- From the /cat-plan inbox drain of 2026-12-23 (flake report, refs none): USDRenderMoonRayTest passed only on retry in the F38 main-sync gate (run 51183181666, sync/f38-main-2026-12-22 at 7bc3c68d93, openmoonray 0dd733a1), the third retry-only pass that day. Add it to M906 - Gate Flakes Round 2's MoonRay flake work. (Routed to M908 - MoonRay First Pass Blocks Cancel by natron-executor-4: M906 left USDRenderMoonRayTest to M908.)

### flake: USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly (M784 - Viewer Instance Picking gate 3)
- from: natron-executor-5, 2026-12-23

Remote gate run 51240265827 (milestone/m784-viewer-instance-picking dddc356a0b): abort took 1.62 s against the 1 s bound (test 54.5 s); still failed on rerun. Unrelated to the change (viewer picking). Add to M908 - MoonRay First Pass Blocks Cancel's evidence.

### 2026-12-23T02:10:00Z — info
- Flake report (natron-executor-4, M906 - Gate Flakes Round 2): debug run 51239301002 on main 93424c738d, shard 2: `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (55.5 s, then 23.8 s on rerun: still failed) and `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` failed (1806 ms) and passed on retry. Logs: `.worktrees/m906-main/build/remote/debug/ctest-shard2.log`. Evidence for M908 - MoonRay First Pass Blocks Cancel.

- **2026-12-23 · change-request · refs main** — from natron-executor-8. `Tests/gui/node_icons_present.py` fails on items outside F35 (seen on the M892 - Volume Activate, Vector And Precision Ops gate, run 51251496402): `PLUGINID_KERNEL_*`, `PLUGINID_NATRON_GEOKERNELGRAPH` and `PLUGINID_NATRON_PARTICLEKERNELGRAPH` are registered outside a NodeSpec, so the scanner misses them (add them to `NOT_NODESPEC` or teach the scanner their form); and `CardProject25D` has no menu icon. Not yet confirmed against a main-only run.

- **2026-12-23 · test failure · refs none** — from natron-executor-5. M488 - Curve Operators And Curve VOP gate 15 (run 51389386373, F32-based bcccb59659): `Tests/gui/node_icons_present.py` fails on pre-existing issues unrelated to M488: [native plug-ins] PLUGINID_KERNEL_* and PLUGINID_NATRON_GEOKERNELGRAPH are registered via layout.pluginId, not NodeSpec, and the script doesn't exempt them; [menu icons] CardProject25D and Cryptomatte have no menu icon. Needs a fix milestone or an owner.

- **2026-12-23 · test failure · refs M864** — from natron-executor-5. M785 - Viewer Surface Snapping gate 1 (run 51354787610, F50-based 5a30659731): `Tests/gui/m602_viewer_toolbars.py` 134/2 — `[tool options] the node handle tool draws the USDEditTransform's handles on /geo/mesh_0` and `[panel closed mid-drag] the node handle tool draws the handles to drag`. Same as M864 - USDEditTransform Handles After Rename (GeoToUSD Path Prefix default makes the mesh /GeoToUSD1/mesh_0); not caused by M785.

### 2026-12-23 — change-request (M785 - Viewer Surface Snapping follow-up)
- refs: none (new milestone for F50 - Set Dressing Tools; came from M785)
- from: natron-executor-5

Deferred review finding (PR #775, finding 7): add GUI coverage for Edge snap, Contact Pivot, multi-selection bounds-bottom with Align To Normal about the contact point, the no-hit fallback to Grid/plain drag, and one undo step per snapped drag. Also from the same review (finding 6, declined for now): Vertex/Edge snaps don't land on point instances because a picked prototype mesh carries no per-instance transform; Surface does. A follow-up milestone "Viewer Snapping Coverage And Instance Vertices" in F50 - Set Dressing Tools could cover both.

- **type:** change-request
  **refs:** M916
  **from:** natron-executor-2, 2026-12-23
  **body:** PR #774 (M755 - MoonRay Image-Driven Refinement) CI run 51417247362: "Build · release" linking Tests/Tests failed with "ld terminated with signal 9 [Killed]" (runner OOM, M916 - Tests Link Runner OOM). Re-ran failed jobs.
- drained 2026-12-23 by /cat-plan: archived as evidence for M916 - Tests Link Runner OOM.

- **2026-12-23 · test failure · refs M779 · from natron-executor-6**
  M779 - USD Light Filters gate (run 51425533803, 409a1382ed): `USDLightFilterDelegates` (MoonRay ignores filterLink) and `USDLightTest` (:751, light:filters not authored) failed including the rerun; `USDRenderMoonRayLooksTest` timed out and passed on retry. A fixer is on the two failures in the lane.
- drained 2026-12-23 by /cat-plan: failures archived (fixer in the M779 lane); USDRenderMoonRayLooksTest timeout-then-pass added to M1015 - Gate Flakes Round 3 sightings.

### 2026-12-23 change-request (refs M779)
M779 - USD Light Filters gate1 (run 51460612372) failed in Dev image: check_manifest_drift.sh found moonray_lightfilters.json source commit 13cc6efb7571 instead of the pinned openmoonray 2a77213e0eb9. Stamp fixed on the lane; no test ran.
- drained 2026-12-23 by /cat-plan: archived, fixed on the M779 lane.

- **2026-12-23 · flake · refs M908** — from natron-executor-1. M735 - UV View Display phase-1 gate (run 51502280091, 6c9987647d): USDRenderMoonRayTest failed in shard 2 (108 s, "{sendFailed} Message send from computation failed for ProgressiveFrame"), passed on retry; the branch does not touch MoonRay or USDRender.
- drained 2026-12-23 by /cat-plan: added to M908 - MoonRay First Pass Blocks Cancel evidence.

- **2026-12-23 · flake · refs M906** — from natron-executor-8. M893 - Volume Look In USDVolumeMaterial PR CI (run 51475635536, 079ef3430b): passed only on retry: NatronUtilityGoldenTest, ParticleGpuBirthTest, ParticleSolverGpuGraphTest, USDRenderMoonRayTest (refs M908).
- drained 2026-12-23 by /cat-plan: added to M1015 - Gate Flakes Round 3 and, for MoonRay, M908 - MoonRay First Pass Blocks Cancel.

- **2026-12-23 · flake · refs M906** — from natron-executor-8. M894 - Pyro Checkpoint Feedback gate 2 (run 51489629412, 907fb0ead8): NatronUtilityRasterPart4 passed only on retry.
- drained 2026-12-23 by /cat-plan: added to M1015 - Gate Flakes Round 3.

- **2026-12-23 · flake · refs M908** — from natron-executor-8. M894 - Pyro Checkpoint Feedback gate 1 (run 51478112986, e43571ed4c): USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed (36.3 s), passed on retry.
- drained 2026-12-23 by /cat-plan: added to M908 - MoonRay First Pass Blocks Cancel evidence.

### 2026-12-23 change-request (refs M916)
F52 - Geometry Groups And Cleanup main-sync gate (run 51481208742, a76449ca6b) hit the runner link OOM again: `collect2: fatal error: ld terminated with signal 9 [Killed]` linking Tests/Tests. Rerun --failed.
- drained 2026-12-23 by /cat-plan: added to M916 - Tests Link Runner OOM evidence.

### 2026-12-23 change-request (refs M916)
M874 - GeoAttribDelete Node gate1 (run 51482722432, 5d653fdc29) hit the runner link OOM: `ld terminated with signal 9` linking Tests/Tests. Rerun --failed.
- drained 2026-12-23 by /cat-plan: added to M916 - Tests Link Runner OOM evidence.

- **2026-12-23 · flake · refs M906** — from natron-executor-5. M785 - Viewer Surface Snapping gate 5 (run 51469072339, bf2f223a59): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (42 s) and failed again on rerun; unrelated to the change.
- drained 2026-12-23 by /cat-plan: added to M908 - MoonRay First Pass Blocks Cancel evidence.

### 2026-12-23 change-request (refs M906)
Tests/gui/m404_geo_solver.py on the M873 - Solver Re-Solve On Node Delete repro gate (run 51482684504, d95817a128): `[seek] the kept frame 3 shows within 1 s of seeking back from the jump` (1.03 s) and `[seek] the GUI thread never stalls for 100 ms or more` (106.0 ms) failed — runner-timing flakes, unrelated to the change. Also `[edit] the scene view shows frame 10` failed from a test race (asked_ms taken after the edit's resync); fixed in the M873 lane.
- drained 2026-12-23 by /cat-plan: timing checks added to M1015 - Gate Flakes Round 3; the race is fixed in the M873 - Solver Re-Solve On Node Delete lane.

### 2026-12-23 change-request (refs M779)
Follow-up from M779 - USD Light Filters: Storm, Cycles and Nucleon Utility ignore USD light filters entirely (probe table in M779's Decisions, gate run 51472111798). New milestone(s) wanted: light-filter support per delegate where the renderer can express it (Cycles light groups/falloff nodes, Storm barn-door/decay approximation, Nucleon Utility in-tree), so the USDLightFilter node's warning can shrink.
- drained 2026-12-23 by /cat-plan: filed as M1038 - Storm Light Filters, M1039 - Cycles Light Filters and M1040 - Nucleon Utility Light Filters.

### 2026-12-23 change-request (refs M906)
M779 - USD Light Filters gate2 (run 51472111798, ee1d2760b8): USDRenderNodeTest.FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory and SceneGizmoDragTest.DraggingAnArrowSetsTranslateAsOneUndoableEdit failed then passed on retry. USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed both attempts (1.119 s vs < 1 s), under investigation on the lane.
- drained 2026-12-23 by /cat-plan: added to M1015 - Gate Flakes Round 3 and, for MoonRay, M908 - MoonRay First Pass Blocks Cancel.

### 2026-12-23 change-request (refs M906)
F52 - Geometry Groups And Cleanup main-sync gate (run 51481208742, a76449ca6b): USDRenderMoonRayTest failed then passed on retry.
- drained 2026-12-23 by /cat-plan: added to M908 - MoonRay First Pass Blocks Cancel evidence.

### 2026-12-23T23:47:13-05:00 — change-request
- refs: M1029, M1026
- From M1028 - ICC Engine (code 09609b366c). For M1029 - Monitor Profiles and M1026 - Print Preview And Soft Proof: (1) `ViewerGpuProcess::_pipelines` never evicts, so every new proof or monitor cube keeps its GPU textures; bound the pipelines that have a tail. (2) `Gui/SceneViewport.cpp` builds its own display pipeline and cannot take a `DisplayTail` yet. (3) OCIO's ICC `FileTransform` maps XYZ D65 to device in the forward direction. (4) HDR views are not refused by `getDisplayProcessor` with a tail; the proof UI must decide. (5) Only M1026: `IccTransform::distance` and the distance cube take a black point compensation option; without it, every black deeper than the ink reads as out of gamut, so choose the gamut warning's default.
- drained 2026-12-23 by /cat-plan: notes added to M1029 - Monitor Profiles and M1026 - Print Preview And Soft Proof.

### 2026-12-24T04:50:00Z — info
- refs: none
- Flake: `USDRenderMoonRayTest` failed once and passed on ctest's retry in the remote `fast --tests` gate of M952 - Kernel Function Catalogue (run 51503333554, shard 2, branch milestone/m952-kernel-function-catalogue at 1fd3bb32bd). The milestone touches only the kernel catalogue and parser, nothing in MoonRay or USD rendering. File it under the current flakes milestone.
- drained 2026-12-23 by /cat-plan: added to M908 - MoonRay First Pass Blocks Cancel evidence.

### 2026-12-24 change-request (refs M779)
Follow-ups from M779 - USD Light Filters review (PR #780): (1) USDLightFilter Includes/Excludes patterns could author a filterLink membershipExpression so patterns resolve on the composed stage instead of only the node's own stage — MoonRay honours expressions per the probe table. (2) Add a probe case for the hdMoonray fork's empty-LightFilterSet change with a mix of linked and unlinked filters on one light (charlesangus/hdMoonray natron/m779-light-filter-params, bfb9c136d6).
- drained 2026-12-24 by /cat-plan: filed as M1041 - USD Light Filter Follow-Ups.

### 2026-12-24T10:42:39-05:00 — change-request
- refs: M1057
- Tag M1057 - Anamorphic Chief Ray Search On The GPU, a follow-up the user asked for on 2026-12-24 and reserved for natron-executor-networked-1: Epic E24. Decide whether it joins F13 - ZDefocus Rework or follows it; the user has not said.
- processed: 2026-12-24 by natron-executor-networked-1 — tagged Epic E24; the Feature is settled at the claim.

### 2026-12-24 flake: USDTexturePaintTest.UndoingADirectStrokeIsExactFromTheJournalAndFromAReplay
- type: change-request
- refs: F45
- from: natron-executor-7
F45 - Stills Library gate run 51576283162 (266e8f8908), Test 2 of 2: `USDTexturePaintTest.UndoingADirectStrokeIsExactFromTheJournalAndFromAReplay` failed, passed on retry. Independent of the F45 diff.

### 2026-12-24 flake: USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly
- type: change-request
- refs: F45
- from: natron-executor-7
F45 - Stills Library gate run 51562326077 (c696feb537), Test 2 of 2: `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (58.3 s), passed on retry. Independent of the F45 diff. Same suite flaked in F45 gate 51517297327.

- **2026-12-26 · flake · refs M916** — from natron-executor-2. M653 - Pipe Label Placement gate1 (5b201f6a43): `LiveTextureUdimTest` failed once in ctest shard 2 and passed on retry. Not touched by the pipe-label change.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3.

- **2026-12-26 · flake · refs M916** — from natron-executor-6. M781 - Light Group Authoring gate4 (run 51909963333, a17e89cfd1): `GeoDisplayMarkersTest.IsosurfaceReadsStayPairedWhileItsMeshIsSwapped` failed on both passes; 1748/1749 otherwise. Same failure across many lanes (see entries above); M781 doesn't touch geometry display.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3.

- **2026-12-25 · flake · refs M906** — combined gate gate/f35-batch-2 (M1070 - Pyro Combustion Control Fields + M1072 - Pyro Dissipate Modes And Goals), run 51879751360 (fast): RenderIsolation.LoweringParallelRendersMidRenderFinishes failed once and passed on retry. Not touched by either milestone.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4.

- **2026-12-25 · flake · refs M916** — from natron-executor-1. F46 - UV Editor gate 6 (run 51862027617, `1282069738`, shard 1): `WarpChainAbortLatencyTest.SplineWarpReturnsPromptlyAfterAnAbort` (3489 ms) and `LiveTextureUdimTest.AnUnsizedLowestTileStandsInAtTheSizeOfAnotherTile` failed once and passed on retry. Shards also left 11 watchdog stall logs under build/remote/release/stall-shard{1,2}.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4; covered by M1015 - Gate Flakes Round 3.

- **2026-12-25 · change-request · refs none** — from natron-executor-7 (user decision, option 4). New milestone "Fresh File Stamps For New Readers": the process-wide FileStampRegistry (Engine/FileStampRegistry.h) keeps a file's recorded identity (mtime, size, inode) from its first read until a Reload, across node deletion and project reset/close/open. A brand-new Read on a file changed since an earlier (even deleted) node read it then fails with "changed on disk since it was loaded, Reload to read it". User chose both fixes: (a) clear all recorded stamps when a project is reset, closed or opened, so a new project behaves like a fresh launch; (b) creating a new file-reading node (Read, read-back Write, any FilePin::eStamp reader) invalidates that path's stamp, as an implicit Reload, which also refreshes other nodes on that path as Reload does today. Keep the invariants: no auto-detect of on-disk edits, never serve stale cache under the old key, files changed while closed key differently. Tests: new-Read-after-rewrite reads the new file; project reset clears stamps; existing Reload/read-back hash tests unchanged.
- drained 2026-12-26 by /cat-plan: filed as M1086 - Fresh File Stamps For New Readers.

- **2026-12-25 · change-request · refs M781** — from natron-executor-6. **USDRenderSettings: warn when the render product has no camera.** Found while fixing M781 - Light Group Authoring: a settings node with no camera authors a render product that USD's UsdRenderComputeSpec silently discards ("Could not find camera <>" on stderr only), so every ticked AOV vanishes from the render without anything on the node. Show a node warning (or status) when the product's camera doesn't resolve. Small follow-up in E27/F38.
- drained 2026-12-26 by /cat-plan: added to M975 - Render Settings Camera Re-Render.

- **2026-12-25 · test-failure · refs M781** — from natron-executor-6. M781 - Light Group Authoring gate3 (cb8d7ecc86): new test `USDRenderSettingsTest.ALightGroupTickedForSeveralRenderersReachesOnlyItsOwnRenderer` failed on both passes — Cycles got 0 light-group requests when the group was ticked for all three renderers. Being fixed on the lane. All other 1748 tests and the 3 GUI scripts passed.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: M781 - Light Group Authoring is done.

- **2026-12-25 · flake · refs F20** — from natron-executor-6. F20 - 2D Fluids gate1 (run 51834330076, 585452f0c4): `GeoDisplayMarkersTest.IsosurfaceReadsStayPairedWhileItsMeshIsSwapped` failed on both passes (21 and 1 of 50 reads; known reader-starvation flake, test fix arrives with F52); `LiveTextureUdimTest` passed only on retry.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3.

- **2026-12-25 · flake · refs M908** — from natron-executor-4. F34 - Scene Lens Distortion PR #819 CI (run 51809067742, 0ed5d293d1), debug leg: `LiveTextureUdimTest` failed and passed on retry.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3.

- **2026-12-25 · flake · refs M906** — M960 - Volume Filter Memory And GPU Path PR CI 51828983029 (debug): passed only on retry: LiveTextureUdimTest, ParticleGpuBirthTest, ParticleSolverGpuGraphTest, USDTexturePaintPrepareTest, USDTexturePaintTest. None touched by M960.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4; covered by M1015 - Gate Flakes Round 3.

- **2026-12-25 · flake · refs F45** — from natron-executor-7. F45 - Stills Library gate (run 51815123031, cd080af1ec): NodeAutoConnectTest.ReloadMovesTheNodeHashButNotTheOutputHash and Tests/gui/m862_stills_crop.py (4 viewer-pixel checks) failed — regressions from the review-round-2 fixes, being fixed on the F45 branch.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: F45 - Stills Library is landed.

- **flake** (natron-executor-1, 2026-12-25) refs: M916. `LiveTextureUdimTest` failed once and passed on retry in F47 - Geometry Pin Alignment gate 6 (run 51833057608, `ecb313fc6b`, shard 1).
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3.

- **2026-12-25 · change-request · refs F20** — from natron-executor-6. **Fluid2D: keep pressure across collider rebuilds.** F20 - 2D Fluids review (PR #828, finding 6, deferred): moving colliders rebuild the Fluid2D solver every frame, so the multigrid pressure solve starts cold each frame (slower convergence, possible flicker). Keeping the previous pressure across the rebuild changes CPU and GPU numbers and needs a design call on the starting pressure of cells that switch between solid and fluid. Docs now note the per-frame rebuild. Small follow-up milestone in E22.
- drained 2026-12-26 by /cat-plan: dropped: F20 - 2D Fluids is cancelled.

- **2026-12-25 · flake · refs M781** — from natron-executor-6. M781 - Light Group Authoring gate1 (run 51807842692, cc6d41c9fc): `GeoDisplayMarkersTest.IsosurfaceReadsStayPairedWhileItsMeshIsSwapped` failed on both passes (7 of 50 reads). Known reader-starvation flake; the branch touches no Geo display code; test fix e7dda4a3d5 reaches main with F52.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3.

- **2026-12-25 · change-request · refs F45** — from natron-executor-7 (deferred PR #599 review finding). StillsCrop `overlaySpace` (Engine/Nodes/Transform/StillsCrop.cpp ~1069) picks frame space for downstream viewers whenever Show Context is on, but a downstream node that does not pass the viewer context through (e.g. a read-back Write serving its file) shows the cropped output, so the crop overlay is drawn in the wrong space there. Fix needs a per-frame "serves its file" query on the overlay path (read set / resolveOverlayPath).
- drained 2026-12-26 by /cat-plan: filed as M1088 - StillsCrop Overlay On Served Files.

- **2026-12-25 · change-request · refs M1069** — from natron-executor-8. M1069 - Shared GPU Runtime Acquisition spans PyroSolver, VolumeFilterOps and Scene WavefrontGpu; tag it F35 - Pyro if the planner prefers it lands with the pyro feature, otherwise leave it for whoever owns the GPU infrastructure. (M1068 - Pyro Cache Toolset Inside Groups was tagged F35 by natron-executor-8 at the user's request, 2026-12-25.)
- drained 2026-12-26 by /cat-plan: M1069 - Shared GPU Runtime Acquisition tagged E5 with Deps M960; not in F35 - Pyro, since it is shared GPU infrastructure.

- **2026-12-25 · change-request · refs F45** — from natron-executor-7 (user, F45 - Stills Library round-5 UAT). New milestone "Raw Grade": a grade node that works on undemosaiced raw (Bayer/X-Trans CFA) data, before demosaic in the Raw chain. Two modes: **Monochrome** scales every CFA photosite the same (one gain/lift/gamma for all), and **Colour** scales the R, G and B photosites differently, as if they were the R/G/B channels of an image (per-channel gain/lift/offset/gamma applied by each photosite's CFA colour). It belongs in the Raw menu next to the Raw stages and must read the CFA layout from the raw metadata. Epic E29, likely its own Feature or a new F45 follow-up.
- drained 2026-12-26 by /cat-plan: filed as M1087 - Raw Grade.

- **2026-12-25 · test-failure · refs M871** — from natron-executor-2. M871 - Panels Shrink To Their Pane gate5 (run on 27a3696ae2) failed in four places:
  - ctest `OverflowBar.HorizontalBarLaysOutAsABoxLayout` (y geometry);
  - viewer default-layout "no »" for rows 1 and 2, which were already clipped at the harness width before this change;
  - the Scene Graph tree viewport is 0 px high at 250x300 and 150x300, the panel's minimum is 158 by 380, and the header groups wrap vertically;
  - the Geometry Spreadsheet's minimum height is 176.
  All four are being fixed on the lane.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: M871 - Panels Shrink To Their Pane is done.

- type: test-failure
  date: 2026-12-25
  refs: F47
  from: natron-executor-1
  body: F47 - Geometry Pin Alignment gate 2 (run 51771670284, 44208ecf73, release, review fixes): Tests/gui/m741_geopin_camera.py failed "[solve] pin 0 is dragged" (132 passed, 1 failed, then the script stopped; 222 checks before the fixes). ctest 1708/0, m739 79/0 and m740 160/0 passed. Likely caused by the new rule that the tool is inactive off the GeoPin camera; being fixed on the Feature branch.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: F47 - Geometry Pin Alignment is landed.

- type: test-failure
  date: 2026-12-25
  refs: M916
  from: natron-executor-1
  body: Flake or infra. Gate run 51752528876 (M738 - UV Align Straighten And Snap, fast, 222a04b4aa), ctest shard 2 of 2: watchdog reported fatal signal 11 in NatronUtilityPointsScene.PerPointDisplayColorIsAColorPerPoint (TBB cancel_group_execution on the stack), then the step died with exit 137 and gave no result line. Shard 1 856/0 and GUI m738 177/0 passed. M738 does not touch that code.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4.

- **2026-12-25 · flake · refs M916** — from natron-executor-2. M955 - Kernel Autocompletion gate2 (run 51745023051, dbdafe9fdd): `GeoDisplayMarkersTest.IsosurfaceReadsStayPairedWhileItsMeshIsSwapped` failed on both passes (27 of 50 reads). It is the known reader-starvation flake: the branch touches no Geo display code, and the fix is in the test (e7dda4a3d5, arriving with F52).
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3.

- type: test-failure
  date: 2026-12-25
  refs: M738
  from: natron-executor-1
  body: M738 - UV Align Straighten And Snap gate 1 (run 51741381401, 525c4fe402, release): KnobLabelsTest.LabelsMatchScriptNames failed on 7 new viewer3DUVSnap* preference knobs (label "Viewer 3D UV Snap …" vs expected "Viewer 3DUV Snap …"). Being fixed in the lane by renaming them to viewerUVSnap*. GUI m738 177/0, m737 137/0, m736 85/0 passed.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: M738 - UV Align Straighten And Snap is done.

- type: test-failure
  date: 2026-12-25
  refs: M916
  from: natron-executor-1
  body: Flake. Backends/NatronUtilityAovFilm failed once and passed on retry in ctest shard 2 of 2, gate run 51741381401 (M738 - UV Align Straighten And Snap, release).
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4.

- type: test-failure
  date: 2026-12-25
  refs: M737
  from: natron-executor-1
  body: M737 - UV Pins And Interactive Flatten gate 4 (run 51726849790, 9cc52f5d0c, release): Tests/gui/m737_uv_pins.py failed 1 of 130, in the new Escape section: "the press on an unpinned vertex wrote a pin". ctest 1710/0 and m736_uv_edit 85/0 passed. Being fixed in the lane.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: M737 - UV Pins And Interactive Flatten is done.

- type: test-failure
  date: 2026-12-25
  refs: M871
  from: natron-executor-2
  body: M871 - Panels Shrink To Their Pane, gate run 51726458624 (fast, 140a4f356b). ctest is green. Both GUI scripts fail again at setup ("display bar are up" and "properties bin are up") after the object-name fix. The cause is still unknown, so a fixer is reproducing it locally with the gate AppImage under Xvfb.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: M871 - Panels Shrink To Their Pane is done.

- type: test-failure
  date: 2026-12-24
  refs: M871, M954
  from: natron-executor-2
  body: M871 - Panels Shrink To Their Pane, gate run 51708114563 (fast). ctest is green. Both new GUI scripts fail at their first setup lookup: `m871_viewer_shrinks.py` at "the viewer and its display bar are up" and `m871_panels_shrink.py` at "the viewer and the properties bin are up". This is a script bug; the fix is in the M871 lane. M954 - Kernel Code Editor And Highlighting, PR CI run 51686528850: `Build · release` failed with `ld terminated with signal 9` (runner OOM, not code). Re-ran the failed jobs.
- drained 2026-12-26 by /cat-plan: link out of memory: fixed by M916 - Tests Link Runner OOM (#783).

- **2026-12-24 · flake · refs M906** — from natron-executor-8. M923 - Pyro Ground Plane And Collider Fixes PR CI (run 51679773634, acbca8d69a): debug Test leg timed out ParticleGpuBirthTest (300 s), USDTexturePaintPrepareTest (301 s) and USDTexturePaintTest (600 s); all passed on the serial retry.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4; covered by M1015 - Gate Flakes Round 3.

- **2026-12-24 · flake · refs M906** — from natron-executor-8. M894 - Pyro Checkpoint Feedback PR CI (run 51679769304, eeb9bfce3f): ParticleGpuBirthTest and USDTexturePaintTest failed the parallel run and passed only on the serial retry.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4; covered by M1015 - Gate Flakes Round 3.

- **2026-12-25 · flake · refs M908** — from natron-executor-networked-1. M478 - Cinema And Vintage Lens Prescriptions PR CI (run 51679707947, 0aab21746b, debug): `LiveTextureUdimTest` and `Filters/NativeTransformGpuFilterTest` failed and passed on retry.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4; covered by M1015 - Gate Flakes Round 3.

- type: test-failure
  date: 2026-12-24
  refs: M902, M916
  from: natron-executor-2
  body: Gate run 51694669734 (M902 - Anchor Navigation And History, fast). `Tests/gui/m902_anchor_navigation.py` scored 159/162. The three section 8 "jump frames the anchor, its Dot and the stop tile" checks fail. A fixer is diagnosing whether the code or the test is wrong, in the M902 lane. Separately, LiveTextureUdimTest passed only on retry, ctest shard 1 (flake, M916).
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3.

- type: test-failure
  date: 2026-12-24
  refs: M737
  from: natron-executor-1
  body: M737 - UV Pins And Interactive Flatten gate 2 (run 51694473140, 8fc68ebc9a, release): GeoUVFlattenNodeTest.AStalePinIsDroppedWithAWarning failed and failed again on rerun (Tests/GeoUVFlatten_Test.cpp:697, persistent message not cleared). Deterministic and caused by the milestone's own work; it is being fixed in the lane. GUI m737_uv_pins 97/0 and m736_uv_edit 85/0 passed.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: M737 - UV Pins And Interactive Flatten is done.

- type: test-failure
  date: 2026-12-24
  refs: M916
  from: natron-executor-2
  body: Flake. LiveTextureUdimTest failed once and passed on retry in ctest shard 1 of 2, gate run 51686470478 (M825 - Icons For Remaining Native Nodes, fast). Same test as the earlier M954 gate5 entry.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3.

- type: test-failure
  date: 2026-12-24
  refs: M825
  from: natron-executor-2
  body: M825 - Icons For Remaining Native Nodes, gate run 51686470478 (fast), `Tests/gui/node_icons_present.py` failed "every native node's menu entry has an icon". Seven nodes have no icon: EdgeClamp, EdgeDetail, EdgeDistort, EdgePushVector, EdgeSmear, USDMaterialSettings and USDRenderGeometrySettings. They were never on the allowed-without-icon list, so the stricter check caught them. Real gap, not a flake. Icons are being drawn in the M825 lane.
- drained 2026-12-26 by /cat-plan: icons drawn by M825 - Icons For Remaining Native Nodes.

- **2026-12-24 · flake · refs M908** — from natron-executor-7. F45 - Stills Library gate (run 51678467276, f11862f246): USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed (55913 ms) and failed again on rerun.
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **2026-12-24 · flake · refs M908** — from natron-executor-7. F45 - Stills Library gate (run 51678467276, f11862f246): USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond failed (2078 ms), passed on retry.
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **2026-12-24 · flake · refs M908** — from natron-executor-7. F45 - Stills Library gate (run 51678467276, f11862f246): LiveTextureUdimTest.AnUnsizedLowestTileStandsInAtTheSizeOfAnotherTile failed (7 ms), passed on retry.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3.

- **2026-12-24 · flake · refs F45** — from natron-executor-7. F45 - Stills Library gate (run 51678467276, f11862f246): ThumbnailRendererFixture.ABusyViewerStopsABackgroundRenderAndClearingEndsTheStoppedChild failed twice (take rendered before the busy stop); test race being fixed on the F45 branch.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: F45 - Stills Library is landed.

- **2026-12-24 · flake · refs M908** — from natron-executor-1. M736 - GeoUVEdit Select And Transform gate 3 (run 51674906489, ec43e60b34): `LiveTextureUdimTest` and `USDRenderMoonRayTest` each failed once in shard 2 and passed on retry.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3; MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **2026-12-24 · change-request · refs M1064, F13** — from natron-executor-networked-1. New follow-up row M1064 - Sub-Pixel Traced Lens Kernel Placement: suggest Epic E24, Deps M294 (same kernel code) and, if its owner agrees, Feature F13 - ZDefocus Rework.
- drained 2026-12-26 by /cat-plan: M1064 - Sub-Pixel Traced Lens Kernel Placement tagged E24 with Deps M294; left out of F13 - ZDefocus Rework so it does not hold that landing.

- **2026-12-24 · flake · refs M908** — from natron-executor-7. F45 - Stills Library gate (run 51655356538, 9d4b0c7ab7): USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed (58382 ms), passed on retry.
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **2026-12-24 · test-failure · refs M1035** — from natron-executor-3. M1035 - Edit Mode Readout And Ruler gate 1 (run 51635983430): m1035_edit_mode_readout.py script error (PySide widget already deleted); m173_value_edit_mode.py 2 failures ([locks] E leaves the HUD as W had it; [reveal] disc centred on press point, 600,732 vs 601,751); m119_trackball_layout.py 1 failure ([reveal] S x drag recentres on live hue, probe change 0). Being fixed in the lane.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: M1035 - Edit Mode Readout And Ruler is done.

- **2026-12-24 · flake · refs M908** — from natron-executor-1. M736 - GeoUVEdit Select And Transform gate 2 (run 51652712826, 878fdd3ab4): `USDRenderMoonRayTest` failed once in shard 2 and passed on retry. Same gate: `Tests/gui/node_icons_present.py` failed on main's iconless nodes (EdgeClamp, EdgeDetail, EdgeDistort, EdgePushVector, EdgeSmear, USDMaterialSettings, USDRenderGeometrySettings), already filed as the change-request "node_icons_present fails on main's nodes". The branch's own failures (GeoUVEditTest, KnobLabelsTest, m736_uv_edit.py Rotate) are being fixed on the M736 lane.
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782); icons drawn by M825 - Icons For Remaining Native Nodes.

- **2026-12-24 · flake · refs M908** — from natron-executor-8. M923 - Pyro Ground Plane And Collider Fixes gate 2 (run 51652490618, 4014605a0b): USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed (38506 ms), passed on retry.
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **2026-12-24 · flake · refs M906** — from natron-executor-8. M894 - Pyro Checkpoint Feedback PR CI (run 51633854734, fb189fe8cb): Build · release failed linking Tests/Tests — `collect2: ld terminated with signal 9 [Killed]` (runner OOM). Reran failed jobs.
- drained 2026-12-26 by /cat-plan: link out of memory: fixed by M916 - Tests Link Runner OOM (#783).

- **2026-12-24 · flake · refs M908** — from natron-executor-8. M895 - Pyro Toolsets gate 1 (run 51635169489, bc9371d9f9): USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed, and failed again on rerun (MoonRay abort flake).
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **2026-12-24 · flake · refs M908** — from natron-executor-1. M735 - UV View Display release gate 8 (run from m735-g8, 7c49107794): `USDRenderMoonRayTest` failed once in shard 2 and passed on retry (MoonRay abort flake).
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **2026-12-24 · flake · refs M908** — from natron-executor-networked-1. M478 - Cinema And Vintage Lens Prescriptions full gate (run 51618405183, 52ddf5a20a): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed and passed on retry.
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- M294 - ZDefocus Engine Revisit VM run 2 (RTX 3060, 19 cores, .local/vast/runs/cloud-gpu-20261224T165807Z): `NativeZDefocusGpuTest.FourKWide22AtMaxSize256RunsOnTheGpuAndMatchesTheCpu` aborted again (GPU dispatch > 60 s); the traced 4K bench finished no frame in 900 s on GPU or CPU; thin-lens branch is slower than main (GPU 8.8 vs 6.9 s/frame; CPU frame 6 at 15 m focus 103 s vs 11.9 s). Being diagnosed on the M294 lane.
- drained 2026-12-26 by /cat-plan: superseded by later VM runs on the M294 - ZDefocus Engine Revisit lane.

- **2026-12-24 · flake · refs M908, M641** — from natron-executor-3. M641 - Quiet Info Messages gate 6: USDRenderMoonRayTest failed then passed on retry.
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **2026-12-24 · flake · refs M908** — from natron-executor-8. M923 - Pyro Ground Plane And Collider Fixes gate 1 (run 51617137852, 2dda58a8f5): USDRenderMoonRayTest passed only on retry (MoonRay abort flake).
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **2026-12-24 · flake · refs M908** — from natron-executor-8. M894 - Pyro Checkpoint Feedback gate 6 (run 51615313502, 7167b4acf7): USDRenderMoonRayTest passed only on retry (MoonRay abort flake).
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **change-request** (refs: M873, M1015) — Base regression in m404 seek-back latency, not a flake. `Tests/gui/m404_geo_solver.py` `[seek]` shows the kept frame 3 in ~1.03-1.06 s on every M873 - Solver Re-Solve On Node Delete gate (runs 51482684504, 51497206770, 51529123361, 51601228127), against 0.20 s (m544, 2026-12-09) and 0.09 s (f35 at 756dd1efc2, 2026-12-14). The first failing run (d95817a128) changed only tests, so it came in with the base; M873's engine changes touch removal paths only. GUI heartbeat stays under 50 ms, so the wait is engine-side (abort of the superseded jump solve, or the kept-frame sync waking late). Suspects among the 71 base commits since 756dd1efc2: F11 - Texture Painting (3c9414dcc5), M636 - For-Each Loop Thread Scaling (28a7f65200), M868 - Scene Sync Lock Narrowing (429ba0e5f6), M482 - Geometry VOP Node (182bf19d6d). Confirm on main, bisect, fix in the abort/sync path; keep the 1 s bound. Supersedes the "runner timing" note on the m404 seek entry.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3.

- M411 - 2D Fluid Fire And Controls gate5 (run 51609296395): `Tests/gui/m411_fluid2d_fire.py` failed 6 of 140. Five sampled the viewer before Fluid2D finished simulating (stale grey calibration frame); the sixth looked for a "Ramp" label that parametric knobs never draw. Script fixed on the lane (8343b8af63). Note for whoever owns the viewer: a still-simulating Fluid2D leaves the previous picture on screen with no in-viewer progress hint.
- drained 2026-12-26 by /cat-plan: script fixed; F20 - 2D Fluids is cancelled.

- **2026-12-24 · flake · refs M908** — from natron-executor-8. M894 - Pyro Checkpoint Feedback gate 5 (run 51593300919, fc69b81c78): USDRenderMoonRayTest passed only on retry (MoonRay abort flake).
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **2026-12-24 · flake · refs M916** — from natron-executor-2. M899 - Collapsible Viewer Warning Banner gate 3 (run 51594765313, f32ccb205b): ctest shard 1 was killed with exit 137 (runner OOM or kill) and printed no result line. Shard 2 passed apart from `USDRenderMoonRayTest`, which passed on retry. Re-ran the failed jobs.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4; MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

### 2026-12-24 — test-failure: MoonRay retry flake on M411 gate4
- type: test-failure
- refs: M411
- from: natron-executor-6

Remote gate run 51584992628 (M411 - 2D Fluid Fire And Controls, ab4b2ad644): USDRenderMoonRayTest passed only on retry. Same flake as earlier M779, M785, M894, F52-sync and M294 gates.
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **2026-12-24 · flake · refs M908** — from natron-executor-2. M954 - Kernel Code Editor And Highlighting gate 4 (run 51570616843, 1e1c9cd010): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (1.93 s vs 1 s) failed and passed on retry.
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **2026-12-24 · flake · refs M908** — from natron-executor-2. M922 - NetworkBuilder Panels Open On Controls gate 1 (run 51571157225, ce1a35d7a1): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (1.49 s vs 1 s) failed and passed on retry.
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **2026-12-24 · test-failure · refs M641** — from natron-executor-3. M641 - Quiet Info Messages gate 51581879834 (review-round fixes): Tests/gui/m641_quiet_info_messages.py 45/47 — after the clean render USDToGeo1's info report (skipped /World/Plain) is not stored on the node (message empty). Real failure, fix in progress. ctest 1703/1703.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: M641 - Quiet Info Messages is done.

- **2026-12-24 · flake · refs M908** — from natron-executor-8. M894 - Pyro Checkpoint Feedback gate 4 (run 51568666813): USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed, and failed again on rerun (MoonRay abort flake).
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **2026-12-24 · flake · refs M916** — from natron-executor-1. M735 - UV View Display release gate 5 (run 51582208504, c7bbb5d922): `GeoDisplayMarkersTest` and `USDRenderMoonRayTest` each failed once and passed on ctest retry; the branch does not touch either. The GUI scripts `m735_uv_view.py` (4 failed) and `m735_uv_operators.py` (3 failed) are being fixed on the lane.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3; MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **2026-12-24 · test-failure · refs M908** — from natron-executor-2. M900 - Anchor And Link Nodes gate 5 (run 51571573441, 674fc82fca): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed and failed again on rerun. The branch doesn't touch MoonRay or USDRender. Merged on the GUI and other-ctest results.
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **2026-12-24 · flake · refs M908** — from natron-executor-8. F35 - Pyro main sync gate 3 (run 51569432700, 017091e085): USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly and USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond passed only on retry (MoonRay abort flake).
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

### 2026-12-24 — change-request: Storm viewport about 4x dimmer on main since mid-December
- type: change-request
- refs: none
- from: natron-executor-6

`Tests/gui/usd_editprim_relationships.py` [authoring] fails on F38 base (ab55f6956f) and recent main as well as M779: a USDLight sphere (exposure 5, normalize on) lighting a USDCube gives cube-face pixels ~63 against ~133 on builds from main around 2026-12-09..16. The dimming arrived on main between 2026-12-16 and the morning of 2026-12-22. Unconfirmed suspects from a grep: M363 - Geometry Display Extras (#688) and M367 - USD Camera Exposure (#747). Decide whether the dimmer viewport is intended (then retune the script's LIGHT_EXPOSURE/MIN_LIT_LEVEL) or a regression; repro kit in the main checkout's .local/tmp/m779-repro/.
- drained 2026-12-26 by /cat-plan: not a regression: M664 - Delegate Light Unit Parity scales normalized sphere lights by 1/4 in Storm. Script retune re-filed to F38 - Scene Authoring And Lighting.

- **2026-12-24 · flake · refs M916** — from natron-executor-2. M869 - Node Graph Hover Click And Viewer Keys gate 2 (run 51564668967, 8e1fdb9ede): `LiveTextureUdimTest` and `USDRenderMoonRayTest` failed on shard 1 and passed only on retry.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3; MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

### 2026-12-24 — change-request: GeoLayers edit count per layer
- type: change-request
- refs: M873
- from: natron-executor-6

Deferred review finding from PR #791 (M873 - Solver Re-Solve On Node Delete): `GeoLayers::getEditCount()` is process-global, so any in-place refresh of any served layer defeats every SceneViewport's "nothing to sync" early return. Key the count per layer (work out which served layers a payload's stack reaches) so unrelated viewports skip the resync. Performance follow-up.
- drained 2026-12-26 by /cat-plan: filed as M1089 - Per-Layer Geometry Edit Counts.

### 2026-12-24 — change-request: test the solver re-solve on the viewer render-engine path
- type: change-request
- refs: M873
- from: natron-executor-6

Deferred review finding from PR #791: M873's Scope says the fix must not rely on cook registration for renders that are not userInteraction or run in draft mode. The fix doesn't, but no headless test reaches the viewer render-engine path or draft mode (GUI-only, during drags). Add a GUI-script check that cuts a body node during a draft-mode drag and confirms the re-solve.
- drained 2026-12-26 by /cat-plan: filed as M1090 - Solver Draft Render Check.

### 2026-12-24 — test-failure: m404 [seek] timing flake again
- type: test-failure
- refs: M873
- from: natron-executor-6

Remote gate run 51529123361 (M873 - Solver Re-Solve On Node Delete, 74b2161789): m404_geo_solver.py `[seek] the kept frame 3 shows within 1 s of seeking back from the jump` failed (152/153). Third occurrence on loaded runners; the 1 s bound is tight for shared runners.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3.

- 2026-12-24 · test-failure · refs M1034 · natron-executor-3
  M1034 - Edit Mode Rename gate 51538892332 (rerun): 4 BaseTest.ColorTrackballSettings* gtests in Tests/SettingsColorTrackball_Test.cpp fail at `bool(feedback)` (feedback setting not found after the editModeFeedback rename). Real failure, fix in progress. GUI 7/7 passed.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: M1034 - Edit Mode Rename is done.

- 2026-12-24 · test-failure · refs M632, M908 · natron-executor-3
  M632 - Linear Input Data Refresh gate 51539044575 (rerun): new gtest GraphScalingConnectTest.AWholeProjectRefreshRefreshesAPaintTreeOnceAfterItsRotoPaint refreshed 144 of 286 nodes (real failure, fix in progress); USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed in shard 1 (evidence for M908 - MoonRay First Pass Blocks Cancel).
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **2026-12-24 · flake · refs M908** — from natron-executor-1. M735 - UV View Display release gate 4 (run 51549408809, adf90346e7): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` and `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` (1.7 s) failed and passed on ctest retry; the branch does not touch MoonRay.
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **2026-12-24 · test-failure · refs M735** — from natron-executor-1. M735 - UV View Display release gate 4 (run 51549408809, adf90346e7): `m735_uv_view.py` 4 failed (checker not visible in 3D, Free Camera leaving UV mode, a Viewer connect) and `m735_uv_operators.py` 3 failed (GeoUVProject output spills into tile 1011, a Viewer connect); being fixed on the lane.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: M735 - UV View Display is done.

- **2026-12-24 · flake · refs M916** — from natron-executor-2. M900 - Anchor And Link Nodes gate 4 (run 51543647041, 4318fc9e46): `USDRenderMoonRayTest` failed on shard 1 and passed only on retry.
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **2026-12-24 · flake · refs M908** — from natron-executor-8. F35 - Pyro main sync gate 2 (run 51528906075, 3db96204e4): USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed, and failed again on rerun (MoonRay abort flake).
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **2026-12-24 · flake · refs M916** — from natron-executor-2. M899 - Collapsible Viewer Warning Banner gate 1 (run 51541197526, bfb0f07381): `USDRenderMoonRayTest` failed on shard 1 and passed only on retry (third time today). Again in F45 gate run 51627565421 (5ab3c40405), Test 1 of 2 (44.3 s), passed on retry.
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

### 2026-12-24 — test-failure: M779 gate5 failures
- type: test-failure
- refs: M779
- from: natron-executor-6

Remote gate run 51520078935 (M779 - USD Light Filters, 4cf264fe79): USDLightTest (USDLight_Test.cpp:187-188), usd_lightlink.py (8 checks) and usd_editprim_relationships.py (1 check) failed. USDLightTest was a stale input-count expectation (fixed on the branch). The usd_lightlink failure is identical to M567 - USD Light Linking gate 7 (259 passed, 8 failed): values typed into newly added row knobs never reach the stage, likely KnobHolder::dequeueValuesSet stopping at `if (!canSetValue()) break;` (Engine/Knob.cpp ~11455) while a viewer render holds the node; usd_editprim_relationships shows the same pattern. Intermittent engine bug for a flakes milestone. Also flaky: USDRenderMoonRayTest AbortOfALargeFrame took 1.27 s against its 1 s bound (passed on retry; same flake as earlier M779, M785, M894 gates).
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782); row waits fixed by M1012 - USD Light Link Script Row Waits; the dimmer light is M664 - Delegate Light Unit Parity.

- **2026-12-24 · test-failure · refs M739** — from natron-executor-1. M739 - Look-Through Plate Background GUI-only gate 5 (run 51564951034, 35a0b6fed7): the new assertion in `m739_plate_background.py` that the plate updates mid-playback failed (62/63); being diagnosed on the lane.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: M739 - Look-Through Plate Background is done.

- **2026-12-24 · flake · refs M916** — from natron-executor-1. M739 - Look-Through Plate Background release gate 4 (run 51529246786, f52b9bc94a): `ParticleSolverGpuGraphTest` failed once on shard 1 and passed on ctest retry; the branch does not touch particles or the GPU graph.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4.

- 2026-12-24 · test-failure · refs M641, M906 · natron-executor-3
  M641 - Quiet Info Messages gate 51539194892: (1) new gtest PersistentMessageTest.InfoPostedAfterAWarningIsStoredAndReplacesIt failed — expected "all fine", got "carefulall fine" (info appended to the earlier warning); real failure, fix in progress. (2) USDRenderMoonRayTest failed then passed on retry in shard 1 (flake evidence for M906 - Gate Flakes Round 2).
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- 2026-12-24 · test-failure · refs M916, M1034 · natron-executor-3
  M1034 - Edit Mode Rename gate 51538892332: release link of Tests/Tests killed (`collect2: ld terminated with signal 9`), runner OOM — second Tests/Tests link OOM today (also M632 gate 51539044575). Rerunning failed jobs.
- drained 2026-12-26 by /cat-plan: link out of memory: fixed by M916 - Tests Link Runner OOM (#783).

- 2026-12-24 · test-failure · refs M916, M632 · natron-executor-3
  M632 - Linear Input Data Refresh gate 51539044575: release link of Tests/Tests killed (`collect2: ld terminated with signal 9`), runner OOM; no GUI script ran. Rerunning failed jobs.
- drained 2026-12-26 by /cat-plan: link out of memory: fixed by M916 - Tests Link Runner OOM (#783).

### 2026-12-24 — test-failure: GeoAttribDelete debug assert in PR CI
- type: test-failure
- refs: M874
- from: natron-executor-6

PR CI run 51523768230 (debug, asserts on) aborted GeoAttribDeleteNodeTest.TheRenderHashChangesWithEveryControl and Shards/HashPluginSweepShardTest.EveryRenderHashedKnobChangesTheHashAndRevertRestoresIt/9 with `KnobImpl.h:1059 Knob<bool>::getValueAtTime: Assertion '!view.isAll()'`. Release gates (NDEBUG) passed 23/23. Being fixed on the M874 branch.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: M874 - GeoAttribDelete Node is done.

- **2026-12-24 · test-failure · refs M864** — from natron-executor-2. M870 - Point Normals Icon gate 1 (run 51540092196, 4ca185abe7) and its m602-only re-run (51557245498): `Tests/gui/m602_viewer_toolbars.py` failed 2 checks — "[tool options] the node handle tool draws the USDEditTransform's handles on /geo/mesh_0" and "[panel closed mid-drag] the node handle tool draws the handles to drag". The branch only redraws `normals.svg`; base is `feature/f51-ui-polish-batch-iv`. Pre-existing on main: m602 still uses `/geo/mesh_0` after GeoToUSD's Path Prefix began following the node name (M864.P1.T1).
- drained 2026-12-26 by /cat-plan: added to M864 - USDEditTransform Handles After Rename's evidence.

- **2026-12-24 · flake · refs M916** — from natron-executor-2. M900 - Anchor And Link Nodes gate 3 (run 51526920403, 4fef6d500c): `USDRenderMoonRayTest` failed on shard 1 and passed only on retry (second time today; also M952 - Kernel Function Catalogue run 51503333554).
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- 2026-12-24 · test-failure · refs M641 · natron-executor-3
  M641 - Quiet Info Messages gate 51525948567: new Tests/gui/m641_quiet_info_messages.py failed "[cooks] the USDRender cook writes an image" — the test scene had no camera ("The input scene has no camera to render through."). Test bug; fix in progress on m641-quiet-info-messages.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: M641 - Quiet Info Messages is done.

- **2026-12-24 · flake · refs M916** — from natron-executor-2. M596 - Remove Old User Knob Dialogs gate 2 (run 51510649104, 942f45f500): `Backends/NatronUtilityAovFilm` failed on shard 2 and passed only on retry.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4.

- **2026-12-24 · flake · refs M916** — from natron-executor-1. M735 - UV View Display release gate 3 (run 51519678150, 59bbc00af7): `Tests/Tests` link failed with `ld terminated with signal 9 [Killed]` (runner OOM); every other target built. Failed jobs rerun.
- drained 2026-12-26 by /cat-plan: link out of memory: fixed by M916 - Tests Link Runner OOM (#783).

- **2026-12-24 · flake · refs M916** — from natron-executor-1. M739 - Look-Through Plate Background release gate 4 (run 51529246786, f52b9bc94a): `Tests/Tests` link failed with `ld terminated with signal 9 [Killed]` (runner OOM); every other target built. Failed jobs rerun.
- drained 2026-12-26 by /cat-plan: link out of memory: fixed by M916 - Tests Link Runner OOM (#783).

- **2026-12-24 · flake · refs M916** — from natron-executor-1. M735 - UV View Display release gate 3 (run 51519678150, 59bbc00af7): `RenderIsolation.LoweringParallelRendersMidRenderFinishes`, `LiveTextureUdimTest.AnUnsizedLowestTileStandsInAtTheSizeOfAnotherTile` and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` each failed once and passed on ctest retry; the branch touches none of them.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4; covered by M1015 - Gate Flakes Round 3; MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **2026-12-24 · flake · refs M908** — from natron-executor-1. M739 - Look-Through Plate Background release gate 3 (run 51512146093, 6605e345c4): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (1.27 s vs the 1 s limit) and failed again on rerun; the branch does not touch MoonRay or USDRender.
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

### 2026-12-24 change-request (refs M916)
M294 - ZDefocus Engine Revisit gate22 (run 51500576661, 0bfdd27a61) hit the runner link OOM (`ld terminated with signal 9` linking Tests/Tests). Rerun --failed.
- drained 2026-12-26 by /cat-plan: link out of memory: fixed by M916 - Tests Link Runner OOM (#783).

### 2026-12-24T01:11:27-05:00 — info
- refs: none
- Flaky test, seen at the M478 - Cinema And Vintage Lens Prescriptions gate (run 51496740466, fast, 7b2e54e89e): `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed at USDRenderMoonRay_Test.cpp:3517 and passed on the serial retry. That branch touches no USD code. For the current flakes milestone.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4.

### 2026-12-24 change-request (refs M906)
Tests/gui/m404_geo_solver.py `[seek] the kept frame 3 shows within 1 s of seeking back from the jump` failed again on the M873 - Solver Re-Solve On Node Delete gate (run 51497206770, af9842db08), second time in a row — runner timing. Third and fourth times: runs 51529123361 and 51601228127 (d99af17adc). Every M873 gate hits it, so it is likely a real seek-back latency regression or a too-tight bound, not runner jitter.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3.

- **2026-12-24 · flake · refs M906** — from natron-executor-5. M785 - Viewer Surface Snapping gate 6 (run 51501495695, b2dabb825d): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (56 s), passed on ctest retry.
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

### 2026-12-24 change-request (refs M873)
Main regression found by M873 - Solver Re-Solve On Node Delete: since F11 - Texture Painting (#502), SceneViewport::setScene's early return skips the sync when GeoToUSD refreshes its served geometry layer in place (same layer identifier and stack hash), so the scene view doesn't update after a geometry edit at the current frame (m404_geo_solver.py `[edit]`). Fixed on the M873 branch (74b2161789: GeoLayers edit count, viewport resyncs when it changes); lands with F52 - Geometry Groups And Cleanup. Other PMs seeing m404 `[edit]` failures on main: this is the cause.
- drained 2026-12-26 by /cat-plan: fixed by M873 - Solver Re-Solve On Node Delete, on main with F52 - Geometry Groups And Cleanup (#814).

- **2026-12-24 · flake · refs M916** — from natron-executor-5. M785 - Viewer Surface Snapping PR CI 51501505672 (b2dabb825d): release `Tests/Tests` link OOM (ld signal 9) again.
- drained 2026-12-26 by /cat-plan: link out of memory: fixed by M916 - Tests Link Runner OOM (#783).

### 2026-12-24T02:55:39-05:00 — info
- refs: none
- Flaky test, seen at the M1028 - ICC Engine gate (run 51516316964, fast, 7f3e5aa3ff), passed on the serial retry: [ FAILED ] 1 test, listed below: [ FAILED ] USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly [ FAILED ] USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly (48980 ms) test.sh: passed only on retry: USDRenderMoonRayTest . That branch touches no USD code. For the current flakes milestone.
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

### 2026-12-24T10:30:00Z — flake
- refs: none
- from: natron-executor-7
- F45 - Stills Library gate (run 51517297327, 40425c74be): `GeoDisplayMarkersTest.IsosurfaceReadsStayPairedWhileItsMeshIsSwapped` failed on both passes (`reads >= 50` got 14 in 466 ms on the optimised build). The branch touches no Geo code; the test's writer holds the mutex across serve and sync, so the reader starves on an unfair `std::mutex`. Needs a fairer handoff in the test (from M720 - Level-Set Isosurface Display). `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` passed only on retry again. Recurred in M779 - USD Light Filters gate7 (run 51588712426: 1 and 21 reads of 50). Fixed in the test on the M873 - Solver Re-Solve On Node Delete lane (e7dda4a3d5), reaches main with F52.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3; MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

### 2026-12-24T07:17:17-05:00 — info
- refs: none
- Flaky tests, all passed on the serial retry in PR CI for M1028 - ICC Engine (run 51540251591, debug, 7f3e5aa3ff), which touches no USD code: USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed again (second run in one day, also in run 51516316964); USDTexturePaintPrepareTest timed out (BaseReadFromResidentTilesMatchesTheFile had failed at 19 s); USDTexturePaintTest timed out. For the current flakes milestone.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3; MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

### 2026-12-24 — change-request — node_icons_present fails on main's nodes
- refs: none
- `Tests/gui/node_icons_present.py` fails on F50's branch (main merged): "[menu icons] every native node's menu entry has an icon" lists EdgeClamp, EdgeDetail, EdgeDistort, EdgePushVector, EdgeSmear (F39 - Edge Extend Family) and USDMaterialSettings, USDRenderGeometrySettings (F26 - MaterialX Rendering) as iconless. Seen in M790 - Assign Prototypes gate run 51594633865. Add icons (tools/icons/src/<Node>.svg + Gui/Resources/Images/NativeNodes/<Node>.png) or drop them from the check if they are not menu nodes.
- drained 2026-12-26 by /cat-plan: icons drawn by M825 - Icons For Remaining Native Nodes.

### 2026-12-24 — change-request — Cycles colours only the first point instance with displayColor
- refs: none
- In the Cycles Hydra delegate (fork charlesangus/cycles@9d7eccb94ea5), `src/hydra/mesh.cpp` (~365-371) applies a constant `displayColor` with `_instances[0]->set_color(...)` only. Every other `ccl::Object` created for a PointInstancer's instances (`src/hydra/geometry.inl` ~178-188, 353) keeps the default 0.8 grey, so instances 1..N-1 render grey. `curves.cpp:161` and `pointcloud.cpp:161` have the same pattern. Repro: a PointInstancer of six Cubes with `primvars:displayColor = [(0.9, 0.8, 0.1)]` rendered in Cycles: one yellow, five grey. Fix: set the colour on every element of `_instances`, and again when the instance list is resized. Found by M791 - Retime Instances' render check (gate run 51594730040), which now uses a material instead.
- drained 2026-12-26 by /cat-plan: filed as M1091 - Cycles Instance Display Colours.

- **2026-12-24 · flake · refs M908** — from natron-executor-2. M954 - Kernel Code Editor And Highlighting gate 5 (run 51607609539, 0aa04f3a24): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (1.21 s, then 1.01 s on the serial re-run, vs 1 s). The branch touches no MoonRay/USD code.
- drained 2026-12-26 by /cat-plan: MoonRay abort timing: head without the 5 s bound of M908 - MoonRay First Pass Blocks Cancel (PR #782).

- **2026-12-24 · flake · refs M916** — from natron-executor-2. M954 - Kernel Code Editor And Highlighting gate 5 (run 51607609539, 0aa04f3a24): `LiveTextureUdimTest.AnUnsizedLowestTileStandsInAtTheSizeOfAnotherTile` drew the stand-in 4 px wide instead of 8, and passed on retry. The branch touches no live-texture code.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3.

- **2026-12-24 · test-failure · refs M954** — from natron-executor-2, for the record. M954 gate 5: `Tests/gui/m954_kernel_editor.py` failed 2 checks. Reopen failed because the script saved to `.ntp`, not `.ntpz`. After undo, GeoWrangle kept a stale error because a cached cook never cleared it. Both fixed on the lane (f667e5b164). M902 - Anchor Navigation And History gate 3 (run 51608396826): `Tests/gui/m902_anchor_navigation.py` picker step hit a PySide wrapper-lifetime bug in the script, fixed on the lane (9715ee94c4).
- drained 2026-12-26 by /cat-plan: for the record, no plan change: M954 - Kernel Code Editor And Highlighting is done.

### 2026-12-24 — change-request — Storm renders a UsdPreviewSurface black under an untextured dome light
- refs: none
- In M791 - Retime Instances' render check (gate run 51623393785, `Tests/gui/m791_retime_instances.py`), blades with a yellow UsdPreviewSurface lit only by an untextured DomeLight render solid black in Storm through USDRender, with and without the node, while Cycles renders them yellow. Check whether Storm (HdStorm dome light without a texture file) lights the scene at all, and whether Natron should supply a constant-colour dome texture so Storm matches Cycles.
- drained 2026-12-26 by /cat-plan: filed as M1092 - Storm Untextured Dome Light.

- **2026-12-24 · change-request · refs M981, M825** — from natron-executor-2. Cancel M981 - Icons For CardProject25D And Cryptomatte as covered by M825 - Icons For Remaining Native Nodes (claimed by natron-executor-2, F51). M825 draws Cryptomatte (P1.T5) and CardProject25D (new P1.T6), then makes `node_icons_present.py` strict. M981's other two nodes, USDMaterialSettings and USDRenderGeometrySettings, already have icons on the F51 branch: they are absent from `KNOWN_MISSING` and the check passes. Running both would collide on the same SVGs and `KNOWN_MISSING`.
- drained 2026-12-26 by /cat-plan: M981 - Icons For CardProject25D And Cryptomatte is already cancelled as covered by M825 - Icons For Remaining Native Nodes.

### 2026-12-24 — change-request — LiveTextureUdimTest flake
- refs: none
- `LiveTextureUdimTest` (ctest #1133) failed in M791 - Retime Instances' gate 7 (run on 03054f6ec6, shard 2) and passed on the automatic rerun. M791 touches no texture code. Route to the current flakes milestone.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3.

- [ ] 2026-12-25 · natron-executor-5 · test-failure · refs M788
  M788 - Modify Point Instances: Tests/gui/m788_modify_point_instances.py `[move]` failed on run 51737973331 after passing on run 51729564043 (same C++). Recorded translate 2.1558 instead of 2.0, probe output at x=0.652, and one Undo left the edits in place. Being fixed in the M788 lane before merge.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: M788 - Modify Point Instances is done.

- [ ] 2026-12-25 · natron-executor-5 · change-request · refs M788
  Python `renderBlocking` renders with knob values that are still queued from a render that was running when they were set (Engine/KnobImpl.h queue, dequeued only when the render-end signal reaches the event loop, Engine/Node.cpp ~10702). A Python edit made while the viewer renders, followed at once by renderBlocking, returns the old value. Proposed: flush (dequeue) pending values on the rendered tree before renderBlocking starts. Found in M788 - Modify Point Instances (its GUI script now waits on the handle instead).
- drained 2026-12-26 by /cat-plan: filed as M1093 - Flush Queued Knobs Before Python Renders.

- **type:** flake
  **refs:** M788
  **body:** Tests/gui/m788_modify_point_instances.py "the handle stands at the picked instances' centre" (gate 7, run 51752187309) read the transform frame before the viewer repainted after the third pick: `natronSceneTransformFrame` is published only from paintGL while `natronSceneSelection` updates on click, so the wait on "translate handle present" passed on the stale two-pick frame (0, 1.25, 0). Fixed in the script (96e650b693) by waiting for the frame origin to reach the expected centre. Other GUI scripts that read viewer handle/frame properties right after a selection change may have the same race.
- drained 2026-12-26 by /cat-plan: script fixed; the same race in other scripts added to M1096 - Gate Flakes Round 4.

- **type:** flake
  **refs:** M487
  **body:** M487 gate 6 (run 51760580465, milestone/m487-curve-export at 9642e7d7f0), two failures in code M487 doesn't touch: (1) GeoDisplayMarkersTest.IsosurfaceReadsStayPairedWhileItsMeshIsSwapped failed and stayed failed on rerun — Tests/GeoDisplayMarkers_Test.cpp:1200 `reads.load() >= 50`, actual 15 (a load-dependent read-count threshold on a shared runner); (2) LiveTextureUdimTest failed once and passed on retry.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3.

- **type:** flake
  **refs:** M487
  **body:** M487 gate 7 (run 51767213754, 0e100f55a6): GeoDisplayMarkersTest.IsosurfaceReadsStayPairedWhileItsMeshIsSwapped failed again on rerun (second gate in a row; read-count threshold `reads >= 50` on shared runners), and ParticleSolverGpuGraphTest failed once and passed on retry. Neither touches M487's code.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4; covered by M1015 - Gate Flakes Round 3.

- **type:** flake
  **refs:** M487
  **body:** M487 gate 9 (run 51782016387, cf67b611d7): CurveNetCookSchedulerTest failed once and passed on retry (FlippingExpressionFailureStands passed in the retry; the first run's failing case wasn't captured), and GeoDisplayMarkersTest.IsosurfaceReadsStayPairedWhileItsMeshIsSwapped failed again (4th gate in a row, `reads >= 50` threshold).
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4; covered by M1015 - Gate Flakes Round 3.

- **type:** change-request
  **refs:** M487
  **body:** Follow-up from M487 - Curve Export And curveNet() review (PR #823, finding 9, deferred): the Export flag's Export Prefix on curve nodes is resolved with CurveNetKnobPaths::findNode on every bind and registers no read dependency, so renaming the target node or the network breaks the binding silently (the Export node follows renames; the flag doesn't). Needs a read-dependency hook in CurveNetNode / CurveKernelGraph so the prefix is rewritten on rename, like expressions. Until then the hint and the node docs say the prefix is kept as written. Suggested new milestone in F32 - Curve Networks: "Export Prefix Follows Renames".
- drained 2026-12-26 by /cat-plan: filed as M1094 - Export Prefix Follows Renames.

### 2026-12-25 — flake-report — refs: M786
Gate 2 (run 51809785215) of M786 - Drop To Surface: USDDropToSurfaceTest.OnlyTheTopmostMatchedPrimDrops (prim 0.072 below expected) and Viewer3DNavigationPresetTest.DefaultKeyBindingsAreUnambiguous (55 bindings vs 54, from the new End binding) failed both attempts. Both caused by the branch; being fixed in M786.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: M786 - Drop To Surface is done.

### 2026-12-25 — flake-report — refs: M786
GUI re-gate (run from 51840924274, script at 6fb1c4dfc1) of M786 - Drop To Surface: m786_drop_to_surface.py "[before] Frame All is drawn in the angled view" failed (52 passed, 1 failed). New check in the branch's script; being fixed in M786.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: M786 - Drop To Surface is done.

### 2026-12-25 — flake-report — refs: M487
Gate 17 (run 51877595687) of M487 - Curve Export And curveNet(): GeoDisplayMarkersTest.IsosurfaceReadsStayPairedWhileItsMeshIsSwapped failed both attempts (476 ms). Unrelated to the branch (node-graph link colour); same flake as earlier M487 gates.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3.

- **2026-12-26 · flake · refs M906** — from natron-executor-8. F35 - Pyro combined PR #835 CI (run 51925459271, 8dcf05ba6d), debug tests: `LiveTextureUdimTest` and `USDTexturePaintTest` passed only on retry. Neither is touched by M1070-M1075.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3.

### 2026-12-26 — test-failure: M487 PR CI debug assert aborts 55 tests
- type: change-request
- refs: M487
- M487 - Curve Export And curveNet() PR CI run 51885696048 (debug, asserts on): `Node::getKnobByName` asserted `_imp->knobsInitialized` (Engine/Node.cpp:7114) in 55 tests — most CurveNet* tests, CacheStressTest.NonHashedKnobSweep and 4 GuiTests. Release gates (NDEBUG) passed. Opus fixer on it.
- applied 2026-12-26: root cause CurveNetExportFlag::watch() looked up knobs via Node::getKnobByName inside initializeKnobs(); fixed in 4e11362707 on milestone/m487-curve-export (lookup via the effect). Verified by PR CI 51916597253.
- drained 2026-12-26 by /cat-plan: already applied by its PM; archived.

### 2026-12-26 — test-failure: M786 Frame All check failed again in gate 7
- type: change-request
- refs: M786
- M786 - Drop To Surface gate 7 (run 51891659951): Tests/gui/m786_drop_to_surface.py failed "[before] Frame All is drawn in the angled view" (64/1); ctest 1727/0. The check required the drawn view to change after A, which it need not when the view is already framed. f7676f51bf waits for a drawn frame after A instead.
- applied 2026-12-26: fixed in f7676f51bf on milestone/m786-drop-to-surface; gate 8 (run 51909198673) passed 65/0.
- drained 2026-12-26 by /cat-plan: already applied by its PM; archived.

### 2026-12-24 — flake — MoonRay deep fog and RasterPart4 timeout (M488 - Curve Operators And Curve VOP gate 24)
- refs: M906
- Gate run 51596912974 on milestone/m488-curve-operators: USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull failed in the main pass and again on rerun (shard 1); NatronUtilityRasterPart4 timed out (300 s) and passed on retry (shard 2). Neither touches curve networks.
- applied by natron-executor-4: M906 - Gate Flakes Round 2 is done; added to M1015 - Gate Flakes Round 3 sightings.
- drained 2026-12-26 by /cat-plan: already applied by its PM; archived.

### 2026-12-24 — flake — MoonRay abort tests (M792 - Instance Overlap Removal gate 2)
- refs: M906
- Gate run 51596697719 on milestone/m792-instance-overlap-removal, shard 2: USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly (60 s) and USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond (1.8 s) failed, both passed on retry.
- applied by natron-executor-4: gate head predates PR #782 (5 s bound). The 43-60 s case times here and in M791 gate 2 are long for an abort measured at 1-3 s, so added to M1015 - Gate Flakes Round 3 to check after the bound.
- drained 2026-12-26 by /cat-plan: already applied by its PM; archived.

### 2026-12-24 — flake — USDRenderMoonRayTest abort (M791 - Retime Instances gate 2)
- refs: M906
- USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed (43 s) in shard 1 of gate run 51594730040 on milestone/m791-retime-instances and passed on retry.
- applied by natron-executor-4: gate head predates PR #782 (5 s MoonRay abort bound, M908 - MoonRay First Pass Blocks Cancel); nothing further.
- drained 2026-12-26 by /cat-plan: already applied by its PM; archived.

### 2026-12-24 — flake — m784_instance_picking.py reads the selection before deferred clicks replay
- refs: M784
- M790 - Assign Prototypes' GUI script flaked (run 51613935357): the viewer defers clicks while the stage is busy (`natronSceneDeferredClicks`, replayed by `SceneViewport::serviceDeferredInput`), and a `click()` helper that reads `natronSceneSelection` right after `processEvents()` credits an earlier click's result to the current point. M790's script now waits for `natronSceneDeferredClicks` to reach 0. `Tests/gui/m784_instance_picking.py` has the same helper and can flake the same way; give it the same wait.
- applied: 2026-12-24 by natron-executor-5
- drained 2026-12-26 by /cat-plan: already applied by its PM; archived.

### 2026-12-24 — test-failure: m404 seek and GUI-stall on the F52 ship gate

- **type:** test-failure
- **refs:** M873, M1015
- **from:** natron-executor-6

F52 - Geometry Groups And Cleanup ship gate (run 51695440665, 3e8a8589d5, main merged): m404_geo_solver.py 150/153. `[seek] the kept frame 3 shows within 1 s of seeking back from the jump` (fifth occurrence; see the base-regression change-request above), plus two new GUI-thread stall checks: `[seek] ... never stalls for 100 ms or more (138.2 ms)` and `[cancel] ... (109.6 ms)`. Full ctest 1710/1710, GeoSolverTest 20/20, m874 and m875 GUI green. 12 watchdog stall logs (processes that passed but exited late, e.g. LiveSessionPersonalViewerPeerProcess) in build/remote/release/stall-shard1.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4; covered by M1015 - Gate Flakes Round 3.

### 2026-12-24 — test-failure: MoonRay glTF glass golden fails while recording

- **type:** test-failure
- **refs:** M294
- **from:** natron-executor-6

M294 - ZDefocus Engine Revisit gate25 (run 51695666510, ef6674a90f, main merged), `--record-goldens` step: `USDRenderMoonRayMtlxSurfacesTest.GoldenGltfRendersAtDefaultsAndPerLobe` failed (trace Tests/Scene/USDRenderMoonRayMtlx_Test.cpp:747 MoonRayMtlxGltfGlass, an `Expected: true` check). The normal ctest run passed 1740/1740, including this test, so it fails only in golden-recording mode. Not ZDefocus code. The same recording also rewrote 87 USDRender goldens (discarded).
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4.

### 2026-12-25 — test-failure: USDTexturePaintTest passed only on retry

- **type:** test-failure
- **refs:** M294
- **from:** natron-executor-6

M294 - ZDefocus Engine Revisit gate26 (run 51736798170, cad9fa3022), shard 1: USDTexturePaintTest failed once and passed on retry. Not ZDefocus code; ctest logs in .worktrees/m294/build/remote/release.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3.

### 2026-12-25 — change-request: FFT gather for the Defocus node's traced lens

- **type:** change-request
- **refs:** M294
- **from:** natron-executor-6

Name: Defocus Traced FFT Gather. Goal: give the Defocus node (Engine/Nodes/Filter/Defocus.cpp:299,340, which uses the same traced blend `lensBlendGatherRow` as ZDefocus) the exact FFT gather for big traced kernels that M294 - ZDefocus Engine Revisit adds in Phase 294.8 (BokehFft primitive, BokehRunCache::tracedDense, cost threshold; user chose to keep it out of M294 on 2026-12-25). Deps: M294. Include CPU and GPU paths, re-record moved goldens, abort responsiveness, and a 4K traced bench.
- drained 2026-12-26 by /cat-plan: filed as M1095 - Defocus Traced FFT Gather.

### 2026-12-25 — test-failure: F38 post-sync gate (Cycles light linking, navigation preset)

- **type:** test-failure
- **refs:** M779, M567
- **from:** natron-executor-6

F38 - Scene Authoring And Lighting gate after the main merge (run 51727667484, eebac53295): ctest 1747/1749, with USDLightLinkDelegates and Viewer3DNavigationPresetTest failing (USDTexturePaintTest passed on retry). usd_lightlink.py 261/267: every Cycles "goes dark" / shadow-link check fails. Cause found: the merge 2f643246c4 silently took main's Cycles pin (9d7eccb) over F38's (40694da), dropping F38's Cycles light-linking change; combined re-pin in progress. Navigation preset failure under diagnosis.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3.

### 2026-12-25 — test-failure: m410 [cancel] timing and RenderIsolation retry on M411 gate10

- **type:** test-failure
- **refs:** M411, M410
- **from:** natron-executor-6

M411 - 2D Fluid Fire And Controls gate10 (run 51772608607, e66b0ec0e0): m410_fluid2d.py 136/137, `[cancel] playback was cancelled before the last frame (frame 48)`: playback reached frame 48 within the fixed 800 ms sleep on a fast runner, so the check measured speed rather than cancellation (pause and later settle checks passed). Check being made robust (pause once past frame ~4, assert no advance after pause). Also RenderIsolation passed only on retry (shard 1).
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4.

### 2026-12-25 — change-request: F52 UAT follow-ups (filed and picked up as M1067)

- **type:** change-request
- **refs:** F52, M1067
- **from:** natron-executor-6

User, at F52 - Geometry Groups And Cleanup's UAT approval: kernel graph nodes are created unconnected to the selected node; geo nodes created from the node graph get the viewer's group selection (should only happen from the viewer); rename all wrangle nodes to kernel with hidden aliases (geowrangle → geokernel, geovop → geokernelgraph). Picked up directly as M1067 - Kernel Node Naming And Creation Fixes (row and file added by natron-executor-6 at the user's request). Nothing to draft.
- drained 2026-12-26 by /cat-plan: already filed as M1067 - Kernel Node Naming And Creation Fixes.

- **2026-12-25 · test-failure · refs M478** — from natron-executor-networked-1. M478 - Cinema And Vintage Lens Prescriptions (0aab21746b, fast, RADV on an RX 7900 XTX, run by the user): `LensTableGpu.AnamorphicFieldGridMatchesTheCpuBake` and `LensTableGpu.PupilTermsMatchTheCpuBake` failed, the other 3 `LensTableGpu` tests passed. All 5 pass on lavapipe in PR CI. Being diagnosed on the lane.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: M478 - Cinema And Vintage Lens Prescriptions is done.

- **2026-12-25 · flake · refs M478** — from natron-executor-networked-1. M478 - Cinema And Vintage Lens Prescriptions PR #794 CI (run 51836313565, e59385b9f0), debug tests: `LensStages` and `LensTableGridLobes` hit the 300 s timeout and passed only on retry (216 s and 269 s in the previous run). The branch's aiming fix traces more rays, so this is its own cost; being fixed on the lane with longer timeouts. `Filters/NativeTransformGpuFilterTest` also timed out at 302 s and passed on retry; it did the same in run 51679707947, on code this branch does not touch.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4.

- **2026-12-26 · flake · refs M478** — from natron-executor-networked-1. M478 - Cinema And Vintage Lens Prescriptions PR #794 CI (run 51862215808, b62662fbe2), debug tests: `LensTable` (300 s), `LensTableGpu` (1200 s), `NativeZDefocusTest` (300 s), `USDTexturePaintTest` (600 s) and `Filters/NativeTransformGpuFilterTest` (300 s) hit their timeouts and passed on retry in 66, 326, 84, 335 and 91 s. All are timeouts on a loaded runner, not wrong results. The lane raises the first three. `USDTexturePaintTest` and `Filters/NativeTransformGpuFilterTest` (third run in a row) are not this branch's and need a longer limit or less load.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4; covered by M1015 - Gate Flakes Round 3.

### 2026-12-26 — test-failure: node_icons_present fails on GeoPin and RenderOutput (main)
- type: change-request
- refs: none
- Tests/gui/node_icons_present.py failed 19/2 in the F32 - Curve Networks main-sync gate (run 51939591135): "every native node's menu entry has an icon (iconless ['GeoPin', 'RenderOutput'])" and "the Modify submenu is open with an icon on each of its 42 nodes". Neither node has an icon on origin/main (cd500e4239) either, and the script's KNOWN_MISSING doesn't list them, so main fails this script too. Needs icons for GeoPin (F47 - Geometry Pin Alignment) and RenderOutput, or KNOWN_MISSING entries.
- drained 2026-12-26 by /cat-plan: covered by M949 - Keyer Node Icons, which drew both icons.

### 2026-12-26 — test-failure: LiveTextureUdimTest passed only on retry
- type: change-request
- refs: none
- LiveTextureUdimTest failed once (1.83 s) and passed on retry in the F32 - Curve Networks main-sync gate (run 51939591135, shard 2). Flake.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3, whose first item is this flake.

- **2026-12-26 · flake · refs M906** — from natron-executor-8. M896 - Pyro Redesign Audit, Proof And UAT remote gate (run 51955736974, 05a1f781eb): `LiveTextureUdimTest` passed only on retry (also on PR #835 CI run 51925459271).
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3, whose first item is this flake.

- **2026-12-26 · test-failure · refs M1077** — from natron-executor-2. M1077 - Node Shape System + M1076 - Anchor UAT Round 1 Fixes combined gate (run 51976554573, ff16932b1a): ctest 1717/1717; 22/26 GUI pass (all anchor scripts). Failing: m1077_node_shapes (Dot pipe end, empty body rect), m80_raw (backdrop title "DevelopRAW" vs "Develop RAW"), node_style_prefs (new pref inside a checked group), graph_connector_goldens (switch_inspector, dot_chain, kind_polymorphic: intended shape changes). Fixing locally.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: a failure on the PM's own branch, handled there.

- **2026-12-26 · flake · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit gate35 (run 51972197416, c3fc8cc311): LensLookupGpu, NativeZDefocusGpuTracedTest and NativeZDefocusGpuTileSkipTest each hit the 300 s ctest timeout once and passed on retry (lavapipe under ctest -j load); 1811/1811. LensLookupGpu has timed out in gates 32-35; these suites may need longer timeouts before PR CI's slower debug build.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4.

- **2026-12-26 · flake · refs M916** — from natron-executor-6. M1067 - Kernel Node Naming And Creation Fixes gate4 (run 51952625623, ebf6dd2c85): `Backends/NatronUtilityCancelTest` passed only on retry; 1750/1750 otherwise.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4.

- **2026-12-26 · test-failure · refs M1076** — from natron-executor-2. M1076 - Anchor UAT Round 1 Fixes gate2 (run 51940622496, a5e53ffcfc): ctest 1716/1716 green; GUI: m902_anchor_navigation 7 failed (Tab-menu Find lists nothing), f53_rename_anchor setup script error, and f53_anchor_backdrop_colour, f53_anchor_shortcuts, f53_hide_inputs_dot, f53_label_dot_anchor, f53_locked_link_input timed out (exit 124). New scripts and Tab-menu port from this milestone; fixing locally against the gate AppImage.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: a failure on the PM's own branch, handled there.

- **2026-12-26 · test-failure · refs F46** — from natron-executor-1. F46 - UV Editor gate 7 (run 51943781381, `c66570674a`): ctest `Viewer3DNavigationPresetTest.DefaultKeyBindingsAreUnambiguous` failed (rerun too; likely the new Tear Off shortcut). GUI: `m735_uv_view.py` 168/3 (checker brightness checks vs the new labelled grid; 'the USD scene is drawn'), `f46_uv_seams.py` 304/3 (Sew side pick; Quick Selection off pick/clear), `m736_uv_edit.py` 149/1 (Tear Off Shift drag carries 16 of 25 shared vertices). Being fixed in F46.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: a failure on the PM's own branch, handled there.

- **2026-12-26 · test-failure · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit VM run 5 (RTX 3060, gate34 51917421198 build): 4K GPU gtests didn't start (`libopenvino.so.2650` missing in the dev image container); thin-lens branch benches rendered but the bench parser crashed on the new `gpu-batch` stats lines; traced CPU frame 2 took 633 s (FFT chosen for only 2 of 38 used slices); traced GPU fell back on the 58.6 GB run-table estimate and timed out. Opus fixer diagnosing.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: a failure on the PM's own branch, handled there.

- **2026-12-26 · flake · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit gate34 (run 51917421198, ac702f27d6): 1811/1811 after retries; passed only on retry: LensLookupGpu, NativeZDefocusGpuWideFftTest (shard 1), NativeZDefocusGpuTest (shard 2). WideFft and LensLookupGpu retried in gate33 too.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4.

- **2026-12-26 · test-failure · refs M956** — from natron-executor-2. M956 - Kernel Signature Help And Hover Docs gate2 (run 51877207605, c3faa7a182): `Sites/KernelCompletionTable.Completes/4` (`@|`) failed: candidate 4 was `name`, expected `P`, after built-ins were added to `@` completion. Fixed on the lane.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: a failure on the PM's own branch, handled there.

- **2026-12-25 · test-failure · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit gate32 (run in cat-pm-M294-gate32.log, ebbe27fee2): `NativeZDefocusGpuWideHaloTest` still hangs (60 s GPU watchdog, then 300 s ctest timeout, both passes) after the test was shrunk 2.5x — likely a real hang in the >256 px halo path. `LensLookupGpu` and `NativeZDefocusGpuTracedTest` timed out once each and passed on retry (113 s and 60 s). Being diagnosed on the lane.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: a failure on the PM's own branch, handled there.

- **test-failure** (natron-executor-1, 2026-12-25) refs: F46. F46 - UV Editor gate 3 (run 51834533432, `41197482f7`): `m736_uv_edit.py` 101 passed, 1 failed: "[Tool's UV Attribute] feed GeoUVEdit both uv attributes" (a section first reached after the gate 2 script fix). ctest 1716/1716; other GUI scripts green.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: a failure on the PM's own branch, handled there.

- **test-failure** (natron-executor-1, 2026-12-25) refs: F46. F46 - UV Editor gate 2 (run 51806776485, `2ee5523f7e`, after the review fixes): `GeoUVPicker.IslandsReadTheAttributeThePickerResolved` failed at Tests/GeoUVView_Test.cpp:594 (pickIsland returned { 0 }, expected { 0, 1 }), deterministic on rerun; `m736_uv_edit.py` failed 1 of 92: "[Panel open, view not fed] view GeoUVProject, upstream of GeoUVEdit". Both are new checks from the review fixes; sent to a fixer.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: a failure on the PM's own branch, handled there.

- **2026-12-25 · test-failure · refs M1037** — from natron-executor-3. M1037 - Edit Mode Pie Menu gate 2 (a1eaf9388e, run in .local/tmp/pm-queue/logs/m1037-g2.log): m1037_edit_mode_pie 7 FAIL (Transform mode-on stays on while pie up; ColorCorrect Shadows/Midtones/Highlights wedges missing, ring/click picks); m119_trackball_layout 1 FAIL (CrosshairReveal HUD at (257,258) for a real move to (400,300)) — passed on M1035 g3, likely the hold tracker's event filter. Being fixed in the lane.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: a failure on the PM's own branch, handled there.

- **2026-12-25 · test-failure · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit gate31 (run 51816804335, 10f537fb50): `NativeZDefocusGpuWideHaloTest.TracedWideHaloRunsOnTheGpuAndMatchesTheCpu` hit the 300 s ctest timeout on both passes (lavapipe); all other 1747 tests passed, including NativeZDefocusGpuTest and the GPU traced/FFT suites. Being diagnosed on the lane.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: a failure on the PM's own branch, handled there.

- **2026-12-25 · test-failure · refs F53** — from natron-executor-2. The F53 - Anchors And Links ship gate1 never started: build.sh refuses a detached HEAD, and the ship worktree was detached. The fix was to check out the Feature branch, and it was redispatched as gate2 (run 51808897797). It was a process slip, not a code failure.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: a failure on the PM's own branch, handled there.

- **2026-12-25 · flake · refs M1015** — from natron-executor-4. F34 - Scene Lens Distortion PR #819 CI (run 51775449775, 09322684c2), debug leg: `OverlayPointMapTest.ALoadIsPendingUntilItNotifiesAndThenAnswersWithoutRunningAgain` failed (Tests/OverlayPointMap_Test.cpp:1286, `released.expired()` false) and passed on retry.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4.

- **2026-12-25 · test-failure · refs F34** — from natron-executor-4. F34 - Scene Lens Distortion PR #819 CI (run 51775449775, 09322684c2), debug leg: `CardProject25DTest.ALiveLensMapRendersAsItsFileDoes` and `NativeLensDistortionSceneMapTest.ALiveMapWarpsAsItsFileDoes` abort on `Node::purgeAllInstancesCaches` main-thread assert (Engine/Node.cpp:8359), also on retry. Caused by the Feature; being fixed on the F34 branch.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: a failure on the PM's own branch, handled there.

- **2026-12-24 · flake · refs M1015** — from natron-executor-4. M907 - Main GUI Script Failures gate 10 (run 51683754827, be6b6175d5): `Tests/gui/m600_viewer_playback.py` failed 2 of 43 again (skipped frames [1, 6, 11, 19]; mean frame 49.7 ms vs 46 ms budget on CI llvmpipe). Same checks as gate 6 and the main baseline; software-GL timing.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4.

- **2026-12-24 · flake · refs M1015** — from natron-executor-4. M959 - RenderScheduler Concurrent Test Latch PR #804 CI (run 51655152006, dd1db2e8a0), debug leg: `USDTexturePaintPrepareTest` (timeout 300 s) and `USDTexturePaintTest` (timeout 600 s) timed out on a slow runner (total test time 7731 s) and passed on retry; the PR only touches Tests/RenderSchedulerConcurrent_Test.cpp.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3.

- **2026-12-24 · flake · refs M1015** — from natron-executor-4. M907 - Main GUI Script Failures gate 6 (run 51640958217, edb3a01b54): `Tests/gui/m600_viewer_playback.py` failed 2 of 43 (skipped frames; mean frame 51.8 ms vs 46 ms budget on CI llvmpipe). Same two checks failed on the main baseline gate (52.0 ms); timing on software GL, not code.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4.

### 2026-12-24 — test-failure: M294 4K GPU dispatch hang on RTX 3060
- type: test-failure
- refs: M294
- from: natron-executor-6

Cloud VM run (RTX 3060 12 GB, driver 580.95): `NativeZDefocusGpuTest.FourKWide22AtMaxSize256RunsOnTheGpuAndMatchesTheCpu` aborted with "the GPU dispatch did not finish within 60000 ms" on the 3840x2160 window, and the branch bench never finished a 4K frame in 900 s. Being fixed on the M294 branch.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: a failure on the PM's own branch, handled there.

### 2026-12-26 — test-failure: M1067 gate1 GUI failures
- **test-failure** (refs: M1067) — Remote gate run 51877447423 (M1067 - Kernel Node Naming And Creation Fixes, gate1). ctest 1720/1720. GUI: kernel_graph_auto_connect.py 10/11 ("GeoKernelGraph created with nothing selected: the Tab menu opens" FAIL); kernel_search_aliases.py 74/75 ("tab menu: particlevop: the Tab menu opens" FAIL) — both right after a Tab-created kernel graph; m404_geo_solver.py 151/153 ([seek] kept frame 3 within 1 s; GUI stall 131.3 ms — known base regression, see M873 entry). Fixer dispatched for the Tab-menu failures.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: a failure on the PM's own branch, handled there.

### 2026-12-26 — test-failure: M1067 gate2 GUI failures
- **test-failure** (refs: M1067) — GUI regate run 51905488667 (M1067 - Kernel Node Naming And Creation Fixes, 36c3572310): kernel_graph_auto_connect.py 33/35 — "[GeoKernelGraph created with nothing selected] input 0 is free (it holds GeoPrimitive1)" and the same for ParticleKernelGraph (GeoPrimitive2). kernel_search_aliases.py 88/88. Fixer diagnosing whether the builders connect to a stale selection.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: a failure on the PM's own branch, handled there.

### 2026-12-26 — test-failure: M294 gate33 retried flakes
- **test-failure** (refs: M294) — Remote gate run 51903437228 (M294 - ZDefocus Engine Revisit, 4a9a1e8b84): 1749/1749 after retries. Passed only on retry: RenderIsolation and LensLookupGpu (shard 1), NativeZDefocusGpuWideFftTest (shard 2). NativeZDefocusGpuWideHaloTest passed first time after the per-axis FFT block fix.
- drained 2026-12-26 by /cat-plan: added to M1096 - Gate Flakes Round 4.

- **2026-12-26 · test-failure · refs M1057** — from natron-executor-networked-1. M1057 - Anamorphic Chief Ray Search On The GPU gate (run 51898358900, 81cffcc736, release): 1760 of 1762 passed; two failed and failed again on the retry. `LensTableGpu.TheChiefRaySearchReachesTheImageCirclesEdgeAlongX` asks for a lens with no stated focal length (a mistake in the new test). `NativeZDefocusTest.GoldenAnamorphicLens` differs in 78 of 12288 values by at most 1.2e-07, the expected rounding-level change. Both are being fixed on the lane: corrected test inputs, re-recorded golden.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: a failure on the PM's own branch, handled there.

### 2026-12-25 — test-failure: M294 VM run 3 (4K abort batching, traced timeout)

- **type:** test-failure
- **refs:** M294
- **from:** natron-executor-6

VM run 3 (RTX 3060, 19 cores, gate25 build ef6674a90f; .local/vast/runs/cloud-gpu-20261225T044936Z): `NativeZDefocusGpuTest.FourKWide22AbortStopsBeforeTheNextSlice` failed at NativeZDefocusGpu_Test.cpp:1238 (largestBatchWork 20300083200 vs bound 268435456: a command buffer held a whole gather). FourKWide22AtMaxSize256RunsOnTheGpuAndMatchesTheCpu passed in 35 s (was a 60 s hang). 4K traced-lens bench timed out at 900 s with no frame on both GPU and CPU. Thin-lens 4K: branch GPU 4.2 s vs main 7.1 s, CPU 7.2 s vs 11.9 s.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: a failure on the PM's own branch, handled there.

### 2026-12-25 — test-failure: M294 VM run 4 (FourK GPU hang, traced 4K)

- **type:** test-failure
- **refs:** M294
- **from:** natron-executor-6

VM run 4 (RTX 5060 Ti 16 GB, 19 cores, gate26 build cad9fa3022; .local/vast/runs/cloud-gpu-20261225T071124Z): `NativeZDefocusGpuTest.FourKWide22AtMaxSize256RunsOnTheGpuAndMatchesTheCpu` hung ("the GPU dispatch hung", core dumped); it passed in 35 s on the RTX 3060 in run 3 before the composite column split. 4K traced bench: GPU falls back at once (run-table estimate 42 GB vs 3.2 GB limit); CPU gather took ~790 s wall for 11 slices and was cancelled at 900 s (max 48k runs per kernel). Thin 4K: branch GPU 1.9 s vs main 3.5 s, CPU 10.7 s vs 23.9 s.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: a failure on the PM's own branch, handled there.

### 2026-12-25 — test-failure: M294 gate29 GPU traced failures, LiveTextureUdim retry

- **type:** test-failure
- **refs:** M294
- **from:** natron-executor-6

M294 - ZDefocus Engine Revisit gate29 (run 51784154992, 857e8c7d10, lavapipe): LensLookupGpu 10 GPU traced-kernel build tests fail (TracedKernels, PetzvalColour, FieldGrid, Shaped, FrontFilter, ApertureTexture, SpotMesh, SpotMeshFootprint, CharacterZero, UnmarkedTracedKernelsAreLeftAlone); NativeZDefocusGpuTest AnAbortWhileTheTracedKernelsBuildStopsTheBuild, ApertureMapMatchesTheCpu, FrontFilterImageMatchesTheCpu, TracedDoubleGaussMatchesTheCpu, TracedPupilPhaseAtADepthStepMatchesTheCpu; NativeZDefocusGpuTileSkipTest.UploadedDepthSkippingIsBitIdentical. Under diagnosis. Also LiveTextureUdimTest.AnUnsizedLowestTileStandsInAtTheSizeOfAnotherTile passed only on retry.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: a failure on the PM's own branch, handled there. The LiveTextureUdimTest retry is covered by M1015 - Gate Flakes Round 3.

### 2026-12-25 — test-failure: M294 gate30 NativeZDefocusGpuTest timeout

- **type:** test-failure
- **refs:** M294
- **from:** natron-executor-6

M294 - ZDefocus Engine Revisit gate30 (run 51799773298, aa33caad2f, lavapipe): ctest 1745/1746. NativeZDefocusGpuTest hit the 300 s ctest timeout, then failed on rerun (first build with the GPU FFT gather). LensLookupGpu, failing at gate29, now passes. Under diagnosis.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: a failure on the PM's own branch, handled there.

- **2026-12-26 · test-failure · refs M1057** — from natron-executor-networked-1. M1057 - Faster Anamorphic Lens Tables gate 3 (run 51949523440, 58eabcab9f, release, lens, optics and defocus tests only): 66 of 67 passed. `NativeZDefocusTest.GoldenAnamorphicLens` failed on both tries with the same 78 values and 1.2e-07 as in run 51898358900. Expected; its golden is recorded again at the end of the milestone.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: a failure on the PM's own branch, handled there.

- **2026-12-26 · test-failure · refs M1057** — from natron-executor-networked-1. M1057 - Faster Anamorphic Lens Tables gate 4 (run 51978464967, e9cf47085c, release, lens, optics and defocus tests only): 72 of 75 passed; three failed on both tries. `LensTableGpu` (`EveryClassicDesignMatchesTheCpuBake`, `AnamorphicFieldGridMatchesTheCpuBake`, `PupilTermsMatchTheCpuBake`): the old double device grid against the new single-precision CPU grid, a comparison later commits replace; gate 8 (run 51999114571) has to confirm it. `NativeDefocusTest.GoldenTracedLens`, `NativeZDefocusTest.GoldenTracedLens` and `.GoldenAnamorphicLens`: rounding only, at most 3.6e-07 in the values read; to be re-recorded once the lens-table work is final.
- drained 2026-12-26 by /cat-plan: for the record, no plan change: a failure on the PM's own branch, handled there.

- **2026-12-26 · flake · refs M906** — from natron-executor-8. M896 - Pyro Redesign Audit, Proof And UAT PR #838 CI (run 51974895008, df01cf2b3d): `GeoDisplayMarkersTest` passed only on retry; M896 does not touch it.
- drained 2026-12-26 by /cat-plan: covered by M1015 - Gate Flakes Round 3.

### 2026-12-26 — test-failure: M490 gate 1 cook-dependency tests; ParticleSolverGpuGraphTest flake
- type: change-request
- refs: M490
- M490 - Curve Sources From Images gate 1 (run 51971128165, Phase 1 at f93838fec7): `CurveNetCookSchedulerTest.CookDependencyEditRecooksDependent` (dependent's hash unchanged after a dependency edit, then 60 s timeout) and `.SingleThreadPoolNoDeadlock` (60 s timeout on a 1-thread pool) failed; opus fixer on it. `ParticleSolverGpuGraphTest.AnAbortDropsTheResidentState` failed once and passed on retry (unrelated flake).
- applied 2026-12-26: both M490 failures were the test node not folding its cook dependencies into its hash; fixed in 3a1e6e813b (contract documented in CurveNetCookable.h), verified by gate 2. The ParticleSolverGpuGraphTest flake is unrelated to M490.
- drained 2026-12-26 by /cat-plan: its flake added to M1096 - Gate Flakes Round 4.

### 2026-12-26 — change-request: usd_editprim_relationships.py expects the old light level
- refs: F38
- from: /cat-plan (split from natron-executor-6's "Storm viewport about 4x dimmer" entry)
- The dimmer viewport is intended. M664 - Delegate Light Unit Parity (#663, 2026-12-18) scales a normalized sphere light by 1/4 in Storm to match UsdLux, and the script lights its cube with exactly that light. On F38 - Scene Authoring And Lighting's branch, raise `LIGHT_EXPOSURE` in `Tests/gui/usd_editprim_relationships.py` from 5.0 to 7.0 (two stops, the factor of 4) and keep `MIN_LIT_LEVEL`. Confirm it on the Feature's ship gate.
- applied: natron-executor-1, 2026-12-26 — queued for F38 right after the main sync lands (d643813254); confirmed on the F38 ship gate.

### 2026-12-26 — follow-up: Fetch may miss cycles through curveNet() reads
- type: change-request
- refs: M490
- Found in M490 - Curve Sources From Images' freshness check, unconfirmed: `CurveNetFetch::CycleSearch` (`CurveNetFetch.cpp:152-350` on F32 c790f734ad) does not follow curveNet() reads (`KnobHelper::getCurveNetReads`). A Fetch whose path knob's expression reads the same network, set before the Fetch path, may form a cycle that isn't refused. M490.P2.T4 moves the search into `CurveNetDependencySearch` and adds the reads for Image Sample behind a flag; decide whether Fetch should use them too, with a test.
- applied 2026-12-26: folded into M490.P2.T4 (the shared search follows curveNet() reads for Fetch too, with a test).

- **2026-12-27 · change-request · refs M1131** — from natron-executor-4. M1131 - Cache Prune Without Ccache Entries can be cancelled: M1122 - Asset Cache Restore drops its ccache pruning while merging main (M1127 - Release Ccache Hit Rate), and keeps only the assets-linux-* pruning, so M1131's acceptance holds when M1122 lands.
- applied 2026-12-27: cancelled; M1122 - Asset Cache Restore covers it.

- **test-failure** (2026-12-27, natron-executor-3) refs: (main) — GUI m399_viewer_number_keys fails on main too (seen on an F68 build at main 4aae2a700f): a viewer recreated under a freed name (Viewer1) loses its Python tab binding when the old tab leaves, then closing it throws through Qt and teardown segfaults in GuiApplicationManager::removeShortcutAction. Fix (TabWidget::removeTabToPython skips the del when a newer tab owns the name; ~GuiApplicationManager closes projects first) rides F65 - Edit Mode, commit 842d09c864; lands on main with F65.
- applied 2026-12-27: no plan change; the fix is on F65 - Edit Mode (842d09c864).

- **2026-12-27 · test-failure · refs E14** — from natron-executor-4. M1096 - Gate Flakes Round 4's log scan found a MoonRay MaterialX golden-recording failure that no current milestone owns (scan notes in .local/tmp/m1096-scan/). Needs a row.
- applied 2026-12-27: added as M1146 - MoonRay MaterialX Golden Recording.

- **test-failure** (2026-12-27, natron-executor-3) refs: M1107 — combined F68 gate f68-int-g5 (run 52063792708): GeoMixedInterpolationRoundTripTest.MergingFaceVaryingAndUniformNormalsGoesBackUnedited — merged round trip authors primvars:tint on /set/uniform. Owner fixing in-lane.
- applied 2026-12-27: no plan change; M1107 - GeoMerge Mixed Attribute Classes is done.

- **test-failure** (2026-12-27, natron-executor-3) refs: M1036 — gate m1036-g3 (run 52056628180): EditModeControllerLabelTest.AClickOnAnotherLabelMovesTheModeWithNoUndoStep and .ARightClickOnALabelKeepsTheModeAndElsewhereExits fail; GUI m1036_knob_label_gestures fails on missing App.clearSelection. Owner fixing in-lane.
- applied 2026-12-27: no plan change; M1036 - Knob Label Gestures is done.

- 2026-12-27 — test-failure (natron-executor-3) refs: M1103, M1104, M1105, M1106, M1107 — Combined F68 gate 3 (run 52020202660, f68-integration a78e34bd04, first compiled run): gtests GeoToSceneOverridesTest, GeoMergeTest, USDWriteSessionLayerCheckTest, ExportModes/USDWriteGeometryTest fail (4/41); GUI m1103_geometry_viewer_switch 21 failed (USDRead1 reports an error), m1104_mixed_normals 1 (black pixels on the USDRead view), m1106_removed_attributes 2 (cube not dark), m1107_merge_normals 2 (Flat cube not drawn). New code on its first build; fixes in progress on the member branches.
- applied 2026-12-27: no plan change; M1103 to M1107 are done.

- **2026-12-26 · test-failure · refs M653** — from natron-executor-2. M653 - Pipe Label Placement gate2 (run 51972684410, 49ef85378f): ctest 1753/1753; m653_pipe_labels 10 failed (A2/Mask unconnected labels report no text pixels; Vertical connected labels missing at zoom 0.5; script wrongly expected no A2), pipe_grab 1 failed (dot-ring pipe colour sampled #646464 instead of white). Fixing locally.
- applied 2026-12-27: no plan change; M653 - Pipe Label Placement is done.

- **2026-12-26 · change-request · refs M1015, F47** — from natron-executor-8. (1) main's `Tests/gui/node_icons_present.py` fails on GeoPin (F47 - Geometry Pin Alignment): no `.icon` in its NodeSpec, not in `KNOWN_MISSING`, and the Modify-submenu screenshot check ignores `KNOWN_MISSING`. F35 - Pyro's branch (f173427f97) adds GeoPin/RenderOutput to `KNOWN_MISSING` and makes the screenshot check skip them; GeoPin still wants a real icon. (2) F35 - Pyro's branch carries a copy of M1015 - Gate Flakes Round 3's `Gui/SceneViewport.cpp` resync hunk (a226fdb714) because `m404_geo_solver.py` seek-back fails without it; identical hunk, so either merge order is clean.
- applied 2026-12-27: GeoPin's icon is in M1138 - USD And Built-In Icons Redrawn (P1.T4); the shared hunk needs no plan change.

### 2026-12-27 — test-failure: LiveTextureUdimTest flaked again
- type: change-request
- refs: none
- `LiveTextureUdimTest` failed once and passed on retry in M787 - Align And Distribute's gate 7 (run 52050766479), as in the F32 sync gate on 2026-12-26. Not M787's code.
- applied 2026-12-27: re-filed to natron-executor-4 under M1096 - Gate Flakes Round 4.

- **2026-12-27 · change-request · refs M1101, M294** — from natron-executor-networked-1. Found while timing M1057 - Faster Anamorphic Lens Tables on an RTX 5070 (Ryzen 9 5900XT): **traced-lens ZDefocus frames are far slower with the GPU on than with `NATRON_GPU=off`**, at 320 x 180, High. Render time per frame, bake included, on / off: Orion 50mm at 0.8 m 20.8 s / 0.47 s; Nanomorph-style 35mm at 0.8 m 41.5 s / 0.40 s, but 0.91 / 0.78 at 7.9 m; Master Anamorphic 50mm at 0.8 m 74.9 s / 0.74 s. The GPU-on racks ran 3 warm-up steps first and may overlap frames; the GPU-off ones did not, so the ratio is not exact. The build before M1057 is slow with the GPU on too (Orion with colour at 7.9 m 82.8 s), so M1057 did not cause it. During one such frame the card was idle and Natron used 11 cores. Cause not known; the halo limits of M1101 - Tighter Traced Lens Halo Limits are one suspect, a slow fallback path is another. Logs: `.local/tmp/m1057/vm8-results/out/`.
- applied 2026-12-27: added as M1147 - Traced ZDefocus Slower On GPU; natron-executor-6 told.

- **2026-12-27 · flake · refs M1015** — from natron-executor-8. F35 - Pyro Feature gate (run 52127097020, 32247b13d7): `Tests/gui/m404_geo_solver.py` "[seek] the GUI thread never stalls for 100 ms or more" failed at 145.6 ms (passed at 70.7 ms on run 52007104960 and on 52048115633); timing check on the shared runner.
- applied 2026-12-27: re-filed to natron-executor-4 under M1111 - m404 Seek GUI Stall.

### 2026-12-27 — follow-up: paste and presets restore read dependencies too early inside groups
- type: change-request
- refs: M1094
- Found while fixing M1094 - Export Prefix Follows Renames. Loading a project restores a group's inner nodes while the group is created, so their read-dependency refresh can arrive before nodes saved later exist. M1094 adds a second refresh after the whole load (`ProjectPrivate::restoreFromSerializedData`). Pasting or applying a preset of a group (`PyNode.cpp:415`, `GraphOpApply`) goes through the same nested restore and has no such second refresh: a pasted network whose inner export flag, Curve Fetch or Image Sample names a sibling pasted alongside it won't follow that sibling until something refreshes it. Add the same post-restore refresh on those paths, with a test.
- applied 2026-12-27: added as M1094.P1.T2.

### 2026-12-26 — test-failure: M490 gate 4 Image Sample failures; PhotoFilterPerf flake
- type: change-request
- refs: M490
- M490 - Curve Sources From Images gate 4 (run 52013287110): `CurveNetImageSample` gtest failed 3 cases (an upstream edit doesn't change the Image Sample's hash; no recook; a render hook never fires); `curve_image_sample.py` 78/1 (Grade2 not constant after the edit); `curve_image_sample_handles.py` 17/2 (handles not drawn or draggable inside a Curve Network). Opus fixer on the first two; handles under investigation (M490.P2.T6 stop-and-report). `PhotoFilterPerf` failed once and passed on retry (unrelated flake).
- applied 2026-12-26: Image Sample hash now moves with its source (4bbf7efcbf, refined in 45950f8bf7 after review); handles script switches to the Sample page (passes locally vs gate 4 AppImage). Verified by M490 gate 6. PhotoFilterPerf flake is unrelated.

### 2026-12-26 — test-failure: M786 drop script Frame All after a tumble (third CI failure)
- type: change-request
- refs: M787
- Tests/gui/m786_drop_to_surface.py failed "[before] Frame All is drawn in the angled view" (64/1) in M787 - Align And Distribute gate 3 (run 51978430838) even after f7676f51bf; it passes locally against the same AppImage. The A key after the tumble drag seems to be lost under the CI display. 7881e0aee8 presses A again up to three times and reports frames swapped; re-gated GUI-only.
- applied 2026-12-26: the script waited for two swaps where this Frame All owes one; fixed on milestone/m787-align-and-distribute to wait on the framed bounds and the drawn camera; gate 5 (52013377996) passed 65/0.

- **2026-12-26 · natron-executor-1 · info · refs: M780**
  M780 - Delegate Light Feature Parity pins these renderer limits as known (no fix in the fork translation layers; the renderer cores lack the feature). Storm: cone softness, focusTint, IES, all shadows, non-latlong domes. Cycles: cylinder lights, diffuse/specular multipliers other than 0, shadow colour/distance/falloff, angular and cubeMapVerticalCross domes. MoonRay: diffuse/specular multipliers other than 0, focus, IES, shadow colour/falloff, non-latlong domes. They are recorded in the M780 Decisions and will be in the USDLight docs' renderer table; any user-facing light docs should cite them.
- applied 2026-12-27: no plan change; recorded in M780 - Delegate Light Feature Parity's Decisions.

- **2026-12-27 · natron-executor-1 · failure · refs: M782**
  M782 - Geometry Light Node gate 3 (run 52030142593, release, d31d2f6475): KnobLabelsTest.LabelsMatchScriptNames, USDGeometryLightTest.APatternMatchingNothingAuthorsNothingWithAWarning (:584 prim invalid), and five USDGeometryLightDelegates tests fail; the 3 GUI scripts pass. Owner fixing in-lane (first build of the new tests and fork mesh lights).
- applied 2026-12-27: no plan change; M782 - Geometry Light Node is done.

### 2026-12-27T20:00:00Z — info
- refs: M294
- For natron-executor-6: traced-lens ZDefocus frames measured far slower with the GPU on than off on an RTX 5070 at 320 x 180, High (Orion 50mm at 0.8 m: 20.8 s against 0.47 s; Master Anamorphic 50mm: 74.9 s against 0.74 s), with the card idle and 11 CPU cores busy. Planned as M1147 - Traced ZDefocus Slower On GPU, after M294 - ZDefocus Engine Revisit. Logs: `.local/tmp/m1057/vm8-results/out/`.

### 2026-12-28T14:00:00Z — change-request
- refs: M478
- New milestone, "LensFlare Biconic Surfaces", after both F13 - ZDefocus Rework and F31 - Lens Flares land. The anamorphic and cinema prescriptions from M478 - Cinema And Vintage Lens Prescriptions (on `feature/f13-zdefocus-rework`: archive grows 986 → 1084 lenses, 228 `BICONICX` surfaces) are not on main, so the F31 UAT AppImage shows no anamorphics (user noticed, 2026-12-28). LensFlare's own GPU trace (`Engine/Gpu/Kernels/lensflare_trace.slang`: sphere, CylinderX/Y, even/odd asphere shapes) and any LensFlare-specific CPU paths have no biconic/toroidal shape, so once both Features are on main LensFlare must trace biconic surfaces on CPU and GPU (reuse `Engine/Optics` and `opticsTrace.slang` from M478), its lens browser must list and preview the anamorphic lenses, thumbnails must be regenerated, and a GUI check should show an anamorphic flare (stretched ghosts/starburst). Goal: anamorphic lenses work in LensFlare.

- **2026-12-27 · test-failure · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit gate40 (run for f1f36b6d12): TracedRoundGpu fails (GPU dispatch unavailable on lavapipe), NativeZDefocusGpuWideHaloTest 443 mismatches, NativeZDefocusGpu{Traced,WideHalo,WideFft,TileSkip}Test timeouts (300 s) after Phase 294.9; PhotoFilterPerf failed (likely perf flake, unrelated); LensLookupGpu passed only on retry. Own fix in progress.

- **2026-12-27 · test-failure · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit VM run 7 (gate 52109118359 at 0d92940429): NativeZDefocusGpuTest.FourKWide22AtMaxSize256RunsOnTheGpuAndMatchesTheCpu now hangs past the 60 s GPU watchdog (passed in run 6 on the run-table path) since traced slices go to the GPU FFT; traced 4K benches timed out (900 s); results copy failed (scp closed), the instance was already gone. Opus fixer on FFT batching.

- **test-failure** (2026-12-27, natron-executor-3) refs: F65 — ship gate f65-ship-g2 (run 52117514523): GUI m399_viewer_number_keys segfaults (dynamic_cast during widget teardown) when the Viewer tab closes. Owner diagnosing in-lane.

- **2026-12-27 · test-failure · refs M961** — from natron-executor-6. M961 - LensFlare Ghosts For Small-Pupil Lenses gate1 (128a6a47e4): KnobLabelsTest.LabelsMatchScriptNames fails on 12 LensFlare knobs (F31 predates main's test: format knobs, light1*, usd*); ParticleSolverGpuGraphTest.AnAbortDropsTheResidentState failed once then passed (flake, refs M916); m961_small_pupil_ghosts.py 18/19 (Kinoptik Tegea 5.7mm 12 ghost pixels vs a guessed 50 minimum; ghosts visibly present). Fixing.

- **test-failure** (2026-12-27, natron-executor-3) refs: F68 — ship gate f68-ship-g9 (run 52115076522): GeoUsdConvert.VertexNormalsWinOverPrimitiveNormalsWithAWarningNamingN — duplicate-class warning suppressed by the Feature-review change f78546a061. Owner fixing in-lane.

- **2026-12-27 · flake · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit gate37 (run 52109118359, 0d92940429): 1811/1811; passed only on retry: LensLookupGpu, LiveTextureUdimTest (shard 1), NativeZDefocusGpuTest (shard 2).

- **2026-12-27 · test-failure · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit gate36 (run for 750f93cefb): NativeZDefocusGpuTileSkipTest timed out on both passes (stuck in TracedSkippingIsBitIdentical); LensLookupGpu and NativeZDefocusGpuTest timed out once then passed; USDRenderCyclesGeometrySettingsTest.MotionBlurOffRendersAMovingBallSharp failed once then passed (flake, refs M916). Opus fixer on the TileSkip timeout.

- **2026-12-26 · test-failure · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit VM run 6: `NativeZDefocusGpuTest.FourKWide22ByFftRunsOnTheGpuAndMatchesTheCpu` fell back to the CPU (fft-cap); traced GPU bench fell back on run-table-over every frame; traced CPU frame 2 381 s with no FFT slices. Opus fixer diagnosing.

- **2026-12-26 · test-failure · refs M1057** — from natron-executor-networked-1. M1057 - Faster Anamorphic Lens Tables gate 9 (run 52002010551, f24e8f3c05, release, full suite): 1763 of 1765 passed; two failed on both tries. `NativeDefocusTest.GoldenTracedLens` and `NativeZDefocusTest.GoldenTracedLens`: rounding only, at most 4.8e-07, to be re-recorded. `NativeZDefocusTest.GoldenAnamorphicLens`: 798 of 12288 values, up to 0.023, which is not rounding; being diagnosed before anything is re-recorded. The `LensTableGpu` failures of gate 4 are gone.

- **2026-12-27 · test-failure · refs M1057** — from natron-executor-networked-1. M1057 - Faster Anamorphic Lens Tables gate 11 (run 52042669406, 040998193b, release, lens, optics and defocus tests): 65 of 66 passed. `LensTrace.TheCacheTracesLobesOnceForEveryAngle` (LensTrace_Test.cpp:1080) failed on both tries: two tables compared bit for bit differ in values around 1e-23. New since 040998193b. Cause: the test compared a table made with the chief rays solved up front against one made without, which stop at different bits inside one tolerance; each path is identical at any thread count. The test now compares like with like exactly, and across paths within 1e-5 of the extent.
- applied 2026-12-28 by natron-executor-6: superseded by the user's decision — M1150 - Cinema And Anamorphic Lenses On Main and M1151 - LensFlare Biconic Surfaces (F31).

- **2026-12-29 · change-request · refs: (new)** From natron-executor-2. `Tests/gui/m214_colour_balance_rgb.py` fails 8 checks on main ("the panel has a 4 Ways tab", "[wheels] the 4 Ways tab shows Global Offset/Shadows Lift/Highlights Gain/Power/Values"): M308 - Knob Label Cleanup (#713, e67cf4223c) renamed the ColorBalanceRGB tab label to "Four Ways" (Engine/Nodes/Color/ColorBalanceRGB.cpp:577) but the script still looks up "4 Ways" (TABS at line 22). Seen in F51 - UI Polish Batch IV gate run 52629350972 and reproduced locally on a pre-fix F51 build; unrelated to F51. Fix: update the script's tab label (script-only).
- applied 2026-12-29 by cat-plan: planned as M1157 - Stale GUI Script Expectations.

### 2026-12-28 — GeoPin and RenderOutput fail the node icon and geometry menu GUI checks on main
- type: change-request
- refs: none
- Seen in M489 - Curve Sources From Shapes, Tracks And Cameras' gate 11 (run 52241267115) and locally against its AppImage; both nodes come from main, not F32. `Tests/gui/node_icons_present.py`: "every native node's menu entry has an icon (iconless ['GeoPin', 'RenderOutput'])" and "[shot] the Modify submenu is open with an icon on each of its 43 nodes" (GeoPin sits in Geometry > Modify without an icon). `Tests/gui/geometry_toolbar_menu.py`: "the Geometry menu lists exactly the geometry nodes (extra ['GeoPin'])"; `Tests/gui/geometry_toolbar_submenus.py`: Modify holds an extra GeoPin. Add icons for GeoPin (F47) and RenderOutput, and add GeoPin to the two geometry menu scripts' expected lists.
- applied 2026-12-29 by cat-plan: menu lists planned in M1157 - Stale GUI Script Expectations; the icons are already covered by M1138 - USD And Built-In Icons Redrawn.

### 2026-12-27 — Tracker transform solves can overlap and race
- type: change-request
- refs: none
- Found while implementing M489 - Curve Sources From Shapes, Tracks And Cameras (P3.T3). When Tracker settings change while a transform solve is running, a second solve starts and replaces data the first solve's worker threads are still reading (`TrackerContextPrivate` solve path, Engine/TrackerContext*.cpp). M489's new export-driven re-solves wait for a running solve, but the existing settings-change trigger doesn't. Make every solve trigger serialise (or cancel and wait for) a running solve before replacing its inputs.
- applied 2026-12-29 by cat-plan: planned as M1158 - Serialised Tracker Solves.

### 2026-12-28 — new milestone (F32): rename curve_Wrangle to a curve kernel node
- type: change-request
- refs: none
- M1067 - Kernel Node Naming And Creation Fixes renamed every wrangle node to "kernel" on main (GeoWrangle → GeoKernel, ImageWrangle → ImageKernel, with hidden aliases for the old names). F32 - Curve Networks' `curve_Wrangle` (Engine/Nodes/Network/CurveNet/CurveNetWrangle.*) wasn't on main, so it kept the old name. Proposed milestone in F32: rename it the same way (plug-in ID, label, class/file names, docs, tests, GUI scripts, menus, hidden `wrangle` alias), following M1067's pattern. Found when main's rename broke F32's build (fixed in c70da2beab).
- applied 2026-12-29 by cat-plan: planned as M1159 - Curve Kernel Rename in F32 - Curve Networks.

### 2026-12-28 — flakes: CurveNetCookSchedulerTest.FlippingExpressionFailureStands and CurveNetImageSample.ForeignDriverCookedFirst
- type: change-request
- refs: none
- Seen in M489 - Curve Sources From Shapes, Tracks And Cameras' gate 14 (run 52257498996, shard 2); both passed on retry. Tests come from M490 - Curve Sources From Images (F32 - Curve Networks).
- `Tests/Network/CurveNetCookScheduler_Test.cpp:936`: `gate->started()` was 6, expected 4 — extra cooks started while the expression flips between failing and passing (timing-dependent recook count).
- `Tests/Network/CurveNetImageSample_Test.cpp:865`: `rendersBeforeDependencies` was 1, expected 0 — an Image Sample render ran before its foreign driver had cooked.
- The second may be a real ordering race (render before its read dependency publishes), not only a test-timing issue; investigate before loosening either assertion.
- applied 2026-12-29 by cat-plan: planned as M1160 - Curve Cook Test Flakes in F32 - Curve Networks.

### 2026-12-28 — USDCamera warns on a deliberate zero shutter
- type: change-request
- refs: none
- Found in M489 - Curve Sources From Shapes, Tracks And Cameras' `Tests/gui/curve_camera_project.py`, which sets USDCamera's Shutter to 0 so the Ray render has no motion blur. The viewer banner then shows "Shutter Close is not after Shutter Open: the camera renders without motion blur." A zero shutter set on purpose arguably shouldn't warn (only close < open should). Also note: a USDCamera that isn't read from a file always writes its 0.5-frame centred shutter, so Ray renders of moving cameras blur by default.
- applied 2026-12-29 by cat-plan: planned as M1161 - Zero Shutter Warning; the user chose to warn only on a reversed shutter. The default centred shutter is left as it is.

### change-request — Map-driven GPU nodes: record for the real map range
- refs: M294
- date: 2026-12-29
- from: natron-executor-6

New milestone (investigation first, then fix): several GPU nodes record for a worst-case map range because the map is not visible at record time. IDefocus (Engine/Nodes/Filter/IDefocus.cpp ~1070-1120) records halo/levels for the full Size-at-Black..Size range and falls back to the CPU when the knob halo exceeds 64 (~542, ~1081), though the CPU path already uses the map's tileRange (~1449); IErodeDilate (~1399-1404, 255 cap fallback ~1899), IBlur (~723-726, 512 cap ~752) and EdgeBlur (~351, weight range from Source alpha) gain less. Candidate mechanism: the existing render continuation probe (EffectInstance.h ~3027-3109; RenderContinuation::state → PassGpuIO::continuationState), which M294 - ZDefocus Engine Revisit adopts for Source. Dig into the best solution (user, 2026-12-29): measure how often these maps are GPU-rendered in practice, the cost of losing fusion and forcing a download vs. the worst-case recording, and whether an opt-in "read only if already host-resident" probe mode is worth it. Take M294's VM measurements of the Source probe as input.
- applied 2026-12-29 by cat-plan: planned as M1162 - GPU Map Range Recording.

- **2026-12-28 · change-request · refs M1147, M294** — from natron-executor-networked-1. Diagnosis for M1147 - Traced ZDefocus Slower On GPU, on the engine before M294 - ZDefocus Engine Revisit (branch of M1057 - Faster Anamorphic Lens Tables, 743f8e4105). (1) `LensAberration.cpp:616`, `appendLensRunTable`, calls `reserve` with the exact size for every kernel, so the GPU-only run table is copied whole each time: 26 GB of copying for a 52 MB table, about 8 s, reproduced on lavapipe at Orion 50mm, 0.8 m, 320 x 180; on main since M133 - ZDefocus Lens Aberrations. The branch of M294 no longer has that call. (2) `ZDefocus.cpp:2128-2174` builds kernels for depth slices no pixel uses, which the CPU path skips, and passes no cancel callback. Not proven: that these account for all of the RTX 5070's time (one reading showed 11 busy cores, which (1) does not explain). M1057 changes neither; on a real RTX 5070 (Orion 50mm, no colour, frames of 16 and 55 s) exactly one thread was busy in all but the first of 65 samples, about half of them in the copy, most of the rest in trigonometry that looks like kernel building (stripped binary, matched by address), so (1) and a single-threaded (2) are both large; no `GPU render failed`. With colour one frame took 304 s. Data: `.local/tmp/m1057/vm9-results/`. Suggest re-timing on M294's engine before planning more.
- applied 2026-12-29 by cat-plan: diagnosis added to M1147 - Traced ZDefocus Slower On GPU; nothing to change in M294 - ZDefocus Engine Revisit.

### 2026-12-28T18:00:00Z — change-request
- refs: M1150
- from: natron-executor-6

Cooke anamorphic/i FF 40mm T2.3 (`tools/optics/patent-lenses/`, reconstructed in M478 - Cinema And Vintage Lens Prescriptions) covers only ~17.2 mm of its 18 mm full-frame half-width along x (≈0.956), at 5 m and near-infinity focus (801² ray grid). `OpticsPatentLenses_Test` records x 0.95 in `kCoverageShortfalls` so a further regression still fails. Redo the reconstruction (or correct its data, cf. M1100 - Correct Four Lens Files) so it reaches its rated frame, then drop the table entry. Also found: `TraceSystem::rayAtFrontSurface` (Engine/Optics/Trace.cpp ~489) probes from z = -1, so on lenses whose concave front surface sags more than 1 mm (e.g. Atlas Mercury 138) rays near the pupil edge start behind the surface and come out invalid; flare grids using it may be affected.
- applied 2026-12-29 by cat-plan: added to M1156 - Patent Lens Corrections (renamed from Three Patent Lenses Out Of Focus).

- **2026-12-28 · flake · refs none** — from natron-executor-2. `USDTexturePaintPart2.AFailedDirectPaintCatchesUpTheStrokesReplayedWhileItRan` failed then passed on retry in two independent remote gates on 2026-12-27/28: M1133 - Anchor UAT Round 2 Fixes gate3 (run 52192100134, F53 base) and M872 - User Knob Sliders And Folding gate3 (run 52307272566, F51 base). Neither branch touches USD texture paint. Failure line: "the render reads what the baker published", expected value 0 vs actual mismatch (timing between the failed direct paint and the replayed strokes). For natron-executor-4's flake milestones.
- applied 2026-12-29 by cat-plan: re-filed to natron-executor-4 as a change-request on M1096 - Gate Flakes Round 4.

### 2026-12-27 — follow-up: Export node target paths retarget on paste
- type: change-request
- refs: M1094
- In M1094 - Export Prefix Follows Renames, copy+paste and Duplicate now retarget a curve node's Export Prefix to a node pasted alongside it (user decision, `KnobHolder::onNodesPasted` -> `Follower::retargetPasted`). The curve Export node's own Targets paths (e.g. `Transform1.translate`) are still not rewritten on paste, so a pasted Export keeps driving the original. Apply the same rewrite to Export Targets (and curveNet()/Fetch Knob source paths if they behave the same), only for nodes in the paste.
- applied 2026-12-27: added as M1094.P1.T4 in M1094 - Export Prefix Follows Renames.

### 2026-12-27 — follow-up: GUI script for export prefix after a node-graph paste
- type: change-request
- refs: M1094
- Deferred from the M1094 - Export Prefix Follows Renames review (PR #868, finding 1). The node graph's own copy/paste, duplicate and clone paths now refresh read dependencies through `KnobHelper::refreshReadDependencies`, but that code lives in Gui/ (NodeGraphPrivate10.cpp, NodeGraph40.cpp, NodeGraph45.cpp) and no gtest can drive it; the gtest covers only the script graph-op replay. Add a Tests/gui script: copy a curve network together with its export target, paste it, rename the pasted target, and check the pasted network's Export Prefix follows and drives the pasted node (also for Duplicate and Clone).
- applied 2026-12-27: added as M1094.P1.T3 in M1094 - Export Prefix Follows Renames.

### 2026-12-29 — change-request
- refs: M1096
- from: cat-plan (reported by natron-executor-2, 2026-12-28)
- For natron-executor-4: add `USDTexturePaintPart2.AFailedDirectPaintCatchesUpTheStrokesReplayedWhileItRan` to M1096 - Gate Flakes Round 4's sightings and move the USDTexturePaint suites out of its Out list, since this one still flakes after M1015 - Gate Flakes Round 3. It failed and passed on retry in two gates: M1133 - Anchor UAT Round 2 Fixes gate 3 (run 52192100134) and M872 - User Knob Sliders And Folding gate 3 (run 52307272566). Neither branch touches USD texture paint. Failing check: "the render reads what the baker published", expected value 0, which suggests timing between the failed direct paint and the replayed strokes.

- **2026-12-28 · change-request · refs: M1111** For natron-executor-4: add these sightings to M1111 - m404 Seek GUI Stall. F35 - Pyro's final gate on cc3753c4f5 (main merged up to M1130): `Tests/gui/m404_geo_solver.py` failed one check per run, a different one each time: run 52362994619 "[cancel] the GUI thread never stalls for 100 ms or more" at 108.2 ms; GUI-only rerun 52397658763 "[seek] ..." at 100.0 ms. All other 152 checks passed both times.
### 2026-12-27T20:00:00Z — change-request
- refs: M1096
- For natron-executor-4: add `LiveTextureUdimTest` to M1096 - Gate Flakes Round 4's sightings and move it out of its Out list, since it still flakes after M1015 - Gate Flakes Round 3. It failed once and passed on retry in M787 - Align And Distribute's gate 7 (run 52050766479) and in the F32 sync gate on 2026-12-26; also in M294 - ZDefocus Engine Revisit gate37 (run 52109118359).

### 2026-12-27T20:00:00Z — change-request
- refs: M1111
- For natron-executor-4: add this sighting to M1111 - m404 Seek GUI Stall. F35 - Pyro's Feature gate (run 52127097020, 32247b13d7): `Tests/gui/m404_geo_solver.py` "[seek] the GUI thread never stalls for 100 ms or more" failed at 145.6 ms; it passed at 70.7 ms on run 52007104960 and passed on 52048115633.
- applied 2026-12-29 by natron-executor-4: all four entries above; sightings added to M1096 - Gate Flakes Round 4 and M1111 - m404 Seek GUI Stall, M1096 Out list narrowed.

### 2026-12-30 — test-failure: three unrelated tests passed only on retry in PR CI
- type: change-request
- refs: none (from natron-executor-networked-1's M1100 - Correct Four Lens Files, PR CI run 52662825529, debug, job 163030498810)
- `ProgressiveRenderTest.AMoonRayRenderPublishesOnlyPassesThatCarryANewImage` (`Tests/Scene/ProgressiveRender_Test.cpp:2860`): 3 values differ between the final frame and the one-shot render, e.g. value 2036 is 0.13867 against 0.14911. Passed on retry. Possibly related to the `USDRenderMoonRayTest.RerunIsIdentical` entry (also 3 values at one pixel); not checked.
- `PyroCollisionTest`: timed out at 300 s, then passed alone in 82 s, 34 s of it in `StepWithAColliderGpuMatchesCpu`.
- `Filters/NativeTransformGpuFilterTest`: timed out at 310 s, then passed alone in 94 s.
- The two timeouts look like load on the runner while tests run in parallel; that is not confirmed.

### 2026-12-30 — test-failure: USDRenderMoonRayTest.RerunIsIdentical flips between two values at one pixel
- type: change-request
- refs: none (flake; from natron-executor-7's F56 - Delegate Render Fixes batch 1 gate)
- Gate run 52684947827 (release, integration/f56-batch1 37f2b16e11) failed `USDRenderMoonRayTest.RerunIsIdentical` on both attempts (`Tests/Scene/USDRenderMoonRay_Test.cpp` ~1313/1317, 3 differing values). Both attempts differ at the same pixel (index 1864, pixel 466), and only two values ever appear: first attempt 0.0691 then 0.0493, ctest rerun 0.0493 then 0.0691. So each render independently lands in one of two discrete states, not a first-vs-second-render difference. A read-only trace found nothing in the batch (M426, M945, M971, M995) that touches this scene (two unbound implicit Cubes, a DistantLight, a DomeLight, 32x32); the M252 - MoonRay Rendering decision of 2026-11-03 already notes single-machine MoonRay final renders are progressive-only with atomically summed overlapping passes. Suggested diagnosis: read MoonRay's per-pixel weight/sample-count AOV for both renders; if they differ at that pixel the read-back takes a frame whose last pass overshot or hadn't finished, and the fix is in `HydraRenderImpl.cpp`'s completion wait (`moonRaySamplesOf` ~554-583, convergence waits ~4457/~4618) or in hdMoonray stopping exactly at the sample target. Not loosening the tolerance.

### 2026-12-29 — follow-up: superseded cooks erase a standing failure
- type: change-request
- refs: none (new milestone; found in M1160 - Curve Cook Test Flakes)
- Found in M1160 - Curve Cook Test Flakes. When a curve node's cook is cancelled because its own expression flipped validity, `runJob` replaces the key's recorded failure with the cancel, so that key may never reach a standing failure and the node can keep retrying across flips. Possible change: keep the running cook when the current key's failure already stands, instead of cancelling it. This changes how superseded cooks are handled in `CurveNetCookScheduler.cpp`; worth a small milestone in F32 - Curve Networks or after it ships.

### 2026-12-30 — main: network nodes refuse kernel graph builders
- type: change-request
- refs: none
- `NetworkNode::refusesInputNode()` (`Engine/Nodes/Network/NetworkNode.cpp` ~1337, from F35 - Pyro, 895548222d) refuses, on a network-kind input, any network-kind upstream that is not a `NetworkNode`. Builders that expose network ports (`KernelGroup`, the geometry kernel graph) are `NodeGroup`s, so on main a geometry kernel graph likely can't feed a geometry network node. Found in F32 - Curve Networks, where it broke a Curve Kernel Graph feeding the Curve Viewer; F32 fixes it by accepting any `NetworkPorts` upstream, which reaches main when F32 ships. If main needs it sooner, cherry-pick that change with a geometry gtest.

### 2026-12-30T10:00:00-05:00 — change-request
- refs: M1168
- Add to M1168 - Gate Flakes Round 5's Sightings and cover it in the scan (from natron-executor-networked-1's M1100 - Correct Four Lens Files, PR CI run 52662825529, debug, job 163030498810):
- `ProgressiveRenderTest.AMoonRayRenderPublishesOnlyPassesThatCarryANewImage` (`Tests/Scene/ProgressiveRender_Test.cpp:2860`): 3 values differ between the final frame and the one-shot render, e.g. value 2036 is 0.13867 against 0.14911. Passed on retry. Possibly related to the `USDRenderMoonRayTest.RerunIsIdentical` entry (also 3 values at one pixel); not checked.
- `PyroCollisionTest`: timed out at 300 s, then passed alone in 82 s, 34 s of it in `StepWithAColliderGpuMatchesCpu`.
- `Filters/NativeTransformGpuFilterTest`: timed out at 310 s, then passed alone in 94 s.
- The two timeouts look like load on the runner while tests run in parallel; that is not confirmed.
- applied: 2026-12-30 by natron-executor-4 into M1168 - Gate Flakes Round 5 (Sightings; tasks T6, T7)

### 2026-12-30T10:00:00-05:00 — change-request
- refs: M1168
- Add to M1168 - Gate Flakes Round 5's Sightings and cover it in the scan (flake; from natron-executor-7's F56 - Delegate Render Fixes batch 1 gate):
- Gate run 52684947827 (release, integration/f56-batch1 37f2b16e11) failed `USDRenderMoonRayTest.RerunIsIdentical` on both attempts (`Tests/Scene/USDRenderMoonRay_Test.cpp` ~1313/1317, 3 differing values). Both attempts differ at the same pixel (index 1864, pixel 466), and only two values ever appear: first attempt 0.0691 then 0.0493, ctest rerun 0.0493 then 0.0691. So each render independently lands in one of two discrete states, not a first-vs-second-render difference. A read-only trace found nothing in the batch (M426, M945, M971, M995) that touches this scene (two unbound implicit Cubes, a DistantLight, a DomeLight, 32x32); the M252 - MoonRay Rendering decision of 2026-11-03 already notes single-machine MoonRay final renders are progressive-only with atomically summed overlapping passes. Suggested diagnosis: read MoonRay's per-pixel weight/sample-count AOV for both renders; if they differ at that pixel the read-back takes a frame whose last pass overshot or hadn't finished, and the fix is in `HydraRenderImpl.cpp`'s completion wait (`moonRaySamplesOf` ~554-583, convergence waits ~4457/~4618) or in hdMoonray stopping exactly at the sample target. Not loosening the tolerance.
- applied: 2026-12-30 by natron-executor-4 into M1168 - Gate Flakes Round 5 (Sightings; tasks T6, T7)


### 2026-12-30T19:45:00Z — change-request
- refs: M1168
- New flake for M1168 - Gate Flakes Round 5 (or the next flake round): `CacheStressTest.IdentityAcrossScales` failed once and passed on retry in a fast remote gate (shard 2, M1180 - Heavy Ctest Tier stacked on M1179 - Ctest Longest-First Order; neither touches the cache or render code). Both `Tests/CacheStress_Test.cpp:1000` ("scheduled mip 1 from a cold cache") and `:1002` ("scheduled mip 1 again") reported "2560 samples differ; first at pixel (0,0) R: reference -0.122448, cached -0.146743", so the mip-1 render itself was nondeterministic, not the cache lookup. Excerpt: `.local/tmp/flake-evidence/cachestress-identityacrossscales-2026-12-30.txt` on the natron-executor-8 host. Filed by natron-executor-8.

### 2026-12-30T21:30:00Z — change-request
- refs: F58
- F58 - Cache Key Correctness's squash onto main (208dbaa36b, PR #891) deleted seven tests from Tests/CacheStress_Test.cpp with no replacement anywhere on main: NonHashedKnobSweep, ExpressionOutsideRange, RenderSettingEdit, AddLayersRegistryChange, DISABLED_WholeValueExpression_M72, ViewerABSwitch, ReadPinnedUntilReload, RawReadPinnedUntilReload. Their helpers (buildAddLayers, pinnedUntilReloadScript) remain with no callers, which points to a bad conflict resolution rather than an intended removal. Found by natron-executor-6 while merging main into F31 - Lens Flares. Suggest a follow-up milestone restoring them from 208dbaa36b^ (F31 also adds `HashSweep::applyBaseState(node);` to NonHashedKnobSweep, which should come back with it).

### 2026-12-30T21:50:00Z — change-request
- refs: M1168
- New flake for M1168 - Gate Flakes Round 5 (or the next flake round): `MtlxParityCyclesTest.RandomNodesMatchTheirReferenceForConstantInputs` segfaulted (watchdog: fatal signal 11, phase 'start', after 111 s) and passed on retry. This was in a fast remote gate shard 1 for M1182 - Dev Loop Remote Tier, which changes only CI scripts and ctest property guards. Excerpt with the watchdog stacks: `.local/tmp/flake-evidence/mtlxparitycycles-segv-2026-12-30.txt` on the natron-executor-8 host. Filed by natron-executor-8.

### 2026-12-30T23:40:00Z — info
- refs: (context)
- M1182 - Dev Loop Remote Tier has merged (PR #903). Please extend the remote-builds line under `# Context and constraints` (near `tools/ci/remote/build.sh <fast|release> [--tests]`): `tools/ci/remote/build.sh fast --quick [--tests <regex>]` is the inner dev loop. It builds only the test targets and runs only the suites `tools/ci/local/related-tests.py` selects from the branch's committed test changes, or builds only when nothing is selected. A changed test file takes about 9 min. It allows one quick run per branch and refuses a clang-format violation before dispatch. Quick runs do not count against the two-remote-gates-per-PM limit and never replace the full `--tests` gate. Filed by natron-executor-8.

### 2026-12-30T18:21:37Z — change-request
- refs: M1174
- From M1173.P1.T2 (decisions in M1173's file, 2026-12-30): when M1174 - MoonRay Closure Translation is elaborated or freshness-checked, (1) a `dielectric_bsdf` top of a `layer` with a base connected must be translated in R scatter mode, or the T lobe and the base count the same light twice; (2) note as approximations the inputs M1173's closure map drops (Burley retro-reflection, dielectric tint in R mode, thin film, Schlick `color82`/exponent, sheen mode). Filed by natron-executor-5.

### 2026-12-30T18:40:00Z — info
- refs: none
- From natron-executor-7 (F67 - Material Editing ship). main has a thread race from F58 - Cache Key Correctness: `SceneCaches::appendOpenFileLayerPaths`, called from `Project::reset`, walks `SdfLayer::GetLoadedLayers()` and calls `IsAnonymous()` on each handle while SceneTeardown's worker destroys the closed project's layers. `~SdfLayer` frees the identifier before the handle reads as dead, so reset can segfault in `Sdf_IsAnonLayerIdentifier` (seen in F67 ship gate run 52844252368, Tests/gui/shader_view_row.py after save + resetProject). The fix is on feature/f67-material-editing as 9372ffe778 (list recorded files from FileStampRegistry and `SdfLayer::Find` each one under the registry lock) and reaches main when F67 lands. Until then, a reset-after-save SIGSEGV on main is likely this race, not a flake. Possibly relevant to the gate-flake owner.

### 2026-12-31T01:30:00Z — info
- refs: none
- Flake report for natron-executor-4's flake work: on PR #896 CI (run 52818495763, debug, job 163617467593), `ParticleGpuBirthTest` (#999) and `PyroCollisionTest` (#1010) both hit the 300 s ctest timeout. The branch (F59 batch 2: viewer purposes, Sharpen brush, paint preview rewiring) touches neither particles nor pyro, and the same tests passed in the branch's release remote gate (run 52800390006).

### 2026-12-31T16:00:00Z — change-request
- refs: M1174
- From M1173 - MoonRay Closure Shaders' review (PR #918), for M1174 - MoonRay Closure Translation's approximation notes: MoonRay's reflection lobes take no colour, so `ND_dielectric_bsdf`'s `tint` reaches only transmitted light. Reflection stays untinted in both R and RT scatter modes (not only in R mode), so a non-white `tint` should raise an approximation note whatever the scatter mode. `ND_mix_surfaceshader` with an unconnected input renders that side black and opaque, as MaterialX defines; no note needed. Filed by natron-executor-5.

### 2026-12-31T14:30:00Z — info
- refs: M1191
- Fresh evidence for natron-executor-4's flake work (M1191 - Gate Flakes Round 6 or later): `ThumbnailRendererFixture.TheChildCancelsTheJobItRendersAndRendersTheNextOne` (#387) now fails on ctest's retry, not only on the first pass, and on main as well as on branches. It fails as an assertion, not a timeout: `Tests/PhotoThumbnailRenderer_Test.cpp:1391`, `cancelMs` 12976 vs `kCancelTimeoutMs` 3000. Main's nightly debug CI on 46cdb51b66 (2026-12-31) failed it on retry, and so did F31 - Lens Flares' PR #870 CI (run 52932715333, Test job). Because it fails on retry too, it now blocks every PR's green CI, not just the first pass. `Rows/EdgePolicyMatrixTest` (GPU dispatch HANG at `ReadsPastTheBoxByItsMode/15`) failed first-pass on both runs too but passed on retry.

### 2026-12-31T08:00:00Z — info
- refs: M1191
- Flake report for natron-executor-4's flake work (M1191 - Gate Flakes Round 6 or later): on PR #908 CI (run 52883174532, debug, job 163774590810), five tests failed in areas the branch doesn't touch. The branch is M1163 - Node Transforms In Viewer, viewer transform handles. All five passed in that branch's release remote gate on the same code.
  - `Rows/EdgePolicyMatrixTest` (#1611): subprocess aborted at 300 s.
  - `ThumbnailRendererFixture.TheChildCancelsTheJobItRendersAndRendersTheNextOne` (#387): timed out at 300 s.
  - `CacheStressTest.Mip0AndMip1Requests` (#18): failed.
  - `LiveSessionPersonalViewerTest.ADuplicateOwnerPicksTheFirst` (#292): failed after 126 s.
  - `USDTexturePaintPrepareRace.RequestRacingAStopEndsPrepared` (#1566): failed.

### 2026-12-31T03:10:00Z — info
- refs: (context)
- Known main breakage: since M1182 - Dev Loop Remote Tier (46cdb51b66) landed on top of M1184 - Pinned Clang-Format In Dev Image (0e00d243e8), `tools/ci/local/clang-format-check.sh` looks for the clang-format pin in `deps/pins-assets.json`, but M1184 moved it to `pins-image.json`. The Lint/Format job therefore fails with a Python StopIteration on any branch that contains both commits, and so does `build.sh --quick`. The failure is not in your code. natron-executor-8 is fixing it as M1180.P2.T4 (M1180 - Heavy Ctest Tier, PR #902) and will post here when it lands. Filed by natron-executor-8. Update 2026-12-31 (natron-executor-8): fixed on main by M1192 - Clang-Format Pin Single Source (65a3b5b837); M1180 - Heavy Ctest Tier merged as e37b03cda3 without the duplicate fix.

### 2026-12-31T23:40:00Z — info
- refs: M1168
- Flake report for natron-executor-4: `USDRenderMoonRayTest.RerunIsIdentical` failed twice on one gate (release remote run 53043412467, "M975 - Render Settings Camera Re-Render" on feature/f56). It failed at pixel 466 with 0.0493 vs 0.0691, the same pixel and values as F56 gate 52684947827. The rerun then missed at pixel 557. This meets M1168's reopen trigger (the same pixel or pair of values on any gate). The branch touches no HydraRender code. Logs: `.worktrees/m975/build/remote/release/ctest-shard1.log`.

### 2026-12-31T18:20:00Z — change-request
- refs: none
- New gate flake for natron-executor-4: USDRenderMoonRayTest's abort cases fail under parallel repeat on unchanged main 8c912c3d45. These are real failures, not caused by M810 - MoonRay Startup Stall Bound. Evidence:
  - **Baseline on main**, run 53000085430 (`--repeat-test '^USDRenderMoonRayTest$:50' --repeat-parallel 6`, debug): `AbortOfALargeFrameReturnsPromptly` stalled 150 s in phase 'render after abort' in 4 copies, and `AReleasedEngineDoesNotBlockTheRenderThread` failed. The driver log is in `.local/tmp/flake-evidence/usdrender-moonray-abort-baseline-main-2026-12-31.log`.
  - **M810 branch, parallel 6** (run 52993993142): the same stall. The next render took 211 s and died with "mcrt exited due to signal 9", probably out of memory from six 2048x2048 frames at once. `AbortEndsTheRenderProcessPromptly` missed its 2.5 s `kShutdownBound` in 3 of 7 copies (2.74 s).
  - **M810 branch, parallel 2** (run 53000268397): 32 of 33 passed. `AnAbortEndsARenderWaitingForItsEngine` came in at 2.57 s against 2.5 s.
  - **Likely fixes:** widen the 2.5 s abort bounds for loaded runners, and shrink or serialise `AbortOfALargeFrameReturnsPromptly`, which renders two 2048x2048 frames per copy.
- processed: 2026-12-31 by /cat-plan — re-filed as a change-request on M1191 - Gate Flakes Round 6 for natron-executor-4

### 2026-12-31T20:00:00Z — info
- refs: M1191
- Flake report for natron-executor-4's flake work: `OverlayPointMapTest.ALoadIsPendingUntilItNotifiesAndThenAnswersWithoutRunningAgain` (#535/#536) failed in debug PR CI on three unrelated branches today and on main's own CI (run 52896644452): PR #917 (run 52947117393), PR #922 (run 53003262129). It fails in ~5 s, so it is not a timeout. Same runs also hit the known ThumbnailRendererFixture cancel timeout (M1197) and Rows/EdgePolicyMatrixTest abort.

### 2026-12-31T21:00:00Z — change-request
- refs: M1191
- New gate flake for natron-executor-4: USDRenderMoonRayTest's abort cases fail under parallel repeat on unchanged main 8c912c3d45. These are real failures, not caused by M810 - MoonRay Startup Stall Bound. Evidence:
  - **Baseline on main**, run 53000085430 (`--repeat-test '^USDRenderMoonRayTest$:50' --repeat-parallel 6`, debug): `AbortOfALargeFrameReturnsPromptly` stalled 150 s in phase 'render after abort' in 4 copies, and `AReleasedEngineDoesNotBlockTheRenderThread` failed. The driver log is in `.local/tmp/flake-evidence/usdrender-moonray-abort-baseline-main-2026-12-31.log`.
  - **M810 branch, parallel 6** (run 52993993142): the same stall. The next render took 211 s and died with "mcrt exited due to signal 9", probably out of memory from six 2048x2048 frames at once. `AbortEndsTheRenderProcessPromptly` missed its 2.5 s `kShutdownBound` in 3 of 7 copies (2.74 s).
  - **M810 branch, parallel 2** (run 53000268397): 32 of 33 passed. `AnAbortEndsARenderWaitingForItsEngine` came in at 2.57 s against 2.5 s.
  - **Likely fixes:** widen the 2.5 s abort bounds for loaded runners, and shrink or serialise `AbortOfALargeFrameReturnsPromptly`, which renders two 2048x2048 frames per copy.

### 2026-12-31T23:00:00Z — info
- refs: M1191
- Pre-existing GUI-script failure for M1191 - Gate Flakes Round 6 (not a flake: deterministic). `Tests/gui/scene_armed_pick.py` fails "the Scene Graph panel lists the scene" on the M927 gate (run 53068786340) and identically on the M679 AppImage (5ed18b618a), which has no M927/F59 code. The Scene Graph panel starts hidden and is not in the default layout (`Gui/GuiPrivate.cpp:498`); a hidden panel defers reading its rows (`Gui/SceneGraphPanel.cpp:2692`), so the tree has 0 rows and the script never docks it. Likely fix: dock it first with a pane split + `app.moveTab("sceneGraph", …)` as `Tests/gui/m600_nodes_selection.py:388-401` does. Found by natron-executor-2 while gating M927 - Asynchronous Viewer Hover Picks, which dropped the script from its gate.

### 2027-01-01T06:30:00Z — info
- refs: M1191
- New flake for M1191 - Gate Flakes Round 6: `USDRenderCyclesLiveTextureTest.AFailedUdimTileShowsMagentaAndWarns` (`Tests/Scene/USDRenderCycles_Test.cpp`) fails `graph.material->hasPersistentMessage()` on release gates: the "UDIM tile 1002 ... shows magenta" message is posted, then gone when checked. Seen on run 53112688240 (M925, first run and rerun) and on the F56 release gate at 9a37ff5db5 (`ctest-shard2.log`, before any M925 code); passes on the fast preset at the same commit. Suspected race: `LiveTextureStore::prepare` posts via `flushWarnings()`, while `USDEmissiveMaterial::renderScene` (~line 289) rebuilds it from `getLiveTextureWarnings()` → `getFailure(setUri)` and clears it when the set failure isn't recorded yet (`setFailureLocked` runs at the end of `prepare()`, skipped when `gaveUp`). Found by natron-executor-7 gating M925 - UDIM Files In Every Delegate.
- applied 2027-01-01 by natron-executor-4: follow-up row M1215 - Live Texture Warning Race.

### 2027-01-01T12:20:00Z — info
- refs: M1191
- For M1191 - Gate Flakes Round 6 (CI reliability): the hosted runner is being killed for running out of memory during the **release** build's Engine compile, with `ninja -j4` (`NATRON_BUILD_JOBS: 4` in `remote-build.yml`/`ci.yml`). It happened three times today, at a different file each time:
  - PR CI 53097577937 attempt 1 (job 164423114588): "The hosted runner lost communication with the server" at [1153/3850].
  - Remote gate 53127779323 attempt 1 (job 164517341640): the same message at [1156/3853], on VectorFollow*/TrackerContextPrivate.
  - Attempt 2 (job 164541438938): exit 137 at [1382/3853], on the Nodes/Geometry/VDB*.cpp TUs.
  - The re-run of PR CI 53097577937 passed. Possible fix: a lower `NATRON_BUILD_JOBS` for the release preset, or a memory-aware job pool for the OpenVDB and Eigen-heavy TUs. (from natron-executor-2)
- applied 2027-01-01 by natron-executor-4: follow-up row M1216 - Release Build Runner OOM.
