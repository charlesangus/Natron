# USDEditPrim

Sets the attributes and relationships of any USD schema on prims. Schema lists
every typed schema (Camera, Mesh, SphereLight) and applied API schema
(CollectionAPI, LightAPI, ShapingAPI) USD's schema registry knows, grouped by the
module that provides it. Picking one builds a knob for each of its attributes and
relationships on the Attributes page; picking another replaces them, and their
values are dropped.

## Mode

- Edit overrides the prims Prim Pattern selects in the input scene. Prim Pattern
  is a USD path expression: absolute prim paths separated by spaces, whose names
  may use `*` and `?`, with `//` for any depth and `{isa:Mesh}`-style predicates.
  It can name a collection's members as `/World.collection:name` or `%name`
  (see USDCollection).
  A pattern that matches nothing passes the input through unchanged and sets a
  warning on the node.
- Define defines the prim at Prim Path, typed by the schema when it is a concrete
  typed schema and typeless for None or an API schema, and defines its missing
  ancestors as Xforms. An abstract schema (Imageable) cannot be a prim's type and
  makes the node fail in Define.

An API schema is applied to every prim the node authors. A schema applied several
times to a prim (CollectionAPI) is applied by Instance Name, which must be an
identifier: with Instance Name `lightLink`, the knob `collection_includeRoot`
authors `collection:lightLink:includeRoot`.

## Attribute knobs

Each attribute a knob can hold gets one, named after the attribute with colons as
underscores (`inputs:intensity` is `inputs_intensity`, label "Inputs Intensity"),
defaulting to the schema's fallback. In front of each knob is an unlabelled
toggle (`<name>Authored`): the node writes only the knobs whose toggle is on and
leaves every other attribute as the input scene has it. Editing a knob turns its
toggle on; restoring it to its default turns it off. An animated knob authors a
time sample per frame; a uniform attribute's knob cannot be animated.

## Relationship knobs

Each relationship of the schema (`proxyPrim`, `light:filters`, CollectionAPI's
`includes` and `excludes`) gets a pair of knobs:

- a prim pattern knob, named like an attribute knob (`collection_includes`,
  label "Collection Includes"), with the same syntax and picker as Prim Pattern.
  It selects the prims the relationship targets, in the input scene.
- a mode knob, the same name followed by `Mode` (`collection_includesMode`,
  label "Collection Includes Mode"):
  - Set: the selected prims become the targets, replacing the input's. A blank
    pattern, or one that selects nothing, sets an empty target list.
  - Append: adds the selected prims after the input's targets.
  - Prepend: adds the selected prims before the input's targets.
  - Remove: takes the selected prims out of the input's targets. Removing a
    prim the input does not target does nothing.
  - Block: the relationship targets nothing, whatever the input says. The
    pattern is not used.

The pattern knob has the same toggle as an attribute knob. Editing the pattern or
changing the mode turns it on; with the toggle off the relationship is left as
the input has it. Restore Default on the pattern or the mode turns the toggle
off once both hold their defaults (a blank pattern, Set); clearing the pattern
by hand leaves the toggle on, which is how a blank Set authors an empty list.

The relationship is authored on every prim the node edits or defines, under the
instance's name for a multiple-apply schema (`collection:lightLink:includes`).
Targets are absolute paths. A pattern that is a union of plain paths
(`/World/geoA /World/rig/key`) is authored whole: a path naming a prim the input
scene does not have as a defined, active prim is still targeted, and the node
warns about it, except under Remove. A pattern with wildcards or predicates that matches nothing
authors nothing, except under Set, which sets an empty list and warns. Prims
inside unloaded payloads are not searched. In Define, the prim being defined is
not in the input scene, so a wildcard pattern cannot select it; a plain path can.

## Collections

A collection on a prim is CollectionAPI with an Instance Name. Pick Schema
`usd/CollectionAPI` (listed under the `usd` group), type the collection's name in
Instance Name, then open the Attributes page: Collection Include Root, Collection
Expansion Rule, Collection Includes and Collection Excludes are there, the last
two with their Mode menus (Set, Append, Prepend, Remove, Block). They appear only
once the schema is picked; with Schema None the Attributes page is empty.

## Light linking

A light's light and shadow links are the `lightLink` and `shadowLink` instances
of CollectionAPI on the light. To light only `/World/geoA` with the lights under
`/World/rig`:

1. Mode Edit, Prim Pattern `/World/rig/*`, Schema `usd/CollectionAPI`, Instance
   Name `lightLink`.
2. Collection Include Root off, so the collection does not include the whole
   scene.
3. Collection Includes `/World/geoA`, Collection Includes Mode Set.

For shadows, a second USDEditPrim with Instance Name `shadowLink`, Collection
Include Root on and Collection Excludes set to the prims that should cast no
shadow from those lights.

## Unsupported Attributes

The label under Instance Name lists the selected schema's attributes no knob can
hold: arrays, matrices, quaternions and the like. Each relationship has its
pattern and mode knobs instead; an attribute or relationship is listed only when
another knob of the node already has its knob's name.
