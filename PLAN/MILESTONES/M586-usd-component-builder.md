# M586 - USD Component Builder

Asset publishing in plain USD. A chain of four nodes turns native or read geometry and a lookdev look into a USD component: `USDComponentGeometry` (optionally several, gathered by `USDComponentGeometryVariants`) → `USDComponentMaterial` (one per material variant) → `USDComponentOutput`. Output is a writer that publishes a folder holding `<name>.usd`, `payload.usdc`, `geo.usdc`, `mtl.usdc`, an optional `extra.usdc`, `thumbnail.png` and, if asked, a `variants/` folder. The root prim has kind `component`, assetInfo, an inherits arc to `/__class__/<name>` and a payload arc to `payload.usdc`; the payload references the material layer above the geometry layer. Part nodes author under a working root `/ASSET`, which Output grafts onto `/<name>` through the arcs. The material layer is an M582 - Look Layers look (`SceneLook::bakeLook` + `remapLook`), inside an `mtl` variant. Output writes through USDWrite's export engine, extracted so referenced stacks get named files. USDReference loads the result and USDVariant switches its variants. M585 - USD Asset Gallery finds these folders by their layout and thumbnail.

Member of F43 - USD Asset Pipeline: branches off and merges into `feature/f43-usd-asset-pipeline` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E27 - Scene Authoring And Lighting.

## Scope

**In:**
- Four nodes in `PLUGIN_GROUP_USD_COMPOSITION`, each with a `.reg.inc`, a doc page in `Engine/Nodes/Scene/docs/` and an icon: `GeoToUSD`/`USDRead` → `USDComponentGeometry` (inputs Render, Proxy, Sim Proxy) → optional `USDComponentGeometryVariants` (variadic, like `USDMerge`) → `USDComponentMaterial` (inputs Scene and Look) → `USDComponentOutput` (inputs Scene, Thumbnail image, Thumbnail Scene). Output is a writer (`isWriter`, `writesFrameRangeAtOnce`); its scene output is the assembled component, so a USDReference Source input can use it in the same graph.
- `SceneLayerEntry` gains a component-part tag (Geometry/Material plus variant set and name), like M448's `context`; Output sorts non-context entries by tag: Geometry → geo, Material → mtl, untagged → extra (the `/ASSET` subtree only).
- Folder: `<Location dir>/<name>.usd`, `payload.usdc`, `geo.usdc`, `mtl.usdc`, `extra.usdc` (only with extra edits), `thumbnail.png`, `textures/` for exported live textures, optional `variants/<name>_<variant>.usd`. File names are knobs; Location defaults to `assets/<name>/<name>.usd`, anchored like USDWrite's File.
- Prims: `/<name>` Xform, `kind=component`; `geo` Scope (or `geo/render`, `geo/proxy`, `geo/simproxy` with purposes); `mtl` Scope. assetInfo (`UsdModelAPI`): name, identifier `./<name>.usd`, version, `payloadAssetDependencies`. Class prim `/__class__/<name>` with an inherits arc (knob). Payload arc to `@./payload.usdc@`; `payload.usdc`'s `/ASSET` references `[extra, mtl, geo]`, strongest first. defaultPrim in every file. `extentsHint` on `/<name>`. Optional Instanceable (off).
- Geometry variants (set `geo`): each Geometry node's Variant Name; a Material node between a Geometry node and the Variants node goes inside that geometry variant. Material variants (set `mtl`), one per Material node, several sets allowed. Default selections on `/<name>` and in each part file.
- Arcs between the component's own files are always relative; `pathMode` applies to outside assets.
- Re-publishing: every layer is built in memory before any file is touched; Output overwrites what it names and deletes only its own stale files; open layers are reloaded.
- Validation live and after writing (reopen the top file).
- Thumbnail (user, 2026-12-06): Thumbnail Mode None / File / Thumbnail Input / Automatic. Automatic renders the just-published component with a camera fitted to its bounds (yaw, pitch, padding), a default dome + key rig (Default Lights knob), an optional Thumbnail Scene input adding a backdrop, lights or a camera (Camera knob to render through one), Renderer (default Natron Utility, CPU, works headless), Resolution, Frame and Background knobs; plus a thumbnail-only "Write Thumbnail" button.
- Loading (user, 2026-12-06): USDReference then USDVariant; Output's docs gain a "Folder layout" section for M585.

