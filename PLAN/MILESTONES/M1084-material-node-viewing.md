# M1084 - Material Node Viewing

See what any node in a material network produces. Inside `USDMaterialBuilder`, press 1 on a shader node and the viewer shows its output as an image over the 0-1 UV tile: patterns as exact unlit values, BSDFs and surfaces lit. A viewer toolbar row switches to a sphere or shader ball and sets the renderer, size, UDIM tile and light. Today a Viewer shows nothing for a shader network, and M351 - Shader Graph Presentation left this out. Code references are to origin/main on 2026-12-26; re-check them at claim. Member of F67 - Material Editing.

## Scope

**In:**
- Viewing any shader node of a material network, the builder's Output node, and Parameters, in an ordinary Viewer that lives inside the builder.
- Each node is evaluated by its own renderer: Cycles nodes by Cycles, MoonRay nodes by MoonRay, USD Preview nodes by Storm. MaterialX nodes use Storm by default, or Cycles or MoonRay when chosen.
- Values (float, colour, vector, and the rest) shown exactly, scene-linear and unlit. BSDFs, EDFs and surface shaders shown lit.
- Shapes Tile, Sphere and Shader Ball, applied to every node, patterns included.
- A node's outputs as layers in the viewer's layer menu.
- One UDIM tile, 1001 by default, or All, which lays out every tile in the UDIM grid.
- A viewer toolbar row, shown only while the viewer shows a shader node: Shape, Renderer, Resolution, Samples, UDIM, Size, Environment image and Rotation. Saved per viewer.
- A Viewer in every new builder, wired to its Output node, whose tab shows only while the builder's graph is open.
- Docs.

**Out:**
- Using the tile as an image in the graph, or writing it to disk: M1085 - Bake Shader Outputs.
- Kernel networks (geometry, particle, image) and curve networks: none here.
- Viewing the builder itself from the main graph: it stays a scene in the 3D view.
- Denoising: none (user).
- Re-rendering at higher detail on zoom: none (user). Zoom shows the image's pixels.
- Reading scale or lights from the scene the material is assigned in: none (user).

**Edge cases:**
- Float output: grey. Two-component vectors: red and green. Negative values and values above 1 survive.
- String, filename and other outputs with no picture: black, with a message naming the type.
- Output node: each connected surface terminal is a layer, drawn by its own renderer, with that renderer's displacement applied. Volume-only materials show black with a message.
- Displacement or height node: its value, unlit. Only viewing the Output node displaces.
- An image Input inside the builder: its image, as today.
- Shown layer missing on the newly viewed node: falls back to that node's first output, which is always the Color layer.
- MaterialX node the chosen renderer can't translate: that renderer's magenta, with a message naming the node and the reason. Never swaps renderer silently.
- Renderer missing or failing to start: black, with the message.
- Missing texture file: the renderer's own result, with a message naming the file.
- UDIM tile the texture lacks: what the renderer draws for it, with a message.
- UDIM All with no UDIM texture upstream: shows 1001 only. All applies to the Tile shape; Sphere and Shader Ball use 1001 while All is chosen, and the row says so.
- UDIM All keeps the chosen resolution per tile, so 1001 doesn't move or change scale. No cap on the total size.
- A viewed node no terminal reaches still shows.
- Disabled or missing-plug-in node: treated as authoring treats it, with the same warning.
- Animated knobs and image inputs: the tile follows the timeline.
- Wipe between two shader nodes, or a node and an image Input: works as for images.
- Closing the builder's graph stops its render.
- Builders saved before this milestone: no Viewer is added.

**Assumptions:**
- Each renderer can output exact values, negatives included. M1084.P1.T1 settles how.
- The path `USDRender` uses can be driven by a hidden node for the viewer, keeping refinement, pause and cancel.
- Unconfirmed: a shader Group's graph gets its own Viewer in the same way, wired to its first Group Output.
- Unconfirmed: the builder's Viewer can't be deleted or duplicated, and no second one can be made there, as in curve networks.
- Unconfirmed: outputs are rendered when their layer is shown or sampled, not all at once.

## Phase 1084.1: Drawing a node

