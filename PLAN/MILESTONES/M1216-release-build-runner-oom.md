# M1216 - Release Build Runner OOM

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).
Blocked on: elaboration at claim time (measure per-TU peak memory first); no upstream milestone.

## Goal

The hosted runner is never killed for memory during the release build's compile, in PR CI, the remote gates and Nightly.

## Context

- Reported by natron-executor-2 (inbox 2027-01-01T12:20Z). The release build's Engine compile runs `ninja -j4` (`NATRON_BUILD_JOBS: 4` in `.github/workflows/remote-build.yml` and `ci.yml`). Three kills on 2027-01-01, each at a different file:
  - PR CI 53097577937 attempt 1 (job 164423114588): "The hosted runner lost communication with the server" at [1153/3850].
  - Remote gate 53127779323 attempt 1 (job 164517341640): the same message at [1156/3853], on the VectorFollow*/TrackerContextPrivate TUs.
  - Attempt 2 (job 164541438938): exit 137 at [1382/3853], on the Nodes/Geometry/VDB*.cpp TUs.
- The re-run of PR CI 53097577937 passed.
- Options: a lower `NATRON_BUILD_JOBS` for the release preset only, or a ninja job pool (CMake `JOB_POOL_COMPILE`) for the OpenVDB- and Eigen-heavy TUs. Weigh the build-time cost; runner slots are the bottleneck.
- Keep Nightly and release builds in step with PR CI: any ci.yml release-job change is mirrored in the same PR.
