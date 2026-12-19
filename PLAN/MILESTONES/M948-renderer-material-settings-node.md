# M948 - Renderer Material Settings Node

Epic E9 - USD And 3D, member of F26 - MaterialX Rendering. User-requested from F26 UAT round 3 (user, 2026-12-18; `PLAN/DECISIONS/2026-12-18-f26-uat-round-3.md`), filed by natron-executor-7. Deps: F26's members (all done). A port means every control.

A USDMaterialSettings node authors renderer material settings as `config:moonray:<attr>` / `config:cycles:<socket>` overs on any Material prim matched by pattern. USD imaging turns `config:*` into the material network's config, and MtlxSceneIndex keeps it through translation. hdCycles (pinned f9c256b) already applies `cycles:*` config. A MoonRay material filter copies `moonray:*` config onto the surface terminal node, whose parameters hdMoonray sets as rdl2 attributes by name. No renderer fork change or pin bump. Inventory: MoonRay priority, label, record_reflected_cryptomatte, record_refracted_cryptomatte, casts_caustics, resolve_self_intersections, enable_sss_input_normal, normal_AA_strategy, normal_AA_dial; Cycles displacement_method, emission_sampling_method, use_transparent_shadow, use_bump_map_correction, volume_sampling_method, volume_interpolation_method, volume_step_rate, pass_id.

## Scope

**In:**
- Inventory every MoonRay material-level attribute (hdMoonray material and `moonray:` namespaced properties, e.g. `casts_caustics`, `priority`, label and ray-visibility-style ones) and every Cycles material setting the delegate reads (displacement method, volume sampling and interpolation, emission sampling, transparent shadows, etc.). Every one gets a control.
- Author them as renderer-namespaced attributes on the Material prim. Check how hdMoonray and hdCycles read material primvars and attributes in their pinned sources, and the equivalent in the Solaris docs under `.local/docs`.
- Make sure the MaterialX translation path (M440 - MaterialX Translation Core, M442, M443) passes them through to each renderer.
- GUI node with per-renderer groups, a docs page and tooltips.
- Tests that the attribute reaches each delegate's material, and a render difference for at least `casts_caustics` and `priority`.

**Out:**
- Knob groups on the USDOpenPBR or MaterialX nodes: the user chose a separate node.

## Phase 948.1: Settings tables and MoonRay pass-through
- [x] M948.P1.T1 — Move the Cycles material settings table out of ShaderOutput into a shared module
  - files: Engine/Nodes/Scene/Shaders/MaterialSettings.{h,cpp} (new), Engine/Nodes/Scene/Shaders/ShaderOutput.cpp
  - approach: move `cyclesSettings()` (ShaderOutput.cpp:124-194) into `MaterialSettings::cycles()`, each entry carrying config key, type, default, choices, range and hint. ShaderOutput builds its `cycles_*` knobs from it with unchanged names, labels and defaults. No behaviour change.
  - verify: tools/ci/local/syntax-check.py on the touched files; USDRenderCyclesSettings_Test passes unchanged at the phase gate
  - size: M
- [x] M948.P1.T2 — Add the MoonRay material settings table and a test checking both tables against the manifests
  - files: Engine/Nodes/Scene/Shaders/MaterialSettings.{h,cpp}, Tests/Scene/MaterialSettingsTable_Test.cpp (new)
  - approach: `MaterialSettings::moonray()` lists the 9 MoonRay attributes in the inventory, with type, default and enum taken from manifest/moonray.json and tooltips written from the rdl2 comments. Leave out scene-object attributes and look attributes. The test checks every Cycles entry against cycles.json "settings" and every MoonRay entry against DwaBaseMaterial in moonray.json (type, default, enum), and that the 4 base attributes are on all 22 material classes. Old gtest: no GTEST_SKIP, no ASSERT_TRUE(ptr).
  - verify: syntax-check; the new test passes at the phase gate
  - size: M