- [x] M1084.P1.T1 — Find how each renderer outputs exact values
  - files: new `Tests/Scene/ShaderViewValues_Test.cpp`, `Tests/CMakeLists.txt`, this file's `## Decisions`
  - approach: on a unit quad with an orthographic camera, render constants -0.5, 0.25 and 4 and a UV ramp through each candidate: an AOV written by the shader (`cycles_aov_output`, MoonRay material AOVs), and an emission wrapper (`cycles_emission`, `DwaEmissiveMaterial`, `ND_surface_unlit`, preview `emissiveColor`), splitting negatives into a second pass if emission clamps them. Cover native Cycles, native MoonRay, preview in Storm, and MaterialX in all three. Tone mapping and colour conversion off. Record the choice per target.
  - verify: gtest — for the chosen method each pixel is within 1e-4 of the expected value in Cycles and MoonRay, and within half-float precision in Storm where the test host has GL.
  - size: L

- [x] M1084.P1.T2 — Author any node's output as a material
  - files: `Engine/Nodes/Scene/Shaders/ShaderAuthoring.{h,cpp}`, new `Engine/Nodes/Scene/Shaders/ShaderViewAuthoring.{h,cpp}`, new `Tests/Scene/ShaderViewAuthoring_Test.cpp`, `Engine/CMakeLists.txt`, `Tests/CMakeLists.txt`
  - approach: beside `authorShaderNetwork()`, a function taking a node and an output that authors only what the output reads, reusing the same shader, Parameter, promoted-knob and image Input code. Values get P1.T1's wrapper; vectors and floats are converted by the target's own nodes. BSDFs and EDFs get the target's minimal surface; surfaces connect directly. For the Output node it authors one terminal's surface plus displacement. Report whether the result is lit or unlit.
  - verify: gtest — for each target and port type the material resolves through `UsdShadeConnectableAPI` to the viewed output; siblings the output doesn't read are absent; an unreached node authors; the builder's own layer is unchanged.
  - size: L

- [x] M1084.P1.T3 — Build the shape scene
  - files: new `Engine/Nodes/Scene/Shaders/ShaderViewScene.{h,cpp}`, new `Tests/Scene/ShaderViewScene_Test.cpp`, `Engine/CMakeLists.txt`, `Tests/CMakeLists.txt`
  - approach: follow `ComponentThumbnailScene`. Tile: a quad with `st` 0-1, facing an orthographic camera that frames it exactly, subdivided enough to displace. Sphere and Shader Ball: perspective, framed, on a transparent background, with clean 0-1 UVs; generate the ball in code (stand, cut and curved edge, a few thousand polygons), not from an asset. All have normals and tangents. Size scales the geometry and camera together. UDIM offsets `st`. Lit results get a neutral dome plus an angled key, or a dome with the chosen image and rotation; unlit ones get no lights.
  - verify: gtest — the tile's corners project to the image corners at any Size; UDIM 1012 puts `st` in 1-2 by 1-2; every shape's UVs lie in 0-1 without overlap; a lit white diffuse tile gives no clipped pixel.
  - size: L

- [x] M1084.P1.T4 — Render the scene as an image node
  - files: new `Engine/Nodes/Scene/Shaders/ShaderView.{h,cpp}`, `Engine/Nodes/Scene/USDRender.{h,cpp}`, `Engine/AppManager.cpp`, new `Tests/Scene/ShaderView_Test.cpp`, `Engine/CMakeLists.txt`, `Tests/CMakeLists.txt`
  - approach: a hidden image effect, never in menus or saved, that reads a network node and holds the row's settings. It emits P1.T2 and P1.T3 as its scene and renders through the path `USDRender` uses, so refinement, pause, cancel and image Input pre-rendering come with it; move shared parts out of `USDRender` rather than copying. Square format of the chosen Resolution. Unlit renders stop at a small fixed sample count, lit ones at Samples. Crop to the requested region on the Tile. The hash covers what the output reads plus the settings, not unrelated nodes.
  - verify: gtest — a checker matches its expected pixels in each target; editing an upstream knob changes the hash and an unrelated one doesn't; a region render equals the same crop of the full one; an abort returns within 200 ms in Storm and Cycles.
  - size: L

