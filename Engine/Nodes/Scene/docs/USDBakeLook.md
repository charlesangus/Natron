# USDBakeLook

Gathers the look of its Scene input under a root prim into a layer of its own:
the materials with their shader networks, and every material binding, whether
direct or through a collection. The scene composes as before, with the look
layer on top. The layer holds only material and binding specs, so written to a
file it is a look that can be applied to another stage.

- **Root Prim** is the prim whose look is baked. `/` takes the whole scene.
- **Materials Location** says where the materials the root's prims bind from
  outside the root go. Under Root copies them under the root, in the Materials
  Scope, so the look holds everything it binds; two materials with the same name
  get a numbered suffix and a warning names both. Keep Paths leaves them at
  their own paths outside the root.
- **Materials Scope** is the name of the prim under the root that holds those
  materials. Used by Under Root only, and disabled under Keep Paths.
- **Include Unbound Materials** also bakes the materials under the root that
  nothing under it binds.

The look is read from the composed scene, so a material the scene arrived with
is baked as well as one a USDAssignMaterial authored, and a relative texture
path is written as an absolute one. The node reads the scene with the payloads
the viewer has loaded and loads no others: the look below an unloaded payload
is not baked, and the node names those prims in a warning. A USDWrite loads
every payload, so the look it writes is complete.

The node does not mark anything upstream as context. Place a USDLayerBreak
before it and a USDWrite with Strip Layers Above Breaks on writes a file holding
only the look, with an optional USDConfigureLayer in front setting its save
path. With no break upstream the node warns that a write will include the
upstream stage too.

The node also warns, naming up to three prims of each kind, about bindings that
sit inside instances (USD ignores them where the look is laid over an instanced
prim), bindings and collections that name something the scene does not hold,
and materials renamed to avoid a clash.

Tolerance: none recorded.
