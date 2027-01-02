# Diffing and merging Natron projects

`natron-merge` compares and merges project bundles (`.ntpz`) as node graphs rather than as
bytes. It needs nothing but itself: no Qt, Python or Natron install, so it runs on a build
farm, in CI or in a git hook.

## Commands

```
natron-merge diff [--yaml] <before> <after>
natron-merge merge [--scope template:<key>|all] <base> <mine> <theirs> -o <out>
natron-merge git-driver <base> <current> <other>
natron-merge textconv <file>
```

### diff

Prints what changed from `before` to `after`, one section per node:

```
~ KeyGrade (renamed from Grade1)
  multiply: default → 1.5
  input Source: Read1 → Blur2
+ Blur2 (Blur)
  input Source: KeyGrade
- Crop1 (Crop)
```

`+` is a node that only `after` has, `-` one that only `before` has, and `~` one both have
that changed; changes to the project's own settings come last, under `~ Project`. A project file
leaves out knobs at their defaults, so a knob one side leaves at its default shows as `default`. Nodes inside groups are shown by their dotted path (`Look.Blur1`). Only the
graph is compared: the save date, the Natron version that saved the file and the viewer and
timeline state are not. Re-saving an unchanged project therefore gives an empty diff.

`--yaml` prints the same changes as graph operations, the form scripts and the merge engine
use.

### merge

Merges two edits of a common ancestor and writes the result to `out`:

- `--scope all` (the default) merges two versions of the same project, for example two
  branches of a shot. Nodes are matched by their IDs, which survive renames, moves and
  re-saves.
- `--scope template:<key>` updates a template imported into `mine` as `<key>`: `base` is the
  template as it was imported, `theirs` its new version, and only the nodes that came from the
  template, plus anything the artist put between them, are merged. Template nodes the artist
  deleted and recreated are matched by their place in the graph. `mine` must have an import
  with that key, else the merge is an error. The import then records `theirs` as its base, with
  its path, content hash and the time of the merge.

Where both sides changed the same thing differently, the result keeps **mine** and records a
conflict. An animated parameter is compared as a whole: any difference in its curves (keys,
values, interpolation, tangents, extrapolation) is a change of the parameter, a side that changed
it alone gives its whole curve, and two different changes give one conflict on the parameter,
however far apart their keys are. The conflicts are saved in the bundle (`merge/conflicts.yaml`), so a conflicted
project still opens normally, with the conflicts listed for resolving later. A later merge keeps
the conflicts saved earlier, by `mine` and, with `--scope all`, by `theirs`, while the node each
names is still in the result. A summary of the new conflicts is printed on stderr.

### git-driver and textconv

`git-driver` is a git merge driver: it merges `%O` (the ancestor), `%A` (the current branch)
and `%B` (the other branch) with scope `all`, writes the result into `%A` and reports a
conflict to git. `textconv` prints the project as YAML with nodes and knobs sorted by name,
so `git diff` and `git log -p` show readable changes.

### Exit status

| Status | `diff`               | `merge`, `git-driver`      |
|--------|----------------------|----------------------------|
| 0      | no differences       | clean merge                |
| 1      | the projects differ  | merged, conflicts recorded |
| 2      | error                | error, nothing written     |

## Setting up git

Tell git which files are Natron projects, in the repository's `.gitattributes`:

```
*.ntpz -text merge=natron diff=natron
```

Then register the driver, once per clone (or in `~/.gitconfig`):

```
git config merge.natron.name "Natron project merge"
git config merge.natron.driver "natron-merge git-driver %O %A %B"
git config diff.natron.textconv "natron-merge textconv"
```

`git merge`, `git rebase` and `git cherry-pick` now merge projects node by node. A merge with
conflicts stops like any other conflicted merge: open the project in Natron, resolve, save,
then `git add` it and continue. `git diff` shows project changes as YAML; for the per-node
summary, run `natron-merge diff` on two checkouts, for example:

```
git show main:shot.ntpz > /tmp/before.ntpz
natron-merge diff /tmp/before.ntpz shot.ntpz
```

## Templates and versions

A template is a part of a script that is shared between shots and updated over time: a grade
setup, a despill, a whole comp structure. A supervisor defines and publishes it; artists import
it into their shots and edit it there; when the supervisor publishes a new version, each shot
takes it with a three-way merge that keeps the artist's edits.

### The Template node

Every template in a script is shown by a **Template** node. It has no inputs or output and never
renders. Its knobs are in four groups:

- **Template Info**: the template's name, its template ID (which stays the same across all its
  versions), the version the shot was last merged with or published as and, when one exists,
  the path of a newer published version.
