# GeoFuse

Tolerance: none recorded.

GeoFuse snaps points of its Source input that lie near each other onto one position and, by default, merges them into one point, so that pieces sharing an edge become connected. An optional Target input supplies the points to snap to instead.

## Which points snap

**Group** selects the points that snap; empty selects every point. They snap to target points:

- Without a Target input, the target points are the points of **Target Group** when **Use Target Group** is on, otherwise the points of the Group. Points within reach of each other gather together and the Source points are moved.
- With a Target input, the target points are its points, limited by Target Group when Use Target Group is on. Each snapping Source point takes the position of the target point it snaps to; the Target geometry is never changed and **Modify Target** is ignored.

A target point is within reach when its distance is at most **Snap Distance**, or the snapping point's value of the **Radius Attribute** when **Use Radius Attribute** is on. The distance is inclusive, so 0 snaps only points at exactly the same position. A negative radius snaps nothing.

**Using** picks the target point among those within reach:

- **Least Target Point Number** takes the lowest-numbered one. Without a Target input the joins chain: a point joins the lowest-numbered target within reach, and points that join one another end up in one cluster, however far apart its ends are.
- **Closest Target Point** takes the nearest one, the lower number on a tie.

With **Use Match Attribute** on, only target points whose value of the point attribute **Match Attribute** names meets **Match Condition** are candidates. Numbers and vectors are equal when every component differs by at most **Match Tolerance**; strings must be identical. With a Target input the attribute must exist on both inputs with the same type.

The result does not depend on the number of threads.

## Grid

With **Snap To** Grid, each point of the Group moves to a grid position and the points that share one gather together. A target geometry is ignored. **Grid Type** lays the grid out:

- **Grid Spacing** puts lines **Grid Spacing** apart on each axis, through the origin.
- **Grid Lines** puts **Grid Lines** lines on each axis from one side of the Source's bounding box to the other.
- **Power of 2 Grid Lines** does the same with two to the power of **Grid Power 2** lines.

An axis with no extent or a spacing of 0 is left as it is. **Grid Offset** moves the grid. **Grid Rounding** picks the line a coordinate snaps to: the nearest, the one below (Down) or the one above (Up). **Grid Tolerance** is a percentage of the spacing: a point farther than that from its grid position on any axis does not snap at all. With Down or Up rounding a point may be a whole cell away, so a low tolerance leaves most of them in place.

## Specified Points

With **Snap To** Specified Points, each point of the Group snaps to the point whose number its **Target Points Attribute** holds, an integer point attribute; **Target Class** is Point. A value below 0 or past the last point, or a point's own number, means no snap. A target that itself snaps is followed on to the end of the chain, a loop ending at its lowest-numbered point. The points that reach the same end gather together and take its position. A target geometry is ignored.

## Positions

Without a Target input, the points of a cluster are combined with **Output Positions**, per component, in point-number order: Average Value, Least or Greatest Point Number, Maximum, Minimum, Mode, Median, Sum, Sum of Squares, Root Mean Square, or a weighted method reading **Weight Attribute** (Weighted Average, Weighted Sum, Minimum Weight, Maximum Weight). The points of the Group move to the result; target points outside the Group move only when Modify Target is on.

**Position Attribute** names the point attribute, a float vector of three components, that distances are measured with and that is moved.

## Fusing

With **Fuse Snapped Points** on, the vertices of each cluster's points are moved onto one point: the lowest-numbered target point of the cluster, or with a Target input the lowest-numbered Source point that snapped to that target. The points left without vertices are deleted unless **Keep Fused Points** is on.

- **Remove Repeated Vertices and Degenerate Primitives** removes consecutive vertices of a polygon or polyline that use the same point (including the last and first of a closed polygon) and deletes polygons left with fewer than three distinct points and polylines left with fewer than two. **Remove Unused Points from Degenerate Primitives** also deletes the points of those primitives that nothing else uses.
- **Remove All Unused Points** deletes every point no primitive uses.
- **Recompute Affected Normals** recomputes point or vertex N, where it exists as a float vector, on the elements around the points that snapped; elsewhere N is unchanged.

## Attributes and groups

**Attributes to Snap** and **Groups to Snap** add one block per entry. They apply to every way of snapping, to the points that gather together, and are applied before points are fused.

- **Point Attributes** names the attributes to combine: names or globs separated by spaces, ^ removing what it matches. **Output Values** is the method, the same as Output Positions with Concatenate and Concatenate in Weight Order added, which build an array attribute from the values in point-number or weight order. The weighted methods read **Weight Attribute**. The result is written to the point each gathered set fuses onto, and to the other points of the set. An attribute the method cannot combine, such as an array attribute, is skipped with a warning. The position attribute is governed by Output Positions and is not touched.
- **Point Group Names** names the point groups to update. **Group Propagation** decides whether the gathered points are in each group: Union when any of them was, Least Point Number or Greatest Point Number as that point was, Intersect when all were, Most Common when at least half were.

## Outputs

- **Use Snapped Points Group** puts every point of a cluster that remains in the output in the point group **Snapped Points Group**.
- **Use Snapped Destination Attribute** writes the integer point attribute **Snapped Destination Attribute**: the output number of the point its cluster fused onto, or the Target point number with a Target input, and -1 on points that did not snap.
