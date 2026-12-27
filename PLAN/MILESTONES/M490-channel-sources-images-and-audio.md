# M490 - Curve Sources From Images

One more curve source for F32 - Curve Networks. **Image Sample** (`curve_ImageSample`) renders an image node named by path at each sample frame of its range, through the normal render path (`renderNodeImageOverWindow()`, `Engine/NodeColorSampler.h`). It turns either one pixel, or a region's mean, minimum or maximum, into one curve per layer channel, or into one luminance curve. Its cook can be cancelled and reports progress. A cook that the user cancels keeps the previous set published and cached. Audio File is deferred until the fork has FFmpeg support (user, 2026-12-22). M486 supplies the pieces: `CurveNetNode` (cook contract, `sampleKnob()`), `CurveNetCookScheduler` (background cooks, the cancel flag, progress), Fetch's node scoping and cycle search (`CurveNetFetch.cpp:298-490`, `643-680`), `CurveNetSampleSet` (min/max summaries for dense curves), and `CurveNetCurveGui` (band plots).

## Scope

**Out:**
- Audio File (`curve_AudioFile`): deferred until the fork has FFmpeg support (user, 2026-12-22); now M1005 - Curve Audio File Source.

**Edge cases:**
- An Image Sample whose input depends on a knob the same network drives: a cycle, refused.

**Assumptions:**
- Wrong as written: the fork has no FFmpeg (`tools/ci/local/fetch-assets.sh` leaves it out); hence the Audio File deferral.

## Decisions

- 2026-12-22 — Audio File is deferred until the fork has FFmpeg support (user). This milestone ships Image Sample only; Audio File is M1005 - Curve Audio File Source.
- 2026-12-21 — Renamed Channel Network to Curve Network (user). Natron's channels are image channels. Types are `CurveNet*`, the port type is `curves`, plugin ids are `curve_*`, and the nodes go in the Other menu's curve network tab menu.
- 2026-12-22 — The Scope assumption above is refuted (planner). The fork bundles no FFmpeg: `tools/ci/local/fetch-assets.sh:693-694` says "FFmpeg is deliberately absent (ASWF ships none)", and Native Read excludes OIIO's ffmpeg reader (`Engine/Nodes/IO/OiioReadSupport.cpp:925`). The decoder library is a user decision. P3.T1 is written for the recommended option, vendored `dr_wav` and `dr_flac`, and waits for that answer.
- 2026-12-22 — The image source is named by a node path (planner, pending user confirmation). The `source` text knob is resolved by Fetch's scoping rules: the enclosing group first, then outward, `app.` for project-only. The Curve Network container keeps "no image input" (`CurveNetwork.h`).
- 2026-12-22 — The image dependency uses existing hooks, with no `Engine/Knob*` change (planner). `appendExtraHashSources()` returns the source node, which folds its whole hash, inputs included (`EffectInstance.h:474-479`, as in `LoopBegin.cpp:548`). Registering `source` as a metadata reader of the source node (`Node::addMetadataReader`, `Node.h:550-555`) makes upstream edits mark Image Sample. If that registration turns out to require an expression, add a holder-managed node reader on `Node`, not on `Knob`.
- 2026-12-22 — Image Sample renders at full scale over the sample window only, at view 0, at each sample's frame (`context.sampleFrame(i)`) (planner). Fractional frames render as the engine renders them. Pixels in the window but outside the region of definition read 0 and count toward the mean, so a region's statistic does not jump when the region of definition moves.
- 2026-12-22 — Image Sample cooks automatically, like every curve node (planner, pending user confirmation). An upstream edit cancels the running cook and restarts it, so no `IsolatedJob` freezes the graph. A user cancel stands, with the previous set kept, until the node's content hash changes.
- 2026-12-22 — User cancel is generic to the scheduler (planner). Any curve node cook running past 500 ms gets a Progress panel task with Cancel (`AppInstance::progressStart/progressUpdate`, `AppInstance.h:369-388`). No modal dialog is used, so the UI stays usable.
- 2026-12-22 — Image Sample runs its renders on a thread of their own, as `geoRunOnOwnThread()` does (`Engine/Geo/GeoImageSampler.h:124-128`) (planner). This leaves the pool thread's render state alone. The cook thread polls the cancel flag and calls `AbortableRenderInfo::setAborted()`, and it gives its pool slot back while it waits (`QThreadPool::releaseThread/reserveThread`).
- 2026-12-22 — Driving networks of the source are cooked first (planner). After M487 - Curve Export And curveNet(), renders wait for driven values (M487.P2.T6). An Image Sample whose source graph reads knobs that another network drives declares those driving nodes as cook dependencies, and the scheduler cooks them first as it does inputs. Its render then never waits on a cook from inside a cook.
- 2026-12-22 — The GUI never decodes (planner). The waveform comes from the decode cache only, so nothing is drawn until the first cook has decoded the file.

