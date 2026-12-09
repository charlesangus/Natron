# M853 - Camera Shutter And Render Settings Override

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

The Camera node does not author proper shutter attributes (`shutter:open` / `shutter:close` on UsdGeomCamera), so motion blur does not render in Cycles or MoonRay, and only renders in NatronUtility when its shutter override is used. Found in F19 - Particles UAT round 4 (user, 2026-12-08).

- Camera node: Shutter Open / Shutter Close knobs (frame-relative, with sensible defaults, e.g. -0.25..0.25 or 0..0.5 — check the reference docs in .local/docs and match the common convention) authored as `shutter:open`/`shutter:close`; every delegate (Storm where relevant, Cycles, MoonRay, NatronUtility) reads them.
- A shutter override on the RenderSettings node that applies to all renderers — probably authored onto the render camera (or the render settings' camera relationship) so each delegate sees it the same way; replace per-renderer shutter overrides where they duplicate it, or define their precedence.

Notes from the F19 motion-blur diagnosis (2026-12-08):
- Shutter attributes must be authored as `double` (`HydraRenderImpl.cpp:627` reads them with `Get(&double)`); hand-authored float values are ignored.
- Cycles' `motionBlur` setting (`CyclesSettings.cpp:249`, default off, only sent when changed) has a misleading tooltip — Cycles enables motion blur itself when the camera shutter is open. Fix the tooltip.
- Velocity blur for Cycles is M855 - Velocity Motion Blur In Cycles; Utility points are M852 - Utility Renderer Points.

Acceptance sketch:
- A moving object renders with motion blur in Cycles, MoonRay and NatronUtility from the camera's shutter alone; the RenderSettings override changes all three the same way.
- Tests per delegate; no backward compatibility shims.
