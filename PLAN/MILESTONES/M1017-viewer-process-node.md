# M1017 - Viewer Process Node

Let the user pick a group in the project and run it on each viewer's image before the viewer's OCIO display/view transform. Use cases are a picture-formation DRT, look nodes or a print simulation, run on CPU or GPU like any other node. A new `ViewerProcessInput` node inside the group receives the viewer's active input through the render context. The viewer renders the group as its root. Because the process is an ordinary, visible, undoable graph, hashing, A/B wipe, GPU placement and cancellation reuse existing machinery. It ships on its own PR to main. The OpenDRT work in F64 - Display Rendering And Print is re-evaluated once this lands (user, 2026-12-23).

## Scope

**In:**
- A `ViewerProcessInput` source node, plus a per-viewer `viewerProcess` choice listing only groups that contain one. A project default lives on the Project colour page.
- A per-viewer `processOutput` choice: Scene Linear applies the OCIO view; Display Encoded skips it (no-op processor) and keeps gamma.
- A per-viewer `gainOrder` choice ("Gain Order"): Before Process or After Process. Before Process is the default, since it is correct for non-linear DRTs.
- The picker and pixel info show values from **before** the process (user, 2026-12-23).
- Viewer toolbar controls, "New Viewer Process" and "Wrap Selection" actions, rename tracking, and a missing-process banner.
- An engine API that exports can call (`ViewerProcess::resolve`).

**Out:**
- Wiring F45 photo exports and OCIODisplay renders to the process: that is M1027 - Exports Apply Viewer Process.
- Node previews and the RotoPaint swatch: they never apply the process.
- OpenDRT and every other ODT node: F64 - Display Rendering And Print.

**Edge cases:**
- **Process group deleted or renamed:** a rename updates the knob. A deletion falls back to no process and the viewer banner says so.
- **A/B wipe:** each side gets its own context value and its own cache key, with no node copies.
- **Draft render scale:** spatial processes (a halation-like print sim) see the draft scale. This is documented, not hidden.
- **Channels/alpha:** the channel display applies to the process output, so the docs say a process must pass alpha through.
- **A gain tick while a process is active and gain is Before Process:** it re-renders only the process subgraph, since the upstream stays cached. Stale renders are aborted on the existing abort-oldest path.

**Assumptions:**
- `RenderContext` entries are hashed per reading node (`Engine/RenderContext.h` ~223-310), and `LoopBegin` (`Engine/Nodes/Loop/LoopBegin.h` ~157) is a working model for requesting an output under a context with a device hand-over.
- Nothing in `ViewerHandoff`/`ViewerGpuProcess` relies on the root being the viewer's direct input. T2 checks this first.

## Phase 1017.1: Engine

- [x] M1017.P1.T1 — Add the ViewerProcessInput node
  - files: new Engine/Nodes/Color/ViewerProcessInput.{h,cpp,reg.inc}; new Tests/Native/ViewerProcessInput_Test.cpp; Tests CMake list
  - approach:
    - A native source node (NativeEffectBase, see Engine/Nodes/README.md and NativeEffectBase.h's worked example).
    - It reads RenderContext entries `viewerProcess.input` (the full name of the input node), `viewerProcess.inputHash` and `viewerProcess.gain`. It requests that node's output for the same time, view, RoI and scale, and hands it over on the device when possible, modelled on LoopBegin's context request and hand-over. It multiplies by gain when the entry is present.
    - Its hash folds in the entries, so only the process subgraph re-keys.
    - With no entry, it outputs black with a node warning.
  - verify: ctest ViewerProcessInput_Test: identity output equals the input; the gain entry scales it; changing the input or gain entry changes the hash while the upstream hash stays fixed; no entry gives black plus a warning.
  - size: L

- [x] M1017.P1.T2 — Viewer renders the chosen process as its root
  - files: Engine/ViewerInstance.{h,cpp} (getRenderViewerArgsAndCheckCache ~4622-4721, setupMinimalUpdateViewerParams ~3949-4034, buildViewerFrameGraph ~2278-2300, FrameKey ~5696-5710, cleanHash ~4602); Engine/ViewerHandoff*/ViewerGpuProcess* if the root assumption breaks; Engine/Project.cpp colour page (the project default knob); Tests/ViewerDisplayTransform_Test.cpp
  - approach:
    - Add knobs `viewerProcess` (label "Viewer Process", choices "None" plus groups containing a ViewerProcessInput, default "Project Default"), `processOutput` ("Process Output") and `gainOrder` ("Gain Order"). Add a project knob `viewerProcess` (label "Viewer Process").
    - When a process is resolved, build the context entries for the active input. Use the process group's output as the render root. Fold the process hash and the context into viewerHash, cleanHash and the FrameKey.
    - With Gain Order Before Process, pass gain through the context and stop applying it in the CPU path, the shader uniforms and the device path. With After Process, behaviour is unchanged.
    - Display Encoded uses the no-op DisplayProcessor (as at ~6381).
    - With no process, every path is unchanged.
    - Also fix the Gamma tooltip (~1162): gamma runs after the display transform.
  - verify: ctest ViewerDisplayTransform_Test new cases: the A and B inputs give different keys; a gain change with Before Process re-renders the process only (upstream cache hit); After Process redraws without a render; Display Encoded skips the view; no process matches the old output bit-exactly.
  - size: L

- [x] M1017.P1.T3 — Picker and pixel info read the pre-process image
  - files: Engine/ViewerInstance.cpp (last rendered image ~7425); Gui/ViewerGL.cpp (picker ~6023-6068); Tests/ViewerDisplayTransform_Test.cpp
  - approach:
    - While a process is active, keep the active input's image for the displayed frame and tile set next to the process output. Take it from the scheduler's intermediate result, not from a second render.
    - Point the picker and pixel info at it, labelled "before Viewer Process". This roughly doubles the memory for the viewer image, which the user accepted (2026-12-23).
    - With no process, nothing changes.
  - verify: ctest: with a process that multiplies by 2, the picked value equals the input value, not the doubled one; with no process the picked value equals the drawn value.
  - size: M

- [x] M1017.P1.T4 — Rename tracking and missing-process banner
  - files: Engine/ViewerInstance.cpp; Engine/Project.cpp; the node-rename notification path (find where node-name knobs follow renames, e.g. grep for `onNodeNameChanged` or the expression rename fixer); Tests/ViewerDisplayTransform_Test.cpp
  - approach: Store the group's script name. Follow renames on the viewer and project knobs. On deletion, or when the group no longer contains a ViewerProcessInput, fall back to no process and raise the viewer warning banner (M326's warning path) naming the missing process.
  - verify: ctest: renaming the group updates the knob; deleting it gives "None" plus the banner text.
  - size: M

