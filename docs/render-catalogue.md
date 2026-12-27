# Render Catalogue

The Render Catalogue is a dockable panel that keeps a strip of snapshots for the open project. A
snapshot holds the image a viewer showed and the node graph that made it. Any snapshot can be shown
as the viewer's A or B side, compared with the viewer's wipe and compositing operators, exported as
an image file, or restored to the node graph as one undo step.

Open it from a pane's tab menu, "Render Catalogue here". It fits docked under the viewer on a
1920x1080 screen.

## What a snapshot holds

- The image, as 32-bit float scene-linear pixels with every layer the source produced, and a
  small thumbnail for the strip.
- The graph state: the project's editable state when the snapshot was taken (nodes, wiring,
  parameter values and animation, roto and tracker data). The timeline position, cache state and
  parameter ages are not part of it.
- A name, by default `<source node> f<frame>`, which you can edit.
- A star and free-text notes.
- The creation time, the source node (its ID and the name it had), the frame, the view, the render
  time, the resolution, the pixel aspect ratio and the layer names. They show in the thumbnail's
  tooltip.

Snapshots are never changed after they are taken: renaming, starring and notes are the only edits.

## Taking snapshots

**Snap** (the toolbar button, or Ctrl+Alt+S) snapshots the active viewer's A side at the current
frame and view. With several viewers, the active one is the one focused last. Snap is disabled when
there is no viewer, or its A side shows nothing; the button's tooltip says why.

- **An image input** is rendered at full resolution over its format, with every layer it
  produces, on a worker thread. Pixels already in the cache are reused. While it renders the
  entry shows a busy thumbnail, and Cancel Snap in its context menu discards it. A deep image is
  stored flattened, as the viewer shows it.
- **A scene input** (the 3D view) stores the view's last presented linear colour image at the
  view's size, beauty only.

The graph state is captured at the moment Snap is pressed.

**Auto** snapshots the active viewer's A side each time it finishes rendering after a graph edit.
Panning, zooming and moving the timeline do not count as edits. Options..., saved with the
catalogue, sets:

- Limit to One Snapshot Every N Seconds (default 10).
- Wait N Seconds After a Change (default 2). A newer edit restarts the wait.

An automatic snapshot whose graph equals the previous entry's is skipped. Automatic entries show
collapsed in the strip, except the newest; hovering or selecting one shows it in full. Show Non-Auto
hides them. Starring or renaming one makes it a normal entry.

**Render jobs.** While Catalogue Renders is on (the default), each writer render, foreground or
background, adds a live entry. Its thumbnail follows the frame nearest the timeline's frame as it
is written, read back from the written file, with a progress badge. Stop Rendering in its context
menu cancels the job; the entry keeps the last frame written. A foreground job's graph state is the
live graph when it started; a background job's is the project file it renders.

**Render To Catalogue** on a USDRender renders its current frame and view at full resolution, with
every layer, to convergence, straight into the catalogue. No Write node is needed.

## The strip

Click selects, Ctrl+click toggles, Shift+click extends. Double-click a name to rename it, Del
deletes the selection. Starred Only and the filter field (names and notes) narrow the strip.

The context menu holds Rename, Star/Unstar, Notes..., Set as A, Set as B, Stop Comparing, Restore
Graph, Go to Frame, Select Source Node, Export Image..., Stop Rendering or Cancel Snap for a live
entry, Delete and Delete Unstarred. Delete Unstarred asks in the panel before it deletes anything.

Messages such as a failed save or a restore that changed nothing show in the panel's message line.
The panel never opens a dialog of its own except the Export Image... file chooser.

## Comparing

Either side of the active viewer can show a snapshot instead of an input.

- The **A** and **B** toolbar buttons, and Set as A and Set as B in the context menu, show the
  selected snapshot on that side. With two snapshots selected, either one shows the first as A
  and the second as B.
- The viewer's A and B menus list the catalogue's snapshots after the viewer's inputs, under a
  separator, and show the snapshot a side holds by its name.
- Setting the B side turns the wipe on when the operator is None.
- **Stop Comparing** clears the B side.

A snapshot side shows the stored pixels exactly. The viewer's wipe, compositing operators, layer
and channel menus, gain, gamma, display transform, colour picker and histogram apply to it as they
do to an input. Switching between snapshots never renders the graph.

Deleting a snapshot that a viewer shows leaves that side empty. The sides are saved with the
project, so a reopened project shows the same comparison.

## Restoring a graph

**Restore Graph** puts the node graph back to the snapshot's graph state, as one undo step named
"Restore Graph to `<name>`". Undo brings back the graph exactly as it was before the restore, and
redo restores it again.

- Viewer nodes are left as they are, so a comparison survives the restore.
- The change is all or nothing: if any part fails (for example the snapshot uses a plug-in that is
  no longer installed), the graph stays as it was and the message line says why.
- When the graph already matches the snapshot, nothing changes, no undo step is added and the
  message line says so.

## Exporting

**Export Image...** writes the snapshot to a chosen file in any format a Write node can write. An
EXR is a copy with every layer. Other formats get the colour layer; 8- and 16-bit integer formats
are encoded through the project's default display, so they look as the viewer shows them, and
floating-point formats stay scene-linear. The file is written on a worker thread.

## Storage

The catalogue of a saved project lives in a folder beside the project file:

```
<projectdir>/<stem>.catalogue/
    index.yaml
    <entry id>/
        image.exr       the snapshot's pixels, every layer, 32-bit float
        thumb.png       the strip thumbnail, at most 256 pixels on its longer side
        graph.ntpz      the graph state, a project bundle
```

`index.yaml` holds a header (the format version and the automatic snapshot options) followed by one
document per entry, in strip order, with the entry's name, star, notes, metadata and the paths of
its files relative to the folder. An entry cut short by a crash is skipped with a warning and the
rest are kept.

- An unsaved project keeps its catalogue in a session folder in the system's temporary folder.
  The first save moves it beside the project. Closing an unsaved project discards it.
- Save As moves the catalogue to the new project's folder, live render entries included.
- Opening a project opens the catalogue beside it. Entries whose image is missing show a broken
  thumbnail and keep their graph state, so Restore Graph still works; one message in the panel
  counts them.
- Index writes, moves and deletes run on a background thread, so the interface does not wait on
  the disk.
