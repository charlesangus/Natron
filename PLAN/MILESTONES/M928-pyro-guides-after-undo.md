# M928 - Pyro Guides After Undo

Recommend cancel: the bug no longer exists once F35 - Pyro's redesign lands, because the path that caused it is deleted. The user asked (2026-12-18) to double-check this against the redesign, and it holds.

Follow-up from M545 - Pyro Collisions (gate 49178666363), filed 2026-12-13. The report: after undo (or reconnecting an input) back to an earlier PyroSolver state, the viewer shows the smoke from the engine geometry cache, but the Field/Collision guide is empty ("No guide: the frame is not solved, or no longer held in memory") until Reset Simulation. Cause on `origin/feature/f35-pyro`: `PyroSolver::onNodeHashChanged` (`Engine/Nodes/Pyro/PyroSolver.cpp:3728`) calls `GeoSimCache::retainHash` (`:3747`), which drops other hashes' series. The engine cache still answers for the old hash, so the solver's own guide draw (the "No guide" notes at `:4138-4171`, run from `renderGeometry`) never gets a solved frame to read.

Why it is defunct:
- `M884 - PyroSolver Core With Forces Input` deletes the solver's guide drawing: the Field Guides page, the guide members, and `Engine/Nodes/Pyro/PyroGuides.{h,cpp}` with `PyroGuides_Test`. The "No guide" notes go with them.
- The replacement has no cache dependency of its own. Per design call 13 (`PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md`), each shaping microsolver (`M887 - Pyro Shaping Microsolvers`, `M885 - Pyro Force Microsolvers`) can export a guide field `<scriptName>_guide` into the solver's output geometry, and `M891 - Volume Visualize` draws any VDB grid from that output. The guide is a grid in the geometry the viewer already shows, so whenever the smoke is served from the engine cache after an undo, the guide grid is served with it. Collision guides become the same: `VolumeVisualize` on the collision SDF grid.
- The export toggle is part of the solve hash (`M887`: "With it off, there is no guide and the solve hash differs"), so an undo to a state with the toggle on selects the matching cached output.

Residual check, not a new bug: `M896 - Pyro Redesign Audit, Proof And UAT` is the place to confirm it. Add one step there if it is not already covered: undo back to an earlier solver state with Export Guide Field on, and see the `VolumeVisualize` guide without a Reset Simulation.

## Scope

**In:**
- Nothing. Cancel the milestone.

**Out:**
- Both options from the original question (reading the field back from the engine cache; keeping several hashes with `GeoSimCache::retainHash`). Neither is needed once the solver stops drawing guides.

## Decisions

- User, 2026-12-18: "This may be defunct after the pyro redesign, double check." Checked against `PLAN/DECISIONS/2026-12-18-f35-uat-round-1-redesign.md`, `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md`, `M884`, `M887`, `M891` and the code on `origin/feature/f35-pyro`; the guide path is removed by `M884`, so this is recommended for cancel.
