# M857 - MoonRay Deep Abort Timing Flake

Stub. `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` (`Tests/Scene/USDRenderMoonRay_Test.cpp` ~3544, from F24 - Deep Rendering) took 1.23 s against its 1 s limit in remote gate run 48274597761 (M856 branch, 2026-12-09), then passed on ctest's rerun. Find whether MoonRay's deep abort sometimes really is slow (the `{dispatcherExit} ... socket was disconnected` teardown precedes it) or whether the bound is measuring setup, and fix the cause rather than widening the limit (renders must cancel fast).
