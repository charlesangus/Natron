# M802 - Native Geometry Viewer Volumes

VDB fog volumes are drawn nowhere while the scene viewer serves geometry through `GeoSceneIndex` under Storm. Since M624 - Native Geometry Viewer Cutover, `GeoDisplay::stagedPayload` (`Gui/GeoDisplay.cpp` ~1945) closes the geometry layer when a scene index serves, so no `UsdVolVolume` is staged, and `servedKind` in `Engine/Nodes/Geometry/GeoSceneIndex.cpp` (~116) has no volume case. Volume guides (`SceneGuides`) and picking (`SceneViewport.cpp` `pickVolume`, ~6233) read only staged `UsdVolVolume` prims, so they break too, and `Tests/gui/f22_sdf_display.py` "fog volume stays a volume" fails on F41 - Native Geometry Scene Index. This milestone makes `GeoSceneIndex` serve Hydra Volume prims plus OpenVDBAsset field prims that point at the VDB files `GeoUsdConvert` already writes, with the transforms and field names the staged path gives, and moves volume guides and volume picking onto the scene index. User decision 2026-12-05: volumes are served natively, not staged. Depends on M625 - Native Geometry Viewer Stage Readers (in progress on the F41 branch), whose guide overlay this builds on.

## Scope

**In:**
- Research of how Storm reads volume and field prims, recorded in `## Decisions` before any design.
- `GeoSceneIndex` serving volume prims and their OpenVDBAsset field prims for VDB partitions (`eGeoUsdPrimVolume`), at the staged path's paths, transforms and field names.
- Volume guides and volume picking sourced from the scene index, with an `HdPrimOriginSchema` carrying the volume's prim path (as d20db17fa9 does for isosurfaces).
- Scene-index change notices when a volume's file, field name or transform changes.

**Out:**
- Level-set volumes drawn as isosurfaces: unchanged (M625 - Native Geometry Viewer Stage Readers and the existing `GeoDisplay` mesher).
- Changing how `GeoUsdConvert` writes volumes to USD for rendering/export.
- Any non-Storm delegate's volume drawing beyond what Hydra prims give it.

**Edge cases:**
- A volume with several grids: the fog grid keeps it a volume (`GeoDisplay.cpp` ~1680); one field prim per grid, named as `volumeFieldToken` / `volumeStoredName` do on the staged path.
- A volume with no authored extent: its guide box comes from the file's grid bounds (`SceneGuides::VolumeFileBounds`), as on the staged path.
- A field whose file resolves to nothing: no field prim; the guide shows nothing rather than a unit box.

**Assumptions:**
- Storm in the pinned USD (v25.08) binds volume fields through `HdVolumeFieldBindingSchema` on the volume prim and reads `HdVolumeFieldSchema` (`filePath`, `fieldName`, `fieldIndex`, `fieldDataType`) on field prims. T1 confirms this; later tasks may need adjusting to its findings.
- Hydra field prim type tokens for OpenVDB assets are `openvdbAsset` and the volume type is `volume`. T1 confirms.

## Phase 802.1: Research

- [x] M802.P1.T1 — Research Storm's volume and field data sources and record findings in Decisions
  - files: `.local/tmp/openusd-v25.08/pxr/imaging/hd/volumeFieldSchema.h`, `volumeFieldBindingSchema.h`, `pxr/imaging/hdSt/volume.cpp`, `field.cpp`, `fieldSubtextureIdentifier.cpp`, the usdImaging volume and field adapters (find them under the same tree, e.g. `usdVolImaging`), `.local/docs/solaris`, `.local/docs/usd`; this file's `## Decisions`
  - approach: read how a Storm volume gets its fields (prim type tokens, the volume's field-binding data source and what it names, the field prim's `volumeField` container, field-index and data-type handling, how HdSt loads the VDB through the file path and subtexture identifier), which dirty locators a volume or field change must send, whether a volume needs a material/volume shader data source, how extent and transform are read, and what the usdImaging adapters emit for a `UsdVolVolume` with `OpenVDBAsset` fields. Check how Solaris documents volume prims against the same. Write the findings, and the data-source shape T2 will build, as dated bullets in `## Decisions`. Write no code.
  - verify: `## Decisions` names the volume and field prim type tokens, every data source each must carry, the binding data source's shape, and the dirty locators; each claim cites a header or source file.
  - size: L

