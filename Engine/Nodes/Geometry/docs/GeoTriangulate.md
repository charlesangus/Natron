# GeoTriangulate

Tolerance: none recorded.

GeoTriangulate fills polygons with triangles, or connects a set of points into a Delaunay triangulation. The work is done in a plane, so polygons that are not flat are projected onto their best-fit plane first. No points are created: every triangle corner is an input point, and it takes the vertex attributes of a vertex that used the point. Triangles take the primitive attributes and groups of the polygon they came from.

## Group

In Polygons mode the polygons to triangulate, in Point Set mode the points. An empty group selects everything.

## Mode

**Polygons** triangulates each selected polygon that no other selected polygon encloses, keeping holes open. The triangles face the way the polygon does. **Point Set** triangulates the selected points.

## Hole Group

Polygons mode. A primitive group naming the polygons that are holes. Each hole belongs to the smallest selected polygon that encloses it in the same plane. With the group empty, holes are found by nesting: a selected polygon inside one other selected polygon is a hole, one inside two is an island in that hole and is filled again, and so on.

## Plane

Point Set mode. The plane the points are projected onto: **Best Fit**, or the XY, YZ or ZX plane. The triangles face the positive side of the plane, or the side the first selected closed polygon turns counter-clockwise toward.

## Constrain Edges

Keeps the edges of the polygons as edges of the triangulation. In Point Set mode the polygons and polylines whose points are all selected supply the edges. Edges that cross each other are an error.

## Remove Outside

Drops triangles whose centre is outside the polygons or inside their holes. Without it the triangles fill the whole convex hull of the points. In Point Set mode it acts only when closed polygons whose points are all selected surround the points; with none, nothing is removed.

## Keep Input

Leaves the triangulated polygons in place next to the triangles. Otherwise they are deleted, which in Point Set mode means the closed polygons whose points are all selected.