**Out:**
- The gallery, catalogue, tags: M585 - USD Asset Gallery.
- Per-variant thumbnails; a built-in ground plane or shadow catcher (wire one into Thumbnail Scene); JPEG thumbnails; viewing through the thumbnail camera.
- Copying external textures into the folder (warned, not done).
- Kinds other than component, nested geometry variant sets, saving the graph as a recipe.
- Variant menus on USDReference (USDVariant does it).

**Edge cases:**
- No Geometry part upstream of Output: node error. Root prims outside `/ASSET`: left out with a warning naming them.
- Model kinds below the root: Enforce Kind Hierarchy (on) authors an empty kind over them; off → warning.
- Duplicate variant names (geometry or material): error naming both nodes; invalid variant names (`SdfSchema::IsValidVariantIdentifier`): error. A default variant that doesn't exist: error.
- A look binding prims the geometry lacks: `checkLook` warns on the Material node. A Look input with no `/ASSET` and no defaultPrim: error.
- Layer file names clashing with each other or the top file, or a Location the input scene reads: error before anything is written.
- Context entries (above a `USDLayerBreak`) are never written.
- Animated geometry: time samples kept and clipped to Frame Range; extents hint is the union over the range; the thumbnail uses the Frame knob.
- Instance proxies in the input are copied as composed prims (instancing lost, warned). Unloaded payloads in a Geometry input: a viewer evaluation copies with the viewer's load set and warns naming the unloaded prims; a write loads everything; the layer is keyed on the load set (as USDBakeLook after M582's review).
- Texture paths anchored absolute at copy and bake, re-relativised by `pathMode`; textures outside the folder listed in a warning.
- Thumbnail: empty or zero-extent bounds → warning, no PNG; tiny or huge assets fit (near/far scale with bounds, nothing capped); bounds and render use render purpose; default variant selections; an unavailable renderer or no GL for Storm → warning; any thumbnail failure → warning and the publish still succeeds; cancel aborts the whole write; a stale `thumbnail.png` this node wrote is removed in None mode; a Thumbnail Scene with a different defaultPrim or up axis keeps the component's.

**Assumptions:**
- Geometry is captured by composed copy; a Geometry node's output stack holds only its own layer.
- Untested: payload arcs to anonymous stacks lay out like references (`inlineAnonymousArcs` handles `SdfPayloadListOp`); `UsdUtilsFlattenLayerStack` keeps variant sets; an empty `kind` clears a model kind; Natron Utility treats an untextured dome light as uniform fill.
- No Natron custom data is written. No backward compatibility.

## Phase 586.1: Foundations

- [x] M586.P1.T1 — Tag stack entries with their component part
  - files: `Engine/Nodes/Scene/ScenePayloadImpl.h`, `Engine/Nodes/Scene/SceneOps.{h,cpp}`, `Tests/Scene/ScenePayload_Test.cpp`
  - approach: Add `SceneComponentPart { enum {None, Geometry, Material} part; std::string variantSet, variantName; }` to `SceneLayerEntry`, kept through `appendEntry`, `mergeStacks` and `reparentRoots` exactly as `context` is, and included in the entry hash.
  - verify: `ScenePayload_Test`: `ComponentPartSurvivesMergeAndReparent`, `ComponentPartChangesHash`.
  - size: M
- [x] M586.P1.T2 — Extract USDWrite's file writing into a shared engine with named stack files
  - files: `Engine/Nodes/Scene/USDWriteFiles.{h,cpp}` (new), `Engine/Nodes/Scene/USDWrite.cpp`, `Engine/Nodes/Scene/USDWriteExportPlan.{h,cpp}`, `Tests/Scene/USDWriteExportPlan_Test.cpp`
  - approach: Move the body of `USDWrite::writeFrameRange` (`USDWrite.cpp` ~1875-2260) into `UsdExport::writeScene(scene, settings, report)` with the live-texture, projection-bake, `rewriteAssetPath`, `clipTimeSamples` and `authorStageMetadata` helpers. Add `ExportSettings::stackPaths` (anonymous layer identifier → file path): a `WrittenStack` whose source is in it is written there instead of `_layerN`, arcs to it are always relative, it joins `keep`; a stack path colliding with the output or a file the scene reads is an `ExportPlanError`. USDWrite then calls the engine.
  - verify: every `USDWrite_Test`/`USDWriteExportPlan_Test` unchanged and green; new `NamedStackPathsReplaceLayerSidecars`, `NamedStackPathCollisionIsError`, `NamedStackArcsStayRelativeInAbsoluteMode`.
  - size: L
