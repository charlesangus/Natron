# M725 - MoonRay Progressive Frame Count

`ProgressiveRenderTest.AMoonRayRenderShowsItsImagesBetweenSampleCounts` (`Tests/Scene/ProgressiveRender_Test.cpp` ~2435–2468) still flakes after M711 - MoonRay Progressive Test Timing raised the test's `maxFps` to 120: M712's PR CI run 47037961592 attempt 2 failed with the same `active 1, stopped 0, paused 0, converged 1, samples 2 of 2, restarts 1, engines 1, frames 3, error ''`. Three frames at 12 fps and at 120 fps means the frame cap was never the limit — M711's diagnosis was wrong. Something else bounds how many images the MoonRay progressive render publishes before it converges (Arras frame delivery per pass, `moonRaySamplesOf` reading 1 until done, coalescing in `ProgressiveRender`'s publish path, or the render simply finishing in ~3 deliveries).

## Scope

**In:**
- Find what decides the number of published frames for this render and why it is sometimes 3; fix the test (or the product, if frames that should be shown are dropped) so the check "three frames of one sample count" is reliable. If MoonRay can't guarantee three intermediate frames for a 2-sample render, change what the test renders (not the wait) so it can.
- Confirm the fix with the test repeated in the gate, and record why M711's change didn't help.

**Out:**
- Longer waits or retries.

## Phase 725.1: Fix

- [ ] M725.P1.T1 — Make the MoonRay progressive render reliably show three frames at one sample count
  - files: `Tests/Scene/ProgressiveRender_Test.cpp` (~2435–2468, settings), `Engine/Nodes/Scene/HydraRenderImpl.cpp` (`moonRaySamplesOf` ~356–380, frame publication), `Engine/Nodes/Scene/ProgressiveRender*.{h,cpp}`, hdMoonray settings (`MoonRaySettings.cpp`)
  - approach: Trace frame delivery from hdMoonray to the test's callback; count deliveries vs passes; find what limits it. Decide the minimal change (product or test) and record the evidence in Decisions.
  - verify: gate with `--repeat-test '^ProgressiveRenderTest$':50` green.
  - size: M

## Decisions