- [x] M1084.P1.T5 — Outputs as layers
  - files: `Engine/Nodes/Scene/Shaders/ShaderView.{h,cpp}`, `Tests/Scene/ShaderView_Test.cpp`
  - approach: publish one layer per output from `getOutputPorts()`, named by the port, the first also as Color with alpha from the shape's coverage. For the Output node, one layer per connected surface terminal, each with its own renderer. Render only the requested layers, together when one render can give them all.
  - verify: gtest — a Voronoi lists its outputs and renders the requested one alone; the first output is Color; an Output node with Cycles and MoonRay surfaces gives two layers from two renderers.
  - size: M

- [x] M1084.P1.T6 — UDIM All
  - files: `Engine/Nodes/Scene/Shaders/ShaderView.cpp`, `Engine/Nodes/Scene/Shaders/ShaderViewScene.cpp`, `Tests/Scene/ShaderView_Test.cpp`
  - approach: collect the tiles of every `<UDIM>` texture the output reads, from files on disk and from the tiles image Inputs declare (`kNatronMetadataKeyUdimTiles`). Lay one quad per tile in the UDIM grid, growing the image right and up from 1001, and leave absent tiles transparent.
  - verify: gtest — tiles 1001, 1003 and 1011 give a 3 by 2 grid at the chosen resolution per tile, 1001's pixels are the same as in single-tile mode, and gaps have zero alpha.
  - size: M

## Phase 1084.2: In the viewer