- **Publishing**: the publish folder and Publish.
- **Template Update**: Target Version with Refresh beside it, then Update To Target, Update To Latest,
  Update From File and Compare With Base.
- **Members**: Add Selected, Remove Selected and Detach.

**Target Version** lists the versions of the template published in the publish folder, newest
first, each with its publish date and the name of whoever published it; it starts on the newest.
The folder is read in the background when the script opens and after a publish or update made in
this session, so a slow network share never holds up the interface. It is not read again when the
settings panel opens or when the name or publish folder is edited: press **Refresh** to list
what the folder holds now. The buttons are:

| Button              | What it does                                                          |
|---------------------|-----------------------------------------------------------------------|
| Refresh             | Reads the publish folder again and lists its versions.                |
| Update To Target    | Shows the update to the Target Version, ready to apply.               |
| Update To Latest    | Shows the update to the newest published version, ready to apply.     |
| Update From File    | Picks any file and shows the update to it, ready to apply.            |
| Compare With Base   | Shows what the shot changed since the version it was last merged with. |
| Publish             | Writes the next version to the publish folder.                        |
| Add Selected        | Puts the selected nodes in the template.                              |
| Remove Selected     | Takes the selected nodes out of the template.                         |
| Detach              | Makes the template's nodes ordinary nodes of the shot.                |

A hull in the Template node's colour is drawn around the node and its members. Click the band
along the hull's edge to select all of them, for example to move them or delete them together.
Deeper inside the hull, clicks and rubber-band selections work as anywhere else in the graph.

### Membership

A node belongs to a template when:

- it came from the template, or was added to it in a publish;
- it was added by the artist between two members, wired below one and above another; or
- it was made in the node graph (from the Tab menu, the toolbar or a shortcut) while every
  selected node other than a backdrop belonged to that one template, members and its Template
  node alike; or
- it was added with **Add to Template** or the Template node's **Add Selected**.

A node created inside a template's hull joins that template.

A node made while nothing is selected, while the selection holds nodes of no template or of two
templates, or from a script with `app.createNode()`, joins no template.

**Remove from Template** takes a node out: it stays in the shot, the hull no longer goes around
it, and the next publish leaves it out. Only the selected nodes are taken out, including nodes
the hull goes around only because they sit between members.

The node graph's right-click menu offers **Add to Template** whenever the script has a template
and the selection holds a node outside it. When the selected members all belong to one template,
or the script has only one, the nodes are added to that one; otherwise Add to Template is a
submenu naming each template. **Remove from Template** appears whenever the selection holds a
member. The Template node's Add Selected and Remove Selected do the same for that template. Each
is one undo step.

### Workflow

1. **The supervisor defines the template.** Select the nodes and choose File > Define
   Template (with nothing selected, the template is made of the whole script). A Template node
   appears above the nodes and its settings open: set the template's name and its publish
   folder. Each new template gets a name of its own (`template`, `template_2`, ...) until you
   rename it.
2. **The supervisor publishes version 1.** Press Publish on the Template node. It writes
   `<name>_v001.ntpz` in the publish folder.
3. **The artist imports it.** File > Import Template... brings the nodes and the Template node
   into the shot. The artist edits it like any other part of the script: changes knobs, adds
   nodes, rewires. A template carries nodes only: the shot's project settings (formats, layers,
   frame range and the rest) are never compared with or changed by the template.
4. **The supervisor publishes version 2,** either from the same script, or after importing the
   template into a fresh script. Versions are numbered by template ID, not by file name: Publish
   writes the version after the one the shot was last merged with or published as, under the
   template's current name, and renaming the template does not restart the numbering. Publish
   is not an undo step: a published file stays published.
5. **The artist reviews the update.** Press Update To Latest on the Template node, or choose
   Update to Latest from the right-click menu with any member selected. Nothing changes yet: the
   node graph shows what the update would do as a comparison. Nodes the update adds are drawn as
   blue ghosts, nodes it would change are tinted amber and nodes it would remove red, and the
   merge bar says which version is previewed and counts what the update adds, changes and
   removes. Members the artist edited and the update leaves that way are tinted green, the
   merge bar counts them as local edits kept, and each one's popover lists the knobs, inputs and
   placement it keeps under "Local edit kept". The picks of the
   comparison (Restore, Revert, Take, Remove) work as usual, so the artist can take parts of the
   update ahead of the rest. A node the artist deleted and the update keeps deleted is drawn as
   a green ghost; clicking it opens a popover with Restore.
