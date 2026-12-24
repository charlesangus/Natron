# M1054 - MoonRay Immediate Abort

**Blocked on:** evidence from real use (not CI) that a MoonRay abort is slow enough to matter — a user report or a profile of an interactive session. The user decided on 2026-12-24 that the fork work is "a lot of engineering for what is basically a test artifact" and to revisit it only "if this becomes an issue in actual use and not just abstract tests".

**Goal:** A MoonRay render aborted during its first pass returns promptly under load, by making the Arras session start cancellable, and a pass that ignores every stop no longer blocks the caller after the watchdog fires.

Stub, split out of M908 - MoonRay First Pass Blocks Cancel, which measured the problem, ranked the options and shipped only a widened test bound (5 s).

## Starting points
- **Measurements and ranked options:** M908's `## Findings` and `## Options` (milestone file). Idle abort 0.35 s; loaded 1.84 s median, max 3.25 s; the wait is mostly Arras session start (spawn `execComp`, wait for connect-back: 1.6 s median loaded). Sync and the scene send each fit under 0.5 s. The denoiser does not delay the abort.
- **Recommended route:** (i-b) cancellable `createSession` in arras4_core (`LocalSession::mConnectCancelled` is already polled every 100 ms) plus hdMoonray `Stop`/`IsStopSupported`, so Natron's existing `StopRenderer` path works; pin bump of the forks and dev image. Optional (i-a) async connect for faster first renders. M908 Phases 908.2-908.5 hold the elaborated tasks.
- **Watchdog abandon (M678 review finding 0, PR #714):** a pass that ignores every stop still blocks `runAndWait` after `ProgressWatch::fireIfStalled`. M908.P4.T1-T3 hold the elaborated tasks (heap-held abandonable jobs on `RenderThread`).
- **Probes:** env-gated pass trace and abort-test probes in e311ba984a on branch milestone/m908-moonray-first-pass-blocks-cancel (not merged): `NATRON_MOONRAY_PASS_TRACE`, `NATRON_TEST_HDM_LOG`, `NATRON_TEST_MOONRAY_DENOISE`, `Probe.USDRenderMoonRay*` ctest entries, `HeavySceneTimingProbe`.
- **When done:** set the two abort tests' bound back to 1 s (`USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly`, `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond`).

## Decisions
