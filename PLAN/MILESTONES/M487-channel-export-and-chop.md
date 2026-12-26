# M487 - Curve Export And curveNet()

Curves drive knobs. An Export node (`curve_Export`), or the export flag on any curve node, maps a Curve Network's curves to knobs by path with globbing. An active export overrides the target knob's value at every time. The knob keeps its keys and expression, but they stop having any effect. It draws in a distinct "driven" colour and offers a Go To Curve Network action. Python expressions gain `curveNet("<network>/<node>/<curve>")`. Exported values and `curveNet` reads feed the reading knob's content hash, so renders and caches see the driven value. M486 already supplies the pieces: `CurveNetKnobDrivers` (who drives what, used for Fetch cycle refusal), `KnobHelper::setReadDependencies()` (follows renames and deletions of named targets), and `CurveNetCookScheduler` (background cooks, `lookup()` from any thread). The new engine hook mirrors the context-variable `KnobDriver` (`Engine/KnobDriver.h`): an immutable per-dimension object, checked ahead of the expression in `Knob<T>::getValue`/`getValueAtTime` (`Engine/KnobImpl.h:877-882`, `1064-1069`) and folded in `KnobHelper::getOwnDimensionContentHash` (`Engine/Knob.cpp:10005-10012`).

## Scope

**In:**
- Export overrides, the driven-knob state in the GUI, the curve editor and the Dope Sheet, `curveNet()`, hashing, and serialisation.

**Out:**
- Roto control points as export targets: M489 - Curve Sources From Shapes, Tracks And Cameras.
- `curveNet()` in the native expression path: M265 - Native Expression Evaluator (parked). This milestone wires `curveNet` into Python expressions only.

**Edge cases:**
- Two exports on one knob: the later in board order of the network's nodes wins, with a warning on both.
- An export to a knob with an expression that reads the network: a cycle, refused.
- User edits on a driven knob: refused, with a message pointing to the network.

**Assumptions:**
- Unconfirmed: `curveNet()` evaluates through the cook cache with no Python on render threads once M265 - Native Expression Evaluator lands; until then it takes the Python path.

## Decisions

- 2026-12-22 — Expression function is `curveNet("<network>/<node>/<curve>", frame=None)` (user). `curve` is already a knob's own curve in expressions.
- 2026-12-22 — Export pairing is a Match choice, By Name (default) or In Order (user).
- 2026-12-22 — The export flag is Export and Export Prefix knobs on the Curve page only; a node-tile flag is a later follow-up (user).
- 2026-12-22 — Every render, interactive included, waits for driven values rather than using the knob's own value before the first cook (user). The wait is on the render thread, abort-aware, never on the main thread.
- 2026-12-21 — Renamed Channel Network to Curve Network (user): Natron's channels are image channels. Types use `CurveNet*`, the port type is `curves`, plugin ids are `curve_*`.
- 2026-12-22 — Driven values come from a pinned published set, not from `lookup()` (planner): every reader of a source node (export or `curveNet`) reads one immutable (set, cook hash) pin. The main thread swaps it when the scheduler publishes, then invalidates the readers' content hashes. Value and hash always come from the same set, so a render that runs while a recook is in flight never caches a stale value under a new hash. Before the first publish the pin is empty and the knob reads its own value.
- 2026-12-22 — Conflicts across networks (planner): "board order" extends to the project. Networks are taken in project node order, depth first, and nodes inside each network in that network's node order. The last binding wins, with a persistent warning on every loser and on the winner.

## Freshness check (2026-12-24, against F32 860714d232)

