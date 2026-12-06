# USDComponentMaterial

Adds the materials of a USD component to the scene. The node stacks one layer,
tagged as the component's material, over its **Scene** input: the geometry below
stays in the scene and travels to the output. Feed it to another
USDComponentMaterial for one more material variant, or to a USDComponentOutput.

The look comes from the **Look** input, whose layers are read without loading any
payload, or from **File** while the input is unconnected. The node bakes it at
the source root, with the materials that lie outside the root moved under it into a
scope named `mtl`, and moves the result to `/ASSET`, where the component's parts
live.

- **File** is a look file, such as one a USDWrite wrote from a USDBakeLook.
  **Reload** reads it, and the files it brings in, again.
- **Source Root** is the prim of the look to take. Empty takes `/ASSET` when the
  look has it, else the look's default prim. A look with neither is an error
  until you name a prim.
- **Variant Set** is the variant set of the component's materials, `mtl` by
  default.
- **Variant Name** is the name this look has in that set. It follows the node's
  name until you type another. The look is authored inside that variant of
  `/ASSET`, and the viewer shows it through a layer flagged as context, which
  publishing leaves out. Empty adds the look to `/ASSET` without a variant.

The node checks the look against the scene as it composes, and warns, naming up to
three prims of each kind, about the prims the look binds that the scene lacks, that
sit inside instances, or that a stronger opinion binds to another material.

Tolerance: none recorded.
