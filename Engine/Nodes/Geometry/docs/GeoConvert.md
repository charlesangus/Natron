# GeoConvert

Tolerance: none recorded.

GeoConvert converts Bezier curves to polylines. Primitives outside **Group**, and primitives that are not Bezier curves, pass through untouched; an empty group selects every primitive.

## Bezier To Polyline

Every span of a curve is cut into segments and a new point is placed on the curve at each cut.

- **Segments Per Span** gives every span the same number of segments.
- **Segment Length** gives each span as many equal steps in its parameter as fit its length, at least one.

A closed curve becomes a polyline whose last vertex reuses its first point. Control points that no other primitive uses are removed.

## Attributes

Primitive attributes are kept. Point and vertex attributes of a float type are interpolated linearly between the control points that bound the span; integer, string and array attributes take the value of the nearer control point. Groups are not carried over to the new primitives.