- [x] M948.P1.T3 — MoonRay material settings filter, with its scene-index test
  - files: Engine/Nodes/Scene/MoonRayMaterialSettings.{h,cpp} (new), Engine/AppManager.cpp (registration next to line 798), Tests/Scene/MoonRayMaterialSettingsSceneIndex_Test.cpp (new)
  - approach: an HdMaterialFilteringSceneIndexBase registered for "Moonray" at insertion phase 1, so it runs after MtlxSceneIndex and LiveTexture (phase 0). It reads the network's config (GetMaterialConfigKeys/Value) and copies each `moonray:<attr>` value onto the surface terminal's upstream node as parameter `<attr>`, overriding any value already there. Leave other keys alone. When the terminal is a layer, mix or switch material (DwaLayerMaterial, DwaMixMaterial, DwaSwitchMaterial and the like: any class without the attribute that has material-typed inputs), walk its material inputs recursively and set the parameter on every base material underneath (user, 2026-12-19). Only a class with neither the attribute nor material inputs is left to hdMoonray's rejection message. Test cases: a native moonray-context DwaBaseMaterial network; a MaterialX OpenPBR material after MtlxSceneIndex (the parameter appears on the translated DwaBaseMaterial); a `cycles:` key not copied; a removed config key also removing the parameter (re-dirty); a DwaLayerMaterial over two DwaBaseMaterials gets the parameter on both bases and not on the layer.
  - verify: syntax-check; the new test passes at the phase gate
  - size: L

## Phase 948.2: The node
- [x] M948.P2.T1 — Add the USDMaterialSettings node
  - files: Engine/Nodes/Scene/USDMaterialSettings.{h,cpp,reg.inc} (new)
  - approach: model it on USDShaderTweak: Material Pattern with an isMaterial filter through SceneNodeAuthoring::matchPattern; a warning when nothing matches; PLUGIN_GROUP_USD_MATERIALS; `NATRON_NATIVE_NODE` reg.inc. Build a MoonRay group and a Cycles group from the MaterialSettings tables. Each setting is an enable toggle plus a value on one row. Script names are camelCase and labels match them (castsCaustics → "Casts Caustics", normalAAStrategy, materialLabel for `label`, displacementMethod, passId, ...). Animation off. For each enabled setting, author `config:<renderer>:<key>` with the table's USD type (token for Cycles enums, int for MoonRay enums) as an over in the node's layer; disabled settings author nothing. Tooltips come from the table.
  - verify: syntax-check
  - size: L
- [x] M948.P2.T2 — Authoring tests for USDMaterialSettings
  - files: Tests/Scene/USDMaterialSettings_Test.cpp (new)
  - approach: every table entry has a knob whose label matches its script name; enabled settings are authored with the right type and value; disabled settings are not; the node overrides a config value authored upstream; non-material matches are skipped; materials from a USDOpenPBR node and from a USDRead of a .usda both receive the settings; a knob edit changes the node's hash.
  - verify: the new test passes at the phase gate
  - size: M
- [x] M948.P2.T3 — Docs page for USDMaterialSettings
  - files: Engine/Nodes/Scene/docs/USDMaterialSettings.md (new), Engine/CMakeLists.txt (docs list, about line 303)
  - approach: what the node is for, the pattern, each setting per renderer and what it changes, a note that on MoonRay layer/mix materials the settings apply to every material underneath, and that the values are static. No mention of other applications.
  - verify: the docs build lists the page; a reviewer checks it against the tables
  - size: M

## Phase 948.3: Render proof and GUI
- [x] M948.P3.T1 — Committed render fixture
  - files: Tests/fixtures/scene-material-settings.usda (new)
  - approach: a small scene. A glass OpenPBR (MaterialX) sphere above a diffuse floor, lit by a small sphere light. Two overlapping glass spheres with different transmission colours. One native moonray-context DwaBaseMaterial material standing in for an imported USD material. A camera.
  - verify: opens cleanly with usdchecker in natron-dev
  - size: M
- [x] M948.P3.T2 — MoonRay render tests
  - files: Tests/Scene/USDRenderMoonRayMaterialSettings_Test.cpp (new; NOT USDRenderMoonRay_Test.cpp)
  - approach: use MoonRayShaderTestUtils.h / MoonRayTestProcesses.h, low sample counts, and mean-difference thresholds (no goldens, so no LFS). Casts Caustics on vs off changes the floor region under the sphere. Swapping priorities 1/2 between the overlapping spheres changes the overlap region. A parameterised case (INSTANTIATE_TEST_CASE_P) sets each of the 9 settings away from its default on the translated material and expects no rejection for it. Casts Caustics on a DwaLayerMaterial-terminated material reaches its base materials, with no rejection.
  - verify: passes at the gate; failures counted with grep FAILED
  - size: L
