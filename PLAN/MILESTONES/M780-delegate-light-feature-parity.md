# M780 - Delegate Light Feature Parity

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Extend M664 - Delegate Light Unit Parity's per-delegate level test beyond brightness by light type. Add cases for cylinder lights, colour temperature, diffuse and specular multipliers, `ShapingAPI` cones, softness and focus, IES profiles, shadow settings and each dome texture format, rendered on Storm, Cycles and MoonRay against analytic or Nucleon Utility references. Fix the mismatches where they live (Natron, the Cycles fork, the hdMoonray fork, or a Storm-only filtering scene index), as M664 does. Untested light features are a gap in the 2026-12-05 UsdLux coverage review.

Blocked on: M664 - Delegate Light Unit Parity (its shared level-test helper and per-delegate test this extends) and M778 - USDLight Full Schema (authoring of the inputs under test).

Acceptance sketch:
- One table-driven test covers every listed feature on every bundled delegate, with any remaining deviation pinned as a known factor and recorded in `## Decisions`.
- Each fixed mismatch flips its case to "matches".
- USDLight docs state per-delegate support for each feature.

## Scope

**Out:**
- Light filters: M779 - USD Light Filters probes their support.
- Light linking: M567 - USD Light Linking probes it.