6. **The artist applies it.** **Apply Update** on the merge bar merges the version into the shot:
   - nodes the artist added stay where they are, and nodes the supervisor added appear;
   - knobs only one side changed take that side's value;
   - knobs both changed keep the artist's value and become merge conflicts, which the node's
     popover can switch to the template's value;
   - nodes are moved aside so that none overlaps another, a template's hull or a backdrop that
     does not hold it: what sits upstream of the clash moves up, what sits downstream moves
     down, and a backdrop grows to keep holding the nodes it held. Members moved this way and
     backdrops grown this way are recorded with the import, so a later comparison with a
     version does not list them as moved or resized;
   - the whole update is one undo step.

   Clear Comparison instead drops the update and leaves the shot as it was.

   When the shot already has the newest version, there is nothing to review: the status bar says
   the template is up to date. When a newer version is published, the Template node shows its
   path.

After an update is applied, a window lists what it changed: the nodes added, removed and
renamed; each knob changed, with its value before and after; each connection changed, with
the node it came from before and after; and the number of conflicts raised. The same report is
appended to `<script name>_template_updates.txt` next to the script, once the script has been
saved, so the history of updates stays with the shot. **OK** closes the window. **Undo Update**
undoes the whole update in one step and takes its entry out of the file again; it is available
only while the update is the last thing done, before any other edit.

To go to a version other than the newest, for example back to an older one, pick it as the
Target Version and press Update To Target, or use the right-click menu's **Update to Version**
submenu. Update From File picks any file instead. Each shows the update as a comparison first,
so it also serves to see how the template differs from a version: Clear Comparison leaves the
shot as it was. Compare With Base shows what the shot changed since the version it was last
merged with or published as. Errors from all of them go to the status bar.

Publishing from a shot is allowed too. If the folder already holds that version or a newer one
of the template, because someone else published it in the meantime, Publish refuses and says
so: update to that version first, then publish. Publish also refuses, naming the clash, when
another template's versions in the folder use the same file name; rename the template or
publish it to another folder.

### Copying and pasting

A copied or duplicated Template node starts a new template: the pasted nodes that came from the
original become the members of the copy, under a name and template ID of their own, and the
original template is unchanged. Cut and paste moves the template instead: the pasted Template
node keeps the template, its name, ID and version, but saved merge conflicts are dropped.

### Safeguards

