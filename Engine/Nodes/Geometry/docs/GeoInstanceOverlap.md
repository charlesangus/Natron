# GeoInstanceOverlap

Tolerance: none recorded.

GeoInstanceOverlap finds the points whose copies would overlap once GeoCopyToPoints copies its prototypes onto them, and removes those points or pushes them apart. Put it between the points (a GeoScatter, say) and the GeoCopyToPoints.

## Inputs

- **Points** (input 0): the points to thin out or spread. They pass through with every attribute and group kept.
- **Surface** (input 1, optional): with Push, every moved point is put back on the closest point of this geometry's polygons.
- **Prototype0**, **Prototype1**, ... (inputs 2 and up): the geometry each point stands for.

## Placing the copies

Each point is placed exactly as GeoCopyToPoints places an expanded copy with **Use Target Orientations** on: from its `transform`, `orient`, `N`, `v`, `up`, `rot`, `scale`, `pscale`, `trans` and `pivot` attributes (see GeoCopyToPoints). The implicit normal is not used: points with neither `N`, `orient` nor `transform` are not turned.

The point's integer `variant` attribute, else its `piece` attribute, picks its prototype: 0 is the first connected Prototype input, 1 the next connected one, and so on. Without either attribute, every point copies the first connected Prototype. A value naming no connected Prototype is reported in a warning, and that point never overlaps anything. A GeoMerge of the same Prototype inputs in the same order, with a matching primitive `variant` attribute, gives a GeoCopyToPoints (with **Use Piece Attribute**) the same pieces.

A Prototype with no geometry, and a point with a `pscale` or `scale` of 0, never overlap. A Prototype holding packed or VDB primitives is tested by its bounding box for every Shape.

## Controls

- **Shape**: what each copy is tested with. One Shape applies to every Prototype.
  - Oriented Box (default): the Prototype's bounding box, turned and scaled with the copy.
  - Sphere: the sphere about the bounding box centre through the Prototype's farthest point, scaled by the copy's largest scale.
  - Footprint: a circle across the **Up Axis** through the copy's farthest point; height is ignored, for spacing tree canopies.
  - Convex Hull: the convex hull of the Prototype's points, turned and scaled with the copy. A hull of more than 128 points is reduced to 128 of them; copies then count as overlapping up to the largest distance of a dropped point from the reduced hull apart (about two percent of the size of a dense scanned rock), and a real overlap is never missed.
- **Padding**: how far apart copies must stay, in world units.
- **Up Axis** (Footprint): X, Y (default) or Z.
- **Mode**:
  - Remove (default): copies are kept in **Priority** order, and each one that overlaps a copy already kept is removed.
  - Push: overlapping copies move apart along their contact direction, half the overlap each, for at most **Iterations** rounds, back onto the Surface after each round when one is connected. With a Surface, copies only move along it: each pair separates within the plane of the surface at the two points (the mean of their face normals there), by however far it takes to part them along that plane, so flat copies that overlap least across the surface still slide apart on it, on slopes and uneven ground too. Without a Surface they move in any direction. Copies on the same spot separate along a direction drawn from the **Seed**. Priority does not change how far a copy moves.
- **Priority**: Random (default) draws the order from the Seed. Attribute Ascending and Attribute Descending sort by the **Priority Attribute** (default `pscale`, its first component), smallest or largest first; with `pscale` descending, the biggest copies win.
- **Seed**: changes the Random order and the separation direction of copies on the same spot.
- **Iterations** (Push, default 10): the most rounds of separation.
- **Leftover Action** (Push): copies still overlapping after the last round are removed in Priority order (Remove, default) or kept (Keep).
- **Output Group**: blank deletes the removed points. A group name keeps every point and puts the removed points, and with Push the moved ones, in a point group of that name, to look at in the viewer or delete with a GeoDelete.

Results depend only on the inputs, the controls and the Seed, never on the number of threads.
