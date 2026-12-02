# M706 - Volume Motion Blur Test Determinism

`VolumeRenderCycles.TheStageRateScalesTheVelocity` (`Tests/Scene/VolumeRender_Test.cpp` ~685, from M652 - Cycles Shutter Dirtying Without Emulation) flaked once: `darkened48Same` came out 4.7e-05 against an expected ~0.081, so the "same seconds at 48 fps" render didn't blur at all (M348 - Volume Viewer Support release gate, run 46615902695; passed on rerun). Probably a stale or undirtied Cycles render, or a race in velocity/shutter dirtying. Inbox 2026-12-01T10:30. Make it deterministic; don't loosen the check.

## Scope

**In:**
- Find why one render occasionally comes back unblurred (a render that reads the stage before the rate/velocity edit lands, a cached frame, an engine that misses the shutter dirty) and fix the cause — in the product if it is a real dirtying race, in the test if it is a missing settle (see M697/M700's `settleSceneJobs` pattern).

**Out:**
- Loosening tolerances or retrying.

## Phase 706.1: Fix

- [x] M706.P1.T1 — Make the stage-rate velocity blur render deterministic
  - files: `Tests/Scene/VolumeRender_Test.cpp` (~600–720), the Cycles shutter/velocity dirtying added by M652 (`grep -rn -i shutter Engine/Nodes/Scene` around HydraRenderImpl / USDRender), `settleSceneJobs` in `Tests/Scene/USDRender_Test.cpp`
  - approach: Trace the test's render sequence and every async step between the stage-rate edit and the render (scene jobs, engine rebuild, sample cache). Identify the window where a render can use the pre-edit state and close it. Record the cause in Decisions.
  - verify: `ctest -R VolumeRenderCycles --repeat until-fail:30 -j4` passes in the gate.
  - size: M

## Decisions
- 2026-12-02 (PM, from the implementer's trace) — No code change. The one unblurred frame (run 46615902695) ran on Cycles fork pin 5106cf57, which could report a frame converged on a scene synced before the latest edit (the session absorbed edits without a reset; a cut-short render marked buffers converged; a resync-awaited render converged early). Fork 3d9d10a fixes all three, pinned by F1 (280ff1bd4f) and on main. The test renders through `HydraRender::render` with a fresh engine per render and no scene jobs, so there is nothing to settle. Verified on main c05b14ff95: gate run 46891766446, ctest 1161/1161 and `VolumeRenderCycles` ×30 (4 in parallel) 30/30.
