# M1086 - Fresh File Stamps For New Readers

`FileStampRegistry` records a file's identity (mtime, size, inode) the first time any node reads it and keeps it until a Reload, for the life of the process. A new Read on a file that was rewritten since an earlier node read it, even a node since deleted or in a project since closed, fails with "changed on disk since it was loaded, Reload to read it". This milestone makes a new project behave like a fresh launch and makes a new reader see the file as it is now. Filed by natron-executor-7 on 2026-12-25 from the user's decision to do both fixes.

## Scope

**In:**
- Resetting, closing or opening a project drops the recorded stamps, so its nodes stamp the files afresh.
- A new reader of a path whose recorded stamp no longer matches the disk acts as an implicit Reload of that path, which also refreshes the other nodes on it, as Reload does today.

**Out:**
- Noticing on-disk edits under an existing node. Only a Reload, a new reader or a new project looks at the disk again (user rule: no auto-detection).
- Keys below a ReverseFlowVariableSet: M940 - Read Stamps In Downstream Cache Keys.

**Edge cases:**
- Another project open in the same process reads the same path: the reset leaves that path's stamp alone, or the other project would pick up the edit without being asked. A new reader of it then refreshes both projects, as Reload already does across projects.
- The recorded stamp still matches the disk: nothing is invalidated and no cache is purged. The check costs one stat, or one directory scan for a sequence.
- A path set on an existing node (typed, browsed or set from Python) counts as a new reader of that path. An empty Read is created first and given its file second, so creation alone misses the common case.
- Paste, duplicate and loading a node group count as new readers. Undo and redo do not: they restore a node or a path that was already reading.
- Stamps recorded for paths that vary by context (`KnobFile::_contextPaths`) are dropped by the reset like any other. The new-reader check looks only at the currently resolved path.

**Assumptions:**
- `Project::doResetEnd` is on every reset, close and open-over-existing path. `reset` and `closeProject_blocking` both reach it; loading over an open project was not traced.
- A file rewritten with the same mtime, size and inode stays undetected, as today.

## Phase 1086.1: Project reset

- [x] M1086.P1.T1 — Drop recorded stamps when a project resets
  - files: `Engine/FileStampRegistry.{h,cpp}`, `Engine/Project.cpp` (`doResetEnd`, beside `SceneCaches::releaseIdleQueryStages()`), `Tests/FileStamp_Test.cpp`
  - approach: add `FileStampRegistry::clearExcept(paths)`: under the lock, bump `_generation` (so a stat racing the clear is not kept) and erase every entry and sequence that no path in `paths` covers, judged by `coversSameFiles`. In `doResetEnd`, when not quitting and after the nodes are cleared, call it with the resolved `KnobFile` paths of every other open project (walk them as `KnobFile::reloadNodesReadingFiles` does). First confirm that opening a project over an open one passes here, and add the call where it does not. Update the class comment, which says stamps last until `invalidate()`.
  - verify: gtests: stamp a file, rewrite it, reset the project, and a new Read reads the new pixels; with a second AppInstance reading the same path, its stamp and node hash are unchanged by the reset; a sequence pattern is cleared as a single file is. The first fails with the call removed.
  - size: M

## Phase 1086.2: New readers

- [x] M1086.P2.T1 — Treat a new reader of a changed file as a Reload
  - files: `Engine/KnobFile.{h,cpp}` (beside `reloadFile`, `reloadNodesReadingFiles`), `Engine/FileStampRegistry.{h,cpp}` (a "recorded and stale" query that records nothing when no stamp exists), `Tests/Native/NativeReadReload_Test.cpp`
  - approach: add `KnobFile::refreshStaleStamp()`: resolve the path; if a stamp is recorded for it and the disk no longer matches (for a sequence, its membership or any member's identity), run what `reloadFile()` runs, including `reloadOtherNodesReadingTheseFiles()`. Do nothing otherwise. Call it on the main thread when the file knob's resolved path changes to another non-empty path by user, script or paste, and once when a node carrying a file path is created or pasted. Skip undo, redo and internal creations. No creation flag exists today (`CreateNodeArgs` has only the auto-connect and undo-command properties), so pass the reason explicitly rather than guess from those. Covering `KnobFile` covers Read and the scene and geometry readers.
  - verify: gtests: create a Read, delete it, rewrite the file, create a new Read: it reads the new file with no persistent message; the same when an existing Read's path is changed to the file; a second live Read on the path re-keys and reads the new file; undoing the deletion does not re-stamp; an unchanged file adds no invalidation and purges nothing. `NodeAutoConnectTest.ReloadMovesTheNodeHashButNotTheOutputHashForAChangedFile` and `FileKnobReloadSpec` pass unchanged.
  - size: L

- [x] M1086.P2.T2 — Do the same for a read-back Write
  - files: `Engine/Nodes/IO/NativeWrite.cpp` (the Read Back knob ~1214, `readBackFrame` ~1630, the Reload button ~1226), the Write read-back tests in `Tests/Native`
  - approach: turning Read Back on, or giving a Write with it on another file name, makes it a new reader: run the same stale check on its output path. The Write's own renders already invalidate the stamps of what they write; leave that alone, and never run the check during a render.
  - verify: gtest: a Read reads the file, the file is replaced by one carrying the Write's output hash, then a new Write with Read Back on serves it without a Reload. The existing read-back hash tests pass unchanged.
  - size: M

- [x] M1086.P2.T3 — GUI script for the reported case
  - files: new `Tests/gui/fresh_file_stamps.py` (model on `Tests/gui/file_knob_reload.py`)
  - approach: read a small EXR in the viewer, delete the Read, rewrite the EXR with another colour, create a Read on it and check the displayed pixel and that no error shows. Then rewrite again, reset the project, read once more and check again. Finally rewrite under a live Read and check that nothing changes until Reload.
  - verify: the script passes in the gate, and its first check fails on main.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests --gui "Tests/gui/fresh_file_stamps.py Tests/gui/file_knob_reload.py"` green; PR CI green.

## Decisions
- 2026-12-25 — (user) Both fixes: stamps are cleared when a project is reset, closed or opened, and a new file-reading node acts as an implicit Reload of its path.
- 2026-12-26 — (/cat-plan) Setting a path on an existing node counts as a new reader, and the implicit Reload runs only when the disk differs from the recorded stamp.
- 2026-12-29 — Implemented (f58-stamps, uncompiled; gated with F58). A reset clears stamps except those other open projects read; it runs on every reset, since closing one window of several also resets with the quitting flag set. Stamps of files another project reads only indirectly (USD sublayers) can't be listed and are dropped. New readers (node menu, shortcut, drop, open-image, `createReader`, Python, paste, group load) and a changed resolved path on an existing node act as a Reload when the file is stale; undo/redo and project load never do. Linked clones, drag-links and the file dialog's preview reader are left out: they read a path a live node already uses.