- **Another template.** When the file picked with Update From File is a version of a
  different template, or is not a published template at all (none of its Template nodes has the
  template's ID), a warning asks whether to cancel or to merge anyway. Cancel leaves the shot as it was.
- **Too few matching nodes.** When fewer than a quarter of the nodes of the version the shot
  was last merged with are found in the new file, the update refuses and names the counts, instead of
  re-adding every node as new.

### Detaching

Detach, or deleting the Template node in any way (in the graph, with the group that holds it,
or from Python), makes the template's nodes ordinary nodes of the shot:
they stay, but they no longer belong to the template, the stored copy of the imported version is
dropped and the hull goes away. Later versions can then no longer be merged in. One undo brings
it all back. To delete the nodes as well, click the hull to select them all first.

### From Python

```python
tpl = app.defineTemplate([app.getNode("Grade1"), app.getNode("Blur1")], "grade")
key = tpl.getParam("templateKey").getValue()
tpl.getParam("publishDir").setValue("/shows/templates")
path = app.publishTemplate(key)          # /shows/templates/grade_v001.ntpz
status = app.updateTemplateToLatest(key) # "updated", "upToDate" or "lowMatch"
```

`app.updateFromTemplate(key, path, allowMismatch=False)` merges a given file and returns the same
statuses, or `"templateMismatch"` when the file is not a version of the template. Failures
raise `RuntimeError`. Both merge at once, without the review step, for pipeline scripts.

In the GUI, the review step is scripted with:

- `app.previewTemplateUpdate(key, path="", allowMismatch=False)` shows the update to `path`, or to
  the file the import last merged with when it is empty, as the node graph's comparison. It
  returns `"updated"` when the update waits for Apply Update, `"upToDate"`, `"lowMatch"`,
  `"templateMismatch"`, or `"error"` with the reason in the script editor.
- `app.hasPendingTemplateUpdate()` says whether an update waits; `app.applyTemplateUpdate()`
  applies it as Apply Update does, and returns `False` when none waits.
- `app.getTemplateUpdateReport()` and `app.getTemplateUpdateReportPath()` return the report of the
  last update applied and the file it was appended to (empty for a script never saved).

### From the command line

The same three-way merge runs outside Natron. With the version the shot was last merged with as
the base, and the key the template was imported under (the Template nodes of the base and the
new version are left out, as in Natron):

```
natron-merge merge --scope template:grade_tpl grade_v001.ntpz shot.ntpz grade_v002.ntpz -o shot-updated.ntpz
```

A shot can import several templates, or the same template twice under different keys; each
key is updated on its own, and the conflicts saved by earlier updates are kept.

## Merging on the node graph

Inside Natron, both a comparison and the conflicts of an update are shown and resolved on the
node graph itself.

### Comparing and picking

**File > Compare with File...**, **Compare with Template Base** (on a template node's
context menu) and **Restore Graph** in the Render Catalogue (see
[render-catalogue.md](render-catalogue.md)) show how the project differs from another version: added nodes are tinted
green and changed nodes amber, and nodes the other version has but the
project does not are drawn as ghosts where they would sit, tinted red. Moves are not reported:
a node that only changed position is no change, and the preview shows every node at its new
position. In the preview of a
template update the colours follow the update instead: ghosts are the nodes it adds, in blue,
and the nodes it removes are tinted red. Ghosts can be selected like nodes:
click one, Shift- or Ctrl-click to add or remove one, or drag a rubber band over them. Selected
ghosts get the selection outline. Delete, copy and drag leave ghosts alone.

Right-click the selection for the picks that apply to it; right-clicking a ghost outside the
selection selects that ghost alone first. Each pick is one undo step, and the
comparison is made again after it, and after it is undone or redone, so the graph always shows
what still differs. A pick applies only to the selected nodes it fits, so a mixed selection can
offer several.

- **Restore** (ghosts) recreates the node where its ghost is drawn, with its parameters, and
  wires it as the other version had it: an input comes from the matching live node, or from a
  ghost restored with it, and is left empty otherwise. Ghosts restored together are wired to
  each other, so a run of adjacent ghosts comes back as a chain. A removed Group comes back
  whole, with everything inside it. A restored node whose script name is taken gets a fresh one,
  and the expressions and inputs of the other restored nodes that name it follow.
- **Restore (Keep My Wiring)** and **Restore (Splice Everywhere)** restore the same way but
  settle rewired readers without asking (see below).
- **Revert Local Changes** (changed nodes) gives the node every changed parameter, input and
  appearance the other version has. While a template update is previewed it reads **Take
  Update**, as it takes what the update brings for the node.
- **Remove** (added nodes) deletes the node and connects its readers as deleting it in the node
  graph does: to the source of its one connected input, and to nothing when several are connected.

### Splicing restored nodes back in

Restoring a node also reconnects the nodes that read from it in the other version. For each such
input in the project:

- an input that is empty, or still connected to what fed the removed node, is connected to the
  restored node;
- an input the artist connected to something else since is a choice. **Restore** leaves it and
  adds a pending splice choice on the reader to the merge conflicts, with **Keep My Wiring**
  (leave it) and **Splice In** (connect it to the restored node). **Restore (Keep My Wiring)**
  leaves it with no choice, and **Restore (Splice Everywhere)** connects it.

Pending splice choices are merge conflicts like any other: they carry the badge, appear in the
popover, and are saved with the project. While the comparison is
shown they wait with the other conflicts, and the merge bar counts them; clear the comparison to
choose.

A node restored from a version of a template import belongs to that import again, as an
imported node does, so the next update from the template treats it as the template's node. It
gets a new node ID, so the same node can be restored into each import of the template.

### The merge popover

Click the conflict badge of a node with merge conflicts (its tooltip says "Click to resolve")
to open the merge popover beside it. While a comparison shows a node as added or changed, click
the change marker on the node to open the same popover listing every change. Clicking the ghost
of a removed node, or a green ghost of a node the artist deleted that an update keeps deleted,
opens a popover with **Restore**.

The popover starts with the node's script name over a table with the columns **Ours** (this
graph) and **Theirs** (the compared version), one row for each conflict or change: added,
renamed, each changed parameter, inputs, appearance, user parameters, roto shapes, tracks and the
plug-in. Moves are not reported, so a node that only moved has no popover. The last columns hold
the row's buttons: the choices of a conflict, or **Use Ours** and **Use Theirs** for a
parameter, the active one checked. **Use Theirs** gives the parameter the other version's value,
as one undo step. In a plain comparison **Use Ours** only confirms the value already there. While
a template update is previewed, **Use Ours** pins the parameter: Apply Update keeps its current
value, whatever the update brings, and **Use Theirs** unpins it. Below the table, **Ours for
All** and **Theirs for All** apply the choice to every row of the popover. **Revert Local
Changes** (**Take Update** in an update preview) does what the merge bar's pick of that name does.
Each choice is one undo step.