## Phase 802.2: Serve volumes

- [x] M802.P2.T1 — Serve volume and field prims from GeoSceneIndex
  - files: `Engine/Nodes/Geometry/GeoSceneIndex.cpp` (`servedKind` ~116, the partition walks ~1308 and ~1336, the data-source builders near ~526 and ~989), `Engine/Nodes/Geometry/GeoSceneIndex.h`, `Engine/Nodes/Geometry/GeoUsdConvert.cpp` (volume prims ~2096-2132, ~2471-2494, `volumeFieldToken`/`volumeStoredName`)
  - approach: add `eGeoUsdPrimVolume` to `servedKind` and serve, per T1's findings, a volume prim and one field prim per grid at the same paths the staged path gives, with the same transform, field name, field index and file path as `GeoUsdConvert` writes. Take every value from the same converter state the staged prims read so the two paths cannot drift. Send added/removed/dirtied notices on the same triggers other served kinds use. Add `HdPrimOriginSchema` with the volume's path to the volume prim.
  - verify: new cases in `Tests/Scene/GeoSceneIndex_Test.cpp` build a VDB-primitive detail and check the served prim types, field names, file paths, transforms and origin path against `GeoUsdConvert`'s staged prims; `Tests/Scene/GeoSceneIndexParity_Test.cpp` gains a volume case that passes.
  - size: L

- [x] M802.P2.T2 — Draw the served fog volume under Storm
  - files: `Gui/GeoDisplay.cpp` (`stagedPayload` ~1945, the fog-volume handling ~1680-1710), `Tests/Scene/GeoSceneIndexStorm_Test.cpp`
  - approach: keep level-set volumes on the isosurface path and let fog volumes go to the scene index (no staged layer content for them). Add a Storm test that renders the `Tests/fixtures/m417-fog-sphere.vdb` fixture through the scene index and checks the pixels differ from the empty-scene render at the volume's centre.
  - verify: the new Storm test passes; the fog fixture renders non-empty through `GeoSceneIndex`.
  - size: M

## Phase 802.3: Guides and picking

- [x] M802.P3.T1 — Source volume guides from the scene index
  - files: `Gui/SceneGuides.cpp` (`fieldFiles` ~295, `computeVolumeFileBounds` ~348, `VolumeFileBounds` ~364-465, the `UsdVolVolume` kind test ~232), `Gui/SceneGuides.h`, `Gui/GeoDisplay.cpp`, `Tests/GeoDisplayMarkers_Test.cpp`
  - approach: have the M625 - Native Geometry Viewer Stage Readers guide overlay produce an `eGuideKindVolume` guide for each served volume, with the box from the served field files via `VolumeFields::readGridsCached` and the volume's transform, and `HdPrimOriginSchema` giving the volume path so a click selects it. Keep the staged `UsdVolVolume` guide path for volumes that come from the stage (USD file input).
  - verify: `Tests/GeoDisplayMarkers_Test.cpp` gains a case: a served fog volume yields one volume guide with the file's world box and the volume's path; a staged `UsdVolVolume` still yields its guide.
  - size: M

- [x] M802.P3.T2 — Pick served volumes
  - files: `Gui/SceneViewport.cpp` (`pickVolume` ~6233, call sites ~9608 and ~9689, `currentGuides()`)
  - approach: `pickVolume` already ray-tests the guide list through `SceneGuides::hitVolume`; make sure the served volumes' guides from M802.P3.T1 are in the list `currentGuides()` returns while the scene index serves, and that the returned path is the volume's prim path. Change nothing else in picking.
  - verify: a GUI script `Tests/gui/m802_served_volume_pick.py` (model on `Tests/gui/f22_sdf_display.py`) shows a fog VDB under Storm, clicks its centre and checks the selection is the volume's path.
  - size: M

