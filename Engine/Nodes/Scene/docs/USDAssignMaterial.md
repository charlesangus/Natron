# USDAssignMaterial

Binds one material to the prims of its Scene input that Prim Pattern names, in a
layer of its own. The pattern is a list of absolute prim paths separated by
spaces, whose names may use `*` (any run of characters) and `?` (any one
character): `/Asset/geo/*` names every child of `/Asset/geo`. A match's
descendants take the material too. The node does not touch colour.

The material comes from one of two places:

- Material input: connect a USDPreviewSurface (or any scene holding a material). Its
  root prims are grafted under the project's Materials Scope (Project Settings,
  default `/materials`), so a USDPreviewSurface at `/Material1` lands at
  `/materials/Material1`, and the first material in them, depth first, is bound.
  A root already named like the scope, such as a USDScopePrim at `/materials`,
  is passed through rather than nested. Several assigns sharing one material
  node compose into a single material. Material Path is greyed out while the
  input is connected. With the Materials Scope off (empty) the input has nowhere
  to go: a node error, and the scene action fails.
- Material Path: with the input unconnected, the path of a material already in
  the scene, such as `/materials/Metal`. A path that names no material in the
  input scene still authors the binding, with a node warning, so a material
  added further down the graph can satisfy it. With no material from either,
  the scene passes through with a warning.

Matches are grouped by their root prim. Each root gets one collection naming its
matches (`collection:<node>`, expanding to their descendants) and one
collection-based binding to the material
(`material:binding:collection[:<purpose>]:<node>`), both named after the node's
fully qualified name. The prims keep their binding when a later USDXformPrim,
USDScopePrim or other re-parenting node moves them, as the graft re-points one
relationship per root. Each binding is written as the strongest on its root, so
where two assigns name the same prims the later node in the graph wins.

A USDProject3D in Geometry space, from the Material input or at Material Path, takes
each matched gprim's placement at this node, so matches at different places and
several assigns sharing one projection node each show it from where they are. This
binding does not carry from an ancestor onto the prims of a native instance in Storm,
so matches inside native instances, and ancestors of them, are bound directly on their
instance roots, and the instances are never de-instanced. Each instance projects from
its own placement, written as a frame primvar on its root. An instance root that already
has a direct binding from upstream keeps it, with a warning: an ancestor match leaves it
out of the node's collection. A match below the instance root makes the whole instance
take the material, with a warning when the matches leave some of its gprims out. A gprim offset from its
instance root projects shifted by that offset, with a warning. A sticky or held
projection on a deforming instanced mesh stays rigid, with a warning. The instances of a
point instancer are not supported: they share their prototype's placement, so each shows
the image as it falls on the prototype, with a warning. USDWrite cannot bake an
instanced projection, as overs cannot reach below an instance and instances share the
prototype's UVs: the export keeps the Storm shader and warns.

A match that is a GeomSubset, such as a primitive group GeoToUSD writes under its
mesh, is bound like every other match, so only its faces take the material. Renderers read face
materials only from the subsets in the `materialBind` family, so the subset joins
that family, and a mesh that has no `materialBind` family type yet gets
`nonOverlapping`, unless its `materialBind` subsets share faces, when the node
leaves the family type unset. Shared faces get a node warning naming the subsets:
the family requires non-overlapping subsets, so USD chooses one material for them. A subset that was in another family leaves it, with a node
warning naming the family. Only face subsets take a material: a point or edge
subset stays in its family, with a node warning. A pattern that names a mesh and its subsets binds
the mesh's faces and the subsets' to the one material.

Knobs:

- Mode: Assign (the default) binds the material to Prim Pattern's prims. Replace
  points everything bound to the materials Replace Material names at the material
  instead (see Replace mode below).
- Prim Pattern: the prims to bind. A blank pattern binds nothing, and the node warns
  when there is a material it would have bound. Hidden in Replace mode.
