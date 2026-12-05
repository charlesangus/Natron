# GeoAttribBlur

Tolerance: none recorded.

GeoAttribBlur smooths point attributes by moving each point's value towards the average of its neighbours, over several iterations.

## Attributes and group

**Attributes** names the point attributes to smooth, separated by spaces. `*` and `?` are wildcards and a name starting with `^` is left out. It is an error when none matches, or when a match holds text or arrays. **Group** limits which points are smoothed; points outside it keep their values but still count as neighbours.

## Neighbours

**Mode** chooses where neighbours come from.

- Connectivity: the points joined by an edge of a polygon or polyline.
- Proximity: the points within **Proximity Radius**, at most **Max Points** of them, nearest first.

**Weighting** is Uniform, or Edge Length to count nearer neighbours more (the weight is the inverse of the distance between the points).

## Smoothing

Each iteration moves a point by **Step Size** (0 to 1) of the way to its neighbours' weighted average. **Iterations** repeats that; more iterations spread the values further.

In Connectivity mode the weight on both ends of an edge is the same and every point is divided by the same number, the largest weighted degree of any point. With no Group, no pinned points and a floating-point attribute, this keeps the sum of the attribute over all points as it was, so smoothing spreads values around without adding or losing any. Proximity mode takes each point's own neighbourhood, which is not mutual, so it does not keep the sum.

**Pin Border Points** keeps the values of points on the open border of the polygons and at the ends of open polylines (Connectivity mode). Pinned points still count as neighbours, so the sum is no longer kept. The sum is also not kept when a Group leaves out some connected points, or for an integer attribute, whose results are rounded.

Integer attributes are smoothed in floating point and rounded at the end.
