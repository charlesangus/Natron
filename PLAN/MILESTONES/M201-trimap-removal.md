# M201 - Trimap Removal

The trimap (`NATRON_ENABLE_TRIMAP`, on at `Global/Macros.h:287`) records in-flight regions with no owner. A thread can wait on its own marks, two renders can wait on each other until aborted, and a finishing render marks regions it never produced as rendered. Instead of adding ownership, find out whether the task graph's `FrameStore` and cache make the trimap redundant once Legacy is gone, and delete it. Moved from M31 - Architectural Cleanup (cancelled 2026-10-25).

Blocked on: M199 - Remove Legacy Scheduler, so removal is evaluated with only the task graph left, then the user's go-ahead on the finding.

Acceptance sketch:
- A finding on what still relies on the trimap (cross-frame duplicate renders, viewer against writer overlap), approved by the user.
- If removal holds: no `NATRON_ENABLE_TRIMAP` code remains, and two overlapping renders of the same image both finish without abort or stale pixels.

Carried from M31.P6.T1 — Stop a thread treating its own marked pixels as rendered elsewhere:

  - files: `Engine/EffectInstancePrivate.cpp` (`waitForImageBeingRenderedElsewhere`, `markImagesAsBeingRendered`), `Engine/Image.cpp` / `Engine/Bitmap` trimap code
  - approach: the trimap bitmap records "being rendered" without an owner, so the wait loop in `waitForImageBeingRenderedElsewhere` counts the calling thread's own marks as another render's. Two threads that each saw the other's marks can wait on each other until the render is aborted. Track ownership of in-flight regions (per render or per thread) so a thread waits only on regions someone else owns.
  - verify: a concurrency test where two renders of overlapping RoIs on the same multi-layer image both finish without abort; whole ctest green in the debug build with assertions live.
  - size: L

Carried from M31.P6.T2 — Mark only this render's own regions rendered when it finishes:

  - files: `Engine/EffectInstanceRenderRoI.cpp` (`ImageBitMapMarker_RAII` destructor), `Engine/EffectInstancePrivate.cpp`
  - approach: on success the RAII destructor marks every layer image rendered over the whole rects-to-render list, which can flag as done a region another thread is still rendering. Mark only the regions this render actually produced, building on the ownership tracking from M31.P6.T1.
  - verify: a test where one render finishes while an overlapping render is still in flight, and a reader of the second region waits instead of reading stale pixels; ctest green.
  - size: L

## Phase 201.1: Measure first

- [x] M201.P1.T1 — Add a CPU render-path cost bench
  - files: `Tests/Native/TrimapPublishBench_Test.cpp` (new; a normal ctest that runs in ≤60 s, asserts nothing about timing, and prints one `BENCH {json}` line per case so the gate log carries the numbers)
  - approach: Time CPU renders through the task graph. Cases:
    - a cold single render of a heavy chain (Constant → Blur → Grade at 2K and 4K, tiled);
    - a warm re-render served from the cache;
    - two concurrent requests on the same key (viewer + writer pattern);
    - one playback-like run of 24 frames with several frames in flight on a branch that doesn't change over time.
    - Report the median of N runs as wall time, peak RSS and cache bytes, as one JSON line per case.
  - verify: it runs remotely on main's code and prints every case. The baseline is recorded in Decisions.
  - size: M

## Phase 201.2: Publish on success

- [ ] M201.P2.T1 — Render CPU tasks into a private buffer and publish on success
  - files: `Engine/EffectInstanceRenderRoI.cpp` (render-mapped image setup near :2144, result paths :1856-1915), `Engine/EffectInstance.cpp` (:2885-2905, :4174), `Engine/Image.{h,cpp}`
  - approach: Render into a private image. On success, paste into the cache entry under its write lock and mark the region rendered, or insert it when there is no entry (`ensureBoundsByCopy`, `Cache::swapOrInsert`). A failure or abort publishes nothing. Move the `holdsAnotherRequestsPass` / `refiningPassOf` check to just before publishing. Avoid the extra copy where the private image can be inserted directly (no entry yet).
  - verify: `PerFrameMetadata_Test` (retraction), `CacheGrowth_Test` and `RenderScheduler_Test` pass.
  - size: L
