# M582 - Look Layers

Lookdev hands its work to lighting as plain USD. `USDBakeLook` gathers what an asset's composed stage holds of its look under a root prim — its material prims with their shader networks, and every binding — and appends that as a layer of its own. A `USDLayerBreak` placed before it marks everything upstream as context, so a USDWrite (with an optional `USDConfigureLayer` save path) writes a file holding only the look; without one, Bake warns that the write will include the upstream stage. `USDApplyLook` applies such a layer, from a file or from its Look input, to another stage, remapping paths from the look's source root to each prim its pattern matches: a remapped copy in its own layer (default), an unchanged sublayer, or a reference arc on each target. It warns about bindings it cannot make resolve. The pxr work sits in a shared `SceneLook` library so M586 - USD Component Builder can reuse it.

Member of F43 - USD Asset Pipeline: branches off and merges into `feature/f43-usd-asset-pipeline` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E27 - Scene Authoring And Lighting.

## Scope

**In:**
- `SceneLook` library (`bakeLook`, `remapLook`, `checkLook`).
- `USDBakeLook`, `USDApplyLook`: `.reg.inc`, doc pages, icons, submenu `PLUGIN_GROUP_USD_MATERIALS`.
- ctest coverage and one Xvfb GUI script.
- "Materials and bindings" means: every `UsdShadeMaterial` subtree under the root, plus any material outside the root that something under the root binds (Shader and NodeGraph prims, inputs/outputs, connections, `info:*` ids; MaterialX and UsdPreviewSurface alike); every `material:binding*` relationship of any purpose with its `bindMaterialAs` strength; the collections collection bindings name (`collection:<n>:includes/excludes/expansionRule/includeRoot`); the `MaterialBindingAPI` and `CollectionAPI:<n>` apiSchemas; bindings on `GeomSubset` prims.

**Out:**
- Component folder, payload, class prim, material variant sets: M586 - USD Component Builder.
- Gallery: M585 - USD Asset Gallery.
- Diffing against an "orig" input; baking non-look attributes (visibility, primvars).
- Bundling textures.
- A named-collection node.

**Edge cases:**
- Material location: Bake's `materialsLocation` — Under Root (default) copies out-of-root materials to `<root>/<materialsScope>/<leaf>`, uniquifying leaf collisions as `<leaf>_1` with a warning naming both sources; Keep Paths leaves them at their own paths (e.g. `/materials/x`).
- Remapping: one longest-prefix map `sourceRoot` → target over prim paths, relationship targets, connections and collection includes/excludes; out-of-root paths stay.
- Layer mode per target: each match gets its own copy of the under-root materials; shared out-of-root materials are copied once; if the stage already defines one, the look's opinions compose over it, with a warning.
- Strength: Layer and Sublayer modes sit at the node's place in the stack (stronger than upstream, weaker than a later USDAssignMaterial); Reference mode prepends an arc, weaker than every local opinion at the target. Every mode warns listing the bindings a stronger opinion overrides.
- Missing target prims: overs are still authored (inert, survive a variant switch), with a warning listing up to `kMaxPathsNamed` paths.
- Instanceable prims: a binding inside an instance is ignored by USD → warning; Layer mode on an instanceable target root warns and points to Reference mode.
- Variants: Bake records the composed current selection; Apply's overs sit outside variant sets.
- Reference mode needs a self-contained look: materials outside `sourceRoot` are a node error.
- Relative texture asset paths are resolved to absolute at bake; USDWrite's `pathMode` re-relativises them.

**Assumptions:**
- Bake writes the look at the asset's own paths, no rebase; sets `defaultPrim` only when the root is root-level. Apply's `sourceRoot` defaults to that `defaultPrim`; none is a node error.
- No Natron custom data is written (`USDWriteTest.ExportsCarryNoNatronCustomData`).
- The copy is read from the composed stage, so references inside materials are baked in.
- pxr APIs named below (`SdfCopySpec` value callback, `GetCollectionBindingRels`, instance-proxy traversal) were not checked against headers at planning; implementers confirm them against the image's pxr.

## Phase 582.1: Look library

