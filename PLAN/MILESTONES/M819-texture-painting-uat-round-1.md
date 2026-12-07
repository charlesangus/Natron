# M819 - Texture Painting UAT Round 1

Fixes the F11 - Texture Painting UAT round 1 feedback (user, 2026-12-05). The painting works but isn't usable: after every stroke the viewer sits on "Updating scene..." for seconds to tens of seconds, and memory grows until the kernel kills Natron, even with one UDIM and fewer than 20 strokes. Also: Ctrl for the clone source clashes with camera orbit; Paint Only draws strokes unpremultiplied; "BG<x> Mode" becomes "BG<x> Projection" with Camera and Viewport. Member of F11; branches from and merges into `ship/f11-texture-painting` (the branch PR #502 ships, see Decisions).

Root cause (consultant, opus, 2026-12-06): `commitStroke` (TexturePaintBase.cpp ~5303) bumps `_strokeCommits`, which is in the content hash, so every pen-up mints a new live-texture `?v=` URI. That forces `LiveTextureStore::prepare` (a full 4K `render()`: upstream re-eval, EXR write and read-back), a stage edit, a Hydra material resync and a Storm reload of the UDIM set. The stroke's in-memory patches (`freezeStroke`/`patchFrozenTextures`/`patchFrozen`, already GPU sub-uploaded) are thrown away at `thaw`. Each stroke also leaves a 256 MB float32 4K buffer (store budget 2 GB, pinned/last-prepared versions kept even over budget, exported to /dev/shm) and a Storm texture per URI that is only collected when a prim is finalized. The store, TexelPages (RAM/4) and journal (RAM/8) budgets are separate and can together exceed physical RAM. Blender, for comparison, marks dirty regions per dab, updates GPU textures in place per UDIM tile, never changes texture identity during a stroke, stores undo as 64x64 tiles on first touch, and re-evaluates the scene once at stroke end.

## Scope

**In:**
- Pen-up and stroke latency to the 3D viewer; memory growth while painting; a GUI bench measuring both.
- The Ctrl clone-source clash with camera navigation; premultiplied Paint Only display; renaming BG<x> Mode to BG<x> Projection.

