# GeoPrimitive

Tolerance: none recorded.

GeoPrimitive builds a card, grid, cube, sphere or cylinder.

## Handles in the 3D view

Open the node's settings panel and pick the node handle tool. The 3D view then draws scale boxes at the origin that size the current shape:

- **Card**: the X and Y boxes write **Card Size**.
- **Grid**: the X and Z boxes write **Grid Size**.
- **Cube**: the X, Y and Z boxes write **Cube Size**.
- **Sphere**: every box writes **Sphere Radius**.
- **Cylinder**: the X and Z boxes write **Cylinder Radius**, and the Y box writes **Cylinder Height**.

The centre box scales every size knob of the shape together. Dragging a box by a factor multiplies the knob by it. Each drag is one undoable step, and animated knobs get a key at the current frame.
