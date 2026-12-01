# M621 - Shader Constant Nodes Decision

From the user's M351 - Shader Graph Presentation preliminary test (2026-11-26): shader graphs need basic-type constant nodes (float, int, vector, colour). Cycles and MoonRay provide only some natively (Cycles Value, RGB, Combine XYZ; MoonRay ConstantScalarMap, ConstantColorMap; no int constant in either, no vector constant in MoonRay). M351.P3.T5 adds search aliases for the native ones. This milestone decides how to give users true int and vector constants.

## Options

1. **Per-renderer Natron constant nodes** (e.g. "Constant Float (Cycles)", "Constant Vector (MoonRay)"): each node belongs to one target and authors as that renderer's native equivalent (vector → Combine XYZ in Cycles; int → a float value). Lowering exists but is target-specific; fits the target model if per-target lowering is acceptable.
2. **Generic constant/parameter nodes** usable under any target, lowered per renderer at authoring. Simplest for users and shareable across targets; reverses the 2026-11-17 user decision (Houdini's target model, no lowering).

Considerations: how each authors to USD (native shader prims vs material interface inputs — a constant may be better as a promoted material input / NodeGraph interface), round trip on import, the VOP and channel network contexts (M482, F32) that reuse the same port network base, and what the reference DCCs do (VOP Constant/Parameter nodes; MaterialX constant nodes).

## Phase 621.1: Decide

- [x] M621.P1.T1 — Options brief for the user
  - approach: research how USD/MaterialX and the reference DCCs model constants and interface parameters in material networks; lay out the two options (and any better third, e.g. material interface parameters) with trade-offs; the user decides; follow-up implementation milestones are filed
  - size: M

## Decisions

- 2026-11-30 (user) — **Parameter node authored as a material interface input.** Research: vector constants already work (every numeric type connects to every other; Cycles RGB / MoonRay ConstantColorMap feed vector inputs), and each renderer has one linkable int input (Cycles `principled_bsdf.thin_wall`, MoonRay `UsdPrimvarReader_int.fallback`). UsdShade interface inputs (`inputs:*` on the Material or NodeGraph) can drive many shader inputs across render targets; Houdini's Parameter VOP and Katana's material interface use this model. Chosen: a typed Parameter node (float/int/bool/vector/colour/string), authored as a `UsdShadeMaterial` input with each wired shader input connected to it. One node feeds every renderer's network; a "Show on builder panel" toggle covers plain constants. Native constants stay under their renderer names plus M351's aliases. There are no generic lowered constants, so the 2026-11-17 no-lowering decision stands. M352.P2.T2's promoted knobs author as interface inputs (scope change approved with this choice). Follow-up filed via the inbox: "Shader Parameter Node" (Hydra spike first: hdCycles and hdMoonRay resolve interface-input connections).
