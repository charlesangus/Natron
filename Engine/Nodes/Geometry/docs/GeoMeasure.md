# GeoMeasure

Tolerance: none recorded.

GeoMeasure measures the geometry and writes the result as an attribute.

## Where it is stored

**Element Type** chooses points or primitives. **Group** limits which elements get a value; the others still shape curvature, gradient and Laplacian. **Output Name** is the attribute to write; empty uses the measure's name (`perimeter`, `area`, `volume`, `curvature`, `gradient`, `laplacian`).

## Measures

- **Perimeter**: the length of the edges around each polygon, or along each polyline.
- **Area**: the area of each polygon, from its edge cross products, so non-planar polygons work.
- **Volume**: the signed volume of the tetrahedra between each polygon's triangle fan and the origin. Added up over a closed piece this is its volume, whatever the origin; it is positive when the polygons face outward by their winding.
- **Curvature**: how sharply the surface bends at each point.
- **Gradient**: the direction and rate of fastest increase of a point attribute, as a vector.
- **Laplacian**: how far a point attribute is from the average of its surroundings, per unit area.

Perimeter, Area and Volume belong to primitives. On points, each primitive's value is shared equally among its vertices. Curvature, Gradient and Laplacian belong to points, and on primitives they are the mean over the primitive's vertices.

They are computed from the cotangent weights of the polygons, each triangulated as a fan from its first vertex, and the mixed Voronoi area of each point. Results are most accurate on triangle meshes without very thin triangles.

## Curvature

**Curvature Type** is Gaussian (the product of the principal curvatures), Mean (their average, 1 / radius on a sphere), Curvedness (their root mean square), or the Min or Max Principal curvature. Mean and principal curvatures are positive where the surface bulges along its winding normal. Points on an open border use a half-turn instead of a full turn for the Gaussian angle deficit.

## Gradient and Laplacian

**Attribute** is the point attribute to differentiate. Write `name.component`, such as `P.y`, to pick one component of a tuple. The gradient at a point is the area-weighted mean of the gradients of the triangles around it.

## Accumulate

- **Per Element**: each element keeps its own value.
- **Per Piece**: every selected element gets the sum over its piece. **Piece Attribute** names an attribute of the element type; elements with the same value are one piece. Empty uses the connected pieces of the geometry.
- **Whole Detail**: the sum over all selected elements, stored once as a detail attribute.
