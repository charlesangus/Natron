## Pending


### change-request — 2026-12-18 — natron-executor-3
- refs: M317
Two keyer edge behaviours to decide, plus a cleanup, found while writing M317 - Traditional Keyer's problem-pixel tests (ae3c2fcbd3):
- With the default Soft Color inside replace, an untouched pixel with infinite luma comes out with NaN RGB. Should it pass through unchanged, per the scene-linear "values pass through" rule?
- ColorDifferenceKeyer turns a float-max blue pixel into alpha -inf with NaN RGB. Its alpha is unclamped by design, but the RGB is NaN.
- On a blue screen, ColorDifferenceKeyer gives infinite white (and negative infinite white) a NaN alpha, because the colour difference is inf − inf. Should a NaN difference key nothing?
- `boundForKeying` in `Engine/Nodes/Image/ColorMath.h` has no callers, and its comment still refers to "the OpenFX keyers". Delete it.


- **2026-12-20 · info · refs: M524** — Flakes in gate run 50607428596 (M524 - Vertical Node Style), both of which timed out once at 300 s and passed on retry: `NatronUtilityRasterPart4` (fourth time) and `Backends/NatronUtilityDeep`.
- **2026-12-20 · change-request · refs: M524** — Run the GUI bench rule for M524 - Vertical Node Style (`tools/bench/gui/run.sh --xvfb` against a fresh main AppImage, both in one sitting) on a host with Docker. The milestone shipped without it because the natron-executor-4 host has no Docker. Look for regressions in drag/move and graph redraw with many nodes, now that Edge chooses between curves and straight lines per pipe and the graph runs connector hit tests on mouse move.

### 2026-12-20T06:10:00Z — flake
- refs: M573
- M573 - USDLightMixer Node PR CI (run 50598279086, e64121bd2c) debug Test leg on a slow runner: timeouts in NatronUtilityRasterPart4, USDRenderMoonRayLooksTest, Backends/NatronUtilityAovFilm, Backends/NatronUtilityCancelLatency, Backends/NatronUtilityDeep, Backends/NatronUtilityProjection; abort-latency failures `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (1.44 s) and `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` (1.41 s). The 2048x2048 MoonRay render took 63 s (passes elsewhere in ~38 s). Rerunning the failed job.

### 2026-12-20T12:00:00Z — info
- refs: M879
- from: cat-plan drain (split from a 2026-12-20 entry by natron-executor-4 that also named M500, now done)
- M500 - USDProject3D Lens Maps (done, merged into F34 - Scene Lens Distortion) made small additive edits in `Engine/Nodes/Scene/LiveTextureStore.{h,cpp}` (a lens-map `LiveTextureSource` kind, baked in `prepare()`) and `Gui/SceneViewport.cpp` (prepares downstream lens-map sources in the sync worker). M879 - Texture Painting UAT Round 2 also lists these files. Expect textual conflicts only; whichever of F34 and M879 lands second resolves them.
