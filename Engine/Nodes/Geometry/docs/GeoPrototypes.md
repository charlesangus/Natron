# GeoPrototypes

Tolerance: none recorded.

GeoPrototypes gives each point of its **Points** input one prototype: one primitive of its **Prototypes** input, such as a packed tree or rock. It writes which one to a point attribute for GeoCopyToPoints, which then copies that prototype onto the point. See [Scattering](Scattering.md) for a whole scattering setup.

Prototypes are numbered from 0 across every primitive of the Prototypes input, whatever group a row picks from, so the numbers work directly as GeoCopyToPoints' **Piece Attribute** when the Prototypes input has no primitive attribute of that name.

## Groups

**Groups** sets how many rows there are. Rows apply in order, so a later row overrides an earlier one on the points both select. Each row has:

- **Points Group**: the points it assigns. Blank selects every point.
- **Point Index**: what each point receives. Index Attribute writes the prototype's number, Name Attribute its `name` primitive attribute and Path Attribute its `path` primitive attribute.
- **Point Attribute**: the point attribute written, `index` by default. Choosing a Point Index sets it to `index`, `name` or `path` while it holds one of those.
- **Prototypes Group**: the prototypes it may pick. Blank selects every one.
- **Prototype Index**: how each point's prototype is picked.
  - Random: a random prototype from the group, keyed on the point's `id` attribute when it has one, else its point number, so removing other points upstream does not change the pick. **Seed** picks a different random set.
  - Index Attribute: the point's integer attribute holds the prototype's number.
  - Name Attribute and Path Attribute: the point's string attribute is matched against the prototype primitive attribute of the same name.
- **Prototype Attribute**: the point attribute Index, Name and Path read, `index` by default. Choosing a Prototype Index sets it like Point Attribute.

## Unmatched points

A point whose number, name or path matches no prototype in the row's Prototypes Group keeps its attribute as it was, and so does every point of a row whose Prototypes Group selects nothing. The node shows one warning per row with such points, giving their count.

## Errors

A missing point attribute to read, a Prototypes input without the `name`, `path` or matched primitive attribute a row needs, or an existing Point Attribute of the wrong kind, is an error that names it. GeoPrototypes needs geometry on both inputs.
