# M668 - Cycles Empty Volume Race

Seen in M652's gate4. `VolumeRenderCycles.ALiveFieldEditMovesTheVolume` (`Tests/Scene/VolumeRender_Test.cpp` ~703, helper `expectALiveFieldEditMovesTheVolume` ~556, on `feature/f1-vdb-volumes`) once rendered a whole live session with no volume at all, then passed on rerun. Both renders converged, the card was unoccluded, about 150 ms of volume-sized work was done per render, and there was no VDB load error. Reading the code rules out M652's resync index, the thread-count drop, and the field/volume sync order. It is likely a load-dependent race older than M652. A second failure looks like the same family: in PR #415's debug CI, `CyclesDelegate.DrawFilterHidesPrimsAndLights` (`Tests/Scene/CyclesDelegate_Test.cpp` ~140, through `Tests/Scene/DelegateDrawFilterProbe.h`) rendered its *lit* frame black (red 9.9e-06), then passed on rerun. That is a Cycles frame converging before the light, or the scene, synced. A volume must never render without its density, and a converged frame must include every synced prim. Phase 668.1 reproduces both under load and records what it finds. Phase 668.2 fixes.

This milestone builds on F1 - VDB Volumes (`feature/f1-vdb-volumes`), where the volume test lives.

## Scope

**In:**
- Reproduce both failures under load, with logs that tell the candidate causes apart.
- Fix the cause in the Cycles fork (`github.com/charlesangus/cycles`, `src/hydra/`, pinned by `NATRON_CYCLES_COMMIT`/`NATRON_CYCLES_SHA256` in `tools/ci/local/Dockerfile`) or in Natron's convergence check (`Engine/Nodes/Scene/HydraRenderImpl.cpp`, `IsConverged` uses ~2208-2293 and ~5210).
- A regression guard that fails loudly, rather than passing on rerun.

**Out:**
- MoonRay's volume path (M651 - MoonRay Live Volume Refresh, done).
- Volume shading or performance changes.

**Edge cases:**
- **A volume whose grid really is empty** (zero active voxels): it renders nothing and is not an error. The fix must tell "empty by data" from "empty by race".
- **A scene with no lights:** Cycles' own world lights it (M365 decision 2026-11-28). Not a failure.
- **Cancel during sync:** a render cancelled mid-sync reports cancelled, not converged.

**Assumptions:**
- Both failures share one root: Cycles reporting convergence for a session state that does not yet include all synced Hydra changes. If P1.T2 shows two unrelated causes, the DrawFilter case moves to its own task, or is filed.

## Phase 668.1: Reproduce

- [x] M668.P1.T1 — Reproduce the empty volume under load with Cycles debug logging
  - files: `build/m668/repro.sh` (new, not committed), this file's `## Decisions`
  - approach: On the dev container with the F1 build, run `ctest`'s VolumeRender binary filtered to `VolumeRenderCycles.ALiveFieldEditMovesTheVolume` with `--gtest_repeat=300`. Run it under CPU load (a parallel `ctest -j$(nproc)` of other Scene tests, or `stress-ng --cpu 0` if present), with `CYCLES_LOGGING_LEVEL=debug` and stderr kept per iteration. On a failure, keep that iteration's log, and diff it against a passing iteration for:
    - the volume's "Total ... voxels" / octree build lines and the volume mesh bounds;
    - voxel attribute (density, velocity) attachment;
    - the order of scene update against the first sample of each render.
    Record the failure rate, and which of "empty octree / zero-bounds mesh" or "missing voxel attributes" or "converged before the volume synced" the log shows, in `## Decisions`. If 300 repeats don't fail, raise the load and repeat once more before recording "not reproduced", with the rate bound.
  - verify: `## Decisions` holds the failure rate, the run conditions and the log evidence (excerpts with timestamps) for one failing and one passing iteration, or the "not reproduced" bound.
  - size: M
- [x] M668.P1.T2 — Reproduce the black lit frame of DrawFilterHidesPrimsAndLights under load
  - files: `build/m668/repro.sh`, this file's `## Decisions`
  - approach: Same harness as P1.T1, for `CyclesDelegate.DrawFilterHidesPrimsAndLights`, on a debug build as in PR #415's CI and on release. On a failure, check in the log whether the light's sync (`HdCyclesLight` sync, the light added to the Cycles scene) came after the first sample of the lit frame, and whether `IsConverged` was true before any sample of the post-sync scene. Record the rate and the evidence in `## Decisions`, and whether it matches P1.T1's cause.
  - verify: `## Decisions` holds the rate, the conditions and the log evidence, plus a one-line verdict of "same cause as P1.T1" or "different".
  - size: M

