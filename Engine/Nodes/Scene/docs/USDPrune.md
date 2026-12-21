# USDPrune

Removes the prims of its scene input that Prim Pattern names, by authoring an
opinion over them in its own layer; nothing the input authors is deleted. The
pattern is a list of absolute prim paths separated by spaces, whose names may use
`*` (any run of characters) and `?` (any one character): `/World/Geo/*` names
every child of `/World/Geo`. Indices in square brackets after the path of a point
instancer name single instances of it: `/World/Trees[1 3 5-7]`. The node does not
touch colour.

Mode sets how the matches are removed:

- Deactivate (the default) authors `active = false` on each match. The match and
  its descendants leave the composed stage: they are not drawn or rendered, and
  later nodes' patterns do not match them.
- Hide authors `visibility = invisible` on each match that can be drawn (an
  imageable prim). The match and its descendants stay on the stage, undrawn; a
  later node can match them and author them visible again.

Instance entries can stand in the pattern beside prim paths:
`/World/Box /World/Trees[2]` prunes the box and one instance.

- The brackets hold indices, ranges such as `5-7` and `*` for every instance,
  separated by spaces. Commas, an empty `[]` and a second `[...]` after the first
  are errors.
- Brackets name instances only directly after a literal absolute path. Anywhere
  else, such as after a name with a wildcard or holding anything but digits, `-`,
  `*` and spaces, they keep their meaning in a path expression. After a literal
  path, `/World/Box[0-3]` is an instance entry, not the prims Box0 to Box3. An
  instance entry cannot be joined to a set operator.
- The path has to be a point instancer's; the path of any other prim is an error,
  and so is a path inside a native instance. Instances that share an id are pruned
  together, with a warning.
  A path with no loaded prim, and an index the instancer does not have, select
  nothing and set a warning.
- An index is the position of the instance in the instancer's `protoIndices`,
  starting at 0, at the first frame of the project's frame range. The node turns
  it into the instance's id there, the element of `ids` at that position, or the
  index itself when the instancer has no `ids`, and prunes that id at every
  frame. An instance keeps its index when others are pruned.
- `*` also covers the instances that appear at later frames of the project's frame
  range.
- Deactivate adds the ids to the instancer's `inactiveIds`, which cannot vary over
  time: an id is off at every frame, and a later node cannot hide or show it.
- Hide adds the ids to `invisibleIds`, keeping what the input hides at each frame.
  Where the input's instances or hidden ids vary over time, Hide authors a sample
  at each frame of the project's frame range.
- Neither changes the number or the order of the instances, and the prototypes are
  left alone.

Prune Unselected (off by default) turns the node around to isolate the
selection: it keeps what Prim Pattern selects and prunes the rest of the scene,
by Deactivate or Hide as Mode says.

- The matches survive with their ancestors and descendants.
- Keep Lights, Keep Cameras, Keep Materials and Keep Render Settings (all on by
  default, and available only while Prune Unselected is on) also keep, with
  their ancestors: every light and light filter; every camera; every material
  with the shaders and node graphs inside it, so kept prims still resolve their
  bindings; and every render settings, render product, render var and render
  pass prim.
- An instance entry keeps the instances it selects, with their instancer, its
  ancestors and the instancer's prototypes, and the prototypes of every point
  instancer at or below a kept prototype, however far down, and prunes the instancer's other
  instances by Mode, those that appear at later frames included. An entry that
  selects no instance keeps nothing. When Prim Pattern also matches the instancer
  or a prim above it, every instance is kept.
- The node authors on the fewest prims it can: the highest prims that lie off
  every kept path. A kept prim's ancestors get no opinion at all, so in Hide
  mode they stay visible, unless the input already made one invisible.
- In Hide mode, a pruned prim that cannot be drawn, such as a material or a
  typeless prim, is not hidden itself; the highest prims below it that can be
  drawn are hidden instead. An instance or an unloaded payload is hidden itself
  whatever its type, since its contents cannot be hidden one by one.
- Matches and kept types are looked for inside instances too. USD cannot
  author inside an instance, so an instance holding a match or a kept prim is
  kept whole, and an instance off every kept path is pruned as one prim.

With Prune Unselected on, a pattern that matches nothing prunes everything: only
what the Keep checkboxes keep survives. That sets no warning, except for an
instance entry that selects nothing.

In a viewer that leaves payloads unloaded, the node does not look inside an
unloaded branch, so only loaded prims can match. Once the pattern matches a
loaded prim, an unloaded branch is kept when the pattern could match inside it,
judged from the pattern's text, and pruned otherwise. When nothing loaded
matches, every unloaded branch is pruned with the rest, even one the pattern
could match inside, so the viewer may show less than a render until that
branch is loaded. The Keep checkboxes only look at loaded prims, so a light
inside an unloaded branch that is pruned stays pruned in the viewer. Loading or
unloading anything re-evaluates the node. Renders load everything, so what they
prune is exact.

With Prune Unselected off, a pattern that matches nothing passes the input scene
through unchanged and sets a warning on the node. When only its prim paths match
nothing, the instances are still pruned, with a warning. An empty pattern passes
the scene through without a warning, with Prune Unselected on or off. A pattern
entry that is not an absolute path sets a node error and the scene action fails.

Tolerance: none recorded.
