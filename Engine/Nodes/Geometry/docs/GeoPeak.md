# GeoPeak

Tolerance: none recorded.

GeoPeak moves points along their normals.

## Group

The points to move. An empty group selects every point.

## Distance

How far each point moves; negative values move it the other way. The normal is scaled to unit length first, so the distance does not depend on how long the stored normals are. A point with no normal stays.

## Use Point Normals

Moves along the point attribute N when the geometry has one. Without N, or with this off, the normals are computed from the polygons, weighted by area, and used only for the move: they are not added to the output.

## Update Normals

Recomputes the point attribute N from the moved polygons. It does nothing when the geometry has no point N.
