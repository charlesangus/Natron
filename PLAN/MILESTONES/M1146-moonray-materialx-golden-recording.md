# M1146 - MoonRay MaterialX Golden Recording

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Recording goldens fails in `USDRenderMoonRayMtlxSurfacesTest.GoldenGltfRendersAtDefaultsAndPerLobe` (`USDRenderMoonRayMtlx_Test.cpp:747`), although the test passes in a normal run. The recording that showed it also rewrote 87 USDRender goldens: M294 - ZDefocus Engine Revisit gate 25, run 51695666510. M1096 - Gate Flakes Round 4 found that no milestone owned it (its scan notes are in `.local/tmp/m1096-scan/`). Find out why recording takes a different path from comparing, fix it, and establish whether the 87 rewritten goldens were real differences or a side effect.

Blocked on: the cause. Reproduce a recording run in the published CI image first; the fix depends on what it shows.

Acceptance sketch:
- A `--record-goldens` run passes on an unchanged tree.
- That run leaves the committed goldens unchanged, or every change is explained.
