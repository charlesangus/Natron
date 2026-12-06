# USDComponentOutput

Assembles a USD component from the parts upstream. Feed it the stack a
USDComponentGeometry starts, with USDComponentMaterial and
USDComponentGeometryVariants nodes after it. The node sorts the layers of its
**Scene** input into the component's geometry, its materials, and every other edit,
leaving out the layers flagged as context: those under a USDLayerBreak and the
layers that only show a variant in the viewer. Each part is flattened into one
layer.

The node's output is the component itself: a root prim of kind `component`, with
its asset info and a payload holding the parts, stacked on its own. A USDReference
takes it as its **Source** input, and the viewer shows it under the root prim, with
the payload loaded as the viewer's load set decides.

- **Root Prim** is the name of the component's root prim, which holds everything
  the parts author under `/ASSET`. It follows the node's name until you type
  another.
- **Class Inherits** makes the root prim inherit from `/__class__/<Root Prim>`, so
  that a scene using the component can override every instance of it at once.
- **Instanceable** marks the root prim instanceable, so that the copies of the
  component in a scene share one prototype.
- **Set Default Variants** selects a variant of every variant set of the component,
  on its root prim and in each part.
- **Default Geometry Variant** and **Default Material Variant** are the variants
  of the geometry's and the materials' variant sets selected by default. The menus
  list the variants upstream. Any other variant set, and either of these while its
  menu is empty, defaults to its first variant.
- **Asset Name** is the name the component's asset info gives it. Empty takes the
  root prim's name.
- **Asset Version** is the version the asset info gives it. Empty authors none.

The node checks the component as it composes. A component without geometry, an
invalid variant set or variant name, two nodes authoring the same variant, or a
default variant that no part has is an error. Prims outside `/ASSET`, which are
left out, and prims below the root with a model kind of their own are warnings.

Writing the component's folder to disk is not available yet.

Tolerance: none recorded.
