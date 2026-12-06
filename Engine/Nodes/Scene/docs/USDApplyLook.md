# USDApplyLook

Applies a look, a layer of materials and bindings such as a USDBakeLook makes,
to its Scene input. The look comes from the Look input when it is connected,
else from the File. The look's opinions sit in the node's layer, at the node's
place in the stack: stronger than the bindings the scene arrived with, weaker
than a USDAssignMaterial after the node.

- **File** is the look file to apply, such as a USDWrite of a USDBakeLook wrote.
  Unused while the Look input is connected.
- **Reload** reads the look file again, and every file it brings in.
- **Mode** says how the look joins the scene.
  - Layer (the default) copies the look into the node's own layer once for
    every prim the Prim Pattern matches, every path under the Source Root moved
    to that prim, so a look baked at `/chair` binds a chair at
    `/set/chairs/chair_01`. Prims of the look outside the Source Root, such as
    materials a Keep Paths bake left at their own paths, are copied once.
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
    instance. The look's materials must all sit under the Source Root, since USD
    drops what a reference points at outside it; a look with materials outside
    it, such as one baked with Keep Paths, is a node error naming them, and
    Layer mode applies it instead.
- **Source Root** is the prim of the look that is applied. Empty takes the
  look's default prim, which a USDBakeLook of a root prim sets; a look with no
  default prim then needs one set here. Unused by Sublayer mode.
- **Prim Pattern** picks the prims the look is applied to, each getting its own
  copy or reference. Empty applies it at the Source Root's own path. A pattern
  matching nothing passes the scene through with a warning. Unused by Sublayer
  mode.

The Look input is read in full below any USDLayerBreak upstream of it: its
layers under the break are flattened into one, so only the look, not the stage
it was baked from, is applied.

After applying, the node checks the result and warns, naming up to three prims
of each kind, about prims the look binds that the scene does not have, prims
bound to another material by a stronger opinion, and prims inside instances,
where USD ignores the look's bindings. In Layer mode it also warns about
matched prims that are instanceable and about materials outside the Source Root
that the scene already defines, which the look's opinions compose over. In
Reference mode instanceable matches are not warned about, and a binding the
scene's own opinions override is named. The warning clears once the result is clean.

Tolerance: none recorded.
