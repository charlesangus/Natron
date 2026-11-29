## Pending

- 2026-11-28 (bosley-executor, seen in M652's gate4): VolumeRenderCycles.ALiveFieldEditMovesTheVolume once rendered a whole live session with no volume at all (both renders converged; card unoccluded; ~150 ms of volume-sized work per render, no VDB load error), then passed on rerun. Code reading rules out M652's resync index, the thread-count drop and field/volume sync order; likely a load-dependent race older than M652 (octree build / voxel attributes / zero-bounds volume mesh). Next: repeat the test under load with --gtest_repeat and CYCLES_LOGGING_LEVEL=debug to tell an empty octree from missing voxel attributes. A volume must never render without its density.
  - Same family, 2026-11-28 (PR #415 debug CI): CyclesDelegate.DrawFilterHidesPrimsAndLights rendered its *lit* frame black (red 9.9e-06), then passed on rerun — a Cycles frame converging before the light (or the scene) synced. Investigate together with the empty-volume race.

### 2026-11-29 — change-request — Layered read breakout script (from M79)
- refs: M79
- from: bosley-executor (user request at M79 UAT)

New milestone, **Layered Read Breakout**: a script (menu action / Python) that takes a Read of a layered document (PSD and the other formats M79 - Layered Document Readers added) and "breaks it out" into one node per layer — each layer read on its own, with its blend mode, opacity, visibility, mask and offset carried onto merge/grade nodes — and re-assembles them in layer order so the rebuilt tree matches the Read's composite. Acceptance: on the M79 fixtures the re-assembled result matches the composite within tolerance; groups/folders become nested assemblies or backdrops; unsupported blend modes or effects are flagged rather than silently dropped. Like Nuke's PSD breakout, but no Nuke references in code or docs.
