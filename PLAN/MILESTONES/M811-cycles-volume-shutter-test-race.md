# M811 - Cycles Volume Shutter Test Race

`VolumeRenderCycles.TheStageRateScalesTheVelocity` failed in PR CI's debug Test job (run 47539258279, job 145796690528) and passed on retry. At `Tests/Scene/VolumeRender_Test.cpp` ~699 (`expectTheRateScalesTheVelocity`), `darkened24 > 0.05*stillTrail` got 4.7e-05 against 0.050. The plugin log said: "the 24 a second shutter does not blur, still 1.007 (fresh engine, watched, 18 passes, 0 remakes, 16 samples, resets requested 2 written 2 converged 2)". The motion-blurred frame rendered as if the stage-rate or shutter change had not reached the engine, which points to a reset race between the edit and convergence. This milestone reproduces it and fixes the race, preferring an engine fix over loosening the test.

## Scope

**In:**
- Reproducing the failure with a repeat run on the debug preset.
- Finding whether the stale frame comes from the engine (a reset or shutter setting lost or applied after the frame converged) or from the test's render sequence.
- Fixing the cause; if it is the engine, a regression test that does not rely on timing luck.

**Out:**
- MoonRay's version of the test (`VolumeRenderMoonRay.TheStageRateScalesTheVelocity`): not seen failing.
- Loosening the 0.05 threshold.

**Edge cases:**
- "Fresh engine" in the trace: the failing render ran on a new engine, so the shutter setting at engine creation (`HydraRenderImpl.cpp` ~2380, `kRenderDelegateUtilityShutterSetting`) and the Cycles motion-blur setup are in play, not only live edits.
- The render counted `resets requested 2 written 2 converged 2` yet drew no blur: the reset happened but may have used the closed-shutter scene.

**Assumptions:**
- The race is in the product if a user editing the stage rate or shutter live could hit it; the first task decides which. If it proves test-only, the fix is the test's wait condition and the reason is recorded in Decisions.

## Phase 811.1: Reproduce and locate

- [x] M811.P1.T1 — Reproduce with a repeat run
  - files: `tools/ci/remote/build.sh` (`--repeat-test`), `Tests/Scene/VolumeRender_Test.cpp` (`expectTheRateScalesTheVelocity` ~680-700, `dilatedVelocityAt` ~240, `traceOf` ~365)
  - approach: run `--repeat-test VolumeRenderCycles:30` on the debug preset with `--repeat-parallel` at its default or higher; collect each failing iteration's trace line. If it does not reproduce, add the per-render trace (shutter, rate, samples at the time the pass starts) to the failure message first and repeat.
  - verify: at least one failing iteration with its trace, or 30 clean iterations plus a recorded note that CI evidence only is available.
  - size: M

- [x] M811.P1.T2 — Trace the shutter and rate from the stage to the Cycles session
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (engine key ~4181-4215 including `shutter`; settings ~2380-2441; reset counters ~483-501, ~2687), the Cycles delegate's motion-blur sync in `libs/`
  - approach: follow how `timeCodesPerSecond` and the open/close times reach the engine key, the engine's settings and the delegate's sync, and where the three resets (requested, written, converged) are produced; find the order in which the first 24-a-second render could converge before the shutter-bearing sync lands. Write the cause in Decisions.
  - verify: Decisions names the exact sequence with file and line evidence, backed by T1's failing trace.
  - size: L

## Phase 811.2: Fix

- [x] M811.P2.T1 — Fix the cause
  - files: as found in M811.P1.T2 (expected `Engine/Nodes/Scene/HydraRenderImpl.cpp` and/or `Tests/Scene/VolumeRender_Test.cpp`)
  - approach: make the shutter and stage rate part of what an engine reset waits for and what its convergence is judged against, so a frame converged under the old values is never returned for the new ones; if the cause is the test only, wait on the render's written-and-converged counts matching the request. No threshold change.
  - verify: the failing trace from T1 no longer occurs in a 30-iteration run; a deterministic regression test (inserting an edit between the pass and convergence through a test hook or a fake clock if the cause is in the engine) fails before the fix and passes after.
  - size: L

**Verification gate:** `--repeat-test VolumeRenderCycles:30` on the debug preset ends with zero FAILED lines (count FAILED lines in the repeat log, not PASSED); the whole `VolumeRender*` and `USDRenderCycles*` ctest legs stay green.

## Decisions