Applies on top of each task's approach; implementers read this section.
- P1.T1: `pin()` subscriptions must request the frames renders read (unbounded generators cook on demand since M488; `Published` has a `viewSet`), or pass `CurveNetDemand`. Add an abort-aware `CurveNetReadPins::waitFor(node, hash, abort)` here (used by P2.T6); `pin()` itself stays non-blocking.
- P1.T2: fold the override at the top of `getDimensionContentHashRecursive` (before the master/link branch, Knob.cpp ~9031) and check it before `getMaster` in `getValue` (KnobImpl.h ~896); mirror every `hasDrivers()` test (`KnobHolder::getHasAnimation` ~11877, time-independence ~4801). Tests/ root is not globbed: register the test in Tests/CMakeLists.txt beside KnobDriver_Test.cpp or place it under Tests/Engine/.
- P1.T4: keep `getCurveDriver` docs distinct from Param's existing context-variable driver API (`setDriver`/`hasDriver`/`getDriverVariable`, PyParameter.h ~363).
- P2.T3: register per node like `registerCurveNetFetchPlugin` (calls in AppManager.cpp ~2415-2440), `NetworkNodeLayout` pattern; `CurveNetSampleSet::sample(name, frame, double*)`.
- P2.T4: menus come from `layout.category` + Gui/GuiPrivate.cpp toolbar table (~1026), not tabtabtab; edit Tests/gui/curve_network_toolbar.py (CATEGORIES/UNLISTED/BUTTON_COUNT) and add `curve_Export` to CurveNetDocs_Test.cpp's list.
- P2.T5 (size L): `addCurvePage` now adds layout attributes per `CurvePageKind` (CurveNetNode.cpp ~331) — add `export`/`exportPrefix` in both Generator and Operator branches; the Curve VOP (`CurveKernelGraph`, a `CurveNetCookable`, own Curve page ~226) gets the same knobs through a shared helper; also the Output node.
- P2.T6 (size L): name the render entry where knob state is pinned; render-thread wait via `waitFor` inside the override path, plus the command-line wait before writers start (`startWritersRenderingFromNames` AppInstance.cpp ~2306, `startWritersRendering` ~2386).
- P3.T1: `ExpressionReadRecorder` stores no time; take knob/time/view from PyRFV's `t_expressions` (PyRFV.cpp ~59, `PyRFV::ExpressionScope`) via an accessor.
- P4.T1: size L (six widget files + stylesheet + settings).
- P4.T3: make sure `Gui/CurveNetEditorContext.cpp`'s own scheduler subscription doesn't plot driven rows twice.
- P4.T4: the Dope Sheet has no locked-row mechanism; add the driven-key skip to each command and to selection.

## Phase 487.1: Override Hook In The Knob Core

- [x] M487.P1.T1 — Publish the cook hash with each set, and add the read pins
  - files: `Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.{h,cpp}` (add `U64 hash` to `Published`, the content hash the set was cooked for), new `Engine/Nodes/Network/CurveNet/CurveNetReadPins.{h,cpp}`, `Engine/AppInstance.{h,cpp}` (own one beside `getCurveNetKnobDrivers()`, ~line 341 / 420), new `Tests/Network/CurveNetReadPins_Test.cpp` (globbed)
  - approach: `CurveNetReadPins` keeps one pin for each source node that some reader wants. The pin is an immutable `{CurveNetSampleSetConstPtr set; U64 cookHash; U64 serial}`, swapped atomically (`std::atomic<std::shared_ptr<const Pin>>`, C++20). `acquire(node, reader)` subscribes to the node through `CurveNetCookScheduler::subscribe()`, which keeps it cooking, and returns a handle. On each callback the main thread reads `published(node)`. If `set` and `hash` differ from the pin's, it swaps the pin and calls each reader's invalidate callback. A reader is a `std::function<void()>`, held weakly. `pin(node)` works from any thread, never cooks and never waits. A failed cook keeps the last good pin, matching the scheduler's rule. Main-thread-only API, except `pin()`.
  - verify: `CurveNetReadPins.EmptyUntilFirstPublish`, `.SwapsOnPublishAndInvalidatesReaders`, `.FailedCookKeepsLastPin`, `.ConcurrentPinReadDuringSwap` (TSan-clean loop), `.HandleDropUnsubscribes`; `CurveNetCookScheduler.PublishedCarriesCookHash`. Old gtest rules: no GTEST_SKIP, no ASSERT_TRUE(ptr).
  - size: L