- [ ] M582.P1.T1 — `bakeLook`: gather an asset's composed look into a layer
  - files: `Engine/Nodes/Scene/SceneLook.{h,cpp}`, `Tests/Scene/SceneLook_Test.cpp`
  - approach: Walk `UsdPrimRange(root, UsdTraverseInstanceProxies())`. Bindings: properties with the `material:binding` prefix, `UsdShadeMaterialBindingAPI::GetMaterialBindingStrength`, collection binding rels, `UsdCollectionAPI::GetAllCollections`. Materials: author each material subtree as `def` by composed copy (type, apiSchemas, authored metadata, defaults plus time samples, connections, targets); bindings, collections and apiSchemas on `over` specs. Remap with `SdfPath::ReplacePrefix`. Report instance-proxy and unresolved-material findings in a `LookReport`.
  - verify: `SceneLook_Test`: `BakeHoldsOnlyMaterialsAndBindings`, `BakeKeepsPurposesAndStrength`, `BakeCopiesCollectionBindings`, `BakeMovesSharedMaterialsUnderRoot`, `BakeUniquifiesLeafCollisions`, `BakeKeepPathsLeavesSharedScope`.
  - size: L
- [ ] M582.P1.T2 — `remapLook` and `checkLook`
  - files: `Engine/Nodes/Scene/SceneLook.{h,cpp}`, `Tests/Scene/SceneLook_Test.cpp`
  - approach: Per target, `SdfCopySpec(look, sourceRoot, out, target)` with a value callback remapping path-valued fields under the source; a fix-up pass over `SdfRelationshipSpec`/`SdfAttributeSpec` path lists ensures every in-root target is remapped; out-of-root specs copied once. `checkLook(stage, look, map)` uses `ComputeBoundMaterial` per purpose to report missing prims, overridden bindings and instance-blocked prims.
  - verify: `SceneLook_Test`: `RemapMovesTargetsAndCollectionIncludes`, `RemapManyTargetsCopiesPerTarget`, `CheckReportsMissingOverriddenAndInstanced`.
  - size: M

## Phase 582.2: Nodes

- [ ] M582.P2.T1 — `USDBakeLook` node
  - files: `Engine/Nodes/Scene/USDBakeLook.{h,cpp}`, `Engine/Nodes/Scene/USDBakeLook.reg.inc`, `docs/USDBakeLook.md`, `Gui/Resources/Images/NativeNodes/USDBakeLook.png`, `Tests/Scene/USDBakeLook_Test.cpp`
  - approach: `NativeEffectBase` with one Scene input, following `USDAssignMaterial`/`USDLayerBreak`; authors through `SceneLayerMemo::AuthorFunc` and `SceneNodeAuthoring::openLayerStage`. Output is the input with the look layer appended; Bake does NOT mark upstream as context itself (user, 2026-12-06). When no upstream layer is context-marked (no `USDLayerBreak` or equivalent above it), Bake sets a persistent warning saying a write will include the upstream stage and to add a USDLayerBreak before it for a look-only file. Knobs: `rootPrim` "Root Prim" (prim menu), `materialsLocation` "Materials Location" (Under Root | Keep Paths), `materialsScope` "Materials Scope" (default `mtl`), `includeUnboundMaterials` "Include Unbound Materials" (default on).
  - verify: `USDBakeLook_Test`: `BakeThenWriteHoldsOnlyLook` (Read → AssignMaterial ×2, one with a collection → USDLayerBreak → Bake → USDWrite gives a file with no sublayers and only material and binding specs), `BakeWithoutLayerBreakWarns` (no LayerBreak: the warning is set and the write holds the upstream stage too; with a LayerBreak: no warning), `BakeLeavesViewerStageEquivalent`, `BakeInsideConfigureLayerRegion`.
  - size: M
