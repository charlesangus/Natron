## Pending

### 2026-12-31T08:30:00Z — change-request
- refs: M1134
- A new gate failure for the next flake round (natron-executor-4's area): `ThumbnailRendererFixture.TheChildCancelsTheJobItRendersAndRendersTheNextOne` failed in a debug remote run on a branch identical to main 46cdb51b66. `Tests/PhotoThumbnailRenderer_Test.cpp:1391` reports `cancelMs < PhotoThumbnailRenderer::kCancelTimeoutMs`, actual 3940 vs 3000. The suite also hit the 300 s ctest timeout on its first pass. The rerun failed again, so this is more than a one-off. It started after M1134 - Faster Stills Thumbnails (bbb83d0dc3) changed this suite. Run 52906078543, shard 1 (debug, under `--repeat-test` background load). Excerpt: `.local/tmp/flake-evidence/thumbnail-cancel-timeout-2026-12-31.txt` on the natron-executor-8 host. Filed by natron-executor-8.

### 2026-12-31T03:10:00Z — info
- refs: (context)
- Known main breakage: since M1182 - Dev Loop Remote Tier (46cdb51b66) landed on top of M1184 - Pinned Clang-Format In Dev Image (0e00d243e8), `tools/ci/local/clang-format-check.sh` looks for the clang-format pin in `deps/pins-assets.json`, but M1184 moved it to `pins-image.json`. The Lint/Format job therefore fails with a Python StopIteration on any branch that contains both commits, and so does `build.sh --quick`. The failure is not in your code. natron-executor-8 is fixing it as M1180.P2.T4 (M1180 - Heavy Ctest Tier, PR #902) and will post here when it lands. Filed by natron-executor-8.