- 2026-12-05 (P1.T2, natron-executor-4, opus consultant): the test makes no live edit. Each of `expectTheRateScalesTheVelocity`'s four renders is a fresh `Session` and engine (`VolumeRender_Test.cpp` ~492, `HydraRenderImpl.cpp` ~4521-4535), and the rate and camera shutter enter the frame key (~4209-4210), so this is a Cycles-delegate product fault on a fresh engine, not a stale frame. "resets requested 2 written 2 converged 2" only proves the buffers belong to the second reset (`output_driver.cpp` 84-101), not that velocity was in the scene. Candidates, most likely first:
  - (1) The velocity grid failed to load. `HdCyclesVolumeLoader` swallows every exception (`field.cpp` 43-47), so the volume renders unblurred and converges normally. M668.P1.T3 logged that error, and the darkened value is exactly 4.7e-05 in M706, M668 and M811.
  - (2) The unlocked kernel-load window in `Scene::device_update` (`scene.cpp` 236-241): a Hydra resync there finds `try_lock` busy (`render_pass.cpp` 100) and requests no reset.
  Separately, a live stage-rate edit never reaches Cycles: metadata is not in `engineChanges` (~2397), and USD publishes the scene-globals rate only before populate. Fix design:
  - the fork's `GetRenderStats` reports the rendered reset's shutter, rate, volumes with motion and field-load failures;
  - `RestartWatch::after` accepts convergence only when those match;
  - a failed field load is retried and surfaced in `Result.errors`;
  - a rate change remakes the engine.
  Line numbers come from fork commit 925817b3b, not the pin 3d9d10a. T1's repeat run (47592015799) should name the candidate.
- 2026-12-06 (P1.T1, natron-executor-4): a debug repeat of VolumeRenderCycles ×30 (run 47592015799) passed 30 of 30, so there is no local repro and the CI failure is the only evidence. The fix has to make the stale converged frame impossible or visible whatever the timing (P2.T1).
- 2026-12-06 (P2.T1, natron-executor-4, opus implementer): `HydraRenderImpl` accepts a converged Cycles frame only when the delegate's new stats match the request. Those stats cover the rendered reset, shutter, motion blur, rate, volumes with velocity or motion, and field-load failures or retries. The first mismatch remakes the engine; a second fails the render. Recovered field reads go to `Result.errors`, and a Cycles build that lacks the stats is trusted as before. In the Cycles fork, branch `natron/m811-render-stats` at 1119e70e75 (off 3d9d10a), the loader reports field-load failures and retries a failed read up to twice before convergence; test hook `HDCYCLES_TEST_FIELD_LOAD_FAILURES`. The Dockerfile is repinned (SHA256 8802782722…). A live `timeCodesPerSecond` change remakes the engine for every renderer except Storm. New tests: `ALiveStageRateEditChangesTheBlur`, `AVelocityFieldThatFailsOnceIsLoadedAgain`, `AVelocityFieldThatNeverLoadsFailsTheRender`. Behaviour change: a field that keeps failing now fails the render instead of drawing without it. The progressive render path is not covered. Code 004bde5497; gate m811-g1 run 47625808321 (debug, VolumeRenderCycles ×30).
- 2026-12-06 (gate g1 run 47625808321 and fixes, natron-executor-4): the reset check rejected normal renders (USDRenderCyclesMotion shutter tests, CuratedKnobsReachTheDelegate). The cause: `delayed_reset_buffer_params` counts its own reset when the session thread takes scene edits nobody asked a reset for, and the record was written only for resets the pass asked for. Fork 2cdeeb48 re-records under the scene lock when the record lags, and `IsConverged` now also requires the record to match the latest reset. The forced field failure also crashed in `volume_attribute_float4`. A failed grid left the texture at `KERNEL_IMAGE_NONE`, the volume kept the attribute plus `SD_OBJECT_HAS_VOLUME_MOTION`, and the unguarded 3D lookup read out of bounds. Fork 0af5d10d fixes it: the attribute is dropped, motion is cleared, and the 3D lookup is guarded. Pinned in 8449ff85f6; gate m811-g2.
- 2026-12-06 (review round 1, PR #592, Claude opus; covers the fork): 2 major, 6 minor and 3 nit findings, all fixed. Batch and progressive renders now share one Cycles converged-frame check: accept, wait, remake once, or fail. The progressive path re-reads the stats outside the outer lock, so cancels stay fast, and a stage-rate change drops its engine. Field-load-only mismatches fail without a remake, stats are re-read after convergence, and the rate remake is limited to Cycles. In fork 04065b15, a field retry ends after 3 passes without a new load. Absent grids are reported separately (`fieldsAbsent`, a warning rather than a failure) and stop counting towards velocity motion. Errors from the file-exists check are load failures, and the empty 3D image guard returns zero. The env-var test hook is replaced by the per-session render setting `natron:testFieldLoadFailures`. New tests: `ProgressiveRenderTest.ALiveStageRateEditChangesTheVolumesBlur` and `VolumeRenderCycles.AnAbsentGridIsAWarningNotAFailure`. Open: in the viewer, recovered and absent field warnings do not reach the user (`Status` has only an error field). Code acd980211e; gate m811-r1 run 47658030455 (release ctest + VolumeRenderCycles ×30).
- 2026-12-06 (gate r4 run 47700162611, natron-executor-4): VolumeRenderCycles passed 30 of 30 repeat iterations (pattern anchored as ^VolumeRenderCycles$, since main's Repeat.VolumeRenderCycles also matched the bare name). The full suite's one failure, WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort, is the known main flake already in the inbox. PR #592 merged after green PR CI.
