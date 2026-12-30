# UI Tour

Natron opens with the viewer at the top left, the timeline under it, the node graph at the bottom left and the properties pane on the right. This tour assumes you already work in node-based compositors and 3D/USD packages, so it skips the basics and covers what Natron adds on top of them.

## Edit Mode: grade by dragging anywhere

![Edit Mode on a Grade's Gain in C, mid-drag over the viewer, with the trackball disc and hint block at the press point](../img/getting-started/ui-tour-edit-mode.png)

Edit Mode turns the whole window into one big slider for a single knob. You don't have to aim at a small widget: you click and drag anywhere. While it is on, the knob's row and the window get an orange outline, the pointer becomes a crosshair with a hint block beside it, and a press shows the mode's graphic and the hint block at the press point for the length of the stroke. The shot shows a stroke with the default feedback; screenshots leave out the pointer, so the crosshair does not show.

- **Engage it** with **Ctrl+E** on the selected, hovered or last-touched knob, or with the Edit Mode button on a colour knob's row. Press **Ctrl+E** again, **Esc** or **Enter** to leave.
- **On a colour knob**, a key picks what a drag adjusts:
    - **C**: hue and saturation on a trackball. The shot shows this, with the disc drawn where the drag started.
    - **S**: hue on x, saturation on y.
    - **T**: temperature and tint.
    - **V**: value.
- **On a value knob**, **Q**, **W**, **E** and **R** lock the drag to the first to fourth dimension, and **A** frees them all again.
- **On a transform**:
    - **Q** translates, **W** rotates, **E** scales, **R** skews and **T** moves the centre.
    - **1** and **2** lock x or y, and **A** frees both.
- **Gears**:
    - **Ctrl** makes a drag 10 times finer, **Ctrl+Shift** 100 times finer, and **Shift** makes it 4 times coarser.
    - Each stroke is one undo step. **Ctrl+Z** undoes and **Ctrl+Shift+Z** or **Ctrl+Y** redoes, between strokes.
- **Move to the next knob**: **Ctrl+Up** and **Ctrl+Down** step to the previous or next knob without leaving the mode.
- **Pick a knob from a pie**: hold **Ctrl+E** over a panel to open a pie of the knobs on its page, then flick towards one and release to engage it.

The **User Interface** page of the preferences sets how the mode looks:

- **Edit Mode Feedback**: **Crosshair + reveal** (the default, as in the shot) shows the graphic at the press point; **Widget cursor** puts the graphic on the pointer, where it freezes on press; **Crosshair only** never shows the graphic, only the crosshair and its hint block.
- **Edit Mode Hint Display**: how much the hint block explains. **Basic** (the default, as in the shot) lists the knob's name, its keys, the rate, the gear keys and the accept and knob-switch keys; **Advanced** keeps the name, keys and rate; **Expert** keeps only the name.
- **Edit Mode Rotate Clockwise**: whether dragging right or up turns clockwise or counter-clockwise.
- **Color Trackball Wheel Width**: the width of the trackball wheel.

Knob labels take gestures of their own:

- A click selects a label, and a double-click engages Edit Mode on it.
- Dragging a label onto a knob of another node copies the value. Hold **Shift** to copy the animation instead, **Ctrl** to link the two, or **Ctrl+Shift** to link them with an expression.

## The colour adjustment panel

![The Grade panel with the colour adjustment panel of its Gain open](../img/getting-started/ui-tour-colour-panel.png)

Each colour knob row has a button that opens the colour adjustment panel. The panel is a trackball wheel with hue, saturation, value, temperature and tint sliders, and it sits right in the node's panel. The shot shows it open under the Gain of a Grade. A second click on the same button closes it.

## The 3D view and its node tools

![A cube through a GeoTransform in the viewer's 3D view, with the GeoTransform's tool options in the top bar](../img/getting-started/ui-tour-3d-view.png)

The viewer draws USD scenes and geometry as well as images. The **View 3D** button in the viewer's toolbar shows the 3D scene of the viewed node instead of its image. The button is greyed out for nodes that have no scene. Scene nodes always show in 3D.

- **Top bar**, above the view:
    - The **Renderer** menu picks the render delegate that draws the view.
    - Next to it are the view control menu and the **Clipping** menu, which sets the near and far planes or fits them to the scene.
    - The plate controls (**Plate**, **Plate Input**, **Plate Opacity**) show the plate input behind the scene while you look through a camera.
    - **Max Samples**, **Pause** and **Render Everything** steer renderers that refine over time. They hide for renderers that don't.
- **Node tools**: while a scene or geometry node's panel is open, its viewer tools join the top bar after the node's name. In the shot that is the GeoTransform's **Group** and **Centre Pivot**.
- **Tool bar**, on the left edge:
    - The tools are **Select**, **Translate**, **Rotate**, **Scale** and **Transform**, with **Space** and **Pivot** settings.
    - The pick modes are **Objects**, **Points**, **Edges**, **Primitives** and **Vertices**.
- **Display bar**, on the right edge: **Draw Mode**, **Purposes**, **Lighting**, **Show Grid**, the point, number and normal markers, and **Display Options**.
- **Keys over the view**:
    - **Framing**: **F** frames the selection and **A** frames everything.
    - **Views**: **V** is the perspective view. **Z**, **X** and **C** are front, right and top, and with **Shift** they give back, left and bottom. **Ctrl+L** locks the view.
    - **Draw modes**: **Ctrl+4**, **Ctrl+5** and **Ctrl+6** switch to wireframe, shaded and unshaded drawing.
    - **Overlays**: **Ctrl+G** toggles the grid and **Ctrl+Shift+G** the guides.
    - **Tools**: **Q** (or **Esc**) selects, **T** translates, **R** rotates, **E** scales and **Y** cycles the tools. **Enter** switches to the node's own handle.
    - **Transform handle**: **D** toggles its space, **+** and **-** resize it, and **K** keys the transform.

## GPU placement in the node graph

![A chain split into two GPU regions by a TimeBlur, with device badges and the CheckerBoard faded because it came from the cache](../img/getting-started/ui-tour-gpu.png)

The node graph shows where each render runs. Turn on **Show GPU Regions** with **Shift+G** in the node graph, from the node graph's **View** menu, or in the preferences.

- **Regions**: the graph outlines each group of nodes whose images stayed on the GPU in the active viewer's last render.
- **Exits**: a red X marks each pipe where a region ends, with the reason, for example *no GPU path*, *cached*, *identity*, *forced CPU*, *region split* or *CPU fallback*.
- **Badges**: each node is badged **GPU**, **CPU** or **CPU+GPU**.
- **Faded nodes**: nodes drawn faded computed no pixels in that render, because their image came from the cache or they passed their input through.

In the shot, a TimeBlur, which has no GPU path, splits the chain into two regions. The first Blur's size was just changed, so the CheckerBoard above it is faded: its image came from the cache. A region needs enough work to beat the cost of moving images to the GPU, so a lone light node, or a viewer zoomed out so far that it renders few pixels, stays on the CPU, and its exit reads *cost model*.

## Knob Edit Mode: build panels in place

![A Blur panel in Knob Edit Mode, with a Float and a Color user parameter added and the Color's properties shown](../img/getting-started/ui-tour-knob-edit.png)

Knob Edit Mode lets you edit a panel's user parameters right in the panel. Turn it on with the pencil button in the panel header, or with **Knob Edit Mode** in the panel's right-click menu.

- **Add parameters**: the palette at the top lists every parameter type, from Int, Float and Color to Page, Group, Separator and Label. Click an entry to add it after the selection, or drag it into the panel.
- **Edit the selection**: the form below the palette sets the selected parameter's script name, label, tooltip, default, range, dimensions and flags.
- **Rearrange**: drag a parameter to reorder it, or drop it on the palette to delete it.
- **Link or copy**: drag a parameter in from another node's panel to link to it, or **Ctrl**-drag it to add an independent copy.

## Deep sample readout

![A DeepSample probe over three deep-merged layers, its table listing the samples with Accumulate on](../img/getting-started/ui-tour-deep.png)

The DeepSample node lists every sample of one deep pixel, so you can look inside a deep image directly.

- **Pick the pixel**: drag the **Position** handle in the viewer, or turn on the picker button and **Ctrl**+click a pixel.
- **Read the table**: it shows Z, ZBack, A, R, G and B for each sample.
- **Accumulate**: turn it on to sort the samples front to back, with each row showing the composite of the samples up to it.
- **Copy**: right-click the table for **Copy** or **Copy All**.

## Shift-drop to create a node on a pipe

Drag a pipe in the node graph and release it on empty space with **Shift** held. The Tab menu opens with only the node types that can take that pipe.

- **Placement**: the node you choose lands at the drop point and is wired into the pipe.
- **Choose the input**: while you choose the connection, the inputs the pipe could feed are highlighted. **Down** and **Up**, or **Shift**+wheel, move the connection among them.
- **Keep or cancel**: **Enter**, a letter key or a click keeps the connection, and **Esc** cancels.
- **Undo**: one undo removes the node and its wiring.
