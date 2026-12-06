# GeoEdit

Tolerance: none recorded.

GeoEdit moves points, edges and primitives of the geometry on its Source input by hand, in the 3D view. Pages no edit touches stay shared with the input.

## Editing in the 3D view

1. View the GeoEdit node itself: edits are made on the element numbers of the geometry it shows.
2. Pick points, edges or primitives with the viewer's pick mode.
3. Drag the handles drawn on what is picked. The geometry follows the drag, and releasing the mouse makes one undoable edit.

The handles follow the viewer's transform tool: arrows to move (also with the Select tool), rings to rotate, boxes to scale, or all of them with the Transform tool. The diamond past the Z arrow is the **Peak** handle: dragging it moves each point along its normal, using N when the input has it on its points and normals computed from the polygons otherwise.

- Points move by the drag.
- Edges move both of their points.
- Polygons and curves move all of their points.
- Packed primitives move whole: their transform is changed by the drag, and their pivot point stays where it is.

A second drag of the same elements adds to the first. **Clear Edits** removes every edit. Edits are baked in: they are not animated.

## Transform space

**Transform Space** sets where the handles sit and which way they point:

- **Global**: at the centre of what is picked, along the world axes.
- **Local Frame**: at the centre of what is picked, along axes from **Local Frame Method**.
- **Local Frame by Connectivity**: each connected piece of what is picked has its own frame, and a drag changes every piece the same way in its own frame, so a scale grows each piece about its own centre. The handles sit on the piece picked last.

**Local Frame Method**:

- **Component**: Z is the mean normal of the picked elements, X follows their edges (or a packed primitive's own axes).
- **Normal**: Z is the mean normal, Y points as close to world up as it can.
- **Oriented Bounding Box**: the axes of the tightest box around the picked points, longest first.

When no frame can be found, as for a single point without a normal, the world axes are used.

## Soft radius

With a **Soft Radius** above 0, points within that distance of a picked point also move, less the further away they are. A point's distance is measured straight to the nearest picked point. **Falloff** sets how the effect fades from 1 at a picked point to 0 at the radius:

- **Linear**: evenly.
- **Quadratic**: slowly near the picked points, then faster.
- **Cubic**: smoothly at both ends.
- **Metaball**: smoothly at both ends, falling sooner than Cubic.

During a drag, the points the soft radius reaches are coloured from blue (barely moved) to the selection colour (moved fully). In Local Frame by Connectivity, a point the radius reaches follows the piece of its nearest picked point.

These options are also in the viewer's tool options while GeoEdit is viewed, and they are saved with the node.

## When the input changes

Edits are stored by point and primitive number, together with the input's point and primitive counts when they were made. If the input later has a different number of points or primitives, the numbers may name other elements, so GeoEdit applies none of its edits, passes the input through and shows a warning with both counts. Reconnect the input the edits were made on, or clear the edits and start again.

## Normals

When the input has normals (N) on its points, vertices or primitives and an edit moves points, N is computed again on the same elements, weighted by polygon area with a 60 degree cusp angle for vertex normals.
