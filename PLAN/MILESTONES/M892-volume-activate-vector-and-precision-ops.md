# M892 - Volume Activate, Vector And Precision Ops

Size M. Deps: M884.

Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers. Shared design: `PLAN/DECISIONS/2026-12-18-f35-uat-round-1-redesign.md` (supersedes parts of `2026-11-22-vdb-pyro-solver.md`); design calls and full breakdown: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md`.

Covers what remains of PyroPostProcess (`Engine/Geo/Pyro/PyroPost.h:52-90`) with general nodes, then deletes it. It depends on M884 because the solver's Post-Process page used `PyroPost` until then.

## Scope
**In:**
- `VDBActivate`: activate by bounds or reference grid, cull below a threshold, prune.
- `VDBVectorMerge` and `VDBVectorSplit`.
- A half-float option in VDBConvert precision (`VDBConvert.cpp:273-276`).
- Deleting `PyroPostProcess.*`, `PyroPost.*` and `PyroPost_Test`.

**Out:**
- Resample (VDBResample exists), min/max (VDBAnalysis), flame into density (VolumeWrangle), same-name combine (VDBCombine), and add wind (VolumeWrangle).

**Edge cases:**
- Merge with mismatched transforms: resample to the first grid's transform.
- Half precision on a level set: allowed.

## Phase 892.1: Nodes
- [x] M892.P1.T1 — VDBActivate
  - files: `Engine/Nodes/Geometry/VDBActivate.{h,cpp,reg.inc}` (new), docs, `Tests/Native/VDBActivate_Test.cpp` (new)
  - approach:
    - Use OpenVDB `tools::activate`, `deactivate` and `pruneInactive`.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: the culled voxel count matches expectations; bounds mode clips; prune reduces the leaf count.
  - size: M
- [x] M892.P1.T2 — VDBVectorMerge and VDBVectorSplit
  - files: new node files, docs, `Tests/Native/VDBVector_Test.cpp` (new)
  - approach:
    - Convert `<name>.x/y/z` ↔ `<name>`, with a name-pattern knob.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: a split → merge round trip is exact.
  - size: M
- [x] M892.P1.T3 — Half precision and PyroPostProcess removal
  - files: `Engine/Nodes/Geometry/VDBConvert.cpp`, `Engine/Nodes/Pyro/PyroPostProcess.{h,cpp,reg.inc}` (delete), `Engine/Geo/Pyro/PyroPost.{h,cpp}` (delete), `Tests/Native/PyroPost_Test.cpp` (delete), the VDBConvert test, CMake
  - approach:
    - Add a "16" option that writes half storage through the existing VDB file path.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: a written .vdb reports half; the build has no PyroPost references.
  - size: M

**Verification gate:** full ctest green including `VDBActivate_Test`, `VDBVector_Test` and the VDBConvert test.

## Decisions
- 2026-12-23: Implemented in b4efec0cbd on milestone/m892-volume-activate-vector-and-precision-ops.
- Region activation uses a mask grid and `topologyUnion`, not `tools::activate` (which only activates voxels holding a given value); cull runs per leaf (`LeafManager`) and Deactivate Background uses `tools::deactivate`, prune `pruneInactive` (`pruneLevelSet` on SDFs). SDFs and bool grids skip the cull with a note.
- VDBVectorMerge has a Vector Type knob (default Invariant); output is double if any component is double, int if all are int32, else float. Mismatched transforms resample into the `.x` grid.
- VDBConvert precision "16" sits between Same and 32 (enum values shift; no backward compatibility).
- `Tests/gui/m547_pyro_look.py` now uses 16-bit VDBConvert where it used PyroPostProcess; `Tests/gui/f22_vdb_menu.py` VDB_IDS gained the three new nodes.
- 2026-12-23: Review round 1 (Claude opus; Codex exhausted): 1 medium, 9 low, all fixed in b4b4003fd5. The cull's clipToRegion stays serial and the node has no abort check (`apply()` has no abort hook).
- 2026-12-23: Gate 3 (run 51265965594 at b4b4003fd5) failed VDBActivateTest.ClippedSdfInteriorKeepsItsSignThroughThePrune: `pruneLevelSet` after a clip picks each fully inactive node's sign from its first value. 88ecb56295 uses a zero-tolerance `tools::prune` for SDFs instead. GUI m547 96/96 and f22 33/33 passed; gate 4 is ctest only.
- 2026-12-23: Gate 4 (run 51280227783 at 88ecb56295) still failed the inside check: `topologyIntersection` in the region clip erased branches outside the mask, leaving +background. 7efe159a3f clips by deactivating the active voxels outside the mask (`topologyDifference` on a bool copy), keeping each original value. Gate 5 running (ctest only).
- 2026-12-23: Gate 5 green: run 51293328236 at 7efe159a3f, ctest 1576 with no retries.
- 2026-12-23: Merged feature (M889 - Pyro Sharpen And Speed Limit Microsolvers) in 73c139f20d; m881 PYRO_NODES gained PyroSharpen and PyroSpeedLimit. Gate 6 (51310241147) green: 1580 tests (retry-only NatronUtilityRasterPart4, filed), GUI m881 21/21, m547 96/96, f22 33/33. PR #770 ready; PR CI 51355176100.
