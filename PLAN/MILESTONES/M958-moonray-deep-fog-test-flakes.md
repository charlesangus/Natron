# M958 - MoonRay Deep Fog Test Flakes

Split out of M906 - Gate Flakes Round 2's Phase 906.1 (user, 2026-12-20). `USDRenderMoonRayDeepTest` now fails its ctest retry as well, in debug PR CI and in fast gates on branches that touch no MoonRay or deep code (M500 - USDProject3D Lens Maps PR CI 50594338145, M524 - Vertical Node Style gate 50600183791), so it blocks clean PR CI for every branch. Its subtests compare against tolerances that MoonRay's run-to-run noise exceeds on CI runners. This milestone finds why each deep fog check fails, fixes the product where the product is wrong, and otherwise makes the checks deterministic (fixed seeds and sample counts) or measures what they claim against the measured noise. Its tasks are M906's Phase 906.1 as planned on 2026-12-18, renumbered.

## Scope

**In:**
- The MoonRay deep fog family in `Tests/Scene/USDRenderMoonRay_Test.cpp` (`USDRenderMoonRayDeepTest`):
  - `OpacityOnlyGivesFogTheCoverageOfFull` (~3522, bound ~3561);
  - `VolumeCompressionResMergesFogSamples` (~3567, bound ~3622);
  - `OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` (~3459, bound ~3516);
  - `FogBehindAPresenceCardFlattensToTheColourOfTheSameRender` (~3851, bound ~3928);
  - `FogBehindAPresenceCardHeldOutByACardMatchesTheFlatRenderOfTheCutFog` (~3729, bound ~3845).

**Out:**
- `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` and `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond`: M908 - MoonRay First Pass Blocks Cancel.
- Every other gate flake: M906 - Gate Flakes Round 2.
- MoonRay render-never-completes hangs: M678 - MoonRay Hang And SceneWorker Threads.
- Widening a bound without a diagnosis that shows the bound itself is wrong.

