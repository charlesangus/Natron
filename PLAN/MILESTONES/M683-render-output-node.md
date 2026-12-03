# M683 - Render Output Node

Member of F45 - Photo Library. A special pass-through node that marks where a graph's results are, so tools can attach Reformat and Write nodes automatically (user, 2026-11-30). Each RenderOutput carries an optional **purpose** (e.g. `web`, `print`, `client`) shown in the Library panel and in batch submission, so different purposes render to different formats, plus optional output settings used to set up the attached Write. Batch export (M689 - Photo Batch Export Presets) and rendered thumbnails (M686 - Library Thumbnails And Loupe) use it; it is not photo-specific and works in any project.

Code: native nodes register through `.reg.inc` files beside their sources (`Engine/Nodes/NativeRegistry.h`, e.g. `Engine/Nodes/TypedPassthrough.reg.inc`); the attached nodes are native `Reformat` (`Engine/Nodes/Transform/Reformat.cpp`) and `NativeWrite` (`Engine/Nodes/IO/NativeWrite.cpp`).

## Scope

**In:**
- The RenderOutput node: image pass-through with purpose and optional output settings.
- An Engine helper that, for a graph and a set of purposes, builds the Reformat + Write chain after each matching RenderOutput in a disposable copy of the graph, ready to render.

**Out:**
- Presets, queueing and UI for export: M689 - Photo Batch Export Presets.

**Edge cases:**
- Several RenderOutputs with the same purpose all render, each with its own file name.
- A RenderOutput with no settings uses whatever the caller (preset) supplies; a field set on the node wins over the preset only when the preset leaves it unset.
- A graph with no RenderOutput: the helper reports it; callers fall back as they document.

## Phase 683.1: Node and attach helper

- [x] M683.P1.T1 — The RenderOutput node
  - files: Engine/Nodes/IO/RenderOutput.h, Engine/Nodes/IO/RenderOutput.cpp, Engine/Nodes/IO/RenderOutput.reg.inc (new), Engine/Nodes/IO/docs/RenderOutput.md (new), Engine/CMakeLists.txt, Tests/RenderOutput_Test.cpp (new)
  - approach: A native pass-through image node (one input, output identical) with knobs: `purpose` (string), `useOutputSettings` (bool, off), and, enabled by it, `fileType` (choice of NativeWrite's types), `resize` (none/long edge/short edge/width/height/percent), `resizeValue`, `outputColourspace` (OCIO colourspace), `bitDepth`, `quality`, `fileNameTemplate` (default `{stem}_{purpose}`, tokens `{stem}`, `{ext}`, `{purpose}`, `{take}`, `{version}`, `{date}`). Labels are the readable script names. It shows its purpose in its node label.
  - verify: gtest: the node passes pixels through unchanged; knob defaults and enabling as specified.
  - size: M
- [x] M683.P1.T2 — Attach Reformat and Write after RenderOutputs
  - files: Engine/Photo/RenderOutputAttach.h, Engine/Photo/RenderOutputAttach.cpp (new), Engine/CMakeLists.txt, Tests/RenderOutput_Test.cpp
  - approach: `attachOutputs(project, purposes, overrides)` finds RenderOutputs whose purpose is in `purposes` (empty = all), and for each creates a Reformat (only if resize is set) and a NativeWrite configured from the merged settings (node settings, else overrides), with the file name from the template and the destination folder from overrides. Returns the Write nodes to render. It works on a project instance the caller owns, never on the user's open project.
  - verify: gtest: a graph with `web` (jpeg, long edge 2048) and `print` (tiff 16-bit) outputs, rendered for both purposes, writes two files with those formats and sizes; asking for `web` only writes one.
  - size: L

**Verification gate:** RenderOutput_Test passes in ctest; PR CI green against the F45 - Photo Library branch.

## Decisions

- 2026-11-30 — A RenderOutput node with purpose and optional output settings (user), instead of a Write named by convention.
- 2026-12-03 — Node settings win over preset overrides except resize, bit depth and colourspace left at their neutral value (none, Auto, Project default), which the override fills. `fileType` lists the Write's writable extensions, since NativeWrite picks its format from the extension. Gate green (run 47198759717).
- 2026-12-03 — Correction (review round 2): the merge rule follows the edge case as written. A preset override wins; a field set on the node applies only where the preset leaves it unset. The earlier note that node settings win is superseded.
