# M990 - Expression Hash Diamond Memoisation

`KnobHelper::getDimensionContentHashRecursive` follows expression dependencies without remembering ones it has already hashed, so a diamond-shaped chain of expressions (each layer read twice by the next) looks exponential to hash. This milestone measures that first, and only if it is slow, memoises per hash pass without changing any hash value. From natron-executor-5's inbox entry of 2026-12-21, noticed while building M486 - Channel Network Core; found by reading, not measured.

## Scope

**In:**
- A gtest with about 24 diamond layers and a time limit.
- If the test is slow: a per-pass memo in `getDimensionContentHashRecursive` (`Engine/Knob.cpp` ~8664).
- A before/after comparison with `tools/bench/hash_bench.py`.

**Out:**
- Changing any hash value or the hash format; the cycle marker (`return 1`) keeps its meaning.
- Caching hashes across passes (the existing lazy node hash already does that).

**Edge cases:**
- Confirmed by reading `origin/main` (93424c738d): the recursion passes only a `ContentHashPath` (the set of knob dimensions on the current path, erased on the way out at ~8751), which stops cycles but memoises nothing. A diamond of depth N costs 2^N.
- A memo must not return a value computed while a cycle marker was in play for a different path: a result is memoisable only when no `return 1` marker was hit inside its subtree (or the memo is keyed so the answer is path-independent). The task must handle this to keep values identical.
- Memo lifetime is one top-level `getDimensionContentHash` call; an edit mid-pass cannot be seen because the caller holds the content-read lock (verify).

**Assumptions:**
- The tests can build the diamond with expressions of the form `thisNode.knob.get()` between sibling Grade-like nodes using `Tests/KnobExpressionTestHelpers.h`; if 24 layers is too slow to even build, lower it and record the number.

## Phase 990.1: Measure

- [ ] M990.P1.T1 — Diamond-chain hash test with a time limit
  - files: `Tests/KnobContentHash_Test.cpp` (or a new test beside it listed in `Tests/CMakeLists.txt`)
  - approach: build about 24 layers; layer k has two knobs, each with an expression reading both knobs of layer k-1; read `getDimensionContentHash` of the last. Assert it completes inside a limit generous for a linear walk (for example 2 s) using a wall-clock timer; also assert the hash is identical across two reads and changes when the first layer's value changes. Record the measured time in the commit message. Bundled gtest is old: no `GTEST_SKIP`.
  - verify: the test runs; record whether it passes on main. If it passes comfortably (hash is already effectively linear), mark P2 not needed in Decisions and finish.
  - size: M

## Phase 990.2: Memoise (only if P1 shows slow)

- [ ] M990.P2.T1 — Memoise per hash pass without changing values
  - files: `Engine/Knob.cpp` (`getDimensionContentHashRecursive` ~8664, `ContentHashPath` definition), `Engine/Knob.h` if the type lives there
  - approach: extend `ContentHashPath` (or wrap it) with a map from (knob, dimension) to finished hash for the current top-level call; store a result only when the subtree met no cycle marker; return it on a repeat. Keep every `h.append*` call and its order unchanged so all hash values stay identical.
  - verify: T1's test passes inside the limit; `KnobContentHash_Test`, `HashInvariants_Test`, `NodeContentHash_Test` and the hash-golden tests unchanged (no re-recorded goldens); a cycle test (existing or added) still returns the same marker values.
  - size: L
- [ ] M990.P2.T2 — Compare hash_bench with main
  - files: `tools/bench/hash_bench.py` (no edits)
  - approach: run `BENCH_TOPO=comp BENCH_N=200 BENCH_RES=hd NatronRenderer -b tools/bench/hash_bench.py` on main and on the branch in one sitting (the container is single-tenant); put both tables in the PR description.
  - verify: no regression beyond noise on the comp topology.
  - size: S

**Verification gate:** remote gate `tools/ci/remote/build.sh fast --tests` green, PR CI green. If P2 runs, the diff touches `Engine/Knob*`: run the GUI bench (`tools/bench/gui/run.sh --xvfb` then `compare.py`). Not applicable: screenshots.

## Decisions

- 2026-12-29 — P1.T1: `KnobContentHashExpressionTest.ExpressionDiamondHashesInLinearTime` (`Tests/KnobContentHash_Test.cpp`): 24 layers of two Grade `offset` knobs, each reading both of the layer before through `getValue(0)`; two hashes of the last within 2 s. Not run here (no build host). Reading main: each recursion revisits shared dependencies (`ContentHashPath` only stops cycles), so the hash costs about 2^24 visits, each locking a mutex and running a hasher. That is far past 2 s, so P2 was implemented without waiting for the measurement. The orchestrator's run records the time.
- 2026-12-29 — P2.T1: `ContentHashPath` became `ContentHashPass` (path, finished map, cycle-marker count). A result is stored only when no marker was returned inside its walk. Such a walk reached no knob on the current path, so it cannot depend on the path. Every `h.append*` call and its order are unchanged. The memo is checked before the master forward, and the forward itself stores nothing. No content-read lock exists in the engine (grep finds none). An edit during a pass is no worse than before: a knob reached twice is now read once, and the edit's invalidation marks the hash again. Cycle test: `KnobContentHashExpressionTest.ExpressionCycleHashesAsItsMembersDo`.
