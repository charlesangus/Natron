# GeoResample

Tolerance: none recorded.

GeoResample replaces polygons, polylines and Bezier curves with polylines whose points are evenly spaced along the curve's length. **Group** limits the primitives that are resampled; an empty group selects every primitive. Primitives that are not curves pass through. The new polylines come after the other primitives in the output numbering.

## Segment count

- **Use Maximum Segment Length** and **Maximum Segment Length** give each curve the fewest segments that are all at most that long.
- **Use Maximum Segments** and **Maximum Segments** limit how many segments a curve gets. On its own every curve gets exactly that many; with the length enabled too, the smaller count wins.
- With neither enabled, curves pass through unchanged.

## Last Segment

Applies while the maximum segment length decides the count.

- **Even Subdivisions** makes every segment the same length, at most the maximum.
- **Keep Remainder** makes every segment exactly the maximum length except the last, which is what is left.

A curve that is a whole number of maximum lengths long, up to rounding, has no remainder segment.

## Treat Polygons As Closed

On, a polygon is resampled around its whole outline and its polyline returns to the first point. Off, it is resampled from its first vertex to its last. Bezier curves follow their own closed flag. Polygons come out as polylines either way.

## Output Curve U and Output Tangent U

- **Output Curve U** writes a float point attribute (named by **Curve U Attribute**, `curveu` by default) holding each new point's distance along its curve as a fraction of the curve's length: 0 at the start, 1 at the end. On a closed curve the repeated end shares the first point, so the attribute stays 0 there.
- **Output Tangent U** writes a unit vector point attribute (named by **Tangent U Attribute**, `tangentu` by default) holding the curve's direction at each new point. On a polyline it is the direction of the segment the point lies on, and at a vertex the segment that starts there; on a Bezier curve it is the derivative of the curve.

## Attributes

Points follow the curve's shape: a Bezier curve is sampled exactly, so the new points lie on it. Point and vertex attributes are interpolated between the two vertices around each new point, which for a Bezier curve are the control points at the ends of its span, weighted by the position within the span. Integer, string and array attributes take the nearer one. Primitive attributes and groups are copied to the new polyline; groups of points and vertices follow the nearer source element.
