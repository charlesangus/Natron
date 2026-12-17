# M363 - Geometry Display Extras

The SOP display features left out of F15 - Native Geometry (user, M54 - SOPs-Style Geometry grill, 2026-11-08): template display of another geometry node alongside the displayed one, and attribute visualisers (colour ramps that recolour the displayed surfaces, plus vectors and text from chosen attributes). Template geometry, vectors and markers are drawn as guide prims in the viewer-private session layer, like M376 - Geometry Display's core toggles, with no second GL pass. Surface colouring is a viewer-only override on the viewer's own scene-index filter, which no render or export sees.

M358 - Geometry Bridges And Display, M376 - Geometry Display and M607 - Geometry Marker Controls are merged on main. Template display uses M607's Template category (`ViewerMarkerOptions::resolved`, `Engine/ViewerMarkers.h`). Guides go to `GeoSceneIndex::overlay()` when Storm serves the geometry, and otherwise to `GeoDisplay`'s anonymous guide layer (`Gui/GeoDisplay.cpp` ~:3012). Number and value text stays on the `GeoDisplay::paintLabels` path. Colour visualisers go through `SceneDrawFilter` (`Engine/Nodes/Scene/SceneDrawFilter.cpp`), which sits after the merge of the stage, `GeoSceneIndex` and its overlay (~:81-84) for every renderer, so it reaches both the Storm-index and the stage-served geometry.

Acceptance sketch:
- Flagging a node as template shows its geometry in wireframe behind the displayed node's; flagging another node in the same group moves the template there.
- A Colour visualiser repaints the displayed surfaces from a float attribute through a ramp, a Marker visualiser draws a vector attribute as lines, and turning the visualiser off restores the original look exactly.
- Storm renders USDPreviewSurface's "Multiply By Primvar" (deferred from M376.P2.T5, user 2026-11-12): M376 authors it only in the `cycles` render context; Storm needs a MaterialX duplicate on `outputs:mtlx:surface` (`ND_UsdPreviewSurface_surfaceshader`, `ND_geompropvalue_color3`, `ND_multiply_color3`, `ND_image_color3`) covering every input and texture.

## Scope

**In:**
- An exclusive per-group Template Display flag on geometry-output nodes. Flagging one node clears it on the other nodes in its group as one undoable edit; the menu action has a rebindable shortcut with no default key.
- The viewer evaluates the group's template node at the shown frame and draws it as a wireframe guide plus Template-category markers.
- Viewer-level visualisers saved with the project: Colour (Ramped / As Is) repaints the displayed node's mesh, curves and points prims through a viewer-only displayColor override and material bypass; Marker draws Vector lines and Text labels. A Show Visualisers toggle sits on the display bar.
- A MaterialX `outputs:mtlx:surface` copy of the USDPreviewSurface network whenever a primvar multiply is on.

**Out:**
- Footprint display as a separate flag (Template Display covers it).
- Selectable templates: M361 - Geometry Point Editing's picking stays on the displayed node.
- Node-scoped visualisers, Tag and Volume visualisers, trails; no milestone.
- A custom ramp editor (presets only); no milestone.
- Visualisers on template geometry.
- Recolouring volumes and packed/instanced prototypes (shared prototype prims keep their look).
- MaterialX for USDMaterialBuilder networks, and for materials with no multiply.

**Edge cases:**
- A template node outside the viewed node's group, or not geometry, is not drawn. When the viewed node is itself the template, it draws only as displayed. A template node that fails to evaluate is skipped and its error stays on the node.
- More than one node flagged (from a script or an old file): setting the flag clears the others; on load the viewer draws the first in node order.
- Playback: the template detail is held with the frame via `GeoViewerLayer::serveFrame`/`showFrame`.
- A missing visualiser attribute draws nothing and shows a one-line message in the panel; for a Colour visualiser the surfaces keep their original look.
- Auto range on a constant attribute gives the ramp's middle colour. Ints ramp as floats, strings are Text-only, vectors go through a reduction (Length, Component X/Y/Z, Component Sum).
- Colour interpolation: Point class → vertex, Primitive → uniform, Vertex → faceVarying, Detail → constant. On curves and points prims, Vertex class maps the way the convert already maps vertex attributes there.
- GeomSubset children's material bindings are bypassed too, so per-face materials repaint.
- Only the first active Colour visualiser paints surfaces; later active ones are ignored and the panel says so.
- 10M points: colours built in parallel and cached by detail identity + settings. A ramp, range or colour change rewrites only displayColor values (one `primvars/displayColor` dirty per prim, no binding notice, no prim re-added). A Vector size change rewrites only widths. Toggling dirties `primvars/displayColor` + `materialBindings` and adds or removes the private material, with no gprim removed or re-added.
- Text keeps the existing per-frame label cap.
- Multiply with a live texture: the MaterialX image reads the same asset path.

