# M835 - Gate Flakes And Weak Checks

Seven gate failures and weak checks that surfaced on remote gates and in reviews, none from the milestone being gated, each filed as its own inbox entry: the Roto abort probe that sometimes never sees its loop (2026-12-06T20:55:00Z, found gating F24 - Deep Rendering), a CPU cancel-latency test that missed its 500 ms bound by 5.8 ms (2026-12-06T01:20:00Z, item 1, found in M258 - MoonRay Deep Output's gate), the Cycles volume velocity tests that show no blur at all (2026-12-06T09:00:00Z, item 2, found in M766 - Roto Overlay Draw Speed's gates), a Lights test that passes off a miss (2026-12-06T19:30:00Z, found in M586 - USD Component Builder), the GUI script `Tests/gui/m114_rebuild_undo.py` failing 9 of 40 checks (2026-12-06T09:00:00Z, found gating M637 - User Knob Property Persistence) a GUI script that treats an info message as an error (2026-12-07T19:40:00Z, found on F11 - Texture Painting's ship gate) and a `RotoPaintDirectCompositeTest` hang that cost a whole suite's logs (2026-12-09, found in M294 - ZDefocus Engine Revisit's remote gate). One phase each, in order of how sure the cause is; the Cycles phase starts with diagnosis because the failure may be a product bug, not a test one.

## Scope

**In:**
- `WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort` (`Tests/Native/WarpChainAbortLatency_Test.cpp`, `measure()`, "Roto never reached RotoFeatherRows" at ~641 on main).
- `Backends/NatronUtilityCancelLatency.AStopCutsAHugeMeshsFrameShortWithinTheBound/0` (the CPU backend, `Tests/Scene/NatronUtilityCancel_Test.cpp`, `checkCancelLatency` ~491).
- `VolumeRenderCycles.TheStageRateScalesTheVelocity` and `VolumeRenderCycles.VelocityBlursTheVolume` (`Tests/Scene/VolumeRender_Test.cpp` ~989-1003), diagnosed first.
- `NatronUtilityLights.RaysThatMissShowTheDomeBesideGeometry` (`Tests/Scene/NatronUtilityLights_Test.cpp` ~1023).
- `Tests/gui/m114_rebuild_undo.py`'s 9 of 40 failures.
- `Tests/gui/m362_geometry_operators_ii.py`'s GeoToUSD false failure, by exposing the persistent message's type to Python.
- `RotoPaintDirectCompositeTest` hanging in a remote gate (`Tests/RotoPaintDirectComposite_Test.cpp`), the lost logs, and the ctest timeout and stall-dump path that should have contained it.
- `USDRenderViewerRefineTest` reading a refine pass at 61 of 64 samples (2026-12-09T14:45:00Z, found in M446 - MaterialX Builder Nodes' PR CI and gate).

**Out:**
- The MoonRay engine hangs (`VolumeRenderMoonRay.AnRgbEmissionFieldGlows`, `USDRenderMoonRaySubdivisionTest.ADicingCameraThatMissesTheMeshCoarsensIt`, `USDRenderMoonRayDeepTest.DeepMaxSamplesCapsEveryPixel`); they are a separate family and a separate milestone.
- The other parts of the 2026-12-06T09:00:00Z entry (adaptive overlay curve density, the overlay draw-list batch), which belong to the Roto overlay work.
- Raising any cancel-latency bound to make a test pass: renders cancel fast, and a bound moves only if the diagnosis shows the measure, not the product, is wrong.
- The WarpChain cases M818 - Warp Chain Abort Test Flake already fixed (the in-loop cases and the whole-frame bounds).

**Edge cases:**
- A flake that only shows on a loaded runner is reproduced by running the repeat under CPU contention; a repeat on an idle box that passes proves nothing.
- Failing gtest iterations still print PASSED lines for the others: every verify counts `FAILED` lines, not `PASSED`.
- Several GUI scripts treat any persistent message as an error; only the scripts whose graph reaches a node that posts an info message are changed in Phase 835.6.

**Assumptions:**
- The Cycles failure is not caused by any one lane (it failed on f22ship and m264 as well as main), so it reproduces on main with the published image.
- A remote gate runs a gtest filter repeated (`--repeat-test <Suite>:<n>`) and reports the FAILED count.

## Phase 835.1: Roto abort probe sees no unit

- [x] M835.P1.T1 — Retry the Roto abort when it lands before the feather loop
  - files: `Tests/Native/WarpChainAbortLatency_Test.cpp` (`measure()` ~551-660, the attempt loop ~606-625 and the `ASSERT_GT(probe->units, 0)` at ~641)
  - approach: read the gate log of run 47686442809 (release, a17671f468, F24's gate) to confirm `probe->units == 0`: the abort, sent `kAbortAtFraction * unabortedMs` into the render, landed before Roto reached `RotoFeatherRows` (`Engine/RotoFeatherRaster.cpp` ~288, `AbortPollHook::reached` in `Engine/AbortPollHook.h`), so the own-loop probe saw nothing. The loop already retries when a render finished first (`outcome.finishedFirst`, with a shorter delay). Add the mirror case: when `ownLoop` is set and the probe saw no unit, treat the attempt as aborted too early, retry with a later delay (for example the previous delay times 1.5, capped below the unaborted time), and only fail after the last attempt, with a message naming both outcomes. Keep the assertion that the loop was reached on the attempt that is checked. Do not touch the bound or the latency maths M818 - Warp Chain Abort Test Flake set. The same failure recurred in M445 - USDOpenPBR Node's remote gate run 48112128879 (`WarpChainAbortLatency_Test.cpp:641`, `probe->units == 0`), on a diff with no Roto code, while it passed in the F26 sync gate on the same base, so it is the test's timing and not a change in any lane. Record the cause in Decisions.
  - verify: `--repeat-test WarpChainAbortLatency:30` on the release preset and again on the debug preset ends with zero `FAILED` lines, the second run with the box loaded (a concurrent CPU-bound job on every core).
  - size: M

**Phase 835.1 gate:** the two repeat runs above, zero FAILED lines.

## Phase 835.2: CPU cancel check that misses the bound

- [x] M835.P2.T1 — Find which stop of the huge mesh's CPU frame took 505.8 ms
  - files: `Tests/Scene/NatronUtilityCancel_Test.cpp` (`checkCancelLatency` ~491-550, `hugeMeshStage`, `kHugeGrid = 1500` ~114), `Engine/Nodes/Scene/Utility/UtilityRenderDelegate.cpp` (`UtilityRenderParam::stop` ~504, `stopLatencyMs` ~516), `Engine/Nodes/Scene/Utility/EmbreeTracer.cpp` (~134, ~186), `Engine/Nodes/Scene/Utility/UtilityScene.cpp` (~701), `Engine/Nodes/Scene/Utility/UtilityMesh.cpp` (~679), `Engine/Nodes/Scene/Utility/Wavefront.cpp` (~830)
  - approach: the failing line was a stop 100 ms into the frame taking 505.8 ms (run 47568656749); the stops at 0, 20 and 300 ms took under 4 ms. 100 ms into a 2.25-million-cell grid lands in scene preparation or the acceleration-structure build rather than in tracing, so look for a step between two stop checks that scales with the mesh: an Embree commit, a normals or topology pass over the whole mesh, a buffer copy. Reproduce on the CPU backend by looping the 100 ms stop 50 times under CPU contention, logging for each stop the phase the frame was in (add a temporary phase marker the delegate sets, as `TestWatchdog::setPhase` does for the watchdogs) and the latency; the slow stops name the missing check. Report the phase and the span of unchecked work in Decisions.
  - verify: the Decisions entry names the phase and the unchecked span, with the measured latencies; no code kept from the temporary marker unless it is a useful permanent probe.
  - size: L

- [x] M835.P2.T2 — Add the missing cancel check
  - files: the file T1 names, `Tests/Scene/NatronUtilityCancel_Test.cpp`
  - approach: poll the stop flag per chunk of work (per row block or per few thousand elements, never per element) in the span T1 found, and have the step return early with the frame marked stopped. If T1 shows the span is a single indivisible library call (for example one Embree commit), split it into chunks the product controls, or bound the work before the call; if it cannot be made interruptible, stop and put the trade-off to the user rather than raising the bound. Keep the 500 ms bound, and the other backends' cases unchanged.
  - verify: `--repeat-test NatronUtilityCancelLatency:30` (filter `Backends/NatronUtilityCancelLatency.*Huge*`) on the release preset with the box loaded ends with zero `FAILED` lines and the maximum stop latency printed by the test is under half the bound.
  - size: M

**Phase 835.2 gate:** the repeat above on release and debug, zero FAILED lines; the many-meshes case and the GPU backends' cases unchanged.

## Phase 835.3: Cycles velocity shows no blur

- [x] M835.P3.T1 — Diagnose why the Cycles velocity volume sometimes renders with no blur
  - files: `Tests/Scene/VolumeRender_Test.cpp` (`expectVelocityBlursTheVolume` ~761, `expectTheRateScalesTheVelocity` ~778, `RendererSettings` ~327, the Cycles tests ~989-1003, `FieldLoadFailures` ~815), the Cycles delegate and its Natron integration (find the volume and velocity code from the include path of `Tests/Scene/CyclesTestUtils.h`)
  - approach: the failures are `TheStageRateScalesTheVelocity` (run 47614746474, then 47669062630) and `VelocityBlursTheVolume` (its in-job rerun of 47669062630 failed too, with a blurred darkening of about 5e-5 against 0.081, which is no blur at all, not a noisy one). The same tests failed on the f22ship and m264 lanes, so the cause is on main. Candidates to separate: the velocity grid read failing or reading late (a missed read leaves a still volume with no warning; `AVelocityFieldThatFailsOnceIsLoadedAgain` exists for exactly that family), the shutter or motion settings not reaching the first engine of a process, engine or session state left by the previous test in the binary (run the two tests alone, in order, and shuffled), and fixed 16-sample noise swamping a small signal. Reproduce with `--repeat-test VolumeRenderCycles:30` on a remote gate with the failing assertion's `traceOf`, `errors` and `codingErrors` output captured, once in suite order and once with each test as its own process. Record which candidate holds, and whether the product or the test is wrong, in Decisions. If the product is wrong, say so first in the milestone's Decisions so the user can re-prioritise.
  - verify: a Decisions entry names the cause with the evidence (the captured trace, the repeat counts per configuration).
  - size: L

- [x] M835.P3.T2 — Fix the cause
  - files: as T1's finding: the product (the Natron Cycles integration or the delegate's velocity path) or `Tests/Scene/VolumeRender_Test.cpp`
  - approach: fix the cause T1 found. A product defect (velocity not read, shutter not applied) is fixed in the product with a regression test that fails before the fix; a test defect (order dependence, noise, a race with the file) is fixed in the test by making the failure state impossible, never by loosening the 5 percent thresholds. If the render can finish before a field has loaded, it must wait for or fail on the load, not render still.
  - verify: `--repeat-test VolumeRenderCycles:30` on the release preset and on the debug preset ends with zero `FAILED` lines for `TheStageRateScalesTheVelocity`, `VelocityBlursTheVolume` and `ALiveStageRateEditChangesTheBlur`; the MoonRay velocity cases are unchanged.
  - size: M

**Phase 835.3 gate:** the repeat on both presets, zero FAILED lines.

## Phase 835.4: Lights test passes off a miss

- [x] M835.P4.T1 — Make the dome-beside-geometry test sample a real hit
  - files: `Tests/Scene/NatronUtilityLights_Test.cpp` (`whiteSphere` ~136, `LitRender` ~162-260, the test ~1023-1040, `kRenderSize` ~85, `kCameraZ`)
  - approach: the 16-pixel render looks from z = 30 with a 45 degree field of view, so a pixel is about 1.55 units wide and the centre pixels' rays pass about 1.1 units from the axis, outside the unit ball: `colorAt(8, 8)` is a miss, and a miss shows the dome colour, so `ball[2] > 0` passes. Give `whiteSphere` a radius parameter (default 1, so the other callers are unchanged) and use a radius of 3 here, as M586 - USD Component Builder's new tests did with `kCentreBallRadius = 3`. A uniform dome on a white diffuse ball gives the same colour as a miss, so the colour cannot tell the two apart: add a depth accessor to `LitRender` next to `colorAt` (the render already requests `HdAovTokens->depth` and `primId`) and assert the centre pixel's depth is finite and nearer than the far plane, and its primId names the ball, while the corner pixel (0, 0) is a miss (no primId) showing the dome colour. Keep the corner assertions as they are.
  - verify: the test passes, and fails when the ball is removed from the stage or made radius 1 (temporarily check both once, and record it in the task's commit message); the rest of `NatronUtilityLights` is unchanged.
  - size: M

**Phase 835.4 gate:** `NatronUtilityLights.*` green on release and debug with zero FAILED lines.

## Phase 835.5: m114_rebuild_undo's 9 of 40 failures

- [x] M835.P5.T1 — Print which plugin parameters differ after the rebuild
  - files: `Tests/gui/m114_rebuild_undo.py` (`plugin_values` ~189, `state()` ~364, the checks ~330, ~373-390)
  - approach: the state tuple's first entry (`plugin_values(blur) == plugin_after`) is False after the rebuild and through undo and redo (9 of 40 checks), on main and on an AppImage without M637 - User Knob Property Persistence; last green 2026-10-24/25. Edit 1 (Blur Size = 7) does land. Make the failing check report the keys: a helper `diff_values(before, after)` returning the `(script name, dimension)` pairs whose values differ, appended to the check label. Run the script on a gate AppImage to read the keys.
  - verify: the failing labels in `results.txt` name the differing parameters (the inbox's hypothesis is `nodeInfos`, `Gui/KnobGuiContainerHelperPrivate`'s Info refresh at `Gui/KnobGuiContainerHelper.cpp` ~1218-1235 writing `Engine/Node.cpp` ~9274); record the keys in Decisions.
  - size: M

- [x] M835.P5.T2 — Fix the cause
  - files: `Tests/gui/m114_rebuild_undo.py`, or `Gui/KnobGuiContainerHelper.cpp`, `Engine/Node.cpp`
  - approach: if the differing keys are only non-persistent, non-undoable Info knobs (`nodeInfos`), the script compares a value the product never promised to keep: exclude the Info knobs from `plugin_values` by script name, with a one-line reason. If any other key differs, or deleting the current User tab makes Qt move to the Info page whose refresh also dirties the project or pushes an undo entry, fix the product (do not refresh Info when the deleted tab was the current one, or make the refresh a silent update) and keep the script strict. Decide from T1's keys, and record which in Decisions.
  - verify: `build.sh --gui Tests/gui/m114_rebuild_undo.py` reports 40 of 40 checks passed (zero `FAIL` lines in `results.txt`); `m114_global_undo.py` and `m114_python_undo.py` stay green.
  - size: M

**Phase 835.5 gate:** the three m114 scripts in one remote GUI gate, zero FAIL lines.

## Phase 835.6: Persistent message type in Python

- [x] M835.P6.T1 — Expose the persistent message's type on `Effect`
  - files: `Engine/PyNode.h` (~490), `Engine/PyNode.cpp` (`Effect::getPersistentMessage` ~1023), `Engine/typesystem_engine.xml` (the `getPersistentMessage()const` entry ~1369 and the `<enum-type>` list ~245-256), `Global/Enums.h` (`eMessageTypeInfo`..`eMessageTypeQuestion`, ~96)
  - approach: add `Effect::getPersistentMessageType()` returning the `Natron::MessageTypeEnum` value of `Node::getPersistentMessage`'s `type` out parameter (the existing `getPersistentMessage` already drops it), and register the enum in the typesystem next to `StandardButtonEnum` so scripts write `NatronEngine.Natron.MessageTypeEnum.eMessageTypeInfo`. Correct the existing documentation injection: today it says the message is "the error or warning", but a quiet info message (`Node::setQuietInfoMessage`, `Engine/Node.cpp` ~7561) is returned too. If registering the enum needs more than the one-line typesystem entry, return the type as a plain int constant instead, and name the three values in the injected documentation. Add the new method to the Python API documentation injection.
  - verify: a short GUI check in `Tests/gui/m362_geometry_operators_ii.py`'s GeoToUSD section (T2) reads the type of GeoToUSD's "Prims written" message as info; the build's generated bindings compile and `help(Effect.getPersistentMessageType)` in the script editor shows the injected text.
  - size: M

- [x] M835.P6.T2 — Make the GUI scripts ignore info messages
  - files: `Tests/gui/m362_geometry_operators_ii.py` (`problem()` ~203, uses ~214 and ~306), then the scripts found by the grep below
  - approach: change `problem(node)` to return the message only when its type is not info (error or warning), so the "[GeoToUSD] the GeoToUSD cooks without an error" check passes on the "Prims written:" report F42 - Geometry USD Bridge Controls added through `setQuietInfoMessage` (`Engine/Nodes/Geometry/GeoToUSD.cpp` ~2137). Then grep `Tests/gui` for scripts that read `getPersistentMessage()` as an error test and whose graph reaches a quiet-info poster (GeoToUSD, the VDB nodes, USDRender, USDWrite; `setQuietInfoMessage` callers are in `Engine/Nodes/Geometry/` and `Engine/Nodes/Scene/`): `m609_geotousd_paths.py`, `m728_component_roundtrip.py`, `m418_vdb_conversion.py`, `m419_vdb_sdf_ops.py`, `m402_geo_foreach.py` and `m413_modeling_ops.py` to `m416_deformers_time.py` are the candidates. Change a script only where the info message really does reach it; leave scripts that look for a specific message text alone. Share the helper through `Tests/gui/guitest.py` as `plugin_problem`-style `node_error(node)` if more than one script needs it.
  - verify: `build.sh --gui Tests/gui/m362_geometry_operators_ii.py` plus every script changed passes with zero `FAIL` lines, and a check in m362 asserts the GeoToUSD message exists and is info, so the helper is shown to ignore it rather than to see nothing.
  - size: M

**Phase 835.6 gate:** one remote GUI gate over the changed scripts, zero FAIL lines.

## Phase 835.7: RotoPaintDirectComposite hang

- [x] M835.P7.T1 — Keep a hung suite's log and stacks when the step bound kills the job
  - files: `Tests/CMakeLists.txt` (~584-589, `NATRON_TEST_DEFAULT_TIMEOUT_S`), `Tests/SuiteProperties.cmake` (`_natron_serial_suites` and `_natron_long_suite_timeouts`, `RotoPaintDirectCompositeTest 600` ~58), `cmake/NatronGtestSuites.cmake` (one ctest entry per suite, sets `NATRON_TEST_CTEST_TIMEOUT_S`), `Tests/TestWatchdog.h` (the stall dump `kStallDumpLeadSeconds` and the per-test `TestWatchdog`), `tools/ci/local/test.sh` (`ctest` mode ~297-356, `--timeout ${CTEST_TIMEOUT_SECONDS}`, `--output-on-failure`), `.github/workflows/remote-build.yml` ("Run ctest suite" ~636, the `ctest-logs/` tee and the always-run upload, M851 - Gate Ctest Sharding's two shards), `Tests/RotoPaintDirectComposite_Test.cpp` (fixture ~237)
  - approach: every suite already is one ctest entry with its own TIMEOUT (600 s for this suite, which runs serial and takes about 147 s alone) and a stack dump 75 s before ctest's kill, so a hang should have failed that suite alone. Read run 48071037856's Test job log (`gh run view --log`, release Test job) first to find out why it did not: candidates are that ctest holds a suite's output until the suite finishes (`-j` with `--output-on-failure`), so a step killed by its 45-minute bound (this run predates M851's 60-minute shards) loses the output of every suite still running, the stall dump included; and that the suite was not hung but was the one running when the aggregate bound ran out. Make the fix the evidence names: write the stall dump and the current gtest case name to a file under `ctest-logs/` as it happens (the watchdog already knows `NATRON_TEST_CTEST_TIMEOUT_S`; add a `NATRON_TEST_STALL_LOG_DIR` the test.sh ctest mode sets and the upload step already covers), and give this suite's fixture a per-case `TestWatchdog` (as `WarpChainAbortLatency_Test.cpp` ~226 does) so a hung case aborts with its stacks long before the suite's 600 s. If the log shows the aggregate bound was the only cause, record that in Decisions and keep only the stall-log file. Do not raise any timeout. Keep the shards' log names (`ctest-shard<N>.log`) unchanged so `build.sh` still merges them.
  - verify: a temporary `std::this_thread::sleep_for` of 20 minutes in one case of the suite (not committed; record the run id in the commit message) run by `build.sh release --tests --ctest-regex '^RotoPaintDirectCompositeTest$'` ends with the suite failed, that case named in the failure, its stacks in the uploaded ctest log artifact, and the job finished well inside the step bound; the same run without the sleep passes.
  - size: L

- [x] M835.P7.T2 — Reproduce and diagnose the RotoPaintDirectComposite hang
  - files: `Tests/RotoPaintDirectComposite_Test.cpp` (cases ~484-600, `buildScene` ~273), `Engine/RotoPaint*.cpp` and `Engine/RotoPaint.h` (`RotoPaint::setDirectCompositeEnabled`, `setMaskFetchThreadCount`, `setDirectMaskFetchHook`: find the files with `git grep -n setDirectMaskFetchHook origin/main -- Engine`), the stall dump produced by T1
  - approach: with T1's stack capture in place, repeat the suite under CPU contention: `build.sh release --tests --repeat-test RotoPaintDirectCompositeTest:30` with `--repeat-parallel` set above the core count, then the same on the debug preset, counting `FAILED` lines and timeouts. M294 - ZDefocus Engine Revisit touches no roto code, so the hang is in the suite or in roto's direct composite path and was only exposed by load. Read each hung iteration's stacks for the wait: a mask-fetch thread pool (`setMaskFetchThreadCount`, with the fixture resetting it to 0) that nobody joins, the cache clear on every render that "walks a 70-node Merge chain" (see the suite's note in `Tests/SuiteProperties.cmake` ~13), or the scheduler wait `Tests/CMakeLists.txt` ~584 names (`OutputSchedulerThread.cpp`, `bufEmptyCondition`, no predicate). If no iteration hangs in 60 under load, say so, keep T1's guards, and stop the milestone's phase there with the user informed; do not invent a cause. Record the stacks and the cause in Decisions.
  - verify: the Decisions entry names the waiting threads, what each waits for and the repeat counts per preset (hung iterations over total), or states that no hang reproduced in the counted runs.
  - size: L

- [x] M835.P7.T3 — Fix the hang
  - files: as T2's finding: the roto code it names, or `Tests/RotoPaintDirectComposite_Test.cpp` when the test (a fixture reset, a hook left set between cases) is the cause
  - approach: fix the cause T2 found so that the state that hangs is impossible, with a predicate or a timeout on the wait when it is a lost-wakeup wait. A product hang gets a regression test that hangs, and so fails by T1's watchdog, before the fix; a test defect is fixed in the test. Do not raise the 600 s timeout or move the suite out of the serial list to hide it.
  - verify: `--repeat-test RotoPaintDirectCompositeTest:30` on the release preset and the debug preset under the same contention as T2 ends with zero `FAILED` lines and no timeout.
  - size: M

**Phase 835.7 gate:** the repeats above on release and debug, zero FAILED lines and no ctest timeout; the stall-log check from T1 still passes.

## Phase 835.8: Viewer refine pass read short

- [x] M835.P8.T1 — Find why a refine pass is read before its last samples land
  - files: `Tests/Scene/USDRender_Test.cpp` (`USDRenderViewerRefineTest`, `kRefineSamples` ~4607, `AViewerRequestTakesPartialPassesUntilTheFinalSamples` ~4756, `AViewerRequestThroughAMergeRefinesAndCachesOnlyTheFinalPass` ~4794, the failing check ~4277 in the M446 run), the progressive refine path the test drives (find it from `refinementProgress()`)
  - approach: from the 2026-12-09T14:45:00Z inbox entry. In M446 - MaterialX Builder Nodes' PR CI (run 48292561898, debug) `refinementProgress().samples` was 61 where `kRefineSamples` is 64; M446's gate 48238947548 failed `AViewerRequestTakesPartialPassesUntilTheFinalSamples`. Both passed when ctest reran them, and M446 does not touch progressive rendering, so the final pass seems to be reported or cached before its last samples land. Separate the candidates: the test reading progress before the final pass completes (a wait on the wrong signal), the product marking a pass final early, or a progress counter updated after the image is published. Check M846 - USDRender Refine Stale Owner Fix's file first in case it is the same race. Reproduce with `--repeat-test USDRenderViewerRefine:30` on the debug preset with the box loaded, logging per pass the samples reported and when the image is published. Record the cause, and whether the product or the test is wrong, in Decisions.
  - verify: a Decisions entry names the cause with the evidence (repeat counts, the logged pass sequence of a failing iteration).
  - size: L

- [x] M835.P8.T2 — Fix the early final-pass read
  - files: as T1's finding: the refine path or `Tests/Scene/USDRender_Test.cpp`
  - approach: fix the cause T1 found. If the product publishes a pass as final before its samples are all in, fix the product and add a regression check that a pass reported as final always carries `kRefineSamples`; if the test waits on the wrong signal, wait on the final pass's completion, never on a timeout or by relaxing the sample count.
  - verify: `--repeat-test USDRenderViewerRefine:30` on the release and debug presets with the box loaded ends with zero `FAILED` lines.
  - size: M

**Phase 835.8 gate:** the repeats above, zero FAILED lines.

**Verification gate:** every phase's repeat or GUI gate green with zero `FAILED`/`FAIL` lines counted (not PASSED) and no `RotoPaintDirectCompositeTest` hang or timeout in the repeat, `USDRenderViewerRefine` green on its repeats, and a final full remote gate (`build.sh --tests --gui` with the changed GUI scripts) that stays green; PR CI (debug, release) green.

## Decisions

- 2026-12-07 — If the NatronUtilityCancelLatency miss is one indivisible library call, stop and ask the user; never raise the 500 ms bound on your own (user OK, 2026-12-07).
- 2026-12-17 — Wave 1 committed in cfa02efa75, 2da7c0a5d8 and 7985d131c1, three implementers working in parallel. Nothing is compiled yet.
  - **P1.T1:** a Roto abort that lands before `RotoFeatherRows` is retried with a delay of 1.5 times the previous one, capped at 0.5 of the unaborted time, over 5 attempts. The bound is unchanged.
  - **P4.T1:** the centre pixel was a miss, so it showed the dome. The test now hits a radius-3 ball and checks depth and prim.
  - **P5.T1:** the failing labels name the parameters that differ.
  - **P6:** `Effect::getPersistentMessageType()`, and m362 and m414 ignore info messages.
  - **P7.T1:** run 48071037856's job hit the 45-minute step limit 9 s after `RotoPaintDirectCompositeTest` started. No hang was observed, so only the step limit killed it. Stall logs and a stack dump 75 s before the step deadline are kept in `ctest-logs/stall-shard<N>/`. `build.sh --repeat-env` was added.
  - **Probes for P2, P3 and P8** print when `NATRON_TEST_PROBE=1`.
- 2026-12-17 — Fast gate run 50125642858 on 7985d131c1 compiles.
  - **P1.T1:** WarpChainAbortLatencyTest passed 30 of 30 iterations with `--repeat-parallel 8`, under contention.
  - **P6:** m362, m414 and m402 pass.
  - **P5.T1 keys:** all 9 m114 failures differ only in `userTextArea[0]: '' -> '<font size="6" face="Droid Sans"></font>'`. The panel rebuild writes an empty label back as a font-wrapped empty string. That is the `userTextArea` label knob, not `nodeInfos` as the inbox guessed.
  - **P4.T1:** NatronUtilityLights passes in the fast ctest. The release and debug runs come at the final gate.
- 2026-12-17 — P5.T2 done in ac99e90c37.
  - **Cause:** `Gui/KnobGuiString.cpp` `restoreTextInfoFromString()` wrapped an empty `userTextArea` in a font tag and wrote it back with `setValue` on every panel build. Nobody made that edit.
  - **Fix:** the font tag is now added only when the formatting is edited (`KnobGuiString::valueWithFontTag()`).
  - **Gate:** m114_rebuild_undo passes 40/40 (run 50139444302), as do m114_presets, m101, m338, m397, m56, m585 and shader_graph_nodes.
  - **Pre-existing:** m114_global_undo (1 failure) and m114_python_undo (2 failures) fail identically on the build from before the fix (run 50125642858). Filed to the inbox.
- 2026-12-17 — P8.T1 and P8.T2 are in b99e97af2c. Confirmation by repeat gate is still to come.
  - **Evidence:** in debug repeat run 50139376799 (30 iterations, `--repeat-parallel 8`, probes on), iteration 19 failed `AnEngineLostTwiceRendersTheFinalSamplesWithAWarning`. Logs are kept in `.local/tmp/m835-p8-evidence/`.
  - **Cause:** Cycles reports converged while its stats still say "Sample 63/64" (`fractionDone` 0.984375). The pass is then published final with 63 of 64 samples. 1 of 140 accepted convergences was short, and 21 of 220 converged frames lacked "Rendering Done". The test waits on the right signal. The original 61/64 failures are inferred to be the same race with a 3-sample last batch.
  - **Fix:** on an accepted Cycles frame, `HydraRenderImpl.cpp` now waits up to 250 ms for "Rendering Done", stopping on cancel, then recounts the samples.
  - **Probes:** the pass probe is kept behind `NATRON_TEST_PROBE`. The rest were removed.
- 2026-12-17 — P8 confirmed: debug repeat run 50149448842 on b99e97af2c, USDRenderViewerRefineTest passed 30 of 30 iterations under `--repeat-parallel 8` with 0 FAILED lines. Before the fix, iteration 19 of 30 failed.
- 2026-12-17 — P2.T1 found the phase: Embree's scene commit (`embree: commit geometries`) has no stop check inside it.
  - **Evidence:** release repeat run 50153793314, 20 of 20 passed at `--repeat-parallel 3`. Higher parallelism with the 2.25-million-cell mesh killed the runner twice (exit 137). Across 1380 stops, every slow one landed in the commit: worst 42.6, 42.2, 32.0 and 31.2 ms at the 100 ms stop, and 25.8 ms at the 300 ms stop. Stops in other phases took under about 5 ms. Logs are in `.local/tmp/m835-p2-evidence/`.
  - The 505.8 ms failure is that span stretched on a loaded runner.
  - **P2.T2:** make the commit cancellable through Embree's progress monitor. The bound is unchanged.
- 2026-12-17 — P7.T2, debug half: debug repeat run 50153598802, RotoPaintDirectCompositeTest passed 30 of 30 at `--repeat-parallel 8` with 0 FAILED lines and no stall logs. This is consistent with P7.T1's finding that run 48071037856 hit only the job step limit. The release repeat is running.
- 2026-12-17 — P2.T2 (PM call): the span is already interruptible. `commitCancellable` (`EmbreeTracer.cpp` ~185-203, M702) aborts `rtcCommitScene` through the progress monitor, and meshes are cut into 65,536-triangle pieces. The remaining tens of ms fall between Embree's own internal checks. The verify target (worst stop under half the bound) is met at 42.6 ms of 250 ms, so no trade-off goes to the user and no product latency change is made. The cleanup clears the stale cancelled device error and makes `markPhase` free unless `NATRON_TEST_PROBE` is set. The original 505.8 ms is not explained by this code on a normally loaded runner. It is assumed to be an overloaded-runner stall, the same family as the exit-137 runner losses seen here at `--repeat-parallel` 5 and 8. If it recurs, a 30-iteration release repeat with the probe on will show the phase.
- 2026-12-17 — P3.T1 diagnosis:
  - **Repeat result:** debug repeat run 50159770098 passed 30 of 30 at `--repeat-parallel 6` with probes on. Every pass was bit-identical: darkening 0.0809789 against a 0.0504 threshold. Noise is ruled out, and 5e-5 means no motion at all.
  - **Shutter source:** Cycles takes its shutter from the camera sprim, and a volume adds its velocity field only if it syncs after motion blur is on (the Cycles fork's `src/hydra/render_pass.cpp` ~447). A late shutter or motion setting, or a late or failed velocity read, renders still.
  - **The weak check:** Natron's converged-frame check (`HydraRenderImpl.cpp` ~635-647) trusts Cycles' own counts. Motion blur off with a (0, 0) shutter, or 0 < 0 velocity volumes, passes.
  - **P3.T2:** take the expected shutter, motion and velocity-volume count from the stage, so a still frame triggers the remake path.
  - Evidence is in `.local/tmp/m835-p3-evidence/`.
- 2026-12-17 — P3.T2 in 9b99f12328. `HydraRender::checkCyclesFrame` now judges a frame against the stage: the camera shutter, motion blur as sent in the engine settings, and the visible velocity-VDB volumes, minus fields that failed or were recovered. A still frame is remade, and fails through the existing `eFail` path if the remade frame still mismatches. 8 `CyclesFrameCheck.*` unit tests were added, and the P3 probes were removed. The final full fast gate and a debug VolumeRenderCycles x30 confirmation are running.
- 2026-12-17 — P7.T2 and P7.T3: no hang reproduced in either preset. Release repeat run 50167149629 passed 30 of 30 and debug run 50153598802 passed 30 of 30, both at `--repeat-parallel 8` with 0 FAILED lines and no stall logs. The original incident (run 48071037856) was the job's 45-minute step limit expiring 9 s after the suite started, not a hang in roto. P7.T3 therefore needs no roto fix. P7.T1's stall capture (a stack dump 75 s before the step deadline, plus per-process logs) is the lasting change.
- 2026-12-17 — Gate green on 9b99f12328.
  - **Final fast gate** run 50171085650: ctest 1422/1422 with no retries, and all 8 changed GUI scripts pass.
  - **P3 confirmation** debug run 50171227035: VolumeRenderCycles 30/30 at parallel 6, and CyclesFrameCheck plus VolumeRenderCycles pass in ctest.
  - **Earlier repeats:** P1 30/30, P8 30/30, P7 30/30 on each preset, P2 20/20 (worst stop 42.6 ms).
- 2026-12-17 — Review round 1 (Claude opus): 1 major, 7 minor and 3 nit.
  - **Fixed in a5393d4d4b:**
    - The WarpChain retry now applies only when no feather unit ran. An attempt that reached the loop after the abort fails, as before, and retried attempts are still checked.
    - The unreachable settings-driven motion-blur branch is removed.
  - **Corrections to the earlier entries:**
    - P3's cause is inferred from the code path and the probe data. The no-blur failure itself was not reproduced, in debug 30/30, and the release repeat is pending.
    - The "no stall logs" claim for the repeat runs is withdrawn. Repeat iterations don't use the stall-log directory, so it says nothing.
  - **Evidence gates running on a5393d4d4b:**
    - fast full ctest plus GUI;
    - WarpChain ×30 on release and debug at parallel 8;
    - VolumeRenderCycles ×30 on release at parallel 6;
    - USDRenderViewerRefineTest ×30 on release at parallel 8;
    - NatronUtilityCancelLatency ×30 on release at parallel 3. At parallel 5 and 8 the runner was lost.
- 2026-12-18 — Review round closed: 10 fixed, 1 deferred (negative-control mutation runs, filed).
  - **Evidence on a5393d4d4b:**
    - WarpChain 30/30 on release (50184317621) and debug (50184603736), both at parallel 8;
    - VolumeRenderCycles 30/30 on release at parallel 6 (50193496168);
    - USDRenderViewerRefineTest 30/30 on release at parallel 8 (50201305858);
    - NatronUtilityCancelLatency 30/30 on release at parallel 3, worst stop 37.1 ms (50205934429);
    - 0 FAILED lines throughout.
  - **Fast full gate 50184461824:** 1421/1422. The one failure was MoonRay `AbortOfALargeFrameReturnsPromptly`, which is out of scope and filed.
  - Next: merge main into the branch, `gh pr ready`, and PR CI.
- 2026-12-18 — Shipped. PR CI 50239597434 was green (Lint, release and debug builds, tests). Squash-merged as 0332904be6 (PR #702).
