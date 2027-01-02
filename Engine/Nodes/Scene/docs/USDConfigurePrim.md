# USDConfigurePrim

Edits the metadata of the prims a pattern matches: kind, active, instanceable,
hidden, specifier, asset info and custom data. Metadata is what USD keeps on a
prim outside its attributes. The node writes it as `over` opinions in its own
layer, on top of the scene it receives.

**Prim Pattern** chooses the prims. A pattern that matches nothing passes the
scene through with a warning; a blank pattern passes it through silently.

Only the fields whose toggle is on are written. Editing a field turns its
toggle on, and restoring the field to its default turns it off again. A field
whose toggle is off writes nothing, so the node never stamps defaults over what
the scene already says. With every toggle off and no table rows, the scene is
passed through unchanged.

## Fields

- **Kind** (None, Assembly, Group, Component or Subcomponent; default None)
  places the prim in the model hierarchy. Assembly and Group are models that
  hold other models, Component is a leaf model, and Subcomponent is an
  important part inside a component. None writes an empty kind, which blocks a
  kind a weaker layer gives the prim.
- **Fix Kind Hierarchy** (off by default) makes the hierarchy valid around the
  configured prims. A model's ancestors must be Group or Assembly, so for each
  configured prim whose kind, after this node's Kind, is Component, Group or
  Assembly, every ancestor whose kind is not already Group or Assembly is given
  the Group kind. The configured prims keep their kind. A prim with no kind, or
  of kind Subcomponent (which may sit under a component), changes nothing.
  Below an inactive ancestor the scene does not compose a prim, so its kind
  cannot be read: with Kind set, the ancestors that do compose are fixed for
  that kind; without it the prim is skipped and the node warns.
  This control has no toggle: it applies when it is on.
- **Active** (default on) is the `active` metadata. An inactive prim and
  everything below it leave the scene, so nodes after this one cannot match
  them. A plain prim path in Prim Pattern still reaches an inactive prim, so
  Active turned on with its toggle brings it back; a pattern with wildcards
  skips inactive prims and whatever is below them. A plain path below an
  inactive ancestor is configured as written, whether or not the prim exists
  there, since the scene composes nothing below an inactive prim to check it
  against; the node warns that the prim stays out of traversal until that
  ancestor is activated.
- **Instanceable** (default off) lets the prim share what its references and
  payloads bring with other prims composing the same, as one instance. On a
  prim without references or payloads it has no effect.
- **Hidden** (default off) is the `hidden` metadata, which hides the prim in
  scene graph views. The viewer and renders still draw it.
- **Specifier** (Define, Over or Class; default Over) is the specifier of the
  node's own opinion on the prim. Define does not retype a prim: it keeps the
  type it has, and the node warns when a matched prim already has one, or
  when the type of a prim below an inactive ancestor cannot be read. Class
  makes the prim a class other prims can inherit from, which leaves the scene,
  so nodes after this one cannot match it; the node warns of that.

## Asset Info

Asset info is a dictionary on the prim that describes the asset it is the root
of. Four entries have fields, each with its own toggle:

- **Asset Identifier** is the file the asset is published to (`identifier`).
- **Asset Name** (`name`) and **Asset Version** (`version`) are strings.
- **Asset Dependencies** (`payloadAssetDependencies`) lists the files the
  asset's payload reads, one path per line; blank lines are skipped.

A relative path in Asset Identifier or Asset Dependencies is made absolute
against the working directory.

**Asset Info** is a table of further entries, written beside those above. Each
row has a Name, a Type and a Value.

## Custom Data

**Custom Data** is a table of rows of Name, Type and Value, written to the
prim's custom data. The types are String, String Array, Token, Token Array,
Float, Integer and Boolean. Array items are separated by spaces; a String Array
item holding spaces is quoted. Float is written as a double.

A name containing colons nests: `a:b` is the entry `b` of the dictionary `a`.
USD dictionaries compose key by key, so the row sits beside the other entries of
`a` the scene already has. The same rules apply to the Asset Info table.

A row with an empty or invalid name, a second row with the same name, or a value
that does not parse as its type is a node error naming the row.

## Elsewhere

This node edits metadata only. Purpose, visibility and draw mode are attributes:
USDEditPrim sets them with its Imageable and GeomModelAPI schemas. Applying API
schemas, changing a prim's type and relationships (such as a proxy prim) are
USDEditPrim's too. The value of any single attribute is USDSetAttribute's. Layer
metadata, such as the default prim, up axis or units, is USDConfigureLayer's.

Tolerance: none recorded.
