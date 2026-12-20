# M965 - Cancellable Scene Stage Borrowing

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-20: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Raised in the PR #728 review of M498 - LensDistortion From Scene (natron-executor-4, 2026-12-19). `SceneQueryPool::borrow` (`Engine/Nodes/Scene/SceneQueryPool.h` ~119) takes no cancellation token, so a render that is aborted while a stage is being composed or loaded waits for that to finish. Every scene consumer borrows this way: USDRender, GeoCameraProjection, USDLensDistortion, and LensDistortion with Model Source = Scene. Project rule: renders cancel fast.

Acceptance sketch:
- `borrow` and the stage sync/load beneath it take the render's abort, and an aborted render returns promptly while a large stage is still composing.
- A pool entry left half-built by an abort is not handed to the next borrower as if complete.
- A test aborts a render during a slow stage load and checks that it returns within the cancel bound.
