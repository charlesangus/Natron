# M689 - Photo Batch Export Presets

Member of F45 - Photo Library. Export the selected images' latest takes through presets, in the background (user, 2026-11-30). A preset picks which RenderOutput purposes to render and fills the output settings the nodes leave unset (M683 - Render Output Node); images without a take render through the default template (M684 - Versioned Photo Takes).

Code: `RenderOutputAttach` (M683); render through `AppInstance::startWritersRendering` / `saveForRenderProcess` (`Engine/AppInstance.h` ~418, `Engine/Project.h` ~234), each export a background render process like other batch renders (see M601 - Every Render A Scheduler Task).

## Scope

**In:**
- Presets: name, purposes (or all), file type, resize, colourspace, bit depth, quality, destination folder template (e.g. `{imageFolder}/export/{purpose}` or an absolute path), file name template, conflict policy (overwrite / skip / unique name). Stored as JSON in the user config folder; a few built-ins (Web JPEG 2048, Full TIFF 16-bit).
- An Export dialog from the panel's selection, and an export queue with progress, cancel and a per-image error list.

**Out:**
- Uploading anywhere (web services).

**Edge cases:**
- An image with no take exports through the default template's RenderOutput.
- A take with no RenderOutput for any chosen purpose is reported and skipped.
- Selection includes missing images: skipped and listed.

## Phase 689.1: Engine

- [x] M689.P1.T1 — Export presets and the export job
  - files: Engine/Photo/PhotoExport.h, Engine/Photo/PhotoExport.cpp (new), Engine/CMakeLists.txt, Tests/PhotoExport_Test.cpp (new)
  - approach: `ExportPreset` with JSON load/save and built-ins; `PhotoExportJob(images/takes, preset)` that, per item, writes a temporary copy of the latest take (or a default-template take in a temp folder), calls `attachOutputs` with the preset's purposes and overrides, and renders it as a background render process, at most N at once (N from the render settings). Progress, cancel and errors per item.
  - verify: gtest: three synthetic images, two with takes carrying `web` and `print` outputs, exported with "all purposes" → the expected files with the right formats, sizes and names; conflict policies behave; cancel stops pending items.
  - size: L

## Phase 689.2: UI

- [x] M689.P2.T1 — Export dialog and queue panel
  - files: Gui/PhotoExportDialog.h, Gui/PhotoExportDialog.cpp, Gui/PhotoLibraryPanel.cpp, Gui/CMakeLists.txt
  - approach: Export… in the panel's context menu and toolbar opens a dialog to pick and edit presets (save as new preset), shows how many outputs will be written, and starts the job; progress shows in the panel with cancel and an error list.
  - verify: GUI script under Xvfb: export two tiles with the Web JPEG preset → two JPEGs at 2048 px long edge in the destination.
  - size: M

**Verification gate:** PhotoExport_Test passes in ctest; the export GUI script passes under Xvfb (remote gate with `--gui`); screenshots collected for the F45 - Photo Library UAT; PR CI green against the F45 branch.

## Decisions

- 2026-12-06 — **Choices where the spec is silent (implementer; confirm at F45 UAT):** parallel exports use the render setting if set, else a quarter of the cores (1–4); the "thumbnail" purpose exports only when named; an image without a take renders its untagged outputs when none matches; two outputs of one export never share a file name; Export… sits in the File menu, the tile context menu and a bottom-bar button (the panel has no toolbar); the last preset is remembered; the panel is not locked during an export.
- 2026-12-06 — `ProcessHandler` gained `processFailedToStart()` so a render that fails to start marks its export item failed instead of hanging; the per-item error dialog is unchanged. A grouped Write can't render in the background (pre-existing, `-w <scriptName>`), filed to the inbox. Code: 14a7b25d24.
- 2026-12-06 — Review closed after 2 rounds (r1 9 fixed, r2 5 fixed: failed starts report through the queued retire with no nested modal). Gate g4 fully green on 692f708f77. User approved the dialog and queue screenshots as is (the Bit Depth menu shows raw values like "8i"; left for the F45 UAT). Merge on green PR CI.