**Out:**
- New brushes, GPU dab rendering, MaterialBake changes, the 2D viewer clone-offset modifier (`isCloneOffsetDragModifier` doesn't clash), USD file writing.

**Edge cases:**
- Several UDIMs painted in one stroke; undo/redo after a commit; Buffer model sessions; a paint node feeding two materials; a renderer still reading an old version; a tablet Ctrl press; all four navigation presets; cancelling during a sync.

**Assumptions:**
- Timings come from a cloud GPU VM with a real Xorg (cloud-gpu skill); the Xvfb + llvmpipe runner is for correctness and counters only.
- No backward compatibility: old knob names and choice IDs are not imported.

## Decisions

- 2026-12-06 — Base is `ship/f11-texture-painting`, not the Features table's `feature/f11-texture-painting`: PR #502's head is the ship branch, which carries 36 more F11 commits (Direct paint model, M767) and is what the UAT AppImage was built from. M819's PR targets the ship branch. Main is merged into it at the start (the earlier merge onto the stale feature branch, 9abd6cfd34, was dropped).
- 2026-12-06 — A stroke commit keeps the live-texture address stable: the patched buffers become the committed version, and paint-only changes no longer drive the URI version. Undo, redo and non-paint changes still bump it.
- 2026-12-06 — One live version per paint node, plane and UDIM; a superseded version is freed when no renderer holds it.
- 2026-12-06 — Live tiles stay in memory as half float; EXR is written only for persistence and bake.
- 2026-12-06 — One memory accountant covers LiveTextureStore, TexelPages and journals; no cap on user data, cold pages spill when over budget.
- 2026-12-06 — Clone source becomes a Viewer3D mouse binding, default Shift+Ctrl+LMB (user), checked against every navigation preset.
- 2026-12-06 — Performance is judged on a cloud GPU VM, not the Xvfb/llvmpipe runner (user: GUI performance under Xvfb is meaningless; painting must be interactive). The bench runs via the cloud-gpu skill (one VM at a time, queued through build/vast-logs/vm-queue.sh); remote runner GUI runs only check that the bench script works and that the counters behave (sync count, versions), not timings.
- 2026-12-06 — Knob `<bg>Projection`, label "<Bg> Projection", choices viewport/Viewport and camera/Camera.

- 2026-12-06 — Main merged into the ship base as a2c3799db8 (12 conflicts plus 3 compile breaks outside the hunks: duplicate `KnobTable::getColumnChoices`, duplicate `SceneViewport::leaveEvent`, duplicate `GeoTransformOrderEnum`). P1 counters (1f1c76e33c) are read by the bench (4bdf7dd24e). `natronLastDabDisplayMs` was skipped: no paint can be tied to a given patch upload, so dab→display latency needs another measure (frame-time histogram during a stroke) before the GPU-VM bench.

- 2026-12-06 — Baseline on the remote runner (run 47616644714, ship base plus main, 08a1715e78; llvmpipe, Direct model, 4K, UDIM 1001): RSS grows about 1 GB per stroke (1.25 GB → 14.6 GB by stroke 13), and pen-up → settled grows about 0.75 s per stroke (2.5 s → 13.7 s), so per-stroke cost is O(strokes so far). The OOM killer ended the run at stroke 14. Yet natronLiveTextureBytes, Versions and PrepareCount stayed 0, natronSceneSyncCount stayed 1, and no "Updating scene" cue showed. Either this path doesn't go through LiveTextureStore and syncScene, or the counters were read from a different viewport. Re-diagnosis before P2: the ranking above may not hold. The main merge itself is green: ctest, m680, m604, geometry_toolbar_menu and m314 pass.

- 2026-12-06 — Re-diagnosis (consultant, opus): the baseline bench wired the Viewer to the USDRead, not the paint node, so the live-texture path never ran, and its counters only refreshed on syncs that never came. The per-stroke RSS step grows ~0.15 GB per earlier stroke, which fits repainting every earlier stroke (one 4K tile of TexelPages ≈ 160 MB) better than one float buffer per stroke, but the code alone doesn't settle it. P1.T3 (UAT wiring, fresh counters) and P1.T4 (per-stroke attribution) come first. Phase 2 order after the rerun is expected to be P2.T6 (no O(n) replay), P2.T4 (one accountant, widened to Direct coverage and pages), P2.T1, P2.T2, P2.T3, P2.T7, P2.T5; any P2 task the rerun shows negligible gets cancelled then.

- 2026-12-06 — Rerun with the UAT wiring (run 47664129713, 5eb518b769). Every stroke landed, with no Direct replays (natronDirectReplayCount and natronDirectPrivateReplayCount stay 0) and paint pages bounded at 140 MB, so P2.T6 and P2.T7 are cancelled. Each stroke costs two `prepare()` calls and two scene syncs, a full 4K tile read (+256 MB of tile reads) and a new live-texture version (up to 7 × 256 MB kept, about the 2 GB store budget), with about 1.4 s of "Updating scene" — the original diagnosis, so P2.T1 is first. RSS growth is allocator retention, not live data: malloc in-use stays 3–4 GB while malloc free bytes climb about 1 GB per stroke (14.5 GB at stroke 11, then the OOM kill), the glibc dynamic mmap threshold sending freed 256 MB buffers into arenas. New P2.T8 fixes that. Settle grows 4 s → 11 s (then 18–47 s under memory pressure). Order: P2.T1, P2.T8, P2.T2, P2.T3, P2.T4, P2.T5. Data: build/m819/rerun-paint-wiring.jsonl.

- 2026-12-06 — P2.T1 (574b027d3f): on a fully patched Direct pen-up with no non-paint change since freeze, the node keeps its freeze-time live address. The guard covers render knobs except bakeGeneration (no expressions), input and extra-source hashes, the project frame range and digest, and the roto curve-context hash. The store keeps the patched buffers under that URI, and `SceneViewport::setScene` skips the worker sync for an identical payload. The node's own render hash still moves, so bakes and downstream see the paint. Undo, redo and non-paint edits break the guard and resync. Risk: the skipped identical-payload sync could stall GUI scripts that wait for a fresh sceneSynced, so the verify run includes the F11 paint GUI scripts.

- 2026-12-06 — Run 3 (47670072681, 574b027d3f with P2.T1 and P2.T8): the paint GUI scripts m314, m315, m427, m430, m53 (both) and m767 pass. Per stroke there is now 1 prepare and 1 sync (was 2), but still a new live version, so adoption is refused every stroke; settle 6.5 s → 34 s. mallinfo2 in-use stays flat at ~4.3 GB while arena bytes grow ~1 GB per stroke (15 GB at stroke 12), and the OOM kill came again, so the mallopt settings don't stop it. Next: find the refusal reason with refusal counters, and the arena churn sizes with a malloc_info dump; fix at the source, likely with a dedicated mmap path for large pixel buffers. Data: build/m819/run3-p2t1-p2t8.jsonl.

- 2026-12-06 — a10e78ea65: adoption was refused because `RotoDrawableItem::isFrameInvariant` ignored the static-mode "ignore lifetimes" setting. It reported every one-frame stroke as frame-varying, so the paint node counted as varying. Fixed. commitStroke now counts the refusal reason per condition (natronLiveAdopt* properties). Memory: MallocDefaults now also runs at program load, before any thread, and checks mallopt's results. Buffers of 1 MB and up in the live store and the OIIO read/write blocks go through a direct-mmap `LargeBuffer` allocator. The bench dumps malloc_info XML after strokes 0, 5 and the last. Which buffers churn is still unproven until that run.

- 2026-12-06 — Run 4 (47678897274, c503d51523). Adoption works: 15 of 15 strokes adopted with no refusals; prepare count, scene syncs, versions and tile reads stay flat; the cue is ~0.5 s. The adoption gtest passes; ctest's only failures are the known VolumeRenderCycles flakes. Still open: settle grows 3.4 s → 30 s, and large-buffer maps per stroke grow with the stroke count (467 → ~2,845, flat from stroke 8), so some per-stroke work is O(earlier strokes) up to a cap. malloc in-use stays flat at 2.2 GB, but arena free grows ~1 GB per stroke: malloc_info shows 2 arenas holding 0.5–100 MB free holes below the heap top, which glibc doesn't return. Next: find the O(n) work, plus a per-pen-up malloc_trim(0), which madvises interior free pages. Data: build/m819/run4/.

- 2026-12-06 — O(n) cause (8b623deebb). Multi-Stroke is on by default, so each pen-down adds a sub-stroke to one roto item. reconcileDirectPaint settled the last stroke after every paint, so the next pen-down's hash change unwound the item's journal and re-laid every earlier sub-stroke. That re-lay re-read every page from file (4 MB OIIO block per 64×64 page), matching run 4's maps per stroke = resident pages + new pages. Fix: the last laid stroke stays live after pen-up, so the next sub-stroke continues on the carry path. Also `trimFreedMemory` (malloc_trim(0) past 64 MB free, once per landed stroke after paint idles, on a pool thread). Tradeoff: the live state of the last stroke now stays resident between strokes.

- 2026-12-06 — Run 5 (8b623deebb, Xvfb/llvmpipe): all 40 strokes land and are adopted (one live version, prepare count 1, ~83 dabs per stroke, constant). RSS stays at ~3.3 GB (+153 MB over strokes 5–40, was OOM at stroke 12–15), settle is ~1.0–1.2 s flat (p50 1.13 s, p95 2.5 s, first stroke 3.8 s), and there is no "Updating scene" cue after stroke 0. The seven paint GUI scripts and ctest pass. P2.T2 and P2.T3 are cancelled as negligible. Remaining: P1.T5 (dab-to-display measure for the 16 ms target), P2.T4, P2.T5, P3, then the GPU-VM bench for the timing gate. Data: build/m819/run5/.

- 2026-12-06 — P3.T2: LiveTextureStore un-premultiplies on purpose, because Storm re-multiplies through opacity. But SceneDisplayBinding authors no opacity, so the 3D view showed straight colour. Paint Only sources (`isPremultipliedPaintSource`) are now flagged premultiplied in SceneDisplayBinding, and in USDPreviewSurface and USDEmissiveMaterial when that input doesn't feed opacity. Over Base and other alpha sources are unchanged (same latent issue, out of scope).

- 2026-12-06 — P2.T4 and P2.T5 (973177683c). One `PaintMemory` budget now covers TexelPages, live versions and Direct journals. The planned formula (RAM/2 minus the Natron cache) is 0 at the default 50% cache, so the budget is max(RAM/16, 64 pages, (RAM − cache RAM limit)/2), which is RAM/4 at defaults and re-read on every check. Eviction is coldest first on one clock: pages spill to file, versions drop, and journals lose their oldest entries (undo then replays). Pinned, last-prepared and newest versions and the newest page are never dropped. Buffer model: the open, unfrozen session is left out of the tile key and laid sessions until close, then baked once. While a Buffer session is open, output renders (Write, 2D viewer) don't show it; only the 3D overlay does.

- 2026-12-06 — Gate run 47692976105 (973177683c): full ctest green except `PaintOnlyLiveTextureIsServedPremultipliedWhereTheConsumerReadsNoOpacity`, a test bug: its helper looked up the UDIM set URI, which the store never holds (buffers live under per-tile URIs). 7ea0d01e2a counts per tile; run 47700574530 passes USDTexturePaintTest. GUI groups were green on 973177683c. Next: GPU-VM bench for the timing gate.

- 2026-12-06 — Gate run 47701842406 (7ea0d01e2a): ctest 1309/1309 and the 8 paint GUI scripts pass. GPU-VM bench (RTX 4060 Ti, real Xorg; data .local/vast/runs/cloud-gpu-20261206T215750Z): 40/40 strokes adopted, scene syncs flat at 1, live versions 1, no cue after stroke 0, RSS +54 MB over strokes 5-40, shm 0 — memory and sync gates pass. Latency fails: pen-up → settled p50 1.4 s, p95 3.2 s (strokes 0-7 2.7-4.5 s, then ~1.3 s flat) against 50 ms; dab → frame unmeasured (natronStrokeFrames 0 every stroke, 12 moves). Diagnosis sent to an opus consultant.

- 2026-12-06 — Latency diagnosis (consultant, opus): settle_ms is the whole stroke's paint cost, not tail latency — the bench sends press, 12 moves and release with no event-loop turn, so the baker paints all ~90 dabs after pen-up (~13 ms per dab, CPU-bound: llvmpipe and RTX give the same ~1.2 s), and no frame can be drawn mid-stroke (hence 0 patch frames; the counter itself is wired correctly). Strokes 0-7 add ~1.5 s from fresh pages: each page opens the file and decodes a 4 MB full-width band to use 64×64 texels. Two 50 ms polls (paintIdle, bench) add ~50 ms. New tasks P1.T6, P2.T9, P2.T11, P2.T10 in that order. 50 ms pen-up→paintIdle is not reachable until per-dab cost drops (P2.T10); proposed gate change put to the user.

- 2026-12-06 — Gate latency targets (user): first dab drawn ≤ 33 ms after pen-down for an interactive feel; the viewer settled after a stroke ≤ 50 ms (100 ms is pushing it, > 1 s is far too long). The consultant's proposal to relax settle to 250 ms is rejected. The bench measures natronPenDownToFirstFrameMs, natronPenUpToFinalFrameMs and paint idle with a drag paced at 60 Hz.

- 2026-12-06 — P1.T6 (fb3a54b349), P2.T9 (2bc5ebd002), P2.T11 (9e802958b2, fixed in 9e6d59a868). The paced drag exposed a real O(strokes) bug: once a later sub-stroke had two keys, its settled part was one point drawn as a dot; the next key restarted the dab spacing, so LiveStroke::paint re-laid the whole roto item (83 × (k+1) dabs per stroke, OOM at stroke 23). Fix in RotoStrokeItem::evaluateStroke: a later sub-stroke is left out of a settledOnly paint while only one point is settled (its first dab shows one pen event later). Live restarts are now counted when they happen. Run 47712879118 (9e6d59a868): 83 dabs per stroke, no restarts, RSS flat; the 8 paint GUI scripts pass; ctest green but for two MoonRay timeouts that passed on rerun. Xvfb/llvmpipe phases: pen-down → first frame ~150-240 ms, pen-up → final frame ~300-430 ms, paintDirect after pen-up ~200-450 ms, patchFrozen ~55 ms. P2.T10 next.

- 2026-12-07 — GPU-VM bench after P2.T10 (7e946c8552; RTX 5060 Ti, 11-core EPYC 7K62; data .local/vast/runs/cloud-gpu-20261207T004419Z): settle p50 531 / p95 1276 ms (was 1395 / 3157); pen-down → first frame 146 / 272 ms; move → frame 169 / 254 ms; frame interval ~160 ms (about 5 frames per stroke); pen-up → final frame 364 / 1137 ms. In-stroke paintDirect ~416 ms of a 0.5 s stroke (~5 ms per dab), patchFrozen 108 / 471 ms. Syncs flat, 1 version, cue only on stroke 0. RSS growth over strokes 5-40 rose to +177 MB (was +54 MB before T10), above the 64 MB gate. Remote gate run 47720092757 green (ctest 1309/1309, 8 paint GUI scripts). Feasibility of the latency targets on the CPU paint path sent to an opus consultant.

- 2026-12-07 — Feasibility (consultant, opus): the exact CPU texel path tops out around 40-60 / 30-50 / 80-150 ms (first dab / move → frame / pen-up) on an 11-core EPYC and ~3× that on an N100, because every displayed frame waits on CPU paint, patch and upload. The RSS regression from P2.T10 is its visibility cache, never cleared while the live stroke carries across sub-strokes (+~48 KB per page touched).
- 2026-12-07 — Paint latency route (user): GPU dab rendering, planned as its own Feature (texel-space GPU rasteriser with depth-map visibility; paint straight into Storm's UDIM texture; async undo tiles and page/EXR sync; all brushes). No provisional overlay. M819 ships with interim latency numbers and no further CPU latency tasks; the 33 / 16 / 50 ms targets move to that Feature.
- 2026-12-07 — RSS gate (user): growth over strokes 5-40 excludes memory attributable to newly painted pages (RSS + /dev/shm growth minus the growth of natronPaintPagesBytes ≤ 64 MB), so it catches leaks without penalising painting new areas.

- 2026-12-07 — P2.T12 (2ae5116c39): gate run 47741017075 green (ctest 1309/1309, 8 paint GUI scripts). Final GPU-VM bench (cloud-gpu-20261207T035506Z; RTX 3060, older 9-core Xeon E5-2680 v2): 40/40 strokes, syncs flat at 1, 1 live version, cue only on stroke 0, shm 0. Memory: strokes 8-39 (repainting painted areas) RSS +27 MB with malloc in-use -4 MB (no leak); strokes 5-8 (new areas) +154 MB, of which page bytes +36 MB and the rest the live stroke's per-page working buffers. Interim latency on this CPU (p50/p95): pen-down → first frame 193/332 ms, move → frame 240/315 ms, pen-up → final frame 813/1321 ms, settle 1055/1539 ms.
- 2026-12-07 — Memory gate reading (user): the live stroke's per-page working buffers count as memory attributable to newly painted pages; the leak check is the steady window (strokes 8-39). Gate passes.

- 2026-12-07 — Shipped: PR #607 squash-merged into ship/f11-texture-painting as 17c4628b74. Review round 1 (Claude opus; Codex out of quota): 9 findings, 6 fixed (56d64b04da; a texture painted in place is kept out of PaintMemory eviction), 3 declined with reasons. The review-fix gate first died on the ONNX Runtime 1.31.1 GitHub URL (404; main fetches it from NuGet), so main was merged into the ship branch (adeff39a0c, 8 conflicts) and into this branch; the GeoAttribPaint bridge test then needed main's GeoToUSD path prefix (7466c3781e). Gate: ctest 1364 and 9 GUI scripts green across 9d21a39f50 + 7466c3781e. No PR checks run on PRs into the ship branch, so the gate stood in.

## Phase 819.1: Measure

- [x] M819.P1.T1 — Expose paint performance counters on the viewport and the store
  - files: `Gui/SceneViewport.cpp`, `Engine/Nodes/Scene/LiveTextureStore.{h,cpp}`, a gtest under `Tests/Scene/`
  - approach: add Qt properties natronSceneSyncCount, natronLastSyncMs, natronLiveTextureBytes, natronLiveTextureVersions (per node) and natronPaintPagesBytes; count `prepare()` and `syncScene` calls and time each.
  - verify: a gtest reads the store counters after two prepares; the P1.T2 script reads the viewport properties.
  - size: M

- [x] M819.P1.T2 — Add the paint bench `Tests/gui/m819_paint_perf.py`
  - files: `Tests/gui/m819_paint_perf.py` (helpers from `Tests/gui/` and `tools/bench/gui/`)
  - approach: one plane with UDIM 1001 at 4096², USDTexturePaint with the Direct model, 3D viewer at 1920x1080. Drive N=40 strokes with the GUI drag helpers. Per stroke record pen-up → natronSceneSynced with paint idle (ms), time with the "Updating scene" status shown, VmRSS and RssShmem from /proc/self/status, /dev/shm bytes, and the P1.T1 counters. Write JSONL to the output dir; fail only on a crash.
  - verify: a remote `build.sh fast --gui Tests/gui/m819_paint_perf.py` run completes and uploads the JSONL (correctness only); then a cloud GPU VM run of the ship-branch AppImage records the baseline numbers in Decisions. The script also records per-dab display latency during a stroke (dab → frame shown).
  - size: M

- [x] M819.P1.T3 — Bench the UAT wiring and read fresh counters
  - files: `Tests/gui/m819_paint_perf.py`, `Gui/SceneViewport.{h,cpp}` (publishPaintCounters)
  - approach: by default the Viewer views USDTexturePaint in 3D (as m430 `set_a(paint)` does), the UAT path where the display binding puts paint on the meshes as natron:// live textures; a `PAINT_PERF_WIRING=upstream` mode keeps the USDRead wiring. Add a `Q_INVOKABLE refreshPaintCounters()` and call it before each row. Each stroke checks that its paint landed (bake generation advanced, session published) and records `natronCountersAgeMs`.
  - verify: a remote run of both wirings; in the paint wiring natronLivePrepareCount > 0 by stroke 1, and natronPaintPagesBytes > 0 in both.
  - size: M

- [x] M819.P1.T4 — Per-stroke memory and replay attribution
  - files: `Engine/Nodes/Scene/TexturePaintBase.{h,cpp}`, `Engine/Nodes/Scene/TexelPages.{h,cpp}`, `Gui/SceneViewport.cpp`, `Tests/gui/m819_paint_perf.py`, a gtest in `Tests/Scene/`
  - approach: publish counters for Direct replays, private replays and live restarts (getters exist ~5422/5452/5471), `_directPaints` size, DirectJournals bytes, TexelPages resident bytes by role (base, below, pages), coverage bytes, tile builds and readTile/writeTile calls and bytes, render() calls, Natron image-cache RAM bytes, OIIO cache bytes, `mallinfo2` arena/mmap bytes, and RSS before and after `malloc_trim(0)`. The bench writes per-stroke deltas.
  - verify: a gtest paints 5 strokes and reads every counter; on a remote run the attributed bytes cover ≥ 80% of RSS growth.
  - size: M

- [x] M819.P1.T5 — Measure dab-to-display time during a stroke
  - files: `Gui/SceneViewport.{h,cpp}`, `Tests/gui/m819_paint_perf.py`
  - approach: record a frame-time histogram while a stroke is in progress (time between consecutive frames that carry a live-texture patch upload, and pen-move event → next frame with an upload), published as viewport properties and written per stroke by the bench, so the GPU-VM run can check the 16 ms target.
  - verify: a remote run writes the new fields for every stroke; values are plausible (> 0, below the settle time).
  - size: M

- [x] M819.P1.T6 — Pace the bench drag in real time and time each phase
  - files: `Tests/gui/m819_paint_perf.py` (drag ~152-156), `Gui/SceneViewport.{h,cpp}`, `Engine/Nodes/Scene/TexturePaintBase.cpp`
  - approach: make `drag` a generator that yields ~16 ms between moves (about 30 moves over ~0.5 s) so the event loop runs during the stroke. Publish per-stroke ms for paintDirect, patchFrozen, completion → commit, and commit → first `paintGL` carrying the final patch (`natronPenUpToFinalFrameMs`); the bench writes them. Keep the paint-idle settle as a secondary measure.
  - verify: a remote Xvfb run shows natronStrokeFrames > 0 every stroke and the phase sums within 10% of settle_ms.
  - size: M

## Phase 819.2: Performance and memory (ranked by expected impact)

- [x] M819.P2.T1 — Commit strokes in place without changing the live-texture address
  - files: `Engine/Nodes/Scene/TexturePaintBase.cpp` (commitStroke, appendNodeContentHash, landDirectPaint, pollPaintIdle), `Engine/Nodes/Scene/LiveTextureStore.{h,cpp}` (thaw, patchFrozen), `Gui/SceneViewport.cpp`
  - approach: on commit the store adopts the frozen, patched buffers as the current version; the URI version comes only from inputs other than paint, so syncScene sees an unchanged payload. Undo, redo and non-paint changes still bump the version.
  - verify: a gtest shows the URI is unchanged and prepare is not called after commitStroke; the bench shows natronSceneSyncCount flat across strokes.
  - size: L

- [ ] ~~M819.P2.T2 — Free superseded live versions and Storm textures promptly~~ (cancelled: the run 5 bench holds one live version per UDIM throughout)
  - files: `Engine/Nodes/Scene/LiveTextureStore.cpp` (evictLocked, Frozen.patched), `Engine/Nodes/Scene/LiveTextureSharedMemory.cpp`, `Gui/SceneViewport.cpp`
  - approach: keep the latest version per node/plane/UDIM; release old versions and their /dev/shm exports when their reader count reaches zero; trigger Storm garbage collection when a texture URI is replaced.
  - verify: a gtest shows at most one version per key after 10 commits; the bench shows natronLiveTextureVersions ≤ UDIM count.
  - size: M

- [ ] ~~M819.P2.T3 — Keep live tiles in memory and remove the EXR round-trip from render()~~ (cancelled: the run 5 bench shows no node renders or tile reads during strokes once strokes commit in place)
  - files: `Engine/Nodes/Scene/TexturePaintBase.cpp` (ensureTiles, buildTiles, render), `Engine/Nodes/Scene/USDTexturePaintCache.cpp`
  - approach: a half-float in-memory tile cache under the accountant; render() reads from memory; EXR is written only for save and bake, asynchronously.
  - verify: a gtest shows a render after a stroke does no readTile/writeTile; pixels match the old path exactly.
  - size: L

- [x] M819.P2.T4 — One memory accountant for the store, pages and journals
  - files: `Engine/Nodes/Scene/TexelPages.h`, `Engine/Nodes/Scene/TexturePaintBase.cpp` (~3763 journal budget), `Engine/Nodes/Scene/LiveTextureStore.cpp`
  - approach: a shared budget of RAM/2 minus the Natron cache size; over budget, cold pages and versions spill or evict, coldest first. No cap on user data.
  - verify: a gtest fills all three users past the budget and the total stays at or below it.
  - size: M

- [x] M819.P2.T5 — Buffer model: stop recomposing the open session on every edit
  - files: `Engine/Nodes/Scene/TexturePaintBase.cpp` (getTileCacheKey, getLaidSessions)
  - approach: leave the open session out of the tile key; the overlay shows it, and it is composed once at bake.
  - verify: a gtest shows the tile key is stable across stroke edits and changes at bake; the m53 GUI scripts still pass.
  - size: M

- [ ] ~~M819.P2.T6 — Make Direct pen-up O(stroke), never O(strokes so far)~~ (cancelled: the rerun shows no replays and paint pages bounded at 140 MB)
  - files: `Engine/Nodes/Scene/TexturePaintBase.cpp` (getDirectPaintKey, findDirectPaint, reconcileDirectPaint, layDirectPaint, commitStroke/evaluate catch-up)
  - approach: guided by the P1.T4 counters, remove whichever repaint fires: the full replay in reconcileDirectPaint (~4761) or the private `alone` repaint in layDirectPaint (~4920-4940). Keep the Direct key stable across commits and non-paint edits; keep journals alive while their stroke is in the reuse prefix; render() waits for the baker's publish instead of a private repaint.
  - verify: a gtest with 20 commits shows replays = 0, private replays = 0 and per-stroke work independent of the stroke index; the bench settle slope is about 0.
  - size: L

- [ ] ~~M819.P2.T7 — Bound what a stroke keeps to the pages it touched~~ (cancelled: the rerun shows no replays and paint pages bounded at 140 MB)
  - files: `Engine/Nodes/Scene/TexturePaintBase.cpp` (USDTexturePaintDirect lifetime, `kDirectPaintsKept`), `Engine/Nodes/Scene/TexelPages.cpp`
  - approach: one Direct paint per session and key; drop superseded ones with their coverage and pages; journals hold only the pages each stroke touched.
  - verify: a gtest shows tracked bytes after N strokes ≤ 2 × (pages touched × kPageBytes) + a fixed cost; the bench RSS growth is within the gate.
  - size: M

- [x] M819.P2.T8 — Keep large freed buffers from piling up in the allocator
  - files: `Engine/AppManager.cpp` (process start; or the earliest Engine init both Natron and NatronRenderer run), `Tests/` (a gtest of the setting)
  - approach: at startup set glibc `mallopt(M_MMAP_THRESHOLD, 32 MiB)` (a fixed threshold also turns off the dynamic raise that sends later 256 MB buffers into heap arenas, where frees are never returned) and cap arenas with `mallopt(M_ARENA_MAX, …)` sized from the core count. No periodic malloc_trim. Linux/glibc only, which is the only target.
  - verify: a gtest allocates and frees ten 256 MB buffers on worker threads and natronMallocFreeBytes-equivalent (`mallinfo2().fordblks`) stays below 64 MB; the bench's natronMallocFreeBytes stays flat across strokes.
  - size: M

- [x] M819.P2.T9 — Fill paint pages from one decoded band, not one file open per page
  - files: `Engine/Nodes/Scene/TexelPages.cpp` (fillBase, ~1105-1160), `Engine/Nodes/IO/OiioReadSupport.cpp`
  - approach: each fresh page currently stats, reads the header, opens the file and decodes a full-width 64-row block (4 MB) to use 64×64 texels. Decode a band once and fill every page in it (or keep a small LRU of decoded bands); hoist stat/header/open out of the per-page path.
  - verify: a gtest fills 64 pages of one band with one decode; on the bench, strokes 0-7 settle within 20% of strokes 8-39 and natronLargeBufferMaps per fresh stroke ≤ 10.
  - size: M

- [x] M819.P2.T11 — Set paintIdle from the completion, not a 50 ms poll
  - files: `Engine/Nodes/Scene/TexturePaintBase.cpp` (notePaintBusy, pollPaintIdle, the bake completion ~5200-5222, commitStroke)
  - approach: call `pollPaintIdle()` at the end of the completion and of commitStroke; keep the timer only as a fallback.
  - verify: a gtest asserts paintIdle is true in the same event-loop turn as the final land.
  - size: M

- [x] M819.P2.T10 — Cut per-dab paint and patch cost so the baker keeps up during a stroke
  - files: `LiveStroke::paint` (TexelSplat), `Engine/Nodes/Scene/TexturePaintBase.cpp` (patchFrozenTextures, changedTexels), `Engine/Nodes/Scene/LiveTextureStore.cpp` (patchFrozen)
  - approach: guided by the P1.T6 phase timers (~13 ms per dab today on a 2.3 GHz Broadwell): parallelise the dab loop over pages, avoid the half→float→half round trip per dab, merge patch rectangles per page so one paint makes one patch per page.
  - verify: the paced bench on the GPU VM shows move → frame p95 ≤ 16 ms and pen-up → final frame p95 ≤ 50 ms.
  - size: L

- [x] M819.P2.T12 — Clear the stroke's visibility cache at each sub-stroke
  - files: `Engine/Nodes/Scene/TexelSplat.{h,cpp}` (LiveStroke::paint ~2108), `Tests/Scene/TexelSplat_Test.cpp`
  - approach: the cache from P2.T10 is cleared when a carried live stroke starts a new sub-stroke (stroke.points.size() changes), keeping reuse within one sub-stroke; the carry path is unchanged.
  - verify: TexelSplat.ACarriedStrokeDropsVisibilityAtANewSubStroke passes; the GPU-VM bench's malloc in-use at stroke 39 is back near the pre-T10 level.
  - size: M

## Phase 819.3: Small fixes

- [x] M819.P3.T1 — Make the 3D clone source a navigation-safe binding
  - files: `Gui/ActionShortcuts.{h,cpp}`, `Gui/SceneViewport.cpp` (pressSetsCloneSource and the tablet path), node docs
  - approach: add a Viewer3D "Set Clone Source" mouse binding (default Shift+Ctrl+LMB, user); the mouse and tablet paths both match it instead of a bare Ctrl.
  - verify: a gtest checks the binding against every binding in all four navigation presets with no overlap; a GUI check confirms Ctrl+drag tumbles while a Clone brush is selected.
  - size: M

- [x] M819.P3.T2 — Show Paint Only output premultiplied in every consumer
  - files: `Engine/Nodes/Scene/USDPreviewSurface.cpp` (~595), `Engine/Nodes/Scene/USDEmissiveMaterial.cpp` (~242), `Engine/Nodes/Scene/SceneDisplayBinding.cpp` (~94), `Engine/Nodes/Scene/LiveTextureStore.cpp`
  - approach: set `live.premultiplied` wherever the paint node's output is premultiplied, so the store skips its unpremult/colour-fill pass on it.
  - verify: a GUI pixel check: a 50%-coverage stroke over black reads paint×0.5 in the viewer readback.
  - size: M

- [x] M819.P3.T3 — Rename BG<x> Mode to BG<x> Projection with Camera and Viewport
  - files: `Engine/Nodes/Scene/PaintThrough.{h,cpp}` (~163-179), `Engine/Nodes/Scene/TexturePaintBase.cpp`, `Engine/Nodes/Scene/USDTexturePaintInteract.cpp`, `Engine/Nodes/Scene/USDTexturePaintThroughView.cpp`, `Gui/SceneViewport.cpp`, `Tests/gui/m314_paint_through.py`, docs
  - approach: script name prefix+"Projection", label "<Bg> Projection"; enum eModeScreen → eProjectionViewport; choices viewport/Viewport and camera/Camera; update the tooltip. Mechanical rename across the listed users.
  - verify: a gtest finds knob bgProjection with choice IDs {viewport, camera}; m314 passes.
  - size: M

**Verification gate:** on a cloud GPU VM (cloud-gpu skill, real Xorg) running the branch AppImage, `m819_paint_perf.py` with a 4K texture, 1 UDIM and 40 strokes: with a drag paced at 60 Hz: no "Updating scene" status after any stroke; natronSceneSyncCount does not increase during strokes; RSS + /dev/shm growth over strokes 5–40, minus the growth of natronPaintPagesBytes, ≤ 64 MB; latency (pen-down → first frame, move → frame, pen-up → final frame, settle) recorded as interim numbers, its 33 / 16 / 50 ms targets owned by the GPU dab rendering Feature; natronLiveTextureVersions ≤ 1 per UDIM. The same script passes on the remote Xvfb runner (counters only); the P3 GUI checks pass; ctest green on the ship branch. User-facing checks go to F11's UAT round 2.
