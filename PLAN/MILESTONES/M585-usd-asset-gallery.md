# M585 - USD Asset Gallery

A dockable panel that browses USD assets in one or more library folders. It shows the component folders M586 - USD Component Builder publishes, using their `thumbnail.png`, alongside plain `.usd`/`.usda`/`.usdc`/`.usdz` files. It offers grid and list views, a size slider, search, tags and stars. Dragging an asset into the node graph, or double-clicking it, creates a `USDReference` whose File points at it. The scan is filesystem-only and runs on a worker thread. Thumbnails load lazily on a thread pool, and only for items in view. Tags and stars live in one shareable JSON file at the top of each library folder. The gallery never opens a USD file.

Member of F43 - USD Asset Pipeline: branches off and merges into `feature/f43-usd-asset-pipeline` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E27 - Scene Authoring And Lighting.

## Scope

**In:**
- Gallery roots: a multi-path preference `assetGalleryPaths` "Asset Gallery Paths", modelled on `groupPluginsSearchPath` (`Engine/Settings.cpp:2009`, `:4466`). The panel's Add Folder / Remove Folder buttons edit it; the panel never touches the disk. Duplicate roots (same canonical path) are merged. A root nested inside another root owns its own subtree, and the outer root's scan skips it.
- Background scan: a recursive walk on a worker thread. Entries go to the main thread in batches. A scan is cancelled and restarted when the roots change, and nothing is scanned while the panel is hidden. Refresh does an incremental rescan (diff by path and mtime), and the panel also rescans when it is shown again.
- Recognising assets:
  - **Component:** a directory `D` holding `D/<basename D>.{usd,usda,usdc}`. This matches M586's default Location `assets/<name>/<name>.usd` and its "Folder layout". When several such files exist, the order of preference is usd > usda > usdc.
    - Its thumbnail is `thumbnail.png`, or `thumbnail.jpg` as a fallback.
    - The scan does not descend into a component folder, so `payload.usdc`, `geo.usdc`, `mtl.usdc`, `extra.usdc`, `_layerN` and `textures/` are never listed.
    - The exception is `variants/<name>_<variant>.usd`, which is recorded as the component's variant layers.
  - **Plain file:** any other USD file. A `<stem>_layer<N>.<ext>` file is hidden when `<stem>.<ext>` sits beside it (USDWrite's sidecar layers).
- Thumbnails:
  - Components use their thumbnail file.
  - Plain files use a `<stem>_thumbnail.{png,jpg}` beside them when one exists, else a placeholder for their type (USD / USDZ).
  - A thumbnail that cannot be read shows a "broken" placeholder, with the reason in the tooltip.
  - Images are decoded off the main thread with `QImageReader::setScaledSize` at a size bucket at least as large as the icon size. Only visible items are requested, and requests for items scrolled away are dropped.
  - The cache is an LRU with a byte budget keyed on (path, mtime, bucket), so a republished thumbnail reloads.
- Views:
  - A grid (thumbnail, name, star, tag line) and a list (small thumbnail, name, type, tags, relative path, modified date), switched from the toolbar.
  - A size slider from 48 to 512 px (default 128) for the grid.
  - View mode, size, root filter and kind filter persist in `QSettings`, as in `Gui/SequenceFileDialog.cpp:620`.
- Search and filters:
  - A search field: words separated by spaces, all of which must match, case-insensitive, against the name, relative path and tags.
  - A "Starred" toggle.
  - A Tags menu with checkable tags, matching all checked tags.
  - A Kind menu (Components / Files / Variant Layers).
  - A root selector (All, or one root).
- Tags and stars:
  - The star is a boolean favourite shown on the item.
  - Tags are free words, edited for the selection in a small dialog listing existing tags with checkboxes.
  - Both are stored in `<root>/natron-gallery.json`: `{"format": 1, "assets": {"<path relative to root>": {"star": true, "tags": ["wood"]}}}`. Keys are `/`-separated paths to the component's top file or the plain file.
  - A write re-reads the file and applies only the change, then saves atomically (`QSaveFile`). Unknown keys are preserved.
  - Nothing is written into USD files.
- Creating nodes:
  - **Drag:** the drag carries a custom MIME type (pattern of `SceneGraphModel::primPathsMimeType()`, used at `Gui/KnobGuiString.cpp:382`) plus `text/uri-list`. `Gui::dragEnterEvent`/`dragMoveEvent`/`dropEvent` (`Gui/Gui50.cpp:1235-1377`) check for the gallery type first. The drop lands in the graph under the cursor (`isNodeGraphChild`), at the drop position.
  - **Double-click, Enter or the context menu "Create USDReference":** creates the node in the active graph with auto-connect.
  - **Each asset** gets one `USDReference` (`PLUGINID_NATRON_USDREFERENCE`):
    - File (`kUSDReferenceParamFile`) is set through `Project::simplifyPath` (`Engine/Project.h:651`). That spells it through `[Project]` or the longest matching project path, and leaves it absolute when none applies (for example, an unsaved project).
    - The node is named after the asset, made into a valid identifier. Its default prim path follows the node name (`getSceneNodeDefaultPrimPath`, `Engine/Nodes/Scene/SceneNodeKnobs.h:107`), giving `/<asset>`.
    - Several assets become one undo step (`UndoStepGuard`, `Engine/UndoRecorder.h:151`) and are offset sideways like `Gui::handleOpenFilesFromUrls`.
- Variant layers: when the Kind menu shows Variant Layers, a component's `variants/*.usd` files appear as their own entries, "`<name>` · `<variant>`", with the component's thumbnail and a badge. Dropping one references that file.
- Watching for changes: a `QFileSystemWatcher` (as in `Engine/FileSystemModel.cpp:676`) watches only the root directories and their sidecar files. A teammate's tag edits and new top-level folders appear on their own; deeper changes need Refresh (F5).
- Errors are reported in a status line, with the details in its tooltip:
  - a root that is missing or unreadable;
  - subfolders that could not be read, counted;
  - a malformed sidecar: that root's tags and stars become read-only, and the file is never overwritten;
  - a read-only root: tag and star edits are refused with a message.
- Registration:
  - A singleton panel `AssetGalleryPanel` (script name `assetGallery`, label "Asset Gallery"), created hidden and registered with `registerTab`, like `createGeoSpreadsheetPanelGui` (`Gui/GuiPrivate.cpp:468`).
  - A pane menu entry "Asset Gallery here", next to "Geometry Spreadsheet here" (`Gui/TabWidget.cpp:452`).
  - Widgets have object names, and the panel mirrors its state into `natronAssetGallery*` properties for scripts, as `GeoSpreadsheetPanel` does.
- Layout: usable down to 320×240 within a 1920x1080 screen. The toolbar is one row that collapses its filters into a menu when the panel is narrow.
- A user doc `docs/asset-gallery.md` (roots, recognition rules, sidecar format, drop behaviour), linked from the "Folder layout" section of `USDComponentOutput.md`.

**Out:**
- Reading variant sets out of USD, or variant menus in the gallery. Variants are chosen after the drop with USDVariant (M586 user decision). The gallery opens no USD file.
- Generated thumbnails for plain files (rendering them would load payloads in the background). Use USDComponentOutput's Write Thumbnail instead.
- Per-variant thumbnails (M586 Out); colours, labels, creation-date filters, an asset database, adding single files outside a root.
- A per-user overlay for read-only roots; tags following an asset when it is moved or renamed outside the gallery.
- Roots spelled with project paths or environment variables (roots are absolute or `~`); refreshing on M586 publishes; watching every subfolder.
- Dropping into a Paint-Instances-style prototype list (no such node).

**Edge cases:**
- No roots: an empty-state hint with an Add Folder button.
- Symlinked folders are followed; a set of canonical paths visited stops loops.
- Hidden folders (`.git`, `.thumbnails`) are skipped.
- A component whose top file is not named after its folder (a Location changed by the user) is not recognised; its files list as plain files. The docs say so.
- Thousands of assets: insertion is batched (`beginInsertRows` per batch) and filtering goes through `QSortFilterProxyModel`. Nothing is capped; only the thumbnail cache has a memory budget.
- A cancelled scan returns before visiting the remaining entries, and its partial results are discarded.
- A malformed or truncated thumbnail shows the broken placeholder; an image larger than 8k is decoded off-thread at the scaled size.
- An asset deleted between scan and drop: the node is still created, and USDReference shows its missing-file error. The next Refresh removes the entry.
- Sidecar entries for assets that are missing are kept, in case the asset comes back.
- Two writers of one sidecar: each re-reads and applies only its own change, so the last writer wins per field.
- A drop over a group's graph creates the node inside the group. A drop outside any graph uses the top-level graph, as in the existing file drop.
- Non-ASCII paths go through `QString`/UTF-8 throughout.

**Assumptions:**
- `kCreateNodeArgsPropNodeInitialName` collisions get a numeric suffix (unique names).
- USDReference's Source defaults to File, so setting File's default is enough.
- Drops over the node graph reach `Gui::dropEvent`, because `Gui/NodeGraph.cpp:226` refuses drops and `Gui/Gui.cpp:101` accepts them.
- GUI scripts can set the `assetGalleryPaths` preference through the Python settings object.

## Phase 585.1: Library scan and sidecar

- [x] M585.P1.T1 — Filesystem scanner for gallery roots
  - files: `Engine/AssetGalleryScan.{h,cpp}` (new; the top-level Engine glob picks them up), `Tests/AssetGalleryScan_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: `AssetGalleryScan::scanRoot(root, skipRoots, const std::atomic<bool>& cancelled, batchCallback) → ScanReport{errors}`. Each `AssetEntry` holds `{root, relPath, kind Component|File|VariantLayer, name, thumbnailPath, componentRelPath, mtime, size}`. Implement the recognition rules, symlink loop guard, hidden-folder skip, `_layerN` hiding, nested-root skip and canonical dedupe (`canonicalRoots(list)`) exactly as in Scope. No USD and no Qt GUI.
  - verify: `AssetGalleryScan_Test`:
    - `ComponentFolderListedOnceWithThumbnail` (fixture tree laid out as `USDComponentOutput.md` "Folder layout");
    - `PartFilesAndTexturesNotListed`;
    - `VariantLayersRecorded`;
    - `PlainFilesAllExtensions`;
    - `SidecarLayerFilesHidden`;
    - `NestedRootSkipped`;
    - `SymlinkLoopTerminates`;
    - `UnreadableSubfolderReported`;
    - `CancelStopsEarly` (callback count well below the 5000-folder total).
  - size: M
- [x] M585.P1.T2 — Shareable tags and stars sidecar
  - files: `Engine/AssetGallerySidecar.{h,cpp}` (new), `Tests/AssetGallerySidecar_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: `AssetGallerySidecar::load(root) → {map relPath → {star, tags}, error}`. `apply(root, Edit{relPaths, setStar?, addTags, removeTags}, &error)` re-reads the file, applies only the edit, keeps unknown keys and entries, and writes `natron-gallery.json` with `QSaveFile` and `QJsonDocument`. A malformed file or an unknown `format` refuses to write. A read-only root returns an error. Tags are trimmed, without duplicates, and sorted.
  - verify: `AssetGallerySidecar_Test`:
    - `RoundTripStarsAndTags`;
    - `ApplyMergesConcurrentEdit` (the file changes between load and apply);
    - `UnknownKeysPreserved`;
    - `MalformedFileNeverOverwritten`;
    - `ReadOnlyRootRefused`;
    - `MissingAssetEntriesKept`.
  - size: M
- [x] M585.P1.T3 — Asset Gallery Paths preference
  - files: `Engine/Settings.{h,cpp}`, `Tests/AssetGallerySettings_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: Add the multi-path `KnobPath` `assetGalleryPaths` "Asset Gallery Paths" on the Projects page. Add `getAssetGalleryPaths`, `appendAssetGalleryPath` and `removeAssetGalleryPath`, persisted like `appendPythonGroupsPath` (`Engine/Settings.cpp:4466-4475`). The panel listens to `settingChanged(KnobI*)`.
  - verify: `AssetGallerySettings_Test`: `AppendRemoveRoundTrip`, `DuplicateRootNotAppended`, `SettingChangedEmitted`.
  - size: M

## Phase 585.2: Model and panel

- [x] M585.P2.T1 — Gallery model and filter proxy
  - files: `Gui/AssetGalleryModel.{h,cpp}` (new), `Tests/AssetGalleryModel_Test.cpp`, `Tests/CMakeLists.txt` (`GuiTests_SOURCES`)
  - approach:
    - A `QAbstractListModel` over `AssetEntry` plus sidecar state. Roles: name, kind, relPath, absPath, tags, star, thumbnailPath, mtime, rootIndex.
    - `addBatch`; `applyRescan(diff)` (insert, remove or change by path and mtime); `setSidecar(root, data)`.
    - `mimeData()` carries `assetsMimeType()` (absolute paths, one per line) plus URLs.
    - `AssetGalleryFilter` (`QSortFilterProxyModel`): search words (AND across name, path and tags), starred only, required tags, kind set, root; sorted by name with case folding.
  - verify: `AssetGalleryModel_Test`:
    - `BatchesInsertIncrementally`;
    - `RescanDiffKeepsUnchangedRows`;
    - `SearchMatchesNamePathAndTags`;
    - `StarredAndTagFiltersCombine`;
    - `VariantLayersHiddenUnlessKindShown`;
    - `MimeDataRoundTrip`;
    - `TenThousandEntriesFilterUnderABudgetOfRowsTouched` (count `filterAcceptsRow` calls; no timing).
  - size: M
- [x] M585.P2.T2 — Background scan controller and root watcher
  - files: `Gui/AssetGalleryScanner.{h,cpp}` (new), `Tests/AssetGalleryScanner_Test.cpp`, `Tests/CMakeLists.txt` (`GuiTests_SOURCES`)
  - approach:
    - Workers: a `std::thread` with an atomic cancel, as in `Gui/GeoSpreadsheetPanel.cpp:468`. It calls `AssetGalleryScan::scanRoot` per root and posts batches (about 200 entries or 50 ms) to the model with queued `QMetaObject::invokeMethod`.
    - Lifecycle: `setRoots` cancels, joins off the main thread and restarts. `refresh()` rescans and diffs. `setActive(false)` cancels and stops watching.
    - Watching: a `QFileSystemWatcher` on the roots and the `natron-gallery.json` files triggers a rescan or a sidecar reload.
  - verify: `AssetGalleryScanner_Test` (spinning the event loop until a done signal):
    - `ScanFillsModel`;
    - `RootChangeCancelsAndRestarts`;
    - `RefreshPicksUpAddedAndRemovedFolders`;
    - `SidecarEditByAnotherWriterReloads`;
    - `InactiveScansNothing`.
  - size: M
- [x] M585.P2.T3 — Asset Gallery panel, registration and first GUI checks
  - files: `Gui/AssetGalleryPanel.{h,cpp}` (new), `Gui/GuiPrivate.{h,cpp}`, `Gui/Gui.h`, `Gui/Gui40.cpp`, `Gui/Gui05.cpp`, `Gui/TabWidget.{h,cpp}`, `Gui/GuiFwd.h`, `Tests/gui/m585_asset_gallery.py` (new, shaped like `m586_component_builder.py`)
  - approach:
    - A `QWidget` + `PanelWidget` created hidden and registered like `createGeoSpreadsheetPanelGui`, with the pane-menu slot `moveAssetGalleryHere`.
    - Toolbar: root selector, Add Folder…, Remove Folder, Refresh, search, Starred toggle, Tags menu, Kind menu, grid/list toggle and size slider. Filters collapse into a menu when the panel is narrow.
    - A `QListView` (IconMode or ListMode) over the proxy, an empty-state hint and a status line with errors in its tooltip.
    - Scanning starts on the first `showEvent`. View state persists in QSettings.
    - Object names `assetGallery*`; properties `natronAssetGalleryCount`, `natronAssetGalleryBusy`, `natronAssetGalleryErrors`.
  - verify: `m585_asset_gallery.py` under `--gui` at 1920x1080:
    - setting the roots to a fixture library (two hand-written components laid out per "Folder layout", including `variants/`, plus plain usda/usdc/usdz files and an unreadable folder) lists the expected names;
    - search and the Starred/Kind filters narrow the list;
    - the status line reports the unreadable folder;
    - the panel fits at 320×240;
    - one screenshot per check.
  - size: L
- [x] M585.P2.T4 — Grid and list item delegate
  - files: `Gui/AssetGalleryDelegate.{h,cpp}` (new), `Gui/AssetGalleryPanel.cpp`, `Tests/gui/m585_asset_gallery.py`
  - approach:
    - Grid cell: decoration, elided name, star outline or filled in the top right, a tag line, and a badge for variant layers.
    - List row: icon, name, kind, tags, relative path and modified date.
    - Cell size follows the slider (48–512, default 128); the tooltip gives the full path, kind, size, modified date and tags.
  - verify: `m585_asset_gallery.py`: grid at 48, 128 and 512 px and list mode screenshot; names elide without overlap; the tooltip shows the path.
  - size: M

## Phase 585.3: Thumbnails

- [x] M585.P3.T1 — Lazy thumbnail loader with placeholders
  - files: `Gui/AssetGalleryThumbnails.{h,cpp}` (new), `Gui/AssetGalleryModel.cpp`, `Gui/Resources/Images/assetGallery*.png` (placeholders: USD, USDZ, component, broken), `Tests/AssetGalleryThumbnails_Test.cpp`, `Tests/CMakeLists.txt` (`GuiTests_SOURCES`)
  - approach:
    - Requests: `data(DecorationRole)` requests (path, mtime, bucket) and returns a placeholder until the image arrives.
    - Decoding: a private `QThreadPool` decodes with `QImageReader::setScaledSize` (aspect kept) and posts the result back to the model's row (`dataChanged`).
    - Cancellation: a generation counter that bumps on scroll or resize drops stale jobs.
    - Cache: an LRU byte budget that evicts least-recently-shown entries first.
    - Failures: a read error yields the broken placeholder with its reason.
    - Plain files use `<stem>_thumbnail.{png,jpg}` when present (recorded by the scanner).
  - verify: `AssetGalleryThumbnails_Test`:
    - `DecodesScaledToBucket`;
    - `BrokenPngGivesBrokenStateAndReason`;
    - `MtimeChangeReloads`;
    - `StaleGenerationDropped`;
    - `BudgetEvictsLeastRecent`;
    - `PlainFileUsesSiblingThumbnailElsePlaceholder`.
  - size: M

## Phase 585.4: Tags and stars

- [x] M585.P4.T1 — Star toggle, tag editor and sidecar writes
  - files: `Gui/AssetGalleryPanel.cpp`, `Gui/AssetGalleryTagDialog.{h,cpp}` (new), `Gui/AssetGalleryDelegate.cpp`, `Tests/gui/m585_asset_gallery.py`
  - approach:
    - Stars: clicking the star overlay, the context menu entry "Star"/"Unstar", or `Ctrl+B` toggles the star on the selection.
    - Tags: "Edit Tags…" opens a dialog with a word field and checkboxes over the existing tags, showing a partial state for mixed selections.
    - Writes: all edits go through `AssetGallerySidecar::apply` per root, then refresh the model state. A refused write (read-only root or malformed file) shows the error and changes nothing.
    - The Tags menu is rebuilt from the tags in use.
  - verify: `m585_asset_gallery.py`:
    - starring and tagging two assets writes `natron-gallery.json` with the expected content;
    - the Starred and Tags filters show them;
    - an edit to the file from outside appears without Refresh;
    - a read-only fixture root refuses with a message.
  - size: M

## Phase 585.5: Into the graph

- [x] M585.P5.T1 — Create USDReference nodes from asset paths
  - files: `Gui/AssetGalleryCreate.{h,cpp}` (new), `Engine/AssetGalleryScan.{h,cpp}` (`fileKnobValue`, `nodeNameForAsset`), `Tests/AssetGalleryScan_Test.cpp`
  - approach:
    - Pure helpers: `fileKnobValue(project, absPath)` copies the path and runs `Project::simplifyPath`; `nodeNameForAsset(name)` returns a valid Python identifier.
    - `AssetGalleryCreate::createReferences(gui, paths, graph, scenePos | none)`:
      - wraps everything in an `UndoStepGuard`;
      - builds `CreateNodeArgs(PLUGINID_NATRON_USDREFERENCE, graph->getGroup())` with the initial name and `addParamDefaultValue<std::string>(kUSDReferenceParamFile, …)`;
      - with a position: places the nodes there with auto-connect off, offset sideways like `handleOpenFilesFromUrls`;
      - without a position: auto-connects.
  - verify: `AssetGalleryScan_Test`: `FileKnobValueUsesProjectPath`, `FileKnobValueAbsoluteWithoutProject`, `FileKnobValueLongestPathVariableWins`, `NodeNameForAssetSanitises`.
  - size: M
- [x] M585.P5.T2 — Drag-and-drop, double-click and context menu
  - files: `Gui/Gui50.cpp`, `Gui/AssetGalleryPanel.cpp`, `Tests/gui/m585_asset_gallery.py`
  - approach:
    - The view drags with `DragOnly` using the model's `mimeData`.
    - `Gui::dragEnterEvent`, `dragMoveEvent` and `dropEvent` accept `AssetGalleryModel::assetsMimeType()` before URLs. On a drop they call `createReferences` with the graph under the cursor and its scene position.
    - Double-click, Enter and the context menu entry "Create USDReference" create the nodes in the active graph.
    - The context menu also has "Copy Path" and "Open Containing Folder".
  - verify: `m585_asset_gallery.py`:
    - a synthetic `QDropEvent` carrying a component's mime data over the node graph creates one `USDReference` there, with File `[Project]/…` relative for a saved project and node and prim named after the asset;
    - its scene shows the component's root prim;
    - a two-asset drop is one undo step;
    - a drop of a variant layer references `variants/…`;
    - double-click auto-connects to the selected scene node;
    - one screenshot per check.
  - size: M

## Phase 585.6: Docs and scale

- [x] M585.P6.T1 — User doc and cross-links
  - files: `docs/asset-gallery.md` (new), `Engine/Nodes/Scene/docs/USDComponentOutput.md`, `Gui/AssetGalleryPanel.cpp` (tooltips)
  - approach: Document the roots, the recognition rules (including the folder-name rule and what is hidden), thumbnails and placeholders, the sidecar format with an example, filters, drops and relative paths, and refresh behaviour. Add one sentence and a link in "Folder layout". Tooltips on every toolbar control. Never mention other applications.
  - verify: the doc's rules match `AssetGalleryScan_Test` names; a `rg -i 'houdini|nuke|solaris'` over the new files finds nothing.
  - size: M
- [x] M585.P6.T2 — Large-library responsiveness check
  - files: `Tests/gui/m585_asset_gallery.py`
  - approach:
    - Generate 5000 component folders (tiny usda plus a 64 px PNG) under `$NATRON_GUI_TEST_OUT`.
    - Set the roots, and while the scan runs check that a 50 ms `QTimer` keeps firing (no stall longer than 500 ms) and that rows arrive in batches.
    - Scroll to the end and check that thumbnails load for visible rows only (thumbnail request count stays near the visible count).
    - Change the roots mid-scan and check that the busy flag clears and the new root lists.
  - verify: passes under `--gui`; screenshots of the full grid and the scrolled end.
  - size: M

**Verification gate:**
- Full ctest green, including `AssetGalleryScan`, `AssetGallerySidecar`, `AssetGallerySettings`, `AssetGalleryModel`, `AssetGalleryScanner` and `AssetGalleryThumbnails`.
- `Tests/gui/m585_asset_gallery.py` passes in the remote `--gui` gate at 1920x1080.
- Screenshots are shared, and the user OKs them at F43 - USD Asset Pipeline's UAT.

## Decisions

- 2026-12-06 — **Go-ahead via F43 (user):** the user asked to pick up all of F43 - USD Asset Pipeline (recorded in M586's Decisions). M586 - USD Component Builder is merged into the Feature branch.
- 2026-12-07 — **Elaborated at claim (opus consultant):** a filesystem scanner in Engine, a model, scan controller and panel in Gui, lazy thumbnails, a JSON sidecar, and drops through `Gui::dropEvent` into `USDReference`.
- 2026-12-07 — **Component recognition by folder name and thumbnail (planner):** a folder holding `<folder>.usd(a|c)` is a component, matching M586's default Location and the reference structure. The gallery never opens USD: opening every top file to check `kind` costs too much on large libraries. Renamed Locations then list as plain files.
- 2026-12-07 — **Placeholders, not generated thumbnails, for plain files (planner):** rendering thousands of files in the background would load payloads without user action and compete with renders. A sibling `<stem>_thumbnail.{png,jpg}` is used when present, and Write Thumbnail on USDComponentOutput covers components.
- 2026-12-07 — **Sidecar `<root>/natron-gallery.json`, one per root, holding tags and a boolean star (planner):** it travels with the library and can be shared or versioned. JSON goes through Qt with no new dependency. Writes merge per edit and are atomic. Read-only roots refuse edits rather than keeping a hidden per-user copy.
- 2026-12-07 — **Variant sets out, variant layer files in (planner):** reading variant sets needs the payload layers opened, and variants are chosen after the drop with USDVariant (M586 user decision). M586's `variants/` files are listed for free by the scan.
- 2026-12-07 — **Refresh: root and sidecar watcher, rescan on show, manual Refresh (planner):** watching every subfolder of a large library exhausts inotify watches. Root-level changes and teammates' tags arrive by themselves, and deeper changes need F5.
- 2026-12-07 — **Roots in Preferences (planner):** roots are an app-wide multi-path knob like the PyPlugs search path, so every project sees the same libraries. Project-relative roots are out.
- 2026-12-07 — **Drop semantics (planner):** one USDReference per asset, named after it so its default prim is `/<asset>`. File goes through `Project::simplifyPath`, so a project path is used when one applies. A drop places nodes unconnected at the cursor; double-click auto-connects. A multi-asset drop is one undo step.
- 2026-12-07 — P3 (implementer): placeholders are drawn in code (no PNG assets); open follow-ups for review: a plain file's sibling thumbnail is keyed on the asset's mtime, and Qt's default 256 MB image-allocation limit may report >8k thumbnails as broken (Scope wants them decoded at the scaled size).
- 2026-12-07 — Large thumbnails (PM): images beyond Qt's process-wide allocation limit decode through OpenImageIO in bands at the thumbnail size; the global limit is never changed and nothing is capped.
- 2026-12-07 — P5 (implementer): `fileKnobValue` only substitutes a project path variable whose folder actually contains the asset (plain `simplifyPath` matched raw text: `/show` turned `/showreel/x.usd` into `[Project]reel/x.usd`).
- 2026-12-07 — Gallery drags dropped outside a node graph (including back onto the gallery) create nothing (PM); this narrows the Scope edge case "a drop outside any graph uses the top-level graph", which still applies to plain files dropped from outside Natron.
- 2026-12-07 — Double-click auto-connect uses Natron's own auto-connect rule (PM): the gallery requests auto-connect exactly like the Nodes menu; which input receives the selected node is the node's rule. On this branch USDReference takes it on Source (first input labelled "Source"); F19 - Particles' declared main inputs (M821) make it Scene once both Features land. The GUI check compares with a menu-created USDReference instead of hard-coding the input.
- 2026-12-07 — Gate green: run 47932218950 (ctest + M586/nodes-menu GUI) and GUI-only run 47942356745 (m585_asset_gallery 134/134) on e5f4a0108d's test fixes. Merge-of-main fallout fixed here: M586 component tests share one GeoToUSD pathPrefix; nodes-menu check expects VDB.
- 2026-12-07 — Review round 1 (Claude, Codex out of quota): 19 findings, all fixed (b3c735783c, 629675dc32); gate run 47955123020 green (ctest; GUI gallery 140/140, M586 324/324, nodes menu). Multi-asset create: the first node auto-connects like a toolbar node (taking over the selected node's outputs), the rest sit beside it taking the same selected node on their own input.
