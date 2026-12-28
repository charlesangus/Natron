# M1094 - Export Prefix Follows Renames

A curve node's Export flag names its target in Export Prefix as plain text. Renaming the target node, or a group around it, breaks the binding without a word. The Export node and expressions follow renames; this makes the flag follow them too. Deferred from the review of M487 - Curve Export And curveNet() (PR #823, finding 9).

## Scope

**In:**
- Export Prefix is rewritten when the node it names, or a group around that node, is renamed.

**Out:**
- The tile's export badge: M1004 - Curve Node Export Tile Flag.
- What the flag binds, and its warnings.

**Edge cases:**
- The `app.` form stays an `app.` form when rewritten.
- The target is deleted: the text stays and the existing "There is no node" error shows. Undoing the deletion restores the binding.
- Export is off: the prefix still follows, so turning it on later works.
- The prefix names nothing yet: no rewrite. A node later given that name binds, as today.
- The prefix knob is linked to another knob or has an expression: never overwrite it, as `CurveNetExport::followRenames` does.
- Rename and undo: one undo step restores both the name and the prefix, as for the Export node.
- The curve node moves into another group: the text resolves from its new place, as today.

**Assumptions:**
- A read dependency needs a knob, and the prefix names a node. Registering the target's exported knobs covers renames while something is bound. T1 decides how to cover a target with no matching knob.

## Decisions

- 2026-12-27 — Copy+paste and Duplicate of a curve network with its export target retarget Export Prefix to the pasted node, like expressions (user). Clone stays linked to the original.

## Phase 1094.1: Follow renames

- [x] M1094.P1.T1 — Register the target and rewrite the prefix on rename
  - files: `Engine/Nodes/Network/CurveNet/CurveNetExportFlag.{h,cpp}` (`watch`, `refresh`, `bind` ~170), `Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.{h,cpp}` (`findNode`, `followRenames`), the two holders of the flag (`CurveNetNode` and `CurveKernelGraph.cpp` ~282), `Tests/Network/CurveNetExport_Test.cpp`
  - approach: mirror `CurveNetExport.cpp` (`resolve`, `onReadDependenciesChanged`, `followRenames`, ~218-320). Keep the found node with the text it was found from. Register dependencies with `KnobHelper::setReadDependencies` on the prefix knob, and on a Renamed or Restored change rewrite the prefix through a node-level version of `CurveNetKnobPaths::followRenames`, then rebind. Do the lookups through the effect, never `Node::getKnobByName`, during knob creation: that asserts in debug builds (M487's PR CI). Update Export Prefix's hint and the node docs, which now say the path is kept as written.
  - verify: gtests, for a curve node and a Curve VOP: rename the target, then a group around it, and the driven knob keeps its curve while the prefix shows the new path; the same with Export off and then on; undo restores name and prefix in one step; delete and undo rebinds; a linked prefix is not overwritten; saving and loading after a rename keeps the binding.
  - size: L
- [x] M1094.P1.T2 — Paste and presets refresh read dependencies once every node exists
  - files: `Engine/PyNode.cpp` (~415), `Engine/GraphOpApply.cpp`, `Engine/ProjectPrivate.cpp` (the post-load refresh to share), `Tests/Network/CurveNetExport_Test.cpp`
  - approach: Loading refreshes grouped nodes' read dependencies a second time once every node exists (T1's fix in `ProjectPrivate::restoreFromSerializedData`). Pasting or applying a preset of a group goes through the same nested restore without it. Share that refresh and run it after those restores, for the nodes they created.
  - verify: gtest: paste a network whose inner export flag names a node pasted alongside it (saved after the network by name), then rename that node; the prefix follows.
  - size: M

- [x] M1094.P1.T3 — Paste and Duplicate retarget Export Prefix to nodes pasted alongside; GUI script
  - files: `Engine/KnobSerializationConvert.cpp` / `Engine/Knob.cpp` (paste name rewrite), `Engine/Nodes/Network/CurveNet/CurveNetExportFlag.{h,cpp}`, `Tests/Network/CurveNetExport_Test.cpp`, `Tests/gui/curve_export_paste_follows.py` (new)
  - approach: Paste rewrites expressions and links that name nodes pasted alongside them; do the same for Export Prefix, so a pasted network names the pasted target (Transform1 -> Transform2) and follows its renames. A prefix naming a node not in the paste keeps naming the original. Clone stays linked to the original (linked prefixes are never rewritten).
  - verify: gtest: paste network+target while the originals exist; the pasted prefix names the pasted target and drives it, and the original still drives the original. GUI script `Tests/gui/curve_export_paste_follows.py`: copy+paste and Duplicate retarget and follow renames; cut+paste and Group From Selection follow renames; Clone drives the original and follows the original's renames.
  - size: L

- [x] M1094.P1.T4 — Export Targets and other curve path knobs retarget on paste
  - files: `Engine/Nodes/Network/CurveNet/CurveNetExport.{h,cpp}`, `CurveNetFetch.cpp`, `CurveNetKnobPaths.{h,cpp}`, `Tests/Network/CurveNetExport_Test.cpp`, `Tests/gui/curve_export_paste_follows.py`
  - approach: Apply T3's paste rewrite (`KnobHolder::onNodesPasted`) to the curve Export node's Targets paths, and to Fetch Knob / curve source paths that name nodes, so a pasted node pointing at a node pasted alongside it points at the pasted copy. Only nodes in the paste; linked/expression knobs untouched.
  - verify: gtest: paste an Export together with its target while the originals exist; the pasted Export drives the pasted target, the original the original. The GUI script checks the same through copy+paste.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests --gui "Tests/gui/curve_export_driven.py Tests/gui/curve_export_paste_follows.py"` green on F32's branch, plus a debug gate of the `CurveNet*` suites, since asserts are off in the fast build.

**Shipped:** 2026-12-28 — PR #868 squash-merged into feature/f32-channel-networks as 49b39a79df.
