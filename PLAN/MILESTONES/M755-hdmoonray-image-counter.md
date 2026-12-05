# M755 - hdMoonray Image Counter

Natron publishes a MoonRay pass whenever hdMoonray's `totalClockTime` render stat moves, then compares the pass's colour with the frame already shown to drop messages that carried statistics only (`HydraRenderImpl.cpp`, `moonRayArrivalOf` ~253, the `unlessSameAs` / `sameColour` path ~6257-6270 and ~5436). That is a workaround for a missing signal: the colour read and compare costs a full-frame map and `memcmp` per message. hdMoonray's own frame-buffer receiver already counts image-carrying messages (`getFbActivityCounter()`, bumped only when an image arrives), and this milestone exposes it as a render stat so Natron triggers on a real image counter and the colour compare goes away. Origin: inbox change-request 2026-12-03T10:00 from the M725 - MoonRay Progressive Frame Count review (round 1).

## Scope

**In:**
- The hdMoonray fork (`charlesangus/hdMoonray`, branch `natron/v2026.29.1`, local clone `build/forks/hdMoonray`) stores `mFbReceiver->getFbActivityCounter()` in `ArrasRenderer::messageHandler` next to `mProgress` (`plugin/hd_moonray/ArrasRenderer.cc` ~184), adds `Renderer::getImageCount()` (`lib/hydramoonray/Renderer.h` ~49, pure virtual; `ArrasRenderer` returns the stored count; `NullRenderer.h` ~24 returns 0; `plugin/hd_moonray_debug/RndrRenderer` returns 0) and reports `stats["imageCount"]` in `RenderDelegate::GetRenderStats` (`lib/hydramoonray/RenderDelegate.cc` ~219).
- `Engine/Nodes/Scene/HydraRenderImpl.cpp` triggers a MoonRay publish on a changed `imageCount` instead of a changed `totalClockTime`, and the colour compare (`sameColour`, `unlessSameAs`, `moonRayArrivalOf`, `lastArrival`/`arrived`) is removed.
- The fork commit, pushed to the fork's `natron/v2026.29.1` branch, and the pin bump (super-repo gitlink, then `NATRON_MOONRAY_COMMIT` in `tools/ci/local/Dockerfile`).

**Out:**
- Changing `percentDone`-based sample counting (`moonRaySamplesOf`, `moonRayPercentOf`) or the stall watch (`ProgressStall`, keyed on a stats read that holds still): they keep reading what they read.
- The MoonRay stall-remake test flake: a separate milestone.
- Showing render-time shading errors on the warning: M763 - MoonRay Shading Errors Reach Warning (it also moves the pin; see Decisions).

**Edge cases:**
- The stats are filled only while the frame is incomplete (`!mRenderer->isFrameComplete()`): `imageCount` is absent once the final frame has arrived. Natron already finishes through `IsConverged()` / `finished`, so the last image must still publish: treat a missing `imageCount` after a published count as "no change" and let the `finished` path (or `shows`) publish the final frame, as the converged path does today. Test the last-image case explicitly.
- Before any image, `mProgress` is -1 and the counter is 0: the first image moves it from 0.
- A session remade mid-render restarts the counter at 0: compare for inequality with the last seen value, never for greater-than, and reset the last seen value with the engine.
- A message of statistics alone must not publish (no colour read happens now, so the counter alone must be what filters it).

**Assumptions:**
- `getFbActivityCounter()` is bumped only by image-carrying messages (`ClientReceiverFb.cc` ~641 in the fork's arras dependency), as the inbox entry states; P1.T1 confirms it from the source in the fork's pinned `mcrt_dataio`.
- Natron's tests that need MoonRay return early when it is unavailable, as the existing MoonRay tests do, and a build with the pinned install runs them.

## Decisions

- 2026-12-04 — The pin bump of this milestone and M763's are separate commits on the same fork branch: whichever lands second bases its super-repo bump on the first's. The fork branches are append-only (never force-push or rebase), per `tools/ci/local/README.md`.

## Phase 755.1: The counter in the fork

- [ ] M755.P1.T1 — Expose the image counter through hdMoonray's render stats
  - files: `build/forks/hdMoonray/plugin/hd_moonray/ArrasRenderer.h` (~88) and `.cc` (~184, messageHandler), `lib/hydramoonray/Renderer.h` (~49), `lib/hydramoonray/NullRenderer.h` (~24), `plugin/hd_moonray_debug/RndrRenderer.h/.cc` (~31 / ~259), `lib/hydramoonray/RenderDelegate.cc` (~219)
  - approach: in the fork's checkout on branch `natron/v2026.29.1` (create it from `origin/natron/v2026.29.1`; the local clone's current branch `natron/m345-volumes` is not the pin branch, check what the pin commit is first with `git -C build/forks/hdMoonray log origin/natron/v2026.29.1 -1`). Add `unsigned mImageCount{0}` to `ArrasRenderer` beside `mProgress`; set it under the existing `mMutex` in `messageHandler` right after `mProgress = mFbReceiver->getProgress();`, and reset to 0 wherever `mProgress = -1` is reset (~112, ~147). Add `virtual unsigned getImageCount() const = 0;` to `Renderer`, implemented in `ArrasRenderer` (returns the stored value; `getProgress` reads the same way without a lock, follow that), `NullRenderer` (0) and the debug `RndrRenderer` (0). In `GetRenderStats` add `static const pxr::TfToken imageCount("imageCount"); stats[imageCount] = int(mRenderer->getImageCount());` inside the existing incomplete-frame branch. Never mention other applications by name in comments. Commit on the fork branch and push it (new commit on top; never rebase or force-push).
  - verify: the fork builds with the container's MoonRay recipe (`tools/ci/local/build-moonray.sh` against the new commit, run by the gate in P2) ; locally, `grep -n "imageCount" build/forks/hdMoonray/lib/hydramoonray/RenderDelegate.cc` shows the stat and `git -C build/forks/hdMoonray log -1 --format=%H origin/natron/v2026.29.1` equals the commit recorded in the task notes.
  - size: M