- [x] M586.P1.T3 — `SceneComponent` library: capture, variants and assembly
  - files: `Engine/Nodes/Scene/SceneComponent.{h,cpp}`, `Tests/Scene/SceneComponent_Test.cpp`
  - approach: `copyComposedRoots(stage, scope, layer)` (reusing the `SceneLook::bakeLookInto` composed copy); `authorVariant(layer, prim, set, name, src, srcPath)` with `SdfCopySpec` into `prim.AppendVariantSelection(set, name)`; `flattenEntries(entries)` with `UsdUtilsFlattenLayerStack`; `assembleComponent(parts, opts) → {top, payload, geo, mtl, extra}` authoring `UsdModelAPI::SetKind(component)`, asset name/identifier/version, class prim + `GetInheritsList().Prepend`, payload arc, prepended references `[extra, mtl, geo]`, defaultPrims, `SetVariantSelection` defaults, `UsdGeomModelAPI::SetExtentsHint` (from `UsdGeomBBoxCache`) and `SetInstanceable`; `validateComponent` returning the Edge-case findings.
  - verify: `SceneComponent_Test`: `AssembleAuthorsKindAssetInfoClassAndPayload`, `MaterialLayerStrongerThanGeometry`, `VariantCopyKeepsNestedMaterialVariants`, `DefaultSelectionsOnRootAndParts`, `ExtentsHintWithPayloadUnloaded`, `ValidateReportsKindsBelowRootAndMissingDefaults`.
  - size: L

## Phase 586.2: Nodes

- [x] M586.P2.T1 — `USDComponentGeometry` node
  - files: `Engine/Nodes/Scene/USDComponentGeometry.{h,cpp,reg.inc}`, `Engine/Nodes/Scene/docs/USDComponentGeometry.md`, `Gui/Resources/Images/NativeNodes/USDComponentGeometry.png`, `Tests/Scene/USDComponentGeometry_Test.cpp`
  - approach: `NativeEffectBase` with optional scene inputs Render, Proxy, Sim Proxy; emits a fresh single-layer stack (`emitSceneLayer` keyed on input hashes) with `/ASSET` Xform → `geo` Scope (or purpose scopes) via `copyComposedRoots`, tagged Geometry. Knobs: `variantName` "Variant Name" (follows the node name, `followSceneNodeRename`), `enforceKindHierarchy` "Enforce Kind Hierarchy" (on).
  - verify: `USDComponentGeometry_Test`: `GeoToUSDGridLandsUnderAssetGeo`, `ProxyInputSplitsPurposes`, `GroupsBecomeSubsetsUnderAsset`, `KindsBelowRootCleared`.
  - size: M
- [x] M586.P2.T2 — `USDComponentGeometryVariants` node
  - files: `Engine/Nodes/Scene/USDComponentGeometryVariants.{h,cpp,reg.inc}`, `Engine/Nodes/Scene/docs/USDComponentGeometryVariants.md`, `Gui/Resources/Images/NativeNodes/USDComponentGeometryVariants.png`, `Tests/Scene/USDComponentGeometryVariants_Test.cpp`
  - approach: Variadic scene inputs (`InputRole::Variadic`, as `USDMerge.h`). Each input's stack is flattened and its `/ASSET` children copied into `/ASSET{<set>=<name>}`, name = its strongest Geometry entry's `variantName` with Prefix; one layer tagged Geometry. Knobs: `variantSet` "Variant Set" (`geo`), `prefix` "Prefix", `workingVariant` "Working Variant" (viewer selection only, never written).
  - verify: `USDComponentGeometryVariants_Test`: `EachInputBecomesAVariant`, `DuplicateNamesError`, `MaterialBetweenGeometryAndVariantsStaysInVariant`.
  - size: M
