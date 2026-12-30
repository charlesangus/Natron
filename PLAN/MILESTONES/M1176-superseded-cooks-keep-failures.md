# M1176 - Superseded Cooks Keep Failures

Keep a curve node's failure on record when the cook that would confirm it is cancelled. A curve node whose own expression changes between valid and invalid while it cooks marks itself, so its next state replaces the running cook. That cook then ends as cancelled and its error is never counted, so the state may never reach the two failures it takes to stand (`kFailuresToStand`), and the node can go on retrying. Found in M1160 - Curve Cook Test Flakes. The code is on F32 - Curve Networks' branch, so this starts once that Feature lands. References are to `feature/f32-channel-networks` on 2026-12-30.

## Scope

**In:**
- A node that keeps flipping between states settles on the failure, with its message shown.

**Out:**
- How user cancels stand (`cancelByUser`): none.
- The restart limit for cooks that succeed (`kMaxRepeatedRestarts`): none.

**Edge cases:**
- A user cancel during such a cook: still a cancel, never a failure.
- An edit that makes the node valid: it cooks at once and the old failure clears.
- A cook stopped partway because it was cancelled: not a failure, since its error only says that it stopped.

**Assumptions:**
- Unverified: the endless retry happens outside the test. The test that showed the symptom was fixed as a test artefact, so T1 reproduces the product case first.

## Phase 1176.1: Fix

- [ ] M1176.P1.T1 — Count failures of superseded cooks
  - files: `Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.cpp` (`runJob` ~220, `noteFailure` ~980, `resolveCurveNetNode` ~1070), `Tests/Network/CurveNetCookScheduler_Test.cpp`
  - approach: write a test in which a node's expression flips validity on every cook, and count the cooks. If it settles without a change, record that and close the milestone. Otherwise, either leave the running cook alone when the state it cooks for has already failed once, or count a real error from a superseded cook against its own key. Prefer whichever leaves `EditCancelsAndLatestWins` untouched, and record the choice.
  - verify: gtest — the flipping node stops cooking within a fixed number of cooks and shows its error; every existing `CurveNetCookSchedulerTest` passes, repeated 50 times under CPU load.
  - size: M

**Verification gate:** the `fast` gate is green and `CurveNetCookScheduler_Test` passes 50 repeats under load.
