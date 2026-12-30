# UI Tour

Natron opens with the viewer at the top left, the timeline under it, the node graph at the bottom left and the properties pane on the right. This tour assumes you already work in node-based compositors and 3D/USD packages, so it skips the basics and covers what Natron adds on top of them.

## Node graph

### Flow style

![An image chain in the Classic style beside a USD chain in the Flow style](../img/getting-started/ui-tour-flow-style.png)

Nodes come in two styles. **Classic** is the familiar box with its name inside. **Flow** is a compact body with the name beside it: inputs enter from the top, masks from the right and the output leaves from the bottom. The **Node Styles** section of the **Nodegraph** page of the preferences picks the style per kind of node.

- **Image Node Style** defaults to Classic, **USD Node Style** and **Geometry Node Style** to Flow.
- **Pipe Shape** is **Bezier** (the default) or **Straight**. Pipes between two Classic nodes are always straight.
- **Vertical Input Names** shows the input names on Flow nodes **Always** or on **Hover** (the default).
- Nodes inside shader and material networks always show their ports, whatever the style.

### Kiss

![A Blur dragged under a Constant with Ctrl held, the pipe the kiss would make previewed](../img/getting-started/ui-tour-kiss.png)

Kissing connects nodes by touching them. Hold **Ctrl** while you drag a node: the nearest free input arrow tip or output in reach previews its pipe in the preferences' **Selection** colour, as in the shot.

- **Release Ctrl** to make the connection. The drag goes on, so one drag can kiss several nodes.
- **Only free inputs kiss**: an input that is already connected is left alone.
- **Alt** at release snaps the node back to where the drag started, keeping its new pipes.
- **Esc** cancels the whole drag, its kisses and moves included. Each drag is one undo step.

### Pipe gestures

A few gestures work on pipes directly:

- **Shake** a node while you drag it to disconnect it from the nodes it leaves behind.
- **Ctrl**+click a pipe's bend point to insert a Dot there, or **Ctrl**-drag the bend point out into a Dot.
- **Drop a node** on a curved pipe, where the curve runs, to insert it into the pipe.
- **Click a port** to pick its pipe up: it follows the pointer, the next click connects it and **Esc** puts it away.

### Tab menu

![The Tab menu open over the node graph, "blur" typed into its field](../img/getting-started/ui-tour-tab-menu.png)

**Tab** opens a search menu at the pointer. It ranks its matches, learns from what you pick, and lists the menu bar's commands with their shortcuts as well as nodes.

- **Search modes**: with no leading space the query is matched fuzzily from the start of a name, so "blr" finds Blur but not DirBlur. One leading space matches anywhere in the name, and two match the letters consecutively. **Tab Menu Search Modes** in the preferences reorders the three. A query starting with `[` searches the category as well.
- **With a node selected**, the menu leaves out the kinds of node the selection can't feed, but still lists generators such as Constant.
- **Over a viewer**, Tab opens the menu for the graph that owns the viewer, and the node you pick connects to the selected node.
- **Shift-drop**: release a dragged pipe on empty space with **Shift** held, and the menu lists only the node types that can take that pipe. The node lands at the drop point. **Down**, **Up** or **Shift**+wheel moves the connection among the inputs it could feed. **Enter**, a letter key or a click keeps it, **Esc** cancels, and one undo removes the node and its wiring.

### Anchors, links and labels

![A CheckerBoard into a Dot anchor labelled Plate, and a Link to it feeding a Grade far below](../img/getting-started/ui-tour-anchors.png)

Anchors let you take a stream across a large graph without a long pipe. A **Link** stands in for an anchor wherever you need it and is named after it. Labelling a Dot makes it an anchor, so a labelled Dot can be linked to.

- **Labels**: **Shift+M**, **Shift+N** and **Shift+B** prompt for a large, medium or small label (111, 66 or 33 points on a Dot). With nothing selected they create a labelled Dot anchor. **Ctrl+M** appends to a label.
- **Link To Anchor** (**Alt+Shift+A**) lists the anchors. Pick one to create a Link to it. Renaming the anchor's label renames its Links.
- **Find**: **Alt+A** finds an anchor, **Alt+J** jumps to the anchor of the selected Link, and **Alt+L** cycles through an anchor's Links.
- **Alt+H** on a wired Dot hides its input behind a Local Link; on a Link it turns the Link back into a Dot. **Alt+Shift+L** creates a Local Link.
- **Create Anchor** and **Create Link** are in the node graph's menus, with no default key.

### GPU regions

![A chain split into two GPU regions by a TimeBlur, with device badges and the CheckerBoard faded because it came from the cache](../img/getting-started/ui-tour-gpu.png)

