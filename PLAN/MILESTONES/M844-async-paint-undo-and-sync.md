# M844 - Async Paint Undo And Sync

Third member of the GPU dab rendering work in F11 - Texture Painting (inbox 2026-12-07T01:30:00Z; user decision 2026-12-07 in M819 - Texture Painting UAT Round 1's Decisions). This milestone takes the pen-up to its target and carries the final latency gate. The user's p95 targets, for a drag paced at 60 Hz on a 4K UDIM tile, are: pen-down → first dab drawn ≤ 33 ms, move → displayed frame ≤ 16 ms, and pen-up → final frame drawn and paint idle ≤ 50 ms. After M843 - Paint Into Storm UDIM Texture, dabs reach Storm GPU to GPU, but pen-up still waits on synchronous work. The stroke's pages are read back into `TexelPages`, the store's frozen buffer is rewritten, and the stroke is committed and landed. Undo journals still copy whole pages on the CPU through `beforeWrite` and `LiveStroke::takeJournal` (`TexelSplat.h`) into `DirectJournal` (`Engine/Nodes/Scene/TexturePaintBase.cpp` ~3834).

Undo tiles are captured as each 64×64 page is first touched in a stroke. A page whose CPU copy is current is journalled from `TexelPages` without a readback. A page the device holds newer is copied on the device and read back asynchronously. At pen-up the stroke is drawn and paint is idle at once. The pages, the store's buffer and the tile files (EXR) are then synced on a background task. Anything that needs the persisted state waits on that sync: a render, a bake, a save or a Write. Undo and redo apply on the device and reach Storm as a stroke does. The F11 code named here lives on `ship/f11-texture-painting`, not on main.

## Scope

**In:**
- Undo tiles on first touch, with asynchronous readback for device-newer pages; undo and redo applied on the device.
- Asynchronous pen-up sync of pages, the store buffer and tile files, with a barrier for every reader of persisted paint.
- A paint-idle state that means drawn and ready for the next stroke, separate from persisted.
- Profiling and fixing what remains between the bench and the three targets, and the final GPU-VM targets gate.

**Out:**
- Brushes other than Solid on the GPU: M845 - GPU Clone And Smear Brushes. Its perf is recorded there.
- Changing how many undo steps are kept. `PaintMemory`'s one budget stays (M819 - Texture Painting UAT Round 1, P2.T4).

**Edge cases:**
- A new stroke starts while the last one's sync runs. The atlas keeps painting, and the sync works from immutable page snapshots taken at pen-up.
- Undo or redo while a sync runs, or of a stroke whose undo tiles are still being read back: undo waits for that stroke's tile readback only, never for the file sync.
- Project save, close, render of the paint node, Write, bake, and a node deletion while a sync is pending: each waits for the sync, or cancels it where the result is discarded. None reads half-synced files.
- `PaintMemory` eviction of a page whose sync is pending: the page stays pinned until synced.
- Device lost during a sync: the snapshot pages already on the CPU finish syncing. Device-only pages are rebuilt by relaying the stroke from its journal on the CPU.
- Multi-Stroke sub-strokes carried across pen-ups: each pen-up syncs only the pages its sub-stroke touched.

**Assumptions:**
- "Paint idle" in the pen-up target means the final frame is drawn and the node takes the next stroke. Persisting to files may finish later, behind the barrier. The `paintIdle` knob follows that meaning, and a new hidden `paintSynced` knob tells scripts when files are written.

## Phase 844.1: Undo tiles

- [x] M844.P1.T1 — Journal pages on first touch from the device
  - files: `Engine/Gpu/GpuTexelPaint.{h,cpp}`, `Engine/Nodes/Scene/TexelSplat.{h,cpp}` (`Context::beforeWrite`, `LiveStroke::takeJournal`), `Engine/Nodes/Scene/TexturePaintBase.cpp` (`DirectJournal` ~3834, `DirectJournals`)
  - approach: when the atlas first writes a page in a stroke, journal its prior content. If `TexelPages` holds the current copy (no sync pending for it), take a `TexelPages::Snapshot` with no device work. Otherwise copy the slot on the device into an undo slot, in the same submit, before the dab pass, and read it back with a non-blocking download that fills the snapshot when done. `takeJournal` returns snapshots that resolve on completion. `DirectJournal::take` waits only for its own pending tiles.
  - verify: a new gtest case in `Tests/Scene/GpuTexelPaint_Test.cpp` uses a test hook that holds A's pen-up readback, so A's pages stay device-newer. It paints strokes A and B over the same pages. Undo of B then A restores the pages bit-exactly against a CPU-only run. No synchronous readback runs during a stroke (a counter stays 0).
  - size: L

- [x] M844.P1.T2 — Apply undo and redo on the device
  - files: `Engine/Nodes/Scene/TexturePaintBase.cpp` (Direct undo/redo paths, `reconcileDirectPaint` ~4828), `Engine/Nodes/Scene/USDTexturePaintUndo.{h,cpp}`, `Engine/Gpu/GpuTexelPaint.{h,cpp}`
  - approach: undo and redo of a Direct stroke upload the journalled pages into the atlas and hand the composed texels to Storm through M843 - Paint Into Storm UDIM Texture's hand-off, as a stroke does. The CPU pages and files follow through the P2 sync. Neither a new live-texture version nor a scene sync is made. Undo of a stroke whose journal the budget dropped replays as today.
  - verify: a gtest undoes and redoes 10 strokes and checks pages and the store buffer after each. The `m315_direct_texel_paint` and `m53_usd_texture_paint` GUI scripts pass with an undo/redo step added, and `natronSceneSyncCount` stays flat across it.
  - size: M

## Phase 844.2: Asynchronous sync

- [x] M844.P2.T1 — Background pen-up sync of pages and the store buffer
  - files: `Engine/Nodes/Scene/TexturePaintBase.{h,cpp}` (`commitStroke` ~5550, `isPaintIdle`, `paintIdle` knob ~694, the idle poll ~6841), `Engine/Nodes/Scene/LiveTextureStore.{h,cpp}`, `Engine/Nodes/Scene/TexelPages.{h,cpp}` (pinning)
  - approach: at pen-up, snapshot the stroke's dirty page set, commit and land at once, and set `paintIdle` as soon as the final frame is handed to Storm. A sync task, on the baker thread or a pool thread and never the main thread, then reads the snapshot pages back, writes them into `TexelPages` and rewrites the store's frozen buffer. Pages are pinned against `PaintMemory` eviction until synced. Add `isPaintSynced()` and a hidden, non-persistent `paintSynced` knob. Adoption in `commitStroke` relies on the GPU-composed texels already matching (M843), so it does not wait.
  - verify: a gtest paints, lands and immediately reads `isPaintIdle()` true and `isPaintSynced()` false. After the sync the pages and buffer equal a synchronous run's. A stroke started during the sync lays correctly.
  - size: L

- [x] M844.P2.T2 — Asynchronous tile-file writes behind a reader barrier
  - files: `Engine/Nodes/Scene/TexturePaintBase.cpp` (render and bake entry points, `BakeOutputRun` ~1946), `Engine/Nodes/Scene/USDTexturePaintBaker.{h,cpp}`, `Engine/Nodes/Scene/USDTexturePaintCache.{h,cpp}`, project save hooks
  - approach: tile files (EXR) are written by the sync task after P2.T1's page sync. Renders of the node, Write, Bake Output, save and close take a barrier that waits for the pending sync of that node, with abort polled so a cancelled render returns promptly. Node deletion cancels it. Nothing reads a tile file between the stroke's landing and its write.
  - verify: a gtest lands a stroke, then at once renders the node and saves the project. Both see the stroke, and the saved tile files equal a synchronous run's. An aborted render during a long sync returns within 1 s.
  - size: M

## Phase 844.3: Targets

- [ ] M844.P3.T1 — Close the remaining gap to the targets
  - files: per the profile; likely `Gui/SceneViewport.cpp` (frame scheduling during a stroke), `Engine/Nodes/Scene/TexturePaintBase.cpp` (pen-down path, `freezeStroke` ~5434), `Engine/Gpu/GpuTexelPaint.cpp`
  - approach: run the bench on a GPU VM (cloud-gpu skill) and read the phase timers. Fix what stands between the p95 numbers and the targets. Expected candidates: pen-down work before the first dab (freeze, first page uploads, the depth map), frame pacing that waits on anything but the newest dab batch, and pen-up work left on the main thread. Each change keeps the viewer showing exactly the painted data. Record each fix and its effect in Decisions. Get an opus consultant's view before any design change.
  - verify: a GPU-VM bench after the fixes shows each of the three p95 numbers at or below target, or a Decisions entry names the remaining cost with evidence and the user's decision on it.
  - size: L

- [ ] M844.P3.T2 — Final targets bench
  - files: `Tests/gui/m819_paint_perf.py`, `tools/bench/paint_perf_summary.py`, the `## Decisions` of this file
  - approach: with the cloud-gpu skill, in one sitting on one VM, run the bench (40 Solid strokes, 4K UDIM 1001, Direct, 60 Hz drag) on the ship-base AppImage from before M842 - GPU Dab Rasteriser and on this branch's AppImage. Then repeat this branch's run with Natron's CPU threads limited to 4 (the N100's core count) to show the CPU side does not regress on a small machine. Record the summary for all runs in Decisions.
  - verify: the summary's three target lines and the RSS line pass on this branch, in both the full and the 4-thread runs.
  - size: M