- [ ] M582.P2.T2 — `USDApplyLook` node, Layer and Sublayer modes
  - files: `Engine/Nodes/Scene/USDApplyLook.{h,cpp}`, `Engine/Nodes/Scene/USDApplyLook.reg.inc`, `docs/USDApplyLook.md`, `Gui/Resources/Images/NativeNodes/USDApplyLook.png`, `Tests/Scene/USDApplyLook_Test.cpp`
  - approach: Inputs Scene and Look (optional); the look layer is the Look input's non-context layers flattened, else the file. Knobs: `file` "File", `reload` "Reload", `mode` "Mode" (Layer | Sublayer | Reference, default Layer), `sourceRoot` "Source Root", `primPattern` "Prim Pattern" (PrimSelector `matchPattern`; blank = the source root's own path). Sublayer mode adds an external entry the way USDRead does; root and pattern knobs disabled in that mode. Reference mode is accepted by the menu but errors "not available yet" until T3. `checkLook` findings become a persistent warning.
  - verify: `USDApplyLook_Test`: `ApplyRemapsToNewPathAndEveryBindingResolves`, `ApplyToManyMatches`, `LaterAssignOverridesLook`, `UpstreamLocalBindingWarns`, `MissingPrimsWarn`, `InstanceableTargetWarns`, `SublayerNeedsMatchingPaths`.
  - size: L
- [ ] M582.P2.T3 — `USDApplyLook` Reference mode
  - files: `Engine/Nodes/Scene/USDApplyLook.cpp`, `Tests/Scene/USDApplyLook_Test.cpp`
  - approach: Prepend a reference (file, or the Look input's stack) on each target root via `UsdReferences::AddReference` with `UsdListPositionFrontOfPrependList`. A look with materials outside `sourceRoot` is an error. USDWrite's sidecar handling for anonymous stacks follows `USDReference`.
  - verify: `USDApplyLook_Test`: `ReferenceModeOnInstanceableRoot`, `ReferenceModeRejectsOutOfRootMaterials`, `ReferenceWeakerThanLocal`.
  - size: M

## Phase 582.3: End to end

- [ ] M582.P3.T1 — Lookdev-to-lighting round trip on disk
  - files: `Tests/Scene/LookLayers_Test.cpp`, small `.usda` fixtures under `Tests/fixtures/` (asset at `/chair`; shot with it at `/set/chairs/chair_01`, one instanceable, one variant)
  - approach: Lookdev graph Read → AssignMaterial (MaterialX + UsdPreviewSurface, preview purpose) → USDLayerBreak → Bake → USDWrite; lighting graph Read(shot) → ApplyLook(file) in each mode → USDWrite.
  - verify: `LookLayers_Test`: `LookFileRoundTripEveryBindingResolves` for each of the three modes, plus a recompose of the written shot.
  - size: M
- [ ] M582.P3.T2 — GUI script
  - files: `Tests/gui/m582_look_layers.py` (shape of `m449_layer_save_paths.py`)
  - approach: Build both graphs from Python under Xvfb, read the knobs back, render, and check the written look file and the shot's bindings by reading them back.
  - verify: passes in the remote `--gui` gate.
  - size: M

**Verification gate:** CI green including `SceneLook`, `USDBakeLook`, `USDApplyLook` and `LookLayers` tests and `m582_look_layers.py` under `--gui`; a baked look file holds only material and binding specs, and applying it at a different path resolves every binding in all three modes. Screenshots are collected at F43 - USD Asset Pipeline's UAT.

## Decisions

- 2026-12-06 — **Go-ahead given (user):** the user asked to pick up F43 - USD Asset Pipeline; F27 - USD Layer Authoring has landed, so neither blocker remains.
- 2026-12-06 — **Elaborated at claim (opus consultant):** two nodes on a shared `SceneLook` library.
- 2026-12-06 — **Bake needs an upstream USDLayerBreak for a look-only file (user):** Bake only appends its look layer and never marks upstream as context; when nothing upstream is context-marked it warns that the write will include the upstream stage. Chosen over Bake marking upstream itself (one node, more magic) and an Orig diff input (out of scope). Bake picks the look by schema type, so materials the model arrived with are baked too.
- 2026-12-06 — **USDApplyLook defaults to Layer mode (user):** a remapped copy in its own layer, always stronger than the asset's upstream bindings; Reference and Sublayer are opt-in. Design references: per-root look baking, component materials grafted under the component root, a material-library path-prefix convention.
