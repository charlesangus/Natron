# Asset Gallery

The Asset Gallery is a dockable panel that browses the USD assets in one or more library
folders. It lists the component folders USDComponentOutput writes (see "Folder layout" in
[USDComponentOutput](../Engine/Nodes/Scene/docs/USDComponentOutput.md)) next to plain USD files,
as a grid of thumbnails or as a list. Dragging an asset into a node graph, or double-clicking it,
creates a USDReference that points at it.

The gallery never opens a USD file. It reads folder and file names, modification times and
thumbnail images only, so a large library lists quickly and nothing is loaded until you drop an
asset.

Open it from a pane's tab menu, "Asset Gallery here".

## Library folders

The panel lists the folders set in Preferences, Projects, Asset Gallery Paths. The toolbar's Add
Folder and Remove Folder buttons edit that list, so every project sees the same libraries.
Removing a folder only stops listing it; its files are left alone.

- A folder is spelled absolutely, or with a leading `~`.
- The same folder listed twice, however it is spelled, is listed once.
- A folder inside another library folder keeps its own entry: the outer folder's scan skips it.
- Symbolic links are followed, and a folder that links back to one already listed is not
  walked again.
- Folders and files whose names start with a dot (`.git`, `.thumbnails`) are skipped.
- Subfolders that cannot be read are skipped and counted in the status line; a folder that is
  missing or unreadable is reported there too. The details are in the status line's tooltip.

With no library folder set, the panel shows a hint and an Add Folder button.

The folder list in the toolbar picks one library folder, or All Folders.

## What is listed

### Components

A folder `D` that holds a file `D/<name of D>.usd` (else `.usda`, else `.usdc`) is a component.
It is listed once, by that top file. When several of those files exist, `.usd` is preferred over
`.usda`, which is preferred over `.usdc`.

This is the layout USDComponentOutput writes with its default Location,
`assets/<name>/<name>.usd`. The gallery goes by the folder name, not by what the file holds, so
a component whose Location was changed to a different file name is not recognised as one. Its
files are listed as plain files instead.

The scan does not descend into a component folder, so its `payload.usdc`, `geo.usdc`, `mtl.usdc`,
`extra.usdc`, `<name>_layerN.usd` files and `textures/` folder are never listed.

### Variant layers

A component's `variants/<name>_<variant>.usd` files (written by USDComponentOutput's Variant Layers)
are found by the scan but hidden by default. Only the `variants` folder is read: variant layers
written to another Variant Layers Directory are not listed, since telling them apart from other
USD files in the component's subfolders would mean opening them. Show them with Kind, Variant Layers. Each appears as
"`<component>` · `<variant>`" with its component's thumbnail. Dropping one references that file.
The gallery does not read variant sets out of USD; choose variants after the drop with USDVariant.
A variant layer has no star or tags of its own: it shares its component's, so starring or tagging
one stars or tags the component and every one of its variant layers.

### Plain files

Every other `.usd`, `.usda`, `.usdc` and `.usdz` file is listed as a file. A file named
`<stem>_layer<N>.<extension>` is hidden when `<stem>.<extension>` sits beside it, since it is a
layer the other file keeps arcs to.

The Kind menu has Components, Files and Variant Layers; Components and Files are on by default.

## Thumbnails

- A component shows its `thumbnail.png`, or `thumbnail.jpg` when there is no PNG.
- A plain file shows `<stem>_thumbnail.png` (else `.jpg`) from the same folder when there is one:
  `rock.usdc` takes `rock_thumbnail.png`.
- Anything else shows a placeholder for its type (USD, USDZ or component). Thumbnails are never
  rendered for plain files, since that would load their payloads. To give a component a
  thumbnail, use USDComponentOutput's Write Thumbnail.
- An image that cannot be read shows a "broken" placeholder, and the reason is in the item's
  tooltip.

Images load in the background, and only for the items in view; items scrolled away before their
image arrives are dropped from the queue. Large images are decoded at the thumbnail's size. A
republished thumbnail is picked up at the next scan of its library folder. Changes below a
folder's top level are not watched, so press Refresh (F5) to see one there (see Refresh).

## Views and filters

