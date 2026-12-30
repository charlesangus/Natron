# Render Catalogue

The Render Catalogue is a dockable panel that keeps a strip of snapshots for the open project. A
snapshot holds the image a viewer showed and the node graph that made it. Any snapshot can be shown
as the viewer's A or B side, compared with the viewer's wipe and compositing operators, exported as
an image file, or compared with the node graph to restore all or part of its graph.

Open it from a pane's tab menu, "Render Catalogue here". It fits docked under the viewer on a
1920x1080 screen.

## What a snapshot holds

- The image, as 32-bit float scene-linear pixels with every layer the source produced, and a
  small thumbnail for the strip.
- The graph state: the project's editable state when the snapshot was taken (nodes, wiring,
  parameter values and animation, roto and tracker data). The timeline position, cache state and
  parameter ages are not part of it.
- A name, by default `<source node> x<frame>` (`Blur1 x12`), which you can edit. The catalogue
  writes a frame as `x<frame>` wherever it shows one.
- A star and a free-text note.
- Whether the render had finished. A snapshot taken before then, such as a pass of a progressive
  render that is still refining, is kept like any other and marked incomplete in its tooltip.
- The capture time, the source node (its ID and the name it had), the frame, the view, the render
  time, the resolution, the pixel aspect ratio and the layer names. They show in the thumbnail's
  tooltip.

Snapshots are never changed after they are taken: renaming, starring and the note are the only
edits. They are not undoable, as they never touch the graph; each is saved at once.

## Taking snapshots

**Snap** (the toolbar button, or Ctrl+Alt+S) snapshots the active viewer's A side at the current
frame and view. With several viewers, the active one is the one focused last. Snap is disabled when
there is no viewer, or its A side shows nothing; the button's tooltip says why.

- **An image input** is rendered at full resolution over its format, with every layer it
  produces, on a worker thread. Pixels already in the cache are reused. While it renders the
  entry shows a busy thumbnail, and Cancel Snap in its context menu discards it. A deep image is
  stored flattened, as the viewer shows it.
- **A progressive render that is still refining**, or a viewer image that has not finished, is
  stored as the viewer shows it at that moment: the layer on screen, at the viewer's resolution.
  Snap never waits for it to converge and never starts a second render of it, so the viewer keeps
  refining. The entry is marked incomplete. It is also marked incomplete when the viewer was zoomed in
  and so held only the part of the image on screen (the rest stays empty), or when it showed the
  image at a reduced resolution (proxy, draft or zoomed out). An image the viewer still shows from
  before a graph edit, from another frame or from another input is never kept: Snap renders the
  current state instead.
- **A scene input** (the 3D view) stores the view's last presented linear colour image at the
  view's size, beauty only. It is marked incomplete when that frame was a progressive pass before
  the last one, or belonged to a render the view has since restarted.

The graph state is captured at the moment Snap is pressed.

The image is encoded and written, and the graph state stored, on a worker thread, so the viewer
stays responsive while a snapshot is taken.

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

Each card shows the thumbnail with its badges (A, B, Failed, Stopped, Rendering, auto), then the
star in front of the name, then the capture time in the local date and time format, and the first
line of the note. Click the star to star or unstar the entry. Hover the card for everything else
the snapshot holds, the whole note included.

Click selects, Ctrl+click toggles, Shift+click extends. Double-click an entry to show it as the
active viewer's A side. F2 or Rename renames the current entry, Del deletes the selection. Starred
Only and the filter field (names and notes) narrow the strip.

The context menu holds Rename, Star/Unstar, Add Note... (Edit Note... once the entry has one), Set as A, Set as B, Stop Comparing, Show Live
Input, Restore Graph, Go to Frame, Select Source Node, Export Image..., Stop Rendering or Cancel Snap for a live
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
- **Live** in the toolbar, or Show Live Input in the context menu, shows the viewer's live inputs on
  both sides again, and turns the wipe or compositing operator off as Stop Comparing does, so the
  viewer shows the live input alone. One undo brings the comparison back.
- **0**, in the viewer or the node graph, switches the A side between the live input and a
  snapshot: the selected one, or the newest when none is selected. With the Render Catalogue
  panel closed, 0 still takes the A side off a snapshot back to the live input. Connect Viewer to
  Input 10 has no default key; give it one in the Shortcut Editor if you need it. If you give it
  0, it takes the key over from the toggle in the viewer and the node graph alike.
- Any normal viewer connection shows the live input on the side it goes to: a number key in the
  viewer or node graph, picking an input in the viewer's A or B menu, or dragging a node's output
  to the viewer.

While a side shows a snapshot, its menu in the viewer's toolbar is drawn in the highlighted text
colour, and its tooltip says how to get back to the live input.