**Assumptions:**
- The bundled USD has `PXR_MATERIALX_SUPPORT_ENABLED` (Storm contexts {glslfx, mtlx}, `hdSt/renderDelegate.cpp:566-573`), and hdMtlx + MaterialX libs + defs ship in the AppImage; unverified under CI lavapipe.
- No other bundled delegate reads `outputs:mtlx:surface` first (hdMoonray unchecked).
- Storm and Cycles both shade a universal UsdPreviewSurface whose diffuseColor comes from a UsdPrimvarReader_float3 of displayColor at vertex, faceVarying, uniform and constant interpolation. hdMoonray's viewport support for primvar readers is unchecked.
- `Node::getLastGeometrySummary` (`Engine/Node.h:1909`) lists attribute names/classes, or can cheaply.

## Phase 363.1: Template display

- [x] M363.P1.T1 — Exclusive Template Display flag on geometry nodes
  - files: `Engine/Node.cpp`/`.h` (beside previewEnabled ~:4338), `Engine/NodeGroup.cpp`/`.h` (group-scoped clear helper), `Gui/NodeGraph35.cpp` (right-click menu), `Gui/NodeGui.cpp`/`.h` (indicator), `Gui/GuiApplicationManager10.cpp` (keybind), `Tests/GeoDisplayFlags_Test.cpp` (new), `Tests/CMakeLists.txt`
  - approach: add a persistent, hash-exempt, non-animated, evaluate-on-change-off bool knob `templateDisplay` ("Template Display"), created only when `getOutputDataKind()` is geometry, secret on the Node page so every edit goes through one path; tooltip never names another app. `NodeCollection::setTemplateNode(node or null)` sets it on one node and clears it on every other node in the collection; a script setting the knob goes through the same clear in the knob-changed handler, except during project load and undo/redo. A node graph menu action "Template Display" toggles the single selected geometry node (disabled with zero or several selected) and pushes the set and the clears as one undo command; its shortcut is rebindable with no default key. NodeGui draws a ring indicator refreshed on knob change, with a test hook that reports indicators.
  - verify: gtest — the knob exists on GeoPrimitive and not on Blur, survives save/load, toggling leaves the node hash unchanged; setTemplateNode(B) after A clears A; a script setValue(True) on C clears B; nodes in another group untouched. Xvfb GUI script — the menu action on B with A flagged leaves only B flagged and the hook reports one ring; one undo restores A.
  - size: M
- [x] M363.P1.T2 — The viewer evaluates the group's template node and serves it with the frame
  - files: `Engine/ViewerInstance.cpp` (evaluateGeometryInput ~:4731), `Engine/Nodes/Geometry/GeoViewerLayer.h`/`.cpp`, `Tests/Scene/GeoViewerLayer_Test.cpp`
  - approach: after the displayed detail, find the flagged node in the viewed node's NodeCollection (first in node order if several; none when the viewed node is the flagged one), evaluate it via evaluateGeometry at the same time and view, catching its failure. Hand an optional {node, detail, hash} template entry to GeoViewerLayer with the frame; showFrame swaps the displayed detail and the template in one step; add getTemplate(). Add a `natronGeoTemplateNode` viewer property (script name or empty).
  - verify: gtest — frames served with different templates show the matching template on showFrame; a non-sequential serve drops the held template. Xvfb — flagging a second GeoPrimitive sets the property to its name, flagging a third switches it, unflagging empties it.
  - size: M
- [x] M363.P1.T3 — The template draws as wireframe guides with Template markers
  - files: `Gui/GeoDisplay.h`/`.cpp`, `Gui/SceneDisplayBar.cpp`, `Tests/gui/m363_template_display.py` (new)
  - approach: guide-purpose linear basisCurves of the template's unique polygon edges plus its curves, and guide points for point-only partitions, built in parallel and rebuilt only when the template hash changes, in a subdued template colour at the category lineSize. Run the existing marker builders with `options.markers.resolved(eViewerMarkerCategoryTemplate)`, prim names under one template prefix. Picking ignores template prims; the depth test hides wires behind displayed surfaces.
  - verify: sphere displayed + box templated — getGuideSummary has a box wire prim with 12 segments; Template point numbers label 8 points while the displayed node's numbers are off; a click on the box picks nothing; unflagging removes the prims; a templated 1M-point grid keeps the viewer interactive (stall monitor <100 ms); screenshot.
  - size: L

