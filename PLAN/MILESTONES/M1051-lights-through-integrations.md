# M1051 - Lights Through Integrations

Give lights and light filters renderer-neutral controls that each integration translates, and take the fixed renderer lists out of the light nodes. Facts below are from `milestone/m779-usd-light-filters` (2026-12-24); re-check them once F38 - Scene Authoring And Lighting lands:
- `USDLight` writes `inputs:cycles:light:use_caustics` itself.
- Light and shadow linking and light-filter support are lists of renderer ids (`RenderDelegates.cpp:205-260`), read by USDLightLink and USDLightFilter for their warnings.
- Light linking is registered by hand for `"Cycles"` and `"Moonray"` (`UtilityRendererPlugin.cpp:registerPathTracerLightLinking`).
- USDLightFilter's Type menu is a plain type plus MoonRay's classes from `moonray_lightfilters.json`, stored as `moonray:class`.

The neutral filter format is a `UsdLuxLightFilter` prim with `natron:filter:type` and `natron:filter:<parameter>` attributes. They are translated at render time, as looks are in M1050 - Node Shading Through Integrations: a renderer whose delegate reads its own attributes, such as MoonRay, has a translator that adds them to the light filter in its scene index. Other renderers read the neutral ones. Native attributes authored on the prim are applied last and win.

## Scope

**In:**
- Neutral filter types Decay, Barn Door, Rod and Cookie, with MoonRay's translation.
- Renderer-only filter types and light settings supplied by integrations and data files.
- Link and filter support as traits, and light-link resolution for any renderer that asks for it.
- One neutral light-group attribute, `inputs:lightgroup`.

**Out:**
- Making Storm, Cycles and Nucleon Utility honour filters: M1038 - Storm Light Filters, M1039 - Cycles Light Filters and M1040 - Nucleon Utility Light Filters, which build on the neutral format.
- Pattern expressions on filter links: M1041 - USD Light Filter Follow-Ups.
- MoonRay's combine and VDB filters as neutral types; they stay MoonRay-only.

**Edge cases:**
- One filter prim must not carry both a neutral type and a renderer-only type; the Type menu picks one.
- A neutral parameter a renderer can't express is approximated or dropped, and named in the node's warning.
- A scene with only MoonRay filter types keeps rendering as before in MoonRay.
- Projects aren't migrated; the fork keeps no backward compatibility.

**Assumptions:**
- Unverified: MoonRay's decay, barn door, rod and cookie classes cover the neutral parameters without a fork change.
- Unverified: hdMoonray picks up `moonray:class` and its parameters from the `light` container a scene index supplies. M779 - USD Light Filters' fork fix supplies them that way from the USD adapter.

## Phase 1051.1: Facts and settings

- [ ] M1051.P1.T1 — Link and filter support become traits
  - files: `Engine/Nodes/Scene/RenderDelegates.{h,cpp}`, `Engine/Nodes/Scene/Renderers/RendererTraits.h`, `Engine/Nodes/Scene/Renderers/*Integration.cpp`, `Engine/Nodes/Scene/USDLightLink.cpp`, `Engine/Nodes/Scene/USDLightFilter.cpp`, `Engine/Nodes/Scene/Utility/UtilityRendererPlugin.cpp`
  - approach: replace the `honours*()` lists and the `kBundled` table in `bundledWithout()` with traits. The warnings list the bundled and installed renderers without the feature. A trait asks for Hydra's light-link resolution, and the shared registration hook adds it, replacing the two hard-coded names. Data files can set these traits.
  - verify: the light link and light filter tests pass with unchanged warning texts for the bundled renderers; the test renderer appears in the warning until its data file claims support.
  - size: M

- [ ] M1051.P1.T2 — Renderer-only light settings from the integrations
  - files: `Engine/Nodes/Scene/USDLight.{h,cpp}`, `Engine/Nodes/Scene/Renderers/RendererDataFile.cpp`, `Engine/Nodes/Scene/docs/adding-a-renderer.md`, `Tests/Scene/USDLight_Test.cpp`
  - approach: an integration lists extra light attributes with name, type, default, tooltip and the light types they apply to. USDLight makes one group per renderer that has any. Caustics moves to Cycles' list and keeps its script name. Add a `lightSettings` section to the data file.
  - verify: `USDLight_Test` passes with the same authored attribute for Caustics; the test renderer's data file adds a working knob.
  - size: M

