# M988 - Deep Merge Keeps Largest Object ID

A deep sample that merges three or more samples keeps the object ID of its largest contributor. Low priority (user, 2026-12-22). From natron-executor-5's inbox entry of 2026-12-21, found in the review of M958 - MoonRay Deep Fog Test Flakes (PR #745): the rule in `Engine/DeepCompaction.cpp` (`mergePair`, ~line 85) compares the next sample's visible share with all the coverage merged so far, so visible shares 0.1, 0.18, 0.216 keep the second ID instead of the third. The same rule is repeated in `foldCoincidentPoints` (`Engine/Nodes/Scene/HydraDeepHost.cpp` ~126-140) and in the Utility bins (`Engine/Nodes/Scene/Utility/Kernels/DeepBins.slang`: `mergeAovs`, `mergeBins`, `addAovs` `heavier` flag, ~180-304).

## Scope

**In:**
- Tracking the winning contributor's own share alongside the merge, in `DeepCompaction`, `HydraDeepHost::foldCoincidentPoints` and the Utility bins together, so the kept ID is the contributor with the largest visible share.
- Updating the rule's doc in `Engine/DeepCompaction.h` (~70) and tests.

**Out:**
- Non-id channels (they sum) and the merge order.
- Cycles and MoonRay delegates' own ID handling.

**Edge cases:**
- Ties keep the front sample, as now.
- The compaction API takes a `MutableDeepPixelView`: the per-sample winner share needs scratch the caller supplies (`DeepTidyWorkspace`) rather than a new channel in the image.
- The three sites must agree: a parity test runs the same three-sample pixel through each.

**Assumptions:**
- Confirmed in code (main 93424c738d): `mergePair` computes `backWinsId = (aBack * transmittance) > aFront`, where `aFront` is the whole merged alpha; `foldCoincidentPoints` does the same with `frontAlpha`; existing test `DeepCompactionTest.MergedSampleKeepsTheIdOfTheHigherCoverageContributor` (`Tests/DeepCompaction_Test.cpp` ~428). Unverified: how the Slang bins track the kept ID's share (not read in detail).

## Phase 988.1: Winner share

- [x] M988.P1.T1 — Failing tests: three-way merge keeps the largest ID
  - files: `Tests/DeepCompaction_Test.cpp`, `Tests/Scene/HydraDeepHost_Test.cpp`
  - approach: three coincident samples with visible shares 0.1, 0.18, 0.216 (alphas chosen so the shares come out so after transmittance), each with a distinct ID; compact them (`DeepCompaction::compactPixel`) and fold them through the host's point-folding path; assert the third ID survives. Existing two-sample tests unchanged.
  - verify: the new cases fail on main (second ID kept).
  - size: M
- [x] M988.P1.T2 — Track the winner's share on the CPU
  - files: `Engine/DeepCompaction.h/.cpp` (`mergePair`, `compactSamples`, `tidyAndCompactPixel`), `Engine/Nodes/Scene/HydraDeepHost.cpp` (`foldCoincidentPoints`)
  - approach: keep a per-sample "id share" array in the workspace, initialised to each sample's alpha; on a merge the back sample's visible share is `aBack * transmittance`; it wins if greater than the front's id share, and the merged sample takes the winner's share. Update the header doc to say the largest single contributor.
  - verify: the T1 tests pass; `DeepCompactionTest.*` and `HydraDeepHostTest.*` stay green.
  - size: M
- [x] M988.P1.T3 — Same rule in the Utility bins
  - files: `Engine/Nodes/Scene/Utility/Kernels/DeepBins.slang` (`mergeAovs` ~204, `mergeBins` ~304, `addAovs` ~180), the host code that sizes a bin (`Engine/Nodes/Scene/Utility/UtilityDeepBuffer.cpp`), and the matching CPU reference in the Utility tests
  - approach: add the winner's share to the bin where the id AOVs are kept (a float beside the id), compare against it instead of the whole fragment weight, update the bin layout comment. This is GPU code: lavapipe in CI may not show an ordering fault.
  - verify: a Utility deep test with three coincident objects keeps the largest ID on CPU and GPU (`NatronUtilityGolden` style); goldens unchanged for scenes with one or two contributors.
  - size: L

**Verification gate:** `tools/ci/remote/build.sh fast --tests`, PR CI green; GPU local run of the T3 test. Not applicable: GUI bench.

## Decisions
- T1-T3 in 1ae91c4bfa (milestone/m988-deep-merge-keeps-largest-object-id). Samples whose IDs match bit for bit count as one contributor and add their shares, so many samples of one object are not outvoted by one stray fragment of another; with no IDs the result is bit-identical to the old rule. Shares are not carried between the Hydra fold and later compaction (approximate there). Utility bins gain an IdShare channel.
- 2027-01-01 — The kept ID is the largest among the contributors merged so far, so with several IDs it can still depend on merge order; changing the merge order is Out of scope (review round 1, PR #955). Fixes 360c523b1e.
