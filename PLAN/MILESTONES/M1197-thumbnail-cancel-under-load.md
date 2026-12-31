# M1197 - Thumbnail Cancel Under Load

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).
Blocked on: elaboration at claim time (the claiming PM elaborates it before its first task).

Regression after M1134 - Faster Stills Thumbnails (bbb83d0dc3), filed by natron-executor-8 on 2026-12-31. `ThumbnailRendererFixture.TheChildCancelsTheJobItRendersAndRendersTheNextOne` (`Tests/PhotoThumbnailRenderer_Test.cpp:1391`) failed in a debug remote run on a branch identical to main 46cdb51b66: `cancelMs < PhotoThumbnailRenderer::kCancelTimeoutMs`, 3940 vs 3000 ms. The suite also hit the 300 s ctest timeout on its first pass, and the rerun failed again. Run 52906078543, shard 1 (debug, under `--repeat-test` background load). Evidence: `.local/tmp/flake-evidence/thumbnail-cancel-timeout-2026-12-31.txt` on the natron-executor-8 host.

Goal: find whether the child's cancel of an in-flight render is genuinely slower since M1134 (for example a decode step that no longer checks for cancellation) or the test's bound doesn't hold for a debug build under load, and fix the cause rather than widening the bound. The suite must also finish well inside its ctest timeout.