The popover is not modal. It refreshes after every choice, and closes on Escape, on a click
elsewhere, or once nothing on the node is left to choose.

Only choices that are possible and lead somewhere new are offered: a choice that would give
the same result as one listed before it is left out.

### Node names in the graph

The first line of a node in the graph is always its script name, with its label, when it has
one, below it.

### Previews of structural conflicts

Input, insert-on-the-same-link, reparent, delete-modify and pending splice conflicts change the
wiring rather than a value. While the popover of a node with such a conflict is open, each side
is drawn faintly on the graph: dashed wires in the side's colour for its connections, the
deleted node of a delete-modify conflict as a ghost, and for an insert the side's nodes
outlined and the other side's dimmed. Hover a choice in the popover to draw that side in
full. Click a side's preview ghost or the end of its wire to take
that side. Conflicts reopened from a saved project keep their previews.

### The merge bar

A bar along the bottom of the node graph shows either the comparison or the conflicts, never
both, and is hidden when there is neither. It has two rows.

The first row is the status: what is compared, or "Merge conflicts", with counts, each next to a
colour swatch that serves as the legend: blue for incoming nodes, amber for changed, red for
removed, green for kept local edits and kept local deletions, and the conflicts. When merge
conflicts are waiting during a comparison, such as the splice choices a Restore adds, it counts
them too.

The second row holds icon buttons: **Previous Change** and **Next Change**, **Previous
Conflict** and **Next Conflict**, **Revert Local Changes** (**Take Update** in an update
preview), **Restore**, **Apply Update** (while an update is previewed), **Take All** (while a
render catalogue snapshot's graph is compared), **Ours for All**, **Theirs for All**, and a close
button that clears the comparison. **Take All** gives the whole graph the compared version's state
as one undo step, as picking every change would. **Ours for All** and **Theirs
for All** give every merge conflict the state this project or the other side had.

Starting a comparison hides the conflict badges, their popover sections and previews, and
conflict navigation until it is cleared; an update that raises
conflicts clears the comparison first. After such an update the graph frames the first node
with a conflict. Conflicts that belong to no node in the graph, such as project settings both
sides of a project merge changed, are the last stop of Previous and Next Conflict: it opens a
**Project** popover above the merge bar with the same choices.

The node graph's menu has the same navigation, which frames the node and opens its popover:

| Action            | Shortcut          |
|-------------------|-------------------|
| Next Conflict     | Alt+Down          |
| Previous Conflict | Alt+Up            |
| Next Change       | Alt+Shift+Down    |
| Previous Change   | Alt+Shift+Up      |

### Scripting

The GUI app (`app` in the script editor) has a call for every pick, each one undo step on each
node graph holding the nodes. A call returns `False` when none of the nodes has that pick, and
raises `RuntimeError` with the reason when the pick fails:

- `app.restoreFromComparison(nodeNames=[], splice="ask")` restores the ghosts named by script
  name or node ID, or the selected ghosts when the list is empty. `splice` is `"ask"`,
  `"keepMine"` or `"everywhere"`, as Restore, Restore (Keep My Wiring) and Restore (Splice
  Everywhere).
- `app.revertFromComparison(effects)` and `app.removeAddedFromComparison(effects)` are Revert
  Local Changes and Remove.
- `app.takeKnobFromComparison(effect, knobName)` is Take on one parameter.
- `app.getComparisonGhosts()` lists the ghosts as dicts with `name`, `nodeId`, `group` (empty
  at the top level), `selected` and `kept` (true for a node the artist deleted that an update
  keeps deleted); `app.selectComparisonGhosts(nodeNames)` selects exactly the
  ghosts named.
- `app.openMergePopover(effect)` and `app.isMergePopoverOpen()` open and query the popover, and
  `app.mergeBarMode()` returns `"comparison"`, `"conflicts"` or `"none"`.

Conflicts are listed and resolved on the app, in the GUI or not:

- `app.getMergeConflicts()` returns each unresolved conflict as a dict with `index`, `node` (the
  fully qualified node name), `nodeId`, `kind`, `label`, and `choices` (`"mine"`, `"theirs"`,
  `"base"` or an option's name) with their labels in `choiceLabels`. A pending splice choice
  has kind `"splice-choice"`, with `"mine"` for Keep My Wiring and `"theirs"` for Splice In.
- `app.resolveMergeConflict(index, choice)` resolves one with a name from its `choices`, as one
  undo step in the GUI.