The node graph shows where each render runs. Turn on **Show GPU Regions** with **Shift+G** in the node graph, from the node graph's **View** menu, or in the preferences.

- **Regions**: the graph outlines each group of nodes whose images stayed on the GPU in the active viewer's last render.
- **Exits**: a red X marks each pipe where a region ends, with the reason, for example *no GPU path*, *cached*, *identity*, *forced CPU*, *region split* or *CPU fallback*.
- **Badges**: each node is badged **GPU**, **CPU** or **CPU+GPU**.
- **Faded nodes** computed no pixels in that render, because their image came from the cache or they passed their input through.

In the shot, a TimeBlur, which has no GPU path, splits the chain into two regions, and the CheckerBoard is faded because its image came from the cache.

## Panels

### Edit Mode

![Edit Mode on a Grade's Gain in C, mid-drag over the viewer, with the trackball disc and hint block at the press point](../img/getting-started/ui-tour-edit-mode.png)

Edit Mode turns the whole window into one big slider for a single knob: you press and drag anywhere instead of aiming at a small widget. While it is on, the knob's row and the window get an orange outline and the pointer becomes a crosshair with a hint block beside it. A press shows the mode's graphic and the hint block at the press point for the length of the stroke. Screenshots leave out the pointer, so the crosshair does not show.

- **Engage it** with **Ctrl+E** on the selected, hovered or last-touched knob, or with the Edit Mode button on a colour knob's row. **Ctrl+E** again, **Esc** or **Enter** leaves.
- **On a colour knob**, a key picks what a drag adjusts: **C** hue and saturation on a trackball (the shot), **S** hue on x and saturation on y, **T** temperature and tint, **V** value.
- **Gears**: **Ctrl** makes a drag 10 times finer, **Ctrl+Shift** 100 times finer and **Shift** 4 times coarser. Each stroke is one undo step.
- **Next knob**: **Ctrl+Up** and **Ctrl+Down** step to the previous or next knob without leaving the mode.
- **Preferences**: **Edit Mode Feedback** and **Edit Mode Hint Display** on the **User Interface** page set how the graphic is shown and how much the hint block explains.

Each colour knob row also has a button that opens the colour adjustment panel right in the node's panel: a trackball wheel with hue, saturation, value, temperature and tint sliders. A second click on the button closes it.

### Knob Edit Mode

![A Blur panel in Knob Edit Mode, with a Float and a Color user parameter added and the Color's properties shown](../img/getting-started/ui-tour-knob-edit.png)

Knob Edit Mode lets you edit a panel's user parameters right in the panel. Turn it on with the pencil button in the panel header, or with **Knob Edit Mode** in the panel's right-click menu.

- **Add**: click an entry in the palette at the top to add that parameter type after the selection, or drag it into the panel.
- **Edit**: the form below the palette sets the selected parameter's script name, label, tooltip, default, range, dimensions and flags.
- **Rearrange**: drag a parameter to reorder it, or drop it on the palette to delete it.
- **Link or copy**: drag a parameter in from another node's panel to link to it, or **Ctrl**-drag it to add an independent copy.

## 3D and USD

### The scene follows the graph

![USDCube and USDSphere nodes under two USDXformPrims into a USDMerge, in the node graph docked on the right, and the two shapes apart in the 3D view](../img/getting-started/ui-tour-scene-hierarchy.png)

In a USD graph the scene hierarchy is the shape of the graph. A primitive node such as USDCube defines one prim named after the node, so renaming the node renames the prim. A USDXformPrim puts the root prims of every input under an Xform of its own, and a USDScopePrim does the same with a grouping that has no transform. In the shot the stage holds `/Left/Box` and `/Right/Ball`.

### The 3D view

![A cube through a GeoTransform in the viewer's 3D view, with the GeoTransform's tool options in the top bar](../img/getting-started/ui-tour-3d-view.png)

The viewer draws USD scenes and geometry as well as images. The **View 3D** button in the viewer's toolbar shows the 3D scene of the viewed node instead of its image; scene nodes always show in 3D.

- **Top bar**: the **Renderer** menu picks the render delegate, beside the view control and **Clipping** menus, the plate controls and, for renderers that refine over time, **Max Samples**, **Pause** and **Render Everything**.
- **Node tools**: while a scene or geometry node's panel is open, its viewer tools join the top bar after the node's name, here the GeoTransform's **Group** and **Centre Pivot**.
- **Tool bar**, on the left edge: **Select**, **Translate**, **Rotate**, **Scale** and **Transform**, with **Space** and **Pivot**, and the **Objects**, **Points**, **Edges**, **Primitives** and **Vertices** pick modes.
- **Display bar**, on the right edge: **Draw Mode**, **Purposes**, **Lighting**, **Show Grid**, the markers and **Display Options**.
- **Keys**: the **3DViewer** group of the **Shortcut Editor** lists every key the view takes.

### Scene Graph panel and breadcrumbs

![The Scene Graph panel beside the 3D view, the Ball selected and its path in the breadcrumb bar](../img/getting-started/ui-tour-scene-graph.png)

The Scene Graph panel lists the prims of the scene the viewer shows, or of the selected node, and can be pinned. Dock it from any pane's menu with **Scene Graph here** or **New Scene Graph**. Selecting rows selects the prims in the 3D view, and the prim inspector below the tree shows the current prim.

- **Filter** the tree by a name or a path expression. **Changed Here** lists only the prims the shown node's own layer authors something on, and their ancestors.
- **Breadcrumbs**: the bar above the 3D view spells out the selected prim's path. Click a crumb to select it, **Shift**+click to add it, double-click to frame it; the chevron lists its children, and a right-click offers **Siblings**, **Copy Path**, **Copy Selected Paths** and **Frame**. The **/** button clears the selection.
- **Pickwalk**: **Alt+Left** and **Alt+Right** select the parent or a child, **Alt+Up** and **Alt+Down** the siblings.
- **Bake to Node** writes the viewer's draw states into a USDExpandHierarchy node.
- **Drag rows** onto a prim path knob to fill it.

### Picking prims into knobs

![The Pick Prims window open over a USDEditTransform's panel, the Box checked](../img/getting-started/ui-tour-prim-picker.png)

Prim path and pattern knobs have a picker button beside the field. It opens **Pick Prims**, a tree of the node's input scene with the prims the knob matches checked. **OK** writes the checked prims into the knob as one undo step.

- **Use Viewer Selection** fills the knob from the prims selected in the 3D view.
- **Search Unloaded** also finds prims inside payloads that are not loaded, without loading them.
- **The "..." button** beside the picker offers **Replace with Selection**, **Add Selection**, **Remove Selection**, **Select Matches** and **Pick in Viewer**, where you select prims in the view and **Enter** writes them to the knob (**Esc** cancels).
- **From the 3D view**: with prims selected, **Tab** over the view (**Create Node from Selection**) lists the scene nodes that take a prim path or pattern. The one you pick gets the selected prims and lands before the viewer, as one undo step.

### Live node textures

![A graded ColorWheel textured onto a USDCard through a USDEmissiveMaterial in the 3D view](../img/getting-started/ui-tour-live-texture.png)

Image nodes can texture a scene directly. Wire a compositing branch into a material's image input, for example a USDEmissiveMaterial's **Emissive**, and the material onto a USDCard: the card shows the image and follows every edit upstream, with no file written. In the shot a ColorWheel through a Grade textures the card. USDTexturePaint goes the other way and paints meshes in the 3D view with the paint brushes, into a UDIM texture set.

### Comparing and merging projects

![A project compared with its saved copy: the added Glow in green, the changed Blur in amber with its change popover open, and a red ghost of the deleted Sharpen](../img/getting-started/ui-tour-diff.png)

**File > Compare with File...** overlays another copy of the project on the node graph. Added nodes are tinted green, changed ones amber with a change badge, and removed ones drawn as red ghosts. The merge bar reads **Comparing with** the file.

- **Change popover**: click a badge to open a table of the node's differences, **Ours** against **Theirs**, with **Use Ours** and **Use Theirs** per row (and **Ours for All** and **Theirs for All** when there are several).
- **Step through**: **Previous Change** and **Next Change** on the merge bar (**Alt+Shift+Up** and **Alt+Shift+Down**), and **Clear Comparison** to end it.
- **Templates**: **File > Define Template** and **Import Template...** share a group of nodes between projects, and **Update Template to Latest** brings a newer version in while keeping your own edits, as one undo step. A template member's right-click menu adds **Update to Version**, **Update from File...**, **Compare with Base**, **Add to Template** and **Remove from Template**.
- **Conflicts**: **Alt+Down** and **Alt+Up** step to the next or previous merge conflict.

## Collaboration

### Live Session

Several people can work on one project at once. **File > Host Live Session...** shares the open project, and **File > Join Live Session...** joins one; **File > Leave Session** (**Stop Hosting Session** while hosting) ends it.

- **Hosting** asks for the bind address (**This Computer Only** or **All Network Interfaces**), the port and your display name. A session has no password, so share it only on a network you trust.
- **Joining** replaces the window's project with the host's. **Save** saves the host's file; **Save As** saves your own copy and leaves the session.
- **Session Users** panel (**Session Users here** in a pane's menu): lists who is in the session, with **Follow**, and a double-click centres the graph on that user's selection. The status bar reads **Live: hosting on** the address, with the number of users joined, or **Live: joined** the host.
- **Personal viewers**: each user who joins gets a Viewer of their own, named after them.
- **Undo** is per user: it takes back your own edits, not someone else's.

## Networks

### Port nodes

![A USDMaterialBuilder's graph with an image texture wired into a principled BSDF's base_color port](../img/getting-started/ui-tour-port-nodes.png)

Inside shader and material networks, such as a USDMaterialBuilder's, nodes are drawn as port nodes: each attribute is a row with its own port, grouped by knob page. Shader networks open in a graph tab of their own.

- **Fold**: the fold button steps the node between all its rows, only the connected ones and its header alone.
- **Groups**: click a group row to collapse or expand that page's attributes.
- **Drop a pipe on the body** to list the hidden attributes that can take it; type to filter and press **Return** to connect.
- **Tab** in a material builder lists only the shaders of its current render target, plus Backdrop, Dot, Input and Parameter. **Shift+Tab** switches the target.

### Kernel graphs

![A Geo Kernel Graph's network of kernel nodes in its graph tab, docked on the right, and the grid it displaces in the 3D view](../img/getting-started/ui-tour-kernel-graph.png)

A kernel graph builds a per-element program out of nodes instead of code. **Geo Kernel Graph**, in the geometry toolbar's **Script** group, runs over the points, primitives, vertices or detail of its input geometry. Inside it, its **Input0** and **Input1** nodes read the inputs and its **Output** writes the result.

- **Kernel nodes only**: the Tab menu and the toolbar inside a kernel graph list kernel nodes (Arithmetic, Noise, Vector and so on), with the toolbar's mode button reading **Toolbar Mode: Kernel**.
- **Parameters**: a kernel Parameter node with its `showOnBuilderPanel` attribute on puts its value on the graph's own panel.
- **View Code**, on the graph's panel, shows the generated code and highlights the selected node's lines. Errors are reported on the node that causes them.
- **Loops**: **For Loop** and **While Loop** are created as Begin and End pairs.

## Geometry and simulation

### Native geometry

![A GeoPrimitive sphere through a GeoMountain in the 3D view, with the Geometry Spreadsheet listing its points](../img/getting-started/ui-tour-geometry.png)

Natron has native geometry nodes alongside USD: the Geo nodes work on points, vertices, primitives and their attributes, and the VDB and Volume nodes on OpenVDB volumes. GeoToUSD converts geometry to USD and USDToGeo converts it back. The viewer's 3D view shows geometry directly.

- **Toolbar modes**: the toolbar's mode button switches between **Universal**, **USD** and **Geometry**, each with its own buttons. The Geometry mode adds the VDB, Pyro and Particles groups.
- **Geometry Spreadsheet**: dock it from a pane's menu with **Geometry Spreadsheet here**. It lists the points, vertices, primitives and detail of the viewed node, or of the selected or a pinned one, with their attributes.
- **Loops**: a GeoForEachBegin and GeoForEachEnd pair cooks the nodes between them once per piece of the geometry or a set number of times; a GeoSolverBegin and GeoSolverEnd pair starts each frame from the result of the frame before.

### Particles

![A particle fountain in the 3D view, its solver block in the node graph docked on the right](../img/getting-started/ui-tour-particles.png)

Particles are solved in a block between a **ParticleSolverBegin** and a **ParticleSolverEnd**, which the Particles menu creates together with a **ParticleEmit**. The nodes between them step the particles on from the frame before.

- **Emit** from geometry with ParticleEmit, or from an image with ParticleEmitImage.
- **Forces**: the **Forces** submenu holds the force nodes, such as ParticleForce, ParticleDrag, ParticleWind and ParticleNoise.
- **Interact, collide and kill** with ParticleInteract, ParticleCollide and ParticleKill, or write your own with ParticleKernel.
- **ParticleRender** renders the particles to an image, and GeoToUSD hands them to the 3D view.

### Pyro

![The Fire toolset's network in the node graph, docked on the right, and its plume in the 3D view](../img/getting-started/ui-tour-pyro.png)

Pyro simulates smoke and fire on OpenVDB volumes. The **Pyro** group's toolsets build a whole network in one undo step: an emitter, PyroSource, VolumeRasterizeAttributes, a PyroSolver with its microsolvers chained into its **Forces** input, a GeoFileCache, GeoToUSD and a volume material.

- **Smoke**, **Fire**, **Explosion** and **Color Smoke** build plumes. With a node selected, it is the emitter instead of a new sphere.
- **Collision** and **Cache**, with a PyroSolver selected, add a collider or a cache to it.
- **Microsolvers** such as PyroBuoyancy, PyroDissipate, PyroTurbulence, PyroVortexConfine and PyroWind shape the flow.
- **PyroSolver** runs on the GPU or the CPU.
