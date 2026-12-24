# M963 - Photo Thumbnail Renderer Surfaces Child Errors

The photo thumbnail renderer sends its NatronRenderer child's stdout and stderr to the null device. After F45 - Photo Library's main merge, the child died at startup on a renamed `--setting` (main's knob-label cleanup renamed `noRenderThreads`/`gpuComputeMode`). The only symptom was "failed to start several times in a row", with the cause thrown away, and finding it took a code read. Raised by natron-executor-7, 2026-12-19 (refs F45 - Photo Library).

The code lives on `feature/f45-photo-library`.

## Scope

**In:**
- The child's stderr reaching the job's failure message and the GUI's error log, rate-limited.
- A test that launches the real child with the production arguments.

**Out:**
- Thumbnail rendering itself, and restart policy.

**Edge cases:**
- A child that prints a lot: only a bounded tail is kept, and one log line per worker restart.
- A child that never starts (missing binary): the existing FailedToStart path still reports it.

## Phase 963.1: Keep the child's errors

- [x] M963.P1.T1 — Forward the child's stderr into the failure message and the error log
  - files: `Engine/Photo/PhotoThumbnailRenderer.cpp` (the worker process setup ~805-820, `setStandardErrorFile(QProcess::nullDevice())`, `onWorkerGone`, the "failed to start several times in a row" path)
  - approach: stop discarding stderr. Read it as it arrives (`readyReadStandardError`) into a bounded per-worker tail, for example the last 20 lines. When a worker dies, put the tail into the message `onWorkerGone` reports, and log it once to the GUI's error log, rate-limited to one entry per worker restart. stdout may stay discarded unless the child reports there.
  - verify: a test starts the renderer with a child argument that fails at startup (an unknown `--setting`), and checks that the failure message contains the child's error line.
  - size: M

- [x] M963.P1.T2 — Test the real child with the production arguments
  - files: `Engine/Photo/PhotoThumbnailRenderer.cpp` (factor the argument list ~790-805 into a function the test can call), the photo thumbnail tests on `feature/f45-photo-library` (find them from `PhotoThumbnailRenderer`)
  - approach: build the child's argument list through one function used by both the renderer and a new test. The test launches the real NatronRenderer child with it and checks that it starts and renders one thumbnail. A renamed preference then fails ctest by name, not in the GUI. Bundled old gtest: no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - verify: the test passes. With one `--setting` name temporarily changed to a nonexistent one, it fails and names the setting.
  - size: M

**Verification gate:** a fast gate (`build.sh --tests`) on the F45 branch, green with both new tests.
