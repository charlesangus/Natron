# UI Tour

Natron opens in its default layout: the viewer at the top left, the timeline under it, the node graph at the bottom left, the properties pane on the right, and a toolbar down the left edge.

![The default layout, with a small graph loaded and the Grade1 node's panel open](../img/getting-started/ui-tour.png)

The screenshot shows a small graph: a ColorWheel is graded and merged over a CheckerBoard, a Text node is merged on top, and the result goes to the viewer. The regions of the window are:

- **Menu bar**, along the top: File, Edit, Layout, Display, Render, Cache and Help.
- **Left toolbar**, down the left edge: one button per node category.
- **Viewer**, top left: two rows of toolbars above the image, and an information bar below it.
- **Timeline**, the ruler and playback controls under the viewer.
- **Node graph**, bottom left, sharing its pane with the **Curve Editor** and **Dope Sheet** tabs.
- **Properties pane**, the right-hand column, here showing the panel of Grade1.

## Panes and tabs

Each pane has a tab bar. The buttons at the right end of a tab bar float the pane in its own window or close it. The **Layout** menu imports and exports layouts, restores the default layout, and moves between and closes tabs.

## Left toolbar

Each button opens a menu of the nodes in one category, such as Image, Draw, Time, Channel, Color, Filter, Keyer, Merge, Transform and 3D. Hover over a button to see its category. Choosing a node adds it to the node graph.

In the node graph, Tab opens a search field that creates a node by name.

## Viewer

The viewer shows the output of the node connected to it: in the screenshot, Merge2, the last node of the graph. The dotted frame is the project format, labelled `HD` at its lower right corner.

**First toolbar row**, from the left:

- **Layer**, **Alpha channel** and **Display Channels** (`rgba`, `rgba.A`, `RGB`): which layer is shown, which channel counts as alpha, and which channels are displayed (RGB, red, green, blue, alpha or luminance).
- **Zoom** (`31%`). Its menu also holds Fit, zoom in, zoom out and 100%.
- **Proxy mode** and its scale factor (`2`), then **Auto Proxy**, which drafts at a lower resolution while you scrub the timeline or drag a control.
- **Refresh**, which forces a new render of the current frame, and **Pause Updates**.
- **A** and **B** (`Merge2` in both): the two viewer inputs. The menu between them (`-`) sets how they are compared: a wipe, or stacked.

**Second toolbar row**, from the left:

- **Gain**, in f-stops (`0.0`). The image is multiplied by 2 to the power of the gain before display.
- **Cam Exp**, which applies a scene camera's exposure while the 3D view looks through that camera. It is greyed out in the 2D view.
- **Gamma** (`1.0`), applied after the gain and the display transform.
- **Display**, **View** and **Look**: the OpenColorIO display device, how the image is rendered for it, and an optional creative look applied before the display transform. The screenshot shows the project's default display, Rec.709, and no look.
- **Checkerboard**, which draws a checkerboard under input A instead of black. It is off in the screenshot: the checks in the image come from the CheckerBoard node.
- **Siblings**, then the colour picker button, which shows or hides the information bar.

**Information bar**, under the image: the layer and pixel format of input A (`rgba.RGBA32f`), the project format (`HD 1920x1080`), and the region of definition (`RoD`), the area the image covers.

With the pointer over the viewer, F fits the image to the viewer.

## Timeline

The ruler under the viewer spans the project frame range, 1 to 250 by default. The orange marker is the current frame. Click or drag in the ruler to change frame.

The row under the ruler holds, from the left: the in point, the frame rate (`fps`), the current frame, the play, step and jump buttons, the increment the jump buttons use (`10`), and the out point.

## Node graph

The node graph holds the nodes of the project and the connections between them. Images flow along the arrows, from the output at the bottom of a node into an input of the next.

In the screenshot:

- ColorWheel1, CheckerBoard1 and Text1 generate images and have no inputs.
- Grade1 has a **Source** input and a **Mask** input. The text under its name, `(rgba.rgb)`, shows the channels it processes.
- Merge1 and Merge2 each take a background on **B** and a foreground on **A**, combine them with the operation shown under the name (`over`), and also have **A2** and **Mask** inputs.
- Viewer1 has numbered inputs. Select a node and press 1 to connect it to input 1 of the viewer.

F frames all the nodes. The navigator at the lower right shows the whole graph and the part of it in view. Double-click a node to open its panel in the properties pane.

## Curve Editor and Dope Sheet

These tabs share the pane with the node graph. The **Curve Editor** shows the animation curves of the animated parameters, for editing keyframes and their interpolation. The **Dope Sheet** shows the keyframes of all animated nodes against time, for retiming them.

## Properties pane

The properties pane holds the panels of the nodes you open, one under another.

![The panel of the Grade1 node](../img/getting-started/properties.png)

- **Header**: the node's icon, a button that centres the node graph on the node, the node's name (`Grade1`, editable), a swatch with its colour in the node graph, undo, redo and restore-defaults buttons for its parameters, and buttons for help, minimising, floating and closing the panel.
- **Controls** tab: the node's parameters. Next to a colour parameter, the **4** button splits it into separate red, green, blue and alpha values. In the screenshot, **Multiply** is split, with red raised to 1.20 and blue lowered to 0.80. The swatch beside it opens a colour picker.
- **Node** and **Info** tabs: settings every node shares, and information about the node and its plugin.

Above the panels, the number (`10`) is the most panels the pane keeps open at once; `0` means no limit. The buttons next to it minimise or maximise all panels, and close them all.