## Phase 363.2: Attribute visualisers

- [x] M363.P2.T1 — Visualiser model saved on the viewer
  - files: `Engine/ViewerVisualisers.h`/`.cpp` (new), `Engine/ViewerInstance.h`/`.cpp`, `Tests/ViewerVisualisers_Test.cpp` (new), `Tests/CMakeLists.txt`
  - approach: `GeoVisualiser` — common: name, active, type Colour|Marker, attribute, class Auto|Point|Vertex|Primitive|Detail; Colour: mode Ramped|As Is, range mode Auto|Min and Max|Center and Width, min/max/centre/width, outside Clamp|Roll Cyclically|Black Out, vector reduction, ramp preset; Marker: style Text|Vector, vector colour Fixed|Ramped Length, fixed colour, M607 visibility mode. The list is JSON in a hidden persistent string knob `visualisers`, beside a bool `showVisualisers` ("Show Visualisers"). getVisualisers() returns the list; `surfaceColourVisualiser()` returns the first active Colour visualiser or none; visualisers are carried in GeoDisplayOptions.
  - verify: gtest — JSON round-trips every field, unknown fields ignored, the knob survives save/load; GeoDisplayOptions equality changes with an edit; surfaceColourVisualiser() skips inactive entries and picks the first of two active Colour ones.
  - size: M
- [x] M363.P2.T2 — Ramp evaluation over a detail attribute
  - files: `Engine/Geo/GeoAttribRamp.h`/`.cpp` (new), `Tests/GeoAttribRamp_Test.cpp` (new), `Tests/CMakeLists.txt`
  - approach: compute GfVec3f colours per detail element in parallel for a detail + visualiser + class. Auto range from a parallel min/max; range modes, outside handling, vector reductions, int-as-float; As Is copies 3-float attributes and makes 1-float grey. Presets Infra-Red, Viridis, Grey, Blue-White-Red. Return the range used.
  - verify: gtest — known values map to expected colours under each range and outside mode; constant Auto gives the middle colour; Length and Component reductions; a missing attribute gives an error and no array; 1M points give 1M colours.
  - size: M
- [x] M363.P2.T3 — Viewer-only display overrides on SceneDrawFilter (displayColor + material bypass)
  - files: `Engine/Nodes/Scene/SceneDrawFilter.h`/`.cpp`, `Engine/Nodes/Scene/SceneDisplayOverrides.h`/`.cpp` (new), `Tests/SceneDrawFilter_Test.cpp`, `Tests/Scene/SceneDisplayOverrideStorm_Test.cpp` (new, on the `GeoSceneIndexStorm_Test.cpp` harness, built under `SceneDrawFilter::EngineScope`), `Tests/CMakeLists.txt`
  - approach: add a third layer to SceneDrawFilter beside the rules and the polygon budget: `SceneDisplayOverrides`, a map gprim path → {displayColor VtVec3fArray, interpolation}, set with `applyDisplayOverrides(overrides)` under the viewer lock between renders like applyBudget(). GetPrim of an overridden prim uses HdContainerDataSourceEditor to replace `primvars/displayColor` (value, interpolation, role color) and the whole `materialBindings` container with allPurpose → a private material, on the prim and its geomSubset children. The private material is served under a reserved root (`/__NatronViewerOverrides/surfaceColour`) while any override exists: UsdPreviewSurface with diffuseColor ← UsdPrimvarReader_float3(displayColor), roughness 1, no specular (not the Storm fallback, which off Storm ignores displayColor). Notices are diffed against the previous overrides: new/removed prims → displayColor + materialBindings dirties plus PrimsAdded/Removed for the material prim only; values-only → one displayColor dirty. Clearing returns every locator to the input's data source. Count notices for tests. Only SceneViewport calls applyDisplayOverrides; render-engine and id-pass filters never receive overrides, and nothing is authored to any Sdf layer.
  - verify: gtest on a retained input mesh with a bound material and a geomSubset — overridden GetPrim shows the override colour and interpolation and binds the private material on mesh and subset; a values-only change sends exactly one displayColor dirty and no add/remove; clearing gives data equal to the input's at every locator; a second filter on the same input sees nothing. Storm pixel test — a camera-filling quad bound to a red-diffuse material with a vertex-interpolated green/blue override gives a green-blue centre pixel (R<0.05); clearing gives an image byte-identical to the pre-override render; passes in the CI image like GeoSceneIndexStorm_Test.
  - size: L
