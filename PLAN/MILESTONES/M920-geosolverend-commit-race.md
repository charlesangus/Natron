# M920 - GeoSolverEnd Commit Race

`GeoSolverEnd` has the same commit race PyroSolver had (inbox 2026-12-14T03:10:00Z, follow-up from M841 - Pyro Timeline Cache Display's review, PR #656). In `GeoSolverEnd::renderGeometry` (`Engine/Nodes/Loop/GeoSolverEnd.cpp` ~1037-1070), the `_simCache->insert`, `retainOnly` and `recordOutput` are not synchronised with `resetSimulation` (~504) or `onNodeHashChanged` (~728). A reset or edit landing while a frame finishes can put the old series' frames back in the cache and on the timeline.

PyroSolver's fix (commit 778b5ca392 on `milestone/m841-pyro-timeline-cache-display`) carries over directly: `commitOutput` under a commit mutex, refusing a stale reset generation or node hash. `GeoSolverEnd` is the base of the other loop solvers (for example `ParticleSolverEnd`), so the fix covers them.

## Scope

**In:**
- A `commitOutput(series, resetGeneration, frame, kept, solved, retainOnlySolved)` on `GeoSolverEnd`, replacing `recordOutput` at every call site (~993, ~1000 and the walk loop). It holds a `_commitMutex`, returns false without inserting when `_resetGeneration` differs from the value read at the start of the render, or when the node's hash is known and differs from `series.hash`, or equals the hash held from before a reset.
- `resetSimulation` and `onNodeHashChanged` take the same mutex around the invalidation (`_resetGeneration` bump, `_simCache->clear()`, `retainHash`), recording `_nodeHash`/`_nodeHashKnown` and `_resetFromHash`/`_resetFromHashKnown` as PyroSolver does.
- The walk loop's initial `_simCache->insert(series, from, previous)` (~1037) goes through the same commit.
- The walk returns `eStatusFailed` when a commit is refused, as PyroSolver does.
- A native test through the triangle hook (`geoRenderTestTriangleHook()`, `Tests/GeoRenderTestEffect.h`), as `PyroSolverTest.AResetDuringAFrameKeepsNoFrameOfTheOldSeries` does.

**Out:**
- PyroSolver itself (already fixed).
- The walk mutex, the cook coordination (`_cooks`) and the frame solve: unchanged.

**Edge cases:**
- A reset between reading `_resetGeneration` and the commit: refused. A reset after the commit: the cache is cleared by the reset as usual.
- An edit not yet hashed: left to `onNodeHashChanged`, which drops what this commit inserted.
- A frame shown from the cache (`_simCache->find`) still records its output: the commit with no `solved` frame only sets the output fields, refused the same way.
- Lock order: commit mutex outermost, then `_outputMutex`; `notifyKeptFramesChanged` runs after the mutex is released.

**Assumptions:**
- `GeoSolverEnd.cpp` on main differs from PyroSolver only in names, so the PyroSolver diff (`git show 778b5ca392`) ports with minimal change. P1.T1 reads it first.

## Phase 920.1: Commit under a lock

- [x] M920.P1.T1 — Port the guarded commit to GeoSolverEnd
  - files: `Engine/Nodes/Loop/GeoSolverEnd.{h,cpp}` (`resetSimulation` ~504, `recordOutput` ~455, `onNodeHashChanged` ~728, `renderGeometry` ~940-1070)
  - approach: follow `git show 778b5ca392 -- Engine/Nodes/Pyro/PyroSolver.cpp Engine/Nodes/Pyro/PyroSolver.h`. Read `_resetGeneration` at the top of `renderGeometry` (the walk already tests `_simCache->retainHash` there). Replace the three `recordOutput` calls and the insert/retainOnly pair with `commitOutput`. Subclasses (`ParticleSolverEnd` and any other `GeoSolverEnd` subclass) must keep compiling; `onSimulationReset()` stays called after the lock is released.
  - verify: builds; existing `GeoSolver` and `ParticleSolver` tests pass unchanged.
  - size: M

- [x] M920.P1.T2 — Native test: a reset during a frame keeps no old frame
  - files: `Tests/Native/GeoSolver_Test.cpp`
  - approach: model on `PyroSolverTest.AResetDuringAFrameKeepsNoFrameOfTheOldSeries` (`Tests/Native/PyroSolver_Test.cpp` on `milestone/m841-pyro-timeline-cache-display`). Use the triangle hook to call `resetSimulation()` while the second frame is being solved, pull a later frame with a non-aborting render info, then check `getKeptFrames()` is empty and the cache holds no frame, then pull again and check the frames are solved afresh. Add a second case that edits an upstream knob inside the hook (`onNodeHashChanged` path). The bundled gtest is old: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - verify: both tests fail without P1.T1 (run once against the unfixed code in the PR description) and pass with it.
  - size: M

**Verification gate:**
- A remote build.sh gate passes with `--tests`, covering `ctest -R 'GeoSolver|ParticleSolver|PyroSolver|Loop'`.

## Decisions

- 2026-12-14 — Port PyroSolver's commit-mutex design as is (reviewer finding on PR #656; no further user decision).
- 2027-01-01 — Ported as designed (3a69fcf99e). The walk's start-frame insert goes through `commitOutput` with kept=true, so the start frame is recorded as output until the next frame is solved (the scoped signature has no insert-without-output path).
