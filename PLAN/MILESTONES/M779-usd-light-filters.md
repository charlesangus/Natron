# M779 - USD Light Filters

Author UsdLux light filters and attach them to lights. A `USDLightFilter` scene source defines a `UsdLuxLightFilter` prim, or a renderer-specific filter type a bundled delegate translates (MoonRay's decay, barn door, rod and cookie filters, if hdMoonray reads them). USDLight gains a Filters prim pattern authoring the light's `filters` relationship, and the filter's `filterLink` collection is authored from Includes and Excludes patterns, as M567 - USD Light Linking does for light links. Phase 1 probes which of Storm, Cycles, MoonRay and Nucleon Utility honour filters at all, and the docs record the table. Light filters are a gap in the 2026-12-05 UsdLux coverage review: M573 - USDLightMixer Node, M567 - USD Light Linking and M664 - Delegate Light Unit Parity all exclude them with no milestone.

Acceptance sketch:
- A USDLightFilter attached to a USDLight through its Filters pattern changes the render on every delegate the probe found to support it, and the node warns naming the delegates that ignore it.
- `filterLink` includes and excludes limit a filter to the matched geometry where the delegate supports it.
- Docs carry the per-delegate support table.

## Scope

**Out:**
- Delegate fork changes to make an unsupported delegate honour filters: recorded as follow-ups from the probe, not done here. Exception (user, 2026-12-23): the hdMoonray fork fix that passes light-filter parameters through the scene-index path is in scope (M779.P1.T4).
- Filter rows or columns in M573 - USDLightMixer Node.

**Edge cases:**
- A Filters target that is on the light's own stage but is not a light filter is left out with a warning. Plain paths are authored as given, because filters usually come from nodes merged downstream (same rule as Portals).
- Blank Includes leaves `filterLink` at includeRoot (the filter affects everything, the UsdLux default). Blank Excludes authors nothing.
- A plain `UsdLuxLightFilter` has no parameters of its own, so on every delegate it is authoring only. The docs say so.
- MoonRay binding attributes: `projector` and Combine's `light_filters` are prim patterns authored as relationships. Cookie `texture_map` is a Texture File knob that authors an ImageMap child shader connected to `inputs:moonray:texture_map`.
- A filter is Xformable: it gets USDLight's Transform group, since Rod and the cookie projector use it.

## Phase 1.1: Delegate probe
- [x] M779.P1.T1 — Probe which delegates honour light filters and filterLink (ab95423474, probe gate running)
  - files: Tests/Scene/USDLightFilterDelegates_Test.cpp (new), Engine/Nodes/Scene/RenderDelegates.{h,cpp}, Tests/SuiteProperties.cmake
  - approach: Mirror Tests/Scene/USDLightLinkDelegates_Test.cpp (bundledDelegates, Verdict, region levels, kSamePixel), on hand-authored stages with no node. Case a: a plain UsdLuxLightFilter on `light:filters`. Case b: UsdLuxLightFilter plus `moonray:class`=DecayLightFilter with near/far falloff. Case c: the same as a typed `MoonrayLightFilter` prim (the hats/lightfilter/lightfilter_decay.usd shape in hdMoonray f79febe). Case d: filterLink exclude in includes/excludes relationship mode. Case e: filterLink in membershipExpression mode. Each case prints a verdict per delegate. Add `honoursLightFilters(id)` / `honoursFilterLinks(id)` beside honoursLightLinks (RenderDelegates.cpp:210), set to what the probe finds, and assert them as TheConstantsMatchWhatEachDelegateRenders does. Add the suite's REQUIRE_GL/CYCLES/MOONRAY env as SuiteProperties.cmake:315-326 does. Old gtest: no GTEST_SKIP, no ASSERT_TRUE(ptr). Source reading predicts Storm, Cycles (cycles 40694da src/hydra/render_delegate.cpp sprim list) and Utility (UtilityRenderDelegate.cpp:778) ignore filters, having no lightFilter sprim. MoonRay picks the rdl2 class from `moonray:class` (lib/hydramoonray/LightFilter.cc:214) and links via lightFilterLink. Whether the hdMoonrayAdapters plugin (MoonrayLightFilter type) is bundled is unverified; case c answers it.
  - verify: the suite passes under the remote gate with MoonRay and Cycles required, and prints the table
  - size: L
- [x] M779.P1.T2 — Record the probe table and file follow-ups (table in Decisions; follow-ups filed)
  - files: this milestone's `## Decisions`, .plan/PLAN/INBOX.md
  - approach: Record per-delegate verdicts for filters and filterLink, and which prim form (b or c) MoonRay needs. Record which filterLink mode works. File one follow-up per ignoring delegate.
  - verify: Decisions carries the table; check-plan.py is clean
  - size: S

- [x] M779.P1.T4 — hdMoonray: pass light-filter parameters through the scene-index path, then re-pin (hdMoonray 878f863ee4, openmoonray 16370a53e6, pin 409a1382ed; gate2 51472111798, gate3 51503520595)
  - files: charlesangus/hdMoonray (plugin/adapters/MoonrayLightFilterAdapter.cc and plugInfo, new branch off the commit F38 pins), MoonRay pin chain in this repo (pins-image.json, the moonray/hdmoonray manifest source.commit, tools/ci/local/Dockerfile pin if any), mirrored source tarball
  - approach: Give MoonrayLightFilterAdapter a GetImagingSubprimData override that overlays an HdLightSchemaTokens->light container on the base data; Get(name) returns UsdImagingDataSourceAttributeNew for UsdImagingPrimAdapter::LookupLightParamAttribute(prim, name), as lightAPIAdapter.cpp:66-77 does; GetNames lists the prim's moonray:* and inputs:* attributes; projector and light_filters relationship targets served the same way Get() serves them today. Register the adapter for plain LightFilter too so the moonray:class form works. Keep HdsiLightLinkingSceneIndex's lightFilterLink overlay working (it is added downstream in UtilityRendererPlugin.cpp:223-237). Then follow the existing pin chain (as the 2026-12-22 F38 main-sync did): fork commit, pins-image.json, manifest source.commit, mirror.py upload and verify.
  - verify: the P1.T1 probe shows MoonRay honouring the moonray:class and typed decay cases and filterLink under the remote gate
  - size: L

**Branch:** if MoonRay honours case b or c, run Phase 1.2 and P2.T2. If no delegate honours filters, skip both, ship the generic type only, and raise acceptance bullet 1 with the user. P2.T3 authors membershipExpression only if case e is honoured. Otherwise non-plain patterns match the node's own stage, with the Portals warning.

## Phase 1.2: MoonRay light-filter manifest (branch: MoonRay honours)
- [x] M779.P1.T3 — Generate moonray_lightfilters.json from MoonRay's rdl2 LightFilter classes (e624a5bb5f; local check_manifest and test_shader_manifest pass)
  - files: tools/shaders/generate_moonray_manifest.py, tools/shaders/check_manifest.py, Engine/Nodes/Scene/Shaders/manifest/moonray_lightfilters.json (new), Engine/Nodes/docs/shader-manifest.md, Tests/python/test_shader_manifest.py
  - approach: Add a light-filter output that keeps rdl2 type LightFilter, minus Test* classes. Reuse node_entry. Mark binding attributes (projector, texture_map, light_filters). moonray.json stays unchanged (test line 69 keeps DecayLightFilter absent). Run it in natron-dev against /opt/moonray.
  - verify: test_shader_manifest.py passes and asserts Decay, BarnDoor, Rod, Cookie, Intensity, ColorRamp and Combine are present with their attributes
  - size: M

## Phase 2.1: USDLightFilter node
- [x] M779.P2.T1 — USDLightFilter node: prim path, generic type, transform (committed, gate2 51472111798, gate3 51503520595)
  - files: Engine/Nodes/Scene/USDLightFilter.{h,cpp,reg.inc} (new), Tests/Scene/USDLightFilter_Test.cpp (new)
  - approach: A scene source like USDLight: PLUGIN_GROUP_USD_LIGHTS, Prim Path defaulting to `/USDLightFilter1` and following renames (USDLight.cpp:197-218), Transform group as in USDLight, Type choice starting with "Light Filter" (UsdLuxLightFilter). Labels equal readable script names.
  - verify: the unit test authors the prim, the transform and a rename-follow
  - size: M
- [x] M779.P2.T2 — MoonRay filter types from the manifest, every attribute (branch: MoonRay honours) (2d29c3cd85, gate2 51472111798, gate3 51503520595)
  - files: USDLightFilter.{h,cpp}, USDLightFilter_Test.cpp
  - approach: One Type entry per manifest class. Knobs for every attribute, grouped per manifest groups and hidden per type (USDLight::refreshKnobVisibility, USDLight.cpp:527). Author `moonray:<attr>` and `moonray:class` on the prim form P1.T2 chose. Binding attributes follow Edge cases.
  - verify: the unit test covers every class's attributes and the Cookie texture connection
  - size: L
- [x] M779.P2.T3 — Includes and Excludes author filterLink (1677988636, gate2 51472111798; patterns match the own stage, no membershipExpression yet)
  - files: USDLightFilter.{h,cpp}, USDLightFilter_Test.cpp
  - approach: PrimSelector knobs `includes`/`excludes`, set through UsdLuxLightFilter::GetFilterLinkCollectionAPI. Plain paths go to includes/excludes relationships as given. Other patterns per the branch line above.
  - verify: the unit test covers blank, plain, excluded-and-included and pattern cases
  - size: M

## Phase 3.1: Attach and warn
- [x] M779.P3.T1 — USDLight Filters pattern authors `light:filters` (f9da003ff1, gate2 51472111798, gate3 51503520595)
  - files: Engine/Nodes/Scene/USDLight.{h,cpp}, Tests/Scene/USDLight_Test.cpp
  - approach: PrimSelector `filters` ("Filters") at the top of the Shaping And Shadow page, shown for every type. Resolved like resolvePortals (USDLight.cpp:136), skipping non-UsdLuxLightFilter prims with a warning. Set through UsdLuxLightAPI CreateFiltersRel.
  - verify: the unit test covers plain, skipped and blank cases; the m778 GUI script's tab-fit check still passes
  - size: M
- [x] M779.P3.T2 — Warn naming the delegates that ignore filters (11c7ab0e02, gate2 51472111798, gate3 51503520595)
  - files: USDLightFilter.cpp, USDLight.cpp, RenderDelegates.{h,cpp}
  - approach: A shared helper modelled on describeRenderers (USDLightLink.cpp:450) over honoursLightFilters/honoursFilterLinks. USDLightFilter always shows it; USDLight shows it when Filters is non-blank.
  - verify: the unit tests check the warning text lists the probe's ignoring delegates
  - size: M

## Phase 4.1: Render check, docs, GUI
- [x] M779.P4.T1 — Node-authored filters render per the probe (2114fb4104, gate2 51472111798, gate3 51503520595)
  - files: Tests/Scene/USDLightFilterDelegates_Test.cpp
  - approach: USDLight + USDLightFilter through the nodes. Honouring delegates change the lit region and an Excludes keeps the excluded ball unchanged. Ignoring ones match the unfiltered render within kSamePixel. A live knob edit matches a fresh render.
  - verify: the suite passes in the remote gate
  - size: L
- [x] M779.P4.T2 — Docs, icon, toolbar listing (3380b518af, gate2 51472111798, gate3 51503520595)
  - files: Engine/Nodes/Scene/docs/USDLightFilter.md (new, with the per-delegate table), docs/USDLight.md (Filters), tools/icons/src/USDLightFilter.svg, Gui/Resources/Images/NativeNodes/USDLightFilter.png, Tests/gui/usd_toolbar_menu.py:27 (insert after "USDLight"), Tests/Native/KnobLabelExemptions.txt (only with a reason)
  - approach: Follow USDLightLink's files from e327d55d06. Never name other applications.
  - verify: the KnobLabel test and usd_toolbar_menu.py pass
  - size: M
- [x] M779.P4.T3 — Xvfb GUI script with panel screenshots (76c0af59fa; framing 2202d2fb65; gate9 GUI 128/128; screenshots approved 2026-12-24)
  - files: Tests/gui/m779_usd_light_filters.py (new)
  - approach: Ground card, spot USDLight, and USDLightFilter merged into the Viewer at 1920x1080. Per type, only its own knobs show. Filters and warnings appear. Screenshots m779_panel_<type> and m779_light_filters_panel.
  - verify: the script passes via remote --gui
  - size: M

- [x] M779.P3.T3 — Graft-keep option, and USDLight Filter inputs that graft and attach filters
  - files: `Engine/Nodes/Scene/SceneOps.{h,cpp}` (`SceneReparentArgs`, target remap ~6584-6602), `Engine/Nodes/Scene/SceneNodeAuthoring.{h,cpp}` (new `graftLightFilterInputs` beside `graftMaterialInput` ~2152), `Engine/Nodes/Scene/USDLight.{h,cpp}`, `Tests/Scene/USDLight_Test.cpp`, `Tests/Scene/SceneReparent_Test.cpp`
  - approach: add opt-in `keepUnmappedTargets` to `SceneReparentArgs` (default off) so targets outside the grafted roots (filterLink includes/excludes, Cookie/Rod `projector`, Combine `light_filters`) are authored as given instead of dropped. Helper: drop inputs holding no UsdLuxLightFilter (warn "FilterN holds no light filter"), `reparentRoots` with autoRename + keep-unmapped, destination = the light's Prim Path, collect filter paths depth-first in input order, `factsDigest`. USDLight: variadic scene input `Filter1..Filter16` (InputRole::Variadic, count 16, firstNumber 1, optional, last spec); `renderScene` emits on the graft payload with `eUpstreamReadFacts`; `authorLayer` writes `light:filters` = Filters knob targets first, then input filters, de-duplicated; `getSceneInputContext`/`mapSceneInputReach` per inputNb as SceneReparentNode does; the ignoring-renderers warning also fires when a Filter input is connected. Old gtest (no GTEST_SKIP, no ASSERT_TRUE(ptr)).
  - verify: tests — two filters on Filter1/Filter2 grafted under the light with `light:filters` in order; knob target + input without duplicates; a cube input left out with a warning; filterLink and `projector` targets kept as given; same-root-name collision auto-renamed; disconnect restores the unfiltered light; a filter knob edit re-authors; SceneReparent with the flag off still drops and reports unmapped targets.
  - size: L
- [x] M779.P3.T4 — Filter-input render check, docs and GUI screenshot
  - files: `Tests/Scene/USDLightFilterDelegates_Test.cpp`, `Engine/Nodes/Scene/docs/USDLight.md`, `Engine/Nodes/Scene/docs/USDLightFilter.md`, `Tests/gui/m779_usd_light_filters.py`
  - approach: a MoonRay case with a decay filter on Filter1 plus an Excludes matching the P4.T1 knob-attached render. Docs: Filter inputs, placement under the light, light-relative transforms, one copy per light (share via the knob), order and de-duplication, the left-out warning; no other applications named. GUI: connect two USDLightFilters to the spot light's Filter1/Filter2, check the spare Filter3 connector and warning, screenshot `m779_light_filter_inputs` (full + `_panel`).
  - verify: remote gate green with MoonRay required; `--gui` m779_usd_light_filters.py and m778_usdlight_full_schema.py pass; screenshots approved by the user.
  - size: M

**Verification gate:** remote `build.sh --tests` green with USDLightFilter, USDLightFilterDelegates (MoonRay+Cycles required), USDLight, KnobLabel and test_shader_manifest; `--gui` runs of m779_usd_light_filters.py, m778_usdlight_full_schema.py and usd_toolbar_menu.py pass; screenshots shared for OK before sign-off.

## Decisions
- 2026-12-23: elaborated by an opus consultant. Nucleon Utility is in-tree but treated like the delegate forks: filter support there is a follow-up from the probe, not done here. If the probe finds no delegate honours filters (e.g. the hdMoonrayAdapters plugin is not bundled), the milestone pauses for the user before Phase 2 rather than widening scope.
- 2026-12-23: probe gate 51402458976 — every delegate ignores every case, MoonRay included. Diagnosis (opus consultant): UsdImagingGLEngine runs the scene-index path, where the light-filter adapter provides no `light` container, so HdSceneIndexAdapterSceneDelegate::GetLightParamValue returns nothing for moonray:class and every moonray:* parameter; hdMoonray falls back to a default DecayLightFilter that does nothing. The light's `filters` list and the lightFilter sprim do reach hdMoonray. Storm, Cycles and Nucleon Utility have no lightFilter sprim.
- 2026-12-23 (user): fix it in the hdMoonray fork (M779.P1.T4), re-pin and re-mirror MoonRay, rather than a Natron-side scene index or authoring-only.
- 2026-12-23: P1.T4 used a separate all-prims adapter (MoonrayLightFilterParamsAdapter, empty schema name, stronger opinion) instead of a second LightFilter registration, because 26.08 picks between duplicate type registrations by TfType pointer order. It adds the `light` container only on UsdLuxLightFilter prims; every other prim pays one IsA check. hdMoonray LightFilter.cc now reads projector/light_filters as light params first. The typed MoonrayLightFilter form is expected to stay ignored (no schema for that type name), so plain LightFilter + moonray:class is the supported form.
- 2026-12-23: P1.T3 generated the manifest from a bundled AppImage's MoonRay coredata (no Docker here); 9 classes (adds VdbLightFilter and CookieLightFilter_v2), 120 attributes. Its `source` names the build the data came from (13cc6efb7571); data is identical to the pin. Bindings carry a `binding` field (shader for Map, else relationship). P2.T2 must embed moonray_lightfilters.json as a resource (Engine/CMakeLists.txt ~210), add a --light-filters step to tools/shaders/check_manifest_drift.sh, and decide node_xform vs the Transform group.
- 2026-12-23: P2.T2 knob naming — one unprefixed knob where every class agrees on the attribute (type, default, enum, range, group, binding), else class-prefixed (rodColor, cookieV2Density); ramps give colorRampRamp ("Color Ramp Ramp"), rodRamp, vdbRamp. node_xform is not a knob (hdMoonray syncXform sets it from the prim transform). Attributes at their default are not written, as for shaders. Cookie texture_map authors a child ImageMap shader connected to inputs:moonray:texture_map.
- 2026-12-23: P4.T2 did not register USDLightFilter.md in NatronEngine_NODE_DOCS, because USDLight.md and USDLightLink.md are not registered either; whether the Scene node docs should show in node Help is a separate question.
- 2026-12-23 — **P1.T2 table (gate2 run 51472111798, ee1d2760b8, after the hdMoonray fork fix):** MoonRay honours the `moonray:class` form, `filterLink` and the membership expression (worst pixel 0.696); plain UsdLuxLightFilter and the typed form are ignored. Storm, Cycles and Nucleon Utility ignore every case. Follow-ups for the ignoring delegates are filed to the inbox.
- 2026-12-24 (PM, review round 1): Includes/Excludes ship as plain-path filterLink includes/excludes, with includeRoot authored false when Includes name prims. Authoring a membershipExpression for patterns (MoonRay honours it per the probe) is deferred to a follow-up rather than added in review; filed to the inbox. The hdMoonray mixed linked/unlinked filter case is also a follow-up.
- 2026-12-24 (user): add a Filters input to USDLight, like the convenience material input, that places each connected filter's prim in the hierarchy and adds it to `light:filters` in one go; it should take several filters. Folded into M779 before merge (new Phase 3 task(s), design by an opus consultant); the panel screenshots are redone afterwards.
- 2026-12-24 (user): Filter inputs — connected filters become children of the light (light-relative transforms, one copy per light, the knob shares one filter); `light:filters` order is knob targets first, then Filter1..N; 16 inputs. Design by an opus consultant (graft like the Material input via reparentRoots; a new opt-in keepUnmappedTargets keeps filterLink/projector targets that point outside the graft).
- 2026-12-24 (PM): the first Filter-input implementation grafted each input's whole root prims, which duplicated any non-filter prims under the light and let USD remap in-root link targets (a filter at /World/Filter excluding /World/B pointed at /<light>/World/B). Reworked to graft only the UsdLuxLightFilter prims, each as a child of the light with its leaf name, targets outside the filter kept as given. A disabled USDLight keeps its old behaviour, and creating a USDLight only auto-wires a selected USDLightFilter.
- 2026-12-24 (user): all seven panel and filter-input screenshots approved. Gate7 (run 51588712426) green apart from the GeoDisplayMarkers flake fixed on the M873 lane; round-2 review closed (9 fixed).
