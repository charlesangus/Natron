# GeoPolyBevel

Tolerance: none recorded.

GeoPolyBevel rounds or chamfers polygon edges and cuts off corners. Each bevelled edge is replaced by a strip of polygons between two cuts, one in each of the edge's polygons, and the holes left where bevelled edges meet are closed. The result is the same on every run and every machine.

## Selection

**Group** names what to bevel. With **Group Type** set to **Edges**, it is an edge pattern such as `p3-4-5`, an edge group, or point groups whose points are joined by an edge; empty bevels every edge. With **Points**, it is a point group pattern; empty bevels every point. **Guess** picks Edges when the pattern names edges or is empty, and Points when it names points.

Only edges shared by exactly two polygons are bevelled; unshared boundary edges are left alone. **Ignore Flat Edges** also leaves edges whose two polygons face within **Flat Angle** degrees of each other.

**Ignore Shared Points** applies to point bevels: a selected point joined by an edge to another selected point is left alone, so only isolated corners are cut.

The geometry around every point being bevelled must be manifold. An edge shared by more than two polygons, an edge used twice in the same direction, or polygons meeting only at a point is an error naming the point or edge; clean the geometry first, for example with GeoClean.

## Offset

**Offset** is how far each cut lies from the bevelled edge, measured square to the edge in the plane of each polygon. A point bevel cuts **Offset** along each edge leaving the point.

With **Clamp Overlap** on, the offset is lowered everywhere until no two cuts pass each other along an edge, so no polygon turns over; an info message shows the offset used. With it off, a large offset can turn polygons inside out.

## Profile

**Divisions** is the number of rows of polygons across each bevel. **Profile Shape** gives the cross-section when there is more than one row:

- **Round** follows a circular arc between the two cuts. **Convexity** at 1 bulges outward along the arc, 0 is a flat chamfer and -1 dips inward as far.
- **Linear** is a flat chamfer.
- **Custom** follows **Profile Ramp**, whose height across the bevel is 0.5 for the flat chamfer and 1 for the original corner, scaled by **Profile Scale**.

## Corners

**Point Filling** closes the hole where three or more bevelled edges meet, and caps point bevels. **None** leaves the holes open. **Flat** closes each with a single polygon. **Patch** fills holes bounded only by bevel profiles with a grid of quads that follows the profiles; other holes, and every hole with one division, get a single polygon.

Where exactly two bevelled edges meet at a point with at most one other edge between them on either side, their strips meet directly and there is no hole. A bevelled edge that ends at a point folds its profile into the polygon around the end.

## Attributes and groups

Cut polygons keep their primitive attributes and groups. New polygons take those of the polygon they came from: a strip from one of its edge's polygons, a corner fill or cap from one of the polygons around its point. New points and vertices take point and vertex attributes interpolated from the polygons they lie in, so uv seams and other vertex attribute seams stay apart. Normals are renormalized. Points that only the bevel used are removed. The geometry is not compacted, so gaps left by earlier deletes stay.

**Output Edge Group**, **Output Point Group** and **Output Corner Group** put the strips, the point bevel caps and the corner fills in primitive groups named by **Edge Group Name**, **Point Group Name** and **Corner Group Name**.
