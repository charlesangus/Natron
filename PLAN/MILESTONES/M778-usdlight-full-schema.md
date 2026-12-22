# M778 - USDLight Full Schema

USDLight authors only Distant, Sphere, Rect and Dome lights, with Color, Intensity, Exposure, Normalize, Visible In Render and each type's size knobs (`Engine/Nodes/Scene/USDLight.cpp`). This milestone makes it author every boundable and non-boundable UsdLux light type in the pinned USD with all of its inputs, plus `ShapingAPI` (spotlights and IES profiles) and `ShadowAPI`. Missing light types and inputs are a gap in the 2026-12-05 UsdLux coverage review (user: close every gap). The viewer guides (`Gui/SceneGuides.cpp`) already draw Disk and Cylinder lights; they gain a Portal guide and a spotlight cone.

## Scope

**In:**
- Types: Distant, Sphere, Rect, Disk, Cylinder, Dome, Portal. The Dome's Pole Axis picks `DomeLight` (Scene) or `DomeLight_1` (Y, Z).
- Inputs on every type: Diffuse (`inputs:diffuse`), Specular (`inputs:specular`), Enable Color Temperature and Color Temperature (`inputs:enableColorTemperature`, `inputs:colorTemperature`).
- Per type: Sphere Treat As Point; Disk Radius; Cylinder Radius, Length and Treat As Line; Rect Texture File; Dome Texture Format, Guide Radius, Pole Axis and Portals (the `portals` relationship, a prim pattern); Portal Width and Height.
- A Shaping group (hidden for Distant, Dome and Portal): Enable Shaping applies `ShapingAPI`; Cone Angle, Cone Softness, Focus, Focus Tint, IES File, IES Angle Scale and IES Normalize.
- A Shadow group: Shadow Enable, Shadow Color, Shadow Distance, Shadow Falloff and Shadow Falloff Gamma (`ShadowAPI`), each behind an Authored toggle through `AuthoredKnobSet` (`Engine/Nodes/Scene/AuthoredKnobSet.h`), so the API is applied only once one is set.
- An unresolved IES file or rect texture warns as the dome texture does.
- Viewer guides for Portal lights and for a shaped light's cone.
- Docs, ctest coverage, an Xvfb GUI script with screenshots at 1920x1080.

**Out:**
- Light filters and the `filters` relationship: M779 - USD Light Filters.
- Checking that Storm, Cycles and MoonRay render the new inputs correctly: M780 - Delegate Light Feature Parity.
- Light group assignment: M781 - Light Group Authoring.
- Mesh and volume lights (`MeshLightAPI`, `VolumeLightAPI` on geometry): M782 - Geometry Light Node.
- `PluginLight` and `PluginLightFilter`: renderer-specific shader lights with no bundled delegate support. No milestone.
- `LightListAPI` light-list caching: a pipeline optimisation with no reader here. No milestone.
- Light and shadow linking: M567 - USD Light Linking.

**Edge cases:**
- Type change: knobs of other types are hidden and authored nothing; their values stay on the node.
- Enable Shaping off: `ShapingAPI` is not applied and no shaping input is authored, whatever the hidden knobs hold.
- Cone Angle 90 or more: authored as set; the cone guide is not drawn (no visible cone).
- Pole Axis Scene authors `DomeLight`; Y or Z author `DomeLight_1` with `poleAxis`. Switching re-defines the prim type in the node's layer.
- Portals pattern matching a prim that is not a `PortalLight`: skipped with a warning naming the first.
- MoonRay has no portal light: the existing USDRender warning (`MoonRayAovs.cpp` `unsupportedLights`) already names it, so the node adds none.
- Color Temperature with Enable Color Temperature off: the temperature is authored only when enabled.

**Assumptions:**
- The pinned USD's `UsdLuxPortalLight` has `inputs:width` and `inputs:height`, and `UsdLuxDomeLight_1` has `inputs:poleAxis`. P1.T1 checks the pxr headers before adding the knobs; a missing input drops its knob and is recorded in `## Decisions`.

