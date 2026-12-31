# M1199 - Stack Analyzer Skips Blocked Threads

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).
Blocked on: elaboration at claim time (the claiming PM elaborates it before its first task).

Found by M663 - Roto Still Frame And Edit Speed (2026-12-31). `tools/bench/analyze_stacks.py` counts threads blocked in `pthread_cond_wait` and TBB `binary_semaphore::P` (idle workers) as busy, so its buckets were badly skewed (a "Read/plate" bucket at 96-98% when the real share was ~19%); the profile had to be re-ranked by hand (`.local/tmp/m663-p2t1/` on natron-executor-3's host).

Goal: classify a sample as idle when its top frames are a wait primitive (pthread cond/mutex waits, futex, TBB semaphores and arena sleep, `__poll`/`epoll_wait` on non-main threads), report idle separately, and rank busy buckets over busy samples only. Add a self-test with captured stacks.
