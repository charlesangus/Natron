# USDConfigureStage

Sets the stage configuration its output scene carries: the prims populated, the
payloads loaded, the file layers muted and the variant selections to fall back
on. Every stage that composes the scene downstream applies it: a USDRender's, a
USDWrite's, those of the nodes after it and a viewer's. The node authors no
prims. It adds a layer only for the variant fallbacks (see Variant Fallbacks).

Each of the first three sections has a mode:

- **Don't Change** keeps what the input scene's configuration sets. With every
  mode on Don't Change and no fallback rows, the scene passes through unchanged.
- **Add and Remove** edits the input's configuration with the section's lists.
- **Set** replaces the input's configuration with the section's lists.
- **Populate All**, **Load All** and **Unmute All** clear the section: every
  prim populated, every payload loaded, no layer muted.

## Population

**Populate Mode** decides which prims are on the stage. A prim left unpopulated
is not on the stage at all, nor are its descendants. A populated prim brings its
ancestors and descendants with it.

**Populate Paths** lists prim paths, one per line. Set populates only those, and
an empty list populates nothing. Add and Remove adds them to what the input
populates. A path that names no prim is kept, for when one comes.

**Remove Populate Paths** lists the prim paths Add and Remove takes out, with the
populated paths below them. A population names whole subtrees, so a path below a
populated one cannot be taken out of it, and an input that populates every prim
has nothing to take out. The node warns in both cases. Set ignores the list.

## Payloads

**Load Mode** decides which payloads load. Load All loads every one.

**Load Rules** has rows of Path and Rule. All loads the payload at the path and
every one below it, Only the one at the path, None none at or below it. The rule
of the nearest path at or above a prim decides, and a later row for a path
replaces an earlier one. Set starts from no payload loaded and applies the rows.
Add and Remove applies them over the payloads the input loads.

**Remove Load Paths** lists prim paths, one per line, where no payload at or below
loads, applied after Load Rules in both modes.

A stage loads nothing the configuration leaves out, so a render or write of a
heavy scene never reads those payloads.

## Muted Layers

**Mute Mode** decides which file layers are muted. A muted layer composes as if
it were not there.

**Mute Paths** lists file layers, one per line, by the identifier the stage uses
for them. That is the resolved path the Scene Graph's Load Masks popup lists.
Set mutes only those. Add and Remove mutes them along with the input's.

**Unmute Paths** lists the file layers Add and Remove unmutes.

## Variant Fallbacks

**Variant Fallbacks** has rows of Enable, Variant Set Name and Fallback
Selections. A prim that has the variant set, and no selection for it anywhere in
its composition, selects the first of the fallback selections its set has. If
it has none of them, nothing is selected. A row replaces the input's fallbacks
for its set, and a row with no selections removes them. Rows with Enable off are
ignored.

The node authors the selections it falls back on in a layer of its own, on the
prims of the scene it is evaluated with, so a USDWrite in Layered mode keeps
them. Stages composing the scene also apply the fallbacks themselves, on prims
that a payload loaded later brings in. A selection this node falls back on is
not an authored opinion: a USDConfigureStage further down that has a row for
the same set replaces it, and one whose row has no selections, or none the prim
has, withdraws it.

## Combining Configurations

- **Viewer load masks:** a viewer showing a configured scene composes it within
  the configuration. The populated prims are those both populate. Mutes are
  those of either. The viewer's payload rules act only within the payloads the
  configuration loads. A viewer fallback applies only to variant sets the
  configuration gives none.
- **USDMerge:** the merged scene populates the prims any input populates. An
  input with no configuration populates every prim. It loads the payloads any
  input loads and mutes the layers any input mutes. The stronger input's
  fallback wins for a variant set.
- **USDWrite:** Flattened mode writes the configured, composed stage. Layered
  and Flatten Layers modes leave muted file layers out of the layer stack they
  write, and keep the fallback selections this node authored. A population mask
  or load rules cannot be stored in layered files, which then hold the whole
  scene. The write warns when that happens.
- A disabled node passes its input through.

## Controls

| Control | Knob | Default |
| --- | --- | --- |
| Populate Primitives mode (Don't Change, Add and Remove, Set, Populate All) | Populate Mode (`populateMode`) | Don't Change |
| Populate Paths | Populate Paths (`populatePaths`) | empty |
| Remove Populate Paths | Remove Populate Paths (`removePopulatePaths`) | empty |
| Load Primitives mode (Don't Change, Add and Remove, Set, Load All) | Load Mode (`loadMode`) | Don't Change |
| Load Paths, each with a rule of All, Only or None | Load Rules (`loadRules`): Path, Rule | no rows; a new row's Rule is All |
| Remove Load Paths | Remove Load Paths (`removeLoadPaths`) | empty |
| Mute Layers mode (Don't Change, Add and Remove, Set, Unmute All) | Mute Mode (`muteMode`) | Don't Change |
| Mute Paths | Mute Paths (`mutePaths`) | empty |
| Unmute Paths | Unmute Paths (`unmutePaths`) | empty |
| Variant selection fallback rules (Enable, Variant Set Name, Fallback Selections) | Variant Fallbacks (`variantFallbacks`) | no rows; a new row is enabled |

Not provided:

- Populate Paths and Remove Populate Paths matched from the input by pattern, and
  the same for load paths. A pattern would have to match through the input's
  unloaded payloads, so only explicit paths are taken.
- Stage variables. USDConfigureLayer authors them as layer metadata.
- Resolver context asset path and strings. Natron uses the default asset
  resolver, which reads neither.
