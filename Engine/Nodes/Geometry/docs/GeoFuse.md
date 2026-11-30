# GeoFuse

Tolerance: none recorded.

GeoFuse snaps points of its Source input that lie near each other onto one position and, by default, merges them into one point, so that pieces sharing an edge become connected. An optional Target input supplies the points to snap to instead.

## Which points snap

**Group** selects the points that snap; empty selects every point. They snap to target points:

- Without a Target input, the target points are the points of **Target Group Name** when **Target Group** is on, otherwise the points of the Group. Points within reach of each other gather together and the Source points are moved.
- With a Target input, the target points are its points, limited by Target Group Name when Target Group is on. Each snapping Source point takes the position of the target point it snaps to; the Target geometry is never changed and **Modify Target** is ignored.

A target point is within reach when its distance is at most **Snap Distance**, or the snapping point's value of the **Radius Attribute** when that is on. The distance is inclusive, so 0 snaps only points at exactly the same position. A negative radius snaps nothing.

**Using** picks the target point among those within reach:

- **Least Target Point Number** takes the lowest-numbered one. Without a Target input the joins chain: a point joins the lowest-numbered target within reach, and points that join one another end up in one cluster, however far apart its ends are.
- **Closest Target Point** takes the nearest one, the lower number on a tie.

With **Match Attribute** on, only target points whose value of the named point attribute meets **Match Condition** are candidates. Numbers and vectors are equal when every component differs by at most **Match Tolerance**; strings must be identical. With a Target input the attribute must exist on both inputs with the same type.

The result does not depend on the number of threads.

## Positions

Without a Target input, the points of a cluster are combined with **Output Positions**, per component, in point-number order: Average Value, Least or Greatest Point Number, Maximum, Minimum, Mode, Median, Sum, Sum of Squares, Root Mean Square, or a weighted method reading **Weight Attribute** (Weighted Average, Weighted Sum, Minimum Weight, Maximum Weight). The points of the Group move to the result; target points outside the Group move only when Modify Target is on.

**Position Attribute** names the point attribute, a float vector of three components, that distances are measured with and that is moved.

## Fusing

With **Fuse Snapped Points** on, the vertices of each cluster's points are moved onto one point: the lowest-numbered target point of the cluster, or with a Target input the lowest-numbered Source point that snapped to that target. The points left without vertices are deleted unless **Keep Fused Points** is on.

- **Remove Repeated Vertices and Degenerate Primitives** removes consecutive vertices of a polygon or polyline that use the same point (including the last and first of a closed polygon) and deletes polygons left with fewer than three distinct points and polylines left with fewer than two. **Remove Unused Points from Degenerate Primitives** also deletes the points of those primitives that nothing else uses.
- **Remove All Unused Points** deletes every point no primitive uses.
- **Recompute Affected Normals** recomputes point or vertex N, where it exists as a float vector, on the elements around the points that snapped; elsewhere N is unchanged.

## Outputs

- **Snapped Points Group** puts every point of a cluster that remains in the output in a point group.
- **Snapped Destination Attribute** writes an integer point attribute: the output number of the point its cluster fused onto, or the Target point number with a Target input, and -1 on points that did not snap.

## Not yet applied

**Snap To** offers Grid and Specified Points with their controls; choosing either is an error, and only Near Points snaps. **Attributes to Snap** and **Groups to Snap** add their controls but do not yet change the output.