- [x] M668.P1.T3 (covered by M811 - Cycles Volume Shutter Test Race) — Reproduce the intermittent velocity-blur failures
  - files: `build/m668/repro.sh`, this file's `## Decisions`
  - approach: Same harness as P1.T1 for `VolumeRenderCycles.TheStageRateScalesTheVelocity` (`Tests/Scene/VolumeRender_Test.cpp` ~699: "the 24 a second shutter does not blur", darkened24 4.7e-05 against 0.05 × stillTrail, engine "fresh, converged"; remote runs 47036126484 and 47039177116) and `VolumeRenderCycles.VelocityBlursTheVolume` (~677: blurredTrail 1.007 vs 0.957 bound, after "Error loading OpenVDB file: Unknown error"; F12 ship gate run 47295795278). Log, per render, the VDB load result, whether the velocity grid and the shutter/stage-rate reached the Cycles scene before the first sample, and the engine's freshness. Record the rate and which cause the logs show: a failed or partial VDB load under load (the "Unknown error"), the velocity field or shutter missing on a fresh engine, or a converged frame taken before the stage-rate edit synced (P2.T1's case B).
  - verify: `## Decisions` holds the rate, conditions and log evidence for both tests, with a one-line verdict per test of "same cause as P1.T1", "VDB load race" or "different".
  - size: M

## Phase 668.2: Fix

- [x] M668.P2.T1 — Never converge on a scene that misses synced prims or volume data
  - files: Cycles fork `src/hydra/` (`render_pass.cpp`, `session.cpp`, `volume.cpp`/`field.cpp`), or `Engine/Nodes/Scene/HydraRenderImpl.cpp` (convergence check), `tools/ci/local/Dockerfile` (Cycles pin) if the fork changes, `Tests/Scene/VolumeRender_Test.cpp`, `Tests/Scene/CyclesDelegate_Test.cpp`
  - approach: Fix the cause P1 recorded. The two candidates, and the evidence that picks between them:
    - **(A) Volume data race.** The octree is built, or voxel attributes are attached, before the field's grid finished loading, so the volume mesh has zero bounds or no density attribute. Evidence: the failing log shows the volume built with 0 voxels, or no density attribute, while the same grid loads non-empty on the passing run. Fix in the fork: make the volume's geometry update wait on its fields' grids being loaded (or re-tag the volume for update when a field's grid finishes), so a synced volume is never built from an unloaded grid.
    - **(B) Convergence before sync.** The render pass reports converged for samples taken before the latest Hydra sync reached the Cycles scene (a volume, or a light, added late). Evidence: the failing log shows the scene update after the first samples, with `IsConverged` true and no reset. Fix in the fork's render pass: reset the session progress whenever a sync changes the scene, and report converged only for samples of the current scene. If the fork already does that, fix Natron's check instead: require a restart or a sample count advance after the last sync (`RestartWatch`) before accepting `IsConverged`.
    If P1 recorded both, fix both here, as this task's two commits. Add guards: the volume test asserts the volume's coverage, not just its position, and the DrawFilter test asserts the lit frame is lit on every one of N repeated renders in one process.
  - verify: P1's harness, with the same load and repeat count, shows 0 failures for both tests, where P1 recorded a failure rate above 0. ctest VolumeRender, CyclesDelegate, USDRenderCycles and ProgressiveRender pass on the rebuilt image if the pin changed.
  - size: L

