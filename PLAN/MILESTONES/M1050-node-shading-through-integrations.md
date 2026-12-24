# M1050 - Node Shading Through Integrations

Take renderer shading out of the nodes. USDProject3D, USDVolumeMaterial, USDPreviewSurface, USDRenderGeometrySettings and USDMaterialSettings write Cycles, MoonRay and Storm networks or lists themselves. After this, a node writes one neutral description of the look into the scene, and the renderer in use translates it into its own shaders at render time, in a Hydra scene index, as `MtlxSceneIndex` already does for MaterialX. Each integration owns its translator, and the existing network code moves there. Line numbers are from origin/main 15c739c11a (2026-12-23); re-check them at claim.

**Order of the steps, a rule for every renderer:**
1. Neutral looks are translated. A material that already holds the renderer's own network keeps it.
2. MaterialX is translated, including any that step 1 wrote for a renderer with no translator of its own (M1048 - MaterialX Projection And Volumes).
3. Live texture names are resolved.
4. Native settings (`moonray:priority`, `cycles:displacement_method`) are applied to the result, replacing any value the translation chose.

Steps 2 to 4 exist today for MoonRay: `MoonRayMaterialSettings` registers in insertion phase 1, after the MaterialX translation and the live texture filter in phase 0.

Phase 1050.1 is a trial on USDProject3D, the hardest case. The rest starts only if it passes.

## Scope

**In:**
- The neutral format, the translation scene index, and translators for Storm, Cycles, MoonRay and Nucleon Utility.
- Looks: camera projection, volumes, a preview surface with primvar multiplies, and the stand-in look of a prim with no material.
- Native material settings from each integration, applied by one shared step.
- Native networks written into exported USD where exports hold them today.

**Out:**
- Translators for renderers with none of their own: M1048 - MaterialX Projection And Volumes.
- Builder terminals, shader manifests and presets: M1047 - Shader Nodes From Data.
- Lights: M1051 - Lights Through Integrations.
- Shared versions of native settings, such as one Caustics switch: none. MoonRay sets caustics on materials, Cycles on lights and objects, so a shared control would promise a match that isn't there.
- Any change to how a bundled renderer looks.

**Edge cases:**
- A native setting the translated shader has no attribute for is still sent, so the renderer reports it, as `MoonRayMaterialSettings` does today.
- A setting inside the translated network, such as one lobe's sampling, isn't reachable. The artist uses a native network for that renderer.
- An animated camera or grid changes the translated values each frame, so a frame change must dirty only the materials that depend on it.
- Scene files written by the app and rendered elsewhere lack the neutral translation. Export writes native networks for volumes, preview multiplies and stand-ins, as they hold today. Projections stay baked and stripped, as today.
- Two render engines on one stage translate separately and share nothing mutable.

**Assumptions:**
- Unverified: UsdImaging hands a material's network for a render context of our own to the scene index, as it does for `mtlx`.
- The Storm projection shader is already read as a neutral description by Nucleon Utility (`Utility/UtilityMaterial.h:83`), `MaterialBake.cpp:553` and the export code, so its inputs are the likely starting point for the format.
- F35 - Pyro adds about 15 lines of Cycles volume shading to USDVolumeMaterial, and M929 - Pyro Volume Material Shadows will add more. If F35 hasn't landed when the volume task starts, whoever syncs the Feature branch moves its additions into the translators.

## Phase 1050.1: Trial on camera projection

- [ ] M1050.P1.T1 — Record today's projection networks, images and timings
  - files: `Tests/Scene/LookTranslation_Test.cpp` (new), `Tests/CMakeLists.txt`, `tools/bench/` (one new script)
  - approach: cover a static camera, a moving camera, an instanced mesh with per-placement frames, and a deforming mesh with reference points. Save the Cycles and MoonRay networks the node authors as text fixtures. Time an edit of the camera until the first new pixels, and playback of the moving camera, in Storm, Cycles and MoonRay.
  - verify: the fixtures match on a second run; the bench prints one table and takes under ten minutes.
  - size: M