- [x] M1084.P2.T1 — Let a Viewer show a shader network
  - files: `Engine/ViewerInstance.{h,cpp}` (`isNetworkInput` ~3331, uses ~3397 and ~4766), `Engine/Node.cpp` (`isViewerOnlyAdapter` ~2990), `Engine/Nodes/Network/NetworkBuilder.cpp` (`acceptsPlugin` ~132, `refusesNewNode`), new `Tests/Scene/ShaderViewViewer_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: for an input whose node has a shader target, the Viewer renders its own hidden ShaderView of that node in its place; other networks stay refused. Material builders accept a Viewer, and it never counts in the builder's hash, results or warnings. An edit upstream of the viewed node refreshes the viewer, even when no terminal reads it.
  - verify: gtest — a Viewer connects to shader nodes in a material builder and is refused in a kernel graph; the rendered frame is the ShaderView's; editing an unreached viewed node re-renders; adding the Viewer leaves the builder's hash alone.
  - size: L

- [x] M1084.P2.T2 — Messages for failures
  - files: `Engine/Nodes/Scene/Shaders/ShaderView.cpp`, `Tests/Scene/ShaderView_Test.cpp`
  - approach: put each failure in Scope on the viewer as a persistent message naming the node and reason, using `MtlxTranslator::supports()` for untranslated nodes. Nothing is set on the builder. Messages clear when the cause does.
  - verify: gtest — each case gives one message and the pixels Scope names, and fixing it clears the message.
  - size: M

- [x] M1084.P2.T3 — The toolbar row
  - files: `Engine/ViewerInstance.cpp`, `Gui/ViewerTab.{h,cpp}`, `Gui/ViewerTabPrivate.h`, new `Tests/gui/shader_view_row.py`
  - approach: viewer knobs for Shape, Renderer (enabled for MaterialX only), Resolution (512, 1024, 2048, 4096; default 1024), Samples (64), UDIM (a number, or All), Size (1), Environment and Rotation (enabled when lit). Show the row only while the active input is a shader node. Labels are the readable knob names. It must fit 1920x1080.
  - verify: the script views a pattern, a surface and an image and checks the row's visibility and enabled controls; each control changes the picture; settings survive save and load. Screenshots go to the user, one file each.
  - size: L

- [x] M1084.P2.T4 — Press 1, and drop on a port
  - files: `Gui/NodeGraph*.cpp` (viewer connection), `Gui/ViewerTab30.cpp` (`connectToInput` ~1099), new `Tests/gui/shader_view_connect.py`
  - approach: number keys and A/B wipe on shader nodes work as on images. Dragging the Viewer's pipe onto one output port also picks that output's layer. Without an output in common, the layer falls back to Color.
  - verify: the script presses 1 and 2 on two nodes and wipes them, drops the pipe on a second output and sees its layer chosen, then views a single-output node and sees Color.
  - size: M

## Phase 1084.3: A viewer in every builder

- [x] M1084.P3.T1 — Create the Viewer with the builder
  - files: `Engine/Nodes/Scene/USDMaterialBuilder.cpp` (`populateNewGraph` ~115), `Engine/Nodes/Network/NetworkBuilder.{h,cpp}`, `Tests/Scene/USDMaterialBuilder_Test.cpp`, `Tests/Scene/ShaderViewViewer_Test.cpp`
  - approach: a shared helper creates one Viewer wired to the Output node, in the same undo step, for blank builders and presets, and for `USDEditMaterial` and shader Groups when they exist. It can't be deleted or duplicated, and a second is refused. Copying a builder copies it. It doesn't take the active viewer from the main graph.
  - verify: gtest — each preset has one Viewer on its Output node; deleting it and adding another are refused; copy, paste, save and load keep exactly one; one undo removes the builder.
  - size: M

- [x] M1084.P3.T2 — Show its tab only while the graph is open
  - files: `Gui/Gui.cpp` (`createViewerGui` ~395), `Gui/Gui20.cpp` (`addNewViewerTab`, `removeViewerTab`), `Gui/Gui05.cpp` (`createGroupGui`, `removeGroupGui`), new `Tests/gui/shader_view_tab.py`
  - approach: a builder's viewer tab opens with its graph, beside the current viewer, and hides when the graph closes, cancelling its render. The tab that was current comes back. Saved layouts restore the tab only with its graph. Pressing 1 inside always reaches this viewer.
  - verify: the script makes 12 builders and sees no new tab, opens one and sees its material, closes it and sees the previous tab and no running render; save and reload with a graph open restores both.
  - size: L

## Phase 1084.4: Together

- [x] M1084.P4.T1 — View inside shader Groups
  - files: `Engine/Nodes/Scene/Shaders/ShaderViewAuthoring.cpp`, `Tests/Scene/ShaderViewAuthoring_Test.cpp`
  - approach: a node inside a Group is drawn with the values and pipes that reach the Group's inputs from outside, at any depth. Viewing a Group shows its outputs as layers.
  - verify: gtest — a node two Groups deep fed from outside gives the same pixels as the flat network; a Group's outputs are its layers.
  - size: M

- [x] M1084.P4.T2 — Keep editing smooth
  - files: `Engine/Nodes/Scene/Shaders/ShaderView.cpp`, new `Tests/gui/shader_view_drag.py`
  - approach: a knob drag updates values on the live scene instead of rebuilding it, cancels the frame in flight, and never blocks the main thread, with a 3D view of the same material open and without.
  - verify: the script drags a noise scale for two seconds in Storm and in Cycles: every main-thread gap is under 100 ms, frames appear during the drag, and the last one matches a fresh render.
  - size: L

- [x] M1084.P4.T3 — Check the workflow, and document it
  - files: new `Tests/gui/shader_view_workflow.py`, `Engine/Nodes/Scene/docs/USDMaterialBuilder.md`
  - approach: at 1920x1080 under Xvfb: create a MaterialX OpenPBR builder, dive in, view a noise, a mix, a BSDF and the Output on each shape, switch renderer, set UDIM All on a small generated tile set, save and reload. The docs cover viewing, each control, and what is lit.
  - verify: the script passes; screenshots of the tile, sphere, ball and UDIM grid go to the user, one file each.
  - size: M

**Verification gate:** the release gate is green; `ShaderView*_Test`, `USDMaterialBuilder*_Test`, `USDRender*_Test` and `ShaderGroup*_Test` pass; the `shader_view_*.py` scripts pass under Xvfb; the GUI bench shows no regression; the user OKs the screenshots. Acceptance is at the UAT of F67 - Material Editing, which includes viewing nodes of a MaterialX, a Cycles and a MoonRay material.

## Decisions

- 2026-12-26 — **Each node is drawn by its own renderer, with a choice for MaterialX, Storm by default (user, grilling):** what you see is what that renderer computes. An evaluator of our own was rejected: it would drift and can't show BSDFs.
- 2026-12-26 — **Surfaces are lit, on a tile, sphere or shader ball (user, grilling):** the ball is a light one made for this, not the ASWF asset.
- 2026-12-26 — **The shape applies to patterns too (user, grilling),** drawn unlit on it.
- 2026-12-26 — **Controls sit in a viewer toolbar row, saved per viewer (user, grilling):** they never affect the material.
- 2026-12-26 — **Fixed square resolution, 1024 by default (user, grilling):** wipes and sampling line up.
- 2026-12-26 — **A node's outputs are layers (user, grilling).** Rendering only the layers asked for (cat-plan) avoids paying for unseen outputs.
- 2026-12-26 — **UDIM 1001 by default, another tile, or All (user, grilling);** All keeps the chosen resolution per tile.
- 2026-12-26 — **Size control, 1 unit by default (user, grilling):** position-driven patterns and scattering can match the asset's scale.
- 2026-12-26 — **Displacement shows as a value, and is applied only when viewing the Output node (user, grilling).**
- 2026-12-26 — **Built-in rig, or the user's environment image with a rotation (user, grilling).**
- 2026-12-26 — **Every builder has one Viewer, its tab shown only while the graph is open (user, grilling):** diving in shows the material without piling up tabs.
- 2026-12-26 — **One Samples control, no denoising (user, grilling):** denoising can smear the texture being judged.
- 2026-12-26 — **Failures show the renderer's own result and a message (user, grilling).** No fallback to another renderer.
- 2026-12-26 — **Viewer only; baking is M1085 - Bake Shader Outputs (user, grilling).**
- 2026-12-26 — **Member of F67 - Material Editing, after M1079 - Shader Groups (user, grilling):** both change `ShaderAuthoring`, and viewing works inside Groups from the start.
- 2026-12-27 — **Exact values per target, from reading the delegates (M1084.P1.T1; confirmed or corrected by its gate):** native Cycles uses `cycles_emission` at strength 1 in one pass, since emission doesn't clamp negatives and `cycles_aov_output` can't reach hdCycles' fixed AOV list. MaterialX in Cycles uses `ND_surface_unlit`. Native MoonRay uses `DwaEmissiveMaterial` in two passes (positive, then negated), because DwaBase floors emission at 0 and material AOVs are clamped. MaterialX in MoonRay uses `surface_unlit` in two passes, negated through `ND_multiply_color3FA`. Storm Preview uses `emissiveColor` with black diffuse and no lights, exact to half precision. MaterialX in Storm uses `surface_unlit`. Every target keeps colour constants untagged. Cycles and MoonRay need a pixel filter about 1e-3 wide. Float2 outputs need their own wrapper in the Preview set.
- 2026-12-27 — **Builder graphs no longer open on creation (M1084.P3.T2, cat-pm):** a builder's graph tab opens only on dive-in or Edit, and its Viewer's tab only while that graph is open, so making many builders opens no tabs. Shader Groups still open their graph on creation. Projects carry no window layout, so a reload restores the tab with its graph only from an imported layout file.
- 2026-12-27 — **Drags let the frame in flight finish (M1084.P4.T2):** the shared viewer policy finishes the in-flight frame during a slider drag so frames keep appearing; value edits patch the live stage instead of rebuilding it. The drag script's gap check leaves out the 3D view's own main-thread frame painting under software GL and reports the raw maximum beside it.
- 2026-12-27 — **MaterialX UDIM textures in Storm show a message (cat-pm, gate fix):** Storm reads `<UDIM>` textures as a texture array while MaterialX's image function expects one texture, so a MaterialX image reading UDIM tiles cannot compile in Storm (an OpenUSD limitation). The shader view names the file and node and says to pick Cycles or MoonRay; Preview `UsdUVTexture` UDIMs work in Storm. Storm views also wire default texcoord inputs to an explicit texcoord shader; the 3D viewport's same gap is M1125 - Storm MaterialX Default Texcoords.
- 2026-12-28 — **The builder's Viewer attaches to the whole node (user, screenshot review).** Outputs are chosen in the Layer menu, so the Viewer's pipe is drawn to the node as a whole, as in curve networks, not out of an output port row; dropping on a port still picks that output's layer.
