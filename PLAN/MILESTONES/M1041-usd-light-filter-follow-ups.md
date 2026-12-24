# M1041 - USD Light Filter Follow-Ups

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Two follow-ups from the review of M779 - USD Light Filters (PR #780). First, USDLightFilter's Includes and Excludes patterns could author a filterLink `membershipExpression`, so they resolve on the composed stage rather than only on the node's own stage; M779's probe table says MoonRay honours expressions. Second, the hdMoonray fork's empty-LightFilterSet change (charlesangus/hdMoonray `natron/m779-light-filter-params`, bfb9c136d6) needs a probe case with linked and unlinked filters mixed on one light.

Blocked on: M779 - USD Light Filters landing with F38 - Scene Authoring And Lighting (the node and the probe test this extends).

Acceptance sketch:
- A pattern matches a prim added downstream of the USDLightFilter node.
- The probe test covers one light with both a linked and an unlinked filter on MoonRay, and each lights the right prims.
