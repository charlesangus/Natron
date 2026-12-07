# M839 - View-Only Layer Entries

`USDComponentGeometryVariants` and `USDComponentMaterial` each author a working-variant selection layer that exists only so the viewer shows the chosen variant. They mark it `SceneLayerEntry::context` (`USDComponentGeometryVariants.cpp` ~447, `USDComponentMaterial.cpp` ~635), which `USDComponentOutput` leaves out and a `USDWrite` leaves out only when Strip Layers Above Breaks is on; a plain `USDWrite` with it off still writes the selection into the file. `context` means "sits above a USDLayerBreak", not "view-only", so this milestone adds a separate flag on `SceneLayerEntry` that every writer drops: it is carried through the stack hash, `USDMerge` and the export plan, and `USDWrite` is tested with it. Origin: inbox entry 2026-12-06T16:30:00Z, a deferred finding (6) from M586 - USD Component Builder's PR #597 review. The code is on `feature/f43-usd-asset-pipeline` (M586 - USD Component Builder is done there).

## Scope

**In:**
- `SceneLayerEntry::viewOnly` (`Engine/Nodes/Scene/ScenePayloadImpl.h` ~148), set by the two selection layers, folded into the stack hash only when set.
- Carried unchanged by `USDMerge` and by the code that re-stacks or re-uses entries (`SceneOps.cpp`).
- Dropped by every writer: `USDWrite`'s export plan in every export mode and with Strip Layers Above Breaks on or off, and `USDComponentOutput`.
- Tests with `USDWrite`.

**Out:**
- Changing what `context` means or when `USDWrite` strips it.
- A knob to write view-only layers: by design no writer keeps them.
- Other view-only layers that nodes might add later: they use the flag, but none besides the two selection layers is converted here.

**Edge cases:**
- The selection layer is still composed in the viewer and by every consumer that reads the stack (`USDApplyLook`, which strips `context` for its look scene, keeps doing so: the selection layers also keep `context = true`).
- Merging the same layer through several inputs: the entry is one layer from one node, so its flag agrees across inputs; the merge keeps it as is, and the merged-prefix comparison includes the flag.
- A layer reused from a memoised slot (`SceneOps.cpp` ~5211) resets placement fields (`context`, `componentPart`, `region`, `sealed`); `viewOnly` is placement too, so it is reset there and set again by the node after `produce()`.
- A scene whose only entries after the base are view-only writes exactly what the base writes.
- Flattened export composes without the dropped entries, so a variant selection authored only in a view-only layer does not reach the file; the file's variant selection is whatever the written layers author.

**Assumptions:**
- The two selection layers are the only view-only layers today (the inbox names them): verify with `git grep -n "context = true" -- Engine/Nodes/Scene` at claim.
- Unverified: dropping the entry at the head of `planExport` (a payload without view-only entries) is enough for every writer path, including the files-read bookkeeping; T2 checks it against `USDWriteFiles.cpp`.

## Phase 839.1: The flag

- [ ] M839.P1.T1 — Add `viewOnly` and carry it through the stack
  - files: `Engine/Nodes/Scene/ScenePayloadImpl.h` (`SceneLayerEntry` ~148), `Engine/Nodes/Scene/SceneOps.cpp` (stack hash ~469, re-stack and slot reuse ~5211, `getLayers`/`appendEntry`), `Engine/Nodes/Scene/USDMerge.cpp` (kept entry ~105-115, prefix comparison ~132), `Tests/Scene/USDLayerBreak_Test.cpp` (where `context` is tested; merge cases may go in `Tests/Scene/ScenePayload_Test.cpp`)
  - approach: add `bool viewOnly = false;` with a comment (composes like any other layer; no writer keeps it). In the stack hash append `"viewOnly"` only when set, as `context` does, so stacks without it hash as before. `USDMerge` keeps the flag on the kept entry and compares it in the merged-prefix test. Reset it with the other placement fields where a reused entry is re-stacked (~5211). Add `SceneOps::stripViewOnly(const ScenePayload&)` returning the payload without view-only entries (same shape as `stripContext` ~740) and `SceneOps::hasViewOnly`.
  - verify: gtests in the phase's batch build: a stack with and without a view-only entry hashes differently; a merge of two inputs sharing one view-only entry keeps it and its position; `stripViewOnly` leaves every other entry and its order; the unset case hashes exactly as before (compare against a hash computed without the flag).
  - size: M

- [ ] M839.P1.T2 — Writers drop view-only entries
  - files: `Engine/Nodes/Scene/USDWriteExportPlan.cpp` (`planExport` ~868, which reads `SceneOps::getLayers(scene)` ~884), `Engine/Nodes/Scene/USDWriteFiles.cpp` (~1259, ~1282), `Engine/Nodes/Scene/USDComponentOutput.cpp` (`hashParts` ~190 and its flatten), `Tests/Scene/USDWrite_Test.cpp`, `Tests/Scene/USDWriteExportPlan_Test.cpp`
  - approach: at the head of `planExport`, replace `scene` with `SceneOps::stripViewOnly(scene)` before `hasContext`, the stack layout and the context bookkeeping run, so every export mode and both strip settings see no view-only entry. `USDComponentOutput` skips `viewOnly` entries where it skips `context` ones. Grep for any other path that saves entries from `SceneOps::getLayers` (`git grep -n "getLayers" -- Engine/Nodes/Scene | grep -i "write\|export\|save"`) and apply the same drop. Add `USDWrite` tests: a scene with a view-only selection layer, Strip Layers Above Breaks off, in layered and flattened export modes, writes no selection (the file's variant selection is absent) while the same scene with the entry cleared of the flag writes it; a scene with context entries and a view-only one with Strip on writes as before minus the view-only layer.
  - verify: the new `USDWrite` and `USDWriteExportPlan` cases pass in the phase's batch build, the existing `USDWriteLayerBreakTest` cases still pass.
  - size: M

## Phase 839.2: The selection layers

- [ ] M839.P2.T1 — Mark the working-variant selection layers view-only
  - files: `Engine/Nodes/Scene/USDComponentGeometryVariants.cpp` (~447), `Engine/Nodes/Scene/USDComponentMaterial.cpp` (~635), their header comments (~411 and ~599 say "leaves out when it strips context layers"), `Tests/Scene/USDComponentGeometryVariants_Test.cpp`, `Tests/Scene/ComponentBuilder_Test.cpp`
  - approach: set `selection.viewOnly = true` beside `selection.context = true` in both nodes and correct the comments to say a USDWrite never writes the layer. Tests: a plain `USDWrite` of a Variants node's output with Strip Layers Above Breaks off contains no working-variant selection, while the viewer stack (`getLayers`) still holds the layer, and the composed stage shows the working variant.
  - verify: the new cases pass in the phase's batch build, together with `USDComponentOutput_Test` and `ComponentBuilder_Test`.
  - size: M

**Verification gate:** `build.sh fast --tests` is green with the new flag, merge, `USDWrite`, `USDWriteExportPlan` and component tests; a Component Builder graph written by a plain `USDWrite` (Strip off) holds no working-variant selection; `Tests/gui/m586_component_builder.py` still passes under `--gui`; PR CI green.