## Phase 778.1: Types and inputs

- [x] M778.P1.T1 — Disk, Cylinder and Portal types with their size knobs
  - files: `Engine/Nodes/Scene/USDLight.{h,cpp}`, `Tests/Scene/USDLight_Test.cpp`
  - approach: Check the pinned pxr headers (`pxr/usd/usdLux/portalLight.h`, `domeLight_1.h`) for the assumed inputs first. Extend `LightTypeEnum` and the Type choice with Disk, Cylinder and Portal; add knobs Disk Radius (reusing Radius, retooltipped per type), Length, Treat As Point (sphere), Treat As Line (cylinder), and Portal Width and Height (reusing Width and Height). Extend `refreshKnobVisibility` and the `authorLayer` switch. Knob labels are readable script names; follow `createScalarKnob` and the existing tooltips' style.
  - verify: ctest USDLight: each new type authors the right prim type and its inputs, animated values author time samples, and switching type hides the other types' knobs.
  - size: M
- [x] M778.P1.T2 — Diffuse, Specular and Color Temperature on every type
  - files: `Engine/Nodes/Scene/USDLight.{h,cpp}`, `Tests/Scene/USDLight_Test.cpp`
  - approach: Add Diffuse and Specular (default 1), Enable Color Temperature (default off) and Color Temperature (default 6500, hidden while disabled) after Normalize, authored for every type through `UsdLuxLightAPI`. The temperature is authored only while enabled.
  - verify: ctest USDLight: the four inputs are authored on every type; Color Temperature is absent while disabled.
  - size: M
- [x] M778.P1.T3 — Dome format, guide radius, pole axis and portals; rect texture
  - files: `Engine/Nodes/Scene/USDLight.{h,cpp}`, `Tests/Scene/USDLight_Test.cpp`
  - approach: Dome gains Texture Format (Automatic, Lat-Long, Mirrored Ball, Angular, Cube Map Vertical Cross, mapping to `inputs:texture:format` tokens), Guide Radius (`guideRadius`), Pole Axis (Scene → `DomeLight`; Y, Z → `DomeLight_1` with `inputs:poleAxis`) and Portals (a prim pattern knob, resolved on the input-free node against the layer it authors plus any stage the node can see; matched `PortalLight` prims become the `portals` relationship targets). Rect gains Texture File (`inputs:texture:file`), with the dome's unresolved-path warning generalised to both.
  - verify: ctest USDLight: each format token, both dome prim types with pole axis, the portals relationship targets, a rect texture and the unresolved-path warning for both types.
  - size: M

## Phase 778.2: Shaping and shadows

- [x] M778.P2.T1 — Shaping group with IES profiles
  - files: `Engine/Nodes/Scene/USDLight.{h,cpp}`, `Tests/Scene/USDLight_Test.cpp`
  - approach: A "Shaping" group, hidden for Distant, Dome and Portal: Enable Shaping (off) applies `UsdLuxShapingAPI`; Cone Angle (90), Cone Softness (0), Focus (0), Focus Tint (black), IES File, IES Angle Scale (0) and IES Normalize (off), authored only while Enable Shaping is on. The IES file warns when it does not resolve, as the dome texture does.
  - verify: ctest USDLight: shaping off applies no API and authors nothing; on, every input is authored with animation; an unresolved IES path warns.
  - size: M
- [x] M778.P2.T2 — Shadow group behind Authored toggles
  - files: `Engine/Nodes/Scene/USDLight.{h,cpp}`, `Tests/Scene/USDLight_Test.cpp`
  - approach: A "Shadow" group with Shadow Enable, Shadow Color, Shadow Distance, Shadow Falloff and Shadow Falloff Gamma, registered in an `AuthoredKnobSet` as the render settings nodes do. `UsdLuxShadowAPI` is applied only when at least one is authored, and only authored inputs are written.
  - verify: ctest USDLight: no toggle on → no API; one toggle on → API applied and only that input authored; the companion toggle follows the first edit.
  - size: M

