# GeoUVEdit

Tolerance: none recorded.

GeoUVEdit moves the uvs of the geometry on its Source input by hand, in the viewer's UV view. Only the chosen uv attribute changes; points, faces and every other attribute pass through, and pages no edit touches stay shared with the input.

## UV Attribute

**UV Attribute** is the attribute the edits move. It lists the float vertex and point attributes of two or three components the input has, once the node has cooked; positions, normals, colours and velocities are left out. When a vertex and a point attribute share the name, the vertex one is edited. Only the first two components (u and v) move; a third component is kept as it is.

**Edited Class** shows which class the edits move:

- **Vertex**: each edit moves the uv of one face corner. Corners of neighbouring faces that share a point keep their own uvs, so a seam can be opened or closed corner by corner. Geometry from GeoPrimitive and GeoUVFlatten has vertex uvs.
- **Point**: each edit moves the uv of a point, so it moves in every face that shares the point.

## Edits

Edits are offsets added to the uvs of the input. A second edit of the same corner or point adds to the first. **Reset** removes every edit, so the input passes through unchanged. Each edit, and Reset, is one undoable step. Edits are baked in: they are not animated.

## When the input changes

Edits are stored by vertex or point number, together with the attribute class and a fingerprint of the input's topology: its point, vertex and face counts, each face's type and corner count, and which point each corner uses. If the input's topology later differs, the numbers may name other corners or points, so GeoUVEdit applies none of its edits, passes the input through and shows a warning. The same happens when UV Attribute is missing from the input, or is on the other class than the edits were made on. The edits are kept, so reconnecting the input they were made on applies them again; press Reset to start over. Changing the uvs upstream without changing the topology keeps the edits, which are then added to the new uvs.
