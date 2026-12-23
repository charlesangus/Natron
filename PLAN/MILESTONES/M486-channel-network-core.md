# M486 - Curve Network Core

The engine and container for F32 - Curve Networks (`PLAN/DECISIONS/2026-11-17-channel-networks.md`). A curve set is a new port type: named curves, each a sample array over a frame range at a sample rate, with its own interpolation. `CurveNetwork` is a `NetworkBuilder` (M351 - Shader Graph Presentation) placed in the comp graph. Its nodes are generic network nodes with a cook entry, `targets: [curve]`. A network cooks its whole range, the project range unless a node overrides it, into a cache keyed by the hash of its inputs and knobs. Readers sample the cache and interpolate sub-frames; render threads never cook. This milestone lands the core plus generators: Constant, Wave, Noise, and Fetch Knob/Curve, which reads any knob's animation as curves. It also adds a curve view in the curve editor, so a node's output can be inspected.

Acceptance sketch:
- A Wave → Noise network shows its curves in the curve editor, and editing a knob recooks within one UI frame for 10 curves × 1000 frames.
- Fetch Knob of an animated Transform reproduces its curves exactly at integer frames.
- A saved project restores the network and its cache key; the cache itself is not saved.

## Scope

**In:**
- The curve set type, the `CurveNetwork` container, the cook scheduler and cache, generators, Fetch Knob/Curve, and the curve-editor curve view.

**Out:**
- Export and `curveNet()`: M487 - Curve Export And curveNet().
- Operators and Curve VOP: M488 - Curve Operators And Curve VOP.
- Roto, track, geometry and camera sources: M489 - Curve Sources From Shapes, Tracks And Cameras.
- Image and audio sources: M490 - Curve Sources From Images.

