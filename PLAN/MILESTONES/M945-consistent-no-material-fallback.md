# M945 - Consistent No-Material Fallback

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-18: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Candidate from natron-executor-2 (change-request, 2026-12-15, refs M664 - Delegate Light Unit Parity).

Geometry with no bound material renders at different levels per renderer: Storm (about 0.5 grey, 2.7x a default PreviewSurface), Cycles (about 4x, hdCycles default surface from object colour) and Natron Utility (0.18 grey diffuse/pi, which matches a default USDPreviewSurface). Make Storm and Cycles fall back to the same 0.18 diffuse/pi surface.

Acceptance sketch:
- Unbound geometry renders at the same level in Storm, Cycles and Natron Utility.
- A DelegateLightLevels unbound-card case covers it.

## Scope

**In:**
- Storm: a scene-index filter beside `StormLightUnitsFilter`.
- Cycles: the fork's default surface, or a Natron-side filter.
- A DelegateLightLevels unbound-card case.

**Assumptions:**
- The target is Natron Utility's 0.18 grey diffuse/pi, equal to a default USDPreviewSurface.
