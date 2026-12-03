# M725 - MoonRay Progressive Frame Count

`ProgressiveRenderTest.AMoonRayRenderShowsItsImagesBetweenSampleCounts` (`Tests/Scene/ProgressiveRender_Test.cpp` ~2435–2468) still flakes after M711 - MoonRay Progressive Test Timing raised the test's `maxFps` to 120: M712's PR CI run 47037961592 attempt 2 failed with the same `active 1, stopped 0, paused 0, converged 1, samples 2 of 2, restarts 1, engines 1, frames 3, error ''`. Three frames at 12 fps and at 120 fps means the frame cap was never the limit — M711's diagnosis was wrong. Something else bounds how many images the MoonRay progressive render publishes before it converges (Arras frame delivery per pass, `moonRaySamplesOf` reading 1 until done, coalescing in `ProgressiveRender`'s publish path, or the render simply finishing in ~3 deliveries).

## Scope

**In:**
- Find what decides the number of published frames for this render and why it is sometimes 3; fix the test (or the product, if frames that should be shown are dropped) so the check "three frames of one sample count" is reliable. If MoonRay can't guarantee three intermediate frames for a 2-sample render, change what the test renders (not the wait) so it can.
- Confirm the fix with the test repeated in the gate, and record why M711's change didn't help.

**Out:**
- Longer waits or retries.

## Phase 725.1: Fix

- [x] M725.P1.T1 — Make the MoonRay progressive render reliably show three frames at one sample count
  - files: `Tests/Scene/ProgressiveRender_Test.cpp` (~2435–2468, settings), `Engine/Nodes/Scene/HydraRenderImpl.cpp` (`moonRaySamplesOf` ~356–380, frame publication), `Engine/Nodes/Scene/ProgressiveRender*.{h,cpp}`, hdMoonray settings (`MoonRaySettings.cpp`)
  - approach: Trace frame delivery from hdMoonray to the test's callback; count deliveries vs passes; find what limits it. Decide the minimal change (product or test) and record the evidence in Decisions.
  - verify: gate with `--repeat-test '^ProgressiveRenderTest$':50` green.
  - size: M

## Decisions
- 2026-12-03 (implementer) — Root cause: images dropped by the publish gate, not a frame cap. `refine` publishes a MoonRay pass only when samples, convergence or `percentDone` change (`HydraRenderImpl.cpp` `changed`/`publish`, ~6178/6199 before the fix). hdMoonray's `percentDone` is the header progress of the last image (`mcrt_dataio` `ClientReceiverFb.cc:640`), which MoonRay computes from camera samples *submitted* (`RenderDriver::getPassProgressPercentage`, `mPrimaryRaysSubmitted`, bumped in `RenderFramePasses.cc:826` when rays are queued). The vectorized engine (executionMode auto) queues primary rays (`queuePrimaryRay`) into 1024-entry per-thread ray queues (`ThreadLocalState.cc:173`), so on the 32x32, 4-spp image (4096 samples) progress reaches ~the whole frame within a queue flush or two while the 16/16 light/BSDF shading drains; progmcrt keeps sending images at maxFps all the while (`RenderContextDriver::sendDelta`, keyed on film activity), but each has the same `percentDone`, so the worker publishes none. Hence 1 partial frame + the complete-but-not-yet-converged frame (hdMoonray's deferred `IsConverged`, `RenderPass.cc:30`) + the converged one = `frames 3`, at 12 or 120 fps alike; a pass sometimes catches a second progress value and the test passes. Inferred from source (openmoonray, mcrt_computation, mcrt_dataio); not observed with a trace.
- 2026-12-03 (implementer) — Why M711 didn't help: a higher fps sends more images, but they all carry the pinned progress, so none was published.
- 2026-12-03 (implementer) — Fix (product): the worker also publishes a MoonRay pass when hdMoonray's `totalClockTime` stat (the time of its last session message, set per ProgressiveFrame in `ArrasRenderer::messageHandler`) moved, and drops that publish when the read pixels equal the last frame's byte for byte (statistics-only messages leave the buffers unresolved). Test keeps its settings; comment rewritten. Not built or run.
- 2026-12-03 (PM, review round 1) — An arrival-only trigger (MoonRay only) compares the engine's colour buffer in place against the shown frame's colour, 2048 pixels at a time, before any readback; identical colour drops the message with no allocation or depth work. Only the resolve/map and that compare run under `engineMutex`. Depth is no longer compared. GPU-resident or size-mismatched frames fall back to the full read. Follow-up filed: an `imageCount` render stat from our hdMoonray fork (ClientReceiverFb's activity counter) would replace the time-stamp trigger and the compare.
- 2026-12-03 (PM) — Merged as PR #501 (a91c815390) after two green PR CI attempts on run 47104502573 (main merged in after a one-off USDRenderRendererTest failure that didn't reproduce in 10 repeats).