A snapshot side shows the stored pixels exactly. The viewer's wipe, compositing operators, layer
and channel menus, gain, gamma, display transform, colour picker and histogram apply to it as they
do to an input. Switching between snapshots never renders the graph.

Deleting a snapshot that a viewer shows leaves that side empty. The sides are saved with the
project, so a reopened project shows the same comparison.

## Restoring a graph

**Restore Graph** compares the node graph with the snapshot's graph state, with the node graph's
own comparison (see "Comparing and picking" in [graph-merge.md](graph-merge.md)). Nothing changes
until you pick. The merge bar reads "Comparing with `<name>`" and counts the nodes added, changed
and removed since the snapshot; removed nodes are drawn as ghosts.

- Pick changes one by one from the context menu or the merge bar: Restore brings a ghost back,
  Revert Local Changes gives a changed node the snapshot's state, and Remove deletes an added
  node. Each pick is one undo step.
- **Take All** on the merge bar brings the whole graph back to the snapshot's, as one undo step
  named "Restore Graph to `<name>`". Undo brings back the graph as it was before, and redo takes
  all again. It is all or nothing: if any part fails (for example the snapshot uses a plug-in that
  is no longer installed), the graph stays as it was and the merge bar says why.
- Viewer nodes are never listed or changed, so a comparison of the viewer's sides survives the
  restore.
- The comparison is made again after every pick, undo and redo, so the graph always shows what
  still differs. Clear Comparison on the merge bar ends it.
- When the graph already matches the snapshot, no comparison is shown and the message line says
  so.

## Exporting

**Export Image...** writes the snapshot to a chosen file in any format a Write node can write. An
EXR is a copy with every layer. Other formats get the colour layer; 8- and 16-bit integer formats
are encoded through the project's default display, so they look as the viewer shows them, and
floating-point formats stay scene-linear. The file is written on a worker thread.

## Storage

The catalogue is part of the project. A project file (`.ntp` or `.ntpz`) holds it as a `catalogue/`
folder next to `project.yaml`, and a project saved as a folder holds it as a `catalogue/` subfolder:

```
catalogue/
    index.yaml
    <entry id>/
        image.exr       the snapshot's pixels, every layer, 32-bit float
        thumb.png       the strip thumbnail, at most 256 pixels on its longer side
        graph.ntpz      the graph state, a project bundle
```

`index.yaml` holds a header (the format version and the automatic snapshot options) followed by one
document per entry, in strip order, with the entry's name, star, notes, metadata and the paths of
its files relative to `catalogue/`. An entry cut short by a crash is skipped with a warning and the
rest are kept.

### The work folder

Rewriting the project file for every snapshot would be slow, so snapshots and edits made while the
project is open go to a work folder under the auto-save folder (`Catalogues/<id>/`). The catalogue
reads that folder first and the project file's `catalogue/` behind it. An image kept in the
project file is copied out to the work folder the first time it is shown or used. A viewer side
showing such a snapshot stays empty until the copy, made in the background, is done.

- Snapshots, renames, stars, notes and deletions mark the project modified, like any other edit.
- An unsaved project keeps its whole catalogue in the work folder. The first save puts it in the
  project file.
- Auto-saves name the work folder. After a crash, restoring the auto-save brings back the
  snapshots taken since the last save.
- Closing the project removes the work folder. Snapshots taken since the last save are discarded,
  like any other unsaved change. Work folders left by a crash and not restored are removed after
  two weeks.
- Only one Natron uses a work folder at a time.

### Saving

Saving writes the project as before, then a background thread writes the catalogue into the project
file. Images are already compressed and are stored as they are, and the members of the previous
project file are copied across without being decoded again, so a large catalogue does not slow the
save down. Until that thread finishes, the previous project file stays complete, and a first save
or a save to a new file gets the project at once and the catalogue soon after. Closing Natron waits
for it, and so does a save from Python, which returns once the file is complete.

- Save As carries the catalogue to the new file, live render entries included.
- If the catalogue cannot go into the file, for example because the disk is full, the project is
  still saved without it, the panel says why, and the work folder is kept.
- A snapshot whose image has gone missing from the work folder is saved without it. The panel says
  so once per session, not at every save.
- Opening a project opens its catalogue. Entries whose image is missing show a broken thumbnail
  and keep their graph state, so Restore Graph still works; one message in the panel counts them.
- Index writes and deletes run on a background thread, so the interface does not wait on the disk.

### What else carries the catalogue

- Auto-saves name the work folder but never copy the catalogue.
- Published templates and template imports leave it out.
- Live sessions send the project without it. A client keeps its own catalogue for the session.
- A merge of two project files keeps the catalogue of the side that is merged into ("mine").
  Snapshots from the other side are not merged.
- Graph states saved for snapshots never hold a catalogue.
