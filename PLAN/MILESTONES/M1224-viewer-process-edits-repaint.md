# M1224 - Viewer Process Edits Repaint

After the first edit, editing any node inside an active Viewer Process group (M1017 - Viewer Process Node) no longer repaints the viewer until the viewer's input changes. Cause: the hash-dirty walk stops at a node that is already dirty and not pending; the viewer is registered as an off-graph dependent of the group's Output node, so once the Output is left dirty after a render, later edits inside the group never reach the viewer and it shows its cached frame. Found by M1019 - Native OpenDRT Node's GUI gate and fixed there (80208b7b53); this lands the same fix on main now (user, 2027-01-02) instead of waiting for F64 - Display Rendering And Print.

## Scope

**In:** `Node::getHashDependents` also adds a GroupOutput's off-graph viewers when the walk passes through it (`output->appendOffGraphViewers(dependents)`), and a test in `Tests/ViewerProcess_Test.cpp` that the viewer's own hash moves on a first and a second edit to a node inside the process group.

**Out:** anything ODT-specific.

## Phase 1224.1: Fix

- [x] M1224.P1.T1 — Viewer hash follows edits inside the process group
  - files: Engine/Node.cpp, Tests/ViewerProcess_Test.cpp
  - approach: apply the one-line `getHashDependents` change from 80208b7b53; add a generic test (a Grade or similar inside the group) asserting the viewer's hash changes after the first edit and again after a second edit made once the viewer has hashed the first.
  - verify: `ctest -R ViewerProcess` passes in PR CI; the new test fails without the Node.cpp change.
  - size: M

**Verification gate:** PR CI green.

## Decisions

- 2027-01-02 — Separate PR to main rather than shipping with F64 (user).
- 2027-01-02 — Implemented at 4f5861e5d0 (test compiles in natron-dev); review clean (Claude sonnet); PR #962 ready, PR CI 53239686133.
