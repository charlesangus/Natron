# M489 - Curve Sources From Shapes, Tracks And Cameras

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Curve sources and targets beyond knobs:
- **Roto and SplineWarp shapes:** control points, feather points, translate and `extraMatrix` curves, as curves in and as export targets out. M453 - Follow Animation Layer needs these to drive shapes.
- **Tracks:** tracker tracks as curves, and the reverse.
- **Geometry:** native geometry point positions or attributes per frame, sampled by point number or group, and curves back onto points.
- **Cameras:** a USD or native camera's transform and lens curves, plus a Project node that turns 3D points (curves or geometry) into 2D screen-space curves through a camera, for pinning 2D work to 3D.

Blocked on: M486 - Curve Network Core and M487 - Curve Export And curveNet(), for the export target interface.

Acceptance sketch:
- Exporting curves onto a Bezier's control points animates the shape. Turning the export off restores its keys.
- Projecting a 3D point through a tracked camera gives screen positions that match the viewer's projection within a pixel.
- A track round-trips through curves unchanged.

## Scope

**Out:**
- Image and audio sources: M490 - Curve Sources From Images.
