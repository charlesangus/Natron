# M669 - Layered Read Breakout

User request at the UAT of M79 - Layered Document Readers (2026-11-29). This milestone adds a GUI action and a Python function that take a Read of a layered document and break it out into one branch per layer. The documents are PSD/PSB/PDD, Krita (KRA), OpenRaster (ORA) and GIMP (XCF), the formats M79 added. Each layer's blend mode, opacity, visibility and clipping is carried onto Merge nodes, and the branches are reassembled in layer order, so the rebuilt tree matches the Read's composite. Groups become nested assemblies inside a Backdrop. Blend modes or effects that cannot be rebuilt are flagged, never dropped silently.

What M79 gives (branch `milestone/m79-layered-document-readers`, `Engine/Nodes/IO/docs/NativeRead.md` "Layered documents"):
- Every raster layer is a Natron layer of the Read, named by the sanitised ID.
- The colour plane is the composite: the stored one, or flattened with Normal over at layer and group opacity when the file has none (always for XCF).
- Masks are already folded into each layer's alpha, and layers are already placed on and cropped to the canvas, so offsets need no Transform.
- Metadata under `layered/`: `layers` (IDs bottom to top), `skipped`, `composite` (`stored`/`flattened`), and per layer `<id>/name`, `<id>/blendMode` (the format's own name), `<id>/opacity`, `<id>/visible`, `<id>/clipping`, `<id>/group`.
- Python reads it with `Effect.metadata(key)` / `metadataKeys()` (`Engine/PyNode.h` ~478-489).
- Group blend mode, opacity and visibility are not published. The reader keeps them only folded per layer (`Layer::groupVisible`, `groupOpacity`, `Engine/Nodes/IO/LayeredDocs/LayeredDocument.h` ~172).
- Fixtures are in `Tests/fixtures/layered/`, hand-built by `make-{psd,ora,kra,xcf}-fixtures.py`: `groups8.psd`, `deep16.psd`, `float32.psd`, `layers.psb`, `nested.ora`, `flatten.ora`, `gray16.ora`, `layers8.kra`, `deep16.kra`, `float.kra`, `tiles.kra`, `legacy8.xcf`, `float32.xcf`, `gray16.xcf`, `tiles.xcf`, plus the refused `cmyk.*` and `indexed.xcf`.

No committed code, doc, tooltip or comment may name another application's breakout feature.

## Scope

**In:**
- Group metadata published by the readers: `layered/groups` (the group paths, outermost first) and per group `layered/group/<path>/{blendMode,opacity,visible}`.
- A shipped Python module with `breakOut(readNode)` that builds the tree. The tree is:
  - one copy of the Read;
  - per layer, a branch that picks the layer into RGBA (Shuffle);
  - per layer, a Merge with the mapped operation, mix = opacity, disabled when the layer is hidden;
  - clipping, as an `in` against the clip base's alpha;
  - groups as nested assemblies (pass-through groups merge straight into their parent; other groups are composited onto transparent black, then merged with the group's mode and opacity), each in a Backdrop named after the group.
- A GUI action on a selected Read (the nodes menu of `Gui/Resources/PyPlugs/initGui.py`, next to the Merge presets, and the node graph's right-click menu), undoable as one step.
- A blend-mode map from each format's mode names to Merge operations (`Engine/Nodes/Merge/MergeOps.h`), with a per-mode exactness verdict.
- Flags: each unsupported or approximate mode, each `layered/skipped` entry and each clipped group gets a visible note: the Merge's label, plus a summary Backdrop note at the top, plus a Python return value listing them.

**Out:**
- New Merge operations for blend modes Merge lacks (linear burn, vivid light, pin light, hard mix, dissolve, and so on). They are flagged. A follow-up milestone may add them; file one if the user wants it.
- Rebuilding adjustment, fill, text or vector layers: they are skipped by M79 and listed.
- Live sync with the file: the breakout is a one-shot build.
- Writing layered documents.

**Edge cases:**
- **XCF and flattened composites:** the reader flattens with Normal only, so the comparison target is the stored composite when `layered/composite` is `stored`. For flattened documents with non-Normal layers, the test compares against the same Normal-only rule, and the summary note says the file had no stored composite.
- **Grayscale documents:** layers are already RGB-filled. Nothing special.
- **A hidden layer:** its Merge is created disabled, so the user can turn it on.
- **A hidden group:** its assembly's final Merge is disabled.
- **Clipping onto a hidden base:** the base contributes nothing, so neither does the clipped layer, as in the source applications. It is rebuilt as such.
- **One-layer document:** a single branch over transparent black, still matching the composite.
- **Name collisions with existing nodes:** the nodes get fresh script names, and the Backdrop labels keep the document names.
- **Running it twice:** a second, separate tree. It never edits the first.

**Assumptions:**
- **Colour space of the blend (decided by the user, 2026-11-29).** Painting applications blend in the document's encoded space (for example, sRGB-encoded), while the Read converts each layer to the linear working space. Blending linear values does not reproduce the stored composite wherever layers overlap with partial alpha or opacity < 1. The default here: the breakout's Read copy reads the document's values unconverted (its `colorspace` knob, `kNatronReadParamColorspace`, set to the raw/data role), blends in the encoded space, and converts once at the end with a Colorspace node (`Engine/Nodes/Color/Colorspace.h`) from the document's encoding to the working space. The alternative is blending in linear, which is physically cleaner but does not match the composite.
- **Per-layer pick (decided by the user, 2026-11-29).** The default is one Read copy with a Shuffle per layer: one file open, one decode cache. The alternative is one Read per layer, which is what "each layer read on its own" may have meant.
- Merge's operations follow premultiplied compositing, while documents use the W3C compositing formula with a separable or non-separable blend function. P1.T2 records which Merge operations reproduce which document modes within tolerance. The others are flagged as approximate.

## Phase 669.1: Metadata and the blend-mode map

- [ ] M669.P1.T1 — Publish group blend mode, opacity and visibility in the layered metadata
  - files: `Engine/Nodes/IO/LayeredDocs/LayeredDocument.{h,cpp}` (`describe`), `PsdInput.cpp`, `OraInput.cpp`, `KraInput.cpp`, `XcfInput.cpp`, `Engine/Nodes/IO/docs/NativeRead.md`, `Tests/Native/NativeReadLayeredDocs_Test.cpp`
  - approach: Add a `Group { path; blendMode; opacity; visible; }` list to `LayeredDocument`, filled by each reader where it already walks the group structure:
    - PSD section-divider `lsct` blend keys, including pass-through `pass`;
    - ORA `stack` composite-op, opacity and visibility;
    - Krita group layers;
    - XCF group layers.
    `describe()` publishes `layered/groups` and `layered/group/<path>/{blendMode,opacity,visible}`, with paths joined by `/` as `<id>/group` already is. Document the keys.
  - verify: ctest NativeReadLayeredDocs, NativeReadPsd, NativeReadOra, NativeReadKra and NativeReadXcf pass, with new cases asserting the group keys on `groups8.psd` and `nested.ora` and on one Krita and one XCF fixture with a group.
  - size: M
- [ ] M669.P1.T2 — Map each format's blend modes to Merge operations, with an exactness verdict
  - files: `Gui/Resources/PyPlugs/natronLayeredBreakout.py` (new; the map only), `Tests/Native/MergeBlendModes_Test.cpp` (new)
  - approach: Build one table keyed by format and mode name: PSD keys (`norm`, `mul `, `scrn`, `over`, `sLit`, `hLit`, `div `, `idiv`, `diff`, `smud`, `dark`, `lite`, `lddg`, `hue `, `sat `, `colr`, `lum `, …), ORA `svg:*` ops, Krita `compositeop` ids and XCF mode names. Each entry maps to a Merge `operation` option ID from `MergeOps.h` (`over`, `multiply`, `screen`, `overlay`, `soft-light`, `hard-light`, `color-dodge`, `color-burn`, `difference`, `exclusion`, `plus`, `hue`, `saturation`, `color`, `luminosity`, `min`/`max` for darken/lighten), or to `None`. The gtest renders each mapped Merge operation on 8×8 premultiplied A/B ramps with partial alpha. It compares the result with a reference W3C compositing implementation in the test (`co = cs·(1−αb) + cb·(1−αs) + αs·αb·B(cb,cs)`), and prints per operation whether it is exact within 1e-4 or approximate, with the max error. Copy those verdicts into the table.
  - verify: ctest MergeBlendModes passes, asserting exactness for `over`, `multiply`, `screen` and `plus` and printing the verdict for the rest. The table has an entry, mapped or `None`, for every mode name the four readers can emit (grep the readers' mode tables).
  - size: M

## Phase 669.2: Breakout

- [ ] M669.P2.T1 — Build the breakout tree from a layered Read
  - files: `Gui/Resources/PyPlugs/natronLayeredBreakout.py`, `Tests/Native/LayeredBreakout_Test.cpp` (new, loads the module from `NATRON_TESTS_PYPLUGS_DIR` like `Tests/PyPlugInstantiate_Test.cpp`), `Tests/CMakeLists.txt`
  - approach: `breakOut(read, group=None)` builds the tree. It reads `layered/*` from `read.metadata(...)`; fails with a clear error if the Read is not a layered document; creates the Read copy and the colour handling per the Scope assumption; builds one branch per layer bottom to top, with clipping, hidden layers and nested group assemblies per Scope; lays nodes out left to right in layer order, with groups in Backdrops; flags per Scope. It returns `{"output": node, "flags": [...]}`. It never touches the original Read. The test runs `breakOut` on every non-refused fixture in batch mode, renders the output and the original Read's colour plane, and expects:
    - the mean absolute difference ≤ 1e-3 and the max ≤ 2e-2 (8-bit fixtures) per channel;
    - the same flag list as the fixture's expected list;
    - on a refused fixture, an error rather than a tree.
  - verify: ctest LayeredBreakout passes on all fixtures, including `layers.psb` and `wide.psb` without a full decode of their layers. Checking this through M79's window-decode counters is enough.
  - size: L
- [ ] M669.P2.T2 — Add blend-mode, clipping and group fixtures with stored composites
  - files: `Tests/fixtures/layered/make-psd-fixtures.py`, `make-ora-fixtures.py`, new fixtures `blend8.psd`, `clipgroups8.psd`, `blend.ora` (≤32 px each), `Tests/Native/LayeredBreakout_Test.cpp`
  - approach: Extend the fixture scripts to write small documents whose layers use Multiply, Screen, Overlay, Soft Light, Color Dodge, Difference, Hue and one mode Merge lacks (Linear Burn). Also write one clipped layer, one pass-through group and one Normal group at 50% opacity. Compute each stored composite with the scripts' own W3C formula in encoded space. Keep the files ≤ 32 px and check `du` before committing (LFS quota). Add them to LayeredBreakout_Test with their expected flags: Linear Burn is unsupported, and the approximate modes are those P1.T2 found.
  - verify: ctest LayeredBreakout passes on the new fixtures within the P2.T1 tolerance for exact modes. Approximate and unsupported modes are flagged as expected. The fixtures total under 20 KB.
  - size: M
- [ ] M669.P2.T3 — GUI action: Break Out Layers on the selected Read
  - files: `Gui/Resources/PyPlugs/initGui.py`, `Gui/Resources/PyPlugs/natronLayeredBreakout.py`, `Tests/gui/m669_layered_breakout.py` (new)
  - approach: In `initGui.py`, add a "Break Out Layers" action next to the Merge presets (same pattern as `_natronAddMergePresets`, everything inside one function). The action is enabled when exactly one selected node is a Read whose metadata has `layered/layers`. It calls `breakOut` inside one undo recording, places the tree to the right of the Read, selects its output, and shows the flags in the summary note. With no layered Read selected, it reports the fact in the status bar, not in a modal dialog. The label matches the readable script name.
  - verify: Under Xvfb, the GUI script opens `groups8.psd` and `blend8.psd` and runs the action. It checks:
    - the node count and Backdrops;
    - that a viewer on the output matches the Read's composite within tolerance (pixel read-back);
    - that one Undo removes the whole tree;
    - that the action is disabled on a non-layered Read.
    Screenshots go to the user (one file each).
  - size: M

**Verification gate:** ctest NativeReadLayeredDocs, NativeReadPsd, NativeReadOra, NativeReadKra, NativeReadXcf, MergeBlendModes and LayeredBreakout pass; GUI script `Tests/gui/m669_layered_breakout.py` passes under Xvfb; screenshots approved by the user; no committed text names another application's breakout feature.

## Decisions

- 2026-11-29 — Blend in the document's encoded space: read the layers raw, blend as the painting application does, and convert to linear once at the end, so the rebuilt tree matches the stored composite (user).
- 2026-11-29 — One Read with a Shuffle per layer, not one Read per layer: one decode, a lighter graph (user).
