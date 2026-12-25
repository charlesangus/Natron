# M790 - Assign Prototypes

A port of Solaris Assign Prototypes: switch chosen point instances, or native instanceable prims, to a different prototype. It reopens M576 - Point Instance Extract And Prune's "Assign Prototypes: not chosen" line (user, 2026-12-05). Every control is ported.

References (2026-12-05):
- `.local/docs/houdini/nodes/lop/assignprototypes.md`: Type (PointInstancer - By Prototype / By Instance / Native Instances), Instancer Path, Prototype Index; Replace With: Type (Existing Prototype / Primitives), Source (First Input / Second Input / Reference File), Reference File, Primitive Path, Prototype Name, Frame Offset, Time Scale, Modify Source Primitive (Do Not Modify / Hide Source Primitive).
- Instance selection: M576's `InstanceSelector`. Picking: M784 - Viewer Instance Picking.
- Scene node pattern: `Engine/Nodes/Scene/USDPrune.cpp`, `SceneNodeAuthoring`.

## Scope

**In:**
- USDAssignPrototypes Scene node (USD Edit submenu), with Scene input (0) and optional Prototype Source input (1). Every parameter above, with labels matching script names.
  - By Prototype: every instance of prototype N switches.
  - By Instance: the `InstanceSelector` instances switch.
  - Native Instances: the matched instanceable prims retarget their reference.
- New prototypes are added under `<instancer>/Prototypes/<Prototype Name>` as internal references (First or Second Input) or file references. Frame Offset and Time Scale are authored as the reference's `SdfLayerOffset`.
- Docs `Engine/Nodes/Scene/docs/USDAssignPrototypes.md`, gtests, a GUI script.

**Out:**
- Per-instance retiming: M791 - Retime Instances.

**Edge cases:**
- A Second Input with several root prims: node error asking for a single root, as Solaris documents.
- An existing prototype index out of range: node error.
- A new prototype identical to an existing one (same reference and offset): reused, not duplicated.

## Phase 790.1: Node

- [x] M790.P1.T1 — USDAssignPrototypes (af86dede93, milestone/m790-assign-prototypes)
  - files: `Engine/Nodes/Scene/USDAssignPrototypes.{h,cpp,reg.inc}` (new), `Engine/Nodes/Scene/docs/USDAssignPrototypes.md` (new), `Engine/CMakeLists.txt`, `Tests/USDAssignPrototypes_Test.cpp` (new)
  - approach: Every knob above. Rewrite `protoIndices` for the selected instances (time samples at `getSampleFrames()` when the input varies) and append the new prototype targets. For native instances, author the new reference with `instanceable` kept. Layer offsets come from Frame Offset and Time Scale.
  - verify: gtests. By Instance `/inst[2 4]` to a referenced file makes those two use the new prototype index while the rest are unchanged. By Prototype switches all of prototype 0. Frame Offset 10 authors the offset on the new prototype's reference. Native Instances retarget.
  - size: L
- [x] M790.P1.T2 — GUI check and parameter audit (dceb6a10aa; audit in .local/tmp/m790-param-audit.md for the PR body)
  - files: `Tests/gui/m790_assign_prototypes.py` (new); audit in the PR body
  - approach: A GUI script that picks instances in the viewer into the node and renders. Tabulate every Solaris parameter against its knob.
  - verify: In the Xvfb script, picked instances change shape in the viewer render. The audit covers every heading in the doc.
  - size: M

**Verification gate:** CI green. Release gate green with `--gui` running `Tests/gui/m790_assign_prototypes.py`. The audit table is in the PR body. A screenshot is shared.

## Decisions
- 2026-12-05 — Reopens M576's "Assign Prototypes: not chosen" (user, grill).
- 2026-12-24 — Implementation: an added New Prototype Index knob (By Prototype needs the index to replace and the one to switch to); Prototype Name empty = source prim's name; one Instances knob for By Instance and Native Instances; instance selector syntax `/inst<2 4>`; Second Input prototypes are never reused (anonymous stack layer); Hide Source Primitive keeps the new prototype visible.
- 2026-12-24 — Screenshot (instances 3 and 7 switched to the sphere prototype in the viewer) approved by the user.
- 2026-12-24 — Shipped: PR #801 squash-merged into feature/f50-set-dressing-tools as b1ed09f359 (gate 6 green, PR CI 51660989673 green).
