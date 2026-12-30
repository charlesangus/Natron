# M1183 - Release Ctest Summary Arguments

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

`nightly.yml`'s `nightly_gpu_off` job and `release.yml` call `tools/ci/summary.sh ctest default build/release ...`, but `summary.sh ctest` takes `<build-dir> <log-artifact>`. It reads `default` as the build directory, so those job summaries likely print "unknown" counts. Found while reviewing M1180 - Heavy Ctest Tier, whose new heavy-leg summary step uses the correct arguments. Fix both call sites (nightly and release builds stay in sync with PR CI) and confirm a summary on the next nightly.

Blocked on: M1180 - Heavy Ctest Tier merging, since it edits the same nightly.yml jobs.

Acceptance sketch:
- The GPU-off nightly and release job summaries show real pass/fail counts.
