# M1213 - Cost-Aware Abort Checks In Kernel Loops

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).
Blocked on: elaboration at claim time. M1197 - Thumbnail Cancel Under Load must merge first, because it adds `PassExec::abortCheckLines()`.

Follow-up of M1197 - Thumbnail Cancel Under Load (natron-executor-4, 2027-01-01), from review finding 3 on PR #943. M1197 fixed the fixed 16-line cancel interval in the pass executor's row and LineX loops. These loops still check at a fixed interval, whatever a row or group costs:
- `Engine/Nodes/Image/StagePlan.cpp` ~1487: pixel kernels, including user kernel code, check every 16 rows.
- `Engine/Nodes/Image/ResampleExecutor.cpp` ~658: every 16 rows.
- The LineY paths in `PassExecutor.cpp` check once per 16-column transpose group. One group is 16 × height × taps samples: about 10M for a 301-tap LineY pass on a 2160-row image, about 40× the `kAbortCheckSamples` budget, with no finer check.

Goal: renders in these loops cancel within the same sample budget M1197 set, without slowing cheap passes. Reuse `abortCheckLines()` where it fits; each loop gets a test in the style of M1197's call-site cancel tests (a costly synthetic pass, stop after the first line, assert it stops within a line or two).
