# GeoPaintSurface

Tolerance: none recorded.

GeoPaintSurface makes flat polygons by painting them with a round brush in the 3D viewer, for instance the areas of a terrain to scatter on: a [GeoScatter](GeoScatter.md) set to project onto the terrain below turns the painted area into points on it. See [Scattering](Scattering.md) for a whole scattering setup.

## Painting

With the node's panel open, choose the **Paint** tool in the viewer's top bar. The brush is cast from the cursor onto the projection plane, the plane through **Projection Center** facing **Projection Direction** (the ground plane by default), and drawn there as a circle of **Radius**; where the view runs along the plane or away from it there is no brush and no stroke.

- Left drag paints a stroke; a click paints one disc.
- Ctrl and left drag erases.
- The mouse wheel resizes the brush, Shift and the wheel resizes it finer, and Ctrl+Shift and left drag resizes it by dragging. Each resize is one undo step.

While a stroke is drawn the viewer shows its outline in **Paint Color**, or **Erase Color** while erasing, at **Opacity**; these change only the preview. When the button is released the stroke is merged into the area already painted, or cut out of it, as one undo step, and the node cooks once. Overlapping strokes make one area, a stroke that crosses itself is filled once, an erase through the middle of an area leaves two, and an erase inside one leaves a hole. An erase that removes nothing, or a stroke inside an area already painted, changes nothing and is no undo step.

Each stroke is a chain of straight segments with round ends: **Resolution** is how many edges make each half circle. Cursor positions closer together than a tenth of Radius are dropped.

## Planes

Moving the projection plane after painting leaves what is painted where it is: new strokes go to the new plane. Areas in different planes are kept apart and never merged, and an erase reaches only the plane it is drawn in. A Projection Direction of no length is an error.

## Output

The node keeps the painted polygons, not the strokes. It outputs them cut into triangles with a point normal `N` along their plane's normal, and with these attributes:

- `paintPlanePosition` (point, 2 doubles): where the point lies in its plane.
- `paintPlaneNormal` (primitive, 3 doubles): the unit normal of the primitive's plane.
- `paintPlaneOffset` (primitive, double): the distance from the origin to that plane along its normal.

**Reset All Changes** empties the surface and clears Geometry File, as one undo step.

## Snapshot

The surface lives in the project, as compact encoded geometry, until **Move Stash To New File** writes it to **Geometry File** (or, when that is empty, to `<node name>_surface.ngeo` next to the saved project) and keeps only the path. With no surface in the project the node reads Geometry File; a file that cannot be read is an error. A stroke painted over a surface read from the file goes to the project again. **Load Stash From File** reads Geometry File into the project and clears the path; a file that cannot be read is reported and changes nothing.