- [ ] M755.P1.T2 — Pin the new hdMoonray commit
  - files: `tools/ci/local/Dockerfile` (`NATRON_MOONRAY_COMMIT`, ~70), `tools/ci/local/README.md` (MoonRay layer, ~100-135, only if the process text changes)
  - approach: follow `tools/ci/local/README.md` "To move the pin": in `charlesangus/openmoonray` branch `natron/v2026.29.1` bump the `moonray/hydra/hdMoonray` gitlink to T1's commit, commit and push (append only), then set `NATRON_MOONRAY_COMMIT` to the new super-repo SHA, a full 40-character SHA. Check that `NATRON_MOONRAY_COMMIT` on main has not moved since this milestone was planned (another milestone, M763, may have moved it): base the bump on the current super-repo tip. The published `natron-dev` image then rebuilds the MoonRay layer; do not pull a new image locally, the gate does it.
  - verify: `git grep -n NATRON_MOONRAY_COMMIT tools/ci/local/Dockerfile` shows a 40-character SHA that `gh api repos/charlesangus/openmoonray/commits/<sha>` resolves, and `gh api repos/charlesangus/openmoonray/contents/moonray/hydra/hdMoonray?ref=<sha> --jq .sha` equals T1's commit.
  - size: M

**Verification gate:** `tools/ci/local/build-moonray.sh` completes in the remote image build with the new pin (the Dockerfile MoonRay layer builds); no ctest yet depends on the counter.

## Phase 755.2: Natron triggers on the counter

- [ ] M755.P2.T1 — Publish a MoonRay pass on a changed imageCount and drop the colour compare
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (`moonRayArrivalOf` ~253, worker loop ~5723 `lastArrival`, ~5833 reset, ~6135 `arrival`, ~6235-6270 `arrived` / `unlessSameAs`, `sameColour` ~5436-5464), `Tests/Scene/ProgressiveRender_Test.cpp` or `Tests/Scene/USDRenderMoonRay_Test.cpp`
  - approach: replace `moonRayArrivalOf` with `moonRayImageCountOf(stats)` reading `stats["imageCount"]` (an int; -1 when absent, using `realStatOf` ~222 or a sibling integer reader). Keep the `lastArrival`-style bookkeeping under the new name: `arrived = count >= 0 && count != lastImageCount`, reset to -1 where `lastArrival` resets (~5833, and when the engine is dropped). Publish on `arrived` exactly as `moonRayArrived` does today, always reading the frame (`readFrame`). Delete `sameColour`, `unlessSameAs`, and the `memcmp` path with its helpers if nothing else uses them (`colourHalvesOf` may be shared: grep first). A final image arriving as the frame completes (stats absent) must still publish through the `finished` path: check the ordering in the loop (`finished` ~6250) and add a test for it. Renders must still cancel fast: no new waits. The comment above `moonRayPercentOf` (~241) stays accurate; update the one on the arrival stat to say it counts images. Never name the stat after another application.
  - verify: a gtest in `Tests/Scene/USDRenderMoonRay_Test.cpp` (returns early when MoonRay is unavailable, as the neighbouring tests do; bundled gtest is old, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`) that renders a small MoonRay scene progressively and checks (a) the engine's render stats carry `imageCount` while incomplete and it increases across passes, (b) every published pass's colour differs from the previous one while not converged (so no statistics-only message published), (c) the final converged frame is published, equal to the one a one-shot render gives (`RerunIsIdentical`-style comparison, ~749). Also `git grep -n "sameColour\|moonRayArrivalOf" -- Engine Tests` returns nothing. Run the existing `ProgressiveRenderTest` MoonRay tests and `USDRenderMoonRayTest.*` to show no regression, repeated `--gtest_repeat=10`, grepping for FAILED.
  - size: L

**Verification gate:** build; ctest `USDRenderMoonRayTest.*`, `ProgressiveRenderTest.*` (MoonRay cases), `MoonRayDelegate.*`, `RenderDelegates.*`, with the new image in the build; a remote PR CI run green (release and debug-assert legs). No GUI check: the viewer shows the same frames, only the trigger changed; the ctest above compares what is published.
