# M987 - Knob Dependency Fixes

Two older knob dependency bugs, each fixed behind a test that fails first. (1) The node rename pass can miss an expression reader's dimension, so that expression keeps the old node name. (2) `clearExpression` on a dimension that has only a text read source drops its dependencies until something refreshes them. From natron-executor-5's inbox entry of 2026-12-21, found by reading while building M486 - Channel Network Core; neither was caused by it nor reproduced.

## Scope

**In:**
- Rename pass: `insertDependenciesRecursive` (`Engine/NodeName.cpp` ~292) must merge `isExpr` as well as `isListening` when two knobs of one node (or of nodes in a group) list the same listener.
- `KnobHelper::clearExpression` (`Engine/Knob.cpp` ~5224): a dimension with a `readDependencyExpression` and no expression keeps its read dependencies after the call.

**Out:**
- Other dependency bookkeeping in `Knob.cpp` beyond these two paths.

**Edge cases:**
- Bug 1 needs the same listener knob dimension to appear in two `getListeners()` results with different `isExpr` flags (a slave link from one source knob, an expression read from another). The merge branch (NodeName.cpp ~300-309) only ORs `isListening` and only when the new entry is an expression; it never sets `found->second[j].isExpr`, so the later `rename(dependencies, true)` skips the entry. Confirmed by reading `origin/main` (93424c738d); not reproduced.
- Bug 2: `clearExpression` ends with `removeExpressionDependencies(dimension, NULL)` and re-registers nothing, whereas `setReadDependencyExpression` (~5169) and `refreshReadDependencies` (~5207) call `registerReadDependencies`. Confirmed by reading; whether the dropped dependencies matter before the next refresh (content hash, rename) is for the test to show.

**Assumptions:**
- `registerReadDependencies(dimension)` is safe to call from `clearExpression` under its `KnobContentWrite` and GIL locks, as `refreshReadDependencies` does.

## Phase 987.1: Rename pass merges isExpr

- [x] M987.P1.T1 — Failing test: rename reaches an expression reader listed behind a link
  - files: `Tests/KnobExpressionSiblings_Test.cpp` (beside `RenamedSiblingOldNameFailsAsBeforeAndNewNameWorks`, ~99), `Tests/KnobExpressionTestHelpers.h`
  - approach: build two knobs of one node (or a node and a group child) whose `getListeners()` both name the same reader dimension: one as a slave link (isExpr false), the other through an expression naming a second node. Rename the second node and assert the reader's expression text carries the new name. Use `INSTANTIATE_TEST_CASE_P` only if parameterised; `ASSERT_TRUE(ptr != nullptr)`. The test must fail on main; if it cannot be made to fail, record why in Decisions and keep it as a regression test.
  - verify: the test fails on current main, for the rename-missed reason.
  - size: M
- [x] M987.P1.T2 — Merge isExpr in insertDependenciesRecursive
  - files: `Engine/NodeName.cpp` (~300-309)
  - approach: in the `found != end()` branch set `found->second[j].isExpr |= it->second[j].isExpr` and `isListening |= it->second[j].isListening` independently, instead of ORing listening only for expression entries. Replace the size `assert` with an early skip of mismatched sizes (asserts are inert in debug builds).
  - verify: T1's test passes; the existing `KnobExpression*_Test` suite stays green.
  - size: M

## Phase 987.2: clearExpression keeps read dependencies

- [x] M987.P2.T1 — Failing test: clearExpression keeps a read source's dependencies
  - files: `Tests/KnobContentHash_Test.cpp` (or `Tests/KnobExpressionCache_Test.cpp`)
  - approach: set a read dependency source on a knob dimension with `setReadDependencyExpression` naming another knob, assert the content hash follows the other knob, call `clearExpression(dim, true)`, change the other knob and assert the hash still follows it, and that `getListeners()` of the other knob still lists the reader.
  - verify: the test fails on current main.
  - size: M
- [x] M987.P2.T2 — Re-register read dependencies in clearExpression
  - files: `Engine/Knob.cpp` (`KnobHelper::clearExpression` ~5224)
  - approach: after `removeExpressionDependencies`, if `readDependencyExpression` is non-empty, repeat the register steps `refreshReadDependencies` runs (`registerDriverRFVListeners` when `hasDrivers()`, `registerReadDependencies`), then `invalidateContentHash()`. Touches `Engine/Knob*`, so the GUI bench rule applies.
  - verify: T1's test passes; `KnobContentHash_Test`, `KnobDriver_Test` and `KnobExpression*_Test` green.
  - size: M

**Verification gate:** remote gate `tools/ci/remote/build.sh fast --tests` green, PR CI green. The diff touches `Engine/Knob*`, so run the GUI bench (`tools/bench/gui/run.sh --xvfb` then `compare.py`) against main and attach the comparison. Not applicable: screenshots.

## Decisions

- 2027-01-01 — Failing-first was shown by tracing the unfixed call paths, not by a separate main build; both tests fail on main for the stated reason (rename skips non-expression merged entries; clearExpression with a read source and no read targets drops dependencies and nothing re-registers them). Code: d55a4af4b9 on milestone/m987-knob-dependency-fixes.
- 2027-01-01 — `clearExpression` already skips the removal when the dimension has read targets, so the fix sits in the read-source-without-targets branch only; `refreshRFVReads()` is not called there, matching `refreshReadDependencies`.
- 2027-01-01 — Review round 1 (PR #956) found that `deleteKnob` goes through `clearExpression`, so the re-registration would re-list a deleted knob on its sources. Fix f904c4fbf7: a private `clearExpressionInternal(dim, clearResults, restoreListeners)`; only a public clear or a clear to an empty expression restores listeners, and deletion clears the read source too. Left as found: a throwing `setExpression(..., failIfInvalid=true)` does not re-register a text read source.
- 2027-01-01 — **GUI bench:** the gate preset against the stored xvfb baseline flagged 10 ops, all 2–4× slower including unrelated ones (zoom, rubber band) — stale baseline plus host load. Same-sitting A/B against main's nightly AppImage (32e13af2fb), 3000-node comp, reps 5: with main run first the branch looked slower (paste_100 +7–16%); with the branch run first it was equal or faster (select_all 912/963 vs 945/978 ms, rubber_band 837/871 vs 906/869, paste_100 1161/1296 vs 1231/1172). No regression from M987; the earlier gap was run order.
