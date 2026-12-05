# GeoCarve

Tolerance: none recorded.

GeoCarve keeps or removes the part of each curve between two U values, and splits curves at break points. It works on polygons, polylines and Bezier curves. **Group** limits the primitives that are carved; an empty group selects every primitive. Primitives that are not curves pass through.

Curves that change come out as polylines, after the other primitives in the output numbering. A Bezier curve is cut exactly at the U value and its kept part is sampled at ten steps per span, with the cut points on the curve. A curve whose kept part is all of it, and that no break point splits, passes through untouched.

## First U and Second U

- **Use First U** and **First U** bound the carved part at its start. Off, it starts at the start of the curve.
- **Use Second U** and **Second U** bound it at its end. Off, it runs to the end of the curve.

Values outside the curve are clamped to its ends. On an open curve the two values are put in order. On a closed curve, and on a polyline that ends where it starts, a First U past Second U carries the carved part through the start of the curve.

## Domain

- **Normalized Arc Length** measures U as a fraction of the curve's length: 0 is the start and 1 the end.
- **Parametric** measures U in the curve's own parameter: the number of segments from the start of a polygon or polyline, the number of spans from the start of a Bezier curve.

## Operation

- **Extract** keeps the part between First U and Second U.
- **Cut** keeps everything outside it, which can leave two curves.

Attributes of the new points and vertices are interpolated between the vertices (control points for a Bezier curve) around them, and primitive attributes and groups are copied.

## Break Points

U values, in the units of **Domain** and separated by spaces or commas, at which the result is split into separate curves. Each kept part is split at the break points it contains: an open curve with three break points inside it becomes four curves. A closed curve that is otherwise kept whole opens at its first break point, so three break points make three curves.

## Treat Polygons As Closed

On, a polygon is carved around its whole outline. Off, it is carved from its first vertex to its last.