**Verification gate:** a remote gate with full ctest green on lavapipe in debug and release, including the undo and sync gtests. The F11 paint GUI scripts pass, with `m819_paint_perf` waiting on `paintSynced` before it reads file-backed counters. On the GPU-VM bench (P3.T2), the p95 pen-down → first dab drawn ≤ 33 ms, move → displayed frame ≤ 16 ms, and pen-up → final frame drawn and paint idle ≤ 50 ms all hold, at full threads and at 4 CPU threads. The RSS steady-window check holds (strokes 8-39, growth minus paint-page growth ≤ 64 MB). User checks, interactive painting on the user's own machines including an N100-class laptop, are collected at F11 - Texture Painting's UAT.

## Decisions

- 2026-12-07 — "Paint idle" at pen-up means the final frame is drawn and the next stroke can start; page/EXR writes finish in the background behind a barrier (user confirmed, 2026-12-07). The targets apply to every brush (user).
- 2026-12-08 — P1.T1 implemented (9a05c2ebe5): layDabs journals device-newer pages in the same submit before the dabs (device copy + download) and snapshots CPU-current pages from TexelPages; a held stroke's pages are carried on the device for the next stroke (paint_carry). Departure: layDabs waits for its submit, so a journal is complete when takeJournal returns and DirectJournal::take never waits. Carrying is only exercised through a test hook until P2's async pen-up sync.
- 2026-12-08 — P1.T2 blocker and PM decision: undo/redo can't keep the live texture address (no new version, no scene sync) because the roto undo commands change the strokes before the paint host hears of it, invalidating getLiveTextureGuard. Decision (PM): add a narrow "about to change strokes" notification to the roto stroke undo/redo commands, a no-op for hosts that don't override, so texture-paint hosts can freeze before the change; 2D RotoPaint unchanged.
- 2026-12-08 — Spec correction (PM): a Direct pen-up writes no tile files (EXR) today and project save writes none either — Direct paint lives in TexelPages (spilled to files only by PaintMemory) and strokes are saved as roto items; tiles are written only by buildTiles when another session sits above a Direct one, and by Bake Output. P2.T2 therefore becomes the reader barrier only: render()/layDirectPaint, buildTiles, Bake Output (BakeOutputRun), Write and close wait for the node's pending sync (abort polled), node deletion and quitBackgroundWork cancel it. No new EXR-writing behaviour. Its verify becomes: a render and a Bake Output started right after land show the stroke; an aborted render during a long sync returns within 1 s.
- 2026-12-08 — P2.T1 design (PM, from the implementer's proposal): pen-up lays its final batch held on the device (no readback), takeJournal snapshots the dirty set and carries those pages on the device (the carry path becomes the normal path), the final compose goes to Storm, then commitStroke/land and paintIdle at once. A sync job downloads the snapshot pages with a non-blocking device download (new GpuTexelPaint plumbing; the painter's mutex is held only to record the copy, so the next stroke's first dab never waits on it), then writes TexelPages, publishes, and rewrites the adopted store version through a new store API while that version is pinned against PaintMemory eviction; then paintSynced/isPaintSynced. Every reader of the store buffer rather than Storm's device texture (newly opened viewports, scene syncs, non-Storm renderers) takes the barrier. GPU-off: paintSynced at land.
- 2026-12-08 — P1/P2 verified on targeted gates (last: run 48209659553, paint + material ctest 24/24, c9ce4d1840). Fixes found on the way: pen-up sync threads are now owned and joined (a detached thread freed device objects after the next project reset — heap corruption); a render's private replay of strokes no longer counts them twice in the GPU/fallback counters; the live-texture address is read after the tiles evaluate the input scene (it was taken from the USDRead's pre-walk placeholder digest on a cold load, so the stored texture sat at an address the node never renders at).
- 2026-12-09 — Targets bench 1 (cloud-gpu-20261209T030723Z, RTX 4060 Ti, 15 vCPU; branch at c9ce4d1840): p95 pen-down 220 ms, move 57 ms, pen-up→final 736 ms, RSS window +65 MB (taskset 4 CPUs: 221 / 67 / 647 ms, +91 MB). The base and M843 runs aborted because the bench needed the new paintSynced knob (fixed in 14a6e42d2b). Opus diagnosis: (1) the final pen-up batch is deferred and only reaches the viewport via the background sync's host publish, which also re-publishes pages already delivered on the device, so the measured final frame is always the sync's (~+130 ms); (2) the final paint hops to main and back (~40 ms); (3) each paint re-evaluates every sub-stroke of the multi-stroke item (+4 ms per stroke); (4) paintIdle is set by a 50 ms poll; (5) RSS growth is warm-up churn (an allocation per pen-up sync thread), not a leak; (6) a new sub-stroke has no dab until the second move (~33 ms of input); (7) strokes on unpainted areas upload 200–300 base pages each, and the first stroke pays a ~1.6 s cold prepare; (8) every 8th stroke stalls ~200 ms (cause not yet settled; timers added). Fixes for 1–5 plus the timers are in progress.
- 2026-12-09 — **User decision: dab on press.** Each sub-stroke starts its dab spacing at its own first point and lays the press dab at once (2D/CPU render changes the same way, so parity holds; no backward compat for old multi-stroke dab placement).
- 2026-12-09 — **User decision: resident base tiles + early prepare.** When a paint session opens (the user picks the paint tool or selects the paint node), load the tiles being painted onto the GPU in the background and build depth maps/pipelines, so pen-down never waits. VRAM is counted in the GPU texture budget; over budget falls back to the per-page path. Prepare runs on that user action, never on project load.
- 2026-12-09 — Design (opus consultant) for the two user decisions. Dab on press: `RotoStrokeDabs::walk` restarts spacing at each sub-stroke after the first and treats a lone point like a segment start (a one-point stroke's dabs are a prefix of the grown stroke's); settled evaluation drops the last key only when a sub-stroke has ≥ 2 keys; the 2D incremental render resets its carry at a new sub-stroke and hands over the lone key; GPU Direct paint follows the shared walk unchanged; Smear is unchanged (it needs a direction). Resident base tiles: one half-RGBA device buffer per tile and plane (128 MiB for 4K) owned by the device painter, claimed against the Storm texture budget (refused → per-page path), uploaded in ≤ 16 MiB slices by a per-node prepare worker separate from the sync worker; first-touch pages that are unwritten and not held are expanded from the resident tile by a kernel instead of the host page upload; identity = base-tile path + content key + tile size + plane; dropped on input change, node delete, project close, device loss, and 5 s after the tool switches away.
- 2026-12-09 — PM call on two departures the design names: (1) prepare starts on hover with a paint tool active over a Direct paint node, or on a paint-tool pick — not on selecting the node, because panels restored at project load would otherwise trigger loading without user action; (2) if pen-down arrives while the CPU phase of a prepare (mesh index, coverage, tile setup) is still running, pen-down waits for it instead of repeating it — strictly shorter than today's wait, since that work is needed to paint at all; the GPU phase never blocks pen-down (per-page fallback).
