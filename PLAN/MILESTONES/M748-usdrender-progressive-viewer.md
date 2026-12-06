# M748 - USDRender Progressive Viewer

When the 2D viewer shows a USDRender node rendering with Cycles or MoonRay, the image refines
progressively instead of appearing only after the final sample. Each viewer request returns
the next pass, which stays uncached; the viewer asks for the following one until the render
settings' sample count is reached, and that last pass is the node's normal, cached final
image. Natron Utility already does this on USDRender's GPU path (`AbortableRenderInfo::markRefining`,
`ViewerInstancePrivate::requestRefinement`, `GpuRegionTask` `refinementOf`); this milestone
extends the same mechanism to Cycles and MoonRay on both the CPU `USDRender::render` path and
the GPU handoff path, and puts all three refining renderers under new USDRender knobs. It is
the 2D counterpart of M254 - Progressive Viewer Render, which covers the 3D viewport.

## Scope

**In:**
- Progressive refinement in the 2D viewer for USDRender with Cycles and MoonRay, on the CPU `render()` path and the GPU handoff path.
- Refinement runs up to the render settings' samples (`CyclesSettings::samplesKey()`, `MoonRaySettings::samplesKey()`); the last pass is the final image, cached under the node's hash as today. Every earlier pass is marked refining and never cached.
- Refinement happens only when USDRender is viewed directly: it is the viewer's A or B input, possibly through pure passthroughs (Dot, disabled nodes). Through any pixel-changing node the viewer waits for the final image, as today.
- New USDRender knobs: `progressive` ("Progressive", checkbox, default on; off = the viewer waits for the final image), `pauseRefinement` ("Pause Refinement", checkbox; holds the current pass, unpausing continues from the current sample), `playbackSamples` ("Playback Samples", choice First Pass / Final Samples, default First Pass).
- Playback with First Pass: when viewed directly, each played frame shows one quick uncached pass; once playback stops, the current frame refines. Final Samples keeps today's per-frame wait and caching.
- The three knobs also govern Natron Utility's existing refinement. They are greyed out for Storm (resolved renderer, so Scene Default resolving to Storm counts), with a tooltip saying Storm renders in one pass.
- A viewer overlay counter, "N / M samples", that turns to "paused" while paused and disappears once refinement completes. No node-tile progress.
- Restart only when USDRender's render hash changes (scene, settings, knobs other than the three above, frame, render scale). Viewer pan, zoom, exposure and region changes keep accumulating.
- Engine loss between passes (evicted engine, MoonRay session remade, Cycles device reset): the first loss on a frame restarts from pass 1 silently; a second loss on the same frame falls back to a blocking final render and shows a warning on the node saying why.

**Out:**
- The 3D viewport's progressive loop and its Viewer-node Max Samples / Stop-Resume knobs — M254 - Progressive Viewer Render; unchanged.
- A preview-samples cap below the render settings' count — rejected (see Decisions).
- Refinement through downstream comp nodes, and First Pass playback through them — rejected (see Decisions).
- Node-tile progress display — rejected (see Decisions).
- Storm progressive accumulation — none.
- hdMoonray's image counter in render stats, and the flaky MoonRay stall-remake test — pending inbox candidates, no milestone.
- Writers and render-to-disk: always final samples, unchanged.

**Edge cases:**
- USDRender → Dot → Viewer, disabled nodes in between, or the B input / wipe: count as direct.
- Two viewers on the same USDRender: each request is served from the one refining engine for that hash; neither restarts the other.
- Scrubbing to a new frame: that frame's hash differs, so its refinement starts at pass 1; the previous frame's partial is dropped.
- Pause while a pass is in flight: that pass is shown, then no follow-up request is issued; unpausing issues one.
- Toggling Progressive off mid-refinement: the next request renders to final samples, blocking, and caches it.
- An edit mid-pass: the pass aborts promptly (renders cancel fast) and its result is never displayed.
- Render scale (proxy) change: a hash change, so refinement restarts.
- Scene Default resolving to a different renderer after a settings change: knob greying follows the resolved renderer.
- Render settings with samples ≤ 1: one pass, which is final; no overlay.

