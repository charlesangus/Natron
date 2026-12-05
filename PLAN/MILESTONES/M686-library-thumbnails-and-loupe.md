# M686 - Library Thumbnails And Loupe

Member of F45 - Photo Library. Two things: (1) rendered thumbnails — once an image has a take, its tile shows the take rendered through its graph, made in the background and cached in the catalog (user: embedded until edited, then rendered); (2) loupe and compare — selecting a tile shows it full size in the main Viewer without touching the open project, and two selected tiles use the Viewer's A/B wipe (user).

Code: the file dialog's hidden preview viewer (`Gui/SequenceFileDialog.h`: `createViewerPreviewNode` ~543, `attachPreview` ~551) is the model for showing something in a Viewer outside the user's graph; A/B and wipe on `Gui/ViewerTab.h` (`setInputA` ~450, `setInputB` ~452, `commitWipeControls` ~168). In-process rendering of a project: `AppInstance::startWritersRendering` (`Engine/AppInstance.h` ~418) and the render-in-process variant documented below it. Output node: M683 - Render Output Node; takes: M684 - Versioned Photo Takes; panel: M685 - Library Panel Grid And Culling.

## Scope

**In:**
- Background, low-priority rendered thumbnails for images and takes that have a take, cached in the catalog's `thumbnails` table, keyed by the take file's content hash.
- The loupe: the selected image or take in the main Viewer at full resolution.
- Compare: exactly two selected tiles → A/B wipe in the Viewer.

**Out:**
- A loupe inside the panel (user: drive the main Viewer).

**Edge cases:**
- Which output renders for a thumbnail: the RenderOutput whose purpose is `thumbnail` if one exists, else the first RenderOutput by name, else the take's first Viewer input.
- A take that fails to render keeps its embedded thumbnail with an error badge and the error in the tooltip.
- The user's open project is never modified or re-rendered by the loupe; closing the loupe (Esc or selecting nothing) restores the Viewer's previous inputs.

## Phase 686.1: Rendered thumbnails

- [x] M686.P1.T1 — Render and cache take thumbnails in the background
  - files: Engine/Photo/PhotoThumbnailRenderer.h, Engine/Photo/PhotoThumbnailRenderer.cpp (new), Engine/CMakeLists.txt, Gui/PhotoLibraryModel.cpp, Tests/PhotoThumbnailRenderer_Test.cpp (new)
  - approach: A queue that loads a take file into a separate in-process project instance, finds the thumbnail output (Edge cases), renders it once at 512 px long edge with abort support, stores the result in `thumbnails` under the take file's hash, and notifies the model. One render at a time at low priority; it pauses while the user's viewer is rendering and cancels quickly when the catalog closes. Takes saved by M684 invalidate their key.
  - verify: gtest: a take with a Grade that halves exposure renders a thumbnail darker than the embedded one; re-saving the take re-renders; an unchanged take is not re-rendered across catalog reopen.
  - size: L

## Phase 686.2: Loupe and compare

- [x] M686.P2.T1 — Show the selected tile in the main Viewer
  - files: Gui/PhotoLibraryPanel.cpp, Gui/PhotoLoupe.h, Gui/PhotoLoupe.cpp (new), Gui/ViewerTab.h, Gui/ViewerTab.cpp only if a hook is missing
  - approach: Keep one hidden preview container (like SequenceFileDialog's preview node) that the active Viewer is temporarily attached to: for an image without takes, a Read on the file; for a take, its graph imported into a hidden group and its thumbnail output connected. Selection changes swap the container's content; Esc or clearing the selection restores the Viewer's previous inputs. Arrow keys in the panel step through images while the loupe is shown.
  - verify: GUI script under Xvfb: select a tile → the Viewer shows the image at its full size; Esc → the Viewer shows the project's previous input; the project's node list is unchanged throughout.
  - size: L
- [x] M686.P2.T2 — Compare two tiles with the A/B wipe
  - files: Gui/PhotoLoupe.cpp, Gui/PhotoLibraryPanel.cpp
  - approach: With exactly two tiles selected, fill two preview containers and set them as the Viewer's A and B with the wipe on; a third selection returns to single loupe.
  - verify: GUI script: select two tiles → Viewer A and B inputs are the two containers and wipe is enabled.
  - size: M

**Verification gate:** PhotoThumbnailRenderer_Test passes in ctest; the loupe and compare GUI scripts pass under Xvfb (remote gate with `--gui`); the UI stays responsive during background thumbnail rendering (a GUI script scrolls the grid while 200 thumbnails render, no frame over 100 ms recorded); screenshots collected for the F45 - Photo Library UAT; PR CI green against the F45 branch.

## Decisions

- 2026-11-30 — Embedded previews until edited, then rendered; loupe and compare drive the main Viewer (user).
- 2026-12-04 — Take thumbnails render in a hidden NatronRenderer child process, not in-process: loading and tearing down a take must run on the GUI thread and stalled it up to 1.9 s. The child starts only when thumbnails are queued and exits when idle or when the catalog closes; the Library costs no resources or performance unless it is in use (user).
- 2026-12-04 — All tasks done at 4ce2f29449; gate g8 green (run 47448489877): ctest, photo_library_loupe.py 75/75, photo_library_thumbnail_responsiveness.py 420/420 (66 thumbnails rendered during an 8 s scroll, worst frame 20 ms, p95 15.6 ms), panel 46/46, culling 40/40. The Library docks in the node graph's pane so the loupe's Viewer stays visible; the loupe's Read draws black outside the image.
- 2026-12-04 — Review closed after two Codex rounds (round 1: 11 findings, 9 fixed, 2 declined — Viewer display settings stay the user's, synchronous take load in the loupe; round 2: 6 fixed) plus an independent Opus pass (17 fixed; declined applying the take's project format in the loupe, since it would change the user's project format). Gate r2a green at 16f1a172fa (run 47471107824): ctest, loupe 100/100, responsiveness 420/420 (61 thumbnails during an 8 s scroll, worst frame 29 ms), panel 46/46, culling 40/40.
- 2026-12-05 — Merged into feature/f45-photo-library as 2462285930 (PR #537, PR CI 47474943231 green). Known limitation for the F45 UAT: the loupe shows a take in the open project's format, not the take's own.
