# USDComponentGeometryVariants

Gathers the geometry of several USDComponentGeometry nodes as the variants of one
variant set of a USD component. Connect each geometry node to an input.

Each input becomes a variant of the set on `/ASSET`. The variant is named by the
input's geometry node, with **Prefix** in front, and holds what the input's stack
authors under `/ASSET`. Whatever was stacked over the geometry node before this
node, such as a material, stays inside that input's variant. The node emits one
layer, tagged as the component's geometry, that starts a stack of its own.

- **Variant Set** is the name of the variant set. `geo` by default.
- **Prefix** is put in front of the name of every variant.
- **Working Variant** is the variant the viewer shows, picked from a menu of the
  inputs' names. It is a choice of view only: it is authored in a separate layer
  that USDComponentOutput leaves out, and that a USDWrite leaves out when Strip
  Layers Above Breaks is on, so the published files select no variant through it. With no pick, the first input's variant shows.

The node fails, naming the inputs, when an input has no geometry part, when two
inputs give the same variant name, or when a name is not a valid variant name.

Tolerance: none recorded.
