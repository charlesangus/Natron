# M791 - Retime Instances

A port of Solaris Retime Instances, which gives per-instance time offsets and scales for animated assets such as wind-blown vegetation. UsdGeomPointInstancer has no per-instance time, so, as in Solaris, the node creates retimed references of the prototypes (one per distinct offset and scale, `SdfLayerOffset`) and points each instance at its retimed prototype. It reopens M576 - Point Instance Extract And Prune's "Retime Instances: not chosen" line (user, 2026-12-05). Every control is ported.

References (2026-12-05):
- `.local/docs/houdini/nodes/lop/retimeinstances.md`: Type, Retime Using (Internal SOP / External SOP / Primitive Properties / Random Values), Retime Method (Frame Offset and Time Scale / Explicit Frame), Retime Prototypes, Retime Transforms, Retime Primvars, Only Affect Retimed, Evaluation Frame; Frame Offset (Use Frame Offset, Global Frame Offset); Time Scale (Use Time Scale); Explicit Frame.
- Instance selection: M576's `InstanceSelector`. Point editing modes mirror M788 - Modify Point Instances (Internal → recorded per-instance values, External → geometry input).

## Scope

**In:**
- USDRetimeInstances Scene node (USD Edit submenu), with Scene input (0) and optional External Geometry input (1). Every parameter above, with labels matching script names.
  - Retime Using: Internal → a per-instance value table; External → geometry points with `id`/index plus `frameoffset`/`timescale`/`frame` attributes; Primitive Properties → float or int primvars; Random Values → seeded ranges.
  - Retime Prototypes: retimed references are authored under `<instancer>/RetimedPrototypes/<proto>_<bucket>`.
  - Retime Transforms and Retime Primvars: per-instance arrays are sampled at each instance's retimed time.
  - Only Affect Retimed and Evaluation Frame.
- A Quantize knob (`quantize`, frames, default 1): offsets round to this step so a million random offsets make a bounded number of retimed prototypes. This is a Natron addition; Solaris quantizes implicitly by distinct value.
- Docs, gtests, a GUI script.

**Out:**
- Value-clip–based retiming: M579 - USD Value Clip Sequences covers file sequences, not per-instance time.

**Edge cases:**
- Static prototypes (no time samples): retiming them is a no-op, and the node creates no retimed prototype for them.
- Explicit Frame outside the prototype's sample range: USD clamps (held value), and the node does not warn.
- Native instances (Type): each matched prim gets the retimed reference directly.

**Assumptions:**
- Unconfirmed: every bundled delegate honours layer offsets on prototype references (USD composition resolves them before Hydra, so it should).

## Phase 791.1: Node

- [x] M791.P1.T1 — USDRetimeInstances (d468ca9728, milestone/m791-retime-instances)
  - files: `Engine/Nodes/Scene/USDRetimeInstances.{h,cpp,reg.inc}` (new), `Engine/Nodes/Scene/docs/USDRetimeInstances.md` (new), `Engine/CMakeLists.txt`, `Tests/USDRetimeInstances_Test.cpp` (new)
  - approach: Every knob above. Compute each instance's (offset, scale) or explicit frame and bucket it by Quantize. Author one retimed internal reference per (prototype, bucket) with `SdfLayerOffset(offset, scale)`, rewrite `protoIndices`, and resample transforms and primvars when asked.
  - verify: gtests on a prototype with an animated translate. Instance 0 with offset 10 shows at frame 1 the prototype's frame −9 value (layer offset semantics). Random Values with Quantize 1 over 1000 instances and range 0–23 makes at most 24 retimed prototypes. Static prototypes make none.
  - size: L
- [x] M791.P1.T2 — Render check and parameter audit (a01bbb2deb; audit in .local/tmp/m791-param-audit.md for the PR body)
  - files: `Tests/gui/m791_retime_instances.py` (new), audit in the PR body
  - approach: A GUI script that renders a waving-grass instancer with Random Values in Storm and Cycles at two frames. Tabulate every Solaris parameter.
  - verify: Rendered frames show instances in different phases, with pixel difference between instances that share a prototype. The audit covers every heading.
  - size: M

**Verification gate:** CI green. Release gate green with `--gui` running `Tests/gui/m791_retime_instances.py`. The audit table is in the PR body. Screenshots are shared.

## Decisions
- 2026-12-05 — Reopens M576's "Retime Instances: not chosen", to close the per-instance time offset gap (user, grill).
- 2026-12-24 — Implementation: offset follows layer-offset semantics (offset 10 delays the animation; frame 1 shows prototype frame −9); Internal values are an Instance Values text table (`<selection> frameoffset=12` per line); Uniform/Normal distributions for Random Values; Explicit Frame on point instancers samples protoIndices per frame (Quantize does not merge across frames); Explicit Frame on native instances uses the Evaluation Frame value; the External Geometry input replaces the reference's geometry path control; reuses the Retime icon.
- 2026-12-24 — The GUI render crash is a use-after-free in our Cycles fork (HdCyclesGeometry::Sync writes through _instances[0] after a prototype's instance count drops to zero). Fix the fork (guard empty instances; also apply constant displayColor to every instance), bump the cycles pin in tools/ci/local/deps/pins-image.json (rebuilds the dev image); no node-side workaround (user).
- 2026-12-24 — Screenshots approved (user).

**Shipped:** 2026-12-25 — PR #803 squash-merged into feature/f50-set-dressing-tools as 894408b2ef (includes the Cycles fork fix natron/m791-empty-instances-guard d38ad70b9abd and its pin).
