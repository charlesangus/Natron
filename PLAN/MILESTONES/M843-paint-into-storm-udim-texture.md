# M843 - Paint Into Storm UDIM Texture

Second member of the GPU dab rendering work in F11 - Texture Painting (inbox 2026-12-07T01:30:00Z; user decision 2026-12-07 in M819 - Texture Painting UAT Round 1's Decisions). The targets are p95 pen-down → first dab drawn ≤ 33 ms, move → displayed frame ≤ 16 ms, and pen-up → final frame and paint idle ≤ 50 ms, on a 4K UDIM tile with a drag paced at 60 Hz. After M842 - GPU Dab Rasteriser, dabs are laid on the GPU, but each frame still takes the CPU route. `paint()` reads the pages back. `TexturePaintBase::patchFrozenTextures` (`Engine/Nodes/Scene/TexturePaintBase.cpp` ~5349) composes the changed rectangles from the published pages. `LiveTextureStore::patchFrozen` un-premultiplies them, fills the transparent band, rewrites the stored buffer and tells its listeners. `SceneViewportRenderer::uploadLivePatches` (`Gui/SceneViewport.cpp` ~2684) then calls `uploadLiveTexturePatches` (`Engine/Nodes/Scene/StormPtexBudget.cpp` ~271). That function writes level 0 with `glTextureSubImage*`, and `rebuildMipRegions` (~153) reads the level above back with `glGetTextureSubImage` for every unaligned or overlapping region at every mip level.

This milestone writes the paint straight from the device page atlas into Storm's UDIM texture array, GPU to GPU. A device kernel composes the texels as `patchFrozen` would serve them. The Vulkan → GL hand-off ladder (`Engine/Gpu/GlInterop.h`: ZeroCopy, ZeroCopyHostSync, Readback, as `ViewerHandoff` and `HydraHandoff` use it) carries them into the viewport's GL context. A GL pass rebuilds the dirty mip regions with no readback. `patchFrozen`, `patchFrozenTextures`, `LiveTexturePatch` and the per-dab page readback go. Pages and the store's buffer are brought up to date once, at pen-up, synchronously for now; M844 - Async Paint Undo And Sync makes that asynchronous. The F11 code named here lives on `ship/f11-texture-painting`, not on main.

## Scope

**In:**
- A device kernel composing the colour texels of dirty pages as the node renders them, un-premultiplied with the transparent fill band where the store does that.
- Hand-off of those texels into every Storm viewport showing the node, through the GlInterop ladder.
- GL-side mip region rebuild with no `glGetTextureSubImage`.
- Removal of the CPU patch path and of the per-`paint()` page readback, replaced by one sync at pen-up.

**Out:**
- Asynchronous sync, undo tiles and the final latency gate: M844 - Async Paint Undo And Sync.
- Brushes other than Solid on the GPU: M845 - GPU Clone And Smear Brushes.
- Non-colour planes during a stroke. They show when the stroke lands, as today (`_strokeUnpatched`).
- Non-Storm renderers (Cycles, MoonRay, Utility, USDRender's own Storm). They see the paint when the stroke lands, as a pen-up store update; mid-stroke patching is not added for them.

**Edge cases:**
- Two viewports showing the same node: each imports the atlas output into its own GL context. A viewport opened mid-stroke picks up the store's buffer at freeze plus the dirty pages since.
- A material showing the paint node through a texture other than a UDIM set (a single texture, `untiled`): it is written as a single texture, as `patchFrozen` does today.
- `premultiplied` sources (Paint Only, M819 - Texture Painting UAT Round 1's P3.T2) keep the colour as rendered, with no fill band.
- No interop on the device pairing: the Readback rung still writes level 0 and the mips with no `glGetTextureSubImage`. It costs a CPU copy and stays correct.
- Device lost or Free GPU Memory mid-stroke: the stroke finishes on the CPU path from M842 - GPU Dab Rasteriser, and the Storm texture is rewritten from the pages at pen-up.
- A pen-up adoption check (M819 - Texture Painting UAT Round 1's P2.T1) still needs the store's buffer to equal the patched texture. The pen-up sync guarantees that before `commitStroke` adopts.

**Assumptions:**
- The Storm UDIM texture can be reached as a GL texture name and layer from the viewport's renderer, as `heldTexture` (`StormPtexBudget.cpp` ~238) does today.
- The texture is RGBA float or half. The upload converts as `writeLevel` does now.

## Phase 843.1: Device composition

- [x] M843.P1.T1 — Compose dirty texels on the device
  - files: `Engine/Gpu/Kernels/paint_compose.slang` (new), `Engine/Gpu/GpuTexelPaint.{h,cpp}`
  - approach: port the `PatchRender` of `patchFrozenTextures` (painted page, else the page of `below`) and `LiveTextureStore::patchFrozen`'s un-premultiply and `LiveTextureBuffer::kTransparentFillBand` fill to one kernel. It reads the atlas and a device copy of the `below` pages around the dirty rectangles and writes level-0 texels, packed per rectangle, into an exportable buffer (`GpuBuffer::createExportable`). Dirty rectangles come from the atlas's per-`paint()` dirty page set, grown by the fill band. Pages of `below` are uploaded once per stroke on first need.
  - verify: a new case in `Tests/Scene/GpuTexelPaint_Test.cpp` lays a stroke and compares the kernel's texels for every dirty rectangle with what `patchFrozen` writes into a stored buffer on the CPU, for premultiplied and straight sources. Values match within one half ulp.
  - size: M

## Phase 843.2: Into Storm

- [x] M843.P2.T1 — Hand the texels to the viewport's GL context
  - files: `Gui/SceneViewport.cpp` (`uploadLivePatches` ~2684, `queueLiveTexturePatches` ~6645), `Engine/Nodes/Scene/StormPtexBudget.{h,cpp}`, `Engine/Gpu/GlInterop.{h,cpp}` (`GlExternal`)
  - approach: each viewport showing the painting node subscribes to the atlas output instead of the store's patch listener. Between renders, with the GL context current, it imports the exportable buffer once per stroke (`GlExternal::importBuffer`), waits on an exported semaphore signalled by the compose submit (`importSemaphore`), and copies each rectangle into the Storm texture's layer with `glTextureSubImage3D` from `GL_PIXEL_UNPACK_BUFFER`. Use the ladder as `HydraHandoff` and `ViewerHandoff` do: ZeroCopy, then HostSync, then Readback. Record the rung in a view property.
  - verify: a GL test under Xvfb (the GL-tests-under-Xvfb recipe) paints a stroke into a Storm UDIM texture on each rung, forced through the override variable. It reads level 0 back in the test only and matches the P1.T1 texels exactly.
  - size: L

- [x] M843.P2.T2 — Rebuild dirty mip regions on the GL side
  - files: `Engine/Nodes/Scene/StormPtexBudget.cpp` (`rebuildMipRegions` ~153, `writeLevel` ~133)
  - approach: replace the CPU 2×2 box and its `glGetTextureSubImage` readback with a GL pass in the same context, a small compute or fragment program. For each level, it box-filters the aligned region of the level above into the level below, with the same aligned-rectangle and cluster logic as now, and writes in place. Count readbacks in a view property (`natronLivePatchReadbacks`), which must stay 0.
  - verify: the GL test from P2.T1 compares every mip level of a texture painted with overlapping, unaligned rectangles against `glGenerateTextureMipmap` on a copy, within 1e-6. The readback counter is 0.
  - size: M

## Phase 843.3: Remove the CPU patch path

- [x] M843.P3.T1 — Route strokes through the GPU hand-off and sync at pen-up
  - files: `Engine/Nodes/Scene/TexturePaintBase.{h,cpp}` (`patchFrozenTextures` ~5349, `commitStroke` ~5550, `freezeStroke` ~5434), `Engine/Nodes/Scene/LiveTextureStore.{h,cpp}` (`patchFrozen`, `LiveTexturePatch`, patch listeners), `Engine/Nodes/Scene/TexelSplat.cpp` (the interim per-`paint()` readback from M842 - GPU Dab Rasteriser), `Gui/SceneViewport.cpp`
  - approach: on the GPU backend, `paint()` no longer reads pages back. Each publish hands the atlas output to the subscribed viewports. At pen-up, before `commitStroke` adopts, the stroke's touched pages are read back once into `TexelPages`, and the store's frozen buffer is rewritten from the composed texels, so adoption still holds. Delete `patchFrozen`, `patchFrozenTextures`, `LiveTexturePatch`, the patch listeners and `uploadLiveTexturePatches`. The CPU fallback stroke rewrites the Storm texture from the pages through the same hand-off, using the Readback rung's upload. No compatibility shim.
  - verify: `USDTexturePaint_Test`, `LiveTexture_Test` and the adoption gtest from M819 - Texture Painting UAT Round 1 pass. A new gtest checks that after pen-up the store's buffer equals the node's render over the painted tile. The F11 paint GUI scripts pass on the remote gate, and the bench shows `natronStrokePatchFrozenMs` gone and `natronLivePatchReadbacks` 0.
  - size: L

## Phase 843.4: Measure

- [x] M843.P4.T1 — Before/after GPU-VM bench
  - files: `Tests/gui/m819_paint_perf.py`, `tools/bench/paint_perf_summary.py`, the `## Decisions` of this file
  - approach: with the cloud-gpu skill, run the bench in one sitting on an M842 - GPU Dab Rasteriser AppImage and on this branch's AppImage. Record p50/p95 for the three targets, the hand-off rung, the pen-up sync time and the RSS line in Decisions. No latency threshold applies here.
  - verify: the Decisions entry names both data directories. On this branch, move → frame p95 is below M842's, and readbacks stay 0.
  - size: M

**Verification gate:** a remote gate with full ctest green on lavapipe in debug and release, including the new GpuTexelPaint cases and the adoption tests. The GL Storm hand-off and mip tests pass under Xvfb on every rung. The F11 paint GUI scripts pass, including `m819_paint_perf` with `natronLivePatchReadbacks` 0. The GPU-VM bench (P4.T1) is recorded and the RSS steady-window line passes. Latency numbers are recorded, not gated. User checks are collected at F11 - Texture Painting's UAT.
- 2026-12-08 — P4.T1 first bench (cloud-gpu-20261208T152238Z, RTX 5070; base 5186b42419 vs branch AppImage from 28831b21e4; 40 Solid, 4K, Direct): rung zerocopy, natronLivePatchReadbacks 0, 40/40 GPU strokes, RSS window PASS (base +27.4 MB, branch −56.6 MB). p50/p95 base → branch: pen-down 90/257 → 29/267 ms; move 15.6/107 → 9.0/140 ms; pen-up 216/624 → 458/848 ms (pen-up sync p50 105 ms, synchronous until M844). Steady-state strokes 9-38: branch move p95 ≈ 27 ms with no move over 50 ms (base ≈ 42 ms); first-touch strokes 1-8 are worse on the branch (12-25 moves over 50 ms per stroke vs 8-16), which puts all-moves p95 above M842's — the verify line fails. Diagnosing the first-touch cost before the PR.
- 2026-12-08 — First-touch fix (a5ee8bae7e; consultant diagnosis): compose's fill-band ring pages were read one at a time on the paint thread without a band hold (re-decoding bands M842's parallel pass had just decoded), compose re-ran before GL took the last delivery, and the paint thread waited on the compose fence. Now the ring is read in the same row-parallel pass as the dabs (shared TexelSplatDevice::readRows), compose runs at most once per delivered frame (later pages go to `owed`), and the compose fence is left to the next use. New counter natronGpuComposeRingPagesRead. Side effect: if the pen rests while held, the last deferred pages show at the next paint() or pen-up.
- 2026-12-08 — GPU-off builds (-DNATRON_GPU=OFF, also broken on main's nightly) fixed in this branch: HydraRenderImpl's UtilityRenderBuffer include, UtilityProfile's GPU includes, a misplaced #endif hiding the pick-AOV types, GPU test helpers and GPU-only test bodies guarded, GPU-only suites' ctest properties gated on NATRON_GPU, GpuTests target given NATRON_HAVE_GPU. GPU-off ctest then ran 1246/1247 (ColorWarp expectation fixed after). Inbox entry filed for main.
- 2026-12-08 — P4.T1 done. Bench cloud-gpu-20261208T164716Z (RTX 5070; base ship/f11 5186b42419 (M842) vs branch 3c3407b9a0; 40 Solid, 4K, Direct; data dirs base/ and branch/). Branch: rung zerocopy, natronLivePatchReadbacks 0, 40/40 GPU strokes, 0 fallbacks, ring pages read 1229. p50/p95 base → branch: pen-down 92/249 → 27/87 ms; move 17.5/118 → 8.8/44 ms (below M842's — verify met); pen-up 240/636 → 440/917 ms with pen-up sync p50 ~105 ms (synchronous; M844 makes it async). First-touch strokes 1-7: moves over 50 ms per stroke 11-17 → 0-6. RSS window PASS (base +18.5 MB, branch −14.6 MB). Earlier bench cloud-gpu-20261208T152238Z (before the first-touch fix) failed the verify (move p95 140 vs 107).
- 2026-12-08 — Review round 1 (opus, before the PR opened): 7 important + 4 nits, all fixed in cda8c74d14 (notify waits on unsubscribe, delivery order by sequence, process-wide buffer/semaphore generations, retire-after-fence, compose buffers budgeted and released, GL imports forgotten on dropNode/endStroke, dropNode off the GL wait, compose clamped to the target window, no compose without subscribers, explicit half rounding). Deferred: an exported composed buffer is freed at the next compose needing ≤ 1/4 of it, not at stroke end.
- 2026-12-08 — Review round 2 (opus, changes since cda8c74d14): 3 important (a lagging viewport blocked every other viewport's live paint; the deferred tail after a pen pause never showed; a failed async compose could leave GL waiting on a dead semaphore) + 4 nits + 1 pre-existing (ring pages decoded twice), all fixed in f0aa761362. Gates on f0aa761362: GPU-on 48116049549 green (full ctest, nine paint GUI scripts), GPU-off 48124247850 green (ctest 1247/1247). Bench re-run cloud-gpu-20261208T183049Z (a slower VM; both builds slower): move p95 base 151 → branch 75 ms, pen-down p95 289 → 97 ms, rung zerocopy, readbacks 0, RSS PASS. Merged into ship/f11-texture-painting as b1162ba8a3 (PR #630, after merging the ship branch's Smear fix in). User checks are collected at F11's UAT.