- [x] M487.P1.T2 — Add per-dimension value overrides to `KnobHelper`
  - files: new `Engine/KnobValueOverride.h` (abstract, no CurveNet include), `Engine/Knob.h`, `Engine/Knob.cpp`, `Engine/KnobImpl.h`, new `Tests/KnobValueOverride_Test.cpp`, `Tests/CMakeLists.txt` if not globbed
  - approach: `class KnobValueOverride { virtual bool valueAt(double time, double* out) const = 0; virtual void appendContentHash(ContentHasher&) const = 0; }`. It is immutable and MT-safe. Change it by setting a new one, as with `KnobDriver`. `KnobHelper::setValueOverride(int dim, const KnobValueOverridePtr&)` and `getValueOverride(dim)` are guarded by a mutex, with an atomic `hasValueOverrides` fast path mirroring `hasDrivers` (`Knob.cpp:654-656`). `Knob<T>::getValue` and `getValueAtTime` check the override first, before `getValueFromDriver`. Int and bool round as `getValueFromDriver` does (`KnobImpl.h:924-948`), and string knobs ignore overrides. `getValueAtWithExpression` and `getRawCurveValueAt` stay raw, because the curve editor plots the keys. Fold `appendBool(has)` plus `override->appendContentHash` into `getOwnDimensionContentHash` next to the driver block (`Knob.cpp:10005-10012`). `isKnobValueTimeIndependent` (`Knob.cpp:4791`) returns false while an override exists. `getContentHashDependencies` reports `readsOutsideKnob`. Setting or clearing calls `invalidateContentHash()`, recomputes animation level and emits a new `KnobSignalSlotHandler::s_valueOverrideChanged(int dimension)`. Overrides are never saved. Keys, expression and the static value are never written.
  - verify: `KnobValueOverride.WinsOverKeysExpressionDriverAndLink`, `.ClearRestoresKeysBitwise`, `.HashMovesAndReturns` (hash with override ≠ without; clearing restores the original hash exactly), `.IntAndBoolRound`, `.StringKnobIgnores`, `.NotTimeIndependent`; existing `KnobContentHash*`, `LazyHash*`, `HashInvariants*` still pass.
  - size: L

- [x] M487.P1.T3 — Refuse user edits on overridden dimensions in the engine
  - files: `Engine/KnobImpl.h` (`setValue` ~1281, `setValueAtTime` ~1716, `setKeyFrame` ~2509, delete-key and remove-animation paths), `Engine/Knob.cpp` (remove-animation helpers, `setExpression`), `Tests/KnobValueOverride_Test.cpp`
  - approach: For a dimension with an override, writes whose reason is `eValueChangedReasonUserEdited` or `eValueChangedReasonNatronGuiEdited` return `eValueChangedReturnCodeNothingChanged` and change nothing. One message goes through a new `KnobHolder` hook, `onDrivenEditRefused(knob, dim)`, which by default calls `getApp()->showStatusMessage(...)` with "<Node.knob> is driven by <network>; edit it in the network or turn the export off". The text gets the driver path from `CurveNetKnobDrivers::getDriver()`. Plugin, internal and load writes still reach the stored value, which has no effect while the override stands. First find out which reason viewer overlay drags use (`Engine/OverlaySupport*`, `Gui/HostOverlay*`, OFX `OfxParamInstance`). If it is the plugin reason, refuse at the overlay's write entry instead of widening the rule.
  - verify: `KnobValueOverride.UserEditRefusedKeysUntouched`, `.GuiEditRefused`, `.InternalWriteStillStored`, `.SetExpressionRefusedForUser`.
  - size: M

