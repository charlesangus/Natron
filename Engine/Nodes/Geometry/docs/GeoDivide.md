# GeoDivide

Tolerance: none recorded.

GeoDivide cuts polygons into smaller polygons. **Group** selects the polygons to divide; an empty group selects every primitive. Other primitive types pass through, and so do polygons that need no cutting. Pieces are appended at the end of the primitive numbering and the divided polygons are deleted.

The stages run in this order on each polygon.

## Convex Polygons

Splits concave polygons, and polygons with more than **Max Edges** edges, into convex pieces. The polygon is triangulated and neighbouring triangles are then merged across their shared diagonal while the result stays convex and within Max Edges. A Max Edges of 3 gives triangles.

## Bricker

Cuts polygons along planes perpendicular to the X, Y and Z axes. The planes along an axis are **Brick Size** apart, and one of them sits at **Brick Offset**. A size of zero on an axis makes no cuts along it. A concave polygon is split into convex pieces before it is cut. Cuts add a point on each edge they cross, and polygons sharing an edge share the point.

## Triangulate

Cuts every polygon with more than three edges into triangles by ear clipping. A polygon that is not flat is cut as seen along its average normal, so its triangles follow the best-fit plane's outline.

## Attributes

Pieces keep the polygon's winding and reuse its points. Vertex and point attributes of a new corner are blended between the corners it lies between: floats and integers linearly, normals and quaternions renormalised, strings and arrays taking the nearer corner's value. Primitive attributes and primitive groups are copied to every piece. Vertex groups follow the nearer corner, and a new point joins a point group when every point it was blended from belongs to it.