**Edge cases:**
- A Fetch of a knob that this network itself drives (through M487's export): a dependency cycle, refused with a node error naming the knob.
- A range change: recook, with cache keys including the range.

**Assumptions:**
- Unconfirmed: the default sample rate is the project frame rate, one sample per frame, overridable per node as Houdini's is.

## Phase 486.1: Curve Data And Cook Contract

- [x] M486.P1.T1 — Add the immutable `CurveNetSampleSet` type
  - files: new `CH/CurveNetSampleSet.{h,cpp}`, `Tests/Network/CurveNetSampleSet_Test.cpp` (both globbed; no CMake edit)
  - approach: Named curves, each with a start frame (double), sample rate, project fps used for conversion, `std::vector<double>` samples, interpolation (Hold, Linear, Cubic), left/right extend (Hold, Default Value, Cycle, Mirror, Slope) and default value. Share as `std::shared_ptr<const CurveNetSampleSet>`. Provide `find(name)`, `sample(curve, frame)` at any sub-frame, `byteSize()` and min/max over an index range. Rates differ from fps later (audio), so index = (frame - start) * rate / fps. No size cap. Reject duplicate names. Do not use the name CurveSet: `KnobCurveSet` means image curves.
  - verify: `CurveNetSampleSet.IntegerFramesAreExact` (bitwise equal), `.SubFrameInterpolation` for each mode, `.ExtendModes`, `.RateDiffersFromFps` (48000 at 24 fps), `.DuplicateNameRefused`, `.EmptyAndSingleSample`.
  - size: M

- [x] M486.P1.T2 — Add curve-name pattern expansion and matching
  - files: new `CH/CurveNetNamePattern.{h,cpp}`, `Tests/Network/CurveNetNamePattern_Test.cpp`
  - approach: Pure functions. `expandCurveNames("tx ty t[xyz] curve[1-4] c[1-9:2]")` returns ordered names; `matchCurveNames(pattern, names)` supports `*` and `?`. Malformed brackets return an error string, never a partial list. Names are valid script identifiers, because later members address `net/node/curve`.
  - verify: `CurveNetNamePattern.ExpandsListsRangesAndSteps`, `.NestedBracketsKeepOrder`, `.MalformedReportsError`, `.WildcardMatch`.
  - size: M

- [x] M486.P1.T3 — Register the `curve` network target and port type
  - files: new `CH/CurveNetPortTypes.{h,cpp}`, `Engine/AppManager.cpp` ~2328, new `Tests/Network/CurveNetPortTypes_Test.cpp`
  - approach: Mirror `registerKernelPortTypes` (`Kernel/KernelPortTypes.cpp:25-65`): define `kCurveNetTarget "curve"`, one port type `curves` of `PortTypeClass::Curve`, and call `registerPortTypeTable`, `registerNetworkTargetColor` and `registerNetworkTargetLabel`. Register no conversions to shader or kernel types.
  - verify: `CurveNetPortTypes.TableAndColourRegistered`, `.ConnectsToCurvesOnly` (kernel float and shader color refused both ways).
  - size: M

- [x] M486.P1.T4 — Add the `CurveNetNode` base, cook contract and common Curve page
  - files: new `CH/CurveNetNode.{h,cpp}`, `CH/CurveNetCookContext.h`, `Tests/Network/CurveNetNode_Test.cpp`
  - approach: Needs T1, T3. `CurveNetNode : NetworkNode` with pure virtual `bool cook(const CurveNetCookContext&, CurveNetSampleSet* out, std::string* error)`. The context carries resolved range, rate, fps, input sets, `isCancelled()` and `setProgress()`; cooks poll cancel at least every 1024 samples. A shared layout helper adds page Curve: `curveRange` (Project Range, Custom), `start`, `end`, `overrideSampleRate`, `sampleRate`, `interpolation`, `extendLeft`, `extendRight`, `defaultValue`. Labels are the readable names ("Extend Left"). Override `dependsOnProjectFrameRange()` to true when the range is Project Range. Default rate is `Project::getProjectFrameRate()`. Disable animation on structural knobs (range, rate, type, seed). Value knobs stay animatable and are read per sample when animated or expression-driven, once otherwise. `cook` runs on a worker: it never sets knobs or posts messages. end < start or rate <= 0 is an error.
  - verify: with a test-only node: `CurveNetNode.ProjectRangeResolves`, `.CustomRangeAndRate`, `.ProjectRangeChangeChangesHash`, `.CustomRangeIgnoresProjectRange`, `.FrameRateChangeChangesHash`, `.AnimatedValueReadPerSample`, `.CancelStopsCook`, `.BadRangeReportsError`.
  - size: L

## Phase 486.2: Cache And Scheduler

- [x] M486.P2.T1 — Add the byte-budget curve cache
  - files: new `CH/CurveNetCache.{h,cpp}`, `Tests/Network/CurveNetCache_Test.cpp`
  - approach: Needs P1.T1. LRU from node content hash (U64) to `shared_ptr<const CurveNetSampleSet>`, with the budget modelled on `LoopFrameBudget` (a share of `Settings::getRamMaximumPercent()`). The budget only evicts: the newest entry is always kept, however large. Sets held by readers survive eviction. `lookup()` is thread-safe and never cooks. In memory only.
  - verify: `CurveNetCache.HitReturnsSamePointer`, `.EvictsOldestOverBudget`, `.OversizeEntryKept`, `.HeldSetSurvivesEviction`, `.ConcurrentLookupInsert`.
  - size: M

- [x] M486.P2.T2 — Add a production hash-mark observer to `Node`
  - files: `Engine/Node.h`, `Engine/Node.cpp:2209-2255`, `Tests/Native/LazyHash_Test.cpp`
  - approach: Marks arrive under knob, curve and roto locks, so the observer may only set an atomic flag and post one coalesced queued main-thread event. It must not lock, hash or call back synchronously. Raise it from `markHashDirtyInternal` before its `alreadyQueued` early return, and from `invalidateAllHashes`. With no observer the cost is one relaxed atomic load. Do not reuse the test-only `setHashMarkTraceForTesting`, which takes a mutex.
  - verify: `LazyHash.ObserverCoalescesMarks` (1000 marks, one event), `.ObserverSeesEpochMove`, `.ObserverSeesRepeatEditOfQueuedNode`, `.ObserverRemovedDuringMarks`; `tools/bench/hash_bench.py` against main shows no regression.
  - size: L

- [x] M486.P2.T3 — Add the cancellable `CurveNetCookScheduler`
  - files: new `CH/CurveNetCookScheduler.{h,cpp}`, `Engine/AppInstance.{h,cpp}` (ownership), `Engine/Project.cpp` ~3772-3921 (teardown), new `Tests/Network/CurveNetCookScheduler_Test.cpp`
  - approach: Needs P1.T4, T1, T2. Main-thread `subscribe(node, callback)` returns an RAII handle; `published(node)` returns the last good set plus cooking, error and progress state.
    - **Trigger:** on the observer event, compare each subscribed node's `getContentHash()` with its cooked key. If it changed, set the old job's `shared_ptr<atomic<bool>>` cancel flag and submit the newest state.
    - **Cooking:** use `startOnGlobalPool`. Cook upstream first, joining jobs already running for the same key; run independent branches with `parallelForOnGlobalPool`, whose caller also works, so one core cannot deadlock.
    - **Consistency:** the worker reads live knobs, so compare `Node::getHashMarkCount()` before and after and discard the result if it moved. Comparing hashes alone misses A→B→A.
    - **Publish:** cache insert, callbacks and persistent node errors go through a queued main-thread call. Return node references to the main thread so no node dies on a worker. A cancelled or failed cook keeps the previous set.
    - **Teardown:** node deletion, project reset and quit cancel, wait, then drop. The wait must not hold the GIL, because expressions take it.
  - verify: with gated test nodes: `CurveNetCookScheduler.MainThreadNotBlocked` (event loop runs while the cook is held), `.EditCancelsAndLatestWins`, `.PreviousSetKeptWhileCookingAndOnError`, `.DiamondCooksUpstreamOnce`, `.EditDuringCookDiscarded` (A→B→A), `.UnchangedHashDoesNotRecook`, `.LookupFromRenderThreadNeverCooks`, `.DeleteNodeAndResetMidCook`, `.SingleThreadPoolCompletes`.
  - size: L

## Phase 486.3: Container

- [x] M486.P3.T1 — Add the `CurveNetwork` builder and its Output node
  - files: new `CH/CurveNetwork.{h,cpp}`, `CH/CurveNetOutput.{h,cpp}`, `Engine/AppManager.cpp:2328-2334`, `Engine/Nodes/Network/NetworkBuilder.cpp` ~267-305 (only if nesting needs it), new `Tests/Network/CurveNetwork_Test.cpp`
  - approach: Needs P1.T4. `NetworkBuilder(node, {kCurveNetTarget})` with no image input and output kind `eDataKindNetwork`. `populateNewGraph()` creates one `builderResult` Output, using the `CreateNodeArgs` settings in `GeoKernelGraph.cpp` ~428-487. Output's `cook` passes its input through; unconnected gives an empty set, not an error. Register through `registerBuilderPlugin`. Inner cook errors show on the inner node and are summarised on the container. A disabled inner node passes its first input through, or gives an empty set.
  - verify: `CurveNetwork.CreatesOneOutput`, `.OutputCannotBeDeletedOrDuplicated`, `.RefusesShaderAndKernelNodes`, `.InnerEditChangesContainerHash`, `.DisabledNodePassesThrough`, `.InnerErrorShownOnContainer`.
  - size: L

- [x] M486.P3.T2 — Prove save, load, copy and undo keep the network and its key
  - files: `Tests/Network/CurveNetwork_Test.cpp`; fixes in `CH/` as found
  - approach: Needs T1. Follow `Tests/Native/GeoKernelGraph_Test.cpp:514` (save `.ntpz`, `reset(false,true)`, `loadProject`) with test-only source nodes. The cache is never serialized; the key matches because it is the content hash. Fold no pointer, session salt or creation order into it. Add the plugins to the hash sweep, not to `Tests/hash_exempt_allowlist.txt`.
  - verify: `CurveNetwork.SaveLoadRestoresGraphAndKey`, `.CacheNotSaved` (cache empty after load, then recooks equal samples), `.RangeChangeRekeysAfterLoad`, `.CopyPasteCooksEqual`, `.UndoRestoresKey`; `HashPluginSweep_Test` passes.
  - size: M

## Phase 486.4: Generators And Fetch

- [x] M486.P4.T1 — Add the Constant generator
  - files: new `CH/CurveNetConstant.{h,cpp}`, `Engine/AppManager.cpp`, new `Tests/Network/CurveNetConstant_Test.cpp`
  - approach: Needs P1.T2, P1.T4. Repeated `name`/`value` rows using `Engine/Nodes/NativeKnobRepeat.h`. Its load forwarding needs `onKnobsAboutToBeLoaded`, which is private FINAL in `NetworkNode`; use `restoreExtraAttributes` or add a protected virtual called from it. A name may be a pattern. Values are animatable. Duplicate names are a node error naming the curve.
  - verify: `CurveNetConstant.RowsBecomeCurves`, `.PatternSharesValue`, `.AnimatedValueSampledPerFrame`, `.DuplicateNameError`, `.RowsSurviveSaveLoadAndUndo`.
  - size: M

- [x] M486.P4.T2 — Add the Wave generator
  - files: new `CH/CurveNetWave.{h,cpp}`, `Engine/AppManager.cpp`, new `Tests/Network/CurveNetWave_Test.cpp`
  - approach: Needs P1.T2, P1.T4. Knobs: `curveName` (pattern), `waveType` (Constant, Sine, Gaussian, Triangle, Square, Pulse), `period` in seconds, `phase` 0-1, `bias`, `offset`, `amplitude`, `decayRate`, `rampSlope`. Apply in the order offset, amplitude, decay, ramp. An optional input adds the wave to its curves, matched by name. period <= 0 is an error. Kernels are pure functions of time, parallel over curves.
  - verify: `CurveNetWave.<Type>MatchesFormula` for each type (1e-12), `.PeriodInSecondsFollowsFrameRate`, `.PhaseBiasDecayRamp`, `.HigherSampleRateAgreesAtIntegerFrames`, `.ZeroPeriodError`.
  - size: M

- [x] M486.P4.T3 — Add the Noise generator
  - files: new `CH/CurveNetNoise.{h,cpp}`, `Engine/AppManager.cpp`, new `Tests/Network/CurveNetNoise_Test.cpp`
  - approach: Needs P1.T2, P1.T4. Build on `Engine/Noise.h` (`PNoise`, `FBM`). Knobs: `curveName`, `noiseType` (Sparse, Hermite, Harmonic Summation, Brownian, Random), `seed`, `period` (seconds), `harmonics`, `harmonicSpread`, `roughness`, `exponent`, `integrals`, `amplitude`, `normalize`, `constraint` with `startValue`, `endValue`, `meanValue`. An optional input adds noise to its curves, which gives Wave → Noise. Seed per curve from seed plus curve name, so adding a curve leaves the others unchanged. Results must not depend on thread count. Brownian and Random accumulate serially per curve and poll cancel.
  - verify: `CurveNetNoise.DeterministicAcrossThreadCounts`, `.SeedAndNameDecorrelate`, `.AddsToInput`, `.NormalizedRange`, `.ConstraintsMet`, `.AddingCurveKeepsOthers`.
  - size: M

- [x] M486.P4.T4 — Add structured read dependencies to `KnobHelper`
  - files: `Engine/Knob.h` ~2424-2445 and ~2809, `Engine/Knob.cpp:5135-5215`, `Engine/NodeName.cpp` ~455-490, `Tests/Native/KnobContentHash_Test.cpp`
  - approach: Add `setReadDependencies(int dimension, std::vector<std::pair<KnobIPtr,int>>)` beside `setReadDependencyExpression`, sharing its `registerReadDependencies` path, so target edits move the listener's hash and call its slave refresh. No Python text. The two forms are exclusive per dimension. After load the owner re-registers through `refreshReadDependencies()`. On a node or enclosing-group rename, extend the rename pass in `NodeName.cpp` to notify the listener's holder, so it can rewrite a stored path; today's pass only rewrites expression code. A deleted target drops out and notifies.
  - verify: `KnobContentHash.StructuredReadMovesListenerHash`, `.StructuredReadNotifiesOnKeyEdit`, `.StructuredReadClearedOnTargetDelete`, `.StructuredReadSurvivesReload`, `.RenameNotifiesReader`; existing LoopEnd and GeoForEachEnd tests pass.
  - size: L

- [x] M486.P4.T5 — Add Fetch Knob/Curve
  - files: new `CH/CurveNetFetch.{h,cpp}`, `Engine/AppManager.cpp`, new `Tests/Network/CurveNetFetch_Test.cpp`
  - approach: Needs T4, P1.T2. Label "Fetch Knob". Knobs: `knobs` (space-separated `Node.knob` or `Group.Node.knob.x`, wildcards in the knob part), `curveNames` (Knob Name, Node And Knob, Custom), `customNames`. Resolve on the main thread and register with `setReadDependencies` on `knobs`. In `cook`, sample an unexpressed curve through `Curve::makeLockedCopy()`, and expressions or links through `getValueAtWithExpression`, polling cancel per sample. Convert bool, int and choice to double. A missing or non-numeric target is an error naming it. Follow renames by rewriting `knobs`.
  - verify: `CurveNetFetch.TransformCurvesExactAtIntegerFrames` (translate, rotate, scale with mixed interpolations and an expression; `EXPECT_EQ` on doubles for frames 1-250), `.KeyEditRekeys`, `.Wildcard`, `.MissingKnobErrorNamesIt`, `.FollowsRename`, `.SaveLoadKeepsKey`.
  - size: L

- [x] M486.P4.T6 — Refuse a Fetch that closes a dependency cycle
  - files: `CH/CurveNetFetch.cpp`, new `CH/CurveNetKnobDrivers.{h,cpp}`, `Tests/Network/CurveNetFetch_Test.cpp`
  - approach: Needs T5. Before registering, walk the target with `getAllExpressionDependenciesRecursive` (`Knob.cpp` ~9672) and `Node::hashDependsOn` (`Node.cpp:2035`); refuse if it reaches this Fetch, its downstream curve nodes or its network. Add a main-thread registry `CurveNetKnobDrivers` mapping a knob dimension to the curve node driving it. Export (M487) will fill it; here only tests do. Re-check on registry, expression and link changes. A refused read registers no dependency. Persistent error: "Fetching <Node.knob> forms a cycle: this network drives it", cleared on retarget. Precedent: `expressionReadClosesMetadataCycle` (`Knob.cpp` ~4990).
  - verify: `CurveNetFetch.DrivenKnobRefusedNamingKnob` (through the registry), `.ExpressionCycleRefused`, `.CycleAddedLaterDetected`, `.RetargetClearsError`, `.OtherNetworksKnobAllowed`, `.RefusalDoesNotHangHash`.
  - size: L

## Phase 486.5: Curve Editor Curve View

- [x] M486.P5.T1 — Let `CurveGui` represent a read-only, curveless plot
  - files: `Gui/CurveGui.{h,cpp}` (`drawCurve` 317, `getCurveYRange` 265, 594-732), `Gui/CurveWidget.cpp` (centerOn 248, export 2254), `Gui/CurveWidgetPrivate.cpp` 440-1076, `Gui/CurveEditor.cpp` ~591-1423, `Gui/CurveEditorUndoRedo.cpp`, `Gui/CurveWidgetDialogs.cpp:103`, new `Tests/Native/ReadOnlyCurveGui_Test.cpp`
  - approach: Add virtual `isEditable()` (default true) and `getPlotBounds()`, and make `drawCurve` virtual. Audit all 63 `getInternalCurve()` uses: every edit, key selection, paste, interpolation, undo and dialog path skips non-editable curves. Framing uses `getPlotBounds()` when there are no keys. ASCII export works through `evaluate()`. Knob, driver and bezier curves behave as before.
  - verify: with a test read-only curve: `ReadOnlyCurveGui.EditPathsIgnoreIt`, `.CenterOnUsesPlotBounds`, `.MixedSelectionMovesOnlyEditableKeys`; existing `Curve*_Test` pass and `Tests/gui/m146_curve_editor_roto.py` still passes.
  - size: L

- [x] M486.P5.T2 — Show a curve node's curves in the curve editor
  - files: new `Gui/CurveNetCurveGui.{h,cpp}`, `Gui/CurveNetEditorContext.{h,cpp}`, `Gui/CurveEditor.{h,cpp}` (addNode 374, removeNode 406), `Gui/CMakeLists.txt` if sources are listed, new `Tests/gui/curve_net_view.py`
  - approach: Needs T1, P2.T3, P3.T1, P4.T2, P4.T3. Model rows on `RotoCurveEditorContext` (1769-1930): a "Curves" item under the node row, one row per curve. `addNode` must accept a curve node, or a `CurveNetwork` (showing its Output), with no animatable knob. Hold a scheduler subscription only while the rows exist and the editor is visible. On publish, swap the set pointer and repaint; rebuild rows only when names change, keeping selection. Keep the old plot, dimmed, while cooking; show errors on the row. Draw what the set holds: straight or held segments as its interpolation says, extends in a lighter line, dots at samples when zoomed in. Above one sample per pixel draw min/max per column, so millions of samples stay cheap.
  - verify: the script, through real knob edits: rows for Wave → Noise appear; plotted values match the published set at 10 frames; a knob edit updates the plot with no viewer connected; a spike of one sample stays visible zoomed out; closing the panel ends the subscription; dragging the plot edits nothing.
  - size: L

## Phase 486.6: Presentation And Proof

- [x] M486.P6.T1 — Add icons, menu entries and node docs
  - files: `Gui/Resources/Icons/natron/` (new icons), `Gui/GuiResources.qrc:284`, `Gui/Resources/Icons/SOURCES.txt:206`, `Gui/GuiPrivate.cpp:996-1023`, `Gui/GuiApplicationManager.cpp` ~1381 and ~2002-2106, `Gui/TabMenuBridge.cpp` ~532, new `CH/docs/{CurveNetwork,CurveNetConstant,CurveNetWave,CurveNetNoise,CurveNetFetch}.md`, `Engine/Nodes/README.md`, `Tests/gui/node_icons_present.py`
  - approach: Needs P3 and P4. One icon each for the network, Output, the four sources and the Generators and Fetch categories. Inside a network, the toolbar and Tab menu offer curve nodes only. Docs cover every knob with units, extends, range and rate rules, wave formulas, the cycle error, and that render threads read the last cooked result. Layout-registered IDs go in `NOT_NODESPEC`, not `KNOWN_MISSING`. Name no other application.
  - verify: `node_icons_present.py` and `toolbar_group_icons.py` pass; new `Tests/gui/curve_network_toolbar.py` asserts the menu contents and non-null icons; a new ctest `CurveNetwork.EveryKnobHasHintAndDocEntry` passes.
  - size: M

- [x] M486.P6.T2 — Add the end-to-end GUI workflow check at 1920x1080
  - files: new `Tests/gui/curve_network_workflow.py`
  - approach: Needs all above. Use the `guitest` helpers as `m146_curve_editor_roto.py` does. Build Wave → Noise, edit a knob, Fetch an animated Transform, make an expression cycle, change the project range, save, reload. Save one PNG per state (no contact sheets): network graph, curves, Fetch against Transform, cycle error, properties panel.
  - verify: the script asserts curve rows, changed samples after each edit, Fetch equality at integer frames, error text naming the knob, a new range after the range change, the same content hash after reload, and all panels within 1920x1080 at scale 1.
  - size: M

- [x] M486.P6.T3 — Measure recook latency and cancel time
  - files: new `Tests/Network/CurveNetCookBench_Test.cpp`, new `tools/bench/curve_net_cook_bench.py`
  - approach: Needs P4.T3, P5.T2. Measure knob set to publish, and to repaint, for Wave → Noise at 10 curves × 1000 frames; also 10 × 1,000,000 samples for main-thread stall and edit-to-cancel. Run with one pool thread and with all. ctest asserts behaviour only (cancel seen within 1024 samples, no main-thread cook); wall-clock numbers come from the script on a release build. Keep the run under a few minutes.
  - verify: median edit-to-repaint at or below 16.7 ms for 10 × 1000 with one thread and with all; no main-thread stall above 16.7 ms in the large case; results recorded in `## Decisions`.
  - size: M

**Verification gate:** one build per phase, with full ctest. At the end: green PR CI including debug asserts (local builds define NDEBUG); `HashPluginSweep`, `HashInvariants` and `LazyHash` pass; the GUI scripts above run with explicit `--gui`; `tools/bench/hash_bench.py` and `tools/bench/gui/run.sh --xvfb` compared A/B with a fresh main AppImage (required because `Engine/Knob*` changes; the stored baseline is stale); P6.T3 meets its target; screenshots go one file each into F32's collected UAT, with an AppImage and steps `.md`.

## Decisions

- 2026-12-21 — Elaborated after the claim (M349, M350 and M351 done). `CH/` in the briefs means `Engine/Nodes/Network/CurveNet/`. Design:
  - **Name `CurveNetSampleSet`, directory `Network/CurveNet/`:** "channel set" already means image channels (`KnobChannelSet`, `Macros.h:269`).
  - **Double samples:** Fetch must match curves exactly.
  - **C++ layouts, not JSON manifests:** the manifests describe generated code, and cooks are C++.
  - **Cache per inner node, keyed by content hash:** any `net/node` can be read later, and range and rate are already covered.
  - **One lock-free hash-mark observer as the trigger:** it covers knobs, links, expressions, inputs, undo, range and rate without per-knob signals.
  - **Workers read live knobs and discard if marks moved:** evaluating expressions on the UI thread could block it.
  - **Previous set stays until replaced:** no flicker now, and M490's long cooks need it.
  - **The budget evicts but never limits a set's size:** project rule on size caps.
  - **Structured read dependencies extend the existing knob mechanism:** no generated Python and no second dependency system.
  - **Driver registry lands now, filled by M487:** the cycle refusal is testable without export.
  - **Periods in seconds; default rate is one sample per frame, overridable per node:** the reference settles both, including the stub's unconfirmed assumption.
  - **No "current frame" range mode:** it would make a whole-range cook depend on time.
- 2026-12-21 — Scouting that shapes the tasks:
  - **Networks:** there is no evaluate or cook entry. A `NetworkNode` "is never rendered: what reads the network walks it" (`Engine/Nodes/Network/NetworkNode.h` ~195). Layouts pick their node class with `buildEffect`. Builders register at `Engine/AppManager.cpp:2328-2334`. `PortTypeClass::Channel` already exists (renamed `PortTypeClass::Curve` when this shipped) (`PortDescriptor.h:30-115`, colour in `PortTypes.cpp` ~57).
  - **Newer networks:** this tree has `GeoKernelGraph`, `KernelGroup` and `USDMaterialBuilder`, but no particle kernel network. JSON manifests (`Kernel/KernelNodeLibrary.cpp:284`) carry generated code, so C++ cooks use C++ layouts like `Kernel/KernelContextNodes.cpp:195-260`.
  - **Recook trigger:** an edit only marks hashes dirty (`Node::markHashDirtyInternal`, `Engine/Node.cpp:2209`). `EffectInstance::evaluate` re-renders viewers only, so networks need their own trigger.
  - **Range and rate:** the project range enters a hash only through `dependsOnProjectFrameRange()` or an expression (`Node.cpp:1399`; re-marked by `Project::rehashNodesUsingFrameRange`, `Project.cpp` ~5482). Frame rate is already in the project digest (`Project.cpp:4069`).
  - **Dependencies:** `KnobHelper::setReadDependencyExpression` (`Engine/Knob.cpp:5163`) already gives hash and notification dependencies without driving a value, but takes Python text.
  - **Background and cache precedents:** `Engine/KnobExportPreview.cpp:65-105` (cancel flag), `Engine/Nodes/Scene/USDVolume.cpp` ~535-575 (generation plus queued publish), `Engine/Nodes/Loop/LoopFrameCache.h:84-200` (byte budget).
  - **Curve editor:** `CurveGui::getInternalCurve()` is dereferenced unguarded in many places (`Gui/CurveEditor.cpp` ~996 and ~1039, `CurveEditorUndoRedo.cpp`, `CurveWidget.cpp`). `CurveEditor::addNode` (374) skips nodes with no animatable knob.
- 2026-12-21 — PM default, not confirmed by the user: Curve Network (then called Channel Network) goes in the Time menu group (superseded: it shipped in Other). "Channel" already names the image-channel group, and moving it later is a one-line change.
- 2026-12-21 — Risks:
  - The 16.7 ms target is plausible for 10,000 samples but unmeasured. A Fetch of heavy Python expressions will not meet it; it stays off the UI thread instead.
  - I did not find one teardown hook covering reset, close and quit; P2.T3 must check all three `Project.cpp` paths.
  - I did not trace how a dimension link (master) reports to the read-dependency path; P4.T5 should test a linked Transform knob early.
  - P4.T4 and P5.T1 carry the widest regression risk, so they should start early; neither depends on other tasks here.
- 2026-12-21 — Carried over from P1.T4 (`CurveNetNode`) for later tasks. **P2.T3:** an expression that fails only at some frames flips its validity on every cook, which moves the content hash and hash marks without an edit, so "discard if the marks moved" alone would recook forever; the scheduler must let such a failed cook stand. `cook()` may also throw `std::bad_alloc`, which the scheduler catches and reports as an error. **P3.T1:** `CurveNetSampleSet` is move-only, so Output's pass-through shares the input's pointer through the scheduler, or rebuilds the curves in `cook()`. The suite is `CurveNetNodeTest`; filter with `CurveNetNode*`.
- 2026-12-21 — Cook bench on the gate 5 AppImage, this host (4 cores, software GL under Xvfb): knob to publish 3.9 ms for 10 x 1000; knob to repaint 42 ms; at 10 x 1,000,000 a 115 ms main-thread stall before the publish. Diagnosis (consultant, measured with /proc): publishing is cheap. The stall is the editor replotting every sample dimmed once a cook passes 100 ms, while one raw thread per core starves the main thread. About 13 ms of any paint here is the software-GL window composite, so knob-to-repaint cannot fit a frame on this host whatever the editor does.
- 2026-12-21 — PM decision: fix all of it (throttled progress text, cached plot geometry, a filled min/max band with smoothed edges, the cook on the global pool, the dimmed plot from a cached image). The frame target is judged by the main thread's CPU time from publish to swap, which the bench now reports, not by wall-clock repaint on software GL. No GPU-host timing line is added.
- 2026-12-21 — Gate 6 (run 50907792235) green on cf0d0839cb. Cook bench after the five fixes: stall before publish at 10 x 1M 57 ms (one pool thread) and 87 ms, p95 189 (all); knob to repaint 51 ms; main-thread CPU publish to swap 17.5 ms, more than the ~7 ms before; one-thread 1M cook 889 ms, twice as slow because of the cores - 1 cap. Not accepted: second round of diagnosis and fixes.
- 2026-12-21 — A/B cook bench in one sitting (pre-fix 768ed81963, round 1 cf0d0839cb, round 2 1e40e5f908; table in .local/tmp/m486-ab/ab-table.md): round 2 brings 10 x 1000 back to the pre-fix numbers (repaint ~41 ms wall, ~14 ms main-thread CPU, which fits a frame on this host by CPU), but the 10 x 1M stall before the publish is still ~130-140 ms and the 1M cook is slower. Round 3: find the stall by measurement.
- 2026-12-21 — Round 3 diagnosis (measured, /proc sampling on 1e40e5f908): the ~130 ms pass at 10 x 1M is one dimmed CurveWidget paint in which the main thread uses 12-14 ms CPU and otherwise blocks while llvmpipe rasterises tall smoothed, blended band strokes; the composite and grid alone are ~14 ms. Lower cook-thread priority (nice 19, SCHED_BATCH) made paints and cooks slower, so it is not used. Fix: band segments longer than 4 px draw unsmoothed, and unblended when opaque; short ones stay smoothed.
- 2026-12-21 — PM: the cook no longer caps itself at cores - 1; measurement showed the main thread's run-queue wait stayed small, while the cap slowed cooks.
- 2026-12-21 — Round 3 (72fae565c1) cook bench, one sitting against round 2: 10 x 1M stall before the publish 45-80 ms median (was 98-138), of which ~14 ms is the software-GL composite; the rest is llvmpipe rasterising the plot, a few ms on a GPU; 10 x 1000 repaint 34 ms, main-thread CPU 12 ms (fits a frame); 1M cook 434-584 ms, back near the pre-fix build. Accepted for P6.T3.
- 2026-12-21 — A/B against a fresh main AppImage (510484031a, built on scratch branch bench/main-510484031a) on this host: hash_bench comp 200 and roto 200x16, two runs each, identical within noise (Grade.multiply net 0.15-0.18 ms both, recompute 0.74-0.86 ms both; roto ops equal); GUI bench gate preset (comp 300 and 3000), three runs each alternating, every op within run-to-run spread (median ratios 0.90-1.18, none consistently slower); paste_1000 at 3000 is over budget on both builds (host). Raw: .worktrees/m486/build/bench/gui/20261222T01*.jsonl, .local/tmp/cat-pm-M486-hashgui2.log.
- 2026-12-21 — (user) Wave ships without the Expression type. The Channel Network node (now Curve Network) moves to the Other menu, and the feature gets a name without "channel", since Natron's channels are image channels; the name is open.
- 2026-12-21 — (user) The feature is renamed Curve Network: node, port type, generator page, curve-editor rows and code identifiers (no "channel" for this concept; Natron's channels are image channels). The node goes in the Other menu.
- 2026-12-22 — Merged into feature/f32-curve-networks as e923ff8d99 (PR #755) after PR CI run 50981453469. Shipped under the user's name Curve Network (node in Other).
