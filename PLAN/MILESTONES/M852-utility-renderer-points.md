# M852 - Utility Renderer Points

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

NatronUtility does not render points: a points prim (e.g. a particle system from F19 - Particles, or GeoScatter output) shows nothing in a NatronUtility render, while Storm, Cycles and MoonRay draw it. Found in F19 - Particles UAT round 4 (user, 2026-12-08). Render UsdGeomPoints (positions, widths from pscale, displayColor/primvars, motion blur from velocities or time samples) as spheres or camera-facing discs, matching what the other delegates do with widths, on the GPU path and any CPU fallback.

Acceptance sketch:
- A particle loop's output and a GeoScatter points prim render in NatronUtility with sizes from widths, colour from displayColor, and motion blur when enabled.
- Parity test against the Cycles render of the same points within tolerance; no size caps; cancels stay prompt.
