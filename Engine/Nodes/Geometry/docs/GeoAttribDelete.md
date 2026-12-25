# GeoAttribDelete

Tolerance: none recorded.

GeoAttribDelete removes attributes from the geometry of its Source input by name. Each element class, points, vertices, primitives and the detail, has its own pattern. Element counts, topology and the values of the attributes that remain are unchanged; only the deleted attributes' storage is dropped. Groups, shown as `group:<name>` columns and read as `@group_<name>`, are kept: GeoGroup edits them.

P is never deleted. When the point pattern names P on its own, the node shows an info message and leaves it in place. A pattern that matches nothing is not an error: the geometry passes through unchanged. Without geometry on the Source input the node outputs nothing.

## Patterns

**Point Attributes**, **Vertex Attributes**, **Primitive Attributes** and **Detail Attributes** each hold names or globs separated by spaces, read from left to right: `*` matches any run of characters and `?` one character, and a term starting with `^` removes the names it matches from the ones before it. `* ^N` selects every attribute but N; `C* uv` selects Cd, Cs and uv. A blank pattern selects nothing.

## Controls

- **Prepend Reference** puts the names of the Reference input's attributes of each class in front of that class's pattern, so the attributes the Reference has are selected along with the typed ones. A name the Source does not have selects nothing, and a `^` term in the typed pattern can still remove a Reference name. The Reference input is only read while this is on; with it off, or with nothing on the Reference input, only the typed patterns count.
- **Delete Non Selected** turns each pattern around: the attributes it selects are kept and every other attribute of that class is deleted. A blank pattern then deletes every attribute of its class, P apart.
- **Point Attributes** names the point attributes to delete.
- **Vertex Attributes** names the vertex attributes to delete.
- **Primitive Attributes** names the primitive attributes to delete.
- **Detail Attributes** names the detail attributes to delete.
