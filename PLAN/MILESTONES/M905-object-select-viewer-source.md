# M905 - Object Select Viewer Source

M205 - Object Mask To Roto's Object Select tool encodes the host's input 0 (`RotoObjectSelect::sourceNode()`, `Engine/RotoObjectSelect.cpp`), which on Roto is Bg. That is fragile:
- A Roto used as a standalone matte has nothing on Bg, so the tool is disabled.
- The image the user is looking at is often elsewhere in the graph.
- On other curve hosts (M146 - Roto Hosting For Any Node), input 0 means something else.

This milestone makes the tool encode what the active viewer shows, exactly as displayed. An optional pin on the tool points it at a specific node instead (user, 2026-12-18).

## Scope

**In:**
- **Source resolution, in order:**
  1. The pinned node, when the pin is set and the node exists.
  2. Otherwise, the A-side input of the active viewer (`AppInstance::getActiveViewerNode()`).
  3. When that node is the host itself, the host's input 0, so the host's own shapes are not encoded.
- **Pin knobs** on the Object Select tool, with labels matching the script names:
  - `objectSource` ("Object Source"): a string holding the pinned node's fully qualified script name. Empty means "follow the viewer".
  - `objectSourceFromViewer` ("Object Source From Viewer"): a button that pins the node the active viewer currently shows.
  - A rename of the pinned node updates the knob. Deleting the node leaves the name in place, and the viewer shows a message.
- **The encoder sees the image as displayed.** The viewer's own display settings are applied to the full-resolution render of the source: gain, display/view/look (`ViewerInstance::getDisplayProcessor`), gamma and the displayed channels (luminance, a single channel, alpha or matte shown as grey). They come from the active viewer even when the source is pinned. The project-default display/view path in `requestEncoding` goes away.
- **The embedding cache key** gains the source node's identity and a hash of those display settings. Changing the viewed node, the pin or a display setting with prompts placed keeps the prompts and re-encodes on the next prompt, as changing Inference Resolution does today.
- **The tool is always enabled.** The tooltip and messages describe the viewer source and the pin. The `kRotoUIParamObjectSelectToolButtonActionNoSourceHint` path changes to "Nothing to select from: view an image or set Object Source."

**Out:**
- A dedicated "Inference" input on curve hosts: none (user chose the viewer with an optional pin, 2026-12-18).
- Using the B side or a wipe of the viewer: the A side only.
- Rendering a downstream node with the host's own shapes removed: none. Viewing a node downstream of the host encodes the shapes it shows. The message suggests pinning an upstream node.
- Other AI tools' inputs (motion vectors, image nodes): unchanged.

**Edge cases:**
- **No viewer, or the viewer has no A input:** prompts are ignored, with the "Nothing to select from" message.
- **The viewer shows the host and the host's input 0 is empty:** the same message.
- **The pinned node was deleted:** the same message, naming the missing node. The pin is kept so an undo restores it.
- **The pin names the host itself:** handled as in step 3 of source resolution, using input 0.
- **Proxy or render scale:** unchanged. The source still renders at full scale.
- **Background mode (no GUI viewer):** `getActiveViewerNode()` falls back to the first top-level viewer. Tests pin the node when they need a fixed source.
- **The viewer's frame differs from the prompt time:** the render uses the prompt time, as today.

**Assumptions:**
- `ViewerInstance`'s CPU texture conversion (`scaleToTexture8bits` and its callers, `Engine/ViewerInstance.cpp`) applies gain, the display processor, gamma and channel selection in one place that can be factored out and reused on a plain RGBA image.
- `Node::scriptNameChanged`, or the rename path `GraphEditRecorder::onNodeRenamed` hooks, can drive the pin's rename update.

## Phase 905.1: Viewer source

