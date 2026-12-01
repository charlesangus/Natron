# GeoSort

Tolerance: none recorded.

GeoSort renumbers the points and the primitives. Nothing else changes: every attribute, group and vertex follows its element, and each primitive keeps its points in the same order. Gaps left by deleted elements are closed up.

## Sorting

**Point Sort** and **Primitive Sort** each choose a mode. Sorting is ascending and stable, so elements with equal keys keep their order. A primitive's position is the mean of its points.

- **No Change**: keep the order.
- **By Vertex Order**: points in the order the primitives' vertices first use them, unused points last; primitives by their lowest point number.
- **Random**: a shuffle that depends only on **Seed** and the element's number.
- **Along Vector**: by the dot product of the position with **Vector**.
- **Near to Point**: by distance from **Point**.
- **By Attribute**: by one component of **Point Attribute** or **Primitive Attribute**, chosen with **Point Component** or **Primitive Component**. It is an error when the attribute is missing, holds text or arrays, or has no such component.
- **Reverse**: the last element first.
- **Shift**: the element at number i + **Offset** moves to number i, wrapping around; a negative offset shifts the other way.

**Reverse Points** and **Reverse Primitives** flip the order again after the sort.
