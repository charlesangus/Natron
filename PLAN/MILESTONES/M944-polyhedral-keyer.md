# M944 - Polyhedral Keyer

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Proposed by natron-executor-3, 2026-12-18 (refs M317 - Traditional Keyer). The user chose to build all three researched keyer models in M317 (2026-12-18). M317 builds the screen-colour keyer, the colour-difference keyer and the shared clean-plate node. Size: XL. It likely needs a design grill with the user before elaboration (run `/cat-grill`).

The third model is a 3D colour-space keyer modelled on Primatte. It uses nested polyhedra (small, medium and large shells) around sampled background colours and is edited by clicking in the viewer.

Blocked on: M317 - Traditional Keyer (Deps: M317) for the mask inputs, view modes and footer conventions; viewer colour-sample picking; and a design grill with the user.

Acceptance sketch:
- A keyer node builds nested small, medium and large polyhedra from sampled background colours and keys by where each pixel falls.
- Spill, matte and detail poly edits work by clicking in the viewer.
- It reuses M317's inside and outside mask inputs, view modes and footer conventions.

## Scope

**In:**
- Reference controls (`.local/docs/nuke/html/content/reference_guide/keyer_nodes/primatte.html`): the algorithm choice, auto-compute, degrain type and tolerance, operation modes, adjust lighting (threshold, grid), hybrid erode and blur, spill/matte/detail poly edits, spill replace, defocus and output mode. A port means every control; account for each in an audit.
- Viewer colour-sample picking (a prerequisite).

**Out:**
- Naming the reference application in node docs, tooltips or comments.

**Assumptions:**
- The algorithm is proprietary and undocumented. The reference doc's algorithm page is empty and no open implementation is known, so the polyhedron construction is our own design.
