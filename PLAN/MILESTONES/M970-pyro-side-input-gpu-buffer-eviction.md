# M970 - Pyro Side-Input GPU Buffer Eviction

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-20: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Deferred from the M882 - Pyro Microsolver Interface review (PR #734, natron-executor-8, 2026-12-19). The GPU memory pool cannot evict cached pyro side-input buffers today, because the GPU field type cannot mark its buffers evictable. Let the pool evict them and re-upload them later, while protecting buffers that a running solve is using. Also, the side-input cache holds no reference to a GpuRuntime, so each runtime must outlive the cache (documented in `PyroSideInputCache.h`). Revisit that if runtimes can be torn down while a solver lives.

Acceptance sketch:
- Under GPU memory pressure, cached side-input buffers are evicted and re-uploaded on next use, and a solve in progress never loses a buffer it is using.
- Tearing down a GpuRuntime while a solver lives either cannot happen, or leaves the cache safe, with a test.
