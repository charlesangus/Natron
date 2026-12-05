## Pending

### 2026-12-04T22:00:00Z — change-request — Tablet pen Ctrl+press sets the 3D clone source
- refs: F11
- from: natron-executor-3 (F11 - Texture Painting UAT round 3)

Ctrl+click now sets the clone/reveal source for USDTexturePaint and GeoTexturePaint in the 3D viewer, but only on the mouse path (`SceneViewport::mousePressEvent` offers an exact Ctrl+left press to `USDTexturePaintInteract::setCloneSource` before tumble). The `TabletPress` path is unchanged, so with a pen Ctrl+press still tumbles and there is no way to set the clone source from a tablet. Route Ctrl+pen-press through the same clone-source arbitration (Clone or Reveal tool selected, no stroke open; otherwise navigation as now), and cover it in a GUI check using the `natronScenePaintCloneSource` property. Small, E9.

### 2026-12-03T23:30:00Z — change-request
- refs: none
- Flaky test on main (priority, affects every gate): `USDRenderRendererTest.SceneDefaultFallsBackToNatronUtilityThenStorm` (Tests/Scene/USDRender_Test.cpp ~:1502, added by M285 - Utility Renderer AOVs, PR #513) fails under parallel ctest load — with Natron Utility forced unavailable it still reads `HdNatronUtilityRendererPlugin` — and passes on the serial rerun (seen in M286's gate run 47212644685). Likely the forced-unavailable flag (`RenderDelegates::setUtilityUnavailableForFallback`) races the node's cached settings summary or a settings-worker read, so the resolved renderer is read before/after the toggle lands. Fix the test to settle the settings worker after toggling (or read the fallback directly), and check the production path re-resolves when availability changes. Found by natron-executor-5.

### 2026-12-03T21:30:00Z — change-request — Rotate traced shift and rim between anamorphic grid points
- refs: M476
- from: natron-executor-6 (M476 - Traced Anamorphic Bokeh, PR #521 review round 1)

When the 2D anamorphic field table blends between grid points, `toFrame` rotates the kernel but not the decentre shift or the rim centre, which are scalar today. Carry a vector shift and a 2D rim centre through `LensTable`, `BokehKernel` and `TracedLens`, rotate them with the kernel, and add an off-axis test comparing a blended lookup with a directly traced point. Small to medium, E24, F13 - ZDefocus Rework.

### 2026-12-03T17:30:00Z — change-request
- refs: none
- `Engine/Nodes/Time/docs/FrameHold.md` (on main) carries a "Port audit (every OFX and Nuke control)" table naming Nuke and its knob defaults, which node docs must never do (parity audits belong in reports). Move the audit out of the shipped docs and keep only the user-facing knob descriptions. Spotted while M435 - Overlays Deform Through Warps added an overlay section to that page (natron-executor-5).

### 2026-12-03T14:00:00Z — change-request — TimeWarp and Retime on geometry
- refs: M726
- from: bosley-executor-2 (F21 - Geometry Operators UAT, user decision 2026-12-03: hybrid time nodes)

New Feature, E9: TimeWarp and Retime (and the other `TimeSampledEffect` nodes where it makes sense) accept geometry and VDB. Nearest/single-sample results route like M726; Blend/Box need a geometry frame blend — interpolate P and other attributes between two frames when topology matches, fall back to Nearest when it changes; rescale velocity by speed; watch sub-frame cook cost. `TimeSampledEffect` (`Engine/Nodes/Time/TimeSampledEffect.h` ~84–140) is image-only and FINAL today. Size M.

### 2026-12-03T14:00:01Z — change-request — USD time remapping for the time nodes
- refs: M726
- from: bosley-executor-2 (F21 - Geometry Operators UAT, user decision 2026-12-03)

New Feature, E9: FrameHold, TimeOffset, TimeWarp and Retime on scenes. Author the time change into the scene so the viewer, Hydra and USDWrite all see it: TimeOffset / linear Retime as an `SdfLayerOffset` (offset, scale) on the upstream layers; FrameHold (scale 0) and TimeWarp curves via value clips or baked samples. Needs per-layer offsets in `ScenePayload` (flat stack today, `SceneOps.cpp` ~785), SceneStage and the query pool, and USDWrite. Until then M726 refuses scene inputs. Size L.

### 2026-12-03T14:00:00Z — change-request
- refs: none
- New milestone candidate, "Render Settings Without A Camera": a render settings prim (or RenderProduct) that names no camera makes `UsdRenderComputeSpec` drop the product and all its RenderVars, so USDRender (e.g. on Scene Default with no USDRenderSettings node) silently produces no AOVs; the only sign is USD's "Could not find camera <> for the render product" runtime error. Decide the behaviour (warn on the node, and/or fall back to the scene's primary or viewer camera the way the reference 3D DCC does) and add a test. Found while fixing a test in M285 - Utility Renderer AOVs (natron-executor-5).

### 2026-12-03T12:00:00Z — change-request — Traced lenses focused past infinity by Filmback Offset
- refs: M473
- from: natron-executor-6 (M473 - Lens Camera And Focus Controls, PR #505 review round 1)

With a traced lens, a negative Filmback Offset (past infinity) or one focusing nearer than the focal length is clamped before the lens table is built, so the Scope edge cases hold only for the thin lens. Fix: pass the offset into `LensTableParams` and the cache key and place the sensor at the infinity focus plus the offset; let `Optics::focusTo()` accept a virtual focus; extend the table's u axis beyond 1 for a virtual focus; and handle a negative rInf in `tracedRadiiAtInfinity`, the kernel caps and the GPU stages. Medium, E24, F13 - ZDefocus Rework.

### 2026-12-03T10:00:00Z — change-request — hdMoonray image counter in render stats
- refs: M725
- from: bosley-executor-2 (M725 - MoonRay Progressive Frame Count review round 1)

Natron publishes a MoonRay pass when hdMoonray's `totalClockTime` moves and then compares colour in place to drop statistics-only messages. Our hdMoonray fork (`build/forks/hdMoonray`) can expose a real image counter instead: store `mFbReceiver->getFbActivityCounter()` (bumped only for image-carrying messages, `ClientReceiverFb.cc:641`) in `ArrasRenderer::messageHandler` next to `mProgress`, add `Renderer::getImageCount()` (0 in NullRenderer), and report `stats["imageCount"]` in `RenderDelegate::GetRenderStats`. Then trigger on it in `HydraRenderImpl.cpp` and remove the colour compare. Note the stats are only filled while the frame is incomplete. Small, E9; needs a fork pin.

### 2026-12-03T09:30:00Z — change-request
- refs: none
- New milestone candidate, "USDRender Provisional Settings Refresh": `USDRender::storeSettingsSummary()` drops a provisional settings summary when the node's hash moves during the settings read (a USDRead's hash is a placeholder until its file is walked), with no refresh, so the output format or other summary-derived state shown before the first read can stay stale until something else invalidates the node. M285 - Utility Renderer AOVs fixed the same pattern for the layer list only (provisional answers recorded per frame, corrected once a spec is cached, at most one refresh). Apply the same record-and-correct approach to the settings summary, with a regression test that queries the summary before the worker read completes. Found by the M285 menu-staleness fix (natron-executor-5).

### 2026-12-03T09:30:00Z — change-request — EdgePush edge mask on the GPU
- refs: M238
- from: natron-executor-6 (M238 - EdgePush And Edge Fill Kit, task M238.P2.T2)

EdgePush renders colour on the GPU but its edge-mask layer on the CPU: a GPU query for the mask plane reads the source in that plane, which upstream does not produce, so `recordEdgeMaskGpu` cannot get source colour and alpha. Let a Passes op in `StagedImageEffect` read the source's colour layer for a non-colour output plane, then route EdgePush's mask through the GPU so a mask-enabled render needs no CPU fill. The EdgeClamp, EdgeSmear and other F39 - Edge Extend Family nodes will hit the same limit. Small, E3.

### 2026-12-03T08:40:00Z — change-request — ONNX Runtime 1.31.1 download returns 404 on a cold asset build
- refs: none
- from: natron-executor-6 (found in M238 - EdgePush And Edge Fill Kit's phase gate)

`tools/ci/local/fetch-assets.sh` downloads `https://github.com/microsoft/onnxruntime/releases/download/v1.31.1/onnxruntime-linux-x64-1.31.1.tgz`, which returned HTTP 404 on remote run 47065215504 (job "Build · release"). Gates only pass today because the remote assets cache is warm; any change to fetch-assets.sh, or a cache eviction, makes every remote build fail before compiling. Check the release name or pin a version whose asset exists, and consider mirroring it. Small, E2.

### 2026-12-03T05:00:00Z — change-request — Abort-everything leaves a skip-to-most-recent queued render running
- refs: M703, M712
- from: bosley-executor-2 (found fixing M712 - Scheduler Idle Abort Hand-Back review round 1)

On a skip-to-most-recent `GenericSchedulerThread`, an abort-everything cancel (`abortQueuedTask && !keepOldestRender`) sent while a task is running only adds to the abort count. A task B queued before the cancel survives the Aborted reset, and if nothing is queued after it, B runs in full although the caller got true. Apply M712's marking (`_abortedBeforeTaken` on the task taken next when an abort-everything was counted) in the Aborted reset for skip-to-most-recent schedulers too, with a stop-window test. Small, E14.

### 2026-12-03T04:00:00Z — change-request — RawDemosaic mask views show nothing when zoomed out
- refs: M165, M303
- from: bosley-executor-2 (found diagnosing M665 - Python Destroy Auto-Reconnect's m165 GUI run)

With the "Zoomed-Out Demosaic" preference on its default, Fast, RawDemosaic below 100% zoom takes the preview path (`Engine/Nodes/Raw/RawDemosaic.cpp` ~1107–1118), which returns before the mask is built (~1294), so the Dual, Sharpened Areas and Radius mask views change nothing on screen and give no message. This matches M303's recorded Fast behaviour, but a user turning on a mask view while fitted sees nothing. Decide the behaviour: e.g. compute the mask at full resolution when a mask view is on (even in Fast), or show a viewer note asking to zoom to 100% or switch to Full. `Tests/gui/m165_raw_aids.py` now forces Full to test the views. Small, E17.

### 2026-12-03T05:00:00Z — new-milestone — Volumes in the Natron Utility renderer
- refs: F22, F7
- from: bosley-executor (user request during F22 - Native VDB UAT)

The user asked for volume support in the Natron Utility renderer as a follow-up: nothing is planned for it today. Scope to elaborate: render `UsdVolVolume` prims with OpenVDB fields (density, and emission/temperature through the volume material) on the Utility CPU and GPU paths, honouring USDVolumeMaterial's density, colour, emission and ramp knobs, with the same defaults as Storm's default volume material. User request, after F22 ships.

### 2026-12-03T08:00:00Z — change-request — VolumeRenderCycles.TheStageRateScalesTheVelocity is intermittent
- refs: M648, F22, F2
- from: bosley-executor

`VolumeRender_Test.cpp:699` fails now and then on the remote gates: "the 24 a second shutter does not blur" (darkened24 4.7e-05 against 0.05 × stillTrail; engine "fresh, converged"). Seen on m355-gate3 (run 47036126484, F2 base) and f22-r4c (run 47039177116), while m716-gate2 (47036585896, F2 base, same hour) passed it. Neither change touches volume velocity or Cycles motion blur. Find why the 24 fps shutter render sometimes has no motion blur (velocity field or shutter not applied on a fresh engine, a race with the stage rate edit, or a converged render taken before the edit lands), and make the test deterministic.

### 2026-12-03T09:00:00Z — change-request — USDWrite leaves string-typed natron:// texture paths unexported
- refs: M355, M343, F2
- from: bosley-executor

USDWrite rewrites `natron://` texture URIs to exported files through `UsdUtilsModifyAssetPaths`, which only sees `asset`-typed values. Native Cycles `image_texture` `filename` is a string input (the builder authors it that way, and M355's USDShaderTweak now swaps images into it), so a written stage keeps the `natron://` string, which nothing outside Natron can read. Make USDWrite also export and rewrite string inputs that the shader manifest marks as image files (same `ShaderAuthoring::findImageSettings` lookup M355 uses), and add a round-trip test. Check whether builder-authored Cycles image textures with live sources have the same gap today.

### 2026-12-03T08:20:00Z — change-request
- refs: none
- The ONNX Runtime pin in `tools/ci/local/fetch-assets.sh` (v1.31.1 from github.com/microsoft/onnxruntime releases) is dead: the repo returns 404 from the web and the API, both from the sandbox and from Actions (run 47060707678, M681 - Photo Metadata Via Exiv2). CI only kept working because the asset cache held a copy; any fetch-assets.sh edit missed the cache and failed. M681 adds `restore-keys: assets-linux-` to the asset caches so pinned assets come from the previous cache, which hides the outage until the ONNX pin changes or the cache is evicted. Needed: a small milestone to move ONNX Runtime to a live official source (e.g. the Microsoft.ML.OnnxRuntime NuGet package, which carries the linux-x64 .so and headers; or the PyPI wheel plus headers) with a new SHA256.

### 2026-12-03T12:00:00Z — new-milestone — Storm volume stripes on one Intel laptop (blocked: needs data)
- refs: F22
- from: bosley-executor (user, F22 - Native VDB UAT)

On the user's laptop (Intel UHD 620, Mesa 25.2.8, Ubuntu 24.04) Storm draws volumes with green/magenta stripes, with both the Intel driver and llvmpipe there; an AMD workstation and the container's llvmpipe (Mesa 25.2.7) render the same scenes clean. Ruled out: texture budget (Natron never downsamples fields), our volume shader's colours, the Mesa minor version; the grade shader's non-finite guard (22b43e36c4) did not fix it. User: let it go for now; **blocked on gathering more data and deciding whether to proceed**. Data to gather when picked up: which view shows it (3D viewer vs USDRender), a fresh-HOME run, display transform None/Raw, `MESA_SHADER_CACHE_DISABLE=1`, `LIBGL_ALWAYS_SOFTWARE=1 LP_NUM_THREADS=1`, `$XDG_SESSION_TYPE` and scaling, and a Storm EXR checked for NaN/Inf. Repro scripts: build/f22-stripes/ on the dev host.

### 2026-12-03T17:45:00Z — change-request
- refs: M442, M443
- From M440 - MaterialX Translation Core's review (PR #516, finding 5, deferred): hdMtlx may deep-copy the whole MaterialX standard library into a new document for every material terminal it converts (`HdMtlxCreateMtlxDocumentFromHdMaterialNetworkInterface`). With a real backend registered, measure translation cost on a scene with thousands of materials (cold sync and single-parameter edit) and, if the copy dominates, build the per-material document against a shared library via `setDataLibrary` instead. Add this as a task to whichever of M442 - MoonRay MaterialX Backend / M443 - Cycles MaterialX Backend lands first.

### 2026-12-03T21:10:00Z — new-milestone — MoonRay render-time shading errors reach the warning
- refs: M729, F2
- from: bosley-executor (split out of M729 - MoonRay Render Hang Fails Fast)

M729 forwards MoonRay render-process error lines to the render node's warning, but only errors logged during render prep arrive in time. Shading errors counted while rendering (e.g. `UsdUVTexture(...): (3056 times) unknown oiio sample failure` for a file that exists but isn't an image) are logged by MoonRay only in `RenderContext::stopFrame()` → `reportShadingLogs()`, which mcrt_computation calls after sending the FINISHED frame (`RenderContextDriver_onIdle.cc` ~160-167); the forwarder ships the line with the next heartbeat, after Natron has stopped reading (`HydraRenderImpl.cpp` ~2780 converged, ~2969 warning built). Options: (A) mcrt_computation logs the frame's shading errors before the final frame is sent (MoonRay's own stopFrame then prints them again on stderr; avoiding that needs a moonray fork change, a third pin); (B) hdMoonray reports when the post-finish message arrived and Natron waits for it after convergence. No Natron-only fix without timing. Also decide whether such an error on a texture shader is reported under "could not read these texture files" with the file path, or in the materials form with the shader path.

### 2026-12-04T09:00:00Z — change-request — VolumeRenderCycles.VelocityBlursTheVolume is intermittent too
- refs: M648, F22, F12
- from: natron-executor-5

`Tests/Scene/VolumeRender_Test.cpp:677` failed on the F12 - Expression Speed ship gate (run 47295795278, job 144924398625): "blurredTrail < 0.95 × stillTrail", actual 1.007 vs 0.957, after "Error loading OpenVDB file: Unknown error". F12 touches only knob expressions. Same family as the TheStageRateScalesTheVelocity entry above; fix both together (likely a VDB load or engine-freshness race), and make the velocity-blur tests deterministic.

### 2026-12-04T23:55:00Z — observation — bokeh kernel quantisation drops asymmetric tails
`BokehKernel::quantised` (kTextureLevels = 32) rounds traced and textured kernel weights to multiples of peak/32 and drops tails below about peak/64, to keep run counts 3–17× lower. On asymmetric kernels (Pupil Phase, coma, cat-eye) this keeps only part of the true centroid shift, so fine optical character is lost. Found while testing M475 - Aperture Maps And Front Filter. Worth measuring against the "traced bokeh keeps its accurate character" rule: e.g. error-diffused quantisation, more levels for traced kernels, or a separate low-weight tail pass. For F13 - ZDefocus Rework / M294 - ZDefocus Engine Revisit. (natron-executor-6)

### 2026-12-05T02:20:00Z — observation — ZDefocus renders do not conserve light for asymmetric kernels
In M475 - Aperture Maps And Front Filter's diagnostics, a lone highlight on black totals 1.973 without and 1.865 with a Pupil Phase ramp (−5.5%), while the centre-cell kernel weight is exactly 1 in both. On a constant-alpha background the same phase reads +2.5%. ZDefocus's depth/coverage-normalised gather is not energy-preserving when kernels are lopsided (phase, coma, cat-eye); even the plain lone highlight loses ~1.3%. Worth deciding for M294 - ZDefocus Engine Revisit whether the gather should conserve energy (scatter-equivalent normalisation). (natron-executor-6)