- [ ] M905.P1.T1 — Factor out the viewer's display conversion for reuse
  - files: Engine/ViewerInstance.{h,cpp}, possibly a new Engine/ViewerDisplayConversion.{h,cpp} and Engine/CMakeLists.txt, new Tests/ViewerDisplayConversion_Test.cpp, Tests/CMakeLists.txt
  - approach:
    - Extract the CPU path that turns a float RGBA image into the viewer's 8-bit sRGB texture into a function a non-viewer caller can use. That path covers gain, the display processor, gamma and channel selection (Y, RGB, R, G, B, A, Matte).
    - Its inputs are a `ViewerDisplaySettings` value (gain, gamma, channels, display processor) and an image. It returns uint8 RGB.
    - Add `ViewerInstance::getDisplaySettings()`, which returns the current settings and a stable hash of them.
    - The viewer keeps calling the same code, so its output is bit-identical.
  - verify:
    - The new gtest feeds a known float image through RGB at gain 1, gain 2, gamma 2.2, A-only and Y. It checks pixels against hand-computed values, and checks that the hash changes with each setting.
    - The existing viewer tests pass unchanged.
  - size: M

- [ ] M905.P1.T2 — Object Select resolves its source from the viewer or the pin
  - files: Engine/RotoObjectSelect.{h,cpp}, Engine/RotoCurveInteract.{h,cpp} (tool knobs, hint strings), Engine/Ai/Segmentation.h (`SegmentationKey`)
  - approach:
    - Replace `sourceNode()` with `resolveSource()`, which follows the order in Scope and returns the node, the active viewer's `ViewerDisplaySettings`, and an error message when there is no source.
    - Add the `objectSource` string and `objectSourceFromViewer` button to the tool group, with labels matching their script names. Keep both out of the host's render hash, as M205's other tool knobs are.
    - The pin resolves by fully qualified script name. Track renames of the pinned node and rewrite the knob.
    - `requestEncoding` and `runJob` render the resolved node at full scale, then convert it with P1.T1's function instead of the project-default display processor.
    - `SegmentationKey` gains the source node's identity and the display-settings hash.
    - `currentKey` re-resolves on each prompt, so a changed viewer, pin or display setting re-encodes while the prompts are kept.
    - The tool button is always enabled. `refreshSourceState` only refreshes the tooltip. Update the hint strings in `RotoCurveInteract.h` and the user-facing text in `Engine/Ai/README.md`.
  - verify:
    - New cases in Tests/Ai (or `Tests/RotoObjectSelect_Test.cpp` if one exists) check source resolution:
      - with a pin set, the pinned node wins;
      - with an empty pin, the viewer's A input is used;
      - when the viewer shows the host, input 0 is used;
      - a deleted pin gives the message;
      - renaming the pinned node updates the knob.
    - They also check that changing the viewer gain changes the cache key, and that the tool knobs stay out of the host's hash.
    - `ctest -R 'Ai|Roto'` passes.
  - size: L

- [ ] M905.P1.T3 — GUI check: select from a viewed image that is not wired to Roto
  - files: new Tests/gui/m905_object_select_viewer_source.py
  - approach:
    - Use a Read of a synthetic bright square on a dark ground (or a Constant/Rectangle chain), and a Roto with no Bg.
    - With the viewer on the Read and the Roto's panel open, pick Object Select, click the square, press Enter, and check that one Bezier covers the square.
    - Pin the Roto via `objectSourceFromViewer`, switch the viewer to a black Constant, prompt again, and check that the pin still selects the square.
    - Skip with a message when the segmentation model isn't installed, as M205's script does.
    - Follow the M205 GUI script's harness and the 1920x1080 screen.
  - verify: the script passes under Xvfb locally or through a remote `--gui` gate run.
  - size: M

**Verification gate:**
- A remote build.sh gate passes with `--tests --gui Tests/gui/m905_object_select_viewer_source.py` and the existing M205 GUI script. The tests cover `ctest -R 'Ai|Roto|Viewer'`.
- Screenshots of the tool selecting from an unwired viewer, and from a pinned node, are shared with the user.
- An `--appimage` UAT build ships with its steps `.md`, and the user approves it.

## Decisions

- 2026-12-18 — Source is the active viewer's A input, with an optional pin. The encoder sees the image exactly as the viewer displays it, including gain, gamma, display/view/look and channels (user).
- 2026-12-18 — Viewing the host itself encodes the host's input 0 instead, so its own shapes are not segmented. A downstream view encodes whatever it shows (planner default, open to change at UAT).