- [x] M487.P1.T4 — Python side of the driven state
  - files: `Engine/PyParameter.{h,cpp}`, `Engine/typesystem_engine.xml`, new `Tests/Network/CurveNetDrivenPython_Test.cpp`
  - approach: `Param.setValue*`, `setValueAtTime*`, `setExpression` and key edits on a driven dimension raise `RuntimeError` with the T3 message. They do not fall silent. Note that Python currently writes with `eValueChangedReasonNatronInternalEdited` (`PyParameter.cpp:1411`), so the check belongs here, not in T3. Add `Param.getCurveDriver(dimension=0)`, which returns the driving node's fully qualified name or None, read from `CurveNetKnobDrivers`. Reads (`getValue`, `get`) return the overridden value through T2 with no change. Refusing through a define-ownership binding clears the Python error, so raise via inject-code early return in the typesystem.
  - verify: `CurveNetDrivenPython.SetValueRaises`, `.GetValueReturnsDriven`, `.GetCurveDriverNamesNode` (test-only override plus `setDriven`).
  - size: M

## Phase 487.2: Exports

- [x] M487.P2.T1 — Move Fetch's knob-path parsing and resolution into a shared helper
  - files: new `Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.{h,cpp}`, `Engine/Nodes/Network/CurveNet/CurveNetFetch.{h,cpp}`, new `Tests/Network/CurveNetKnobPaths_Test.cpp`
  - approach: This is a pure refactor. Move into free functions, or a small class taking the reading node: path parsing (`Node.knob[.dim]`, `Group.Node...`, `app.`), the scope walk (`CurveNetFetch::scopes`/`findNode`/`locate`), `*`/`?` expansion over animatable numeric knobs in node order, dimension naming (`translate_x`), and the rename rewrite. Fetch's behaviour, errors and docs stay byte-identical. The cycle search stays in Fetch.
  - verify: all `CurveNetFetch*` tests pass unchanged; `CurveNetKnobPaths.ParsesAndResolvesLikeFetch`, `.WildcardsInParameterOnly`, `.NearestScopeWins`, `.RenameRewritesText`.
  - size: L

- [x] M487.P2.T2 — Add the project export registry
  - files: new `Engine/Nodes/Network/CurveNet/CurveNetExports.{h,cpp}`, `Engine/AppInstance.{h,cpp}`, `Engine/Project.cpp` (load end and close, beside the scheduler calls ~3781-3851), new `Tests/Network/CurveNetExports_Test.cpp`
  - approach: Main-thread registry. An exporting node registers a binding: its node, a list of (curve name, target knob, dimension), and whether it is active. Recompute is batched through the event loop. It (1) orders bindings by project order and resolves conflicts by the board-order rule, posting a persistent warning on both nodes (`Node::setPersistentMessage`, warning type) that names the other. (2) It refuses a target whose node is inside the exporting network, or whose dimension already depends on that network: an expression or link that reads any of its nodes, a `curveNet` read once P3 exists, found via `Node::hashDependsOn` and the dimension's expression dependencies. The refusal is a persistent error naming the knob. (3) It calls `CurveNetKnobDrivers::setDriven(node, dims)` before installing overrides, per that class's contract. (4) It installs a `KnobValueOverride` whose `valueAt` reads `CurveNetReadPins::pin(node)->set->sample(curve, time)`, falling back to false while the pin is empty, and whose hash folds (driver node script path, curve name, pin cookHash, pin serial). It holds a `CurveNetReadPins` handle whose callback re-sets the override and so invalidates the hash. Deactivating or deleting the network clears its overrides, and posts one status message plus an error-log line: "Deleting <net> stopped driving N parameters". Undoing the deletion restores them through the `CurveNetKnobDrivers` restore path. Nothing is saved: the bindings come from the exporting nodes' knobs.
  - verify: with a test-only exporting node: `CurveNetExports.OverridesAndRestores`, `.LaterInBoardOrderWinsWarnsBoth`, `.ExpressionReadingNetworkRefused`, `.TargetInsideNetworkRefused`, `.DeleteNetworkUndrivesWarnsOnceUndoRestores`, `.HashFollowsPublish`, `.FetchOfDrivenKnobStillRefused` (the M486 path sees `setDriven`).
  - size: L