- [x] M802.P3.T3 — Serve fog volumes inside packed prototypes
  - files: `Engine/Nodes/Geometry/GeoSceneIndex.cpp`/`.h` (the prototype and instancer walks from M623 - Native Geometry Scene Index Instancing), `Gui/SceneGuides.cpp`, `Gui/GeoDisplay.cpp`, `Tests/Scene/GeoSceneIndex_Test.cpp`, `Tests/Scene/GeoSceneIndexStorm_Test.cpp`, `Tests/GeoDisplayMarkers_Test.cpp`
  - approach: first check in the USD v25.08 source whether Storm draws volume prims under an instancer (`hdSt/volume.cpp`, `hdSt/instancer.cpp`, the instancing scene indices). If it does, serve the volume and its field prims under the prototype like other prototype prims; if it does not, serve one volume prim per instance (field prims shared per prototype grid) with the instance's composed transform. Record which, with citations, in Decisions. Each instance gets a volume guide with its world box and a primOrigin a click resolves to, matching how picking reports other instanced prims.
  - verify: GeoSceneIndex_Test covers a packed fog volume instanced 3 times (served prims, transforms, field paths); a Storm test draws each instance (pixels at each instance centre differ from empty); GeoDisplayMarkers_Test gets one guide per instance.
  - size: L

## Phase 802.4: Regression

- [x] M802.P4.T1 — Run the VDB GUI scripts under Storm and fix what fails
  - files: `Tests/gui/f22_sdf_display.py` (~204 "fog volume stays a volume"), `Tests/gui/m417_vdb_primitive.py`, `Tests/gui/m418_vdb_conversion.py`, `Tests/gui/m419_vdb_sdf_ops.py`
  - approach: run the four scripts through the remote gate with explicit `--gui` paths. Fix any remaining failure in the volume path; if a script's expectation was written for staged-only volumes, change the expectation only where the user-visible result is the same.
  - verify: all four scripts pass in full on the gate.
  - size: M

**Verification gate:** `f22_sdf_display` passes in full under Storm; `m417_vdb_primitive`, `m418_vdb_conversion`, `m419_vdb_sdf_ops` and the new `m802_served_volume_pick` pass; `GeoSceneIndex_Test`, `GeoSceneIndexParity_Test`, `GeoSceneIndexStorm_Test` and `GeoDisplayMarkers_Test` pass.

## Decisions

- 2026-12-05 — Volumes are served natively by `GeoSceneIndex`, not staged (user): staging a `UsdVolVolume` layer again would undo the M624 - Native Geometry Viewer Cutover, which leaves no staged geometry.
- 2026-12-05 (P1.T1, natron-executor-4, opus implementer; paths under `.local/tmp/openusd-v25.08/pxr/imaging`): the prim types are `volume` and `openvdbAsset` (hd `dataSourceLegacyPrim.cpp:93`, `hdSt/field.cpp:16-24, 95-109`; `HdPrimTypeTokens` has no `openvdbAsset`, so the code uses `TfToken("openvdbAsset")`).
  - The volume prim carries primOrigin, xform, visibility, purpose, extent and `volumeFieldBinding`, a container that maps each field name to an `HdPathDataSource` (`sceneIndexAdapterSceneDelegate.cpp:975-1013`).
  - The field prim carries `volumeField` (filePath, fieldName, fieldIndex, fieldDataType, vectorDataRoleHint; `hd/volumeFieldSchema.h:35-41`). Storm reads fieldIndex as an int (`hdSt/field.cpp:40-86`).
  - Storm's volume box comes from the field textures, falling back to the authored extent (`hdSt/volume.cpp:432, 605-616`). No material is needed, since `StormVolumeDefaultMaterial` binds one.
  - Dirty locators: `volumeFieldBinding` → DirtyVolumeField (`dirtyBitsTranslator.cpp:214, 786-789`) and `volumeField` → DirtyParams (`:455-457, 1184-1185`). Storm passes field changes on to the volume (`hdSt/dependencySceneIndexPlugin.cpp:124-175`).
- 2026-12-05 (P2-P3): the fog-or-isosurface decision is one shared function, `geoVDBVolumeDisplaysAsSurface`, used by both the scene index and the mesher, so each volume is drawn once. Volumes inside packed prototypes and fields whose file doesn't resolve are not served.
  - The guide overlay holds Hydra prims, not guide boxes, so served volume guides come from `SceneGuides::buildServedVolumeGuide`. It reads the field files through `VolumeFields::readGridsCached` and takes the prim's xform and primOrigin path. The guides are exposed by `SceneStageEditor::servedVolumeGuides()` and appended in `currentGuides()`, and `pickVolume` is unchanged.
  - m417, m418 and m419 view volumes through GeoToUSD and a stage, so they don't use the served path.
  - Code da4e277ae5, gate m802-g1 run 47596274277.