## Freshness corrections (2026-12-26)

Checked against feature/f32-channel-networks c790f734ad (after M487, M488 and a main merge). None of the open tasks was done by M487 or M488. Image Sample adds no kernel builtin, so no `KernelCatalogue.json` entry.

- **P2.T1:** `renderNodeImageOverWindow` is at `NodeColorSampler.h:119-127`, `resolveDisabledNode` at `:87`; `geoRunOnOwnThread` at `GeoImageSampler.h:127`/`.cpp:184`; the depth switch is `Engine/Nodes/Scene/LiveTextureStore.cpp:375-390`; luminance example `Engine/Nodes/Color/Saturation.cpp:76-105`; slow-node test `Tests/NodeColorSampler_Test.cpp:215-253`. `geoRenderImage()` renders the whole format, so the window render stays.
- **P2.T2:** build the node as a `NetworkNodeLayout` like `fetchLayout()` (`CurveNetFetch.cpp:55-92`): category `Generators`, icon `NativeNodes/CurveNetImageSample.png`, attributes per `CurveNetGenerator.h:47-68`. Register in the curve block of `AppManager.cpp:2431-2458` after `registerCurveNetFetchPlugin()`. Use `CurveNetKnobPaths::findNode` (`CurveNetKnobPaths.h:113`) and `followRenames` (`:142`); drop the "otherwise" branch. Fill `layer` with `populateChoices`. `Node::addMetadataReader`/`removeMetadataReader` are at `Node.h:562-563`; the node removes its own reader (`Knob.cpp:5552` only removes expression-registered ones). `knobChanged` ignores `eValueChangedReasonSlaveRefresh` on `source` (`Node.cpp:~2970-2990`), or it re-resolves on every upstream edit. Fetch's `Resolved` pattern: `CurveNetFetch.h:185,199`.
- **P2.T3:** attributes are `NetworkAttribute` with `dimensions = 2` and `Bool`/`Choice` (`NetworkNode.h:65-150`); `ColorMath::addLuminanceMathKnob` goes in `initializeKnobs()` as Fetch does (`CurveNetFetch.cpp:373`).
- **P2.T4:** the new file is `CurveNetDependencySearch.{h,cpp}` (`CurveNetCycle` is now M488's `curve_Cycle` operator). The search is `struct CurveNetFetch::CycleSearch` (`CurveNetFetch.cpp:152-350`); its Fetch special case reads the private `fetch->_paths` (`~:292`). It must also follow curveNet() reads (`KnobHelper::getCurveNetReads`, `Knob.h:2150`) for Image Sample and for Fetch alike: a Fetch whose path knob's expression reads its own network, set before the Fetch path, is refused as a cycle. Add `CurveNetFetch.CycleThroughCurveNetReadRefused`. `CurveNetExports.cpp:233-300` (`refusalOf`) is a third similar walk; leave it.
- **P2.T5:** cook dependencies also cover the networks the source graph reads through curveNet(), or the render inside the cook waits on a pin. Copy Fetch's `onDriversChanged` (`CurveNetFetch.cpp:642`). Exports don't refuse a network exporting to a knob its own Image Sample samples, so P2.T5's re-check on a drivers change is the guard; add `.ExportToSampledKnobRefused`.
- **P2.T6:** OK (`KnobTypes.h:366`, `AutoStraighten.h:71`); set handles in `initializeKnobs()`; keep "stop and report" (no overlay code in `NetworkNode`).
- **P4.T1:** files are `Engine/CMakeLists.txt` (docs `~248-269`, aliases `~348-369`), `tools/icons/src/CurveNetImageSample.svg` rendered by `tools/icons/render_node_icons.py` to `Gui/Resources/Images/NativeNodes/CurveNetImageSample.png`, `Tests/Network/CurveNetDocs_Test.cpp:145` (`expectKnobsDocumented(PLUGINID_CURVE_IMAGE_SAMPLE, "curve_ImageSample.md")`), `Tests/gui/curve_network_toolbar.py:28` (Generators). No `GuiResources.qrc`, `tabtabtab_natron.py` or `SOURCES.txt` change.
- **P4.T2:** after the Cancel click, check that the Grade2 render fails naming the network (P1.T4), and renders again after an edit.

## Phase 490.1: Scheduler Support For Long Cooks

- [x] M490.P1.T1 — User cancel that stands until the node changes
  - files: `Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.{h,cpp}`, `Tests/Network/CurveNetCookScheduler_Test.cpp`
  - approach: Add `cancelByUser(const NodePtr&)` (main thread). It cancels the node's running or queued job through the existing `cancelJobs()` path (`CurveNetCookScheduler.cpp:269`), for every lane's task of the node (`Task::laneKey`, `:315`), and records the node's current content hash as user-cancelled, next to `Record::failures` (`:329-352`) and keyed the same way; say how it interacts with the restart rule (`recentKeys`/`restarts`). It is not recooked while its hash stays the same, the same way a failure stands. Every other cook path stays as it is. `Published` gains `bool cancelled`, true while the record stands, and `isSamePublished()` (`:376`) compares it. The previous set stays published and stays in `CurveNetCache`, and `lookup()` still finds it under its own hash. Downstream nodes keep their last sets and are not reported as failed. Any hash change of the node, or a new `subscribe()` after the record is dropped, clears it. Document this in the class comment's Failures list. Add no Python API. (`Published::hash` from M487 is already in, `.h:146`.)
  - verify: `CurveNetCookScheduler.UserCancelKeepsPreviousSet`, `.UserCancelStandsUntilEdit`, `.UserCancelDoesNotFailDownstream`, `.UserCancelOfQueuedJob`; the existing `CurveNetCookScheduler*` tests still pass. Old gtest: no GTEST_SKIP, no ASSERT_TRUE(ptr).
  - size: L

- [x] M490.P1.T2 — Long cooks show in the Progress panel with Cancel
  - files: `Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.cpp`, `Tests/Network/CurveNetCookScheduler_Test.cpp`
  - approach: On the main thread, a job still Cooking 500 ms after it started gets `app->progressStart(node, "Cooking <node label>", "", true)`. Each publish tick calls `progressUpdate(node, progress)`: the job's atomic `progress` and the 1% `mailbox->post()` already exist (`CurveNetCookScheduler.cpp:71`, `:225-229`, read at `:1290`); `progressStart/End/Update` are at `AppInstance.h:386-405`. One Progress task per node, not per lane. A `false` return calls `cancelByUser(node)` (P1.T1). Any outcome calls `progressEnd(node)`, and a job superseded by an edit ends its task without a cancel. Use a QTimer per scheduler, not one per job, and never block. Add a test-only progress sink hook (`setProgressSinkForTesting`) because the headless `AppInstance` progress functions do nothing.
  - verify: `CurveNetCookScheduler.LongCookStartsProgressTask`, `.ProgressCancelIsUserCancel`, `.ShortCookShowsNoTask`, `.SupersededCookEndsTask` (a cook that sleeps on the cancel flag, through the hook).
  - size: M

- [x] M490.P1.T3 — Cook dependencies besides inputs
  - files: `Engine/Nodes/Network/CurveNet/CurveNetCookable.h`, `Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.cpp`, `Tests/Network/CurveNetCookScheduler_Test.cpp`
  - approach: Add a new virtual on the main thread, `CurveNetCookable::appendCookDependencies(std::vector<NodePtr>*) const`, which is empty by default. The scheduler gives each listed curve node a job, exactly as it does for an input. The dependent job waits as Waiting until those jobs finish. A failure in one of them fails the dependent with that node's error. Their sets are not passed to `cook()`. Dependencies take part in the "wanted state" refresh on hash marks and in cancellation. The scheduler never makes a worker wait (class comment, "Life of a job").
  - verify: `CurveNetCookScheduler.CookDependencyCooksFirst`, `.CookDependencyFailurePropagates`, `.CookDependencyEditRecooksDependent`, `.SingleThreadPoolNoDeadlock` (pool max 1).
  - size: L

- [x] M490.P1.T4 — A standing cancel fails the renders that wait on the network
  - files: `Engine/Nodes/Network/CurveNet/CurveNetReadPins.{h,cpp}`, `Engine/Nodes/Network/CurveNet/CurveNetExports.cpp`, `Tests/Network/CurveNetReadPins_Test.cpp`, `Tests/Network/CurveNetExports_Test.cpp`
  - approach: `CurveNetReadPins::waitFor()` (`CurveNetReadPins.h:163`) and `CurveNetExports::waitForDrivenValues()` (`CurveNetExports.h:165`) wait until a set for the current hash is published or fails. A user cancel (P1.T1) that stands for the current hash is a final outcome for them: the wait ends and the render fails with an error naming the cancelled network node (user, 2026-12-26). It never serves the previous set. An edit that clears the cancel lets the next render wait and succeed as usual.
  - verify: `CurveNetReadPins.UserCancelFailsWait`, `CurveNetExports.UserCancelFailsDrivenRender`, `.EditAfterCancelRendersAgain`.
  - size: M

## Phase 490.2: Image Sample

- [x] M490.P2.T1 — Cancellable window render and reduction for cooks
  - files: new `Engine/Nodes/Network/CurveNet/CurveNetImageRender.{h,cpp}`, new `Tests/Network/CurveNetImageRender_Test.cpp`
  - approach: `bool renderImageStatistics(const NodePtr& source, double frame, const ImageLayerDesc& layer, const RectI& window, const CurveNetCookContext& context, CurveNetImageStatistics* out, std::string* error)`. Resolve disabled nodes with `resolveDisabledNode()`. Render with `renderNodeImageOverWindow()` (`NodeColorSampler.h`) at full scale, on a thread of its own (pattern: `geoRunOnOwnThread`, `GeoImageSampler.cpp:184`). While it runs, the cook thread gives its pool slot back, polls `context.isCancelled()` every 5 ms and calls `abortInfo->setAborted()` when cancelled. Reduce per channel: mean, min and max over every window pixel, where pixels outside `renderedRect` read 0. Also reduce luminance with `ColorMath` luminance math (as `Saturation.cpp:76-97`). Handle byte, short and float depths as `LiveTextureStore.cpp:300-320` does. Return clear errors for "has no image" and "could not be rendered at frame N".
  - verify: `CurveNetImageRender.MeanMinMaxOfRamp` (a native Ramp with closed-form expected values), `.OutsideRodReadsZero`, `.DisabledSourceLooksThrough`, `.CancelReturnsWithin100ms` (the `kTestPluginIDCounting` slow node, as `NodeColorSampler_Test.cpp:218-240`), `.LuminanceMatchesColorMath`.
  - size: L

- [x] M490.P2.T2 — `curve_ImageSample` source resolution and hash dependency
  - files: new `Engine/Nodes/Network/CurveNet/CurveNetImageSample.{h,cpp}`, `Engine/AppManager.cpp` (~2358-2363, `registerCurveNetImageSamplePlugin()`), new `Tests/Network/CurveNetImageSample_Test.cpp`
  - approach: Add the node and its Source page. `source` (Source, text, no expression; same reason as Fetch's `knobs`) holds a node path, resolved on the main thread with Fetch's scoping. Use M487's `CurveNetKnobPaths` if M487.P2.T1 has landed; otherwise call the same scoping through a small shared function and leave a note for M487. `layer` (Layer, choice, default `rgba`) lists the source's layers and refreshes on the main thread. Publish the result as an immutable `Resolved {NodeWPtr source; ImageLayerDesc layer; std::string error}` swapped under a mutex (the CurveNetFetch pattern, `CurveNetFetch.h:198-200`). `appendExtraHashSources()` returns the source. Register `source` as a metadata reader of the source node so upstream edits mark this node (see Decisions). Follow renames (rewrite `source`) and deletions (error "no node named X") through node signals. `cook()` at this stage fails with the resolution error or makes an empty set; P2.T3 fills it in.
  - verify: `CurveNetImageSample.ResolvesSiblingAndProjectPaths`, `.UpstreamEditMovesHash` (edit a Grade above the source), `.UpstreamEditMarksNode` (HashMarkObserver), `.RenameRewritesSource`, `.DeletedSourceErrors`, `.NodeWithoutImageErrors`.
  - size: L

- [x] M490.P2.T3 — Image Sample cook: pixel and region statistics
  - files: `Engine/Nodes/Network/CurveNet/CurveNetImageSample.{h,cpp}`, `Tests/Network/CurveNetImageSample_Test.cpp`
  - approach: Add knobs on the Sample page. Labels are the readable script names:
    - `mode` (Mode: `pixel`, `region`; default `region`, not animatable).
    - `pixel` (Pixel, 2D, canonical coordinates, animatable).
    - `bottomLeft` (Bottom Left, 2D) and `size` (Size, 2D); default the source's format at creation.
    - `statistic` (Statistic: `mean`, `minimum`, `maximum`; default `mean`, not animatable, disabled in pixel mode).
    - `luminance` (Luminance, bool, default off).
    - `luminanceMath` (Luminance Math, via `ColorMath::addLuminanceMathKnob`).

    Read the animated knobs with `sampleKnob()`. For each sample `i`, render the window at `context.sampleFrame(i)` through P2.T1 (a 1x1 window in pixel mode). Write one curve per layer channel, named `r g b a` for RGBA and `<layer>_<channel>` lowercase otherwise. With luminance on, write a single `lum` curve. Sample frames run in order, with `setProgress((i+1)/n)` after each and a cancel poll before each. A non-finite pixel fails the cook and the error names the frame. The node keeps nothing between cooks.
  - verify: `CurveNetImageSample.RegionMeanOfAnimatedConstant` (Constant colour keyed per frame, exact), `.PixelOfRamp`, `.MinMaxOfRamp`, `.LuminanceCurve`, `.AnimatedRegionFollowsKeys`, `.CancelKeepsPreviousSet` (P1.T1 plus a slow source: change an upstream knob, cancel by user, `lookup()` still returns the previous set), `.RangeAndRateFromCurvePage`.
  - size: L

- [x] M490.P2.T4 — Move Fetch's cycle search into a shared helper
  - files: new `Engine/Nodes/Network/CurveNet/CurveNetCycles.{h,cpp}`, `Engine/Nodes/Network/CurveNet/CurveNetFetch.{h,cpp}` (`CycleSearch`, ~298-490)
  - approach: This is a pure move. `CurveNetCycleSearch(selfNode, selfKnob, drivers)` keeps its `search(knob, dimension)` and gains `searchNode(node)`, which reaches the node the way `expandNode` does (its hash-folding knobs, inputs, extra hash sources and driven dimensions). Fetch's special case for other Fetch nodes becomes a hook that a node can override to name what it is told to read. Add the same hook for Image Sample's resolved source. Add an accessor that returns the driver nodes the walk met, for P2.T5. Behaviour and messages stay byte-identical. M487.P2.T1 also edits `CurveNetFetch.cpp`, so rebase onto it if it lands first.
  - verify: all `CurveNetFetch*` tests pass unchanged; new `CurveNetCycles.NodeSearchFindsDrivenUpstreamKnob` and `.NodeSearchListsForeignDrivers` (declare drivers with `CurveNetKnobDrivers::setDriven` in the test).
  - size: M

- [x] M490.P2.T5 — Image Sample refuses cycles and cooks driving networks first
  - files: `Engine/Nodes/Network/CurveNet/CurveNetImageSample.{h,cpp}`, `Tests/Network/CurveNetImageSample_Test.cpp`
  - approach: After resolving, run `searchNode(source)`. If the source's hash depends on a dimension that this node's network drives, publish an error naming that knob ("<Node.knob> is driven by this network, which samples <source>") and drop the hash source and metadata reader registration, so no hash goes round the cycle. Follow it again as Fetch does: on a `CurveNetKnobDrivers` change, and on a hash-mark batch whose `GraphStamp` moved. Drivers that belong to other networks go into `appendCookDependencies()` (P1.T3). Refuse every Image Sample in the cycle, so the result does not depend on load order.
  - verify: `CurveNetImageSample.DrivenUpstreamKnobRefused`, `.CycleClearsWhenDriverReleased`, `.ForeignDriverCookedFirst`, `.RefusalIndependentOfLoadOrder`.
  - size: L

- [x] M490.P2.T6 — Viewer handles for the pixel and the region
  - files: `Engine/Nodes/Network/CurveNet/CurveNetImageSample.cpp`, new `Tests/gui/curve_image_sample_handles.py`
  - approach: Give `pixel` a host overlay handle (`KnobDouble::setHasHostOverlayHandle`, `KnobTypes.h:366`). Give `bottomLeft`/`size` the rectangle handle a native node already uses; check how AutoStraighten's `bottomLeft` (`AutoStraighten.h:71`) or Crop draws its rectangle, and reuse that. Show only the handle for the current `mode`. First confirm that a node inside a Curve Network draws overlays when its panel is open while the viewer shows the source. If it does not, stop and report back rather than building a new overlay path.
  - verify: the GUI script at 1920x1080 drags the pixel handle and the region corner, then checks the knob values. One screenshot per mode, as separate files.
  - size: M

## Phase 490.4: Docs And End To End

- [x] M490.P4.T1 — Docs, icon and menu for Image Sample
  - files: new `Engine/Nodes/Network/CurveNet/docs/CurveNetImageSample.md`, `Engine/CMakeLists.txt` (~230 list, ~297-300 aliases `curve_ImageSample.md`), new `tools/icons/src/CurveNetImageSample.svg`, `Gui/Resources/Images/NativeNodes/CurveNetImageSample.png`, `Gui/GuiResources.qrc`, `Gui/Resources/TabTabTab/tabtabtab_natron.py`, `Gui/Resources/Icons/SOURCES.txt`, `Tests/Network/CurveNetDocs_Test.cpp` if it lists nodes
  - approach: Mirror `CurveNetFetch.md`'s sections: what it does, Knobs (every knob with its default), Errors (quote each string verbatim from P2), Cycles, Cancelling. Never name other applications. Draw the icon in the style of the M486 icons, and put the node in the network's tab menu.
  - verify: `CurveNetDocs*` passes; `Tests/gui/node_icons_present.py` and `Tests/gui/curve_network_toolbar.py` pass with the new nodes.
  - size: M

- [x] M490.P4.T2 — Image Sample end-to-end GUI script: the flicker cancels
  - files: new `Tests/gui/curve_image_sample.py`
  - approach: Run under the GUI harness at 1920x1080. Build Constant → Grade1, with `multiply` set to the expression `1 + 0.25*sin(frame)` (a flickering plate) → Grade2. In a Curve Network, add Image Sample (source `Grade1`, region mean) → `curve_Export` (M487) to `Grade2.whitePoint`, with Grade2 `white` set to the Constant's value. Check that Grade2's centre pixel is constant to 1e-4 at ten frames. Edit Grade1, wait for the Progress panel task, click its Cancel, and check that the curve editor plot and `lookup()` still hold the previous set and that no recook starts. Edit again and check that it recooks. Take one screenshot per state, as separate files: network, curve editor plot, progress task, after cancel. Do not use `parentItem()`, and use `.set(x, y)` for 2D knobs.
  - verify: passes in the gate with explicit `--gui Tests/gui/curve_image_sample.py`; four screenshots.
  - size: M

**Verification gate:** One build per phase, with the full ctest. At the end, PR CI must be green, including debug asserts (local builds define NDEBUG). In `Tests`, `CurveNet*:HashInvariants*:LazyHash*:HashPluginSweep*:NodeColorSampler*` must pass. In `GuiTests`, `CurveNetCurveGui*:CurveNetworkUndo*` must pass. GUI scripts run with explicit `--gui`: `Tests/gui/curve_image_sample.py`, `Tests/gui/curve_image_sample_handles.py`, `Tests/gui/curve_network_workflow.py`, `Tests/gui/curve_net_view.py`, `Tests/gui/node_icons_present.py`, `Tests/gui/curve_network_toolbar.py`. P4.T2 needs M487 - Curve Export And curveNet() merged into the Feature branch. The screenshots from P2.T6 and P4.T2 go one file each into F32's collected UAT.
- 2026-12-26 — Freshness check after M487/M488/main sync; corrections above. New P1.T4: a user cancel that stands is a final outcome for read pins and export waits, and the render fails naming the network, never serving the previous set (user). Driving-network cook dependencies also cover curveNet() read sources. Audio-only decisions ("the GUI never decodes", the FFmpeg wait) are superseded by the 2026-12-22 deferral to M1005 - Curve Audio File Source.
- 2026-12-27 — P1, P2, P4 done (f93838fec7, f3c09b9a33, 2b0785a983, fixes to 45950f8bf7). Gate 6 (52034811846): ctest 1815/0; curve_image_sample 82/0, curve_image_sample_handles 20/0, toolbar/export/workflow scripts green. Review round 1 (Claude opus; Codex quota spent): 7 fixed — Image Sample folds only its source's hash (a foreign driver's publish moves the source's hash), not its cook dependencies'. Screenshots sent; awaiting the user's OK.
- 2026-12-27 — Screenshots approved (user). Final PR CI.

**Shipped:** 2026-12-27 — PR #846 squash-merged into feature/f32-channel-networks as 98fb9ef92e (final PR CI 52112980587 green).
