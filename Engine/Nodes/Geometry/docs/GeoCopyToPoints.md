# GeoCopyToPoints

Tolerance: none recorded.

GeoCopyToPoints copies its Prototype input onto every point of its Points input. Each copy is placed, turned and scaled by its target point's attributes, and the target point's other attributes and groups can be passed on to the copy. See [Scattering](Scattering.md) for a whole scattering setup.

## Placing the copies

With **Use Target Orientations** on, each copy is transformed by its target point's attributes, read as row vectors applied in this order:

- With `transform` (3x3 or 4x4): `pivot`, then `transform`, then `P + trans`. A 4x4 transform's own translation is not used, and `orient`, `N`, `v`, `up`, `rot`, `scale` and `pscale` are ignored.
- Otherwise with `orient`: `pivot`, `scale` times `pscale`, `orient`, `rot`, then `P + trans`.
- Otherwise: `pivot`, `scale` times `pscale`, an alignment, `rot`, then `P + trans`.

The alignment turns the copy's +Z towards a direction:

- `N` with a nonzero `up`: +Z along N and +Y towards up.
- `N` alone: the shortest rotation from +Z to N.
- Without N, the implicit normal (see **Use Implicit Normal**) when it is nonzero, then `v`, with or without `up` in the same way.
- Nothing: no turn.

`rot` turns the aligned copy in the Points input's space, after the alignment. Point, vector and normal attributes of the copy are transformed with it.

With **Use Target Orientations** off, each copy is only moved to its point's P.

## Velocity

A target point's `v` and `w` (angular velocity in radians per second) always reach the copy. Expanded copies add, to each copied point's `v` (the Prototype's own `v`, transformed, or zero), the target's `v` plus `w` crossed with the point's offset from `P + trans`. Packed copies carry `v` and `w` as primitive attributes. The attribute rules do not handle `v`, nor `w` on packed copies.

## Pieces

With **Use Piece Attribute** on, each target point gets only the piece of the Prototype whose **Piece Attribute** matches the point's value, instead of the whole Prototype. The target attribute must be an integer or a string point attribute.

- The Prototype's pieces are its primitives with a primitive attribute of that name.
- Otherwise, its points with a point attribute of that name, together with the primitives all of whose points share one value.
- With an integer target attribute and no such Prototype attribute, the value is the number of the one Prototype primitive to copy.

A target point whose value matches no piece gets no copy. With **Pack And Instance**, every copy of one piece shares one packed geometry, and **Pivot** uses each piece's own bounding box.

## Controls

- **Source Group** selects the part of the Prototype to copy with a group pattern. **Source Group Type** says whether it selects points or primitives; Guess From Group decides from the groups and attributes the pattern names, and picks primitives when it names neither. Selected primitives bring the points they use. Selected points bring the primitives all of whose points are selected, and are kept even when no primitive uses them.
- **Target Group** selects the target points to copy onto. Empty means every point.
- **Use Piece Attribute** and **Piece Attribute** (default `variant`) copy pieces, as described above.
- **Pack And Instance** makes each copy one packed primitive that shares the Prototype instead of repeating it.
- **Pivot** (packed copies) says which point of the Prototype lands on the target point: its origin, or the centre of its bounding box.
- **Display As** (packed copies) says how the viewer and USD scenes draw the copies: Full Geometry, Point Cloud, Bounding Box, Centroid or Hidden. Rendering is unchanged. The value is written to the `viewportlod` primitive attribute. USD export turns Bounding Box and Centroid into the bounds and origin draw modes, and records every value as the `viewportlod` primvar.
- **Use Target Orientations** and **Use Implicit Normal**: see Placing the copies. The implicit normal is the average of the Points input's vertex normals at the point when that input has a vertex `N`. Otherwise it is the normal of the polygons around the point.
- **Reset Attributes** replaces the rules below with the default one.
- **Target Attributes** is a list of rules. Each rule has these columns:
  - **Enabled**;
  - **Attributes**: names or globs separated by spaces or commas, where a name starting with `^` is left out;
  - **Apply To**: points, vertices or primitives of each copy;
  - **Apply Method**.

## Attribute rules

Each target point attribute and point group takes its class and method from the last enabled rule whose pattern selects it. A name that no rule selects is not passed on. The default rule copies every attribute to points, except those that place the copies: `v`, `Alpha`, `N`, `up`, `pscale`, `scale`, `orient`, `rot`, `pivot`, `trans` and `transform`.

- **Copy** replaces the copy's value.
- **Multiply**, **Add** and **Subtract** combine numbers with the copy's own value of that name, component by component. A one-component target value applies to every component. When the copy has no numeric value of that name, Multiply and Add copy the target's value and Subtract copies it negated.
- **Nothing** leaves the attribute out.

For groups, Copy makes the copy's elements members when the target point is. Multiply keeps the copy's members only where the target point is a member, Add adds them, and Subtract removes them; without a Prototype group of that name, Subtract makes members of copies whose point is not one.

Material paths (`shop_materialpath`, `usdmaterialpath` and `material_override`) always go to primitives, even when no rule selects them. A rule that leaves one out with `^` drops it, unless a later rule selects it again.
