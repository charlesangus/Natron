# M711 - MoonRay Progressive Test Timing

`ProgressiveRenderTest.AMoonRayRenderShowsItsImagesBetweenSampleCounts` (`Tests/Scene/ProgressiveRender_Test.cpp` ~2435–2468) flakes: `waitUntil(sameCount() >= kFrames, "three frames of one sample count")` runs out its 120 s. Seen on M708 - Viewer Renders Without UI Context's gate 2 (run 46926635545) and PR CI (run 46951160064). Not a stall: the render ends `converged 1, samples 2 of 2, restarts 1, frames 3, error ''`. MoonRay publishes at most 12 frames/s (`Engine/Nodes/Scene/MoonRaySettings.cpp` ~222) and `moonRaySamplesOf` (`HydraRenderImpl.cpp` ~356–380) reads 1 until the render completes, so the 32x32, 2-thread render (16 light / 16 BSDF samples) can converge before a third frame at one sample count on a fast runner. Inbox 2026-12-02T19:00.

## Scope

**In:**
- Make the render reliably outlast three frame intervals at one sample count — e.g. a larger image, more samples per pass, or a higher frame-rate setting in the test — without weakening what the test checks (frames shown between sample counts).

**Out:**
- Product changes; a longer wait; retries.

## Phase 711.1: Fix

- [x] M711.P1.T1 — Make the MoonRay progressive test's render outlast three frames
  - files: `Tests/Scene/ProgressiveRender_Test.cpp` (the test ~2435–2468, `kSize` ~101, `newRender`/settings), `Engine/Nodes/Scene/MoonRaySettings.cpp` (frame-rate setting name)
  - approach: Pick the change that keeps the test fast but makes convergence take well over 3/12 s on any runner (state the margin in Decisions).
  - verify: gate with `ctest -R ProgressiveRenderTest --repeat until-fail:30 -j4` green.
  - size: S

## Decisions
- 2026-12-02 (PM, from the implementer) — The test sets `maxFps` to 120 for its MoonRay render (default 12): three frames then take ~25 ms against a ~250 ms render, a ~10x margin, with image size, samples and the wait unchanged.
- 2026-12-02 (PM) — Merged as PR #492 (42acdad0ed) after two green PR CI attempts on run 46986470675.