- Replace Material: in Replace mode, the materials to replace, as a prim pattern
  with the prim picker. Hidden in Assign mode.
- Material Path: the material to bind when the Material input is unconnected.
- Purpose: which renders the binding is for. All (the default) is the binding
  every purpose falls back to; Full is for final-quality renders only; Preview is
  for interactive previews only, such as the Viewer.
- Strength: Stronger Than Descendants (the default) replaces every binding below
  the matched prims, including a material an asset or a USDCard binds itself to;
  Weaker Than Descendants leaves the prims below that have a binding of their
  own and only fills in where there is none.

Matches inside the Materials Scope are skipped and named in a node warning. A
pattern that matches nothing passes the input scene through unchanged and sets a
warning on the node. An empty pattern binds nothing and passes the scene through unchanged. The
node warns that the material is bound to nothing when a material is set, from
the Material input or Material Path, and stays silent when there is none. A pattern entry that is not an absolute path, or a Material Path that
is not an absolute prim path, sets a node error and the scene action fails.
Relationship targets or connections of the material that lie under no root of
the Material input are dropped and named in a node warning, as in USDXformPrim.
A USDVolumeMaterial bound to Volume prims sets a node warning naming each volume
that does not bind, as a `field:` relationship, a grid the material reads: its
Density Grid, and its Emission Grid unless Emission Strength is 0 and not animated.
Volumes inside native instances are not checked.

## Replace mode

Replace mode swaps one material for another wherever it is used, without
naming the geometry. Replace Material names the old materials, a pattern as in
Prim Pattern where only Material prims count (`/materials/Old`,
`/materials/Wood*`, or several separated by spaces); the new material comes from the
Material input or Material Path, as in Assign mode. Prim Pattern is not used.

The node finds every material binding in the input scene that targets an old
material, direct or through a collection, of every purpose, on prims of any type,
and re-authors it in the node's layer to target the new material. Each binding keeps
its purpose, its strength and, for a collection binding, its collection, so a
binding that was weaker than its descendants stays weaker. A binding that already
targets the new material is left alone. Nothing else in the scene changes: the old
material stays in the scene, unused. A USDProject3D in Geometry space on the new
material is placed on each prim whose material changed, as in Assign mode.

Edge cases, each reported as a node warning with the scene still passed through:

- Replace Material matches nothing, or matches no material: no material is
  replaced.
- Replace Material names only the new material: nothing is replaced.
- An old material nothing is bound to: named as having nothing to replace, while
  the others are replaced.
- No new material, from neither the Material input nor Material Path: the scene
  passes through unchanged.
- A new material that is not in the scene, with Material Path: the bindings are
  pointed at it anyway, so a material added further down the graph can satisfy
  them.
- Bindings inside native instances cannot be edited from outside the instance, so
  the instances are not bound whole: they keep the old material and are named in
  the warning.

A binding inherited from an ancestor is retargeted once, on the ancestor, so every
prim below it that takes that binding follows, and the node does not write a
binding on each of them. A prim with a binding of its own, to a material not named,
keeps it. Replace nodes chain: a later Replace node sees the bindings an earlier one
wrote, so replacing A with B and then B with C leaves everything on C, and a
Replace after an Assign retargets the Assign's bindings too.

## Scene Graph panel

The Scene Graph panel's row menu has Replace Material for one selected prim: a
Material, or a prim with a bound material such as a mesh or a face subset, where the
material is the one the prim resolves to, inherited bindings included. The entry
names the material (Replace Material /Looks/Steel...). Choosing it creates a
USDAssignMaterial in Replace mode after the viewed node, with Replace Material set
to that material, and opens its panel; connect the new material to its Material
input, or set Material Path. Creating the node is one undo step. The entry is greyed
out, with the reason in its tooltip, when no material is bound to the prim, when
more than one prim is selected, or when the viewer shows no scene.

Tolerance: none recorded.
