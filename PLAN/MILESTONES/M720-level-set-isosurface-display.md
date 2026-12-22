# M720 - Level-Set Isosurface Display

Level-set fields read by USDVolume (and any `UsdVolVolume` whose OpenVDBAsset `fieldClass` is `levelSet`) display in the viewer as an isosurface mesh, using the same mesher, cache and async path F22 - Native VDB adds for native VDB prims. Needs a viewer-side loader for the field's grid (from `filePath` + `fieldName`, honouring time-sampled paths for sequences). Viewer-only; renders unchanged. User decision 2026-12-01: isosurface mesh. The members it builds on are in F22 - Native VDB, so it waits for F22's landing.

## Scope

**In:**
- Viewer display of level-set volumes as an isosurface mesh, including sequences.

**Out:**
- Render delegate output, which is unchanged.
- Fog and other non-level-set fields.

## Phase 720.1: Loader and display

- [x] M720.P1.T1 — Load a level-set field grid for viewer display
  - files: Engine/Nodes/Scene USD volume loader (grep for the existing OpenVDB asset handling used by F1 - VDB Volumes), Tests/Scene
  - approach: Resolve `filePath` and `fieldName` (time-sampled paths per frame) and read the grid for the viewer, only when `fieldClass` is `levelSet`.
  - verify: gtest: a level-set asset resolves to its grid; a fog asset is skipped; a sequence resolves a different file per frame.
  - size: M

- [x] M720.P1.T2 — Mesh and display the level set through the F22 mesher, cache and async path
  - files: the F22 native-VDB display code (grep for the isosurface mesher from M417/M634), viewer scene index code, Tests/Scene
  - approach: Feed the loaded grid to the existing mesher and cache, on the same async path, so it never blocks the UI.
  - verify: gtest: a level-set USDVolume produces a mesh in the viewer scene; a second request hits the cache.
  - size: L

**Verification gate:** a GUI check under Xvfb shows a level-set USDVolume as a surface; the new gtests pass; PR CI green.
- 2026-12-21 — Gate 2 (run 50940740961, efb6de028d): GUI m720_level_set_display 55, f22_sdf_display 29, f22_vdb_sequence 35, usd_volume_node 37; ctest 1513 of 1514, the one failure is USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples (worst 0.125 > 0.01), the flake M958 - MoonRay Deep Fog Test Flakes fixes; not on M720's path. Gate 1's LevelSetDisplayNodeTest abort was the test building a stage with no session layer; the display now also refuses a layer the stage doesn't compose.
- 2026-12-21 — Review round 1 (Codex, PR #757): 6 fixed in d26fc1de9d (field transforms; volume discovery moved to a prepare step under the shared stage lock, no stat under the exclusive lock; stamp-checked reads; each read on its own thread, at most 4 stopped reads running), 1 declined. Gate 3 caught a regression (a stage with no level-set volumes reported pending edits), fixed in 1b0f157722. Gate 4 green except M958's MoonRay fog flake.
- 2026-12-22 — (user) Screenshots approved. PR #757 marked ready for its final PR CI.
- 2026-12-22 — Merged to main as 12e28baab5 (PR #757) after PR CI run 51008314538 (release link OOM twice, green on rerun).
