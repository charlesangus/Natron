# M201 - Trimap Removal

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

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
