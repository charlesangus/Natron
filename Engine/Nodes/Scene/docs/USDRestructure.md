# USDRestructure

Restructures the namespace of the input scene. Prim Pattern (`primPattern`, a USD path
expression, such as `/World/chars/*`) selects prims, and Operation (`operation`) says what is done
to them:

- **Reparent** moves each match, with everything beneath it, under New Parent.
- **Rename** gives each match a new name in the same parent.
- **Duplicate** makes copies of each match, each composing its match through a
  composition arc.
- **Remove Arcs** removes references, payloads, inherits and specializes from each
  match.

Everything is authored over the composed input in a layer of the node's own, so the
node works across layers and nodes, and upstream layers are never edited. Creating
the node from a scene selection fills Prim Pattern. A blank Prim Pattern passes the
scene through silently. A pattern that matches nothing passes it through with a
node warning. A Prim Pattern that is not a valid pattern is a node error, and the
scene action fails.

Only knobs the chosen Operation uses are shown. Knobs that need another knob to be
on (Destination, Custom Data Name and so on) are greyed out until it is.

## Reparent and Rename: Method

A move (Reparent or Rename) is authored one of two ways, chosen by Method (`method`, default Auto).

**Relocate** authors a USD relocate: the prim itself moves, nothing is left at the
old path, and nothing is copied. USD can relocate a prim only when the prim comes
solely through a reference or payload arc, such as a USDReference'd asset. A
relocate cannot move a prim that the scene's own layers have an opinion about,
because USD drops local opinions at a relocate's source. So a move is valid as a
relocate only when all of these hold:

- the source is not `/` and not a root prim,
- no layer of the input scene holds a spec at or below the source (this includes
  sublayers and variant opinions), and
- the source is not an instance proxy and not a prototype.

**Reference** works on any prim. It defines the prim at its new path with an
internal reference to the old path, authors `active = false` on the old prim and
`active = true` on the new one, and keeps links working (see below).

**Auto** (the default) relocates a move where it is valid and otherwise falls back
to Reference, without saying anything.

Content read by USDRead is sublayered into the scene, so its prims are always in the
scene's own layers. A move of such a prim is therefore never a valid relocate: it
always uses Reference, whatever Method says. Only prims that arrive through a
reference or payload (an asset brought in by USDReference, for example) can be
relocated.

With Method Relocate, a move that is not valid is not authored (the prim stays
where it is) and the other matches still move. Invalid Relocate (`invalidRelocate`) says what is
reported: Do Nothing, Message (a node message naming the prims), Warning (the
default) or Error (fails the node). Invalid Relocate is enabled only when Method is
Relocate. The report reads "These prims cannot be relocated, so they are not
moved:" followed by each prim and the reason.

### Nested matches

A match under another match is not moved by itself. Moves apply outermost first.
For Reparent, a nested match goes with the outer match and is not moved again. For
Rename, a nested match is renamed too, and its source and target are its path after
the outer rename (renaming `/a` to `/b` and its child `/a/x` to `/a/y` gives
`/b/y`). A prim below one that was moved by Reference lives in that reference, so it
is moved by Reference too.

### Links

Relationships and attribute connections that point into or out of a moved prim,
from inside or outside it, follow the move: the node authors explicit target lists
for them. A relocate also lets USD remap targets authored across the arc.

### Reparent knobs

- **New Parent** (`newParent`): the prim the matches move under, keeping their
  names. `/` makes them root prims. Blank passes the scene through. It cannot be at
  or under a match, which would move a prim into itself.
- **Create Parents** (`createParents`, default on): defines New Parent and its
  missing ancestors as Parent Type prims with Parent Specifier. Off, a missing New
  Parent is an error.
- **Parent Type** (`parentType`, default Xform): Xform, Scope or None (typeless).
- **Parent Specifier** (`parentSpecifier`, default Define): Define, or Over. An Over
  parent is not drawn or rendered, nor are the prims moved under it, unless a
  stronger or later layer defines it.
- **Only Define Missing** (`onlyDefineMissing`, default on): where New Parent or an
  ancestor exists already, author only an override on it, keeping its type and
  specifier. Off, Parent Type and Parent Specifier are authored on existing
  parents too.

Parent Type, Parent Specifier and Only Define Missing are enabled only while Create
Parents is on.

### Rename knobs

- **Old Name** (`oldName`, default `*`): the names to rename. Each `*` stands for any
  run of characters, possibly none. A match whose name does not fit is left alone.
- **New Name** (`newName`, default `@name`): the new name. The defaults leave names
  unchanged.

In New Name, `@name` is the prim's current name and `@index` is its position among
all the Prim Pattern matches in stage (traversal) order, counting from 0. The k-th
`*` in New Name is replaced by the text the k-th `*` of Old Name matched; each `*`
of Old Name takes the shortest run that lets the rest of the name fit, leftmost
first. A `*` in New Name with no counterpart in Old Name is kept as it is.