- [ ] M1051.P1.T3 — One neutral light group attribute
  - files: `Engine/Nodes/Scene/USDLight.cpp`, `Engine/Nodes/Scene/USDRenderSettings.cpp`, `Engine/Nodes/Scene/Renderers/*Integration.cpp`, `Engine/Nodes/Scene/Utility/UtilityLight.cpp`, `Tests/Scene/USDLight_Test.cpp`
  - approach: M781 - Light Group Authoring writes `inputs:lightgroup` plus each renderer's own attribute. Translate the neutral attribute to each renderer's own at render time instead of writing both, and move the AOV names that request a group (`cycles:lightgroup:<g>` and the others) into integration hooks. Do the same for the geometry light node from M782 - Geometry Light Node.
  - verify: light-group AOV tests pass unchanged for Cycles, MoonRay and Nucleon Utility; the node files name none of the three attributes.
  - size: M

## Phase 1051.2: Filters

- [ ] M1051.P2.T1 — Neutral filter types with MoonRay's translation
  - files: `Engine/Nodes/Scene/USDLightFilter.{h,cpp}`, `Engine/Nodes/Scene/LightFilterFormat.{h,cpp}` (new), `Engine/Nodes/Scene/Renderers/MoonRayIntegration.cpp`, `Tests/Scene/USDLightFilter_Test.cpp`, `Tests/Scene/USDLightFilterDelegates_Test.cpp`
  - approach: define the parameters of the four types in scene units, with names from the common subset of UsdLux conventions and MoonRay's classes, and record the list in `## Decisions`. Show it to the user before the node changes. `LightFilterFormat` reads and writes the attributes and is shared with the renderers that will read them. MoonRay's translator adds `moonray:class` and its attributes in the scene index, and USDWrite adds them to exports, so an exported rig works in MoonRay elsewhere.
  - verify: gtest — each type round-trips; the delegate probe shows MoonRay honouring each neutral type, matching the same filter set up with MoonRay's own class.
  - size: L

- [ ] M1051.P2.T2 — Renderer-only filter types from the integrations
  - files: `Engine/Nodes/Scene/USDLightFilter.{h,cpp}`, `Engine/Nodes/Scene/Renderers/RendererIntegration.h`, `Engine/Nodes/Scene/Renderers/RendererDataFile.cpp`, `Engine/Nodes/Scene/docs/adding-a-renderer.md`, `Tests/Scene/USDLightFilter_Test.cpp`
  - approach: the manifest loader and knob builder take a renderer's manifest and attribute prefix instead of MoonRay's constants. The Type menu lists neutral types, then each renderer's own under its name. A data file names a light-filter manifest in the same format.
  - verify: MoonRay's types keep their knob names and authored attributes; a one-class manifest from the test renderer gives a working type.
  - size: L

- [ ] M1051.P2.T3 — Documentation and GUI script
  - files: `Engine/Nodes/Scene/docs/USDLightFilter.md`, `Engine/Nodes/Scene/docs/USDLight.md`, `Tests/gui/usd_neutral_light_filters.py` (new)
  - approach: document the neutral types and their attribute format. The script sets each type on a spot light, renders in MoonRay and grabs the panel at 1920x1080.
  - verify: the script passes on the remote GUI gate.
  - size: M

**Verification gate:** a remote `fast` gate with `--tests` and `--gui` is green with `NATRON_TEST_REQUIRE_MOONRAY=1`; USDLight, USDLightLink and USDLightFilter name no renderer outside comments and tooltips.

## Decisions

- 2026-12-24 — Neutral filter types plus renderer-only ones (user): a light rig works across renderers, and MoonRay's full controls stay available.
- 2026-12-24 — Runs inside F66 - Renderer Integrations once F38 - Scene Authoring And Lighting lands (user), so F66 can't ship before F38.
