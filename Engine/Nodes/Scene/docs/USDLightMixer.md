# USDLightMixer

Adjusts the lights of the input scene from one table. The Controls page holds a
table with a row for every light the input scene has, and the node writes the
changes as overrides in its own layer. The input passes through unchanged until a
value is edited, a light is muted or soloed, or a group is added.

## What the table lists

Light Pattern (default `//*`, every prim) is a USD path expression like USDEditPrim's
Prim Pattern. Of the prims it matches, the table lists those that carry the USD light
API: every light type, mesh lights included, and lights that are inactive, so a disabled
light keeps its row. Light filters are not listed. Rows are sorted by path. Path and
Type are read-only; a mesh light's type reads, for example, `Mesh (MeshLight)`. The
Filter box above the table shows only the lights whose path contains its text, and the
groups holding them.

The table reads the input scene in the viewer that shows the node. With no viewer
showing it the table reads "Not shown in a viewer" and lists nothing, though the
override knobs and the render still work. While the input changes, the last rows stay
up and the table reads "Updating". Lights inside a payload that is not loaded are not
listed: the node never loads a payload on its own.

An untouched cell shows the input's value at the current frame. A cell whose value has
been edited is shown in bold.

## Columns

Each cell is backed by a knob, so edits are undoable, and a value can be animated or
given an expression from the knob on the Overrides page. Only the values that were
edited are written; the others are left as the input has them.

- Enable authors `active`. Off deactivates the light and every prim under it.
- Mute authors `visibility` as `invisible` on the light.
- Solo: while any light is soloed, every light the Light Pattern matches that is not
  soloed is made invisible, even a light without a row override. Nothing is written for
  a light that is neither muted nor hidden by solo, so the input's visibility passes
  through. A light that is both soloed and muted stays hidden. Solo hides the lights of
  the stage that renders, so a light that only appears at render time is hidden too.
  Only a soloed light the input still has counts: a solo left on a missing light, or on
  a light inside a native instance, hides nothing.
- Intensity authors `inputs:intensity`, Exposure `inputs:exposure` and Color
  `inputs:color`, which is in the project working space and written unchanged. Color
  opens the colour picker.
- Color Temperature authors `inputs:enableColorTemperature` with its checkbox and
  `inputs:colorTemperature`, in kelvin, with its value.
- Diffuse (`inputs:diffuse`), Specular (`inputs:specular`) and Normalize
  (`inputs:normalize`) are hidden until Show Diffuse, Show Specular or Show Normalize
  is turned on.

The Mute cell of a light the input already makes invisible is on and cannot be
turned off: unmuting writes nothing, so it could not show the light.

## Override knobs

A light gets its knobs the first time one of its cells is edited. They sit on the
Overrides page, in a group labelled with the light's path, named `light<N>`, with a
hidden Light Path knob. Each value knob, named `light<N>_<name>`, has a toggle before
it: the value is written only while the toggle is on. Editing a knob turns its toggle
on, and so does an expression. The knobs are saved with the node and rebuilt on load.
An animated knob writes time samples; any other writes a single value. An animated
upstream value is read at each frame the override's knobs or groups animate on.

## Groups

New Group, above the table, makes a group from the selected light rows, and Add Group
on the Groups page adds an empty one. A group has a Group Name (default `group<N>`),
Includes and Excludes patterns, and Master Intensity, Master Exposure and Tint. The
table shows each group as a collapsible row, collapsed by default, with its members
under it; a light in several groups appears under each. A group row shows and edits
the masters in the Intensity, Exposure and Color columns. It has no Enable, Mute or
Solo; select the member rows for those. Right-click a group row and choose Delete Group
to remove the group; its lights stay in the table.

Each group authors `collection:<name>` on `/collections`, with the lights Includes
selects and Excludes does not, and expansion rule `explicitOnly`. Groups find their
lights the way the table lists them, inactive lights and lights inside native
instances included, so a light shown under a group is a member of its collection.
The masters skip a member inside a native instance, which cannot be edited, and warn. `/collections` is
defined as a Scope when the input does not have it. The name must be a USD identifier
and unique among the groups, or the node fails. A group that matches no light authors
an empty collection and sets a warning.

The masters apply on top of each member's override or input value:

- intensity = (override or input) times the product of the masters' intensities;
- exposure = (override or input) plus the sum of the masters' exposures;
- colour = (override or input) times the product of the tints, per component.

A master at its identity (1, 0, white) writes nothing. A master or a tint that is
animated writes time samples.

## Missing lights and instances

An override whose light the input no longer has keeps its row, greyed out and marked
Missing, and authors nothing. The node shows a warning naming how many are missing,
and the first few. Right-click the row and choose Remove Override to delete it. A
renamed light is a new light: its overrides stay on the missing row.

An override on a light the input has but the Light Pattern does not match is not
missing: it keeps authoring, and its light has no row until the pattern matches it
again.

A light inside a native instance (an instance proxy) cannot be edited. Its row is
read-only, and the tooltip says so. An override that targets one authors nothing and
warns.

An override on a light inside an unloaded payload is kept, not marked missing.

Selecting rows selects those prims in the viewer and the Scene Graph; a group row
selects its members, and a missing row selects nothing.

Tolerance: none recorded.
