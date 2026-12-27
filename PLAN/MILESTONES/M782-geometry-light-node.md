# M782 - Geometry Light Node

A `USDGeometryLight` scene node with one input that turns the prims a pattern matches into lights: `MeshLightAPI` on meshes and `VolumeLightAPI` on volumes, with the same light inputs as USDLight (colour, intensity, exposure, normalize, diffuse, specular, colour temperature, shaping, shadow, light group) and `materialSyncMode`. Today only USDEditPrim's generic schema editing can do this. Mesh and volume light authoring are a gap in the 2026-12-05 UsdLux coverage review. `MoonRayAovs.cpp` already warns when a delegate drops a mesh light, which the node's docs reference.

## Scope

**In:**
- `USDGeometryLight` (PLUGIN_GROUP_USD_LIGHTS). It has one optional Scene input, a Prim Pattern (`primPattern`) and Material Sync Mode (`materialSyncMode`: Material Glow Tints Light / Independent / No Material Response). It also has every LightAPI input USDLight has: Color, Intensity, Exposure, Normalize, Light Group, the Color Temperature group, Diffuse and Specular in a Contribution group, and on the Shaping And Shadow page the Filters pattern and the Shaping and Shadow groups. These knobs are shared with USDLight through one helper, not copied.
- Light Group on geometry also writes `primvars:cycles:lightgroup` (M781 hands this to M782).
- A delegate probe, honoursMeshLights/honoursVolumeLights constants, a node warning naming the renderers that ignore these lights, a render check through the node, docs, an icon and the toolbar listing.

**Out:**
- LightAPI on points or curves, and other gprim types: these are warned about and nothing is authored on them.
- USDLight's Filter graft inputs, Visible In Render and Caustics: the mesh's own visibility and its Cycles object settings already cover these.
- Delegate fork changes for delegates that ignore mesh or volume lights: these are filed as follow-ups from the probe (M779 precedent), unless the user rules otherwise on the P1.T2 branch.
- Moving the light-group attribute translation to render time: M1051 - Lights Through Integrations.

