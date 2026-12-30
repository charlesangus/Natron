# M1170 - Set Overlay Key Memo And Cycle Key

> Stub — elaborate at claim.

Blocked on: F58 - Cache Key Correctness landing on main.

**Goal:** stop recomputing a Set input's key for every node below it, and give every member of a cycle one Set-overlay key.

**Context:** deferred from the PR #889 review (F58 - Cache Key Correctness, M940 - Read Stamps In Downstream Cache Keys).
- `Node::getUpstreamKeyOverlays()` / `restrictContextToNode` recompute the Set input's key on every call, with no memo. A safe memo has to be invalidated by file stamp changes as well as the reads generation, so it needs a file-stamp generation from `FileStampRegistry`.
- In a cycle, the overlay key depends on which node it was computed from. That costs cache hits but never gives a wrong result. Fix this first, or the memo stores whichever key it computed first.
- Measure the nested-Set path in hash_bench before and after.