- [x] M487.P2.T3 — Add the Export node `curve_Export`
  - files: new `Engine/Nodes/Network/CurveNet/CurveNetExport.{h,cpp}`, `Engine/AppManager.cpp` (~2358-2363 registration), new `Tests/Network/CurveNetExport_Test.cpp`
  - approach: A `CurveNetNode` with one input, passing that input's set through (`passesFirstInputThrough()` true; its cook copies nothing). Knobs, with labels in the readable form of the script names: `active` (Active, default on), `targets` (Targets, a list of paths in Fetch syntax via P2.T1, with wildcards in the parameter part; it takes no expression, as Fetch's knobs does), `curves` (Curves, a name pattern over the input's curves, default `*`), and `match` (Match: By Name, the default, pairs a curve with the target dimension of the same Fetch-style name such as `translate_x`; In Order pairs them positionally, and a count mismatch is an error stating both counts). Registers its binding with `CurveNetExports` on knob change, load and publish. Follows renames and deletions through `setReadDependencies()` and `onReadDependenciesChanged()`, as `CurveNetFetch` does.
  - verify: `CurveNetExport.ByNameMapsTranslateX`, `.InOrderCountMismatchErrors`, `.InactiveRestoresKeys`, `.RenameTargetRewritesTargets`, `.PassesInputThrough`, `.SaveLoadKeepsExport` (project round trip through the existing Tests/Network load helper; driven again after load, keys untouched).
  - size: L

- [x] M487.P2.T4 — Docs, icon and menus for `curve_Export`
  - files: new `Engine/Nodes/Network/CurveNet/docs/CurveNetExport.md`, `Engine/CMakeLists.txt` (~230 and ~297-300 doc resource alias `curve_Export.md`), new `tools/icons/src/CurveNetExport.svg`, `Gui/Resources/Images/NativeNodes/CurveNetExport.png`, `Gui/Resources/TabTabTab/tabtabtab_natron.py`, `Tests/Network/CurveNetDocs_Test.cpp` if it lists nodes
  - approach: Mirror `CurveNetFetch.md` sections: what it does, Knobs, Matching, Conflicts, Cycles, Errors, quoting each error string verbatim from P2.T2/T3. Never mention other applications. Icon drawn in the style of the five M486 icons. Node in the network's tab menu.
  - verify: `CurveNetDocs*` passes; `Tests/gui/node_icons_present.py` and `curve_network_toolbar.py` pass with the new node.
  - size: M

- [x] M487.P2.T5 — Export flag on every curve node
  - files: `Engine/Nodes/Network/CurveNet/CurveNetNode.{h,cpp}` (`addCurvePage` ~300-330, `knobChanged`, `onKnobsLoaded`), `Engine/Nodes/Network/CurveNet/docs/*.md` (one shared paragraph each), `Tests/Network/CurveNetNode_Test.cpp`
  - approach: The Curve page gains `export` (Export, bool, default off, not animatable) and `exportPrefix` (Export Prefix, a node path resolved like a Fetch path's node part). While on, the node registers a By Name binding: every curve of its published set goes to `<prefix>.<knob dimension of that name>`, and names with no match are listed in a warning. Neither knob counts towards the cook hash. Hide both on `curve_Output` and `curve_Export`, which has its own.
  - verify: `CurveNetNode.ExportFlagDrivesByName`, `.ExportFlagOffRestores`, `.UnmatchedNamesWarn`, `.ExportKnobsDoNotRecook`.
  - size: M

- [x] M487.P2.T6 — Every render waits for driven values
  - files: `Engine/AppInstance.cpp` (`startWritersRendering` ~2373, `startWritersRenderingFromNames` ~2293), the render entry that reads knob values for a frame (find where a render pins its knob state; the read-pin acquire point), `Engine/Nodes/Network/CurveNet/CurveNetReadPins.{h,cpp}`, `Tests/Network/CurveNetExports_Test.cpp`
  - approach: A render, interactive or command-line, never sees a driven knob's own keys: before it reads a driven value it waits until that pin is published for its node's current hash, or has failed. A failure aborts the render with the node's error. The wait happens on the render's thread, never the main thread (the cook itself runs on the scheduler's thread, so nothing waits on the GIL or the event loop of the waiter). The wait is abort-aware: a cancelled or superseded render returns promptly (poll the abort flag with a short timed wait, like the cancel-aware GPU fence wait). Command-line renders wait on the main thread before starting, running the event loop and releasing the GIL as `quitCooksOf` does. The viewer shows its usual rendering state while it waits; the UI stays responsive.
  - verify: `CurveNetExports.BackgroundRenderSeesDrivenValueOnFirstFrame` (load, then render one frame immediately; the pixel equals the exported value), `CurveNetExports.InteractiveRenderWaitsForFirstCookAndCancelsPromptly` (a render started before the first publish returns the exported value; aborting it mid-wait returns within 100 ms).
  - size: M

## Phase 487.3: curveNet() In Python Expressions

- [x] M487.P3.T1 — Add `curveNet(path, frame=None)` to the expression namespace
  - files: new `Engine/PyCurveNet.{h,cpp}` (C-API callable, mirroring `PyRFV::ensureDeclared`, `Engine/PyRFV.cpp:403-412`), `Engine/Knob.cpp` (`declarePythonVariables` ~3355: bind `curveNet` beside `rfv`), `Engine/CMakeLists.txt` if not globbed, new `Tests/Network/CurveNetExprFunction_Test.cpp`
  - approach: The path is `<network>/<node>/<curve>`, or `<network>/<curve>` for the network's Output. `<network>` is a node path, `Group.net1` allowed, resolved from the evaluating knob's group outwards as in P2.T1. `frame` defaults to the evaluation time, sub-frames included, so `curveNet("net1/wave1/tx", frame - 2)` works. The function finds the evaluating knob through `ExpressionReadRecorder`'s thread-local (`Engine/Knob.cpp:3425`) and reads `CurveNetReadPins::pin()`. Before the first publish it returns the curve node's default value, documented as such. Unknown network, node or curve raises `NameError` naming the missing part. It does not shadow `curve` (`Knob.cpp:3375/3383`).
  - verify: `CurveNetExprFunction.MatchesExportAtSubFrames` (0.25 steps, bitwise equal to `CurveNetSampleSet::sample`), `.OutputShortForm`, `.FrameArgument`, `.UnknownPathRaisesNameError`, `.GroupQualifiedNetwork`.
  - size: L

- [x] M487.P3.T2 — `curveNet` reads feed the hash and refuse cycles
  - files: `Engine/Knob.cpp` (`Expr` struct ~491, `parseListenersFromExpression` ~3591, `getDimensionContentHashRecursive` ~9014, dependency removal ~5223), `Engine/Knob.h` (`ExpressionReadRecorder`), `Engine/PyCurveNet.cpp`, `Engine/Nodes/Network/CurveNet/CurveNetExports.cpp` (cycle check gains `curveNet` reads), `Tests/Network/CurveNetExprFunction_Test.cpp`
  - approach: `Expr` gains `curveReads`, a list of (NodeWPtr source, pin handle). Literal `curveNet("...")` calls are registered at parse time, mirroring `extractMetadataReads` (`Knob.cpp:3169`). Non-literal paths are registered at evaluation through a new `ExpressionReadRecorder::recordCurveRead(node)`. `getDimensionContentHashRecursive` folds each source's pin cookHash and serial, like `metadataDependencies` (`Knob.cpp:9083`). The pin callback invalidates the knob. `curveNet` reads make `isKnobValueTimeIndependent` false. Refuse as an expression error: a `curveNet` read of a network that drives this same dimension (export plus `curveNet` on one knob), or a `curveNet` read from a knob inside the read network. Clearing the expression drops the pins.
  - verify: `CurveNetExprFunction.HashMovesOnRecook`, `.CachedFrameInvalidatedOnPublish` (render, edit the Wave, render again, different hash and value), `.DynamicPathRegistered`, `.ReadOfDrivingNetworkRefused`, `.ClearExpressionReleasesPin`; `HashInvariants*` and `HashPluginSweep*` pass.
  - size: L

## Phase 487.4: Driven State In The GUI

- [x] M487.P4.T1 — Driven colour and read-only fields
  - files: `Engine/Settings.{h,cpp}` (`drivenColor`, Driven Color, beside `_exprColor` ~901), `Gui/Gui20.cpp` (~163-232: new `%14`), `Gui/Resources/Stylesheets/mainstyle.qss` (`[animation="4"]` for `ClickableLabel`, `SpinBox`, `LineEdit`, combo and check box, mirroring the `="3"` rules ~265-273, 626-628, 654), `Gui/KnobGui.{h,cpp}` (~312), `Gui/KnobGui20.cpp` (~543, ~680), `Gui/KnobGuiValue.cpp` (`setBoxAnimation`/`setBoxReadOnly` ~244-260), `Gui/KnobGuiBool.cpp`, `Gui/KnobGuiChoice.cpp`, `Gui/KnobGuiPrivate.h`
  - approach: Animation value 4 means driven, and it wins over 3 (expression) and the key levels. KnobGui connects `s_valueOverrideChanged` and reflects it per dimension: colour 4, read-only fields, and a tooltip line "Driven by <net>/<node>". Clearing the override restores the previous level from `getAnimationLevel` and expression state. The default colour is distinct from expression, keyframe and link colours. Engine values are shown exactly.
  - verify: new GuiTests `DrivenKnobGui.ColourAndReadOnlyFollowOverride`, `.ClearRestoresExpressionColour` (test-only override; the property `animation` reads 4 and then 3).
  - size: M

- [x] M487.P4.T2 — Go To Curve Network action
  - files: `Gui/KnobGui.cpp` (`createAnimationMenu` ~559, beside "Show in curve editor" ~689), `Gui/KnobGui.h`
  - approach: Shown only for a driven dimension. It selects the driving node inside its network, opens the network in the node graph as entering a group does, and opens the node's settings panel. Driven dimensions also hide or disable the keyframe and expression menu items that would edit.
  - verify: GuiTests `DrivenKnobGui.MenuHasGoToNetworkOnlyWhenDriven`, `.GoToSelectsDriver`.
  - size: M

- [x] M487.P4.T3 — Curve editor shows the driven curve over inactive keys
  - files: `Gui/CurveGui.{h,cpp}` (`KnobCurveGui`), `Gui/CurveWidget.cpp`, `Gui/CurveNetCurveGui.{h,cpp}` (reuse `buildCurveNetPlot`), `Gui/CurveEditor.cpp`
  - approach: For a driven dimension, `KnobCurveGui` draws the pinned curve with `buildCurveNetPlot` in the driven colour, and draws the knob's own keys and segments dimmed (the M486 dimmed-plot treatment). `isEditable()` returns false while driven, so key selection, moves, adds and deletes skip it, as for read-only plots. Repaint on `s_valueOverrideChanged` and on pin swaps.
  - verify: GuiTests `DrivenKnobGui.CurveEditorKeysNotEditableWhileDriven`, `.CurveEditorEvaluateIsDriven` (sampled y equals `getValueAtTime`).
  - size: L

- [x] M487.P4.T4 — Dope Sheet treats driven keys as inactive
  - files: `Gui/DopeSheetView.cpp`, `Gui/DopeSheet.{h,cpp}` (`DSKnob`), `Gui/DopeSheetEditorUndoRedo.cpp`
  - approach: A driven dimension's row label takes the driven colour. Its keys draw dimmed and are skipped by selection, move, warp and delete commands, as locked rows are. The keys are still shown, untouched.
  - verify: GuiTests `DrivenKnobGui.DopeSheetMoveSkipsDrivenKeys` (select all, move; driven keys unchanged).
  - size: M

- [x] M487.P4.T5 — End-to-end GUI script and screenshots
  - files: new `Tests/gui/curve_export_driven.py`
  - approach: Under the GUI harness at 1920x1080: build CurveNetwork → Noise → Export targeting `Transform1.translate.x`. Assert the spin box property `animation` is 4 and read-only. Assert the viewer overlay handle position equals the driven value at two frames. Check that a drag on the handle is refused and the keys are unchanged. Check the curve editor and Dope Sheet rows. Check that Go To Curve Network enters the network. Set Active off and confirm the keys are bitwise restored. Delete the network and check for one status message. Undo and check the knob is driven again. Save one screenshot per state (knob panel driven, curve editor, Dope Sheet, context menu) as separate files for F32's UAT. Do not use `parentItem()`, and use `.set(x, y)` for 2D knobs.
  - verify: the script passes in the gate with explicit `--gui Tests/gui/curve_export_driven.py`; four screenshots produced.
  - size: M

**Verification gate:** One build per phase, with the full ctest. At the end, PR CI must be green, including debug asserts. In the `Tests` executable, `CurveNet*:KnobValueOverride*:KnobContentHash*:LazyHash*:HashInvariants*:HashPluginSweep*` must pass. In `GuiTests`, `DrivenKnobGui*:CurveNetCurveGui*:CurveNetworkUndo*` must pass. GUI scripts run with explicit `--gui`: `Tests/gui/curve_export_driven.py`, `Tests/gui/curve_network_workflow.py`, `Tests/gui/curve_editor_rows.py`, `Tests/gui/curve_net_view.py`, `Tests/gui/node_icons_present.py`, `Tests/gui/m424_python_set_expression.py`. `tools/bench/hash_bench.py` and `tools/bench/gui/run.sh --xvfb` are compared A/B against a fresh main AppImage. Both are required because `Engine/Knob*` changes, and the result goes in `## Decisions`. P4.T5's screenshots go one file each into F32's collected UAT.
- 2026-12-24 — Phase 487.1 landed in 76d075a828 (unbuilt). Tests run as KnobValueOverrideTest.* (the fixture name KnobValueOverride clashes with the engine class). Plug-in overlay writes are refused on driven dims only during an overlay drag.
- 2026-12-25 — Phase 487.2 landed (unbuilt). curve_Output gets no Export knobs (it has no Curve page; the task text wins over the freshness note). A flag export's targets are known only after the node first publishes, so a render before that doesn't wait for it.
- 2026-12-25 — Phase 487.3 landed (unbuilt). Open for review: curveNet path resolution calls main-thread-documented lookups (CurveNetKnobPaths::findNode, getNodeByFullySpecifiedName) from render threads; a cycle through a third knob is refused only when exports recompute.
- 2026-12-25 — Phase 487.4 landed in 2cb1d90e1e (unbuilt). GuiTests' DopeSheetMoveSkipsDrivenKeys became DopeSheetSelectionSkipsDrivenKeys (the move command needs a real Dope Sheet editor; the GUI script covers the edit path).
- 2026-12-25 — Gate 6: stopping an export (Active off, delete) now removes its overrides at once instead of on the queued recompute, so the knob never reads exported values while nothing drives it. An overlay drag on a partly driven knob is refused per dimension (T3's rule): undriven dimensions, e.g. translate.y with only x exported, still take the drag.
- 2026-12-25 — Gates 7-8: curve editor framing now fits a driven curve's plot together with its keys, and the knob's own keyed curve draws dimmed (evaluateOwn) under the driven plot. Fixed an old framing bug on the way: Frame Selected on any keyed curve merged into an empty rect at (0,0), so it always framed the origin; keys at 100..200 now frame 100..200, not 0..200.
- 2026-12-25 — Screenshots approved (user), with one addition: the node graph draws a line from the driving Curve Network to each node with a driven knob, reusing the existing link/expression line mechanism as much as possible (user).
- 2026-12-25 — The curve-export graph line uses the same purple as the driven knob's field, from the same colour source (user).
- 2026-12-25 — Purple export-line screenshot approved (user).

**Shipped:** 2026-12-26 — PR #823 squash-merged into feature/f32-channel-networks as f24ef00cf5 (PR CI 51916597253 green after the debug-assert fix 4e11362707).
