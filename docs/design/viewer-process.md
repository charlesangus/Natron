# Viewer Process

A Viewer Process is a group the viewer shows its inputs through. The group holds a
ViewerProcessInput node, which outputs the image the viewer would otherwise show, and whatever
the group does between that node and its Output is what the viewer draws. Only groups that contain
a ViewerProcessInput can be chosen.

## Choosing one

The Viewer node's properties panel, on its Viewer UI Controls page, holds the Viewer Process
knobs:

| Knob | Script name | Entries |
| --- | --- | --- |
| Enable Viewer Process | `enableViewerProcess` | On (default) or off |
| Viewer Process | `viewerProcess` | Project Default (`#projectDefault`), None (`#none`), then every process group by full name |
| New Viewer Process | `newViewerProcess` | Button |
| Process Output | `processOutput` | Scene Linear (`sceneLinear`), Display Encoded (`displayEncoded`) |
| Gain Order | `gainOrder` | Before Process (`beforeProcess`), After Process (`afterProcess`) |

The project has its own Viewer Process, which a viewer on Project Default follows. The choice is
stored as the group's full name, so a process inside another group stays distinct from one at the
root with the same script name. Renaming the group, or a group it is in, updates every viewer and
the project. Deleting it keeps the name: the viewer then shows the input as it is and raises a
warning naming the missing group, until the group comes back or another choice is made.

Enable Viewer Process switches the chosen process on and off without changing the choice: off, the
viewer shows its inputs as it does with None and raises no missing-group warning. Both knobs are
saved with the project and their edits are undoable like any other knob's.

**New Viewer Process** creates a Group named ViewerProcess1 holding a ViewerProcessInput feeding
its Output, selects it in Viewer Process and turns Enable Viewer Process on. Undoing it takes two
steps: the first restores the viewer's knobs, the second removes the group.

**Edit > Wrap Selection as Viewer Process** in the node graph groups the selection, replaces each
of the group's inputs with a ViewerProcessInput wired to the same nodes; the group can then be
chosen in Viewer Process. It is also two undo steps: the first puts the group's inputs back, the
second ungroups the selection.

## The toolbar toggle

The viewer toolbar's second row has an icon-only Viewer Process toggle (a monitor showing a node graph) after the gamma slider and before the display
and view menus. It drives Enable Viewer Process. Its tooltip names the process the viewer would
use; while that resolves to none (None, or Project Default with the project on None) the toggle
is disabled. When the row is too narrow the toggle folds into the row's overflow menu as a
checkable Viewer Process entry that mirrors its state, enabled state and tooltip.

## Order of operations

For each texture the viewer draws through a process:

1. Gain, when Gain Order is Before Process. It is applied to colour, never alpha, by the
   ViewerProcessInput, so the process sees it, and a Gain edit renders the process again.
2. The process: the group's output, with the ViewerProcessInput outputting the viewer's input.
3. Gain, when Gain Order is After Process.
4. The display and view transform, skipped when Process Output is Display Encoded.
5. Gamma.

With None, or a missing group, the viewer draws as it does without a process: gain, the display
and view transform, gamma.

## A/B and wipes

Each side of a wipe renders the process with its own input. The process is not copied: the
ViewerProcessInput reads the input named in the render context, so the two sides are two renders
of the same group under different contexts.

## Render context and cache keys

The viewer renders the group's Output under a render context with three entries:

- `viewerProcess.input`, the full name of the node the viewer would show;
- `viewerProcess.inputHash`, that node's hash;
- `viewerProcess.gain`, present only when Gain Order is Before Process and gain is not 1.

Only the nodes that read the context, the ViewerProcessInput and everything downstream of it in the
group, see these entries, so the input's own hash and cache entries are the same with or without a
process. The entries reach the ViewerProcessInput's key, so a different input, an edit upstream of
it, or a different gain gives a new image.

The viewer cache's `FrameKey` carries a `processKey`: 0 without a process, otherwise the process
root's context key. Two viewers showing the same input, one through a process and one without, or
through two different processes, never share a texture. See
`docs/cache-invalidation/viewer-and-timeline.md`.

## Draft scale and alpha

The process renders at the viewer's mipmap level and draft mode, like the input does, so a draft
viewer draws a draft process. The ViewerProcessInput passes alpha through untouched; whatever the
group does to alpha is what the viewer draws.

## The colour picker

The picker reads the image before the process: the viewer keeps the input's image beside the
processed one, and a pick reads it, so the values are the scene values the process is fed. The
info bar marks such a pick as before the Viewer Process. When the viewer has only a device texture
and no image in memory for the input, the picker reads the drawn image instead.

## Rendering elsewhere

Rendered outside a viewer, with no input named in the context, the ViewerProcessInput outputs
black over the project format and sets a warning on itself. A writer or script that wants the
viewer's look can ask the viewer for the root and context it would render
(`ViewerInstance::getViewerProcessRender`) and render that.