## Phase 778.3: Viewer, docs and GUI check

- [x] M778.P3.T1 — Portal and spotlight cone guides
  - files: `Gui/SceneGuides.{h,cpp}`, `Tests/SceneGuides_Test.cpp`
  - approach: Add `eGuideKindPortalLight` drawn as the rect guide's outline with inward ticks, and a cone overlay on any light with `ShapingAPI` and Cone Angle below 90: a circle at the guide's display length joined to the light's origin by four lines, with the softness drawn as a second, dashed circle when non-zero. Guides read the stage, not the node, so imported lights get them too.
  - verify: ctest SceneGuides: guide geometry for a portal and for a shaped sphere at two cone angles; no cone at 90.
  - size: M
- [x] M778.P3.T2 — Docs and GUI script
  - files: `Engine/Nodes/Scene/docs/USDLight.md`, `Tests/gui/m778_usdlight_full_schema.py` (new)
  - approach: Rewrite the doc for every type, input and group, naming each attribute; note that MoonRay has no portal light. The GUI script builds one light of each type plus a shaped spotlight on a ground card under Storm, at 1920x1080, and saves screenshots of the parameters panel per type and the viewer guides. Docs never name other applications.
  - verify: the GUI script runs under Xvfb, its screenshots are shared with the user, who OKs them.
  - size: M

**Verification gate:** build and ctest green (USDLight, SceneGuides, USDRender tests); the M778 GUI script passes under Xvfb with screenshots approved by the user.
- 2026-12-21 — The cone guide's dashed softness circle sits at cone angle x (1 - softness), where UsdLuxShapingAPI's falloff starts (smoothStart = lerp(softness, cutoff, 0)).
- 2026-12-21 — Schema check: every assumed input exists. `UsdLuxDomeLight_1`'s pole axis is the uniform token `poleAxis` (no `inputs:` prefix), so Pole Axis is not animatable; `guideRadius`, `treatAsPoint` and `treatAsLine` have no `inputs:` prefix either.
- 2026-12-21 — Portals (PM): the node has no inputs, so it sees only its own layer. Plain paths are authored as relationship targets as given, since portals normally come from other nodes; a plain path that exists in the node's layer but is not a PortalLight is skipped with a warning; wildcard patterns match only the node's own layer.
- 2026-12-21 — Normalize keeps its existing default (on), though the schema default is off: the milestone adds inputs and does not revisit existing knobs.
- 2026-12-21 — Gate 2 (4d8ffd31d9) green: 1526 tests, m778_usdlight_full_schema 502, scene_viewer_guides 46, usd_toolbar_menu 58. Gate 1's three failures were test bugs (shadow test used a default-valued edit rather than a reset; the dashed-circle sample window spanned the gaps at that size; scene_viewer_guides' background floor excluded the current (34,34,34) background, also failing on main). Screenshots sent to the user.
- 2026-12-21 — (user) Viewer guides approved; the panel needs better organisation, with twirldowns and possibly tabs, following the approved USDCamera layout. Reorganisation under way.
- 2026-12-21 — Review round 1 (Claude opus; Codex out of quota): 7 fixed in 762e00cbbd, 1 declined (shaping script names already pass the group-prefix label rule). Panel reorganised in 3555464fd4: Controls tab with Shape, Color Temperature, Contribution (closed) and Transform groups; Shaping And Shadow tab. Gate 4 (3555464fd4) green: 1530 tests, m778_usdlight_full_schema 593, scene_viewer_guides 46.
- 2026-12-23 — User approved the reorganized light panel. F38 merged in (304e2b0c9a); PR #756 ready, PR CI 51116171007.
- 2026-12-23 — Merged into F38 - Scene Authoring And Lighting as 3aafaef441 (PR #756; PR CI 51159842183 green after an OOM rerun).
