# GeoLattice

Tolerance: none recorded.

GeoLattice deforms the Geometry input by how a box lattice moves from the Rest Lattice input to the Deformed Lattice input. Build the rest lattice as a box with the same divisions, and edit a copy of it for the deformed lattice; both must have the same points.

**Mode** chooses between **Lattice**, the box grid described below, and **Points**, where the two inputs are any point clouds with the same points (see Points mode).

## Lattice

The bounding box of the rest lattice, cut into **Divisions** cells along X, Y and Z, gives the lattice grid, which has one more point than the divisions along each axis. Every rest point must lie on a grid point, and every grid point on the surface of the box needs one; coincident points share a grid point. Interior grid points may be missing, as on a subdivided box: they then follow the surface points around them.

**Group** limits which points of the Geometry are deformed; empty is every point.

## Interpolation

Each point moves by the motion of the lattice (deformed minus rest) interpolated at its place in the box, so identical rest and deformed lattices leave the geometry unchanged.

- **Linear** blends the eight lattice points of the point's cell.
- **Bezier** blends every lattice point as a Bezier volume; nearer lattice points weigh more and the result is smooth.
- **NURBS** blends the lattice points nearest the point along each axis, **Order** of them per axis, as a NURBS volume. Order 2 is linear; higher orders are smoother but stray further from the lattice. Orders above Divisions + 1 smooth no further.

## Outside the lattice

Points outside the rest lattice move by the motion at the nearest place on it, faded by **Falloff**: points on the surface move fully, points the falloff distance away do not move, and the motion fades linearly between. 0 leaves every point outside alone; a negative falloff deforms every point.

## Points mode

In Points mode the rest and deformed inputs are point clouds matched by point number, and need no grid. Each rest point in **Rest Group** (empty is every rest point) captures the points of the Geometry within **Radius** of it. Its weight is the **Kernel Function** of the distance divided by the radius, 1 at the rest point and 0 at the radius:

- **Wyvill**: 1 - 22/9 t² + 17/9 t⁴ - 4/9 t⁶.
- **Elendt**: (1 - t²)².
- **Blinn**: a Gaussian, (e^(-4t²) - e^-4) / (1 - e^-4).
- **Links**: 1 - 3t² up to a third of the radius, then 3/2 (1 - t)².
- **RenderMan**: (1 - t²)³.
- **Hart**: 1 - 10t³ + 15t⁴ - 6t⁵, a quintic that is flat at both ends.

A point moves by the weighted motion (deformed minus rest) of the rest points that capture it. When its weights sum to more than **Normalize Threshold** they are divided by their sum, so the point follows the blended motion fully; below it they are kept as they are, so the motion fades out towards the edge of the radii. A threshold of 0 always normalizes. Points no rest point reaches do not move.

**Visualize Radii** adds three circles of the radius, one in each axis plane, around each capturing rest point at its rest position. They are polylines in the primitive group latticeRadii, added to the output after the deformation, so delete that group downstream to keep only the geometry.

## Capture

The weights depend only on the selected points' positions, the rest lattice and the Divisions, Interpolation, Order and Falloff; in Points mode, on the rest points and the Rest Group, Kernel Function, Radius and Normalize Threshold. They are captured once and kept, so animating only the deformed lattice re-applies them without capturing again.
