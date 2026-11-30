# M347 - Volume Material Node

A new `USDVolumeMaterial` node with one set of volume controls, translated into each renderer's own shader on a single `UsdShadeMaterial`, and assigned through the existing `USDAssignMaterial`. Today a volume look needs a hand-written Cycles shader and a separate MoonRay shader, while Storm only draws its grey fallback.

## Scope

**In:**
- Shared controls: Density, Colour, Absorption Colour, Anisotropy, Emission Strength and Emission Colour, plus grid names for density and emission.
- Cycles output through `outputs:cycles:volume` with `cycles_principled_volume`.
- MoonRay output through `outputs:moonray:volume` with `BaseVolume`.
- Storm approximation of density, colour and emission through a volume shader.
- Node docs and icon, plus a table of how each control maps per renderer in the milestone report.

**Out:**
- Volume controls on `USDPreviewSurface` — none (user chose a separate node, 2026-11-05).
- Surface shading on the same node — none.
- Temperature and blackbody controls — none (a future named milestone: MoonRay's geometry has no temperature grid).
- A node-graph shader editor or MaterialX volumes — none (OSL and MaterialX volume shading aren't in the bundled delegates).
- Delegate rendering fixes — M345 - VDB Rendering Fixes.

**Edge cases:**
- Material assigned to a non-volume prim: renderers ignore the volume output, and M345 - VDB Rendering Fixes' surface check still reports the missing surface.
- Density grid name not bound on the volume: raises the existing grid warning for the renderer concerned.
- A control a renderer can't honour exactly: use the nearest mapping and record it in the control's tooltip.
- Volume with a surface material also assigned: out of this node's hands; `USDAssignMaterial`'s single binding applies.

**Assumptions:**
- Unconfirmed: Storm accepts a custom volume shader through a `glslfx` volume output and `HdSt`'s volume shader API. M347.P1.T1 confirms it from `pxr` sources and the bundled `fallbackVolume.glslfx`.
- Unconfirmed: hdMoonray reads `outputs:moonray:volume` through its current render contexts. The audit saw a bound `BaseVolume` change the render's colour, though M325 - MoonRay Fork notes it doesn't override `GetMaterialRenderContexts`. Confirm which path carried it.

## Phase 347.1: Research

- [x] M347.P1.T1 — Confirm the three shading routes
  - files: milestone `## Decisions` only
  - approach: Read `pxr/imaging/hdSt` volume sources and `fallbackVolume.glslfx`, `Cycles` `PrincipledVolumeNode` sockets (`src/scene/shader_nodes.cpp`) and the bundled `moonray/coredata/BaseVolume.json`. Check `.local/docs/solaris`, `.local/docs/katana` and `.local/docs/gaffer` for how others expose these controls. Record the control-to-parameter table and any Storm limit. If Storm can't take a custom volume shader, put it to the user before building.
  - verify: The table covers every control for every renderer, and each entry cites the source it came from.
  - size: M

## Phase 347.2: Node

- [x] M347.P2.T1 — Add USDVolumeMaterial with Cycles output
  - files: `Engine/Nodes/Scene/USDVolumeMaterial.h`, `Engine/Nodes/Scene/USDVolumeMaterial.cpp`, `Engine/Nodes/Scene/USDVolumeMaterial.reg.inc`, `Engine/CMakeLists.txt`, `Tests/Scene/USDVolumeMaterial_Test.cpp`
  - approach: Follow `USDPreviewSurface` for structure and knob helpers. Author a `UsdShadeMaterial` with a `cycles_principled_volume` shader; the terminal output name must be `outputs:Volume` on the shader (`material.cpp` looks up the socket by that name, and `outputs:volume` fails with "Could not find terminal output"). Labels match script names. No (un)premult knob, since this isn't a colour node.
  - verify: The test asserts the authored network, and a Cycles render of the fixture changes as Density and Colour change.
  - size: L
- [x] M347.P2.T2 — Add the MoonRay output
  - files: `Engine/Nodes/Scene/USDVolumeMaterial.cpp`, `Tests/Scene/USDVolumeMaterial_Test.cpp`
  - approach: On the same material, author a `BaseVolume` shader under `outputs:moonray:volume`, mapped per the T1 table.
  - verify: The test asserts the network, and a MoonRay fixture render changes as Density and Colour change.
  - size: M
- [x] M347.P2.T3 — Add the Storm approximation
  - files: `Engine/Nodes/Scene/USDVolumeMaterial.cpp`, `Engine/Nodes/Scene/Resources/` (the shader file), `Tests/Scene/USDVolumeMaterial_Test.cpp`
  - approach: Author the Storm route confirmed by T1 for density, colour and emission. It approximates: it needn't match path-traced lighting, only read as the same look. Keep Storm's fallback working when the material isn't bound.
  - verify: A Storm fixture render's colour and thickness follow the knobs, under the GL test recipe.
  - size: L

## Phase 347.3: Delivery

- [x] M347.P3.T1 — Node docs and icon
  - files: `Engine/Nodes/Scene/docs/USDVolumeMaterial.md`, `Gui/Resources/Images/NativeNodes/USDVolumeMaterial.png`, `Gui/GuiResources.qrc`
  - approach: Document each control and where a renderer approximates it. No Nuke references.
  - verify: The docs build lists the node, and the icon appears in the node menu.
  - size: M
- [x] M347.P3.T2 — GUI check of the panel and look
  - files: `Tests/gui/usd_volume_material.py`
  - approach: Build `USDVolume -> USDAssignMaterial` with `USDVolumeMaterial` under the GUI harness, change Colour and Density, and render with each renderer. Shoot the panel and each render, one file per screenshot.
  - verify: The script passes through `Tests/gui/run-gui-test.sh`, and the screenshots go to the user for sign-off.
  - size: M

**Verification gate:** release gate green per `.local/build-mode`, including `USDVolumeMaterial`. On the AppImage, one material node changes a volume's colour and density in Storm, Cycles and MoonRay; panel and render screenshots approved by the user.

## Decisions

- 2026-11-05 — Dedicated `USDVolumeMaterial` node, assigned through `USDAssignMaterial` (user): keeps `USDPreviewSurface` simple, and shows only the controls that apply.
- 2026-11-05 — Storm approximates density, colour and emission (user): the viewer preview should resemble the final look; lighting won't match a path tracer.
- 2026-11-05 — The 2026-11-05 audit's MoonRay test used `BaseVolume` under `outputs:moonray:volume`, and its Cycles test uses `cycles_principled_volume` under `outputs:cycles:volume`, with `MaterialBindingAPI` applied on the volume prim: without that schema USD warns about the binding and ignores it.
- 2026-11-13 — MoonRay source changes go in the pinned fork (inbox, from M325 - MoonRay Fork): MoonRay builds from the charlesangus forks pinned by commit (`NATRON_MOONRAY_COMMIT` in `tools/ci/local/Dockerfile`) with no build-time patches. Any MoonRay change this milestone needs, the render-context override included, goes on fork branch `natron/v2026.29.1`: push the submodule fork, bump its gitlink in charlesangus/openmoonray, then bump the pin. Never add a `sed`/patch step to `build-moonray.sh`.
- 2026-11-29 — Shading routes confirmed (M347.P1.T1). One `UsdShadeMaterial` carries three volume outputs, each read only by its renderer's render context: `outputs:cycles:volume`, `outputs:moonray:volume` and `outputs:glslfx:volume` (Storm's own context, `HdStRenderDelegate::GetMaterialRenderContexts` = `glslfx`). No universal output, so a renderer missing its context draws its default volume.
  - MoonRay: hdMoonray reads `outputs:moonray:volume` through its own `GetMaterialRenderContexts` override, fork commit 5f37882 "Read the moonray material render context" on `natron/v2026.29.1`, which the pin (openmoonray d81ac73 → hdMoonray gitlink 5ea41dc) contains. That override, not the universal context, carried the audit's `BaseVolume`. The pin does not yet contain c70a34e (`field:emission` → `emission_grid`, branch `natron/m345-volumes`), so until M345 - VDB Rendering Fixes lands MoonRay's emission follows the density grid.
  - Storm: takes a custom volume shader. `hdSt/shaders/volume.glslfx` ray-marches with the material's `float extinctionFunction(vec3)`, `float scatteringFunction(vec3)`, `vec3 emissionFunction(vec3)` and `float phaseFunction(vec3, vec3)`; `fallbackVolume.glslfx` is the default when no material is bound (extinction = density field, scattering = 0.18 × extinction, emission field, isotropic phase). Fields reach a custom shader through `HwFieldReader_float` nodes (Sdr role `field`, `usdHydra/shaders/shaderDefs.usda`, input `fieldname`) connected to shader inputs, read in GLSL as `HdGet_<input>(p)`. **Storm limit:** extinction and scattering are scalar, so absorption and scattering cannot be coloured and the phase function gets no anisotropy weighting per channel; in-scattering only comes from Storm's lights (none in a scene without lights or headlight). Storm therefore takes the luminance of the coloured coefficients, and gives the volume its hue with a soft fill emission of Colour where the density is.
  - Others' exposure (Gaffer's Cycles nodes and the local pyro volume shader reference in `.local/docs`): density scale, scattering colour, absorption colour, anisotropy, emission intensity and colour, grids named by field. Matches the shared control set.

  | Control | Cycles `principled_volume` (`scene/shader_nodes.cpp` `PrincipledVolumeNode`, `kernel/svm/closure.h`) | MoonRay `BaseVolume` (`dso/volume/Base/attributes.cc`, `BaseVolume.cc`) | Storm `natronVolume.glslfx` (`hdSt/shaders/volume.glslfx`) |
  |---|---|---|---|
  | Density | `density` (σ scale on the grid) | `attenuation_intensity` | multiplies extinction and scattering |
  | Colour | `color` (σs = density·grid·colour) | `diffuse_color` = colour / attenuation colour (0 where that is 0): MoonRay scatters `diffuse_color`·σt, so this gives Cycles' σs | scattering = luminance of σs; hue from fill emission = 0.25·density·grid·colour (nearest: scalar scattering) |
  | Absorption Colour | `absorption_color` (σt = density·grid·(colour + (1−colour)(1−√absorption))) | `attenuation_color` = colour + (1−colour)(1−√absorption), per channel | extinction = luminance of the same σt (nearest: scalar extinction, grey shadows) |
  | Anisotropy | `anisotropy` | `anisotropy` (clamped −1..1 by MoonRay; the knob's range is −1..1) | Henyey-Greenstein phase with the same g |
  | Emission Strength | `emission_strength` ← `cycles_math` multiply(strength, `cycles_attribute`(emission grid).Fac): grid-driven like MoonRay, where plain Cycles emission is uniform | `emission_intensity` | multiplies the emission field |
  | Emission Colour | `emission_color` | `emission_color` | colour of the emission |
  | Density Grid | `density_attribute` | none: MoonRay reads the volume's `field:density` only (`Volume.cc`); tooltip says so | `HwFieldReader_float` `fieldname` |
  | Emission Grid (empty = density grid) | `cycles_attribute` `attribute` | none: `field:emission` when bound (after c70a34e), else the density grid | `HwFieldReader_float` `fieldname` |

  Sources: `build/f1-merge-cycles/src/scene/shader_nodes.cpp` (sockets), `kernel/svm/closure.h` (σ formulas), `hydra/material.cpp` (parameter match: socket name case-insensitive or exact UI name; terminal output `Volume`); `.local/tmp/m650-openmoonray/moonray/moonray/dso/volume/Base/attributes.cc` and `BaseVolume.cc`, `PathIntegratorVolume.cc:731`; `build/forks/hdMoonray/lib/hydramoonray/RenderDelegate.cc`, `Material.cc`, `Volume.cc`; the bundled `lib/usd/hdSt/resources/shaders/fallbackVolume.glslfx` and `volume.glslfx`, `usdHydra/resources/shaders/shaderDefs.usda`.
- 2026-11-30 (user) — Storm's brightness-plus-glow colour is accepted as a viewer preview (Cycles and MoonRay are the colour reference). A missing material grid warning is added in M347 itself. MoonRay's Emission Grid follows density until M345 - VDB Rendering Fixes lands its fork fix; accepted.
- 2026-11-30 (PM) — The missing-grid warning lives on USDAssignMaterial (7d3a0ee567): USDVolumeMaterial is a scene source with no input stage, so it can't see the volume; USDAssignMaterial has both. Volumes inside native instances are not checked.
- 2026-11-30 (PM) — Storm only rebuilds a volume's shader on DirtyMaterialId, and material edits never dirty the volumes bound to it; the ctest passed only because it made a fresh engine per render. Fixed by a Storm scene-index filter (StormVolumeMaterialFilter) that dirties volume bindings on material change, registered in HydraRender and the viewer; the ctest now keeps one engine.
- 2026-11-30 (PM) — Storm root cause: a knob edit arrives as a re-add of the material (sublayer resync), so HdStMaterial kept the first render's volume params; the filter now removes then re-adds a bound material (359f188a27, + unit test). The GUI's cyan red look was the test's white Absorption Color (no absorption); the red look now uses black and asserts red > green/blue per renderer (18b64b734c). gate3d + GUI rerun green (usd_volume_material 52/52, usd_volume_node 37/37, 7 ctests). Red renders sent for sign-off; Needs: response.
- 2026-11-30 (user) — Screenshots approved (panel and the corrected red renders).
- 2026-11-30 (PM) — Merged into feature/f1-vdb-volumes via PR #424 (review r1 6 fixed; final1 + PR CI green).
