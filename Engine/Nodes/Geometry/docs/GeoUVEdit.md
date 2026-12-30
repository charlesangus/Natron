# GeoUVEdit

Tolerance: none recorded.

GeoUVEdit moves the uvs of the geometry on its Source input by hand, in the viewer's UV view. Only the chosen uv attribute changes; points, faces and every other attribute pass through, and pages no edit touches stay shared with the input.

## UV Attribute

**UV Attribute** is the attribute the edits move. It lists the float vertex and point attributes of two or three components the input has, once the node has cooked; positions, normals, colours and velocities are left out. When a vertex and a point attribute share the name, the vertex one is edited. Only the first two components (u and v) move; a third component is kept as it is.

**Edited Class** shows which class the edits move:

- **Vertex**: each edit moves the uv of one face corner. Corners of neighbouring faces that share a point keep their own uvs, so a seam can be opened or closed corner by corner. Geometry from GeoPrimitive and GeoUVFlatten has vertex uvs.
- **Point**: each edit moves the uv of a point, so it moves in every face that shares the point.

## Edits

Edits are offsets added to the uvs of the input. A second edit of the same corner or point adds to the first. **Reset** removes every edit, so the input passes through unchanged. Each edit, and Reset, is one undoable step. Edits are baked in: they are not animated.

## When the input changes

Edits are stored by vertex or point number, together with the attribute class and a fingerprint of the input's topology: its point, vertex and face counts, each face's type and corner count, and which point each corner uses. If the input's topology later differs, the numbers may name other corners or points, so GeoUVEdit applies none of its edits, passes the input through and shows a warning. The same happens when UV Attribute is missing from the input, or is on the other class than the edits were made on. The edits are kept, so reconnecting the input they were made on applies them again; press Reset to start over. Changing the uvs upstream without changing the topology keeps the edits, which are then added to the new uvs.

## In the viewer

Open GeoUVEdit's settings panel and switch the viewer to the **UV** view: pick UV View in the view menu of the viewer's top bar, or press Alt+V, which switches back to the 3D view too. The view then draws GeoUVEdit's UV Attribute, and clicks select and move its uvs. Editing works while the viewed node is GeoUVEdit, or a node below it that passes its uvs and topology on unchanged; otherwise the view says why a click edits nothing. With several UV tool panels open, the one feeding the viewed node is edited.

### Selecting

The pick mode keys choose what a click or a box selects:

- **Islands** (Ctrl+Alt+1, or F8): the whole island of the face under the cursor.
- **Points** (Ctrl+Alt+2, or F9): every corner of the 3D point, on both sides of a seam.
- **Edges** (Ctrl+Alt+3, or F10): the edge under the cursor, on the side of a seam the cursor is on.
- **Faces** (Ctrl+Alt+4, or F11): the face under the cursor.
- **Vertices** (Ctrl+Alt+5, or the Vertices button on the tool bar): one face corner, so a seam can be torn apart.

A click replaces the selection, Shift adds, Ctrl toggles and Ctrl+Shift removes. Dragging on empty space selects with a box. Ctrl+A selects everything and Ctrl+Shift+A inverts the selection.

The UV view and the 3D view share one selection: what is selected in one is selected in the other on switching views, and a pick, a pattern (Shift+P), or Grow and Shrink Selection (Ctrl+Up and Ctrl+Down) in either view changes it for both, as do Ctrl+A and Ctrl+Shift+A in the UV view. A point selected in the 3D view selects all of its vertices in the UV view, on every side of a seam; a vertex selected in the UV view shows its point in the 3D view, and stays the only vertex selected on coming back, until the selection changes in the 3D view. An edge selected on one side of a seam shows as the edge in the 3D view. Selected islands show as their faces in the 3D view while it picks objects; islands are picked in the UV view only. Selecting changes no parameter, so it adds no undo step. Edges picked for GeoUVFlatten's Cut and Sew are the same shared selection.

### Moving

The transform handle sits at the centre of the selection and moves, rotates and scales it in the uv plane. The 3D view's transform tool keys choose the handle: **T** shows only the move arrows and square, **R** only the rotate ring, **E** only the scale handles, and the combined handle (reached with **Y**) shows all of them. The square apart from the move square, down and to the left of the centre, scales evenly in u and v; the squares at the ends of the axes scale one direction. While a drag is under way the viewer's message shows the offset, the angle or the scale factor. In the viewer's pivot mode the handle moves the pivot instead. Each drag is one undoable edit, and Escape cancels a drag under way.

### Tear Off

Without Tear Off, moving selected edges or faces carries every corner that shares a uv with theirs, so the layout stays joined. With **Tear Off** on (the Tear Off button in the viewer's top bar, shown after GeoUVEdit's name while the UV view edits it, or Shift+T), edges and faces move only their own corners, tearing them away from their neighbours. Holding Shift when the drag starts flips Tear Off for that drag only. Vertices always move alone and points, islands and point uvs always move whole, so Tear Off has no effect on them; with a point uv attribute every corner of a point shares its uv, so the button is disabled and Shift+T only says why.

### Align and Straighten

The **Align** button in the viewer's top bar, next to the GeoUVEdit name shown while its UV view is open, puts the selection on the smallest, largest or middle u or v of the selection. With points, vertices or edges selected, each point is put on that value. With faces or an island selected, each connected group of selected faces, faces that share uvs, is moved as a whole, by a translation only, so that its own smallest, largest or middle u or v lands on that value: shapes are kept, and a group torn apart in UV space counts as several. **Straighten** lays an open chain of selected edges, or the edges between selected points or vertices, on the straight line fitted through them. **UV Straighten** keeps the length of each edge of the chain; **UV Straighten Evenly** spaces the points equally between the ends. Straighten is refused, with a message, when the selection branches or falls apart, closes into a loop, has fewer than three points, runs along a UV seam, or is a face or island selection. Align U Min, Centre and Max are Alt+Z, Alt+X and Alt+C, and the V ones Alt+Shift+Z, Alt+Shift+X and Alt+Shift+C; Straighten is Alt+R and Straighten Evenly Alt+Shift+R. Each operation is one undoable edit, and both buttons are shown only while the view can edit GeoUVEdit.

### Snapping

With snapping on, a drag lands on the targets chosen in the snap button's menu in the UV view: the uv grid, the pixel corners of the texture, UDIM tile edges, or a uv the drag does not move, which wins over the others. A move snaps the pivot; a rotation or scale snaps the selected uv farthest from the pivot. The targets and the grid spacing are Viewer preferences.