- [x] M363.P2.T4 — Colour visualisers repaint the displayed surfaces
  - files: `Engine/Nodes/Geometry/GeoUsdConvert.h`/`.cpp` (partition element gather), `Gui/GeoDisplay.h`/`.cpp`, `Gui/SceneViewport.cpp` (apply beside applyBudget ~:5588), `Gui/ViewerTab.cpp` (refreshSceneRenderFromKnobs ~:2175), `Tests/Scene/GeoUsdConvert_Test.cpp`, `Tests/gui/m363_visualisers.py` (new)
  - approach: add `GeoUsdConvert::partitionElementValues(partition, class, span<const GfVec3f>)`, gathering per-detail-element colours into the partition prim's element order through the convert's own point/vertex/primitive mapping, returning array + interpolation; volume, instancer and prototype partitions skipped. With Show Visualisers on and surfaceColourVisualiser() resolvable, GeoDisplay builds per-prim overrides for the displayed convert's mesh/curves/points prims (indexPath() when served from GeoSceneIndex, the convert path when stage-served), colour arrays cached by (detail identity, visualiser settings). SceneViewport applies them to its own filter at sync; off or no visualiser applies empty overrides. Expose a `natronGeoSurfaceColourPrims` viewer property and a test hook reading the served colour at an element.
  - verify: gtest — gather on a two-partition detail puts point, vertex and primitive colours in each prim's order with interpolation vertex/faceVarying/uniform, constant for Detail. Xvfb on a 10×10 grid with a material bound and a float attribute ramped 0→1, Grey preset — hook gives min/max points the preset end colours, screen pixel at the max corner is white-ish; a range edit bumps no point version and the filter counts only displayColor dirties; toggling Show Visualisers off gives a viewer grab byte-identical to the one before turning it on; a 1M-point grid stays interactive (stall monitor <100 ms); one run under the viewer's Cycles delegate shows the ramp (centre-pixel check); screenshot.
  - size: M
- [x] M363.P2.T5 — Marker visualisers: vectors as lines, values as text
  - files: `Gui/GeoDisplay.h`/`.cpp`, `Tests/gui/m363_visualisers.py`
  - approach: Vector → guide linear basisCurves, one segment per element from pos to pos + value × vectorScale, fixed or ramped-length colour, lineSize width. Text → labels of kind `visualiser` showing the value (3 decimals, vectors in parentheses) via paintLabels, keeping the label cap and the marker visibility mode.
  - verify: v=(0,1,0) gives one segment per point ending 1 × Vector Scale above it; Text labels match the values; Near Pointer limits them to the pointer radius; a 1M-point grid stays interactive.
  - size: M
- [x] M363.P2.T6 — Visualisers panel and display-bar toggle
  - files: `Gui/SceneDisplayBar.cpp`/`.h`, `Gui/GeoVisualiserPanel.cpp`/`.h` (new), `Gui/Resources/Images/`, `Gui/CMakeLists.txt`, `Tests/gui/m363_visualisers.py`
  - approach: a Visualisers section in the Display Options popup lists visualisers (Active, Name, Type, Attribute) with Add/Remove and an editor for the selected one. The attribute menu comes from the viewed node's geometry summary; the panel shows the Auto range, the missing-attribute message, and "not painting: another Colour visualiser is active" on ignored Colour entries. A Show Visualisers button sits on the right display bar. Edits go through editViewerKnobs (undoable); fits 1920x1080.
  - verify: the script adds a Colour visualiser through the widgets and picks the attribute; the knob JSON and the surface colours change; a second active Colour visualiser shows the note; undo removes the visualiser and restores the original look; screenshot.
  - size: M

## Phase 363.3: Storm renders Multiply By Primvar

- [x] M363.P3.T1 — MaterialX copy on outputs:mtlx:surface
  - files: `Engine/Nodes/Scene/USDPreviewSurface.cpp` (beside authorCyclesSurface ~:216), `Tests/Scene/USDPreviewSurface_Test.cpp`
  - approach: when multiplies are non-empty, author ND_UsdPreviewSurface_surfaceshader to outputs:mtlx:surface, copying every input (values and time samples, as copyInput does). Rebuild each universal texture as ND_image_color3 (or _float/_vector3) reading st via ND_geompropvalue_vector2 + the texture transform; colour space from auto/raw; keep opacity-from-alpha. Each multiplied input becomes ND_multiply_color3(ND_geompropvalue_color3(primvar), colour or image). Check node names against the shipped bxdf/usd_preview_surface.mtlx and stdlib_defs.mtlx; use ND_UsdUVTexture_23/ND_UsdTransform2d where they map 1:1. Universal and Cycles networks unchanged.
  - verify: gtest with Diffuse Multiply By Primvar + a diffuse texture — ComputeSurfaceSource({mtlx}) reaches the MaterialX surface and diffuseColor is a multiply of geompropvalue displayColor and the image; every universal input has a counterpart; no multiply → no mtlx output; existing Cycles tests stay green.
  - size: L
