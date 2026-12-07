# M835 - Gate Flakes And Weak Checks

Six gate failures and weak checks that surfaced on remote gates and in reviews, none from the milestone being gated, each filed as its own inbox entry: the Roto abort probe that sometimes never sees its loop (2026-12-06T20:55:00Z, found gating F24 - Deep Rendering), a CPU cancel-latency test that missed its 500 ms bound by 5.8 ms (2026-12-06T01:20:00Z, item 1, found in M258 - MoonRay Deep Output's gate), the Cycles volume velocity tests that show no blur at all (2026-12-06T09:00:00Z, item 2, found in M766 - Roto Overlay Draw Speed's gates), a Lights test that passes off a miss (2026-12-06T19:30:00Z, found in M586 - USD Component Builder), the GUI script `Tests/gui/m114_rebuild_undo.py` failing 9 of 40 checks (2026-12-06T09:00:00Z, found gating M637 - User Knob Property Persistence) and a GUI script that treats an info message as an error (2026-12-07T19:40:00Z, found on F11 - Texture Painting's ship gate). One phase each, in order of how sure the cause is; the Cycles phase starts with diagnosis because the failure may be a product bug, not a test one.

## Scope

**In:**
- `WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort` (`Tests/Native/WarpChainAbortLatency_Test.cpp`, `measure()`, "Roto never reached RotoFeatherRows" at ~641 on main).
- `Backends/NatronUtilityCancelLatency.AStopCutsAHugeMeshsFrameShortWithinTheBound/0` (the CPU backend, `Tests/Scene/NatronUtilityCancel_Test.cpp`, `checkCancelLatency` ~491).
- `VolumeRenderCycles.TheStageRateScalesTheVelocity` and `VolumeRenderCycles.VelocityBlursTheVolume` (`Tests/Scene/VolumeRender_Test.cpp` ~989-1003), diagnosed first.
- `NatronUtilityLights.RaysThatMissShowTheDomeBesideGeometry` (`Tests/Scene/NatronUtilityLights_Test.cpp` ~1023).
- `Tests/gui/m114_rebuild_undo.py`'s 9 of 40 failures.
- `Tests/gui/m362_geometry_operators_ii.py`'s GeoToUSD false failure, by exposing the persistent message's type to Python.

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

- [ ] M835.P1.T1 — Retry the Roto abort when it lands before the feather loop
  - files: `Tests/Native/WarpChainAbortLatency_Test.cpp` (`measure()` ~551-660, the attempt loop ~606-625 and the `ASSERT_GT(probe->units, 0)` at ~641)
  - approach: read the gate log of run 47686442809 (release, a17671f468, F24's gate) to confirm `probe->units == 0`: the abort, sent `kAbortAtFraction * unabortedMs` into the render, landed before Roto reached `RotoFeatherRows` (`Engine/RotoFeatherRaster.cpp` ~288, `AbortPollHook::reached` in `Engine/AbortPollHook.h`), so the own-loop probe saw nothing. The loop already retries when a render finished first (`outcome.finishedFirst`, with a shorter delay). Add the mirror case: when `ownLoop` is set and the probe saw no unit, treat the attempt as aborted too early, retry with a later delay (for example the previous delay times 1.5, capped below the unaborted time), and only fail after the last attempt, with a message naming both outcomes. Keep the assertion that the loop was reached on the attempt that is checked. Do not touch the bound or the latency maths M818 - Warp Chain Abort Test Flake set. Record the cause in Decisions.
  - verify: `--repeat-test WarpChainAbortLatency:30` on the release preset and again on the debug preset ends with zero `FAILED` lines, the second run with the box loaded (a concurrent CPU-bound job on every core).
  - size: M

**Phase 835.1 gate:** the two repeat runs above, zero FAILED lines.

## Phase 835.2: CPU cancel check that misses the bound

- [ ] M835.P2.T1 — Find which stop of the huge mesh's CPU frame took 505.8 ms
  - files: `Tests/Scene/NatronUtilityCancel_Test.cpp` (`checkCancelLatency` ~491-550, `hugeMeshStage`, `kHugeGrid = 1500` ~114), `Engine/Nodes/Scene/Utility/UtilityRenderDelegate.cpp` (`UtilityRenderParam::stop` ~504, `stopLatencyMs` ~516), `Engine/Nodes/Scene/Utility/EmbreeTracer.cpp` (~134, ~186), `Engine/Nodes/Scene/Utility/UtilityScene.cpp` (~701), `Engine/Nodes/Scene/Utility/UtilityMesh.cpp` (~679), `Engine/Nodes/Scene/Utility/Wavefront.cpp` (~830)
  - approach: the failing line was a stop 100 ms into the frame taking 505.8 ms (run 47568656749); the stops at 0, 20 and 300 ms took under 4 ms. 100 ms into a 2.25-million-cell grid lands in scene preparation or the acceleration-structure build rather than in tracing, so look for a step between two stop checks that scales with the mesh: an Embree commit, a normals or topology pass over the whole mesh, a buffer copy. Reproduce on the CPU backend by looping the 100 ms stop 50 times under CPU contention, logging for each stop the phase the frame was in (add a temporary phase marker the delegate sets, as `TestWatchdog::setPhase` does for the watchdogs) and the latency; the slow stops name the missing check. Report the phase and the span of unchecked work in Decisions.
  - verify: the Decisions entry names the phase and the unchecked span, with the measured latencies; no code kept from the temporary marker unless it is a useful permanent probe.
  - size: L

- [ ] M835.P2.T2 — Add the missing cancel check
  - files: the file T1 names, `Tests/Scene/NatronUtilityCancel_Test.cpp`
  - approach: poll the stop flag per chunk of work (per row block or per few thousand elements, never per element) in the span T1 found, and have the step return early with the frame marked stopped. If T1 shows the span is a single indivisible library call (for example one Embree commit), split it into chunks the product controls, or bound the work before the call; if it cannot be made interruptible, stop and put the trade-off to the user rather than raising the bound. Keep the 500 ms bound, and the other backends' cases unchanged.
  - verify: `--repeat-test NatronUtilityCancelLatency:30` (filter `Backends/NatronUtilityCancelLatency.*Huge*`) on the release preset with the box loaded ends with zero `FAILED` lines and the maximum stop latency printed by the test is under half the bound.
  - size: M

**Phase 835.2 gate:** the repeat above on release and debug, zero FAILED lines; the many-meshes case and the GPU backends' cases unchanged.

## Phase 835.3: Cycles velocity shows no blur

- [ ] M835.P3.T1 — Diagnose why the Cycles velocity volume sometimes renders with no blur
  - files: `Tests/Scene/VolumeRender_Test.cpp` (`expectVelocityBlursTheVolume` ~761, `expectTheRateScalesTheVelocity` ~778, `RendererSettings` ~327, the Cycles tests ~989-1003, `FieldLoadFailures` ~815), the Cycles delegate and its Natron integration (find the volume and velocity code from the include path of `Tests/Scene/CyclesTestUtils.h`)
  - approach: the failures are `TheStageRateScalesTheVelocity` (run 47614746474, then 47669062630) and `VelocityBlursTheVolume` (its in-job rerun of 47669062630 failed too, with a blurred darkening of about 5e-5 against 0.081, which is no blur at all, not a noisy one). The same tests failed on the f22ship and m264 lanes, so the cause is on main. Candidates to separate: the velocity grid read failing or reading late (a missed read leaves a still volume with no warning; `AVelocityFieldThatFailsOnceIsLoadedAgain` exists for exactly that family), the shutter or motion settings not reaching the first engine of a process, engine or session state left by the previous test in the binary (run the two tests alone, in order, and shuffled), and fixed 16-sample noise swamping a small signal. Reproduce with `--repeat-test VolumeRenderCycles:30` on a remote gate with the failing assertion's `traceOf`, `errors` and `codingErrors` output captured, once in suite order and once with each test as its own process. Record which candidate holds, and whether the product or the test is wrong, in Decisions. If the product is wrong, say so first in the milestone's Decisions so the user can re-prioritise.
  - verify: a Decisions entry names the cause with the evidence (the captured trace, the repeat counts per configuration).
  - size: L

- [ ] M835.P3.T2 — Fix the cause
  - files: as T1's finding: the product (the Natron Cycles integration or the delegate's velocity path) or `Tests/Scene/VolumeRender_Test.cpp`
  - approach: fix the cause T1 found. A product defect (velocity not read, shutter not applied) is fixed in the product with a regression test that fails before the fix; a test defect (order dependence, noise, a race with the file) is fixed in the test by making the failure state impossible, never by loosening the 5 percent thresholds. If the render can finish before a field has loaded, it must wait for or fail on the load, not render still.
  - verify: `--repeat-test VolumeRenderCycles:30` on the release preset and on the debug preset ends with zero `FAILED` lines for `TheStageRateScalesTheVelocity`, `VelocityBlursTheVolume` and `ALiveStageRateEditChangesTheBlur`; the MoonRay velocity cases are unchanged.
  - size: M

**Phase 835.3 gate:** the repeat on both presets, zero FAILED lines.

## Phase 835.4: Lights test passes off a miss

- [ ] M835.P4.T1 — Make the dome-beside-geometry test sample a real hit
  - files: `Tests/Scene/NatronUtilityLights_Test.cpp` (`whiteSphere` ~136, `LitRender` ~162-260, the test ~1023-1040, `kRenderSize` ~85, `kCameraZ`)
  - approach: the 16-pixel render looks from z = 30 with a 45 degree field of view, so a pixel is about 1.55 units wide and the centre pixels' rays pass about 1.1 units from the axis, outside the unit ball: `colorAt(8, 8)` is a miss, and a miss shows the dome colour, so `ball[2] > 0` passes. Give `whiteSphere` a radius parameter (default 1, so the other callers are unchanged) and use a radius of 3 here, as M586 - USD Component Builder's new tests did with `kCentreBallRadius = 3`. A uniform dome on a white diffuse ball gives the same colour as a miss, so the colour cannot tell the two apart: add a depth accessor to `LitRender` next to `colorAt` (the render already requests `HdAovTokens->depth` and `primId`) and assert the centre pixel's depth is finite and nearer than the far plane, and its primId names the ball, while the corner pixel (0, 0) is a miss (no primId) showing the dome colour. Keep the corner assertions as they are.
  - verify: the test passes, and fails when the ball is removed from the stage or made radius 1 (temporarily check both once, and record it in the task's commit message); the rest of `NatronUtilityLights` is unchanged.
  - size: M

**Phase 835.4 gate:** `NatronUtilityLights.*` green on release and debug with zero FAILED lines.

## Phase 835.5: m114_rebuild_undo's 9 of 40 failures

- [ ] M835.P5.T1 — Print which plugin parameters differ after the rebuild
  - files: `Tests/gui/m114_rebuild_undo.py` (`plugin_values` ~189, `state()` ~364, the checks ~330, ~373-390)
  - approach: the state tuple's first entry (`plugin_values(blur) == plugin_after`) is False after the rebuild and through undo and redo (9 of 40 checks), on main and on an AppImage without M637 - User Knob Property Persistence; last green 2026-10-24/25. Edit 1 (Blur Size = 7) does land. Make the failing check report the keys: a helper `diff_values(before, after)` returning the `(script name, dimension)` pairs whose values differ, appended to the check label. Run the script on a gate AppImage to read the keys.
  - verify: the failing labels in `results.txt` name the differing parameters (the inbox's hypothesis is `nodeInfos`, `Gui/KnobGuiContainerHelperPrivate`'s Info refresh at `Gui/KnobGuiContainerHelper.cpp` ~1218-1235 writing `Engine/Node.cpp` ~9274); record the keys in Decisions.
  - size: M

- [ ] M835.P5.T2 — Fix the cause
  - files: `Tests/gui/m114_rebuild_undo.py`, or `Gui/KnobGuiContainerHelper.cpp`, `Engine/Node.cpp`
  - approach: if the differing keys are only non-persistent, non-undoable Info knobs (`nodeInfos`), the script compares a value the product never promised to keep: exclude the Info knobs from `plugin_values` by script name, with a one-line reason. If any other key differs, or deleting the current User tab makes Qt move to the Info page whose refresh also dirties the project or pushes an undo entry, fix the product (do not refresh Info when the deleted tab was the current one, or make the refresh a silent update) and keep the script strict. Decide from T1's keys, and record which in Decisions.
  - verify: `build.sh --gui Tests/gui/m114_rebuild_undo.py` reports 40 of 40 checks passed (zero `FAIL` lines in `results.txt`); `m114_global_undo.py` and `m114_python_undo.py` stay green.
  - size: M

**Phase 835.5 gate:** the three m114 scripts in one remote GUI gate, zero FAIL lines.

## Phase 835.6: Persistent message type in Python

- [ ] M835.P6.T1 — Expose the persistent message's type on `Effect`
  - files: `Engine/PyNode.h` (~490), `Engine/PyNode.cpp` (`Effect::getPersistentMessage` ~1023), `Engine/typesystem_engine.xml` (the `getPersistentMessage()const` entry ~1369 and the `<enum-type>` list ~245-256), `Global/Enums.h` (`eMessageTypeInfo`..`eMessageTypeQuestion`, ~96)
  - approach: add `Effect::getPersistentMessageType()` returning the `Natron::MessageTypeEnum` value of `Node::getPersistentMessage`'s `type` out parameter (the existing `getPersistentMessage` already drops it), and register the enum in the typesystem next to `StandardButtonEnum` so scripts write `NatronEngine.Natron.MessageTypeEnum.eMessageTypeInfo`. Correct the existing documentation injection: today it says the message is "the error or warning", but a quiet info message (`Node::setQuietInfoMessage`, `Engine/Node.cpp` ~7561) is returned too. If registering the enum needs more than the one-line typesystem entry, return the type as a plain int constant instead, and name the three values in the injected documentation. Add the new method to the Python API documentation injection.
  - verify: a short GUI check in `Tests/gui/m362_geometry_operators_ii.py`'s GeoToUSD section (T2) reads the type of GeoToUSD's "Prims written" message as info; the build's generated bindings compile and `help(Effect.getPersistentMessageType)` in the script editor shows the injected text.
  - size: M

- [ ] M835.P6.T2 — Make the GUI scripts ignore info messages
  - files: `Tests/gui/m362_geometry_operators_ii.py` (`problem()` ~203, uses ~214 and ~306), then the scripts found by the grep below
  - approach: change `problem(node)` to return the message only when its type is not info (error or warning), so the "[GeoToUSD] the GeoToUSD cooks without an error" check passes on the "Prims written:" report F42 - Geometry USD Bridge Controls added through `setQuietInfoMessage` (`Engine/Nodes/Geometry/GeoToUSD.cpp` ~2137). Then grep `Tests/gui` for scripts that read `getPersistentMessage()` as an error test and whose graph reaches a quiet-info poster (GeoToUSD, the VDB nodes, USDRender, USDWrite; `setQuietInfoMessage` callers are in `Engine/Nodes/Geometry/` and `Engine/Nodes/Scene/`): `m609_geotousd_paths.py`, `m728_component_roundtrip.py`, `m418_vdb_conversion.py`, `m419_vdb_sdf_ops.py`, `m402_geo_foreach.py` and `m413_modeling_ops.py` to `m416_deformers_time.py` are the candidates. Change a script only where the info message really does reach it; leave scripts that look for a specific message text alone. Share the helper through `Tests/gui/guitest.py` as `plugin_problem`-style `node_error(node)` if more than one script needs it.
  - verify: `build.sh --gui Tests/gui/m362_geometry_operators_ii.py` plus every script changed passes with zero `FAIL` lines, and a check in m362 asserts the GeoToUSD message exists and is info, so the helper is shown to ignore it rather than to see nothing.
  - size: M

**Phase 835.6 gate:** one remote GUI gate over the changed scripts, zero FAIL lines.

**Verification gate:** every phase's repeat or GUI gate green with zero `FAILED`/`FAIL` lines counted (not PASSED), and a final full remote gate (`build.sh --tests --gui` with the changed GUI scripts) that stays green; PR CI (debug, release) green.

## Decisions

- 2026-12-07 — If the NatronUtilityCancelLatency miss is one indivisible library call, stop and ask the user; never raise the 500 ms bound on your own (user OK, 2026-12-07).
