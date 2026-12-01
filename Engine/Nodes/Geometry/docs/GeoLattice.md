# GeoLattice

Tolerance: none recorded.

GeoLattice deforms the Geometry input by how a box lattice moves from the Rest Lattice input to the Deformed Lattice input. Build the rest lattice as a box with the same divisions, and edit a copy of it for the deformed lattice; both must have the same points.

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

## Capture

The weights depend only on the selected points' positions, the rest lattice and the Divisions, Interpolation, Order and Falloff. They are captured once and kept, so animating only the deformed lattice re-applies them without capturing again.
