# PyroSource

Tolerance: none recorded.

PyroSource makes the points that feed a pyro or smoke simulation. It scatters points over the surface of the input, through the inside of a closed input, or keeps the input's own points, and gives each point a `pscale` and the attributes of the **Attributes** list: density, temperature, flame, burn, fuel, colour and so on. VolumeRasterizeAttributes turns those points into volumes.

The output holds only points. The input's polygons are not passed on.

## Inputs

- **Source** is the geometry to source from.
- **Rest** is optional. It must have the layout of the source, and the points are spread over the rest geometry, then carried to the deformed source:
  - With **Surface Scatter**, points are spread by the area of the rest polygons and keep their place on each polygon of the source.
  - With **Volume Scatter**, points fill the inside of the rest geometry and move with the rest points around them. Its **Deform Radius**, **Minimum Points** and **Maximum Points** controls then show.
  Keep Input does not use it.

## Parameters

- **Group** chooses the part of the input to source from: element numbers and ranges, group names or globs, `*` for everything, `@attribute` comparisons, and the prefixes `!` and `^`. Blank means all of it.
- **Group Type** chooses what the group pattern selects:
  - **Guess from Group** takes the class the pattern names: a group name means the class that has it, and plain numbers mean primitives (points when keeping the input's points).
  - **Points** selects points.
  - **Primitives** selects primitives.
  Guess from Group by default.
- **Initialize** fills the Attributes list for a common kind of source. Choosing a preset replaces the list; Custom leaves it as it is.
  - **Custom** leaves the Attributes list as it is.
  - **Source Smoke** adds density, for smoke simulations.
  - **Source Fire** adds flame and temperature, for fire.
  - **Source Burn** adds burn and temperature, for burning that consumes fuel by the burn rate.
  - **Source Fuel** adds fuel and temperature, for sparse fire simulations.
  - **Source Color** adds colour (`Cd`) and colour density (`Alpha`), to be blended into a colour field.
  Source Smoke by default.
- **Mode** chooses which points the node exports:
  - **Surface Scatter** scatters points over the polygons of the input.
  - **Keep Input** uses the input's points as they are.
  - **Volume Scatter** scatters points through the inside of the input, which must be a closed surface.
  Surface Scatter by default.
- **Particle Separation** is how far apart the scattered points are: about one point per separation squared of surface, or per separation cubed of volume. When keeping the input's points it only sets `pscale`. 0.1 by default.
- **Particle Scale** scales the exported points: `pscale` is Particle Separation times this. Points that already have a `pscale` keep it. 1 by default.
- **Use Density Attribute** scatters more points where the density attribute is larger and none where it is zero or less. Only with Surface Scatter. Off by default.
- **Density Attribute** is the vertex, point or primitive attribute that weights the scattering. Only its first component is used. `density` by default.
- **Point Attributes** are the point attributes interpolated from the input onto the scattered points: names or globs separated by spaces, with `^` in front of one to leave out what it matches. `*` by default.
- **Vertex Attributes** are the vertex attributes interpolated onto the scattered points, in the same form. Empty by default.
- **Primitive Attributes** are the primitive attributes copied from the polygon each point landed on, in the same form. Empty by default.
- **Detail Attributes** are the detail attributes copied from the input onto the output, in the same form. `*` by default.
  The four attribute patterns show only with Surface Scatter.
- **Deform Radius** is, with a rest geometry, the size of the neighbourhood of rest points that carries each scattered point to the deformed geometry. The neighbourhood's stretch scales the point's `pscale`. 0.2 by default.
- **Minimum Points** is, with a rest geometry, how many rest points the neighbourhood must hold: if fewer lie within Deform Radius, the search grows to reach this many. 5 by default.
- **Maximum Points** is, with a rest geometry, the most rest points used to deform each scattered point: when more lie within Deform Radius, the nearest this many are used. 50 by default.
- **Seed** changes the random placement. The same seed always places the same points. 0 by default. It does not show with Keep Input.

## Attributes

**Attributes** is the number of attributes the exported points get, each with its own group of controls, **Attribute 1**, **Attribute 2** and so on. Choosing an Initialize preset sets the count and the entries.

- **Attribute** chooses the attribute: Custom, Density, Temperature, Flame, Burn, Fuel, Color (Cd), Color Density (Alpha) or Velocity (v). An attribute the points already have keeps its values and is scaled by Scale.
- **Vector Attribute** makes a custom attribute a vector of three values; off makes it a single value. It shows only for Custom.
- **Name** is the name of the custom attribute. It shows only for Custom.
- **Default Value** is the value new points start with, for a single-value attribute. Not used for an attribute the points already have. 1 by default.
- **Default Vector** is the same for a vector attribute. 1, 1, 1 by default.
- **Scale** multiplies the exported values of the attribute. 1 by default.

## Warnings

An entry with no name, a name listed twice and a name that is already a non-numeric attribute are skipped, and the node warns about each.