- 2026-12-05 — Fog volumes inside packed prototypes are served in this milestone (user), not a follow-up: added M802.P3.T3.
- 2026-12-05 (P3.T3, natron-executor-4): Storm draws volumes under an instancer (`hdSt/volume.cpp:505-512` runs `_UpdateInstancer`; `volume.glslfx:34, 579-590` apply the instance transform; `instancerTopologySchema.cpp:35-58` matches prims by prototype prefix). So volume and field prims are served under the prototype, with fields shared by its instances. `GeoUsdConvert::specOwner(path)` decides servedness from the convert that builds the volume, following nested prototypes. Each instance gets a guide composed as volume xform × instance transforms × instancer xform. All instance guides carry the prototype volume's primOrigin path, which matches picking: GeoSceneIndex serves no instanceLocations (`hdx/pickTask.cpp:1276-1295`). Code a6671bdcb5.
- 2026-12-05: level-set volumes inside packed prototypes drew zero times before M802, because `collectSdfSurfaces` walks only top-level partitions. Volume-only prototypes also had empty stand-in bounds. Both are being fixed in this milestone, following the user's decision to handle instanced volumes here.
- 2026-12-06 (natron-executor-4): gate g2b (run 47599096513) passed all 7 GUI scripts, including `f22_sdf_display`'s fog check. `GeoDisplayMarkersTest` overflowed the stack: inside a nested (prototype) convert, an absolute `path` value such as `/geo/vol` stayed outside the prototype root, so `ensurePrim` walked past `/` forever. Fix (28178ff30e): inside packed geometry every `path` value resolves under its prototype, re-rooted the way `geoUsdPlacedPath` does it, as Houdini treats packed contents. Packed USD primitives inside packed geometry are dropped with a warning, because an over at their source path would overwrite the parent convert's spec. `ensurePrim` stops at the convert's root.
- 2026-12-06 (review round 1, PR #584, Claude opus): 1 major, 4 minor and 1 nit findings, all fixed in f755761c16. Each served volume guide is now one local box, its field files and a shared list of instance matrices. Hidden rows are tested once per distinct path, outlines are built only for selected, shown volumes, and `hitVolume` tests the box against each matrix, so guides stay cheap at 10^5 instances. VDB metadata is read on a reader thread in `GeoDisplay`, where the newest request wins and a generation counter decides what gets published. Until a read lands, the previous box stands in. `resolveConvertPathValue(value, root, nested)` is shared by the build and `ensureVolumeFilesOf`. `ensurePrim` and `addProperty` return a scratch entry outside the convert root. Each field file is resolved once per update. Added tests for re-rooted packed paths, native-instances mode and fog volumes packed two levels deep.
- 2026-12-06 (user): investigate the empty fog in f22_sdf_display before merging. Consultant: a level set that becomes fog at the same path draws nothing in Storm; it regressed with F41's served path (F40 drew it), and M802's guide/pick checks are CPU-side so the gate missed it. Fixing in this milestone with a Storm repro test and fog-pixel GUI checks.
- 2026-12-06 (user): approved the two fog screenshots from gate r3 (run 47712510447); merge into F41 once tests and CI are green. r3 also failed GeoSceneIndexParity.AnAncestorTransformMatchesUsdImaging (after the main/F41 merge resolution in GeoUsdConvert) and the new ALevelSetTurnedFogDrawsAtItsCentre (its readback is all zeros); both are being fixed.
- 2026-12-07 (natron-executor-4): review round 2 (Claude opus; Codex quota spent) gave 3 minor and 4 nit findings, all fixed in 7a9b6437fc. The fog checks now sample with nothing selected, and surface removal returns early without isosurfaces. Gate r5 run 47748587996 passed 9 GUI scripts and ctest. PR CI was green, and PR #584 was merged into F41.