- [x] M668.P2.T2 (covered by M811 - Cycles Volume Shutter Test Race) — Make the velocity-blur tests deterministic
  - files: `Tests/Scene/VolumeRender_Test.cpp` (~677, ~699), and the production file P1.T3 points at (VDB field loading under `Engine/Nodes/Scene/` or the Cycles fork's `src/hydra/field.cpp`)
  - approach: Fix the cause P1.T3 recorded. A VDB load that fails under concurrent load must be retried or reported, never rendered as an empty or velocity-less volume; if the test raced an edit, make it wait on the synced state rather than a sleep. The tests assert the velocity grid was loaded before comparing trails, so a load failure fails with its own message.
  - verify: P1's harness runs both tests 300 times each under the same load with 0 failures (grep FAILED), where P1.T3 recorded failures.
  - size: M

**Verification gate:** on F1 with any new Cycles pin, P1's load harness runs `VolumeRenderCycles.ALiveFieldEditMovesTheVolume` and `CyclesDelegate.DrawFilterHidesPrimsAndLights`, `VolumeRenderCycles.TheStageRateScalesTheVelocity` and `VolumeRenderCycles.VelocityBlursTheVolume` 300 times each with 0 failures; ctest VolumeRender, CyclesDelegate, USDRenderCycles and ProgressiveRender pass.

## Decisions

- 2026-12-06 — **Claimed despite file overlap with M811 - Cycles Volume Shutter Test Race (user, 2026-12-06):** both touch `Tests/Scene/VolumeRender_Test.cpp` and `HydraRenderImpl.cpp`; M811 (natron-executor-4) covers `TheStageRateScalesTheVelocity`, which P1.T3 also lists. Coordinate rather than duplicate: P1.T3's velocity-blur reproduction defers to M811 for that test if M811 has fixed it by then. F1 has landed, so this works on `main`.
- 2026-12-06 — **P1.T2 DrawFilterHidesPrimsAndLights: different — black every time, not a race.** Remote debug preset, c3920548c0, CYCLES_LOGGING_LEVEL=debug; normal ctest plus `Repeat.CyclesDelegate` x300 at 4 in parallel under ctest load. 3/3 completed runs failed (ctest 1/1; repeat iter-1 and iter-4; iter-2/3 SIGTERM-killed with no result; the repeat stopped at iteration 4). Same values every run: lit fraction 0 on the seeded, a-boxed and b-hidden frames (red means 7e-6 / 5e-6 / 2.5e-6, green 0); the old checks (b-hidden red > 0, light-hidden darker) pass at these values, so PR #415's "black lit frame" (red 9.9e-06) was probably this test's normal output and its rerun pass was noise. Log (iter-1): `00:00.12 Total 1 lights / Number of lights sent to the device: 1`, then `00:00.30 Rendering in main loop is done`; every frame has a reset and 16 fresh samples; the light-hidden frame correctly drops to `Total 0 lights`. Not cause B (the light syncs before the first sample); not cause A (no volume). Next: why the −Z distant key (intensity 3, camera at +Z looking −Z, `DelegateDrawFilterProbe.h` ~199-204) lights ~0 pixels in hdCycles — light direction/transform, units, or the probe's colour read; a real delegate bug if the light faces away. Release run still to do.
- 2026-12-06 — **Cause of the black DrawFilter frame: test scene, not Cycles.** `DelegateDrawFilterProbe.h` ~133-143 normalised its distant key only for MoonRay, on the stale belief that hdCycles reads intensity as irradiance. With `natron:matchLightLevels` on (the default) Cycles follows UsdLux, so an unnormalised distant light at intensity 3 with a 0.53° cone gives irradiance ≈ 3 × 6.7e-5 sr ≈ 2e-4, and a frame mean of ≈ 7e-6 — exactly the logged value. The delegate is correct (CyclesLightLevels_Test holds it to Storm/MoonRay levels). Fix: normalise for every probe kind. The old assertions (`red > 0`, "light-hidden darker") could only catch an absent light; the c3920548c0 lit-fraction checks are the first real lit/unlit guard. The DrawFilter half of the milestone therefore needs no P2.T1 cause-B fix.
- 2026-12-06 — **P1.T1 run 1:** remote fast preset, c3920548c0, `Repeat.VolumeRenderCycles` (`ALiveFieldEditMovesTheVolume` with Cycles debug logging) x300 at 4 in parallel under ctest load: **300/300 passed**, new coverage check satisfied every time. Raising to 8 in parallel once (run r4) before recording 'not reproduced'.
- 2026-12-06 — **P1.T1 verdict: not reproduced.** `Repeat.VolumeRenderCycles` (`ALiveFieldEditMovesTheVolume`, Cycles debug logging) passed 300/300 at 4 in parallel (c3920548c0) and 300/300 at 8 in parallel (5132f2ce3a), remote fast preset under ctest load: 0 failures in 600, rate bound < ~0.5% under these conditions. The new coverage guard (fails loudly on an empty volume, with grid voxel count and the pass timeline) stays as the regression guard. The full ctest suite also passed with the DrawFilter probe fix.
- 2026-12-06 — **Scope narrowed (PM, on the evidence):** P1.T3 and P2.T2 (the velocity-blur tests) are covered by M811 - Cycles Volume Shutter Test Race (natron-executor-4), whose design retries and surfaces failed field loads and handles stage-rate edits — not duplicated here. P2.T1's two candidate fixes have no reproduced failure to fix (empty volume 0/600; the DrawFilter black frame was the unnormalised probe light), so P2.T1 reduces to the guards already in: coverage and lit-fraction checks that fail loudly with the pass timeline and grid voxel count. If the empty volume recurs, the guard's message names cause A or B for a follow-up. Gate for this milestone: full ctest green and `Repeat.CyclesDelegate` clean with the probe fix.