- [x] M948.P3.T3 — Cycles render tests
  - files: Tests/Scene/USDRenderCyclesMaterialSettings_Test.cpp (new)
  - approach: through the node, each of the 8 settings on the MaterialX material and on the native material renders with no setting rejection. Displacement Method True vs Bump changes the render of the translated material. Disabling the setting restores the default render.
  - verify: passes at the gate
  - size: M
- [x] M948.P3.T4 — Xvfb GUI script
  - files: Tests/gui/scene_material_settings_moonray.py (new)
  - approach: USDRead(fixture) → USDMaterialSettings → USDRender (MoonRay). Set Casts Caustics, Priority and Material Label; screenshot the node panel and the render. An env var pointing at the local shader ball (.local/StandardShaderBall, bound at /standard_shader_ball_scene/shader_ball/material_surface, rendered through /standard_shader_ball_scene/camera) switches to user-facing shots; never commit the ball.
  - verify: passes in the remote gate's --gui leg
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests --gui Tests/gui/scene_material_settings_moonray.py` is green, including the 5 new test files and an unchanged USDRenderCyclesSettings_Test. PR CI is green. Shader-ball screenshots (the panel, plus MoonRay renders with Casts Caustics and Priority on and off) are staged for the next F26 UAT round.

## Decisions

- 2026-12-18 — (user) A separate USD node applies the settings to any material by path as a property override, not knob groups on USDOpenPBR/MaterialX nodes. Recorded from F26 UAT round 3.
- 2026-12-19 — Elaborated (opus consultant). Design: `config:moonray:<attr>` / `config:cycles:<socket>` overs on Material prims, the same form ShaderOutput writes. hdCycles (pinned f9c256b) reads `cycles:*` config already. A phase-1 MoonRay material filter copies `moonray:*` config onto the surface terminal's parameters, which hdMoonray sets as rdl2 attributes by name. No renderer fork change and no pin bump. Per-setting enable toggles: an enabled setting can force even a default over an upstream value (match-Houdini default for material property overrides). Out: scene-object attributes (`extra_aovs`, `sss_trace_set`, lightsets) and look attributes already written by the MaterialX translation.
- 2026-12-19 — (user) On MoonRay layer, mix and switch materials, the filter pushes each setting into every base material underneath instead of letting hdMoonray reject it.
- 2026-12-19 — (user) Geometry-level renderer settings (ray visibility, side type, mesh resolution and the like) become a second F26 member before the next F26 UAT round. Filed to the inbox, not part of this milestone.
- 2026-12-19 — MoonRay material classes in moonray.json number 23, not 22. `dwaBaseOnly` means "not on every material class" (HairDiffuseMaterial has casts_caustics too), so the filter checks the class it reaches. MoonRay `priority` (0–10) and `normal_AA_dial` (0–2) slider ranges are display ranges only, since the manifest has no range data.
- 2026-12-19 — Override toggles follow the existing `AuthoredKnobSet` convention (`<scriptName>Authored`, as in USDEditPrim and USDConfigureLayer), not `...Enable`. Editing a value turns its toggle on. Node label `USDMaterialSettings`, like the other USD nodes.
- 2026-12-19 — The MaterialX Cycles backend defaults `displacement_method` to `true` when nothing is authored (`MtlxCyclesBackend.cpp:580`), while Cycles' own default (the table's) is `bump`. The effective default therefore differs for translated MaterialX materials. Check this at review: the node's Displacement Method default and docs must not mislead.
- 2026-12-19 — Review round 1 (Codex, PR #722; 4 findings fixed). `dwaBaseOnly` was removed: the filter reads the manifest per class instead. Every Cycles setting now has a probe showing its effect (Pass Id read back exactly). Volume Step Rate only takes effect under the render's Volume Ray Marching (Cycles f9c256b `src/scene/volume.cpp:1265`), so its tooltip and docs say so. The Displacement Method tooltip and docs explain that unauthored translated MaterialX materials use True while other materials use Bump.
- 2026-12-19 — Gate 50465490326 green: ctest 1455/1455, GUI 65/65. Measured: caustics floor +0.34, priority colour shift 0.066, true vs bump 0.12, transparent shadow 0.32 → 0.18, probes 0.009–0.036.
