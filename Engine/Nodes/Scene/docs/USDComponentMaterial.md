# USDComponentMaterial

Adds the materials of a USD component to the scene. The node stacks one layer,
tagged as the component's material, over its **Scene** input: the geometry below
stays in the scene and travels to the output. Feed it to another
USDComponentMaterial for one more material variant, or to a USDComponentOutput.

The look comes from the **Look** input, whose layers are read without loading any
payload, or from **File** while the input is unconnected. The node bakes it at
the source root, with the materials that lie outside the root moved under it into a
scope named `mtl`. The look's materials land once, under `/ASSET` (so its `mtl`
scope becomes `/ASSET/mtl`), and its bindings land on every prim of the Scene
input the **Target Pattern** matches, each binding naming those materials.

- **File** is a look file, such as one a USDWrite wrote from a USDBakeLook.
  **Reload** reads it, and the files it brings in, again.
- **Source Root** is the prim of the look to take. Empty takes `/ASSET` when the
  look has it, else the look's default prim. A look with neither is an error
  until you name a prim.
- **Target Pattern** picks the prims of the Scene input the look's bindings land
  on, each getting its own copy of them. Empty takes `/ASSET/geo//<leaf>`, where
  `<leaf>` is the last name of the source root the look resolves to, as the
  knob's tooltip shows: a look baked at `/chair` lands on every prim named
  `chair` under `/ASSET/geo`, such as `/ASSET/geo/render/chair` and
  `/ASSET/geo/proxy/chair`, at any depth. A look whose source root is `/ASSET`
  lands on `/ASSET`. A pattern matching nothing warns, naming the pattern, and
  adds the materials with nothing bound to them.
- **Match By** says how the look's prims under the source root find the prims
  they bind under each match.
  - Path (the default) binds the prim at the same path under the match as under
    the source root: the look's `/chair/seat` binds
    `/ASSET/geo/render/chair/seat`.
  - Name binds every prim under the match with the same name, wherever it sits:
    the look's `/chair/seat` binds `/ASSET/geo/render/stool/legs/seat`. A
    GeomSubset binds the subset of the same name under a prim named like the
    look's parent of it, so `/chair/seat/top` binds the `top` subset of each
    matched `seat`. A binding on the source root binds the match itself. A look
    prim matching several prims binds all of them and the node warns, naming
    them; a look prim matching none warns too. Prims below a payload the viewer
    has not loaded are not matched, and the node says how many were skipped.
- **Variant Set** is the variant set of the component's materials, `mtl` by
  default.
- **Variant Name** is the name this look has in that set. It follows the node's
  name until you type another. The look is authored inside that variant of
  `/ASSET`, and the viewer shows it through a layer flagged as context, which
  publishing leaves out. Empty adds the look to `/ASSET` without a variant.

The node checks the look against the scene as it composes, and warns, naming up to
three prims of each kind, about the prims the look binds that the scene lacks, that
sit inside instances, or that a stronger opinion binds to another material. A
missing prim's warning also says how the look landed: by path or by name, under
the prims the Target Pattern matched.

Tolerance: none recorded.
