# M853 - Camera Shutter And Render Settings Override

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

The Camera node does not author proper shutter attributes (`shutter:open` / `shutter:close` on UsdGeomCamera), so motion blur does not render in Cycles or MoonRay, and only renders in NatronUtility when its shutter override is used. Found in F19 - Particles UAT round 4 (user, 2026-12-08).

- Camera node: Shutter Open / Shutter Close knobs (frame-relative, with sensible defaults, e.g. -0.25..0.25 or 0..0.5 — check the reference docs in .local/docs and match the common convention) authored as `shutter:open`/`shutter:close`; every delegate (Storm where relevant, Cycles, MoonRay, NatronUtility) reads them.
- A shutter override on the RenderSettings node that applies to all renderers — probably authored onto the render camera (or the render settings' camera relationship) so each delegate sees it the same way; replace per-renderer shutter overrides where they duplicate it, or define their precedence.

Acceptance sketch:
- A moving object renders with motion blur in Cycles, MoonRay and NatronUtility from the camera's shutter alone; the RenderSettings override changes all three the same way.
- Tests per delegate; no backward compatibility shims.