Examples:

- Old Name `char_*_left`, New Name `char_*_right`: `char_bob_left` becomes
  `char_bob_right`; `char_bob_right` does not fit Old Name and is left alone.
- Old Name `*`, New Name `shot_@name`: every match gets a `shot_` prefix.
- Old Name `*`, New Name `item_@index`: the matches become `item_0`, `item_1`, ...
- Old Name `*_*`, New Name `*-*` renames `a_b_c` to `a-b_c`, because the first `*`
  takes the shortest run.

A name that is not a valid prim name is a node error naming it. An empty New Name is
a node error (with a non-blank Prim Pattern). When no match both fits Old Name and
changes under New Name, a node warning says so.

## Duplicate

Makes copies of each match (outermost matches only), beside it or under Destination.
Each copy has an arc of Reference Type to its match, so edits to the match show in
every copy (with Specializes, the copy's own opinions win) and a copy can carry its
own overrides. Links inside a match follow each copy through the arc. Links from
inside a match to outside it keep their targets, and the node does not retarget
links for Duplicate.

- **Source Mode** (`sourceMode`, default Deactivate): what happens to the matches
  and whether they count as copies.
  - Deactivate: the matches are deactivated and the copies are authored active.
  - Hide: the matches are made invisible and the copies visible. A match stays
    editable and its edits show in every copy.
  - First Duplicate: each match is left as it is and counts as copy 0, so Total
    Number less one copies are made, numbered from 1.
  - Classes: the matches become classes, which are abstract and not drawn or
    rendered, so the copies derive from them. Works best with Reference Type
    Inherits. The pattern also matches class prims in this mode.
  - Deactivated: for matches that are inactive already. They are left as they are
    and the copies are made active. The pattern also matches inactive prims.
  - Hidden: for matches that are invisible already. They are left as they are and
    the copies are made visible.
- **Total Number** (`totalNumber`, default 1): how many copies of each match there
  are afterwards. With First Duplicate the match is one of them.
- **Duplicate Name** (`duplicateName`, default `@srcname_@copy`): the name of each
  copy, which must be unique among its siblings. Tokens:
  - `@copy`: the copy's number, counting from 0 (from 1 under First Duplicate).
  - `@numcopy`: Total Number.
  - `@src`: the match's position among the matches in stage order, from 0.
  - `@numsrc`: the number of matches.
  - `@srcname`: the match's name.
  - `@srcpath`: the match's path.

  Where several tokens fit, the longest is taken (`@numcopy` is not `@copy` followed
  by `num`). Text that is not a token is kept as it is.
- **Separate Destination** (`separateDestination`, default off) and **Destination**
  (`destination`): with it on, the copies are made under Destination instead of
  beside their match. `/` makes them root prims. Blank passes the scene through.
  Destination cannot be at or under a match. Create Parents creates it when it is
  missing.
- **Parent Kind** (`parentKind`, default Automatic): the model kind authored on the
  prim the copies are made under (Destination, or the match's parent). Automatic
  authors assembly when every match is a model (kind component, group or assembly),
  else group, and keeps a kind the parent has already. None authors no kind, and the
  other choices are assembly, group, component and subcomponent. Nothing is authored
  on the pseudo-root.
- **Reference Type** (`referenceType`, default Reference): Reference, Inherits (the
  match's opinions, even ones authored after this node, apply to every copy) or
  Specializes (the match's opinions are the weakest, so anything else authored on a
  copy wins).
- **Instanceable** (`instanceable`, default off): makes each copy instanceable, so
  copies of a match share one prototype. A copy's own properties can still change,
  but not the prims under it.
- **Translate, Rotate, Scale, Uniform Scale, Rotate Order** (`translate`, `rotate`,
  `scale`, `uniformScale`, `rotateOrder`) and **Pivot Translate** (`pivot`): a
  transform given to each copy as an `xformOp:transform:duplicate` op, first in its
  op order, so it applies after the match's own ops, which follow it. The pivot is the
  point the rotation and scale are about, in the parent's space. An animated knob
  is authored as time samples. A match that cannot hold a transform is copied
  untransformed, with a warning unless the transform is the identity.
- **Cumulative** (`cumulative`, default on): the n-th copy made is transformed n
  times over, so the copies step along; counting is from 1, so under First Duplicate
  the match itself is not transformed and the first copy made gets it once. Off,
  every copy gets the transform once.
- **Create Parents**, **Parent Type**, **Parent Specifier** and **Only Define
  Missing** apply to Destination and Collection Prim as they do to New Parent. They
  are enabled when Separate Destination is on or Collection Prim is set.

### Recording copies

- **Record Custom Data** (`recordCustomData`, default off): gives each match that has
  copies a string array of its copies' paths in its customData, under **Custom Data
  Name** (`customDataName`, default `duplicates`; a name with colons nests). Custom
  Data Name is enabled when Record Custom Data is on, and must not be empty.
- **Collection Prim** (`collectionPrim`): when set, that prim holds a collection that
  includes every copy. Blank authors no collection. It must be a prim, not `/`.
- **Collection Name** (`collectionName`, default `duplicates`): the name of that
  collection. It must not be empty.
- **Promote Collections** (`promoteCollections`): space separated name patterns (`*`
  stands for any run of characters). Each collection whose name fits, on a match or
  on a prim under one, is copied onto Collection Prim. What it includes and excludes
  under the match is rewritten to each copy, and the targets outside the match are
  kept. Collections of one name are merged, and a promoted collection named
  Collection Name merges into the copies collection. Blank promotes none.
- **Promote Source Collections** (`promoteSourceCollections`, default off): keeps the
  original paths in the promoted collections, besides the copies' paths.

Collection Name, Promote Collections and Promote Source Collections are enabled only
when Collection Prim is set. A promoted collection that uses a membership expression
cannot be rewritten for the copies and is skipped, with a warning naming it.

## Remove Arcs

Clears arcs on each match with an explicit empty list in the node's layer. That
clears arcs authored anywhere in the scene's own layers.

- **Remove References** (`removeReferences`, default on)
- **Remove Payloads** (`removePayloads`, default off): loaded or not. A payload that
  is not loaded stays unloaded.
- **Remove Inherits** (`removeInherits`, default off)
- **Remove Specializes** (`removeSpecializes`, default off)

Limits. An arc that comes from across another reference or payload (an asset that
itself references another) is authored in a layer the node cannot clear, so it
stays, and a node warning names the prim, the arc, its target and its layer: "%1
keeps its reference to %2 (%3), which a layer outside this scene's own layers
introduces." An arc that belongs to an ancestor is removed by matching the
ancestor. A match inside an instance has arcs that cannot be edited, so it is
skipped with a warning.

## Unloaded payloads

Matches inside unloaded payloads are not seen. The node never loads a payload for
this. The paths such a pattern could reach are reported upstream, so loading the
payload later re-evaluates the node, and the match is then restructured. When a
pattern finds nothing and part of the scene was not searched, the warning says how
many unloaded branches were not searched.

A Prim Pattern that is not a plain list of paths learns which prims it moves only
after its first evaluation. Until then load sets and reach pass through.

## Errors and warnings

Errors fail the node, and the scene action with it.

- `<knob> "<value>" is not / or an absolute prim path such as /World/Group.`: New
  Parent, Destination or Collection Prim is not a path.
- `<knob> <path> does not exist; turn on Create Parents to create it.`: New Parent,
  Destination or Collection Prim is missing with Create Parents off.
- `New Parent <path> is at or under <match>, which cannot move into itself.`
- `Destination <path> is at or under <match>, which cannot be copied into itself.`
- `<match> cannot move to <path>, which already holds a prim.`: a Reparent or Rename
  target is taken.
- `<path> and <path> would both move to <path>.`: two matches have one target.
- `Renaming <path> gives "<name>", which is not a valid prim name.`
- `New Name is empty.`
- `Duplicating <path> gives "<name>", which is not a valid prim name.`
- `A copy of <path> cannot be named <path>, which already holds a prim.`
- `Copies of <path> and <path> would both be named <path>.`
- `Custom Data Name is empty.`, `Collection Name is empty.`, `Collection Prim must be a
  prim, not /.`
- `These prims cannot be relocated, so they are not moved:`: Method Relocate with
  Invalid Relocate Error.
- `USD could not compose the input scene.`, and `USD could not author ...` for a
  parent, source, copy, override or the node's layer: USD refused an edit.
- A Prim Pattern that is not valid.

Warnings (a node warning, cleared when the cause is gone):

- `The prim pattern "<pattern>" matches no prim; the scene is passed through
  unchanged.` (with the number of unloaded branches not searched, when there are
  some)
- `No matched prim has a name that fits Old Name and changes under New Name.`
- `These prims cannot be relocated, so they are not moved:` (Method Relocate with
  Invalid Relocate Warning; with Message it is a node message instead)
- `These matches cannot hold a transform, so their copies are not transformed:`
- `These collections use a membership expression, which cannot be rewritten for the
  copies, so they are not promoted:`
- `Promote Collections needs a Collection Prim, so no collection is promoted.`
- `No arc type is chosen, so the scene is passed through unchanged.`
- `<path> is inside an instance, whose arcs cannot be edited, so it is skipped.`
- `<path> keeps its <arc> to <target> (<layer>), which a layer outside this scene's
  own layers introduces.`

Tolerance: none recorded.