- [ ] M201.P2.T2 — Delete the trimap
  - files: `Global/Macros.h:314`, `Engine/EffectInstanceRenderRoI.cpp` (:394-533 and uses), `Engine/EffectInstancePrivate.{h,cpp}`, `Engine/EffectInstance.cpp` (:1035, :4174), `Engine/Image.{h,cpp}`, `Engine/CacheEntry.h` (:117-136, :187-245)
  - approach: Remove `NATRON_ENABLE_TRIMAP` and every guarded block, `PIXEL_UNAVAILABLE` and its branches, the trimap scans, `markForRendering`/`clearMarksForRendering`, and `ImageBeingRendered` with its pending lock.
  - verify: `rg -n "TRIMAP|PIXEL_UNAVAILABLE|markForRendering|_trimap|ImageBeingRendered"` finds nothing.
  - size: M

## Phase 201.3: Tests and the cost report

- [ ] M201.P3.T1 — Concurrency tests
  - files: `Tests/RenderSchedulerConcurrent_Test.cpp` (new), `Tests/RenderScheduler_Test.cpp` (delete `ARegionBeingRenderedElsewhereKeepsItsDependencies`), `Tests/Image_Test.cpp:125-139`, `Tests/Native/CacheGrowth_Test.cpp:288-298`
  - approach: Two requests render overlapping regions of one multi-layer node at once: both return Ok, the pixels match a single-render reference, and the bitmap is fully rendered. In a variant, one render aborts partway and the other still gets correct pixels. Another case puts a viewer at t1 and a writer at t2 in flight together on Constant → Grade (an image that doesn't change over time): pixels are identical and there is one cache entry.
  - verify: the suite passes; PR CI (debug asserts) is green.
  - size: M
- [ ] M201.P3.T2 — Re-run the bench and report the cost
  - files: none (bench from P1.T1)
  - approach: Run the same bench on the branch, on the same runner type as the baseline. Report the per-case delta (wall, RSS, cache bytes) to the user before merge. A material regression goes back to the user with options.
  - verify: the numbers are recorded in Decisions and the user decides.
  - size: S

**Verification gate:** remote `build.sh release --tests` green, then PR CI (debug asserts) green. The P1/P3 bench delta goes to the user, who accepts the cost before merge.

## Scope

**Out:**
- The per-render ownership fix in the carried briefs. Not planned (user, 2026-10-25).

**Edge cases:**
- Viewer and writer rendering the same non-frame-varying image at once (`ImageKey` omits time): the finding must say what dedupes them without the trimap.

**Assumptions:**
- Unconfirmed: if the finding says the trimap can't go, this milestone is replanned with the user rather than falling back to the ownership fix.

## Decisions

- 2026-10-25 — **Removal over repair, after M199:** the user chose to evaluate deleting the trimap once only the task graph remains, not to fix ownership.

## Finding (opus consultant, 2026-12-17)

**Verdict:** the trimap can go only with a replacement. It is not dead code.
- **The CPU path writes into the shared cache entry.** The task graph's CPU tasks still go through `renderRoI` (`RenderScheduler.cpp:1817`), and the CPU cache is create-or-get: an empty entry is visible to other renders before it is filled (`EffectInstance.cpp:2894-2898`). Each render writes straight into it (`EffectInstanceRenderRoI.cpp:2144`).
- **What the trimap is the only guard for:**
  - It is the only CPU code that marks regions rendered (`unmarkImageAsBeingRendered`, `EffectInstancePrivate.cpp:981`). With it off, no CPU result is ever reused from the cache.
  - It is the only thing stopping two renders writing one buffer at once.
- **FrameStore** shares results only within one request (`FrameRenderContext.h:59`). Nothing merges identical tasks across requests.
- **The GPU path is already safe:** it renders privately, then publishes (`GpuRegionTask.cpp:2950-2962`).
- **Without a replacement**, these share one buffer concurrently:
  - viewer + writer, two viewers, or viewer + preview on the same key;
  - frames of one playback or write that are in flight at the same time;
  - the very common case of an image that doesn't change over time, where the key leaves time out (`ImageKey.cpp:178-194`).
  - The result is a data race: torn or stale pixels for effects that use their output as scratch space, or on an abort partway through.
- **Replacement:** publish like the GPU path. Render into a private image, then on success paste it into the cache entry under its write lock and mark it rendered (`ensureBoundsByCopy`, `Cache::swapOrInsert`). Duplicate work stays harmless and nothing waits. The cost is one extra copy per tile when the entry already exists.

**Proposed tasks if approved:**
1. Private render buffer, publish on success (L).
2. Delete the trimap: the flag, guarded code, `PIXEL_UNAVAILABLE`, `markForRendering` and `ImageBeingRendered` (M).
3. Concurrency test: overlapping renders, plus one aborted partway (M).
4. Viewer + writer on an image that doesn't change over time (M).
5. Gate (S).

**Existing tests touched:**
- `RenderScheduler_Test.cpp:1659-1683` (delete).
- `Image_Test.cpp:125-139`.
- `CacheGrowth_Test.cpp:288-298`.
- 2026-12-17 (user): replace the trimap by publishing on success, but first confirm there are no performance implications, or quantify them, so the decision is informed. Benches run before and after on the same runner, and the user sees the delta before merge.
- 2026-12-17: baseline bench with the trimap in place (0c12bd281f, run 50199418820, CI ubuntu runner, 4 threads), median of 5 runs:
  - cold_chain_2k: 141 ms
  - cold_chain_4k: 533 ms
  - warm_rerender_2k: 5.9 ms
  - concurrent_same_key_2k: 219 ms
  - playback_24_frames_2k: 370 ms
  - Peak RSS is 841 MB (process-wide high-water mark). The cache holds 108 MB at 2K and 430 MB at 4K.
- 2026-12-18: gate 2 (run 50206946486, on 533bc9699d) failed. Findings:
  - **Finding correction:** the scheduler already merges identical work across requests. `RenderScheduler::popLocked` (`RenderScheduler.cpp:1445-1456`, since M63) holds back a task whose `sharesCachedOutput` key is already rendering, so a second request finds the image cached. That hold-back stays: it is what saves duplicate work for viewer + writer and playback. The concurrency tests clear `sharesCachedOutput` to exercise `renderRoI`'s own publishing, which non-scheduler callers still rely on.
  - **NativeDirectOutput:** a failed render now publishes nothing, so the next render gets a fresh image. The test expected the failed image to be reused, and now expects it not to be.
  - **Bench:** gate 2 measured cold renders 60-72% slower, but the bench ran in parallel with other suites (including a 56 s GPU particle suite), and memory and cache sizes matched the baseline. The bench now runs alone. The baseline is being re-run with that same setting on `bench/m201-baseline` (0c12bd281f + the run-alone change) to give a fair comparison.
- 2026-12-18: fair bench comparison, with the bench running alone and medians of 5. The baseline is run 50305255269 (0c12bd281f plus the run-alone change); the branch is gate 3, run 50305426460 on 94afc76559, with ctest 1431/0. The branch is faster in every case and memory is unchanged:

  | Case | Baseline (ms) | Branch (ms) | Change |
  |---|---|---|---|
  | cold 2k | 103.5 | 89.4 | -14% |
  | cold 4k | 415.1 | 352.0 | -15% |
  | concurrent same key | 132.3 | 109.1 | -18% |
  | playback, 24 frames | 266.4 | 219.2 | -18% |
  | warm | 3.74 | 1.84 | -51% |

  Peak RSS 386/820 MB against 385/819 MB; cache 107.6/430.3 MB in both. Raw lines: `.local/tmp/m201-bench-{baseline,branch}-alone.jsonl`.
- 2026-12-18: gate 5 (run 50360887784, c5e9a73125) ran on an Intel Xeon 6973P-C and baseline 3 (run 50360703089) on an AMD EPYC 9V74. Raw medians match within 1-5% (cold 2k 111.94 vs 111.98 ms, 4k 447.71 vs 446.75, playback 274.98 vs 287.81), but the calibration case (a single-thread scalar blur) differs 434.88 vs 777.83 ms because of the CPU, so calibrated numbers are not used. The user's comparison needs both sides on one CPU model: re-run the baseline's test jobs until `BENCH_HOST` matches the branch gate. A paired same-job bench option in `remote-build.yml` would be infra work outside M201.
- 2026-12-18: the gate 4 and gate 5 failures of `AnAbortedRenderPublishesNothing` were a test bug, not a publish-path bug. The worker still holds the finished frame's future, and so its root planes, briefly after the scheduler counts go idle. `Cache::clear()` keeps held entries (a rule from the tiered cache), so iteration 1 started as a full cache hit and never rendered. The tests now also call `removeAllImagesFromCache(true)`, check before submitting that the key is not cached, and stop the latch wait as soon as a frame finishes (3484ac2880).
- 2026-12-18: gate 6 (run 50373192833, 3484ac2880) green, 1431/0, with `RenderSchedulerConcurrentTest` passing first time. It ran on the same CPU model as baseline 3 (AMD EPYC 9V74), yet the single-thread calibration case read 997.94 ms against 777.83, so shared runners of one model still differ by about 28%. Raw cold 2k is 135.59 against 111.98 ms. Separate runs can't settle a 10-20% question, so the comparison runs both build trees back to back in one job (throwaway branch `bench/m201-paired`, never merged).
- 2026-12-18: paired bench (run 50387116801, throwaway branch `bench/m201-paired`): gate 6's and baseline 3's build trees, run alternately in one job on one AMD EPYC 7763 runner, 3 pairs, medians of 5. The runner slowed mid-run (from pair 2's branch side on, memory-bound cases about 35% slower, calibration unchanged), so pair 2 straddles the change and only pairs 1 and 3 compare like with like:

  | Case | Pair 1 base → branch (ms) | Pair 3 base → branch (ms) | Change |
  |---|---|---|---|
  | cold 2k | 139.1 → 134.1 | 185.6 → 179.3 | -3 to -4% |
  | cold 4k | 548.5 → 544.8 | 729.6 → 702.6 | -1 to -4% |
  | warm | 3.50 → 2.38 | 3.83 → 4.65 (min 3.55 → 2.40) | about -32% |
  | concurrent same key | 156.1 → 160.1 | 263.2 → 190.1 (min 206 → 188) | within noise |
  | playback, 24 frames | 361.8 → 317.8 | 343.3 → 329.1 | -4 to -12% |

  Peak RSS and cache sizes match. No regression; the warm path gains most. Raw lines: `.local/tmp/m201-bench-paired.txt`.
- 2026-12-18 (user): paired bench results approved; merge after PR CI.
- 2026-12-18: review round 1 closing. Findings 5, 6 and 9 had been left open and are now fixed (a239798a45). An entry evicted mid-render is re-cached through the accounted path, a purge still caches nothing, refining and stale passes copy only the needed bounds, and a new test evicts the entry while a partial-hit render is held. Finding 8 (on-the-fly planes) is deferred to the inbox. `origin/main` is merged in. Gate 7 runs ctest and `Tests/gui/m201_smear_stroke.py`, which no earlier gate ran.
- 2026-12-18: gate 7 crashed in the new eviction test: the re-cache path pasted into an entry created without its pixel buffer (createUnpublishedImage never allocates). Fixed in c311cf431f by allocating before the paste; gate 8 dispatched. Smear stroke GUI script passed in gate 7.
- 2026-12-18: gate 8 green on c311cf431f (ctest 1437/1437, RenderIsolation retry flake; m201_smear_stroke 9/0 after a packaging rerun lost to a submodule fetch timeout). Round 1 replied on PR #709 (10 fixed, 8 deferred, 9 partly fixed with the overlap latch filed as a follow-up). Main merged (df15f2a166, clean, no overlap with the cache/render files); PR ready, PR CI 50433074824 is the gate on current main.
- 2026-12-19: PR CI green on 349aa9a3d3 (debug asserts caught an empty-rect paste, fixed by skipping empty rects; release build relinked after a runner OOM). Merged as PR #709 (974181dd9e). Follow-ups in the inbox: finding 8 (on-the-fly planes), finding 9's overlap latch.
