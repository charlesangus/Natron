# GeoBoolean

Tolerance: none recorded.

GeoBoolean combines two sets of polygons, A and B: their union, their intersection, one minus the other, the pieces they cut each other into, or the regions picked by how deeply A and B nest. Polygons are cut exactly where they cross, so the result is watertight wherever the inputs are.

## Sets

**A Group** picks the polygons of A, and **B Group** those of B, as primitive group patterns; empty picks every polygon. Without a B input, **B Group** picks the second set from A: with **A Group** empty, A is then every polygon B Group does not pick, and with both empty A operates on itself, which with **Resolve Self-Intersections** cleans up a solid that overlaps itself. Primitives that are not polygons pass through unchanged, and an info message counts them. Polygons the groups do not pick pass through too.

Each set is treated as a **Solid**, a closed volume whose polygons face outward, or a **Surface**, an open sheet with no inside. A surface is cut by the other set and keeps the parts the operation selects, but is never capped or filled. A solid that is not closed, or whose polygons do not face one consistent way, gets a warning naming the problem primitives as a group pattern; its result is then only as good as its inside can be told from its outside.

**Resolve Self-Intersections** counts space that a set overlaps more than once as inside it once, so faces buried inside the set are removed. Off, every face of the set bounds it on its own: overlapping parts each keep their faces.

## Operations

- **Union**: the space inside A or B.
- **Intersect**: the space inside both.
- **Subtract**: A minus B, B minus A, or both as separate pieces.
- **Shatter**: the closed pieces A and B cut each other into: A minus B and the overlap (**A Pieces**), B minus A and the overlap (**B Pieces**), or all three (**Both**). Each piece has its own points.
- **Custom**: the space whose depth inside A lies between **A Depth Min** and **A Depth Max** and whose depth inside B lies between **B Depth Min** and **B Depth Max**, as picked by **Output Pieces Matching**: both ranges, only A's, only B's, or exactly one of them. Depth counts how many times a point is enclosed, so on three nested boxes an **A Depth Min** of 3 keeps only the innermost. With **Merge Adjacent Pieces** off, each enclosed region is a closed piece of its own instead of merging with the regions it touches.
- **Seam**, **Detect** and **Resolve** are not available yet; picking one is an error.

An empty B leaves A as it is for Union and Subtract and gives nothing for Intersect.

Faces where A and B coincide come out once. Attributes carry over: point and vertex attributes are interpolated across the cut polygons, primitive attributes and primitive groups are copied from the polygon each face came from, and normals of faces turned around are negated.

## Polygons

The cut works on triangles. **Detriangulate** joins them back:

- **All Polygons**: the flat triangles of each source polygon join back into polygons. A region whose outline is not a single loop, such as one with a hole, stays as triangles.
- **Only Unchanged Polygons**: polygons nothing cut come out as they went in; cut ones stay triangles.
- **No Polygons**: everything comes out as triangles.

## Output Groups

**A Inside B**, **A Outside B**, **B Inside A** and **B Outside A** each make a primitive group, named by the field beside them, of the output faces from one set that lie inside or outside the other. Against a surface every face counts as outside.

The seam cleanup options, **Generate A-A Seams**, **Generate B-B Seams** and **Generate A-B Seams**, the detection groups and lists, and the **A-A Seams**, **B-B Seams** and **A-B Seams** edge groups are not available yet and change nothing.

## Controls

- **A Group**, **A Treat As** and **A Resolve Self-Intersections** pick and describe set A; the B controls do the same for B.
- **Operation**, **Subtract** and **Shatter** choose what to build.
- **Detriangulate** chooses how many triangles join back into polygons.
- **A Depth Min**, **A Depth Max**, **B Depth Min**, **B Depth Max**, **Output Pieces Matching** and **Merge Adjacent Pieces** drive **Custom**.
- **Assume Seam Polygons Are Flat**, **Unique Points Along Seams**, **Collapse Tiny Seam-Adjacent Edges** and **Edge Length Threshold** are seam cleanup options, not available yet.
- **Generate A-A Seams**, **Generate B-B Seams** and **Generate A-B Seams** drive **Seam**; **AxA Polygons**, **AxB Polygons**, **AxA List** and **AxB List** with their names drive **Detect**. Neither mode is available yet.
- The Output Groups page names the inside and outside groups, and the seam edge groups, which are not available yet.
