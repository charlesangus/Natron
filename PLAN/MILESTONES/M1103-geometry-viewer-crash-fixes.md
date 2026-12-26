# M1103 - Geometry Viewer Crash Fixes

Stop the 3D viewer crashing, and drawing nothing or the wrong shading, when it shows geometry read from USD. Two bugs, both reproduced from the user's report on 2026-12-26 with `.local/tantive-iv`, on the F46 - UV Editor AppImage (1282069738):

- **Crash.** Show a `USDRead`, then show a `USDToGeo` of the same prims: Natron aborts with `UsdExpiredPrimAccessError: Used expired 'Mesh' prim`. No normals edit is needed. It happened on both tries.
- **Normals redeclared.** With geometry shown, move `N` to another class (`GeoAttribPromote`, `GeoNormals`): Storm fails to compile the prim's shader ("normals redeclared", "HdGet_normals redefined") and the prim vanishes, or turns black. Through `GeoToUSD` there is no error, but the viewer keeps shading with the old normals.

Repro material, local only: `.local/tmp/tiv-repro/` holds `mini.usdc` (one engine, plain materials), `full.usdc` (the ship, plain materials), and `Tests/gui/tiv_direct.py`, which hits both bugs in one run. Run it from the repo root:

`TIV_ASSET=$PWD/.local/tmp/tiv-repro/mini.usdc TIV_DRAW=4 TIV_ROUTE=geo .local/tmp/tools/gui-local.sh .local/tmp/tiv-repro Tests/gui/tiv_direct.py <AppImage>`

`TIV_DRAW=4` sets `USDRead`'s Initial Draw to Geometry (Load Payloads). With the default, BBox, nothing is meshed and neither bug shows.

## Scope

**In:**
- Switching the viewer between a USD scene and native geometry at the same prim paths, both ways, without a crash.
- Correct shading in Storm after `N` or `widths` changes class or goes away, for geometry shown directly and for USD scenes, in the viewer and in `USDRender` with Storm.
- A USD exception on the viewer's sync worker shown as the viewer's error instead of ending the process.

**Out:**
- All-zero normals from `USDToGeo`: M1104 - USDToGeo Mixed Interpolation.
- Patching OpenUSD itself. USD comes from the published image, so the fix is on our side.
- The "Unsupported color space transform from lin_rec709_scene" warnings the asset's MaterialX materials print.

**Edge cases:**
- Only the values of `N` change (an animated or dragged mesh): dirties stay narrow, so other primvars aren't uploaded again.
- `N` removed with nothing in its place: Storm goes back to normals it computes.
- `N` changes class and back: the first shading returns.
- Curves and points whose `widths` change between constant and per point: same fix, since `widths` has its own dirty bit too.
- Fast switching back and forth while a sync is running.

**Assumptions:**
- The expired prim is read while `GeoDisplay::editGeometry()` commits to the geometry scene index. The backtrace stops at 15 frames, above the caller, so this comes from reading the code. M1103.P1.T1 confirms it.

## Phase 1103.1: Expired prim crash

- [x] M1103.P1.T1 — Send the stage's edits to Hydra before anything reads the merged scene
  - files: `Gui/SceneViewport.cpp` (sync ~7395-7440: `sceneStage->sync(staged)` then `editor->editStage()`; `applyStageEdits` ~3145; the sync worker ~16900-17060), `Gui/GeoDisplay.cpp` (`editGeometry` ~4058, `index->commit`/`update` ~4136), `Gui/SelectionEngine.cpp` (`applyStageEdits` ~271), `Engine/Nodes/Scene/StormVolumeMaterialFilter.cpp` (`GetPrim` ~60 reads material bindings), `Tests/SceneViewport_Test.cpp`
  - approach:
    - Expected cause: the worker edits the stage, which expires the old `Mesh`. It then commits the geometry index, whose notices make the filters read the merged prim at that path. The USD half of that prim still points at the expired mesh, because the stage's edits only reach Hydra at the next render (`applyStageEdits`, added by M879 - Texture Painting UAT Round 2 for the texture streaming).
    - First confirm it: write the failing test below, or raise `NATRON_UNIX_BACKTRACE_STACK_DEPTH` in a scratch build.
    - Then fix the order, so no geometry index notice is sent between a stage edit and its delivery to Hydra. Preferred: `editGeometry()` commits before the stage is synced when the geometry index is taking over, since every USD prim is still valid then. Otherwise hold the commit until the render thread has run `applyStageEdits`. Don't call `applyStageEdits` on the worker: removing prims there frees GL resources with no context current.
    - Keep `beforeAdding`'s rule that isosurface prims leave their paths first.
  - verify: a new `SceneViewportStorm` gtest beside `TheStageEditsReachHydraBeforeTheTextureStreamingReadsTheRows` (~3071) shows a USD mesh with a bound material, then geometry with the same path, then the USD mesh again, five times. It aborts without the fix and passes with it.
  - size: L