- [ ] M1050.P1.T2 — Neutral look format and translation scene index
  - files: `Engine/Nodes/Scene/Renderers/NeutralLook.{h,cpp}` (new), `Engine/Nodes/Scene/Renderers/LookSceneIndex.{h,cpp}` (new), `Engine/Nodes/Scene/Renderers/RendererIntegration.h`, `Engine/Nodes/Scene/EngineLifecycle.cpp`, `Tests/Scene/LookTranslation_Test.cpp`
  - approach: one shader node per look, on a `natron` material render context, with typed inputs. An integration returns a translator from that node to its own network, or none. The scene index follows `MtlxSceneIndex`: per-material cache, no lock held across a translation, dirtying mapped from the neutral network to the native one, and diagnostics for the node's warning. Share its caching code rather than copying it, if that stays simple. Register it before the MaterialX translation.
  - verify: gtest with a toy look and the test renderer — the translated network arrives, an edit dirties only that material, a material with a native network is left alone, and a `config:` setting survives and is applied last.
  - size: L

- [ ] M1050.P1.T3 — Projection translated for Cycles and MoonRay
  - files: `Engine/Nodes/Scene/USDProject3D.cpp`, `Engine/Nodes/Scene/Renderers/CyclesIntegration.cpp`, `Engine/Nodes/Scene/Renderers/MoonRayIntegration.cpp`, `Engine/Nodes/Scene/SceneProjectionCameras.{h,cpp}`, `Engine/Nodes/Scene/SceneNodeAuthoring.cpp`
  - approach: turn `CyclesNetwork` (`:222`) and `MoonRayNetwork` (`:428`) into translators, and stop authoring their networks. The renderer-specific primvars (`SceneNodeAuthoring.cpp:2500-2510`, `:2725`) are derived from the neutral frame primvar in the scene index too, if the trial shows that costs no more than writing them; otherwise the integration lists them for the node to write.
  - verify: translated networks equal the recorded fixtures apart from node paths; the projection image references are unchanged in both renderers.
  - size: L

- [ ] M1050.P1.T4 — Trial result and go or no-go
  - files: this milestone's `## Decisions`
  - approach: run the bench before and after in one sitting on the same machine. Go if every image reference is unchanged, the camera edit and playback times are within 10% of the recorded ones or better, and no case needed renderer code left in the node. If any fails, stop and put the numbers to the user, with the alternative: the integration writes its network when the node is cooked, as the nodes do now.
  - verify: `## Decisions` holds the before and after table and the outcome.
  - size: M

## Phase 1050.2: The remaining looks

- [ ] M1050.P2.T1 — Projection for Storm and Nucleon Utility, and export
  - files: `Engine/Nodes/Scene/USDProject3D.cpp`, `Engine/Nodes/Scene/Renderers/StormIntegration.cpp`, `Engine/Nodes/Scene/Renderers/UtilityIntegration.cpp`, `Engine/Nodes/Scene/MaterialBake.cpp`, `Engine/Nodes/Scene/USDWriteFiles.cpp`, `Engine/Nodes/Scene/SceneOverlayBindings.cpp`, `Tests/Scene/USDWrite_Test.cpp`
  - approach: Storm gets its glslfx surface from a translator, and Nucleon Utility, the bake and the overlay bindings read the neutral node. Export keeps a kept projection's Storm shader by calling Storm's translator. The per-renderer stripping at `USDWriteFiles.cpp:814-835` goes, since there is nothing left to strip but the neutral data.
  - verify: `USDProject3D*`, `NatronUtilityProject3D_Test`, the bake tests and the export tests pass with unchanged images; an export contains no `natron` context.
  - size: L

- [ ] M1050.P2.T2 — Volume looks
  - files: `Engine/Nodes/Scene/USDVolumeMaterial.{h,cpp}`, `Engine/Nodes/Scene/USDAssignMaterial.cpp`, `Engine/Nodes/Scene/Renderers/*Integration.cpp`, `Tests/Scene/LookTranslation_Test.cpp`
  - approach: the neutral node holds grid names, colours, density, anisotropy and emission controls. Move the per-renderer branches (`:505-625`) into translators. `USDAssignMaterial.cpp:167-190` reads grid names from the neutral node instead of the Storm shader. MoonRay's and Storm's volume scene indices run after the translation.
  - verify: translated networks equal text copies recorded from main, ramps and animation included; the volume render tests pass unchanged on every renderer.
  - size: L

