
- **Flaky test (natron-executor-5, 2026-12-04):** `ProgressiveRenderTest.AMoonRaySessionThatStopsAnsweringIsMadeAgainOnceThenFails` timed out in M257's gate (run 47404683003: "the first session's remaking did not happen in 120 s", restarts 1, stallRemakes 0) on a change that doesn't touch MoonRay; it passed in M461's gate on the same day. Needs a look at the stall-remake timing.