- [x] M586.P2.T3 — `USDComponentMaterial` node
  - files: `Engine/Nodes/Scene/USDComponentMaterial.{h,cpp,reg.inc}`, `Engine/Nodes/Scene/docs/USDComponentMaterial.md`, `Gui/Resources/Images/NativeNodes/USDComponentMaterial.png`, `Tests/Scene/USDComponentMaterial_Test.cpp`
  - approach: Inputs Scene and Look (optional; wins over File). `SceneLook::bakeLook` on the Look stage at the Source Root (Under Root, scope `mtl`), `remapLook` to `/ASSET` in a scratch layer; with a Variant Name copied into `/ASSET{<set>=<name>}`, else plainly; tagged Material. `checkLook` findings → persistent warning. Never load payloads to read the look (M582 decision). Knobs: `file` "File", `reload` "Reload", `sourceRoot` "Source Root" (blank = `/ASSET`, else the look's defaultPrim), `variantSet` "Variant Set" (`mtl`), `variantName` "Variant Name" (follows the node name).
  - verify: `USDComponentMaterial_Test`: `AssignChainBecomesMaterialVariant`, `LookFileFromBakeLookApplies` (fixture `look-layers-asset.usda`), `TwoNodesTwoVariants`, `MissingPrimsWarn`.
  - size: M
- [x] M586.P2.T4 — `USDComponentOutput` assembly, scene output and validation
  - files: `Engine/Nodes/Scene/USDComponentOutput.{h,cpp,reg.inc}`, `Engine/Nodes/Scene/docs/USDComponentOutput.md`, `Gui/Resources/Images/NativeNodes/USDComponentOutput.png`, `Tests/Scene/USDComponentOutput_Test.cpp`
  - approach: Sort the input's non-context entries by part, `assembleComponent`, emit one top layer whose `dependencies` keep the payload and part layers alive; live `validateComponent` findings as node error or warning. Knobs: `rootPrim` "Root Prim" (follows the node name), `classInherits` "Class Inherits" (on), `instanceable` "Instanceable" (off), `setDefaultVariants` "Set Default Variants", `defaultGeometryVariant` "Default Geometry Variant", `defaultMaterialVariant` "Default Material Variant" (menus via the `SceneMenuRefresh` pattern in `USDVariant.h`), `assetName` "Asset Name", `assetVersion` "Asset Version".
  - verify: `USDComponentOutput_Test`: `OutputComposesComponentUnderRoot`, `UsdReferenceSourceInputReferencesIt`, `NoGeometryIsError`, `ExtraEditsGoToExtraPart`, `ContextLayersExcluded`.
  - size: L
- [x] M586.P2.T5 — `USDComponentOutput` writes the folder
  - files: `Engine/Nodes/Scene/USDComponentOutput.cpp`, `Engine/Nodes/Scene/docs/USDComponentOutput.md` ("Folder layout" section), `Tests/Scene/USDComponentOutput_Test.cpp`
  - approach: In `writeFrameRange`, `UsdExport::writeScene` with `stackPaths` from the layer knobs under Location's directory; then author `payloadAssetDependencies` (`UsdUtilsComputeAllDependencies`), write variant layers (a top file with a selection each), sweep only its own stale files, reload open layers (`SdfLayer::Find` → `Reload`). Knobs: `location` "Location", `payloadLayer` "Payload Layer", `geometryLayer` "Geometry Layer", `materialLayer` "Material Layer", `extraLayer` "Extra Layer", `pathMode` "Path Mode", `frameRange` "Frame Range", `firstFrame` "First Frame", `lastFrame` "Last Frame", `exportLiveTextures` "Export Live Textures", `variantLayers` "Variant Layers", `variantLayersSet` "Variant Layers Set" (`geo`), `variantLayersDirectory` "Variant Layers Directory" (`variants`), `recordDependencies` "Record Dependencies" (on).
  - verify: `USDComponentOutput_Test`: `WritesStandardFolder`, `FolderIsRelocatable`, `RepublishRemovesOnlyOwnStaleFiles`, `RepublishReloadsOpenLayers`, `LocationReadBySceneIsError`, `VariantLayersSelectEachVariant`.
  - size: L
- [x] M586.P2.T6 — Thumbnail Mode with File and Thumbnail Input modes, shared PNG writer
  - files: `Engine/Nodes/Scene/USDComponentOutput.{h,cpp}`, `Engine/Nodes/Scene/ComponentThumbnail.{h,cpp}` (new), `Engine/Nodes/Scene/docs/USDComponentOutput.md`, `Tests/Scene/USDComponentThumbnail_Test.cpp`
  - approach: Knobs `thumbnailMode` "Thumbnail Mode" (None | File | Thumbnail Input | Automatic; Automatic errors "not available yet" until T9), `thumbnailFile` "Thumbnail File", optional image input "Thumbnail". `ComponentThumbnail::writePng(rgba, w, h, premultiplied, project, path, &error)`: unpremultiply, `IoColorSpace::processor(working → defaultOutputSpace(..., eFileColorCategory8Bit))`, write UINT8 top-down with OIIO, tag with `IoColorSpace::fileTag`. File mode: `.png` copied, other formats read with OIIO and converted. Input mode: `LiveTextureStore::prepare(..., aborted)` at the Thumbnail Frame (off the main thread, as USDWrite's live textures) then `writePng`. None removes a stale `thumbnail.png` this node wrote. Any thumbnail failure → persistent warning, publish succeeds; abort still aborts.
  - verify: `USDComponentThumbnail_Test`: File mode `.png` byte-identical and `.exr` converted within 1 LSB; Input mode with a Constant gives the expected 8-bit value; None removes the stale file; a bad path warns and every layer file is still written.
  - size: L
- [x] M586.P2.T7 — Bounds-fitted thumbnail camera
  - files: `Engine/Nodes/Scene/ComponentThumbnail.{h,cpp}`, `Tests/Scene/USDComponentThumbnail_Test.cpp`
  - approach: `fitFrustum(GfRange3d, upAxis, yawDeg, pitchDeg, aspect, fovYDeg, padding) → GfFrustum`: orbit direction from yaw/pitch about Y or Z up; distance solved so all 8 projected corners fall inside the padded frame; near/far from the bounding radius; flat ranges allowed; empty or zero-extent → false.
  - verify: `USDComponentThumbnail_Test`: corners inside the padded frame with at least one touching it, for 1e-4 and 1e6 unit cubes, a 100:1 rod, Y-up vs Z-up, a planar card; empty range → false.
  - size: M
- [x] M586.P2.T8 — Automatic thumbnail scene and knobs
  - files: `Engine/Nodes/Scene/USDComponentOutput.{h,cpp}`, `Engine/Nodes/Scene/ComponentThumbnail.{h,cpp}`, `Tests/Scene/USDComponentThumbnail_Test.cpp`
  - approach: Knobs `thumbnailYaw` "Thumbnail Yaw", `thumbnailPitch` "Thumbnail Pitch", `thumbnailPadding` "Thumbnail Padding", `thumbnailResolution` "Thumbnail Resolution" (512×512), `thumbnailFrame` "Thumbnail Frame" (first frame), `thumbnailCamera` "Thumbnail Camera" (prim path), `thumbnailDefaultLights` "Thumbnail Default Lights" (on), `thumbnailBackground` "Thumbnail Background" (Transparent | Colour) and `thumbnailBackgroundColor` "Thumbnail Background Color"; optional scene input "Thumbnail Scene". Compose: a layer referencing the written `<name>.usd`'s default prim, a rig layer (`UsdLuxDomeLight` + `UsdLuxDistantLight` key) when Default Lights is on, merged with the Thumbnail Scene via `USDMerge::mergeStacks`; `UsdGeomBBoxCache` (render purpose) world bound → T7; a set Camera must pass `renderableCamera`.
  - verify: `USDComponentThumbnail_Test`: composed stage has the component under its default prim, rig lights present or absent per knob, the input's lights and camera present; empty asset → "nothing to frame" warning, no PNG, publish OK; bad Camera path → warning.
  - size: M
- [x] M586.P2.T9 — Render the automatic thumbnail
  - files: `Engine/Nodes/Scene/USDComponentOutput.{h,cpp}`, `Engine/Nodes/Scene/docs/USDComponentOutput.md`, `Tests/Scene/USDComponentThumbnail_Test.cpp`
  - approach: `thumbnailRenderer` "Thumbnail Renderer" menu from `RenderDelegates::list()` (default Natron Utility). `HydraRender::Request{owner, scene, time, frustum | camera, width/height, showRender, renderer, aborted = [this]{ return aborted(); }, threads = getStableNCPUsForEffect(), interactive = false, planes = colour}`; `HydraRender::render` then `release(this)`; background colour composited under alpha before `writePng`; render failure or an unavailable renderer → warning, publish OK.
  - verify: `USDComponentThumbnail_Test`: Natron Utility CPU render of a sphere component → PNG at resolution with centre alpha 255, corner alpha 0, object inside the padding; unavailable renderer → warning and files written; abort mid-render returns quickly with no thumbnail; the Frame knob picks an animated sample.
  - size: L
- [x] M586.P2.T10 — "Write Thumbnail" button
  - files: `Engine/Nodes/Scene/USDComponentOutput.{h,cpp}`, `Tests/Scene/USDComponentThumbnail_Test.cpp`
  - approach: `writeThumbnail` "Write Thumbnail" button runs the T6/T9 path on a worker (as USDWrite's abortable evaluation) against the existing folder; error if `<name>.usd` is missing; a knob change or a second press cancels.
  - verify: `USDComponentThumbnail_Test`: thumbnail-only path rewrites `thumbnail.png` and touches no layer file; missing top file errors.
  - size: M

## Phase 586.3: End to end

- [x] M586.P3.T1 — Publish and load round trip
  - files: `Tests/Scene/ComponentBuilder_Test.cpp`, small `.usda` fixtures under `Tests/fixtures/`
  - approach: Two Geo variants (box and sphere → GeoToUSD → USDComponentGeometry) → Variants → two Material nodes (USDAssignMaterial with MaterialX and UsdPreviewSurface, one with a GeomSubset binding) → Output, Automatic thumbnail on Natron Utility. A second graph: USDReference(file) at `/set/chair_01` → USDVariant `geo`/`mtl` → USDWrite.
  - verify: `ComponentBuilder_Test`: `PublishedComponentLoadsWithVariants` (kind, assetInfo, inherits, payload unloaded or loaded, every binding resolves per variant, thumbnail present), `ClassOverrideReachesInstance`, `RepublishChangesSeenAfterReload`.
  - size: M
- [x] M586.P3.T2 — GUI script
  - files: `Tests/gui/m586_component_builder.py` (shaped like `m582_look_layers.py`)
  - approach: Build the publish graph under Xvfb, read knobs back (labels equal script names), press Render on Output, check the folder and thumbnail, press Write Thumbnail and check the UI stays responsive and a cancel takes effect, then load the component with USDReference + USDVariant and render it.
  - verify: passes in the remote `--gui` gate.
  - size: M

**Verification gate:** full ctest green, including `SceneComponent`, `USDComponentGeometry`, `USDComponentGeometryVariants`, `USDComponentMaterial`, `USDComponentOutput`, `USDComponentThumbnail`, `ComponentBuilder` and the unchanged `USDWrite`/`USDWriteExportPlan` tests; `m586_component_builder.py` passes under `--gui`; screenshots collected at F43 - USD Asset Pipeline's UAT.

## Decisions

- 2026-12-06 — **Thumbnail transparency through the existing transparent-background render setting (user):** the dome fill rendered as an opaque backdrop on Natron Utility; the automatic thumbnail enables the RenderSettings transparent-background setting (as USDRenderSettings authors it) for Transparent and Colour backgrounds, and Natron Utility is fixed to honour it with dome lights present (misses transparent, dome still lights the object).
- 2026-12-06 — **Geometry capture follows the load set (PM, payload rule):** the elaboration had USDComponentGeometry load every payload for the copy; that would load payloads in the viewer without user action. It now uses the evaluation's load set, warns naming unloaded prims, and keys its layer on the load set so a publish captures everything.
- 2026-12-06 — **Go-ahead given (user):** the user asked to pick up F43 - USD Asset Pipeline; M582 - Look Layers is merged into the Feature branch and F27 - USD Layer Authoring has landed.
- 2026-12-06 — **Elaborated at claim (opus consultant):** four nodes on a shared `SceneComponent` library, matching the reference component builder; Output writes through USDWrite's export engine, extracted into `UsdExport::writeScene` with named stack files.
- 2026-12-06 — **Output writes the folder (user):** chosen over USDWrite writing it (two nodes, folder rules in USDWrite) and both (two publish paths).
- 2026-12-06 — **Thumbnail: image input or file AND an automatic render with a configurable scene (user):** Automatic renders the published component with a fitted camera, default rig and an optional Thumbnail Scene input, on Natron Utility by default so it works headless. Defaults (PM): a thumbnail failure only warns and the publish succeeds; per-variant thumbnails are out.
- 2026-12-06 — **Variants are picked on load with USDReference + USDVariant (user):** no variant menus on USDReference.
- 2026-12-06 — **Review round 1 (Claude, Codex out of quota):** 8 findings; 6 fixed in 417ff855c8 (post-write validation reopens the top file, `textures/`, Automatic thumbnail default, cancel during the thumbnail aborts the write, warning text, bounded caches). Declined: None mode removing `thumbnail.png` (a file Output names in its own folder). Deferred to the inbox: the working-variant selection layer written by a plain USDWrite.