**Assumptions:**
- Cycles and MoonRay keep accumulating samples on one `UsdImagingGLEngine` across separate `HydraRender::render` calls when the scene is unchanged (M254's loop relies on the same thing within one call). Verify with P1.T1's test.
- The CPU `renderRoI` path can be told not to cache a refining output without touching unrelated nodes; P1.T2 confirms where it stores output.

## Phase 748.1: Engine refinement for Cycles and MoonRay

- [x] M748.P1.T1 — Pass-at-a-time refinement in HydraRender for Cycles and MoonRay
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp`, `Engine/Nodes/Scene/HydraRenderImpl.h`, `Tests/Scene/USDRenderCycles_Test.cpp` (or a new `Tests/Scene/USDRenderRefine_Test.cpp` registered in `Tests/CMakeLists.txt`)
  - approach: generalise the Natron Utility `request.refine` / `request.sequence` / `Result.partial` path (`HydraRenderImpl.h` ~270-342, `waitsForConverged` ~2625-2770, partial reuse ~2447/4321) to Cycles and MoonRay. With `refine` set, keep the engine for the request's key (node, render hash, frame, render scale) alive between calls, return as soon as the delegate's sample count (from `GetRenderStats`, with `RestartWatch` ~439-567 handling restarts) has advanced past the last published count, and fill `Result.partial`, the current and target sample counts, and an engine-lost flag when the kept engine had to be rebuilt. A call whose sample count reaches the settings' samples returns `partial = false`. Every wait checks `cancel->requested()`. Never import old behaviour; Storm is unchanged.
  - verify: headless test on Cycles at low resolution: successive refine calls return strictly increasing sample counts, all partial until the last, which equals the settings' samples and is not partial; a changed settings hash restarts at the first pass; a cancel during a pass returns within 1 s; the same on MoonRay where the test fixture supports it (it is skipped by early return when MoonRay is unavailable, as the existing MoonRay tests do). The bundled gtest is old: no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - size: L

- [x] M748.P1.T2 — Keep refining CPU outputs out of the image cache
  - files: `Engine/EffectInstanceRenderRoI.cpp`, `Engine/AbortableRenderInfo.h`, `Tests/` (an engine-level test beside `Tests/ViewerStaleState_Test.cpp`)
  - approach: the GPU path already skips the device and host tiers when `isRefining()` (`GpuRegionTask.cpp:468`) and the viewer skips its texture cache (`ViewerInstance.cpp:5018`, `:5340`). Mirror that for the CPU `renderRoI` path: find where a node's rendered planes are stored in the image cache, and skip storing (and skip looking up a stored entry as a hit for a later refining pass) whenever the render's `AbortableRenderInfo` `isRefining()`. Expose `acceptsRefinement()` and `getRenderSequence()` to `EffectInstance::render` callers through the frame args so a CPU node can read them.
  - verify: a test effect that calls `markRefining()` on its first render and not on its second: the first output is not in the cache afterwards, the second is; an unrelated non-refining node in the same tree still caches.
  - size: M

- [x] M748.P1.T3 — USDRender returns refining passes on the CPU and GPU-handoff paths
  - files: `Engine/Nodes/Scene/USDRender.cpp`, `Engine/Nodes/Scene/USDRender.h`, `Tests/Scene/USDRender_Test.cpp`
  - approach: in `USDRender::render` (~2659) and the non-Utility branch of `renderGpu` (~3143), when the request accepts refinement, the node is the viewer's direct source (P2.T2; until then treat every refinement-accepting request as direct), `progressive` is on and the resolved renderer is Cycles or MoonRay, set `request.refine` and `request.sequence` like the Utility branch does (~3130), and call `markRefining()` on the render's `AbortableRenderInfo` when `Result.partial` is set. Store the latest sample counts on the node for the viewer overlay (P2.T5). On the first engine-lost result for a frame, restart silently; on a second for the same frame, render to final without refinement and set a node warning ("The <renderer> engine was lost twice while refining; rendered the final samples without refinement.") that clears on the next hash change.
  - verify: a USDRender test with a refinement-accepting request returns a partial marked refining and a later final not marked; with `progressive` off, one call returns the final; a simulated double engine loss produces the final image plus the warning.
  - size: L

## Phase 748.2: Knobs, viewer rules and overlay

- [x] M748.P2.T1 — Progressive, Pause Refinement and Playback Samples knobs
  - files: `Engine/Nodes/Scene/USDRender.cpp`, `Engine/Nodes/Scene/USDRender.h`, `Engine/Nodes/Scene/docs/USDRender.md` (or the node's existing doc page)
  - approach: add `progressive` ("Progressive", bool, default on), `pauseRefinement` ("Pause Refinement", bool, default off) and `playbackSamples` ("Playback Samples", choice First Pass / Final Samples, default First Pass) beside the Renderer knob (`USDRender.cpp` ~245-309). None of the three enters the render hash (`getRenderHash` / `specKey` ~1626-1644, `appendNodeContentHash` ~1736). Grey them out when the resolved renderer is Storm (resolve Scene Default the way the Renderer knob already does), with a tooltip saying Storm renders in one pass. Document each knob in the node's doc page; no other product names in docs or tooltips.
  - verify: a test toggling each knob leaves the render hash unchanged; switching the renderer to Storm disables all three and back to Cycles enables them.
  - size: M

- [x] M748.P2.T2 — Direct-view rule for refinement
  - files: `Engine/ViewerInstancePrivate.h`, `Engine/ViewerInstance.cpp`, `Engine/AbortableRenderInfo.h`, `Engine/Nodes/Scene/USDRender.cpp`, `Tests/ViewerScheduler_Test.cpp`
  - approach: when `createNewRenderRequest` (~395-412) marks a request as accepting refinement, also record the viewer's direct source for that input: walk the A (or B) input upstream through pure passthroughs (Dot, disabled nodes) and stop at the first node that changes pixels. Carry it on the `AbortableRenderInfo`. USDRender refines (P1.T3 and the existing Utility branch in `renderGpu` ~3130) only when it is that node; otherwise it renders to final samples. This intentionally stops Natron Utility refining through comp nodes.
  - verify: tests for Viewer←USDRender (refines), Viewer←Dot←USDRender (refines), Viewer←disabled Grade←USDRender (refines), Viewer←Merge←USDRender (final only), and USDRender on the B input (refines).
  - size: M

- [x] M748.P2.T3 — Pause, resume and restart only on hash change
  - files: `Engine/ViewerInstance.cpp` (`requestRefinement` ~6757-6775), `Engine/ViewerInstancePrivate.h` (`RefinementFollowUp` ~585), `Engine/Nodes/Scene/USDRender.cpp`, `Tests/Scene/USDRender_Test.cpp`
  - approach: `requestRefinement` issues no follow-up while the viewed USDRender's `pauseRefinement` is on; turning it off issues one, which continues from the kept engine's sample count. A pass in flight when pausing is still shown. Changing `pauseRefinement` or `playbackSamples` must not invalidate the viewer's cached frame or restart refinement. Viewer pan, zoom, exposure and region changes must reuse the kept engine (P1.T1's key excludes the RoI), so they keep accumulating; only a render-hash, frame or render-scale change restarts.
  - verify: tests: pause after pass 2 → no pass 3 within 2 s; unpause → pass 3 arrives with a higher sample count; a viewer zoom between passes does not reset the count; a knob edit that changes the hash restarts at pass 1 and no stale pass is shown.
  - size: M

- [x] M748.P2.T4 — First Pass playback
  - files: `Engine/ViewerInstancePrivate.h`, `Engine/ViewerInstance.cpp`, `Engine/Nodes/Scene/USDRender.cpp`, `Tests/Scene/USDRender_Test.cpp`
  - approach: sequential (playback) requests never accept refinement today. For a directly viewed USDRender (P2.T2's rule, which needs a sequential variant) with `playbackSamples` = First Pass, render one pass, mark it refining so it stays uncached, and issue no follow-up. When playback stops, make sure the viewer re-requests the current frame as a non-sequential request so it refines. Final Samples keeps today's behaviour. Through a comp, playback waits for final samples.
  - verify: a test playing 3 frames with First Pass gets one partial pass per frame and nothing cached for them; after stop, the current frame refines to final; with Final Samples, each frame is final and cached.
  - size: M

- [x] M748.P2.T5 — Sample counter overlay in the 2D viewer
  - files: `Engine/UpdateViewerParams.h`, `Engine/ViewerInstance.cpp`, `Gui/ViewerGL.cpp` (or the existing overlay text path used for viewer info)
  - approach: carry the viewed USDRender's current and target sample counts and paused state on `UpdateViewerParams` next to `refining` (~201-202). Draw "N / M samples" in the viewer corner while refining, "N / M samples (paused)" while paused, and nothing once the final pass is shown, through `refining` = false or a final count. Reuse the 3D viewport counter's text style.
  - verify: covered by P3.T1's GUI script; a unit test checks the params carry the counts from a partial USDRender pass.
  - size: M

## Phase 748.3: GUI check

- [x] M748.P3.T1 — GUI script for progressive USDRender in the 2D viewer
  - files: `Tests/gui/m748_usdrender_progressive.py`, fixtures under `Tests/fixtures/` (a tiny USD scene; reuse an existing one where possible)
  - approach: under the Xvfb harness (`Tests/gui/guitest.py`, `run-gui-test.sh`), with Cycles at low resolution and a sample count of about 64: the viewer on USDRender shows the overlay counter rising and the image changing between passes; it stops at the target and the overlay disappears; Pause Refinement holds the count and unpausing continues; a knob edit restarts; Viewer←Merge←USDRender shows no partial; First Pass playback over 3 frames then refines the stopped frame; Storm greys the knobs. Save screenshots of an early pass, the converged frame, the paused overlay and the knob panel, one file each.
  - verify: the script passes in the remote gate's `--gui` run, and the screenshots are saved.
  - size: M

## Phase 748.4: UAT round 1

- [x] M748.P4.T1 — Playback keeps the render settings' resolution
  - files: the playback request path (`Engine/ViewerInstance.cpp`, `Engine/Nodes/Scene/USDRender.cpp`)
  - approach: find why a playback frame uses the project format instead of the render settings' resolution, and fix it so playback and stills match.
  - verify: a test renders a playback frame and a still with a non-project resolution and checks both formats match the settings.
  - size: M
- [x] M748.P4.T2 — Progressive always refines, through downstream nodes too
  - files: `Engine/AbortableRenderInfo.{h,cpp}`, `Engine/ViewerInstance.cpp`, `Engine/Nodes/Scene/USDRender.cpp`, `Tests/ViewerScheduler_Test.cpp`, the GUI script
  - approach: remove the direct-source rule (`isDirectSource`, `getDirectRefinementSource`, `showsRefinementOf`). When Progressive is on, a viewer request refines whatever sits downstream, and each pass re-renders the viewed chain. The counter shows when any USDRender upstream of the viewer is refining. Partial passes stay out of the cache downstream as well.
  - verify: Viewer<-Merge<-USDRender refines and shows the counter; downstream outputs of partial passes are not cached; the GUI script is updated to expect it.
  - size: M
- [ ] ~~M748.P4.T3 — Node selection highlights draw at the node~~ (cancelled 2026-12-06: a main regression from M722, filed to the inbox; not M748)
  - files: to be found (`Gui/NodeGraph*`/`Gui/NodeGui*` selection drawing, or the M748 `ViewerGL` overlay changes)
  - approach: diagnose first. If a main build without M748 shows the same thing, it isn't this milestone's bug: file it and report. Otherwise fix the M748 cause.
  - verify: a GUI script selects nodes and checks the highlight sits on the node (screenshot).
  - size: M
- [x] M748.P4.T4 — Paused time doesn't count against Cycles' time limit
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (pause/resume), the Cycles session time-limit handling
  - approach: while paused, the time limit must not advance. On resume, give the session only the remaining refining time (or pause its clock), so 6 s refining plus 10 s paused counts as 6 s.
  - verify: a test with a time limit refines, pauses longer than the limit, resumes, and still gets more passes up to the remaining time.
  - size: M

**Verification gate:** PR CI green; the UAT round 1 fixes (Phase 748.4) in; a remote gate with `--gui` running `m748_usdrender_progressive.py` passes; the four screenshots (early pass, converged, paused overlay, knob panel) are sent to the user one file each and approved; a UAT AppImage with its steps `.md` is accepted by the user.

## Decisions
- 2026-12-06 (user): UAT round 2 approved on 77d31f8000 (gate run 47680154334).
- 2026-12-06 (user, UAT round 1): (1) bug: playback renders at the project format instead of the render settings' resolution; (2) design change, reversing P2.T2: the Progressive flag always forces progressive rendering, including through downstream nodes the viewer shows (they recompute each pass), so the direct-view rule goes; (3) node selection highlights draw around the viewer, not the node (to diagnose: this build or older); (4) bug: paused time counts against Cycles' time limit, when only refining time should.

- 2026-12-04 — Renderers (user): Cycles and MoonRay. Storm stays one-shot; Natron Utility already refines.
- 2026-12-04 — Stop point (user): refine up to the render settings' samples; the last pass is the cached final image. A Viewer Max Samples cap or a preview-samples knob was rejected because the viewer would differ from a write and the final image couldn't be cached.
- 2026-12-04 — Controls on USDRender (user): Progressive toggle (default on) and Pause Refinement on the node, not the Viewer node's Stop/Resume knob.
- 2026-12-04 — Direct view only (user): refine only when USDRender is the viewer's direct source, through Dots, disabled nodes and A/B. Through a comp the viewer waits for the final image, so comp frames stay cached and correct.
- 2026-12-04 — Indicator (user): viewer overlay counter only; no node-tile progress (Natron has none today).
- 2026-12-04 — Playback (user): a Playback Samples choice on USDRender, default First Pass; direct view only, same as refinement.
- 2026-12-04 — Restart (user): only on a change to USDRender's render hash; viewer pan, zoom and exposure keep accumulating.
- 2026-12-04 — Engine loss (user): the first loss restarts silently; a second on the same frame falls back to a blocking final render with a node warning.
- 2026-12-04 — Other renderers (user): the knobs also govern Natron Utility (which therefore also stops refining through comps) and are greyed out for Storm.
