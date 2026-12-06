# M808 - Deleted Driver Invalidates Expressions

After `destroyNode` on a driver node that a reader's expression reads (reader `white` = driver `white`), `reader->isExpressionValid(0, &error)` stays true and the reader can keep returning the deleted driver's value. This delivers the fix: deleting a node invalidates every expression that reads it, and the reader falls back to its own value. Found in M507 - Lock-Free Knob Holder Lifetime's gate, where `LifetimeReferenceKeepsDeletedDriverAlive` failed on `readerWhite->isExpressionValid` and the assertion was dropped (its Decisions, 2026-12-05). Suspected cause, from opus code reading and unconfirmed: `Node::deactivate` (`Engine/Node.cpp` ~5750-5800) calls `markMissing` on the reader's expression but keeps the compiled function; while the driver is still activated and its Python variable still exists, the reader's `endChanges(true)` or the reader-from-driver disconnect reads the reader's value, the successful run marks the expression valid again (`Engine/KnobImpl.h` ~654-666), and nothing invalidates it later. Existing tests only check validity after deleting nodes with no connected readers (`Tests/GraphScalingGuiEdits_Test.cpp`).

## Scope

**In:**
- A failing-first gtest: destroy a driver set to 0.25 with a connected reader, assert the reader's expression is invalid and the reader no longer returns 0.25.
- The fix in the deactivate/destroy path so no read after `markMissing` can revalidate the expression.

**Out:**
- The knob holder lifetime reference itself (M507 - Lock-Free Knob Holder Lifetime).
- Deleted-knob listener bookkeeping (M505 - Deleted Knob Listener Dependencies).

**Edge cases:**
- Undo of the deletion: the node returns and its readers' expressions must work again (the `setExpressionMissingNode` revival path).
- Metadata readers (the second loop in `Node::deactivate`) get the same guarantee.
- A reader in a different group than the driver, and a reader that is itself deleted in the same batch.

**Assumptions:**
- M507 - Lock-Free Knob Holder Lifetime merges first; its test file `Tests/ProjectResetListeners_Test.cpp` (branch `origin/milestone/m507-lock-free-knob-holder-lifetime`) has the `ReaderOverDriver` fixture and helpers (`readExpression`, `listens`) this milestone reuses. If it has not merged when this starts, branch from it.
- The suspected cause above is unconfirmed; P1.T2 settles it before the fix.

## Phase 808.1: Reproduce

- [x] M808.P1.T1 — Failing test: a deleted driver leaves the reader's expression valid
  - files: `Tests/ProjectResetListeners_Test.cpp` (or a new `Tests/DeletedDriverExpression_Test.cpp` registered in the test CMake if M507 has not merged), using the `ReaderOverDriver` fixture
  - approach: set the driver's white to 0.25, set the reader's white expression to read it, check the reader returns 0.25, `destroyNode(true, false)` on the driver, then assert `!isExpressionValid(0, &error)` with a non-empty error and `getValue(0) != 0.25` (the reader's own value). Bundled gtest is old: no `GTEST_SKIP`, use `ASSERT_TRUE(ptr != nullptr)`.
  - verify: the test builds and fails today on the validity assertion (record the failing output in the task note); the existing tests in the file still pass
  - size: M

- [x] M808.P1.T2 — Confirm which read revalidates the expression
  - files: read-only: `Engine/Node.cpp` (`deactivate`, ~5700-5810), `Engine/KnobImpl.h` (~640-670), `Engine/Knob.cpp` (`setExpressionMissingNode`, `setExpressionInvalid`, `isExpressionValid` ~4030)
  - approach: consultant traces the order of events inside `deactivate` for the T1 graph (markMissing, `endChanges(true)`, the disconnect, the Python variable removal) and names the read that revalidates, or the real cause if the suspicion is wrong. Temporary logging in a local build is fine but not committed.
  - verify: a Decisions entry naming the revalidating call site and the chosen fix (reorder, a missing-node flag that a successful read cannot clear, or both)
  - size: L

## Phase 808.2: Fix

- [x] M808.P2.T1 — Make a missing driver keep its readers' expressions invalid
  - files: `Engine/Node.cpp` (`deactivate`), `Engine/KnobImpl.h` and/or `Engine/Knob.cpp` as T2 decides
  - approach: per the T2 decision. Whatever the mechanism, a read that succeeds while the driver is going away must not mark an expression valid whose missing-node flag is set; reviving through undo (driver re-activated) still clears it. Also clear the reader's cached expression results so `getValue` falls back to the reader's own value.
  - verify: the P1.T1 test passes; `ctest -R "ProjectResetListeners|GraphScalingGuiEdits"` passes; add an undo case to the test (restore the driver, expression valid and 0.25 again)
  - size: L

- [x] M808.P2.T2 — Metadata-reader and cross-group cases
  - files: `Tests/ProjectResetListeners_Test.cpp`, `Engine/Node.cpp` if a case fails
  - approach: add tests for a metadata reader (second loop of `deactivate`) and for a reader in another group; fix any case that still reads valid with the same mechanism.
  - verify: both tests pass; they fail without the P2.T1 change
  - size: M

**Verification gate:** `ctest -R "ProjectResetListeners|GraphScalingGuiEdits"` passes under `--repeat-test`, the full ctest is green, and PR CI (debug asserts) is green.

## Decisions

- 2026-12-06 — Cause: a read during Node::deactivate (disconnect refresh or endChanges) still resolved the driver, ran the expression and marked it valid, caching the driver's value. Fix: executeExpression refuses to run an expression with a missing-node record; setExpressionMissingNode clears cached results and also records the node on an already-invalid expression; readInvalidExpressionNames indexes knobs by their missing-node names so name-based rechecks revive readers that reach the driver through helpers.
- 2026-12-06 — Merged as PR #575 (7bd16d31b2). Review: 3 fixed.