**Edge cases:**
- A blank pattern or an empty input passes the scene through with no message. A pattern that matches nothing gives `describeNoMatch(..., "nothing is authored")`.
- Matches that are neither a mesh nor a volume (Xform, Scope, Points, BasisCurves) get one warning line listing up to 10 paths and a count. Nothing is authored on them, and matches are never taken from their descendants.
- Instance-proxy prims are never matched (`traverseInstanceProxies` stays off). An instanceable Xform falls under the previous rule.
- A prim that already has LightAPI or MeshLightAPI is re-applied (idempotent), and the node's inputs override it.
- Filters are resolved on the input stage, and plain paths are authored as given (USDLight's rule).
- Shaping is offered for every match. Whether a delegate honours it on geometry is left to M780 - Delegate Light Feature Parity.

**Assumptions:**
- hdCycles registers no `meshLight` sprim (the fork's `src/hydra/render_delegate.cpp:59-66`), so Cycles is expected to render the bound material's emission and ignore the LightAPI inputs. P1.T1 measures this.
- USDRenderSettings' light-group scan (USDRenderSettings.cpp:385-396) picks up geometry lights through their LightAPI attributes and the Cycles primvar.

## Phase 1.1: Delegate probe

- [x] M782.P1.T1 — Probe which delegates honour mesh lights and volume lights
  - files: Tests/Scene/USDGeometryLightDelegates_Test.cpp (new), Engine/Nodes/Scene/RenderDelegates.{h,cpp}, Tests/SuiteProperties.cmake
  - approach: Mirror Tests/Scene/USDLightFilterDelegates_Test.cpp: bundledDelegates :575, renderFresh :351, Verdict :111, and TheConstantsMatchWhatEachDelegateRenders :852. Use hand-authored stages with no node. Mesh case: a quad over a ground plane, with a UsdPreviewSurface `emissiveColor` (1,1,1), measured on the ground region: (a) no API; (b) MeshLightAPI at intensity 1, glow-tints; (c) intensity 4; (d) black emission with noMaterialResponse and colour (0,0.5,1). A delegate honours mesh lights when c/b is about 4 within tolerance and d lights the ground blue. A mesh that is "dropped" is one where b is darker than a. Volume case: the same with `Tests/fixtures/volume-sphere.0001.vdb` and an emission field (VolumeRender_Test.cpp:66-143), using VolumeLightAPI. Add `honoursMeshLights` and `honoursVolumeLights` beside honoursLightFilters (RenderDelegates.h:114-129, .cpp:226-239), set to the measured answer. Register the suite with the light-link environment (SuiteProperties.cmake:355-360).
  - verify: the remote gate passes with Cycles and MoonRay required and prints the verdict table
  - size: L
- [x] M782.P1.T2 — Record the probe table and file follow-ups
  - files: this milestone's `## Decisions`, .plan/PLAN/INBOX.md
  - approach: Record the verdicts per delegate (honoured / emission only / dropped) for meshes and volumes. File one follow-up per delegate that ignores them.
  - verify: Decisions carries the table; check-plan.py is clean
  - size: S

**Branch:** if Cycles ignores the LightAPI inputs (emission only), raise acceptance bullet 1 with the user before Phase 3. There are two options: a Cycles fork task like M779.P1.T4 that reads HdLightSchema on mesh and volume rprims and scales the object's emission, or a warning only. Phases 2 to 4 do not depend on the answer.

## Phase 2.1: Shared light knobs

- [x] M782.P2.T1 — Extract USDLight's input, colour-temperature, contribution, light-group, filters, shaping and shadow knobs into a shared struct
  - files: Engine/Nodes/Scene/SceneLightKnobs.{h,cpp} (new; the header must stay free of USD, as USDLight.h:43-44 requires), Engine/Nodes/Scene/USDLight.{h,cpp}
  - approach: Model the struct on `SceneTransformKnobs` (SceneNodeKnobs.h:80-101). The struct owns the weak pointers, the AuthoredKnobSet `_shadowKnobs` and the `filters` PrimSelector. It exposes `createInputs(holder, page)` (Color through Light Group, from USDLight.cpp:310-337); `createColorTemperature(holder, page)` and `createContribution(holder, page)`, which returns the group so that USDLight appends Visible In Render and Caustics; `createShapingAndShadow(holder, page)` (from USDLight.cpp:479-586); `onKnobChanged(k, reason)` and `refreshVisibility()` (the colour-temperature secret from USDLight.cpp:631-633); and a `Kind` (light / geometry), so tooltips on Normalize and Shaping say "area" or "surface or volume". Script names and defines stay as they are in USDLight.h. USDLight keeps its knob order and its USD-free header.
  - verify: USDLightTest passes unchanged, including EveryKnobIsOnItsTabAndInItsGroupInOrder; KnobLabels passes
  - size: L
- [x] M782.P2.T2 — Move the shared LightAPI, light group, filters, shaping and shadow authoring next to the struct
  - files: Engine/Nodes/Scene/SceneLightAuthoring.{h,cpp} (new, uses USD), Engine/Nodes/Scene/USDLight.cpp
  - approach: Add `authorLightInputs(const SceneLightKnobs&, UsdPrim, edit, filterStage, extraFilters, shapeable, &warning, &error)` containing the moved authorLightGroup (USDLight.cpp:230-245), LightAPI inputs (876-893), resolveFilters with resolveRelTargets (138-166, 200-224, 895-910), shaping (912-923) and shadow (925-944). Add `describeUnresolvedIES` from USDLight.cpp:1058-1063. USDLight calls both.
  - verify: USDLightTest, USDLightFilterTest and USDLightFilterDelegates pass unchanged
  - size: M

## Phase 3.1: USDGeometryLight node

- [x] M782.P3.T1 — USDGeometryLight authors MeshLightAPI and VolumeLightAPI with every input on matched prims
  - files: Engine/Nodes/Scene/USDGeometryLight.{h,cpp,reg.inc} (new), Tests/Scene/USDGeometryLight_Test.cpp (new, fixture USDGeometryLightTest)
  - approach: The NodeSpec has one optional Scene input and PLUGIN_GROUP_USD_LIGHTS. Match and emit the layer as in USDSetAttribute::renderScene (USDSetAttribute.cpp:555-910), with matchPattern from SceneNodeAuthoring.h:826. Per match: UsdGeomMesh → `UsdLuxMeshLightAPI::Apply`; UsdVolVolume → `UsdLuxVolumeLightAPI::Apply`; then `CreateMaterialSyncModeAttr`, always authored, default `materialGlowTintsLight` (the schema's override for both APIs); then `authorLightInputs` with shapeable true. Animated knobs are written as time samples. The test may not use GTEST_SKIP, ASSERT_TRUE(ptr) or TEST_P except INSTANTIATE_TEST_CASE_P.
  - verify: tests cover a mesh getting MeshLightAPI with every input; a volume getting VolumeLightAPI; each of the three sync modes; intensity animated across time samples; shaping only when enabled and shadow only for touched knobs; blank pattern passing the input through; knob order and tab.
  - size: L
- [x] M782.P3.T2 — Light Group on geometry also authors the Cycles emission primvar
  - files: Engine/Nodes/Scene/USDGeometryLight.cpp, Tests/Scene/USDGeometryLight_Test.cpp, Tests/Scene/USDRenderSettings_Test.cpp
  - approach: For a non-empty group, add a constant string primvar `kUSDLightCyclesGeometryGroupPrimvar` (USDLight.h:87) through UsdGeomPrimvarsAPI, beside the three light attributes. An empty group authors nothing.
  - verify: the attribute and primvar are on each match; USDRenderSettings lists the group under Cycles and Utility Light Groups
  - size: M
- [x] M782.P3.T3 — Warnings for no match, wrong prim types and delegates that ignore these lights
  - files: Engine/Nodes/Scene/USDGeometryLight.cpp, Engine/Nodes/Scene/RenderDelegates.{h,cpp}, Tests/Scene/USDGeometryLight_Test.cpp
  - approach: describeNoMatch and describeReferenceWarnings handle the pattern; the wrong-type line follows the Edge cases. Add `RenderDelegates::describeIgnoring(honours, what)`, modelled on USDLightFilter::describeIgnoringRenderers (USDLightFilter.cpp:597-628) over bundledWithout, shown when a mesh or volume was lit. Its wording follows the P1.T2 table (for example, "renders the material's emission but ignores the light's inputs"). Filter-ignore lines follow USDLight.cpp:1081-1085.
  - verify: tests cover no match, a mix of mesh, Xform and points (only the mesh is authored, with a warning), volume-only, the ignoring-delegate text listing the probe's delegates, and clearing the warning once fixed
  - size: M

## Phase 4.1: Render check, docs, toolbar

- [x] M782.P4.T1 — Node-authored geometry lights render as the probe says
  - files: Tests/Scene/USDGeometryLightDelegates_Test.cpp
  - approach: Build the graph from nodes: card mesh with an emissive material, then USDGeometryLight, then USDMerge with ground and camera. In Cycles the matched mesh lights the ground. Delegates that honour these lights follow an Intensity ×4 edit; ignoring ones match the no-API render within kSamePixel. Run the same on the volume. A live Intensity edit must match a fresh render (USDLightFilterDelegates_Test.cpp:951).
  - verify: the suite passes in the remote gate with Cycles and MoonRay required
  - size: L
- [x] M782.P4.T2 — Docs, icon, toolbar listing
  - files: Engine/Nodes/Scene/docs/USDGeometryLight.md (new, with a per-delegate table), Engine/Nodes/Scene/docs/USDLight.md (cross-link), tools/icons/src/USDGeometryLight.svg, Gui/Resources/Images/NativeNodes/USDGeometryLight.png, Tests/gui/usd_toolbar_menu.py:27 (after "USDLight"), Tests/Native/KnobLabelExemptions.txt (only with a reason)
  - approach: Follow 3380b518af. Explain the sync modes and the Cycles primvar. Point to the render-time drop warnings: MoonRay (MoonRayAovs.h:170-174) and Cycles (DelegateSupport.h:86-93). Never name other applications.
  - verify: KnobLabels and usd_toolbar_menu.py pass
  - size: M

## Phase 5.1: Delegate fixes (user decision 2026-12-26)

UsdImaging's LightAPI adapter keeps the prim a mesh/volume rprim carrying a `light` container (no meshLight sprim); delegates read it with `GetLightParamValue(rprimId, ...)`. A `light` change maps to no rprim dirty bit, so each fork adds a dependency mapping `light` → `primvars`. Both forks commit on one branch per fork, `natron/f38-lights`, cut from F38's pins (Cycles `40694da2c173`, openmoonray `75d119c5f067`, hdMoonray `a4b8e079c1ea`); M780 - Delegate Light Feature Parity stacks its fork commits on the same branches after this pin.

- [x] M782.P5.T1 — hdMoonray: a MoonRay MeshLight for each MeshLightAPI mesh
  - files: hdMoonray `lib/hydramoonray/{Mesh,Light,RenderDelegate,SceneIndices}.{cc,h}`; Natron `Engine/Nodes/Scene/MoonRayAovs.{h,cpp}` (drop the false mesh-light drop warning)
  - approach: In `Mesh::Sync` (Mesh.cc ~548), when the rprim's light container says `isLight`, create/update a `MeshLight` `<id>_meshLight` with `geometry = geometryForMeshLight()`, filling the shared rdl2::Light inputs through a function shared with `Light.cc` (~241-254, 404-413, incl. `getMatchLightLevels()` / `apply_scene_scale`); register it in the light registry, light sets and categories; remove it on Finalize or when isLight goes false. Sync modes: noMaterialResponse = light only; independent = light with the material untouched; glowTints = light colour × the material's constant emissiveColor (textured emission is a follow-up). Hide the reference mesh's own emission from indirect rays while it is a light so it doesn't double-light. Add the `light`→`primvars` dependency in SceneIndices.cc.
  - verify: probe MoonRay mesh cases read "honoured" (c/b≈4, case d lights blue); live Intensity edit matches a fresh render
  - size: M
- [x] M782.P5.T2 — hdMoonray: VolumeLightAPI scales the volume emission
  - files: hdMoonray `lib/hydramoonray/Volume.cc`
  - approach: MoonRay's MeshLight takes polygon meshes only; scale the volume shader's emission by the light inputs following the sync mode, or, if the shader can't, record "ignored" in Decisions and keep honoursVolumeLights false for MoonRay.
  - verify: volume ratio ≈4, or the Decisions entry
  - size: M
- [x] M782.P5.T3 — hdCycles: emission rewrite for mesh and volume lights, all three sync modes
  - files: Cycles fork `src/hydra/{geometry.inl,material.cpp,material.h,dependency_scene_index.cpp}`
  - approach: Cycles has no mesh-light object (emissive triangles are lights via LIGHT_TRIANGLE). In `HdCyclesGeometry::Sync` (geometry.inl ~126-161), when isLight, bind a per-rprim copy of the bound shader with scale = π·intensity·2^exposure·colour·blackbody (light.cpp ~126, 325-349), divided by world area when normalize is on. glowTints: Emission colour × scale for non-camera rays (Light Path "Is Camera Ray" mix); independent: camera rays see the material emission, others a constant scale emission; noMaterialResponse: emission only. Volumes: the same on the volume emission. Light group from `inputs:cycles:lightgroup` in the light container (light.cpp ~213-232), falling back to PopulateLightgroup. Add the `light`→`primvars` dependency.
  - verify: probe Cycles mesh and volume cases read "honoured"; live edit matches a fresh render
  - size: L
- [x] M782.P5.T4 — Re-pin both forks once
  - files: `tools/ci/local/deps/pins-image.json` (cycles url/version/asset/sha256; openmoonray commit/submodule_commits/sha256), the image manifest `source.commit`, mirror
  - approach: Follow M779.P1.T4's chain: fork commits, openmoonray gitlink, pins, `mirror.py --snapshot-only` then upload; no force-push; `tools/ci/local/check-image-pins.sh`.
  - verify: the gate image builds and SOURCE lists the new commits
  - size: M
- [x] M782.P5.T5 — Flip the constants and extend the probe
  - files: `Engine/Nodes/Scene/RenderDelegates.cpp`, `Tests/Scene/USDGeometryLightDelegates_Test.cpp`, P3.T3 wording, P4.T2 docs table
  - approach: honoursMeshLights true for Cycles and MoonRay; honoursVolumeLights true for Cycles and for MoonRay if P5.T2 managed it. Add a probe case per sync mode and a live Intensity edit.
  - verify: the M782 gate ctest set passes with Cycles and MoonRay required
  - size: M

**Verification gate:** remote `build.sh release --tests` green for `ctest -R '^(USDGeometryLightTest|USDGeometryLightDelegates|USDLightTest|USDLightFilterTest|USDLightFilterDelegates|USDRenderSettingsTest|USDLightMixerLights|RenderDelegates|KnobLabels.*)$'`, with Cycles and MoonRay required. `--gui` runs of Tests/gui/usd_toolbar_menu.py, Tests/gui/m778_usdlight_full_schema.py and Tests/gui/m781_light_groups.py pass. No new GUI script, because the node has no UI beyond knobs.

## Decisions
- 2026-12-26 — (planning) Default Material Sync Mode is Material Glow Tints Light, the default the MeshLightAPI and VolumeLightAPI schemas override to (usdLux schema.usda:459,485), matching the reference DCC.
- 2026-12-26 — (planning) Normalize defaults on, as on USDLight, so the shared struct keeps one default.
- 2026-12-26 — (gate 1, run 51975300039, 34db0b2a0a) Delegate probe: Storm mesh no light / volume no light; Cycles mesh emission only / volume emission only; MoonRay mesh emission only / volume emission only; Utility mesh no light / volume no light. No bundled delegate reads the light inputs on geometry; `honoursMeshLights`/`honoursVolumeLights` are false for all. USDLight refactor (P2) passed USDLightTest, USDLightFilterTest, USDLightFilterDelegates, KnobLabels, RenderDelegates unchanged. Code: P1.T1 + P2 at 34db0b2a0a, P3 at af6cf085dc on milestone/m782-geometry-light-node.
- 2026-12-26 — (user) On the probe result: MoonRay has a mesh-light concept; Cycles may not (confirm). If a delegate fix is needed to connect MeshLightAPI/VolumeLightAPI to the renderer's own mechanism, do it in this milestone (Cycles and MoonRay forks). Storm/Utility warn.
- 2026-12-26 — Delegate fixes committed (unbuilt until the next gate): hdMoonray `ffb992329de3` (MeshLight per light mesh, mesh hidden per sync mode, volume emission scaled; instanced light meshes skipped with a warning; textured emission untinted — follow-up), openmoonray `4228cae98d55`, Cycles `74604af80a71` (emission rewrite, no π factor because emissive triangles evaluate at 1 unlike area lights; Auto sampling forced to front-and-back; normalize ignored for volumes; instances normalized by instance 0's area; geom-subset materials not rewritten; independent/noMaterialResponse volume emission fills the whole volume). Re-pinned and mirrored at e3ce4e7a2c. P3 code at af6cf085dc, MoonRay warning removal at 53a418bd93.
- 2026-12-27 — MoonRay volume lights ignored (P5.T2 fallback): MoonRay lights other geometry from a volume only through an RGB emission grid (GeometryManager.cc:1290-1309, VdbVolume.cc:1384); shader emission never lights, so honoursVolumeLights is false for MoonRay and the docs say so. Cycles: mesh/volume lights now count as scene lights so its grey default background stays off (Cycles af449fdfab99, which also carries M780 - Delegate Light Feature Parity's parity-gated fixes; M782 pins it at fa6f653ec8).
- 2026-12-27 — Gate 4 (run 52067828896, release, fa6f653ec8): all 15 suites pass with Cycles and MoonRay required. GUI scripts passed at gate 3 (d31d2f6475); later commits touch tests, RenderDelegates and docs only. P5.T2 resolved as MoonRay volume lights ignored.
- 2026-12-27 — Merged into F38 as 2e1ac3dd85 (PR #853). Review round 1 (Claude; Codex timed out): 4 fixed, 1 declined, 1 deferred to M1119 - MoonRay Mesh Light Geometry Release.