- The grid shows the thumbnail, name, star and tags. The size slider runs from 48 to 512 px.
- List View shows a small thumbnail, name, kind, tags, path relative to its folder and modified
  date.
- The view mode, size, folder and kinds are remembered between sessions.
- Search takes words separated by spaces; an asset is listed when every word is found, in any
  case, in its name, its path or its tags.
- Starred lists only starred assets.
- Tags lists the assets that carry every checked tag; its entries are the tags found in the listed libraries.
- Kind and the folder list are as above.

When the panel is narrow, the star, tag, kind, folder and view settings fold into one Filters
menu. The panel is usable down to 320x240.

## Stars and tags

An asset has a star and any number of tags. Click the star on an item, or use the context menu
or Ctrl+B, to star or unstar the selection. Edit Tags in the context menu opens a dialog that
lists the existing tags with checkboxes (partly checked when only some of the selected assets
carry one) and takes new tags typed with spaces or commas.

Both are stored in a file at the top of each library folder, `natron-gallery.json`, so they
travel with the library and can be shared or kept under version control. Nothing is written into
USD files.

```json
{
  "format": 1,
  "assets": {
    "assets/chair/chair.usd": { "star": true, "tags": ["furniture", "wood"] },
    "sets/rock.usdc": { "tags": ["outdoor"] }
  }
}
```

- Keys are `/`-separated paths relative to the library folder: the top file of a component, or
  the plain file itself.
- `star` is a boolean and may be left out; `tags` is a list of words.
- An edit re-reads the file, changes only the assets being edited and saves it in one atomic
  write, so two people tagging different assets at once do not undo each other. Keys the gallery
  does not know are kept. Entries for assets that no longer exist are kept too, in case the
  asset comes back.
- A library folder that cannot be written to refuses edits with a message; nothing is kept
  elsewhere.
- A file that is not valid JSON, or has an unknown `format`, is reported in the status line.
  That folder's tags and stars cannot be edited, and the file is never overwritten.

## Creating nodes

Each asset becomes one USDReference. The node keeps its class-based name (USDReference1,
USDReference2, ...) and shows the asset's name in its label under that name. Its prim path is
set to `/<asset>` (made into a valid prim name, numbered when another node already uses it), so the
scene reads `/chair` whatever the node is called.

- **Drag** assets onto a node graph. The nodes are placed, unconnected, at the cursor, offset
  sideways when several are dropped, and the whole drop is one undo step. A drop over a group's
  graph creates the nodes inside the group. A drop anywhere that is not a node graph, including
  the gallery itself, creates nothing.
- **Double-click**, Enter, or Create USDReference in the context menu creates the nodes in the
  active node graph. Each one is connected to the node that was selected before, side by side;
  they are not chained. The new nodes are selected afterwards.
- Dragging also offers the assets' paths as plain file URLs, so other applications can take them.

The node's File is the asset's absolute path, written through the project's path variables when
one applies: `[Project]/assets/chair/chair.usd` for a saved project, using the longest variable
whose folder holds the asset. A variable only applies when the asset is inside its
folder, so `/show` does not rewrite `/showreel/x.usd`. Symbolic links are resolved on both sides
first, so a project opened through a link to the library's folder still gets `[Project]/…`. With
an unsaved project the path stays absolute.

An asset deleted since the last scan still gets its node, and USDReference reports the missing
file. The next refresh removes the entry.

Other context menu entries: Copy Path (absolute paths, one per line) and Open Containing Folder.

## Refresh

- The library folders and their `natron-gallery.json` files are watched. New top-level entries and
  another person's tag and star edits appear on their own.
- Changes deeper in the tree are not watched, because watching every subfolder of a large
  library would exhaust the system's file watches. Press Refresh or F5 to rescan; unchanged
  entries are kept and only differences are applied.
- The panel rescans when it is shown again, and does not scan while it is hidden.
- Changing the library folders cancels a scan in progress and starts a new one. A change seen on
  disk during a scan waits for that scan to end, then rescans only the folder that changed.
- Scans run on a worker thread and hand over their results in batches, so the interface stays
  responsive while a large library fills in. The status line reads "Scanning…" until it is done.
