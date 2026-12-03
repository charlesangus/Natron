# GeoCurve

Tolerance: none recorded.

GeoCurve builds one primitive through a list of points: a polygon or a polyline.

## Points

- **Coordinates** lists the points as `x,y,z` terms separated by spaces or line breaks; `z` is 0 when left out, so `0,0 1,2` is two points in the XY plane.
- With the **Points** input connected, the points of the input geometry are used in point order and **Coordinates** is ignored. Only their positions are read; the output holds just the new primitive.

## Type

- **Polygon** is a closed face and needs at least 3 points.
- **Polyline** is a chain of straight segments and needs at least 2 points. **Close** joins the last point back to the first.
