# USDComponentGeometry

Gathers the geometry of its scene inputs into the geometry part of a USD
component. The node emits one layer, tagged as the component's geometry, that
starts a stack of its own: nothing of the inputs' layers goes below it, so what
it emits is the component's geometry alone. Feed it to USDComponentGeometryVariants
or to a USDComponentOutput.

The layer holds `/ASSET`, an Xform, over a Scope named `geo`. Under `geo` go the
composed root prims of the **Render** input, copied as they compose: references,
variants and payloads are resolved, and the geometry lands as plain prims.
Anything GeoToUSD authored, its meshes and the GeomSubsets of its groups
included, is copied with it.

Connect a **Proxy** or **Sim Proxy** input and `geo` holds a Scope for each input
instead: `render`, `proxy` and `simproxy`, with the purposes render, proxy and
guide, which their prims inherit.

- **Variant Name** is the name this geometry has as a variant of the component's
  geometry. It follows the node's name until you type another.
- **Enforce Kind Hierarchy** clears the model kind of every prim copied below the
  component's root, so that nothing below the root claims to be a model. On by
  default.

The node copies the stage the viewer shows, so a payload the viewer has not loaded
brings in nothing, and the node warns, naming those prims, that their geometry is
not captured in this view. A publish through USDComponentOutput loads everything and captures it. The node
also warns about instances, which are copied as plain prims and lose their
instancing, and about prims whose kind it cleared, naming up to three of each.

Tolerance: none recorded.
