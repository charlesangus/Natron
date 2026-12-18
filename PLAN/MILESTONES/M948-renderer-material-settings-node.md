# M948 - Renderer Material Settings Node

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-18: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Epic E9 - USD And 3D, member of F26 - MaterialX Rendering. User-requested from F26 UAT round 3 (user, 2026-12-18; `PLAN/DECISIONS/2026-12-18-f26-uat-round-3.md`), filed by natron-executor-7. Deps: F26's members (all done). Once the row exists, natron-executor-7 sets F26 back to open (§9b) and runs it as F26's next member, then a fresh F26 UAT round. A port means every control.

Set renderer-specific material settings that materials need to render correctly, for example MoonRay's `casts_caustics` and `priority` material attributes and the Cycles equivalents, from a separate USD node that applies them to any material by path as a property override. This covers .mtlx-loaded and imported USD materials.

Acceptance sketch:
- A new node applies renderer-specific material attributes to any material by path.
- Each attribute reaches the delegate's material, and `casts_caustics` and `priority` change a MoonRay render.
- The node has per-renderer groups, a docs page and tooltips.

## Scope

**In:**
- Inventory every MoonRay material-level attribute (hdMoonray material and `moonray:` namespaced properties, e.g. `casts_caustics`, `priority`, label and ray-visibility-style ones) and every Cycles material setting the delegate reads (displacement method, volume sampling and interpolation, emission sampling, transparent shadows, etc.). Every one gets a control.
- Author them as renderer-namespaced attributes on the Material prim. Check how hdMoonray and hdCycles read material primvars and attributes in their pinned sources, and the equivalent in the Solaris docs under `.local/docs`.
- Make sure the MaterialX translation path (M440 - MaterialX Translation Core, M442, M443) passes them through to each renderer.
- GUI node with per-renderer groups, a docs page and tooltips.
- Tests that the attribute reaches each delegate's material, and a render difference for at least `casts_caustics` and `priority`.

**Out:**
- Knob groups on the USDOpenPBR or MaterialX nodes: the user chose a separate node.

## Decisions

- 2026-12-18 — (user) A separate USD node applies the settings to any material by path as a property override, not knob groups on USDOpenPBR/MaterialX nodes. Recorded from F26 UAT round 3.