- [ ] M1050.P2.T3 — Preview multiplies and stand-in surfaces
  - files: `Engine/Nodes/Scene/USDPreviewSurface.cpp`, `Engine/Nodes/Scene/USDRenderGeometrySettings.cpp`, `Engine/Nodes/Scene/Renderers/*Integration.cpp`, `Tests/Scene/LookTranslation_Test.cpp`
  - approach: a preview surface keeps its universal output, and its primvar multiplies are recorded on the neutral node. `authorCyclesSurface` (`USDPreviewSurface.cpp:265`) and `authorMtlxSurface` (`:552`, which Storm reads) become translators. `authorDefaultSurface` (`USDRenderGeometrySettings.cpp:712`) becomes a "no material" look each renderer translates to its own default.
  - verify: preview and holdout render tests pass with unchanged images; the node files name no renderer context.
  - size: L

- [ ] M1050.P2.T4 — Native networks in exported USD
  - files: `Engine/Nodes/Scene/USDWriteFiles.cpp`, `Engine/Nodes/Scene/Renderers/NeutralLook.{h,cpp}`, `Tests/Scene/USDWrite_Test.cpp`
  - approach: at export, run each bundled and installed renderer's translator over volume, preview and stand-in looks, and write the results on the material's native outputs, then drop the neutral node. Animated values are sampled over the written frame range.
  - verify: an exported volume, multiply and holdout scene holds the same native networks as an export from main, and renders the same when read back by USDRead.
  - size: L

## Phase 1050.3: Native settings

- [ ] M1050.P3.T1 — Material settings lists from the integrations
  - files: `Engine/Nodes/Scene/USDMaterialSettings.{h,cpp}`, `Engine/Nodes/Scene/Shaders/MaterialSettings.{h,cpp}`, `Engine/Nodes/Scene/Shaders/ShaderOutput.cpp`, `Engine/Nodes/Scene/Renderers/*Integration.cpp`, `Tests/Scene/USDMaterialSettings_Test.cpp`
  - approach: `MaterialSettings::cycles()` and `moonray()` become a list each integration returns. The node makes one group per renderer that has one, with today's knob names and order. The type rules at `USDMaterialSettings.cpp:117` and the displacement special case at `:137` move with Cycles' list.
  - verify: `USDMaterialSettings_Test` and `MaterialSettingsTable_Test` pass unchanged; a list from the test renderer appears as its own group and is authored as `config:`.
  - size: M

- [ ] M1050.P3.T2 — One shared step applies native settings after translation
  - files: `Engine/Nodes/Scene/MoonRayMaterialSettings.{h,cpp}`, `Engine/Nodes/Scene/Renderers/NativeSettingsSceneIndex.{h,cpp}` (new), `Tests/Scene/MoonRayMaterialSettingsSceneIndex_Test.cpp`, `Tests/Scene/LookTranslation_Test.cpp`
  - approach: generalise `MoonRayMaterialSettings` to any renderer whose traits say it reads settings as shader parameters: copy `config:<prefix>:<name>` onto the surface shader, and pass it down through inputs that take materials when the renderer has a manifest to say which do. MoonRay's holdout handling stays in its integration. Cycles reads config itself and opts out.
  - verify: the MoonRay settings tests pass unchanged; `priority` and `casts_caustics` set on a neutral projection, a neutral volume and a MaterialX glass each reach MoonRay's translated surface; the test renderer receives its own setting.
  - size: L

**Verification gate:** a remote `fast` gate with `--tests` is green with no image reference re-recorded; the trial's go decision is recorded; the five node files contain no `cycles`, `moonray` or `Storm` outside comments, tooltips and knob names.

## Decisions

- 2026-12-24 — Added after a gap review (user): the first plan left these networks in the nodes and only added MaterialX versions beside them.
- 2026-12-24 — Looks are translated at render time rather than written per renderer by the node (user): smaller scenes, nothing to rewrite when a renderer is installed, and the same mechanism MaterialX already uses. The cost is a bigger change, so a trial on USDProject3D comes first.
- 2026-12-24 — Native settings are never translated (user): they stay under the renderer's name and are applied after translation, so they always win.
