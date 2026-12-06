# M506 - Deep Expression Chain Crash

NatronRenderer segfaults (exit 139) about 2 s into the first render of `BENCH_TOPO=exprmixed BENCH_N=20000` (`tools/bench/graph_bench.py`, F12 branch; BASELINE.md "exprmixed 20000 crashed"). N=5000 works. `exprmixed` cycles constant/frame/sibling/clamp, so an expression chain is at most about 2 deep. That points to a recursive per-node graph walk (RoD, frames needed, hash, metadata) rather than expression evaluation. Capture the backtrace, then make the offending walk(s) iterative.

## Scope

**In:**
- Backtrace; iterative rewrite of every walk the crash reaches; a small-stack regression test.

**Out:**
- Expression speed (F12 - Expression Speed's other milestones); O(N²) costs that do not crash.

**Edge cases:**
- More than one recursive walk: fix each walk that overflows at the test depth, not only the first frame in the backtrace.

**Assumptions:**
- glibc threads take their default stack from `ulimit -s`, so a smaller stack reproduces the crash at a small N.
- M506 stays standalone and waits for F12 - Expression Speed to land on `main`: the `exprmixed` topology in `tools/bench/graph_bench.py` exists only on `feature/f12-expression-speed`.

## Phase 506.1: Backtrace

- [x] M506.P1.T1 — Capture the crash backtrace at a sane size
  - files: read-only; notes in Decisions
  - approach: in natron-dev (release build), first try `ulimit -s 1024` with `BENCH_TOPO=exprmixed BENCH_N=2000 BENCH_RES=tiny BENCH_FRAMES=1`, then plain `BENCH_TOPO=chain` at the same N to split graph from expression. Run under `gdb -batch -ex run -ex "thread apply all bt 40"`; if gdb fails, use `docker exec -u root --privileged natron-dev eu-stack`. Only go to N=20000 at the default stack if memory allows. Each run stays well under 30 min. Name the recursive function(s) and their file:line.
  - verify: a Decisions entry with the repeating frames, the topology/N/stack that reproduces it, and whether `chain` also crashes
  - size: L

## Phase 506.2: Iterative walks

- [x] M506.P2.T1 — Make the walk(s) P1.T1 named iterative
  - files: per P1.T1 (likely `Engine/EffectInstance*.cpp`, `Engine/Node*.cpp`, `Engine/RenderGraph*`)
  - approach: an explicit stack/worklist with the same visit order and memoisation; results must stay bit-identical.
  - verify: the P1.T1 repro at `ulimit -s 1024` completes; existing ctest passes at the phase build
  - size: L
- [x] M506.P2.T2 — Small-stack deep-chain regression test
  - files: `Tests/` (new `DeepChainRender_Test.cpp`, registered in `Tests/CMakeLists.txt`)
  - approach: build about 3000 Grade nodes, using the `CreateNodeArgsPropNodeInitialName` path to skip auto-naming, each with an `exprmixed`-style expression. Render one tiny frame on a `QThread` with `setStackSize(512 KiB)` and check the pixel value. Old gtest rules (no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`).
  - verify: crashes with P2.T1 reverted (scratch build); passes with it
  - size: M

**Verification gate:** P2.T2 passes; `exprmixed` N=20000 completes on a host with the memory for it (recorded in BASELINE.md); if `Engine/Knob*` was touched, the GUI bench rule; full debug PR CI green.

## Decisions

- 2026-12-05 (P1.T1, natron-executor-4): no Docker or gdb on the executor host, so the backtrace was replaced by an opus static analysis plus a remote small-stack gtest. The render's scheduler thread (`GenericSchedulerThread`, `FrameFallbackWorker`) is a plain `QThread` on the default 8 MiB stack; only `QThreadPool::globalInstance()` gets 64 MiB (`Engine/AppManager.cpp:763`). `runWriterView` runs on the scheduler thread and reaches three per-node recursive walks before the pool: (1) `getAllUpstreamNodesRecursiveWithDependencies_internal` (`Engine/ParallelRenderArgs.cpp:2104`), about 200 B per node; (2) `isFrameVaryingOrAnimated_impl` (`Engine/EffectInstance.cpp:7870`), mostly a `chain` risk; (3) the cold writer RoD query at `Engine/OutputSchedulerThread.cpp:2281`, `getRegionOfDefinition_public` ↔ `getRegionOfDefinition`, about 2 kB per node, the top candidate. None is expression-specific, so `chain` at 20000 is expected to crash too. Fix: warm RoD upstream-first before :2281 (depth 1 per call, same cache key) and make walks 1 and 2 iterative with the same visit order and memo contents. The regression test runs each step on a 1 MiB `QThread` with its own `sigaltstack`, one TEST per step, so a crash names the walk.
- 2026-12-05 (gate g1, natron-executor-4): run 47523070373 on 545cc78e45 passed DeepChainRenderArgs and DeepChainWriterRender but both DeepChainRegionOfDefinition tests segfaulted: a direct cold `getRegionOfDefinition_public` recursed (`EffectInstance.cpp` ~5879 → `StagedImageEffect::getRegionOfDefinition` ~575 → `EffectInstance::getRegionOfDefinition` ~2587) because the warm-up lived only in `DefaultScheduler::runWriterView`. 8a39ec6905 moves an upstream-first, RoD-only warm into `getRegionOfDefinition_public` on a cache miss (thread-local re-entry guard, stops at the first failed RoD). Known remaining depth: runs of consecutive disabled nodes (`preferredInput` branch) still recurse.
- 2026-12-05 (gate g2, natron-executor-4): run 47539561572 on 8a39ec6905: 1259/1259 ctest; DeepChainRenderArgs, DeepChainRegionOfDefinition, DeepChainRegionOfDefinitionNoExpressions and DeepChainWriterRender pass. Main (c8c1825c10) merged as 8209ff35f5; PR #567 opened as a draft. No `Engine/Knob*` change, so no GUI bench.
- 2026-12-05 (review round 1, PR #567, Claude opus — Codex quota exhausted): 1 high, 1 medium, 4 low, 2 nit, all fixed in 76f87c4231. The cold-RoD warm is now a post-order DFS: each upstream node is expanded once and computed after all its inputs. A per-query and per-request-pass failure memo treats empty and failed RoDs as known. The warm is skipped when the direct inputs are already known. New 1 MiB-stack tests cover diamonds, an empty Roto source, a failing source and the writer components query. Gate g3 (run 47557345245): 1263/1263 ctest.
- 2026-12-05 (verification gate, natron-executor-4): `exprmixed` N=20000 completes with the g3 release AppImage on the N100: graph build 319.7 s, frames 25.0, 23.8 and 25.1 s. Recorded in BASELINE.md (abceff33c0).
- 2026-12-05 (shipped, natron-executor-4): PR CI run 47570538045 green; PR #567 squash-merged into main as 1c7b335530.
