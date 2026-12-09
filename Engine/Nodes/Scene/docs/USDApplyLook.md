# USDApplyLook

Applies a look, a layer of materials and bindings such as a USDBakeLook makes,
to its Scene input. The look comes from the Look input when it is connected,
else from the File. In Layer and Sublayer modes the look's opinions sit in the
node's layer, at the node's place in the stack: stronger than the bindings the
scene arrived with, weaker than a USDAssignMaterial after the node. Reference
mode is weaker than the matched prims' own opinions, as described below.

- **File** is the look file to apply, such as a USDWrite of a USDBakeLook wrote.
  Unused while the Look input is connected.
- **Reload** reads the look file again, and every file it brings in.
- **Mode** says how the look joins the scene.
  - Layer (the default) copies the look into the node's own layer once for
    every prim the Prim Pattern matches, every path under the Source Root moved
    to that prim, so a look baked at `/chair` binds a chair at
    `/set/chairs/chair_01`. Prims of the look outside the Source Root, such as
    materials a Keep Paths bake left at their own paths, are copied once. The
    properties of the Source Root's ancestors are not copied, so the node warns
    about a binding naming a collection on one of them. Time samples are scaled
    to the scene's time codes per second, as a sublayer's would be.
  - Sublayer stacks the look unchanged, so it binds only where the scene has
    the look's own paths. A look file is sublayered as a file, which a USDWrite
    refers to rather than copies; a Look input's look is copied into the
    node's layer as it is.
  - Reference adds a reference to the look's Source Root on every prim the
    Prim Pattern matches, at the front of the prim's references. A look file is
    referenced as a file, which a USDWrite refers to rather than copies; a Look
    input's look is referenced through a layer holding its stack, which a
    USDWrite writes beside its output. A reference is weaker than every
    opinion the prim has itself, so a binding the scene already has there beats
    the look and the node warns about it. It works on instanceable prims: the
    reference sits on the instance root, so the bindings resolve inside the
    instance. The look's materials, and the collections its bindings name, must
    all sit under the Source Root, since USD drops what a reference points at
    outside it; a look with any outside it, such as one baked with Keep Paths,
    is a node error naming them, and Layer mode applies it instead.
- **Source Root** is the prim of the look that is applied. Empty takes the
  look's default prim, which a USDBakeLook of a root prim sets; a look with no
  default prim then needs one set here. Unused by Sublayer mode.
- **Prim Pattern** picks the prims the look is applied to, each getting its own
  copy or reference. Empty applies it at the Source Root's own path. A pattern
  matching nothing passes the scene through with a warning. Unused by Sublayer
  mode.
- **Match By** says how, in Layer mode, the look's prims under the Source Root
  find the prims they bind under each match. Unused by Sublayer and Reference
  modes, which keep the look's own paths.
  - Path (the default) binds the prim at the same path under the match as under
    the Source Root: the look's `/chair/seat` binds
    `/set/chairs/chair_01/seat`.
  - Name binds every prim under the match with the same name, wherever it sits:
    the look's `/chair/seat` binds `/set/stool/legs/seat`. A GeomSubset binds
    the subset of the same name only under a prim its look parent matched. A
    binding on the Source Root binds the match itself. A look prim matching
    several prims binds all of them and the node warns, naming them; a look
    prim matching none warns too. When several look prims match one prim, only
    the first of them in path order binds it, and the node warns, naming the
    prim, that look prim and the others. Prims below a payload the viewer has not loaded are not searched:
    the node says how many payloads were skipped, and names the look prims that
    matched nothing as ones that may match inside them rather than as missing.
    A collection binding that selects its members by expression keeps its
    expression with only the Source Root swapped for the match, so its members
    are found by path, not by name. The materials under the Source Root, and any
    node graphs and shaders outside a material, still land at the same path
    under each match as in Path mode; the prims between the match and them
    carry no type unless the look makes them Scopes.

The Look input is read in full below any USDLayerBreak upstream of it: its
layers under the break are flattened into one, so only the look, not the stage
it was baked from, is applied. A look file is flattened the same way, which
keeps its relative asset paths, such as textures, pointing beside the file.

After applying, the node checks the result and warns, naming up to three prims
of each kind, about prims the look binds that the scene does not have, prims
bound to another material by a stronger opinion, and prims inside instances,
where USD ignores the look's bindings. The warning about missing prims says
how the look landed: by path or by name, under the prims the Prim Pattern
matched or at the Source Root's own path. A collection binding's members are
checked like direct bindings; a collection that selects its members by
expression is named instead. Prims below a payload the viewer has not loaded
are not checked and not reported missing. In Layer mode it also warns about
matched prims that are instanceable and about materials outside the Source Root
that the scene already defines, which the look's opinions compose over. In
Reference mode the bindings below an instanceable match are checked through the
instance, only a match that itself sits inside an instance is reported, and a
binding the scene's own opinions override is named. The warning clears once the
result is clean.

Tolerance: none recorded.
