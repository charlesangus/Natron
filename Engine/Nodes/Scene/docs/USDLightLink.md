# USDLightLink

Chooses which prims each light lights, and which prims cast shadows from it.
Without links, every light lights every prim and every prim casts a shadow. The
node writes the links as the `lightLink` and `shadowLink` collections of the
lights in its input scene. The node does not touch colour. With no input it
passes an empty scene.

## The two link types

- Light Link: which prims the light lights.
- Shadow Link: which prims cast shadows from the light.

Each rule row sets one of the two, chosen by its Type. A light keeps its other
link as it was.

## Rules

Rule Count (default 1) is the number of rule rows. Each row has these knobs:

- Enable (on): off, the row does nothing, as if it were not there.
- Light: the lights the row works on. It is a prim pattern, as in USDPrune. A
  mesh with a light applied to it counts as a light. Blank, the row does
  nothing; the node warns if Includes or Excludes are set.
- Includes: the prims the lights light. Blank, the lights light everything
  except Excludes.
- Excludes: the prims the lights do not light.
- Type: Light Link or Shadow Link.
- Prim-Centric (off): reads the row the other way around. See below.

Each row also has Add After and Remove buttons.

Light, Includes and Excludes are prim patterns: absolute prim paths separated by
spaces, `*` and `?` in names, `//` for any depth, and the set operators `+`, `&`,
`-` and `~`. A pattern also matches by collection, as described below. Patterns
match what the input scene has loaded. Prims inside an unloaded payload are not
matched.

### What a pattern brings

A plain path brings everything below it; a collection such as %actors brings
only its members, so what the collection excludes stays out. An exclude always
wins over a collection's members.

Wildcards and predicates work like plain paths: each match brings everything
below it. The operators then combine these sets of prims:

- `/World - /World/floor` is everything in `/World` except the floor and what is
  below it.
- `/World & //{isa:Sphere}` is the spheres in `/World`, with everything below
  them.
- `~/World/floor` is the whole scene except the floor and what is below it.

An exclude also wins over the members of a pattern that uses `-`, `&` or `~`.
What such a pattern leaves out is not excluded, so another row can still include
it. A space binds tighter than the operators, so
`/World - /World/floor /World/hero` leaves out both the floor and the hero.

This applies to Includes and Excludes, to Light in a Prim-Centric row, and to the
patterns of collection rows. Where a pattern names lights, it selects only the
lights it matches, not the lights below them.

### Empty Includes means everything except

With Includes blank and Excludes set, each light lights everything except the
excluded prims. With Includes set, each light lights only the included prims.
This replaces the includes the light had before; it does not add to them.

A prim that is both included and excluded is excluded. In a pattern without
operators or collections, a nested match is the same as its topmost match.

### Prim-Centric

A normal row says what each light lights. A Prim-Centric row says which lights
reach some prims. Light names the prims, and Includes and Excludes name lights.

A Prim-Centric row leaves every other prim's lighting alone. It only changes how
the named prims are lit:

- With Includes set, each included light reaches the prims, whatever its link
  said before. Every other light in the scene stops lighting those prims.
- With Includes blank, the lights stay as they are, apart from Excludes.
- Each light matched by Excludes stops lighting the prims. This wins over
  Includes.

Lights inside native instances cannot be changed. They keep lighting the prims
of a Prim-Centric row, and the node warns.

### How rows merge

The node reads all rows before it writes anything, so each link of each light is
written once, whole.

- A light starts from the link it has in the input scene. When a normal row
  matches the light, the light starts from an empty link instead: that
  light's earlier link is replaced, wherever the row stands. The empty link
  lights everything, unless one of those rows has Includes set.
- The rows then apply in order. Normal rows add their Includes and Excludes
  to the light, so two rows on one light add up.
- A Prim-Centric row edits what the rows above it left. It never replaces the
  light's link.
- A link that no row touches is not written.

Rows with different Types never affect each other.

## Collections

Collection Count (default 0) is the number of collection rows. A collection
names a set of prims once, so rules, and nodes after this one, can use it by
name. A collection row has:

- Collection Prim (default `/collections`): the prim the collection is written
  on. The node defines the prim when the input scene lacks it. A collection of
  the same name already on that prim is replaced.
- Collection Name: the name. A name with namespaces, such as `render:keyLights`,
  is written, but cannot be named in a pattern. Blank, nothing is written and
  the node warns. A blank Collection Prim does the same.
- Collection Includes: the prims in the collection.
- Collection Excludes: the prims left out.

Each row also has Add After and Remove buttons.

The collection holds exactly the prims these patterns bring, by the same rules
as Includes and Excludes of a rule row. The collection patterns see the input
scene. One collection row cannot name the collection of another row. When two
rows write the same collection, the later one stands. Collections are written
before the rules are read, so any rule can name them.

To name a collection in a pattern, write `%name` for the first collection of
that name in the scene, or `/Prim.collection:name` for the one on a given prim.
A collection that matches nothing, or is missing from the scene, matches nothing
and the node warns.

A collection of lights named in Light selects those lights. In Includes or
Excludes, a collection of prims selects exactly its members.

## Warnings

The node warns, and still writes the links, in these cases:

- A pattern matches nothing: "no lights matched", the includes are empty, or
  the collection is empty. The message says what the rule does as a result.
- Light matches prims that are not lights. The node skips them and names the
  first.
- Light is blank while Includes or Excludes are set.
- A collection row has a blank name or prim.
- A light is inside a native instance and cannot be linked. Link the prim the
  instance is made from.
- A renderer ignores a link type you are authoring. The warning names the
  renderers. The links are still written, for other tools.

## Renderers

| Renderer       | Light Link | Shadow Link |
| -------------- | ---------- | ----------- |
| Storm          | no         | no          |
| Cycles         | yes        | yes         |
| MoonRay        | yes        | yes         |
| Natron Utility | yes        | yes         |

A renderer that ignores links shows the scene as if there were none. No error is
raised.

Limits:

- MoonRay applies the links of the first copy of an instance to every copy.
- Cycles cannot link dome lights. A dome lights everything.
- In Cycles, emissive objects light everything.
- Cycles tells at most 63 link combinations apart. Past that, an object is
  lit by every light, and Cycles warns with the count.
- USDWrite exports the links of the first frame only. A link cannot change over
  time in USD, so animated knobs give each render frame its own links, but a
  written file holds one set.

## Examples

Keep a key light off the floor:

- Light: `/lights/key`
- Excludes: `/World/floor`
- Type: Light Link

The key light lights everything except the floor.

Light the set without its floor, and nothing outside the set:

- Light: `/lights/key`
- Includes: `/World - /World/floor`
- Type: Light Link

The key light lights `/World` and everything in it, except the floor and what is
below the floor.

Light only the hero. Add a second row for its shadows:

- Row 1: Light `/lights/rim`, Includes `/World/hero`, Type Light Link.
- Row 2: Light `/lights/rim`, Includes `/World/hero`, Type Shadow Link.

The rim light lights the hero only, and only the hero casts shadows from it.

Make a prim lit by the fill lights only, using a collection:

- Collection Count 1: Collection Name `fill`, Collection Includes
  `/lights/fillLeft /lights/fillRight`.
- Row 1: Prim-Centric on, Light `/World/hero`, Includes `%fill`.

The hero is lit by the two fill lights only. Every other light stops lighting
the hero. Every other prim is lit as before.