**Edge cases:**
- **Load:** a flake that only shows on a loaded runner is reproduced under load (`--repeat-parallel` above the core count). A pass on an idle box proves nothing.
- **Counting:** count `FAILED` lines or `test.sh`'s "passed X of Y" line, never PASSED lines. A failing iteration still prints PASSED for its other cases.
- **Repeats stop early:** the repeat tool repeats a whole suite and stops at the first failure. `USDRenderMoonRayDeepTest` repeats must filter out the two first-pass abort cases (as M678's repeat gate did), or they end the run at iteration 1.
- **Runner dependence:** several MoonRay deep failures returned the identical number on different branches (worstDeep 0.0807453 in runs 49323580741 and 49335287459, and again in M678's repeat 50379153183). Gates A and B on the same base passed. A result that varies by runner and not by branch is checked for runner properties: CPU model and ISA, core count, the MoonRay ISPC target.
- **Debug:** debug is slower and defines NDEBUG. Bounds written in samples or counts hold there; bounds in milliseconds may not.

**Assumptions:**
- `build.sh --tests --repeat-test <Suite>:<n> --repeat-parallel <k>` with `--repeat-env NATRON_TEST_PROBE=1` (added by M835) is how every repeat in this file runs. Repeats are remote (`qrun.sh` without `--slot`).
- The MoonRay renders in these tests are seeded, so two renders of one scene with one sample count give the same pixels. The diagnosis in Phase 958.1 confirms or refutes this first: many fixes below depend on it.

## Phase 958.1: MoonRay deep fog tolerance family

- [x] M958.P1.T1 — Capture what each MoonRay deep render actually rendered
  - files: `Tests/Scene/USDRenderMoonRay_Test.cpp` (`renderDeepAndColour` ~3376, `worstDifferences` ~3436, the five tests in Scope), `Engine/Nodes/Scene/HydraRenderImpl.cpp` (the progressive pass loop ~3700-3990 and its MoonRay converged path; `moonRaySamplesOf` ~529-560; `readDeepResource` ~2967; the result readout ~3022-3060; the existing `[  PROBE   ]` line ~4013)
  - approach:
    - Behind `NATRON_TEST_PROBE`, print one line per MoonRay render with:
      - the engine build count;
      - the pixel-sample setting the engine was made with;
      - `trace.passes` and `trace.samples`;
      - the last `percentDone`, and whether `IsConverged` was true;
      - an image/sequence counter or `totalClockTime` (`moonRayArrivalOf`) at the time the beauty and the deep resource were each read;
      - a 64-bit hash of the beauty buffer and of the deep buffer.
    - Hashes and counters only. Never dump pixel data.
    - In the tests, print the worst pixel's samples on failure, as `FogBehindAPresenceCardHeldOutByACard...` already does (~3820-3838), for the other four tests too.
    - Then run `--repeat-test USDRenderMoonRayDeepTest:30` with the two abort cases filtered out:
      - once on release at `--repeat-parallel 8`;
      - once on debug at `--repeat-parallel 6`;
      - once on release at `--repeat-parallel 1`, to separate load from runner.
    - Record each runner's CPU model and flags (`/proc/cpuinfo` model name and avx512 presence) in the log.
    - Keep the logs under `.local/tmp/m958-p1-evidence/`.
  - verify: the three repeat runs completed, and the evidence directory holds per-render probe lines for at least one failing iteration of each of the five tests, or the run shows 0 failures for a test (record that). A Decisions entry lists the per-test fail counts per configuration.
  - size: L

- [x] M958.P1.T2 — Name the cause of each deep failure mode
  - files: the T1 evidence; `Engine/Nodes/Scene/HydraRenderImpl.cpp`; the hdMoonray deep AOV path (find it from `kHydraDeepAovSettingContent`, `kHydraDeepAovSettingFlatUnread`); `Engine/Nodes/Scene/MoonRaySettings*` (how `pixel_samples` and the deep-content setting reach a new engine)
  - approach: decide, from T1's hashes and counters, which of these holds for each failure mode. Record the answer per test in Decisions, with the evidence. Do not change code here.
    - **Early read** (the leading candidate): beauty or deep was read before MoonRay's last pass landed. That gives two buffers from different passes of one render, or a "converged" frame short of its samples, as M835 found for Cycles at 63 of 64. It would explain:
      - `FogBehindAPresenceCardFlattens...` failing on deep against colour of the same render (rmse 0.00143 against 6e-4);
      - `OpacityOnlyGivesFog...` and `VolumeCompression...` differing by 0.046-0.125 at a different pixel each time, which is pass-level noise at 2 spp.
      Check whether `IsConverged`, which per the comment at ~529 says so only on the call after stats vanish, can be true while the deep resource still holds the previous image.
    - **Setting carried over:** a setting carries over from the previous engine. This is the 40.8 s / "3451 passes" render after a reaped session in M290's gate (run 49972854380, `ctest-shard1.log` ~2103-2117), where the new engine seems to have kept the old 4096-sample setting. For `OpacityOnlyDrawsNoLight...`, check whether the Full render after Opacity Only inherits the opacity-only content. Its fixed 0.0807453 on some runners points to a deterministic difference, not noise.
    - **Runner-dependent output:** the same scene renders differently on different CPU ISAs or core counts. Compare `before` and `after` hashes on a passing and a failing runner.
    - **Genuine sampling noise** between two independent renders with different seeds. If this holds, the test compares two stochastic estimates with a bound below their noise, and the check is wrong, not the product.
  - verify: the Decisions entry names, for each of the five tests, the failure mode with T1 evidence (the probe lines of a failing iteration), and says whether product or test is wrong.
  - size: L

- [x] M958.P1.T3 — Fix the product cause T2 found
  - files: as T2 names: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (MoonRay converged and readout path), the engine settings path, or the openmoonray/hdMoonray fork if the early publish is there
  - approach:
    - **Early read:** hold the read until the deep resource and the beauty belong to the same, final pass. This is MoonRay's analogue of M835's Cycles "Rendering Done" wait, stopping on cancel. Add a deterministic regression check: a `HydraRender` unit test that fakes MoonRay stats, as the `CyclesFrameCheck.*` tests do, or a MoonRay test asserting that the probe's beauty and deep pass ids match.
    - **Setting carried over:** clear it when the engine is made, and add a test that renders Full after Opacity Only and checks the engine's effective content setting.
    - **Runner-dependent output:** fix nothing in the product. Record it and go to T4.
    - Never widen a bound in this task.
    - If T2 found no product cause, mark this task done with "no product cause (T2)" in Decisions.
  - verify: the new regression check fails with the fix reverted (record the run id in the commit message) and passes with it. `--repeat-test USDRenderMoonRayDeepTest:30` (abort cases filtered) on release at parallel 8 shows zero FAILED lines for every test whose cause was in the product.
  - size: L

- [x] M958.P1.T4 — Make the remaining deep checks measure what they claim
  - files: `Tests/Scene/USDRenderMoonRay_Test.cpp` (the tests T2 found test-side)
  - approach: for each test T2 judged test-side, change the check, not its number:
    - **Two-render comparisons** (`OpacityOnlyGivesFogTheCoverageOfFull`, `VolumeCompressionResMergesFogSamples`) judge per-pixel alpha at 0.01 between two independent 2-spp renders. Compare against the measured noise of two Full renders of the same scene, as `OpacityOnlyDrawsNoLight...` already does with `repeatDeep`. Or compare per-pixel means over the fog region. Or raise the samples until the two estimates' noise is far below 0.01. Whichever is chosen, the test must still fail when Opacity Only drops the fog's transmittance; give it a check that a fog-less opacity render fails.
    - **Runner-dependent output:** compare renders made on the same runner in the same process, which they already are. Find which half differs, and make the test pin what it compares: the same engine settings and thread count for `before`, `repeat` and `after`.
    - Record each change and its reasoning in Decisions.
  - verify: `--repeat-test USDRenderMoonRayDeepTest:30` (abort cases filtered) on release at parallel 8 and on debug at parallel 6, zero FAILED lines. For each changed check, a temporary mutation that breaks the property it guards (for example, Opacity Only rendering without the fog) makes it fail once (run id in the commit message).
  - size: M

**Phase 958.1 gate:** the two repeats in P1.T4's verify plus a release repeat at parallel 1, zero FAILED lines across all five tests.

**Verification gate:**
- The Phase 958.1 gate is met, counted in FAILED lines or "passed X of Y", never PASSED.
- `USDRenderMoonRayDeepTest:30` (abort cases filtered) shows zero FAILED on release at parallel 8 and on debug at parallel 6.
- Two consecutive full fast gates (`build.sh --tests`) list no `USDRenderMoonRayDeepTest` case in `test.sh`'s retried-case summary.
- PR CI (debug, release) is green.

## Evidence

Every inbox report filed against these tests, by run id, moved here from M906 - Gate Flakes Round 2 on 2026-12-20. "retry" means it passed the ctest retry; "both" means it failed the run and the retry. (L…) and (O L…) are `PLAN/INBOX.md` line numbers on 2026-12-18. (D L…) are its line numbers on 2026-12-20, before that day's drain moved the entries to `PLAN/ARCHIVE/inbox-processed.md`.

**USDRenderMoonRayDeepTest, fog tolerance family** (abort cases excluded, see Out):
- `OpacityOnlyGivesFogTheCoverageOfFull`:
  - PR #652 CI 48456722640 (a8a3c5f848): 0.0579 at 9,5 (:3391), retry (L186).
  - M862 gate 48458643631 (ee710292d0): 0.0457 at 20,19, retry (L188).
  - M547 gate 49229751942: once, retry (L258).
  - M859 debug gate 49236407784: both, 0.0587 at 10,19, then 0.0580 at 11,26 (ctest-shard1.log 2376, 330391) (L258).
  - M826 gate 49362386837 (34e62deeb1): 0.117 at 9,20, retry (L342).
  - M734 gate on 15d8928edf: both, 0.1166 (L337).
  - M482 gate on 96c668cd03: failed on retry (O L400).
  - M410 gate 49599830089 (facaa80e55): both, 0.059 at 15,15 (L448).
  - M867 gate 49714906260 (a0b6ba398e): both (L501).
  - M822 gate 49725043957 (25abfe0e62): both (L505).
  - M366 run 49940532277: both; ×12 repeat 49958915223 passed it 12/12 (L582).
  - M857 gate 49952618548: repeat iteration, 0.117872 (L76).
  - M875 PR CI 50059964060, debug (L42).
  - M289 gate 1 50085967287: retry (L37).
  - M852 PR CI 50372437503 (fbd3aab759, main 2c2bd159d6 merged): both (:3561) (L760).
  - M483 gate 6 50589593437: retry (D L8).
  - M483 gate 3 50576482666 (7072b0d0d4): 1.8 s, retry (D L16).
  - M568 gate 50532527660 (60f630f4bb): 0.117444 (:3391), retry (D L272).
  - M500 PR CI 50594338145, debug: both, 0.117781 at 11,16 (:3571), after "Message Dispatcher … socket was disconnected" (D L368).
- `VolumeCompressionResMergesFogSamples`:
  - M852 gate 48484036067 (74dc20013a), shard 1 (L208).
  - M734 gate on 15d8928edf: both (L337).
  - M482 gate on c7ad88725d (O L393).
  - M410 gate 49631375167 (e68c7b3a0f): retry (L468).
  - M369 gate 49656740682 (98e2147bee): both (L485).
  - M836 PR CI 49943820036: 0.125 against 0.01 (~3532), retry (L72).
  - M875 gate 50035071323: retry (L51).
  - M289 gate 1 50085967287: retry (L37).
  - M515 gate 8 on 346588155f: both (L635).
  - M950 fast gate 50410443192 (8a98ef6e58), shard 2: both (D L106).
  - M563 PR CI 50434235791 attempt 2, debug (D L171).
  - M891 gate 1 50450669653 (:3623): retry (D L175).
  - M897 gate 7 50550878598: both, 0.125 (D L294).
  - M882 gate 3 50560594597: 0.125, on a branch without M897's VDB-map code; both reproduce on the `feature/f35-pyro` base (D L307).
  - M573 fast gate 50561731861 (384661e451): 0.1016, retry (D L312).
- `OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore`:
  - M776 gate C 49323580741 (f26fb320b5): both, worstDeep 0.0807 against 1.5×repeatDeep+2e-3 = 0.0231 (L288).
  - M776 re-gate 49335287459 (7721deb93f): both, the identical 0.0807453; gates A and B on the same base passed (L295).
  - M410 gate 49612931227 (19ae0803fc): both (L456).
  - M875 gate 50035071323: retry (L51).
  - M875 PR CI 50059964060, debug (L42).
  - M566 gate 5 on a8161cfa8c: both (L624).
  - M308 gate 5 50366898993 (3e8828033e): both (O L6).
  - M678 repeat 50379153183: the same 0.0807 (M678 Decisions, 2026-12-18).
  - M500 PR CI 50594338145, debug: deep and flat repeat tolerance 0.0251 against 0.0231 (:3526-3527), both (D L377).
  - M324 gate 4 50542593249 (6ccc0aa10e): 5.3 s, retry (D L28).
  - M201 PR CI 50457116770, debug (D L44).
  - M563 gate 50411243449 (c1eb2d3a27), shard 2: worstDeep 0.0141 against 0.0125 (:3516) (D L116).
  - M563 PR CI 50434235791 attempt 2, debug: worstDeep 0.0737 against 0.0231 (D L171).
  - M888 PR CI 50473051921, debug: 0.0251 against 0.0231 (:3517-3518) (D L206).
  - M897 gate 7 50550878598: 0.074, once (D L294).
  - M882 gate 3 50560594597 (D L307).
  - M569 PR CI 50586776084 (99873d7a96) (D L356).
- `FogBehindAPresenceCardFlattensToTheColourOfTheSameRender`:
  - M777 PR CI 49538740955 (PR #664, fda19b05fd): both, rmse 0.00142882 against 6e-4 (:3750) (O L430-434).
  - M363 gate 15 50038311954: failed on the retry of HeldOut… below (O L46).
  - M289 gate 3 50117267996: retry (L35).
  - M289 gate 4 50136106357: retry (L33).
  - M852 gate 50354766156 (a768647251, main 699d5ad04f merged): both (O L701).
  - M628 gate g2 50683213507 (15bd968d97), release: both.
- `FogBehindAPresenceCardHeldOutByACardMatchesTheFlatRenderOfTheCutFog`:
  - M363 gate 15 50038311954: 3.3 s, then the retry failed Flattens… (O L46).
  - M491 gate 1 50039434306: the same test, retry (O L46).
  - M471 fast gate 50418501895 (a82cb02387), shard 1: both (D L120).
- Suite only, case not recorded:
  - M852 gate 49216251270 (f08761c2f9), shard 1 (L242).
  - M547 gate 49229751942: retry (L250).
  - M548 g2 49291897870 (ed424e6d83), shard 1: retry (L278).
  - M548 g6 49331553520 (de8002ed05): both, release (L292).
  - M548 gate 49359201667 (bf25803577): retry (L326).
  - M777 g3 49367538927, openmoonray pin 0e88b18: retry (L333).
  - F35 ship gate 49430526466 (756dd1efc2): retry (L398).
  - M878 gate 49544606585 (646e044847): retry (L436-446).
  - M323 fast gate 49827902844 (27934a874b), shard 2: retry (L542).
  - M323 gate 49849776230 (6bfe42f7ce), shard 2: retry (L552).
  - M363 gate 49855347701, shard 2: retry (L99).
  - M366 gate 49921733739 (2b2d3d0514): retry; the output had "Message Dispatcher exiting: socket was disconnected" (L576-586).
  - M515 gate 7 on 26cfdfdba2: retry (L618).
  - M678 gate 50362571387, shard 2: retry (O L727).
  - M717 gate 50369896305, shard 2: retry (O L727).
  - M590 PR CI 50477620667, debug: retry (D L225).
  - M498 gate 50512965154 (:3562): retry (D L244).
  - M897 gate 6 50543524062: retry (D L283).
  - M499 gate 50571689480 (bfccb937d1): 25.9 s, retry (D L323).
  - M500 gate 50583799830: 34.9 s, retry (D L350).
  - M500 gate 50589758277: 24.5 s, retry (D L352).
  - M563 release gate 50587271009 (e70f3439a0), shard 2: retry (D L364).
  - M524 gate 50600183791: both (D L370).
- Related: M290 gate 49972854380. After a reaped 4096-sample session, the next render took 40.8 s with "3451 passes" although `pixelSamples(2)` was set (`ctest-shard1.log` ~2103-2117) (L61-67).

## Decisions

- 2026-12-20 — (user) Split out of M906 - Gate Flakes Round 2 and placed as the first todo row: the deep suite now fails its ctest retry and blocks PR CI on unrelated branches (inbox 2026-12-20, refs M500, M524). M906.P1.T1-T4 became M958.P1.T1-T4 unchanged apart from their IDs; M906 keeps them struck through with a pointer.
- 2026-12-21 — T1 evidence so far: release, parallel 8, run 50835319214 on 3ad9c88969: 10 of 30 iterations failed (`OpacityOnlyDrawsNoLight...` 7, `OpacityOnlyGivesFog...` 3, the other three 0). Logs in `.local/tmp/m958-p1-evidence/rel-p8-50835319214`. Debug at parallel 6 (50843331679) and release at parallel 1 (50843337450) still running.
- 2026-12-21 — T2 diagnosis (consultant, from source and matching values; the race itself is not reproduced in isolation):

  **Do identical renders repeat?** For the fog scenes the colour does and the deep does not.
  - `OpacityOnlyGivesFog...` gave one colour hash in 30/30 iterations for Full and one for Opacity Only. Its deep hashes and sample counts vary.
  - The lit scene does not repeat even in colour: 27 distinct hashes for `before`, 30 for `after`.

  **Arrival -1.000 means complete, not early.**
  - hdMoonray omits `totalClockTime` once `isFrameComplete()` (`RenderDelegate.cc:237`). That requires all deep bands (`ArrasRenderer.cc:696`).
  - Bands start only after the FINISHED snapshot (`RenderContextDriver_onIdle.cc`, `sendDelta`). Every probed read, passing or failing, was -1.

  **The race**
  - Deep plus a volume shader makes "auto" pick SCALAR (`RenderContext.cc:3435`, "volume rendering with deep output").
  - SCALAR uses the unlocked `addSample8x8` (`DeepBuffer.cc:207-210`), which does plain `+=` and list appends.
  - Rendering is PROGRESSIVE (`RenderContextDriver.cc:269`). `TileWorkQueue::reserveNextTileGroup` starts the next pass with no barrier, so two threads can be on one pixel.
  - `finishPixel` locks, but only for volume segments.

  | Test | Failure here | Verdict | Confidence |
  |---|---|---|---|
  | `OpacityOnlyGivesFog...` | 3/30 (iter 2, 13, 19). Opacity Only's Veil .5 → .375 (2, 13) or Back loses .25 (19). Its flat alpha stays 1. | Product: the race | High |
  | `VolumeCompression...` | 0/30, but 1 in `ctest-shard1.log:1625-1654`. Veil .5 → .375 at 28,23, no fog there, both flat alphas .5. | Product: same race, not compression | High |
  | `OpacityOnlyDrawsNoLight...` mode A | 4/30 (iter 1, 3, 26, 30). Always .0666697 at 8,10. Flat equals `before`, but the deep Back sample is too bright. | Product suspected, mechanism unknown | Low |
  | Same test, mode B | 3/30 (iter 10, 12, 29). Flat moves by .0142 or .0251 and deep follows. | Test bound unsound | Medium-high |
  | `...FlattensToTheColour...` | 0/30 | Same scalar path, so exposed. One lost Veil sample at 16 spp is .031, about 4.9e-4 rmse in alpha alone against 6e-4. The historic .00143 fits several losses. | Medium, inferred |
  | `...HeldOutByACard...` | 0/30 | Same exposure. No failing samples here, so the cause of its past failures is not shown. | Low-medium |

  - **The lit scene is not this race.** It has no bound volume, so "auto" should pick VECTORIZED, which takes the lock. The logs do not print the mode.
  - **Mode B:** `repeat` also differs from `before` by these steps, so Opacity Only is not needed. When `repeat` happens to match, the bound collapses to 2e-3.

  **Ruled out**
  - *Early read:* see arrival above.
  - *Carry-over:* requested and engine samples match, engines are fresh, and Opacity Only's flat is identical 30/30. This clears the fog and volume failures. For the lit test, `after` never gave the commonest hash (0/30, against 3 and 7), so an effect there is not excluded. The historic 4096-sample case did not recur.
  - *Runner dependence:* one machine both passes and fails. The historic .0807453 is not explained.
  - *Sampling noise:* fog colour is identical and losses are whole samples (.125 or .25 at 4 spp). This replaces the milestone's "pass-level noise at 2 spp" (line 60).

  **Smallest product fix**
  - In `DeepBuffer::addSample` (`lib/rendering/pbr/core/DeepBuffer.cc:207-210`), always select `addSample8x8Safe` and correct the comment. Then bump the openmoonray pin and image. The lock is per pixel and already used in vector mode.
  - **Regression check:** many threads released together call `addSample` on one pixel in SCALAR mode, then `resolveRows` must give the exact total coverage. Without the fix this fails with near certainty at high counts, but it is not strictly deterministic. I found no existing unit tests in that fork, so it needs a home.
  - For a strictly deterministic check, add a test hook that pauses one thread between reading and writing the segment.

  **Test changes**
  - **Fog and volume tests:** keep the 0.01 bounds, which caught a real defect. First assert that each render's flattened deep alpha equals its own flat alpha, so a loss is reported as a loss.
    - *Mutations:* restore the unlocked path; drop fog from Opacity Only; ignore the compression setting.
  - **`OpacityOnlyDrawsNoLight...`:** check three things separately.
    - Deep equals its own flat in every Full render. This keeps mode A visible.
    - `after` against several Full renders, using region means over the Veil and Back, not one pair's worst pixel.
    - Exact channel list and content for `after`.
    - *Mutations:* carry the opacity-only content or the no-light state into `after`.
  - Do not absorb mode A into a wider bound.

  **Pending repeats and probe**
  - **Confirms the race:** fog losses in multiples of .125 at 4 spp (.031 at 16 spp) with flat unchanged, rarer when unloaded, and also present in debug.
  - **Refutes it:** a fog failure where deep equals its own flat, a failure with one render thread, or a mode other than SCALAR.
  - **Best single test:** fog scenes with `executionMode` "vectorized" are not valid (unsupported with deep volumes), so compare one render thread against many.
  - **Add to the probe, for every render including passes:**
    - resolved execution mode and thread count;
    - worst deep-against-own-flat difference, its pixel, and the count over .01;
    - a deep hash without Z, because Z depends on which sample arrives first (`mRayZ`);
    - for mode A, raw `mTotalWeight` and channel sums per segment.

  **Not settled**
  - Mode A's mechanism. In the vector path each deep add mirrors a flat add (`Film.cc:940-992`), so deep brighter than flat should not happen.
  - Why the lit colour varies between runs.
  - Whether `after`'s distinct hashes are systematic.

- 2026-12-21 — T3 plan: lock the scalar path in the moonray fork, on top of the pin M513 - MoonRay OIDN Denoiser introduces (openmoonray 49bdb343a3), so this milestone merges after M513. The fork has no unit tests, so the regression check is the Natron test that each render's flattened deep alpha equals its own flat alpha, repeated under load.
- 2026-12-21 — T3, first fix: `DeepBuffer::addSample` takes the pixel lock once in every execution mode (moonray fork `natron/m958-deep-scalar-lock`). The audit found the hard-surface deep adds raced the same way and are covered; `finishPixel` was already locked, and the resolve runs only between passes. Uncompiled until the image is rebuilt.
- 2026-12-21 — Mode A of `OpacityOnlyDrawsNoLight...`, likely cause (inferred, not reproduced): `DeepBuffer.cc` ~301 merges samples by distance along the ray although it is meant to compare z, so arrival order decides whether a flat card becomes one segment or two in a pixel. When both land on the same Z, Natron's `mergeCoincidentSamples` (`Engine/DeepPixelOps.cpp` ~210) blends them symmetrically while MoonRay's alphas assume front-to-back over, which brightens the sample. Being confirmed before the image is rebuilt, so both fixes share one rebuild.
- 2026-12-21 — Mode A confirmed with a standalone program (`.local/tmp/m958-deep-merge`), using MoonRay's own sample table and the test's scene: at pixel 8,10 a quarter of the arrival orders split the Back card into two segments, both at exactly Z 12, which reproduces +0.066669 against the logged 0.0666697. Fixed in the moonray fork (d9dd91a): hard-surface samples are converted to z with their own ray, then compared and stored as z. Effect on ordinary deep renders: a card facing the camera gets its true depth (it could be off by up to 0.05) and one sample a pixel; on slanted surfaces Z moves by up to about 0.05 and sample counts by a few percent; flat colour is unchanged. Deep references holding Z or counts may move.
- 2026-12-21 — Natron-side companion (T3): `HydraDeepHost` folds point samples at the same Z in stored order with the ordered over before the tidy step, since a renderer's alphas assume front to back; `mergeCoincidentSamples` keeps its symmetric rule for DeepMerge.
- 2026-12-21 — Mode B (3 of 30) is neither bug: the lit scene's flat colour itself varies by 0.014-0.025 at a few pixels between identical renders. T4 changes that check, not its bound alone.
- 2026-12-21 — Pin: openmoonray `natron/m958-deep-fixes` 90bf76cfcc, on top of M513 - MoonRay OIDN Denoiser's 49bdb343a3. The branch is stacked on M513's and merges after it.
- 2026-12-21 — Debug repeat (6 at once, run 50843331679, unpatched MoonRay): 6 of 30 iterations failed, and all six fit the diagnosis. Four are lost adds: Veil alpha 0.375 for 0.5 in `VolumeCompressionRes...` (twice) and `OpacityOnlyGivesFog...`, one of 4 samples, and 0.46875 for 0.5 in `FogBehindAPresenceCardHeldOut...`, one of 16. One is the z-merge split (+0.0666698 at pixel 8,10). One is the lit scene's own flat variation (0.01416 in deep and flat alike). Evidence in `.local/tmp/m958-p1-evidence/dbg-p6-50843331679`.
- 2026-12-21 — More evidence from before the fix (natron-executor-1, F38 PR CI runs 50834681568 and 50834910268): `OpacityOnlyGivesFogTheCoverageOfFull`, `FogBehindAPresenceCardHeldOutByACardMatchesTheFlatRenderOfTheCutFog` and `OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` each failed, with a different case failing on the serial retry. All three are in the 30x repeats that check the fix (runs 50862702270 and 50862764910).
- 2026-12-21 — Release repeat with the fix (8 at once, run 50862702270): 30 of 30 passed, against 20 of 30 before it, and the full ctest passed. Flattened deep is within 0.004 of its own flat image in every render that is compared.
- 2026-12-21 — Known limit, not caused by this milestone (read from the MoonRay source, not confirmed by a render): in `ACardInsideFogHeldOutBehindIt...` deep differs from its own flat by up to 0.178 on about 300 pixels. MoonRay resolves a part-present surface at random once a ray's throughput is below 0.25. The flat pass counts the fog in that throughput and the deep surface pass does not, so the flat image is noisy where the deep samples hold the exact coverage. The difference is noise and falls with more pixel samples. The fork commits do not touch `PathIntegrator.cc`, where this happens. A follow-up is in the inbox.
- 2026-12-21 — Debug repeat with the fix (6 at once, run 50862764910): 30 of 30 passed, against 24 of 30 before it, and the full ctest passed (1511). The branch now includes M367 - USD Camera Exposure (4da53f29b7), which changes the same readback, and merges after it. That merge was not in the repeats; PR CI covers it.
- 2026-12-22 — Merged to main as 5f4888601b (PR #745) after PR CI run 51012036783.