- [x] M1017.P1.T5 — Export-facing ViewerProcess API
  - files: new Engine/ViewerProcess.{h,cpp}; Engine/CMakeLists.txt; Tests/ViewerProcess_Test.cpp
  - approach: `ViewerProcess::resolve(ViewerInstance*)` returns the root node, encoded flag and gain order. `ViewerProcess::buildRenderContext(...)` returns the context a writer render needs to run the same process over a given input. Use them from T2 so the viewer and exports share one resolver.
  - verify: ctest ViewerProcess_Test: resolve matches the viewer's knobs (including Project Default); a writer-style render through buildRenderContext matches the viewer's process output for the same input.
  - size: M

## Phase 1017.2: GUI

- [x] M1017.P2.T1 — Viewer toolbar controls and creation actions
  - files: Gui/ViewerTab*.cpp (toolbar, next to the display/view menus); Gui/NodeGraph menus for "Wrap Selection"; new Tests/gui/viewer_process.py
  - approach:
    - Add a Viewer Process menu: the process list, a Process Output toggle, a Gain Order toggle, "New Viewer Process" (creates a Group with ViewerProcessInput → Output) and "Wrap Selection as Viewer Process".
    - The toolbar must still fit at 1920x1080 scale 1.
  - verify: Tests/gui/viewer_process.py:
    - Creates a process with a Grade, sets it on the viewer, and checks the drawn pixel changes while the picked pixel stays at the input value.
    - Checks A/B wipe sides differ.
    - Toggles Display Encoded, and checks the toolbar fits 1920 px.
  - size: M

## Phase 1017.3: Docs

- [x] M1017.P3.T1 — Viewer process docs and tooltips
  - files: new docs/design/viewer-process.md; docs/cache-invalidation/viewer-and-timeline.md; Engine/Nodes/Color/docs/ViewerProcessInput.md; knob tooltips from P1 and P2
  - approach:
    - Explain the order: gain (when Before Process) → process → OCIO view (skipped when Display Encoded) → gamma.
    - Also cover: the picker shows pre-process values; draft scale; passing alpha through; cache keys.
    - No mention of other applications.
  - verify: docs exist and match the knobs; `tools` comment/doc checkers pass.
  - size: M

**Verification gate:** full ctest green including ViewerProcessInput_Test, ViewerProcess_Test and ViewerDisplayTransform_Test; remote GUI gate with `--gui Tests/gui/viewer_process.py`; Xvfb screenshots of the viewer toolbar and a process in use sent to the user before sign-off.

## Decisions

- 2026-12-23 — Context-driven process (a ViewerProcessInput node inside a group), not input substitution or a hidden group: correct hashing, A/B wipe with no copies, visible and undoable (opus consultant, user accepted).
- 2026-12-23 — Per-viewer choice with a project default; only groups that contain a ViewerProcessInput can be chosen; the picker shows pre-process values; gain order is a viewer knob (user).
- 2026-12-23 — Lands first on its own PR; the ODT route is re-evaluated afterwards (user; `DECISIONS/2026-12-23-open-display-transform-integration.md`).
- 2026-12-29 — (user) M1017 - Viewer Process Node taken by natron-executor-1 to unblock F64 - Display Rendering And Print; it ships to main on its own PR.
- 2026-12-29 — All tasks implemented in f77bd6b2b5 (milestone/m1017-viewer-process-node). With Gain After Process the order is process → gain → view (skipped when Display Encoded) → gamma, because the viewer shader applies gain before the view transform. The viewer stores the process group's full name so a nested process stays distinct. Known limits: with only a GPU texture the picker reads the drawn image; New Viewer Process from the toolbar is two undo steps.

- 2026-12-30 — (user) Screenshot feedback: the toolbar control sits after the gamma slider and before the viewer transform (display/view) knobs. It is a toggle button (process on/off), not a picker; choosing which process is infrequent and lives on the Viewer node properties panel.
- 2026-12-30 — (user) The toggle must be an icon button, not text; present icon options before choosing.
- 2026-12-30 — (user) Toggle icon: option A, a monitor with two linked node boxes inside (Lucide-style 24-unit SVG, single icon, checked state drawn in the selection colour).
- 2026-12-30 — (user) Final screenshots (toolbar toggle off/on, process in use) accepted.
- 2026-12-30 — Review finding 2 declined: a deleted process group keeps its name in the viewer's choice while the viewer renders with no process and shows the banner, so undoing the delete brings the process back; this supersedes T4's verify wording ("falls back to None"). Findings 0, 3, 8 deferred to M1187 - Viewer Process Picker Without Re-Render.
- 2026-12-31 — Merged PR #907 as 2642bfb1a7 (PR CI 52888071958 green; main moved disjointly).
