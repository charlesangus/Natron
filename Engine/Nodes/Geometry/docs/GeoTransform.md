# GeoTransform

Tolerance: none recorded.

GeoTransform moves, rotates and scales the geometry on its input, or only the elements its **Group** names.

## Handles in the 3D view

With the Translate, Rotate, Scale or Transform tool picked, the 3D view draws the GeoTransform's handle at its pivot, carried by **Translate**:

- The arrows and planes write **Translate**.
- The rings write **Rotate**. Each ring turns about the axis that rotation uses in the **Rotate Order**.
- The boxes write **Scale**, and the centre box writes **Uniform Scale**.

In pivot-move mode the arrows and planes move **Pivot** instead, changing **Translate** with it so the geometry stays where it is.

Each drag is one undoable step. A knob that is animated gets a key at the current frame. A part whose knob is driven by an expression is drawn grey and can't be dragged. When **Invert Transform** is on, the handle moves the geometry the way you drag. Pivot moves are off while it is on.

Which GeoTransform a drag edits depends on the **Viewer 3D Transform Target** preference:

- **Owner, Else Edit Node** edits the nearest enabled GeoTransform at or upstream of the viewed node whose group is exactly what is picked. With nothing picked, that is one with an empty group. If there is none, the view says so and draws no handle.
- **Open Edit Node** edits the geometry node whose settings panel is open.
- **Always Edit Node** edits the viewed GeoTransform when its group is exactly what is picked. Otherwise, releasing the drag creates a new GeoTransform after the viewed node. Its **Group** is filled from the picked elements, and its **Pivot** is at their centre.

The node handle tool draws the open GeoTransform's handle whatever is picked. While the panel is open, **Group** and **Centre Pivot** are also shown in the 3D view's top bar.
