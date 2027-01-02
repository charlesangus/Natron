# USDCollection

Authors one USD collection, a named set of prims, on Prim Path (default
`/collections`). The collection is written in the node's own layer: an applied
`CollectionAPI:<name>` schema with its expansion rule, includes, excludes,
include-root flag or membership expression. Light linking, material binding and
any node's prim pattern can then refer to the collection by name. The node does
not touch colour. With no input it authors the collection on a scene of its own.

Collection Name (default `collection`) names the collection. A name with
namespaces, such as `render:shadowCasters`, is allowed. A blank name authors
nothing: the scene passes through unchanged and the node sets a warning. A name
that is not a valid namespaced identifier, or that clashes with the collection
schema's own attributes (`includes`, `excludes`, `expansionRule`,
`includeRoot`, `membershipExpression`, `mode`), sets a node error and authors
nothing.

Prim Path is the prim the collection is authored on. When the input scene lacks
it, Create Prim If Missing (on by default) defines it as a typeless prim,
together with any missing ancestors; off, a missing prim sets a node error.

A collection of the same name already on the prim is replaced: its includes,
expansion rule, include-root flag and membership expression all come from this
node. Its excludes are replaced only while Add Exclusions is on. When the
collection has a `mode` that would make USD ignore what this node writes, the
node writes the mode that fits: `expression` with Pattern Is Path Expression on,
`relationship` with it off. Otherwise it leaves the mode alone.

Expansion Rule sets which prims below the included ones are members:

- No Expansion (`explicitOnly`): only the included prims themselves.
- Expand Prims (`expandPrims`, the default): the included prims and all their
  descendants.
- Expand Prims And Properties (`expandPrimsAndProperties`): the same, with the
  properties of every member prim. The node has no way to pick individual
  properties.

Include Root (off by default) includes the whole scene, so that with Excludes
the collection holds everything except the excluded prims.

Includes is a prim pattern, as in USDPrune: absolute prim paths separated by
spaces, `*` and `?` in names, `//` for any depth, predicates and set operators
(`+`, `&`, `-`, `~`), and references to other collections (below). It is matched
against the input scene at every evaluation, and the matches become the
collection's includes targets, so an edit upstream re-resolves them. A pattern
that matches nothing authors a collection with no includes, which USD allows,
and sets a node warning.

Add Exclusions (off by default) shows Excludes, a second prim pattern whose
matches become the collection's excludes targets. An excluded prim leaves the
collection with its descendants, even when Includes includes it; an excluded
prim the includes never reached is harmless. While Add Exclusions is off the
node writes no excludes, and excludes the input already has on this collection
stay.

Pattern Is Path Expression (off by default) stores the Includes text itself as
the collection's membership expression instead of the prims it matches now. USD
evaluates the expression wherever the collection is used, so it keeps up with
any later change to the scene. The text is USD's path expression syntax: there,
a collection is referenced as `%/World:name`, or `%:name` for one on the
collection's own prim. Text USD cannot parse sets a node error with USD's
message. Excludes and Include Root do not apply in this mode and are disabled;
the includes and excludes targets are cleared. USD tests each prim against the
expression, so in this mode Expand Prims adds no descendants of a matched prim:
`/World/Geo//` names `/World/Geo` and everything below it. No Expansion behaves
as Expand Prims, and Expand Prims And Properties tests properties too.

Include Instance Proxies (off by default) lets Includes and Excludes match the
prims inside native instances, so their instance proxy paths can be members.
Off, matching stops at an instance.

Patterns match only what the input scene has loaded: in a viewer that leaves
payloads unloaded, prims inside an unloaded payload are not matched and no
payload is loaded to match them. Renders load everything.

## Naming a collection in a prim pattern

Every node's prim pattern can name the members of a collection:

- `/World.collection:name` names the members of the collection `name` on
  `/World`.
- `%name` names the members of the first collection called `name` in the scene,
  in stage order.

Either form mixes with paths and other references through the set operators:
`/World/Geo//* - %hidden`. A reference names a collection by a single name, so a
collection whose name has namespaces cannot be referenced; the pattern sets an
error saying so. A reference needs the scene to resolve: a pattern holding one
matches nothing where there is no scene. A reference to a collection the scene
lacks, or to one inside an unloaded payload, matches nothing and the node sets
a warning naming it. A collection that refers to itself, directly or through
others, matches nothing and the warning names the collections in the cycle.
A collection in expression mode is resolved through its expression, so
references nest.

Tolerance: none recorded.
