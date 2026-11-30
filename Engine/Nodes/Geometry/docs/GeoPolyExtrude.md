# GeoPolyExtrude

Tolerance: none recorded.

GeoPolyExtrude pushes polygons of its Source input out along their normals and joins them to where they came from with side polygons. Other primitive types, and polygons under three vertices, pass through untouched.

## Fronts

The selected polygons gather into fronts, and each front moves as one piece:

- **Connected Components**: polygons sharing an edge form one front, so a patch extrudes as a single block. With **Split Group** on, edges of **Split Group Name** do not join polygons, which splits the patch along them. An empty split group splits nothing.
- **Individual Elements**: every polygon is its own front.

A front's normal is the average of its polygons' unit normals, each found by Newell's method so that a non-planar polygon still gets a best-fit normal. Its centre is the average of its points.

## Moving the front

- **Distance** moves the front along its normal.
- **Inset** moves the front's boundary inward, each boundary edge staying parallel to the original; a negative inset moves it outward. Points inside the front do not move with the inset.
- **Limit Insetting** stops the inset where a boundary edge would shrink to nothing, so the front never turns inside out. A square inset by more than half its width ends with every point at its centre. **Use Common Limit** stops every front at the smallest front's limit.
- **Twist** turns the front about its normal through its centre, in degrees.
- **Divisions** is the number of rows of side polygons; each row is an even step of distance, inset and twist.

## Output

- **Output Front** keeps the moved polygons. They are the original polygons, rewired to new points, so they keep their element numbers, attributes and groups. With it off they are deleted.
- **Output Back** adds a reversed copy of the original polygons where they were, closing the extrusion.
- **Output Side** adds one quad per boundary edge per division. Side points and vertices take their attributes from the points and vertices they come from; side vertex values blend from the polygon next to the edge, at the back, to the front polygon's own values, at the front. New polygons copy the primitive attributes of the polygon they come from.
- **Front Group**, **Back Group** and **Side Group** put the front, back and side polygons in primitive groups. **Front Boundary Group** and **Back Boundary Group** put the edges where the sides meet the front and the original geometry in edge groups. With **Preserve Groups** off, an output group that already exists is emptied first.
- **Copy Edge Groups** adds the new front edges and side row edges to the edge groups of the edges they copy. **Copy Point Groups** adds the new points to the groups of the points they copy. **Copy Primitive Groups** adds the back and side polygons to the groups of the polygon they come from.

Original points that no polygon uses any more are deleted. Element numbers of deleted elements stay free, and elements are visited in element number order.

## Controls

- **Group** picks the polygons to extrude, as a primitive group pattern; empty picks every polygon. A group name that does not exist is an error naming it.
- **Divide Into**, **Split Group** and **Split Group Name** gather the polygons into fronts.
- **Distance**, **Inset**, **Twist** and **Divisions** shape a straight extrusion.
- **Extrusion Mode**, **Spine Shape** and the Spine page, the Transform page, **Add Vertex Normals** with its cusp controls, **Generate Unwrapped Texture Coordinates for Sides** with **Style** and **Scaling**, and the Local Control page are present but currently have no effect: every front extrudes straight along its primitive normal.
