# M290 - Native Cryptomatte Keyer

A native `Cryptomatte` node that extracts mattes from Cryptomatte layers in any image —
Natron Utility's output from M285 - Utility Renderer AOVs, or EXRs from other renderers — by
picking in the viewer or by name from the manifest, following the Cryptomatte specification
(Psyop, v1.2).

## Scope

**In:**
- Inputs: one Image with Cryptomatte layers; optional mask input.
- Knobs: `layer` ("Layer", choice of the Cryptomatte layer sets found in metadata), `matteList` ("Matte List", names/wildcards, editable text), `pick` ("Pick") and `remove` ("Remove") picker colour knobs using the standard colour-knob eyedropper (memory: pickers use the regular colour picker; the tooltip says the ID under the cursor is what matters), `matteOnly`, `singleSelection`, `outputChannel` ("Output To", default alpha), `previewMode` (keyable colour preview of all IDs).
- Manifest from metadata (embedded JSON or sidecar `manif_file` path), name ↔ hash lookup, wildcard matching.
- Matte = sum of ranked coverages whose ID is in the list; preview shows the standard ID colours.
- GPU and CPU paths per the native-node framework (Point weight).

**Out:**
- Producing Cryptomatte layers — M285 - Utility Renderer AOVs.
- Deep Cryptomatte — none.
- Nuke-gizmo Python compatibility (`cryptomatte_utilities`) — none.

**Edge cases:**
- No Cryptomatte metadata on the input: node error "no Cryptomatte layers found".
- A picked pixel with an ID missing from the manifest: added by hash (`<0x…>` form) and still keyed.
- Manifest absent but layers present: picking works by hash; name matching is unavailable and says so.
- Several Cryptomatte sets in one image: the Layer knob lists all; switching keeps the list text.

**Assumptions:**
- Natron image metadata from Read/EXR carries the `cryptomatte/<key>/…` keys through to node evaluation, as M285 assumes for writing.

## Phase 290.1: Keyer

- [x] M290.P1.T1 — Shared Cryptomatte support and manifest parsing
  - files: `Engine/Nodes/Keyer/CryptomatteSupport.{h,cpp}` (new), `Engine/Nodes/Scene/HydraRenderImpl.cpp`, `Engine/Nodes/Scene/Utility/UtilityCryptomatte.cpp`, `Tests/Native/CryptomatteSupport_Test.cpp`
  - approach: move MurmurHash3_x86_32 and the Cryptomatte exponent fix-up out of `HydraRenderImpl.cpp` into a pxr-free helper that `HydraRender::primPathHash` and `utilityCryptomatteManifest` call, so one implementation remains. Parse `exr/cryptomatte/<key>/{name,hash,conversion,manifest,manif_file}` from `ImageMetadata` (Native Read prefixes un-prefixed EXR attributes with `exr/`; USDRender publishes the same form) into layer sets; resolve a relative `manif_file` against `natron/filepath`; name ↔ hash lookup; wildcard matching. No `Engine/CMakeLists.txt` or test-list edits: `Nodes/**` and `Tests/Native/` are globbed.
  - verify: gtest — the spec's sample names give the published hashes; the existing Utility cryptomatte tests pass unchanged; a sidecar manifest loads; `*/cube*` matches the expected names; metadata from a Read of a single-part and a multi-part fixture EXR yields the layer set.
  - size: M

- [x] M290.P1.T2 — Cryptomatte node and matte extraction
  - files: `Engine/Nodes/Keyer/Cryptomatte.{h,cpp,reg.inc}`, `Engine/Gpu/Kernels/cryptomatte_keyer.{slang,cmake}`, `Engine/Nodes/Keyer/docs/Cryptomatte.md`, `Tests/Native/NativeCryptomatte_Test.cpp`, `Tests/Native/NativeCryptomatteGpu_Test.cpp`
  - approach: Keyer-style native node (`Engine/Nodes/Keyer/Keyer.*` and `Engine/Gpu/Kernels/keyer.*` are the model; registration through `.reg.inc`, not `AppManager.cpp`) with every Scope knob, labels matching script names. `layer` is refreshed from input metadata in `onCurrentFrameMetadataChanged` (the `DenoiseProfiled::refreshProfiles` pattern) and keeps the list text on switching. Render sums the ranked coverages of the listed IDs on CPU and GPU; preview mode colours the IDs; no Cryptomatte metadata gives the node error.
  - verify: gtest — a two-object fixture keyed by name gives each object's coverage with partial edges; CPU/GPU parity; no metadata gives the error; the Layer knob lists both sets of a two-set fixture.
  - size: M

- [x] M290.P1.T3 — Picking IDs in the viewer
  - files: `Engine/Nodes/Keyer/Cryptomatte.{h,cpp}`, `Tests/Native/NativeCryptomatte_Test.cpp`, `Tests/gui/m290_cryptomatte_pick.py`
  - approach: the Pick / Remove knob delivers the picked position; a `DeepReadWorker`-style read (see `Engine/Nodes/Deep/DeepSample.cpp`) fetches the selected layer's rank-0 ID at that pixel off the main thread; its name, or `<0x…>` when it is missing from the manifest, is added to or removed from `matteList`.
  - verify: gtest sets a pick position and checks the list edit, including the hash-only case; the GUI script picks an object under Xvfb and its screenshot feeds the gate.
  - size: M

- [x] M290.P1.T4 — Cryptomatte metadata from every EXR part
  - files: `Engine/Nodes/IO/NativeRead.cpp`, `Tests/Native/CryptomatteSupport_Test.cpp`
  - approach: Native Read takes header attributes only from the colour subimage (`NativeRead::deriveOutputMetadata`), so a multi-part EXR whose Cryptomatte attributes sit only on its crypto parts shows no layers. Merge `cryptomatte/*` attributes from every subimage into the output metadata, colour part winning on a clash.
  - verify: gtest — a multi-part EXR written in-test with the attributes only on a non-colour part yields its layer set through Native Read's metadata.
  - size: M

**Verification gate:** full build and ctest green; a GUI script picks an object in the viewer on a Natron Utility render under Xvfb and the screenshot is shared with the user.

## Decisions

- 2026-12-17: freshness check (opus consultant). The metadata Assumption holds: Native Read carries EXR attributes as `exr/cryptomatte/<key>/…`, the form USDRender already publishes. The shared code lives under `Engine/Nodes/Keyer/` because `Engine/` core stays free of node code, and the hash is deduplicated with HydraRender's. The colour-knob eyedropper delivers only the displayed RGBA, not a position or the ID channel, so picking became its own task, waiting on the user's choice of picker.
- 2026-12-17 (user): Pick and Remove are position knobs using the viewer's existing position-picker handle, as DeepSample does. The node reads the ID at the picked pixel from the selected layer, whatever the viewer shows. There are no Gui changes, and this overrides the colour-eyedropper default for this node because an ID is not a colour.
- 2026-12-17: added T4. Third-party multi-part EXRs can keep Cryptomatte headers only on their crypto parts, and Native Read reads only the colour part's header. EXRs from other renderers are in Scope. Natron's own Write puts the attributes on every part, so it was never affected.
- 2026-12-17: Pick and Remove use the position knob's picker button and a Ctrl+click, with no draggable viewer handle. Each drag step would be a pick, so a drag would add several objects. A pick starts only on a user, GUI or plugin edit. Python `.set()` and undo or redo never start one.
