# Environment set dressing (Clarisse gap report)

Decided 2026-12-05 (user, /cat-plan grill on the "Clarisse vs Natron fork: environment set-dressing gap report"). The plan closes the report's gaps under a new epic, E30 - Environment Set Dressing.

- The hands-on viewer tools ship as one Feature with a single UAT, F50 - Set Dressing Tools: picking, surface snapping, drop, align, Modify Point Instances, and Paint Instances core plus brushes. M576 - Point Instance Extract And Prune moves into it from F38 - Scene Authoring And Lighting so the tools don't wait on F38.
- Earlier decisions reopened:
  - M606 - Viewer Snapping's "no snapping onto geometry" (2026-11-25) gives way to M785 - Viewer Surface Snapping.
  - M576's "Modify / Retime / Assign Prototypes not chosen" (2026-11-24) gives way to M788, M791 and M790.
- Scattering:
  - The one-node scatterer is a port of Solaris Scatter Instances (M793), authored at cook time, not the Instancer LOP.
  - Any texture map in the scatter and attribute nodes may be a live node-graph image.
- Placement rays: a CPU BVH service (M783 - Scene Ray Cast) for headless placement, and Hydra picking for viewer snapping. Collision purpose is a per-node knob.
- M587 - Physics Drop Layout stays a stub, still blocked on a rigid-body solver.
