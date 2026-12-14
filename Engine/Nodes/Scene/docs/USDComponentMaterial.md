# USDComponentMaterial

Adds the materials of a USD component to the scene. The node stacks one layer,
tagged as the component's material, over its **Scene** input: the geometry below
stays in the scene and travels to the output. Feed it to another
USDComponentMaterial for one more material variant, or to a USDComponentOutput.

The look comes from the **Look** input, whose layers are read without loading any
payload, or from **File** while the input is unconnected. The node bakes it at
the source root, with the materials that lie outside the root moved under it into a
scope named `mtl`. The look's shading prims (its materials, and any node graphs
and shaders outside a material) land once, each directly under `/ASSET/mtl` by
its own name, wherever it sat under the source root: `/chair/Materials/Cloth`
lands at `/ASSET/mtl/Cloth`. Those already in the look's own `mtl` scope keep
their names first; another with a name already taken lands as `<name>_1`,
`<name>_2` and so on, and the node warns, naming both. The look's bindings land
on every prim of the Scene input the **Target Pattern** matches, each binding
naming those materials.

When `/ASSET` in the Scene input has a geometry variant set, the one a
USDComponentGeometryVariants authors under its **Variant Set** name (`geo` for a
component read from a file), the node matches the **Target Pattern** once
with each of its variants selected, whichever variant the scene selects, and
the look's bindings land on every prim any of them matched. A look therefore
binds a box variant and a sphere variant alike, even when their prims are named
differently, and the Working Variant you view changes nothing in the result.
The look's geometry lands as overs that define nothing, so a binding on a prim
the selected variant lacks has no effect and no variant gains another's prims;
its materials stay defined. A match inside a match is dropped only within one
variant: when one variant's match lies inside another's, the look lands on
both, and under the inner one the two copies merge, the inner one's opinion
winning where both author the same one. Each warning is given once, naming the
geo variants it was found in, and the pattern warns that it matches nothing
only when it matches nothing in every variant. A look taken from a chain of
material assignments over the variants holds only the bindings of the variant
that chain saw; bake the look from a scene of its own to bind the other
variants.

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
  lands on `/ASSET`. A match inside another match of the same geo variant is
  dropped, for the default
  and for a pattern you type: `/ASSET/geo/render/chair/chair` gets the look only
  through `/ASSET/geo/render/chair`. A pattern matching nothing warns, naming
  the pattern, and adds the materials with nothing bound to them; that warning
  is the only one.
- **Match By** says how the look's prims under the source root find the prims
  they bind under each match.
  - Path (the default) binds the prim at the same path under the match as under
    the source root: the look's `/chair/seat` binds
    `/ASSET/geo/render/chair/seat`.
  - Name binds every prim under the match with the same name, wherever it sits:
    the look's `/chair/seat` binds `/ASSET/geo/render/stool/legs/seat`. A
    GeomSubset binds the subset of the same name only under a prim its look
    parent matched, so `/chair/seat/top` binds the `top` subset of each matched
    `seat` and not a `top` under a prim named otherwise. A binding on the source
    root binds the match itself. A look prim matching several prims binds all of
    them and the node warns, naming them; a look prim matching none warns too.
    When several look prims match one prim, only the first of them in path
    order binds it, and the node warns, naming the prim, that look prim and the
    others. Prims below a payload the
    viewer has not loaded are not searched: the node says how many payloads
    were skipped, and names the look prims that matched nothing as ones that
    may match inside them rather than as missing. A collection binding that
    selects its members by expression keeps its expression with only the
    source root swapped for the match, so its members are found by path, not by
    name.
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
