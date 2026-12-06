# GeoClean

Tolerance: none recorded.

GeoClean repairs common defects in polygons and polylines. Each repair is a toggle, and they run in the order listed below. **Group** limits the primitives that are examined; an empty group selects every primitive. Bezier curves and packed primitives pass through untouched.

## Remove Degenerate

Deletes polygons with fewer than three distinct points or with an area at most **Degenerate Tolerance**, and polylines with fewer than two distinct points. A tolerance of zero removes only polygons that are flat to rounding error. A vertex that repeats the point before it is dropped from the primitives that stay, together with its vertex attributes.

## Remove Duplicates

Deletes a primitive that uses the same points as an earlier one, whichever vertex it starts at and whichever way it runs. The first primitive in numbering order is kept.

## Fix Winding

Reverses polygons so that neighbours sharing an edge traverse it in opposite directions. Each connected surface keeps the direction of its first polygon, and the rest follow it across edges that exactly two polygons share. Vertex attributes move with their vertices; normals are not recomputed.

## Make Manifold

Splits points where polygons meet only at the point, or along an edge that three or more polygons share. Polygons are grouped into fans around each point, joined across edges that exactly two polygons share. The first fan keeps the point and every other fan gets its own copy, with the same attributes and group membership.

## Remove Unused Points

Deletes every point no primitive uses, whatever the group.