- [x] M1103.P1.T2 — Report a USD exception on the sync worker instead of aborting
  - files: `Gui/SceneViewport.cpp` (worker loop ~16694-17060, `discardFailedEngine` ~3128, `setRenderErrorCopy`), `Tests/SceneViewport_Test.cpp`
  - approach: wrap the worker's sync and stage edit in the same `std::exception` / `...` handling the render paths have. On an exception, have the next render discard the engine, since Hydra's state is unknown, publish the message as the viewer's error, and keep the worker running so the next sync recovers. Don't destroy the engine on the worker.
  - verify: a gtest whose stage editor throws once gets the viewer error, the process survives, and the next sync draws the scene and clears the error.
  - size: M

## Phase 1103.2: Stale normals in Storm

- [x] M1103.P2.T1 — Dirty all primvars when normals or widths change class
  - files: new `Engine/Nodes/Scene/StormPrimvarClassFilter.{h,cpp}`, `Engine/CMakeLists.txt`, `Engine/Nodes/Scene/EngineLifecycle.cpp` (~188), new `Tests/Scene/StormPrimvarClassFilter_Test.cpp`, `Tests/CMakeLists.txt`; model: `Engine/Nodes/Scene/StormVolumeMaterialFilter.{h,cpp}` and its test
  - approach:
    - Cause: `primvars/normals` and `primvars/widths` have their own dirty bits, `DirtyNormals` and `DirtyWidths`. When only one is set and an interpolation has no sources left, `HdStCanSkipBARAllocationOrUpdate` (USD `hdSt/primUtils.cpp`) returns early, because it only checks `DirtyPrimvar`. The old `normals` buffer stays bound there, next to the new one at the other interpolation.
    - Add a Storm-only scene index filter. In `_PrimsDirtied`, for an entry that dirties normals or widths but not all primvars, compare that primvar's interpolation (or absence) with the one last seen for the prim. If it changed, or none was seen yet, add `HdPrimvarsSchema::GetDefaultLocator()` to the entry. Otherwise pass it through untouched.
    - Record interpolations only for prims dirtied this way. Forget them on remove and re-add.
    - Register it like `StormVolumeMaterialFilter`, so the viewer and `USDRender` both get it.
  - verify: gtests on a retained scene: normals from faceVarying to vertex, to uniform, to absent and back each send the wider dirty; a change of values alone sends the narrow one from the second time on; removing and re-adding the prim forgets it; widths behave the same.
  - size: M

- [x] M1103.P2.T2 — Prove the shading in Storm and the whole user path
  - files: `Tests/Scene/GeoSceneIndexStorm_Test.cpp` (~372), new `Tests/gui/m1103_geometry_viewer_switch.py`
  - approach:
    - gtest: draw a mesh whose normals change class through `GeoSceneIndex::update()` and compare each image with one from a fresh engine. Do the same with a USD stage.
    - GUI script: build a small USD file with one mesh, faceVarying normals, a `st` primvar, a bound UsdPreviewSurface and one face subset. Then run the steps of `tiv_direct.py`: USDToGeo, each promote class, `N` renamed away, each GeoNormals target, then switches between USDRead and USDToGeo. Set `initialDraw` to 4. Check after each step that the mesh is drawn and not black, and that the log holds no `redeclared`, `redefined` or `Failed verification`.
    - Never commit the Tantive IV asset.
  - verify: both fail on main and pass on the branch; the GUI script passes locally through `gui-local.sh` before the gate.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh release --tests --gui Tests/gui/m1103_geometry_viewer_switch.py` is green, with `--repeat-test` on the new `SceneViewportStorm` test. Then `tiv_direct.py` runs to the end on the gate's AppImage with `mini.usdc`, with no shader errors and exit 0.

## Decisions
- 2026-12-26 — Shipping (user): all four fixes ship as one Feature, F68 - Geometry USD Bridge Fixes, rather than the crash fix going first.
- 2026-12-26 — Started despite sharing Gui/SceneViewport.cpp with M1015 and M787 (doing, other PMs): user accepts rebasing over waiting.
- 2026-12-26 — Implementation (4ac98e6183, uncompiled): both P1.T1 options — editors commit geometry before `sceneStage->sync()` via a new `editSceneIndex()` hook, and edits are held when the stage changed twice without a render; `StormPrimvarClassFilter` also forgets a prim on an all-primvars dirty; CMake globs pick up new files, so no CMakeLists edits.
- 2026-12-26 — Gated together with the other F68 members on a combined f68-integration branch (user: save runner time); each member still merges into the Feature branch by its own PR.