- [x] M363.P3.T2 — Storm pixel test for the primvar multiply
  - files: `Tests/Scene/USDPreviewSurfaceStorm_Test.cpp` (new, on the `GeoSceneIndexStorm_Test.cpp` harness), `Tests/CMakeLists.txt`
  - approach: a camera-filling quad with displayColor red, white diffuse and multiply on, rendered with offscreen Storm; repeat with a small committed white texture (≤64 px); read the centre pixel.
  - verify: red (G,B<0.05) with multiply on and white with it off, in both cases; passes in the CI image like GeoSceneIndexStorm_Test.
  - size: M

**Verification gate:** CI green; release gate green with `--gui` running `Tests/gui/m363_template_display.py`, `Tests/gui/m363_visualisers.py`, `Tests/gui/m607_marker_controls.py` and `Tests/gui/m376_geometry_display.py`; ctest green including GeoDisplayFlags_Test, GeoViewerLayer_Test, ViewerVisualisers_Test, GeoAttribRamp_Test, GeoUsdConvert_Test, SceneDrawFilter_Test, SceneDisplayOverrideStorm_Test, USDPreviewSurface_Test and USDPreviewSurfaceStorm_Test; GUI bench (`tools/bench/gui/run.sh --xvfb` + `compare.py` vs a fresh main AppImage, since Gui/NodeGui* and Gui/NodeGraph* change) recorded in Decisions with no unaccepted regression; screenshots (template, surface ramp on, surface ramp off, vectors, panel) shared one file per screenshot before sign-off.

## Decisions

- 2026-12-15 — Footprint display is the same as template: no separate Footprint flag; only Template Display ships (user).
- 2026-12-15 — Colour visualisers always recolour the displayed surfaces themselves, not marker overlays: a deliberate exception to "viewer shows data exactly", because it is an explicit visualiser the user turns on. Viewer-private, so renders and exports never see it; turning it off restores the original look exactly (user).
- 2026-12-15 — Visualisers live on the viewer, not on nodes (user).
- 2026-12-15 — Template Display is exclusive per group with no default key: flagging one node clears the others in its group as one undoable edit (user).
- 2026-12-15 — Template flags are hash-exempt node knobs, so they survive renames, save with the project and undo like other knobs; the knob is secret so every user edit goes through the one exclusive, single-undo path (planner).
- 2026-12-15 — The surface override lives on the viewer's own SceneDrawFilter, not `GeoSceneIndex::overlay()` (the weakest merge input, so its displayColor and bindings would lose to the geometry's own) and not Sdf overs in the guide layer (they never reach Storm-index-served geometry). Only SceneViewport sets it, so nothing is authored anywhere. The bypass binds a private UsdPreviewSurface reading displayColor, because hdCycles' default surface ignores displayColor (planner).
- 2026-12-15 — Only the first active Colour visualiser paints surfaces; the panel flags the rest (planner).
- Note: the multiply code lives in `Engine/Nodes/Scene/USDPreviewSurface.cpp` (authorCyclesSurface ~216-282, called ~643).
- 2026-12-16 — The viewer's synchronous hover pick (it re-renders the scene on the render thread while the GUI waits) is out of scope here; it gets its own milestone that makes hover picks asynchronous. The million-element responsiveness windows in the M363 GUI tests stop hovering so they measure only M363's work (user).
- 2026-12-16 — The Cycles Hydra delegate's primvar copy now checks the length instead of only asserting it, because release builds overran the heap when a displayColor didn't fit the mesh. The fork branch is natron/m363-primvar-size-check at 624bebc410, which also copies float3 primvars at the 12-byte packed_float3 stride the attributes use (the old 16-byte copy was the overrun), and the image pin is bumped. On the Natron side, overrides and their displayColor fallback are length-checked when the expected count is known.
- 2026-12-17 (user): the six screenshots are approved (visualiser panel, Grey ramp in Storm and in Cycles, vectors, template wide and close-up).
- 2026-12-17: merged as 7ae33de55f (PR #688). The Cycles fork commit 624bebc41 that main pins lives only on the fork branch `natron/m363-primvar-size-check`, so keep that branch.
